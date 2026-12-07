/*
This file is part of Darling.

Copyright (C) 2026 Lubos Dolezel

Darling is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Darling is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Darling.  If not, see <http://www.gnu.org/licenses/>.
*/

// The service side of the keychain's Mach transport (SecKeychainMach.h), in secd: it runs the searches and adds of
// clients that cannot run the keychain code themselves (the ppc slice of Security) with the keychain API of this
// process.

#include "SecKeychainMachService.h"
#include "SecKeychainMach.h"
#include <Security/SecKeychainItem.h>
#include <Security/SecKeychainSearch.h>
#include <dispatch/dispatch.h>
#include <libkern/OSByteOrder.h>
#include <servers/bootstrap.h>
#include <stdlib.h>
#include <string.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static void setNumber(CFMutableDictionaryRef dictionary, CFStringRef key, SInt64 value)
{
	CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value);
	CFDictionarySetValue(dictionary, key, number);
	CFRelease(number);
}

static Boolean getNumber(CFDictionaryRef dictionary, CFStringRef key, SInt64 *value)
{
	CFTypeRef number = CFDictionaryGetValue(dictionary, key);
	return number != NULL && CFGetTypeID(number) == CFNumberGetTypeID() && CFNumberGetValue((CFNumberRef)number, kCFNumberSInt64Type, value);
}

// Whether the attribute is a 32-bit integer in the schema of the class, which travels in the client's byte order
static Boolean isInteger(const SecKeychainAttributeInfo *info, UInt32 tag)
{
	for (UInt32 i = 0; info != NULL && i < info->count; i++) {
		if (info->tag[i] == tag)
			return info->format[i] == CSSM_DB_ATTRIBUTE_FORMAT_UINT32 || info->format[i] == CSSM_DB_ATTRIBUTE_FORMAT_SINT32;
	}
	return false;
}

static CFDataRef createValue(const SecKeychainAttributeInfo *info, const SecKeychainAttribute *attribute, Boolean swap)
{
	UInt32 length = attribute->data != NULL ? attribute->length : 0;
	if (swap && length == sizeof(UInt32) && isInteger(info, attribute->tag)) {
		UInt32 value = OSSwapInt32(*(const UInt32 *)attribute->data);
		return CFDataCreate(kCFAllocatorDefault, (const UInt8 *)&value, sizeof(value));
	}
	return CFDataCreate(kCFAllocatorDefault, attribute->data, length);
}

// The schema of the password classes has the label as its print name attribute, index 7, which the keychain API
// takes and returns as kSecLabelItemAttr (the same mapping as SecKeychainItemCopyContent's)
#define PASSWORD_PRINT_NAME_ATTRIBUTE 7

static SecKeychainAttrType publicTag(SecItemClass itemClass, SecKeychainAttrType tag)
{
	Boolean password = itemClass == kSecGenericPasswordItemClass || itemClass == kSecInternetPasswordItemClass ||
		itemClass == kSecAppleSharePasswordItemClass;
	return password && tag == PASSWORD_PRINT_NAME_ATTRIBUTE ? kSecLabelItemAttr : tag;
}

// The item's class, the attributes of its schema and its data
static CFDictionaryRef createItem(SecKeychainItemRef item, SecKeychainAttributeInfo *info, Boolean swap)
{
	SecItemClass itemClass = 0;
	SecKeychainAttributeList *attributes = NULL;
	UInt32 length = 0;
	void *data = NULL;
	OSStatus dataStatus = SecKeychainItemCopyAttributesAndData(item, info, &itemClass, &attributes, &length, &data);
	if (dataStatus != errSecSuccess) {
		// the attributes alone, when the data cannot be read
		if (SecKeychainItemCopyAttributesAndData(item, info, &itemClass, &attributes, NULL, NULL) != errSecSuccess)
			return NULL;
	}

	CFMutableDictionaryRef result = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	setNumber(result, SEC_KEYCHAIN_KEY_CLASS, (UInt32)itemClass);
	CFMutableArrayRef list = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
	for (UInt32 i = 0; attributes != NULL && i < attributes->count; i++) {
		CFMutableDictionaryRef entry = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFDataRef value = createValue(info, &attributes->attr[i], swap);
		setNumber(entry, SEC_KEYCHAIN_KEY_TAG, (UInt32)publicTag(itemClass, attributes->attr[i].tag));
		CFDictionarySetValue(entry, SEC_KEYCHAIN_KEY_VALUE, value);
		CFArrayAppendValue(list, entry);
		CFRelease(value);
		CFRelease(entry);
	}
	CFDictionarySetValue(result, SEC_KEYCHAIN_KEY_ATTRIBUTES, list);
	CFRelease(list);
	if (dataStatus == errSecSuccess) {
		CFDataRef value = CFDataCreate(kCFAllocatorDefault, data, data != NULL ? length : 0);
		CFDictionarySetValue(result, SEC_KEYCHAIN_KEY_DATA, value);
		CFRelease(value);
	} else {
		setNumber(result, SEC_KEYCHAIN_KEY_DATA_STATUS, dataStatus);
	}
	SecKeychainItemFreeAttributesAndData(attributes, data);
	return result;
}

