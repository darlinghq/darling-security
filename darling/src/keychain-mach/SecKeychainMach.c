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

// The messages of the keychain's Mach transport; see SecKeychainMach.h.

#include "SecKeychainMach.h"
#include <string.h>

// The message for the dictionary; *plist holds the payload until the message was sent
static void buildMessage(SecKeychainMachMessage *message, mach_msg_id_t msgid, CFDictionaryRef dictionary, CFDataRef *plist)
{
	*plist = CFPropertyListCreateData(kCFAllocatorDefault, dictionary, kCFPropertyListBinaryFormat_v1_0, 0, NULL);
	memset(message, 0, sizeof(*message));
	message->header.msgh_bits = MACH_MSGH_BITS_COMPLEX;
	message->header.msgh_size = sizeof(*message);
	message->header.msgh_id = msgid;
	message->body.msgh_descriptor_count = 1;
	message->payload.address = *plist ? (void *)CFDataGetBytePtr(*plist) : NULL;
	message->payload.size = *plist ? (mach_msg_size_t)CFDataGetLength(*plist) : 0;
	message->payload.deallocate = false;
	message->payload.copy = MACH_MSG_VIRTUAL_COPY;
	message->payload.type = MACH_MSG_OOL_DESCRIPTOR;
}

Boolean _SecKeychainMachConsume(mach_msg_header_t *header, CFDictionaryRef *outDictionary)
{
	SecKeychainMachMessage *message = (SecKeychainMachMessage *)header;
	*outDictionary = NULL;
	if (!(header->msgh_bits & MACH_MSGH_BITS_COMPLEX) || header->msgh_size < sizeof(SecKeychainMachMessage) ||
			message->body.msgh_descriptor_count != 1 || message->payload.type != MACH_MSG_OOL_DESCRIPTOR) {
		mach_msg_destroy(header);
		return false;
	}
	CFPropertyListRef plist = NULL;
	if (message->payload.address != NULL && message->payload.size > 0) {
		CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, message->payload.address, message->payload.size, kCFAllocatorNull);
		if (data != NULL) {
			plist = CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, NULL, NULL);
			CFRelease(data);
		}
	}
	if (message->payload.address != NULL)
		vm_deallocate(mach_task_self(), (vm_address_t)message->payload.address, message->payload.size);
	message->payload.address = NULL;
	message->payload.size = 0;
	if (plist == NULL || CFGetTypeID(plist) != CFDictionaryGetTypeID()) {
		if (plist != NULL)
			CFRelease(plist);
		mach_msg_destroy(header);
		return false;
	}
	*outDictionary = (CFDictionaryRef)plist;
	return true;
}

kern_return_t _SecKeychainMachReply(mach_msg_header_t *request, CFDictionaryRef reply)
{
	mach_port_t replyPort = request->msgh_remote_port;
	if (replyPort == MACH_PORT_NULL)
		return KERN_INVALID_ARGUMENT;
	SecKeychainMachMessage message;
	CFDataRef plist;
	buildMessage(&message, request->msgh_id + SEC_KEYCHAIN_MACH_REPLY_OFFSET, reply, &plist);
	message.header.msgh_bits |= MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(request->msgh_bits), 0);
	message.header.msgh_remote_port = replyPort;
	request->msgh_remote_port = MACH_PORT_NULL;
	// a client that does not wait for its reply must not hold the service up
	kern_return_t kr = mach_msg(&message.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(message), 0, MACH_PORT_NULL, 1000, MACH_PORT_NULL);
	if (kr != MACH_MSG_SUCCESS)
		mach_port_deallocate(mach_task_self(), replyPort);
	if (plist != NULL)
		CFRelease(plist);
	return kr;
}

CFDictionaryRef _SecKeychainMachCall(mach_port_t service, CFDictionaryRef request, mach_msg_timeout_t timeoutMs)
{
	// a reply port of its own for every call: a reply that comes after the timeout cannot be taken for a later one's
	mach_port_t replyPort = MACH_PORT_NULL;
	if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &replyPort) != KERN_SUCCESS)
		return NULL;
	SecKeychainMachMessage message;
	CFDataRef plist;
	buildMessage(&message, SEC_KEYCHAIN_MACH_MSGID, request, &plist);
	message.header.msgh_bits |= MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
	message.header.msgh_remote_port = service;
	message.header.msgh_local_port = replyPort;
	kern_return_t kr = mach_msg(&message.header, MACH_SEND_MSG | MACH_SEND_TIMEOUT, sizeof(message), 0, MACH_PORT_NULL, timeoutMs, MACH_PORT_NULL);
	if (plist != NULL)
		CFRelease(plist);

	CFDictionaryRef reply = NULL;
	if (kr == MACH_MSG_SUCCESS) {
		SecKeychainMachReceived received;
		kr = mach_msg(&received.message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(received), replyPort, timeoutMs, MACH_PORT_NULL);
		if (kr == MACH_MSG_SUCCESS) {
			if (received.message.header.msgh_id == SEC_KEYCHAIN_MACH_MSGID + SEC_KEYCHAIN_MACH_REPLY_OFFSET)
				_SecKeychainMachConsume(&received.message.header, &reply);
			else
				mach_msg_destroy(&received.message.header);
		}
	}
	mach_port_mod_refs(mach_task_self(), replyPort, MACH_PORT_RIGHT_RECEIVE, -1);
	return reply;
}
