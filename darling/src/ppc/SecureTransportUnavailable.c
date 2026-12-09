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

// The Secure Transport functions of the ppc slice of Security, which has no TLS implementation yet. Each reports
// errSecUnimplemented (SecBase.h: the function or operation is not implemented), so that a program that asks for a TLS
// connection (CFNetwork does, for https) gets an error from the call instead of the image failing to load because the
// symbol is missing. Secure Transport's functions all return an OSStatus, and a function that ignores its arguments is
// callable with any list of them.

#include <Security/SecBase.h>

#define SECURE_TRANSPORT_UNAVAILABLE(name) OSStatus name() { return errSecUnimplemented; }

SECURE_TRANSPORT_UNAVAILABLE(SSLClose)
SECURE_TRANSPORT_UNAVAILABLE(SSLCopyPeerTrust)
SECURE_TRANSPORT_UNAVAILABLE(SSLDisposeContext)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetCertificate)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetClientCertificateState)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetNegotiatedCipher)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetNegotiatedProtocolVersion)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetPeerCertificates)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetPeerID)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetProtocolVersion)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetProtocolVersionEnabled)
SECURE_TRANSPORT_UNAVAILABLE(SSLGetSessionState)
SECURE_TRANSPORT_UNAVAILABLE(SSLHandshake)
SECURE_TRANSPORT_UNAVAILABLE(SSLNewContext)
SECURE_TRANSPORT_UNAVAILABLE(SSLRead)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetAllowsAnyRoot)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetAllowsExpiredCerts)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetAllowsExpiredRoots)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetCertificate)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetConnection)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetEnableCertVerify)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetIOFuncs)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetPeerDomainName)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetPeerID)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetProtocolVersion)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetProtocolVersionEnabled)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetProtocolVersionMax)
SECURE_TRANSPORT_UNAVAILABLE(SSLSetProtocolVersionMin)
SECURE_TRANSPORT_UNAVAILABLE(SSLWrite)