// The record type of the keychain schema for the item class: the password classes are four-character codes, the
// others are their record types. The password records are the first of the application-defined record types
// (CSSM_DL_DB_RECORD_GENERIC_PASSWORD and CSSM_DL_DB_RECORD_INTERNET_PASSWORD of cssmapple.h, which the headers secd
// is built with do not have)
static UInt32 recordType(SecItemClass itemClass)
{
	switch (itemClass) {
		case kSecInternetPasswordItemClass:
			return CSSM_DB_RECORDTYPE_APP_DEFINED_START + 1;
		case kSecGenericPasswordItemClass:
			return CSSM_DB_RECORDTYPE_APP_DEFINED_START + 0;
		default:
			return itemClass;
	}
}

// The attributes of a request, in this process's byte order
struct Attributes {
	SecKeychainAttributeList list;
	CFDataRef *values;
};

static void freeAttributes(struct Attributes *attributes)
{
	for (UInt32 i = 0; attributes->values != NULL && i < attributes->list.count; i++) {
		if (attributes->values[i] != NULL)
			CFRelease(attributes->values[i]);
	}
	free(attributes->values);
	free(attributes->list.attr);
}

static OSStatus copyAttributes(CFDictionaryRef request, const SecKeychainAttributeInfo *info, Boolean swap, struct Attributes *attributes)
{
	CFTypeRef requested = CFDictionaryGetValue(request, SEC_KEYCHAIN_KEY_ATTRIBUTES);
	if (requested != NULL && CFGetTypeID(requested) != CFArrayGetTypeID())
		return errSecParam;
	CFIndex count = requested != NULL ? CFArrayGetCount((CFArrayRef)requested) : 0;

	attributes->list.count = 0;
	attributes->list.attr = calloc(count > 0 ? count : 1, sizeof(SecKeychainAttribute));
	attributes->values = calloc(count > 0 ? count : 1, sizeof(CFDataRef));
	if (attributes->list.attr == NULL || attributes->values == NULL)
		return errSecAllocate;
	for (CFIndex i = 0; i < count; i++) {
		CFTypeRef entry = CFArrayGetValueAtIndex((CFArrayRef)requested, i);
		SInt64 tag;
		CFTypeRef value = CFGetTypeID(entry) == CFDictionaryGetTypeID() ? CFDictionaryGetValue((CFDictionaryRef)entry, SEC_KEYCHAIN_KEY_VALUE) : NULL;
		if (value == NULL || CFGetTypeID(value) != CFDataGetTypeID() || !getNumber((CFDictionaryRef)entry, SEC_KEYCHAIN_KEY_TAG, &tag))
			return errSecParam;
		SecKeychainAttribute attribute = { (SecKeychainAttrType)tag, (UInt32)CFDataGetLength((CFDataRef)value), (void *)CFDataGetBytePtr((CFDataRef)value) };
		CFDataRef converted = createValue(info, &attribute, swap);
		attributes->values[i] = converted;
		attributes->list.attr[i].tag = attribute.tag;
		attributes->list.attr[i].length = (UInt32)CFDataGetLength(converted);
		attributes->list.attr[i].data = (void *)CFDataGetBytePtr(converted);
		attributes->list.count = (UInt32)(i + 1);
	}
	return errSecSuccess;
}

// The item class of the request, whether its 32-bit integers are to be swapped, and the schema of the class
static OSStatus requestClass(CFDictionaryRef request, SecItemClass *itemClass, Boolean *swap, SecKeychainAttributeInfo **info)
{
	SInt64 value;
	if (!getNumber(request, SEC_KEYCHAIN_KEY_CLASS, &value))
		return errSecParam;
	*itemClass = (SecItemClass)value;
	CFTypeRef bigEndian = CFDictionaryGetValue(request, SEC_KEYCHAIN_KEY_BIG_ENDIAN);
#if defined(__BIG_ENDIAN__)
	*swap = bigEndian != kCFBooleanTrue;
#else
	*swap = bigEndian == kCFBooleanTrue;
#endif
	return SecKeychainAttributeInfoForItemID(NULL, recordType(*itemClass), info);
}

