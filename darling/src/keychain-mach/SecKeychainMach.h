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

// A plain Mach transport to the keychain, for code without XPC.
//
// Code of Mac OS X 10.4 and 10.5 (the ppc slice of Security) cannot run the keychain code of the other slices,
// so its keychain calls ask secd, which runs them with that code, over plain Mach messages:
//
// - a request goes to the Mach service SEC_KEYCHAIN_MACH_SERVICE_NAME with a send-once reply right; the reply
//   has the request's message ID plus SEC_KEYCHAIN_MACH_REPLY_OFFSET;
// - each message carries one out-of-line binary property list, a dictionary, which reads the same in either
//   byte order;
// - attribute values travel as the bytes the API takes; the 32-bit integer attributes are in the byte order the
//   request names (SEC_KEYCHAIN_KEY_BIG_ENDIAN), and the service converts them with the attribute formats of the
//   keychain schema (SecKeychainAttributeInfoForItemID).
//
// The operations:
// - SEC_KEYCHAIN_OP_SEARCH takes the item class and the attributes to match, and answers with the matching items
//   of the default search list: the class, every attribute of the class's schema and the data of each, or the
//   status the data could not be read with;
// - SEC_KEYCHAIN_OP_ADD takes the item class, its attributes and its data, adds the item to the default keychain,
//   and answers with the item as a search does.

#ifndef SEC_KEYCHAIN_MACH_H
#define SEC_KEYCHAIN_MACH_H

#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>

#define SEC_KEYCHAIN_MACH_SERVICE_NAME "com.apple.secd.keychain.mach"
#define SEC_KEYCHAIN_MACH_MSGID 0x4b434800 // 'KCH\0'
#define SEC_KEYCHAIN_MACH_REPLY_OFFSET 100

#define SEC_KEYCHAIN_OP_SEARCH 1
#define SEC_KEYCHAIN_OP_ADD 2

// request
#define SEC_KEYCHAIN_KEY_OP CFSTR("op")                 // number
#define SEC_KEYCHAIN_KEY_BIG_ENDIAN CFSTR("big-endian") // boolean: the byte order of the client
#define SEC_KEYCHAIN_KEY_CLASS CFSTR("class")           // number: SecItemClass
#define SEC_KEYCHAIN_KEY_ATTRIBUTES CFSTR("attributes") // array of attribute dictionaries
// and for SEC_KEYCHAIN_OP_ADD, SEC_KEYCHAIN_KEY_DATA
// reply
#define SEC_KEYCHAIN_KEY_STATUS CFSTR("status")         // number: OSStatus
#define SEC_KEYCHAIN_KEY_ITEMS CFSTR("items")           // array of item dictionaries (SEC_KEYCHAIN_OP_SEARCH)
#define SEC_KEYCHAIN_KEY_ITEM CFSTR("item")             // item dictionary (SEC_KEYCHAIN_OP_ADD)
// item: SEC_KEYCHAIN_KEY_CLASS, SEC_KEYCHAIN_KEY_ATTRIBUTES and
#define SEC_KEYCHAIN_KEY_DATA CFSTR("data")             // data
#define SEC_KEYCHAIN_KEY_DATA_STATUS CFSTR("data-status") // number: OSStatus, when there is no data
// attribute
#define SEC_KEYCHAIN_KEY_TAG CFSTR("tag")               // number: SecKeychainAttrType
#define SEC_KEYCHAIN_KEY_VALUE CFSTR("value")           // data

#define SEC_KEYCHAIN_MACH_HIDDEN __attribute__((visibility("hidden")))

// Sends the request and waits for the reply (NULL when there is none within timeoutMs)
SEC_KEYCHAIN_MACH_HIDDEN CFDictionaryRef _SecKeychainMachCall(mach_port_t service, CFDictionaryRef request, mach_msg_timeout_t timeoutMs);
// Takes the dictionary out of a received message (the message's resources are released); false for a malformed one
SEC_KEYCHAIN_MACH_HIDDEN Boolean _SecKeychainMachConsume(mach_msg_header_t *header, CFDictionaryRef *outDictionary);
// Answers the request whose header is given (its reply right is used up)
SEC_KEYCHAIN_MACH_HIDDEN kern_return_t _SecKeychainMachReply(mach_msg_header_t *request, CFDictionaryRef reply);

typedef struct {
	mach_msg_header_t header;
	mach_msg_body_t body;
	mach_msg_ool_descriptor_t payload;
} SecKeychainMachMessage;

typedef struct {
	SecKeychainMachMessage message;
	mach_msg_max_trailer_t trailer;
} SecKeychainMachReceived;

#endif
