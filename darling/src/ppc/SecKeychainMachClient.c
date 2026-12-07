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

// The keychain from the ppc slice of Security (Mac OS X 10.5 code): searching it (SecKeychainSearchCreateFromAttributes,
// SecKeychainSearchCopyNext, SecKeychainItemCopyContent, SecKeychainItemFreeContent, SecKeychainFindGenericPassword)
// and adding items to it (SecKeychainItemCreateFromContent, SecKeychainAddGenericPassword).
//
// The keychain code of the other slices does the work, in secd, over the Mach transport of SecKeychainMach.h.
// A search is run when it is created: it holds the matching items, each with its class, the attributes of its
// class and its data, and SecKeychainSearchCopyNext hands them out in turn. An item is a copy of what the keychain
// held when it was found or added. Only the default search list can be searched and only the default keychain
// added to, with the default access (the slice has no SecKeychainRef or SecAccessRef).

#include <Security/SecKeychainItem.h>
#include <Security/SecKeychainSearch.h>
#include <CoreFoundation/CFRuntime.h>
#include <pthread.h>
#include <servers/bootstrap.h>
#include <stdlib.h>
#include <string.h>
#include "SecKeychainMach.h"

// a search of a large keychain, with the data of every item, can take a while
#define SEARCH_TIMEOUT_MS 30000

struct SearchObject {
	CFRuntimeBase base;
	CFArrayRef items;
	CFIndex next;
};

struct ItemObject {
	CFRuntimeBase base;
	CFDictionaryRef item;
};

static void searchFinalize(CFTypeRef cf)
{
	struct SearchObject *search = (struct SearchObject *)cf;
	if (search->items != NULL)
		CFRelease(search->items);
}

static void itemFinalize(CFTypeRef cf)
{
	struct ItemObject *item = (struct ItemObject *)cf;
	if (item->item != NULL)
		CFRelease(item->item);
}

static const CFRuntimeClass searchClass = { 0, "SecKeychainSearch", NULL, NULL, searchFinalize, NULL, NULL, NULL, NULL };
static const CFRuntimeClass itemClass = { 0, "SecKeychainItem", NULL, NULL, itemFinalize, NULL, NULL, NULL, NULL };
static CFTypeID searchTypeID = _kCFRuntimeNotATypeID;
static CFTypeID itemTypeID = _kCFRuntimeNotATypeID;
static pthread_once_t registerOnce = PTHREAD_ONCE_INIT;

static void registerClasses(void)
{
	searchTypeID = _CFRuntimeRegisterClass(&searchClass);
	itemTypeID = _CFRuntimeRegisterClass(&itemClass);
}

CFTypeID SecKeychainSearchGetTypeID(void)
{
	pthread_once(&registerOnce, registerClasses);
	return searchTypeID;
}

CFTypeID SecKeychainItemGetTypeID(void)
{
	pthread_once(&registerOnce, registerClasses);
	return itemTypeID;
}

static void setNumber(CFMutableDictionaryRef dictionary, CFStringRef key, SInt64 value)
{
	CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value);
	CFDictionarySetValue(dictionary, key, number);
	CFRelease(number);
}

static SInt64 getNumber(CFDictionaryRef dictionary, CFStringRef key, SInt64 fallback)
{
	CFTypeRef value = CFDictionaryGetValue(dictionary, key);
	SInt64 result = fallback;
	if (value == NULL || CFGetTypeID(value) != CFNumberGetTypeID() || !CFNumberGetValue((CFNumberRef)value, kCFNumberSInt64Type, &result))
		return fallback;
	return result;
}

static CFDataRef getData(CFDictionaryRef dictionary, CFStringRef key)
{
	CFTypeRef value = CFDictionaryGetValue(dictionary, key);
	return value != NULL && CFGetTypeID(value) == CFDataGetTypeID() ? (CFDataRef)value : NULL;
}

static CFArrayRef getArray(CFDictionaryRef dictionary, CFStringRef key)
{
	CFTypeRef value = CFDictionaryGetValue(dictionary, key);
	return value != NULL && CFGetTypeID(value) == CFArrayGetTypeID() ? (CFArrayRef)value : NULL;
}