static OSStatus search(CFDictionaryRef request, CFMutableArrayRef items)
{
	SecItemClass itemClass;
	Boolean swap;
	SecKeychainAttributeInfo *info = NULL;
	OSStatus status = requestClass(request, &itemClass, &swap, &info);
	if (status != errSecSuccess)
		return status;

	struct Attributes match = { { 0, NULL }, NULL };
	status = copyAttributes(request, info, swap, &match);
	if (status == errSecSuccess) {
		SecKeychainSearchRef search = NULL;
		status = SecKeychainSearchCreateFromAttributes(NULL, itemClass, &match.list, &search);
		if (status == errSecSuccess) {
			SecKeychainItemRef item = NULL;
			while ((status = SecKeychainSearchCopyNext(search, &item)) == errSecSuccess) {
				CFDictionaryRef entry = createItem(item, info, swap);
				if (entry != NULL) {
					CFArrayAppendValue(items, entry);
					CFRelease(entry);
				}
				CFRelease(item);
			}
			if (status == errSecItemNotFound)
				status = errSecSuccess;
			CFRelease(search);
		}
	}
	freeAttributes(&match);
	SecKeychainFreeAttributeInfo(info);
	return status;
}

static OSStatus add(CFDictionaryRef request, CFMutableDictionaryRef reply)
{
	SecItemClass itemClass;
	Boolean swap;
	SecKeychainAttributeInfo *info = NULL;
	OSStatus status = requestClass(request, &itemClass, &swap, &info);
	if (status != errSecSuccess)
		return status;
	CFTypeRef data = CFDictionaryGetValue(request, SEC_KEYCHAIN_KEY_DATA);
	if (data != NULL && CFGetTypeID(data) != CFDataGetTypeID()) {
		SecKeychainFreeAttributeInfo(info);
		return errSecParam;
	}

	struct Attributes content = { { 0, NULL }, NULL };
	status = copyAttributes(request, info, swap, &content);
	if (status == errSecSuccess) {
		SecKeychainItemRef item = NULL;
		status = SecKeychainItemCreateFromContent(itemClass, &content.list, data != NULL ? (UInt32)CFDataGetLength((CFDataRef)data) : 0,
			data != NULL ? CFDataGetBytePtr((CFDataRef)data) : NULL, NULL, NULL, &item);
		if (status == errSecSuccess) {
			CFDictionaryRef entry = createItem(item, info, swap);
			if (entry != NULL) {
				CFDictionarySetValue(reply, SEC_KEYCHAIN_KEY_ITEM, entry);
				CFRelease(entry);
			}
			CFRelease(item);
		}
	}
	freeAttributes(&content);
	SecKeychainFreeAttributeInfo(info);
	return status;
}

static CFDictionaryRef handle(CFDictionaryRef request)
{
	CFMutableDictionaryRef reply = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	SInt64 op = 0;
	getNumber(request, SEC_KEYCHAIN_KEY_OP, &op);
	OSStatus status = errSecUnimplemented;
	if (op == SEC_KEYCHAIN_OP_SEARCH) {
		CFMutableArrayRef items = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
		status = search(request, items);
		if (status == errSecSuccess)
			CFDictionarySetValue(reply, SEC_KEYCHAIN_KEY_ITEMS, items);
		CFRelease(items);
	} else if (op == SEC_KEYCHAIN_OP_ADD) {
		status = add(request, reply);
	}
	setNumber(reply, SEC_KEYCHAIN_KEY_STATUS, status);
	return reply;
}

static void drain(mach_port_t port)
{
	for (;;) {
		SecKeychainMachReceived received;
		kern_return_t kr = mach_msg(&received.message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(received), port, 0, MACH_PORT_NULL);
		if (kr != MACH_MSG_SUCCESS)
			return;
		if (received.message.header.msgh_id != SEC_KEYCHAIN_MACH_MSGID) {
			mach_msg_destroy(&received.message.header);
			continue;
		}
		CFDictionaryRef request = NULL;
		if (!_SecKeychainMachConsume(&received.message.header, &request))
			continue;
		CFDictionaryRef reply = handle(request);
		CFRelease(request);
		_SecKeychainMachReply(&received.message.header, reply);
		CFRelease(reply);
	}
}

void SecKeychainMachServiceStart(void)
{
	mach_port_t port = MACH_PORT_NULL;
	if (bootstrap_check_in(bootstrap_port, SEC_KEYCHAIN_MACH_SERVICE_NAME, &port) != KERN_SUCCESS)
		return;
	// searches take their time, so they have a queue of their own
	dispatch_queue_t queue = dispatch_queue_create("com.apple.secd.keychain.mach", DISPATCH_QUEUE_SERIAL);
	dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_MACH_RECV, port, 0, queue);
	dispatch_source_set_event_handler(source, ^{
		drain(port);
	});
	dispatch_resume(source);
}