static CFDictionaryRef callService(CFDictionaryRef request)
{
	mach_port_t service = MACH_PORT_NULL;
	if (bootstrap_look_up(bootstrap_port, SEC_KEYCHAIN_MACH_SERVICE_NAME, &service) != KERN_SUCCESS)
		return NULL;
	CFDictionaryRef reply = _SecKeychainMachCall(service, request, SEARCH_TIMEOUT_MS);
	mach_port_deallocate(mach_task_self(), service);
	return reply;
}

// A request for the operation with the client's byte order, the item class and the attributes
static CFMutableDictionaryRef createRequest(SInt64 op, SecItemClass itemClass, const SecKeychainAttributeList *attrList)
{
	CFMutableDictionaryRef request = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFMutableArrayRef attributes = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
	setNumber(request, SEC_KEYCHAIN_KEY_OP, op);
#if defined(__BIG_ENDIAN__)
	CFDictionarySetValue(request, SEC_KEYCHAIN_KEY_BIG_ENDIAN, kCFBooleanTrue);
#else
	CFDictionarySetValue(request, SEC_KEYCHAIN_KEY_BIG_ENDIAN, kCFBooleanFalse);
#endif
	setNumber(request, SEC_KEYCHAIN_KEY_CLASS, (UInt32)itemClass);
	for (UInt32 i = 0; attrList != NULL && i < attrList->count; i++) {
		const SecKeychainAttribute *attribute = &attrList->attr[i];
		CFMutableDictionaryRef entry = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CFDataRef value = CFDataCreate(kCFAllocatorDefault, attribute->data, attribute->data != NULL ? attribute->length : 0);
		setNumber(entry, SEC_KEYCHAIN_KEY_TAG, (UInt32)attribute->tag);
		CFDictionarySetValue(entry, SEC_KEYCHAIN_KEY_VALUE, value);
		CFArrayAppendValue(attributes, entry);
		CFRelease(value);
		CFRelease(entry);
	}
	CFDictionarySetValue(request, SEC_KEYCHAIN_KEY_ATTRIBUTES, attributes);
	CFRelease(attributes);
	return request;
}

// An item object for the item dictionary of a reply
static SecKeychainItemRef createItemObject(CFDictionaryRef entry)
{
	struct ItemObject *item = (struct ItemObject *)_CFRuntimeCreateInstance(kCFAllocatorDefault, SecKeychainItemGetTypeID(),
		sizeof(struct ItemObject) - sizeof(CFRuntimeBase), NULL);
	if (item != NULL)
		item->item = CFRetain(entry);
	return (SecKeychainItemRef)item;
}

OSStatus SecKeychainSearchCreateFromAttributes(CFTypeRef keychainOrArray, SecItemClass itemClass,
	const SecKeychainAttributeList *attrList, SecKeychainSearchRef *searchRef)
{
	if (searchRef == NULL || (attrList != NULL && attrList->count > 0 && attrList->attr == NULL))
		return errSecParam;
	// the slice has no keychain references: only the default search list (NULL) can be searched
	if (keychainOrArray != NULL)
		return errSecUnimplemented;

	CFMutableDictionaryRef request = createRequest(SEC_KEYCHAIN_OP_SEARCH, itemClass, attrList);
	CFDictionaryRef reply = callService(request);
	CFRelease(request);
	if (reply == NULL)
		return errSecNotAvailable;
	OSStatus status = (OSStatus)getNumber(reply, SEC_KEYCHAIN_KEY_STATUS, errSecInternalComponent);
	CFArrayRef items = getArray(reply, SEC_KEYCHAIN_KEY_ITEMS);
	if (status == errSecSuccess && items == NULL)
		status = errSecInternalComponent;
	if (status != errSecSuccess) {
		CFRelease(reply);
		return status;
	}

	struct SearchObject *search = (struct SearchObject *)_CFRuntimeCreateInstance(kCFAllocatorDefault, SecKeychainSearchGetTypeID(),
		sizeof(struct SearchObject) - sizeof(CFRuntimeBase), NULL);
	if (search == NULL) {
		CFRelease(reply);
		return errSecAllocate;
	}
	search->items = CFRetain(items);
	search->next = 0;
	CFRelease(reply);
	*searchRef = (SecKeychainSearchRef)search;
	return errSecSuccess;
}

OSStatus SecKeychainSearchCopyNext(SecKeychainSearchRef searchRef, SecKeychainItemRef *itemRef)
{
	if (searchRef == NULL || CFGetTypeID(searchRef) != SecKeychainSearchGetTypeID() || itemRef == NULL)
		return errSecParam;
	struct SearchObject *search = (struct SearchObject *)searchRef;
	for (; search->next < CFArrayGetCount(search->items); search->next++) {
		CFTypeRef entry = CFArrayGetValueAtIndex(search->items, search->next);
		if (CFGetTypeID(entry) != CFDictionaryGetTypeID())
			continue;
		SecKeychainItemRef item = createItemObject((CFDictionaryRef)entry);
		if (item == NULL)
			return errSecAllocate;
		search->next++;
		*itemRef = item;
		return errSecSuccess;
	}
	return errSecItemNotFound;
}

// Finds the attribute with the tag (false when the item's class has no such attribute); *value is NULL when it is empty
static Boolean findAttribute(CFDictionaryRef item, SecKeychainAttrType tag, CFDataRef *value)
{
	CFArrayRef attributes = getArray(item, SEC_KEYCHAIN_KEY_ATTRIBUTES);
	for (CFIndex i = 0; attributes != NULL && i < CFArrayGetCount(attributes); i++) {
		CFTypeRef entry = CFArrayGetValueAtIndex(attributes, i);
		if (CFGetTypeID(entry) == CFDictionaryGetTypeID() && getNumber((CFDictionaryRef)entry, SEC_KEYCHAIN_KEY_TAG, -1) == (SInt64)(UInt32)tag) {
			*value = getData((CFDictionaryRef)entry, SEC_KEYCHAIN_KEY_VALUE);
			return true;
		}
	}
	return false;
}

// A malloc'ed copy of the bytes (NULL when there are none); false when it could not be allocated
static Boolean copyBytes(CFDataRef data, UInt32 *length, void **bytes)
{
	*length = data != NULL ? (UInt32)CFDataGetLength(data) : 0;
	*bytes = NULL;
	if (*length == 0)
		return true;
	*bytes = malloc(*length);
	if (*bytes == NULL) {
		*length = 0;
		return false;
	}
	memcpy(*bytes, CFDataGetBytePtr(data), *length);
	return true;
}

OSStatus SecKeychainItemCopyContent(SecKeychainItemRef itemRef, SecItemClass *itemClass, SecKeychainAttributeList *attrList,
	UInt32 *length, void **outData)
{
	if (itemRef == NULL || CFGetTypeID(itemRef) != SecKeychainItemGetTypeID())
		return errSecInvalidItemRef;
	if (attrList != NULL && attrList->count > 0 && attrList->attr == NULL)
		return errSecParam;
	CFDictionaryRef item = ((struct ItemObject *)itemRef)->item;

	CFDataRef data = NULL;
	if (outData != NULL) {
		data = getData(item, SEC_KEYCHAIN_KEY_DATA);
		if (data == NULL) {
			OSStatus status = (OSStatus)getNumber(item, SEC_KEYCHAIN_KEY_DATA_STATUS, errSecInternalComponent);
			return status != errSecSuccess ? status : errSecInternalComponent;
		}
	}

	for (UInt32 i = 0; attrList != NULL && i < attrList->count; i++) {
		attrList->attr[i].length = 0;
		attrList->attr[i].data = NULL;
	}
	for (UInt32 i = 0; attrList != NULL && i < attrList->count; i++) {
		CFDataRef value = NULL;
		if (!findAttribute(item, attrList->attr[i].tag, &value)) {
			SecKeychainItemFreeContent(attrList, NULL);
			return errSecNoSuchAttr;
		}
		if (!copyBytes(value, &attrList->attr[i].length, &attrList->attr[i].data)) {
			SecKeychainItemFreeContent(attrList, NULL);
			return errSecAllocate;
		}
	}

	if (itemClass != NULL)
		*itemClass = (SecItemClass)(UInt32)getNumber(item, SEC_KEYCHAIN_KEY_CLASS, 0);
	if (outData != NULL) {
		UInt32 dataLength;
		if (!copyBytes(data, &dataLength, outData)) {
			SecKeychainItemFreeContent(attrList, NULL);
			return errSecAllocate;
		}
		if (length != NULL)
			*length = dataLength;
	}
	return errSecSuccess;
}

OSStatus SecKeychainItemFreeContent(SecKeychainAttributeList *attrList, void *data)
{
	for (UInt32 i = 0; attrList != NULL && attrList->attr != NULL && i < attrList->count; i++) {
		free(attrList->attr[i].data);
		attrList->attr[i].data = NULL;
		attrList->attr[i].length = 0;
	}
	free(data);
	return errSecSuccess;
}

OSStatus SecKeychainItemCreateFromContent(SecItemClass itemClass, SecKeychainAttributeList *attrList, UInt32 length, const void *data,
	SecKeychainRef keychainRef, SecAccessRef initialAccess, SecKeychainItemRef *itemRef)
{
	if ((attrList != NULL && attrList->count > 0 && attrList->attr == NULL) || (length > 0 && data == NULL))
		return errSecParam;
	// the slice has no keychain or access references: only the default keychain, with the default access
	if (keychainRef != NULL || initialAccess != NULL)
		return errSecUnimplemented;

	CFMutableDictionaryRef request = createRequest(SEC_KEYCHAIN_OP_ADD, itemClass, attrList);
	CFDataRef content = CFDataCreate(kCFAllocatorDefault, data, data != NULL ? length : 0);
	CFDictionarySetValue(request, SEC_KEYCHAIN_KEY_DATA, content);
	CFRelease(content);
	CFDictionaryRef reply = callService(request);
	CFRelease(request);
	if (reply == NULL)
		return errSecNotAvailable;
	OSStatus status = (OSStatus)getNumber(reply, SEC_KEYCHAIN_KEY_STATUS, errSecInternalComponent);
	CFTypeRef entry = CFDictionaryGetValue(reply, SEC_KEYCHAIN_KEY_ITEM);
	if (status == errSecSuccess && itemRef != NULL) {
		if (entry != NULL && CFGetTypeID(entry) == CFDictionaryGetTypeID()) {
			*itemRef = createItemObject((CFDictionaryRef)entry);
			if (*itemRef == NULL)
				status = errSecAllocate;
		} else {
			status = errSecInternalComponent;
		}
	}
	CFRelease(reply);
	return status;
}

OSStatus SecKeychainAddGenericPassword(SecKeychainRef keychain, UInt32 serviceNameLength, const char *serviceName,
	UInt32 accountNameLength, const char *accountName, UInt32 passwordLength, const void *passwordData,
	SecKeychainItemRef *itemRef)
{
	SecKeychainAttribute attributes[2] = {
		{ kSecServiceItemAttr, serviceName != NULL ? serviceNameLength : 0, (void *)serviceName },
		{ kSecAccountItemAttr, accountName != NULL ? accountNameLength : 0, (void *)accountName },
	};
	SecKeychainAttributeList list = { 2, attributes };
	return SecKeychainItemCreateFromContent(kSecGenericPasswordItemClass, &list, passwordLength, passwordData, keychain, NULL, itemRef);
}

OSStatus SecKeychainFindGenericPassword(CFTypeRef keychainOrArray, UInt32 serviceNameLength, const char *serviceName,
	UInt32 accountNameLength, const char *accountName, UInt32 *passwordLength, void **passwordData,
	SecKeychainItemRef *itemRef)
{
	// a name that is not given matches any
	SecKeychainAttribute attributes[2];
	SecKeychainAttributeList list = { 0, attributes };
	if (serviceName != NULL)
		attributes[list.count++] = (SecKeychainAttribute) { kSecServiceItemAttr, serviceNameLength, (void *)serviceName };
	if (accountName != NULL)
		attributes[list.count++] = (SecKeychainAttribute) { kSecAccountItemAttr, accountNameLength, (void *)accountName };

	SecKeychainSearchRef search = NULL;
	OSStatus status = SecKeychainSearchCreateFromAttributes(keychainOrArray, kSecGenericPasswordItemClass, &list, &search);
	if (status != errSecSuccess)
		return status;
	SecKeychainItemRef item = NULL;
	status = SecKeychainSearchCopyNext(search, &item);
	CFRelease(search);
	if (status != errSecSuccess)
		return status;
	if (passwordData != NULL) {
		status = SecKeychainItemCopyContent(item, NULL, NULL, passwordLength, passwordData);
		if (status != errSecSuccess) {
			CFRelease(item);
			return status;
		}
	}
	if (itemRef != NULL)
		*itemRef = item;
	else
		CFRelease(item);
	return errSecSuccess;
}
