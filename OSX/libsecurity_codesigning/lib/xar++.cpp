/*
 * Copyright (c) 2011-2012 Apple Inc. All Rights Reserved.
 * 
 * @APPLE_LICENSE_HEADER_START@
 * 
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this
 * file.
 * 
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 * 
 * @APPLE_LICENSE_HEADER_END@
 */

//
// xar++ - interface to XAR-format archive files
//
#include "xar++.h"
#include "notarization.h"
#include <security_utilities/cfutilities.h>
#include <Security/Security.h>
#include <Security/CMSDecoder.h>
#include <CommonCrypto/CommonDigest.h>


namespace Security {
namespace CodeSigning {


Xar::Xar(const char *path)
{
	mXar = 0;
	mSigCMS = 0;
	mSigClassic = 0;
	if (path)
		open(path);
}

void Xar::open(const char *path)
{
	if ((mXar = ::xar_open(path, READ)) == NULL)
	    return;

	mPath = std::string(path);
    
	xar_signature_t sig = ::xar_signature_first(mXar);
	// read signatures until we find a CMS signature
	while (sig && mSigCMS == NULL) {
		const char *type = ::xar_signature_type(sig);
		if (strcmp(type, "CMS") == 0) {
			mSigCMS = sig;
		} else if (strcmp(type, "RSA") == 0) {
			mSigClassic = sig;
		}
		sig = ::xar_signature_next(sig);
	}
}

Xar::~Xar()
{
	if (mXar)
		::xar_close(mXar);
}

static CFArrayRef copyCertChainFromSignature(xar_signature_t sig)
{
	unsigned count = xar_signature_get_x509certificate_count(sig);
	CFRef<CFMutableArrayRef> certs = makeCFMutableArray(0);
	for (unsigned ix = 0; ix < count; ix++) {
		const uint8_t *data;
		uint32_t length;
		if (xar_signature_get_x509certificate_data(sig, ix, &data, &length) == 0) {
			CFTempData cdata(data, length);
			CFRef<SecCertificateRef> cert = SecCertificateCreateWithData(NULL, cdata);
			CFArrayAppendValue(certs, cert.get());
		}
	}
	return certs.yield();
}

CFArrayRef Xar::copyCertChain()
{
	if (mSigCMS)
		return copyCertChainFromSignature(mSigCMS);
	else if (mSigClassic)
		return copyCertChainFromSignature(mSigClassic);
	return NULL;
}

// The checksum computed when the archive was opened, not the copy in the archive
CFDataRef Xar::copyTOCChecksum()
{
	size_t length = 0;
	void *checksum = xar_get_toc_checksum(mXar, &length);

	return checksum ? makeCFDataMalloc(checksum, length) : NULL;
}

CFDataRef Xar::copySignature(xar_signature_t sig)
{
	uint8_t *data = NULL;
	uint32_t length = 0;

	if (xar_signature_copy_signed_data(sig, NULL, NULL, &data, &length, NULL) != 0)
		return NULL;
	return makeCFDataMalloc(data, length);
}

// A PKCS #1 signature of the checksum
bool Xar::classicSignatureIsValid(CFDataRef checksum, SecCertificateRef leaf)
{
	SecKeyAlgorithm algorithm;

	switch (CFDataGetLength(checksum)) {
		case CC_SHA1_DIGEST_LENGTH:
			algorithm = kSecKeyAlgorithmRSASignatureDigestPKCS1v15SHA1;
			break;
		case CC_SHA256_DIGEST_LENGTH:
			algorithm = kSecKeyAlgorithmRSASignatureDigestPKCS1v15SHA256;
			break;
		default:
			return false;
	}

	CFRef<CFDataRef> signature = copySignature(mSigClassic);
	CFRef<SecKeyRef> key = SecCertificateCopyKey(leaf);
	return signature && key && SecKeyVerifySignature(key, algorithm, checksum, signature, NULL);
}

// The room for a CMS signature is usually larger than the signature. Its length is in the first bytes (X.690, 8.1.3).
static size_t cmsLength(const uint8_t *der, size_t size)
{
	if (size < 2 || der[1] == 0x80)
		return size;		// no definite length

	size_t header = 2, length = der[1];
	if (length & 0x80) {
		size_t count = length & 0x7f;
		if (count > 4 || count > size - 2)
			return size;
		length = 0;
		for (size_t n = 0; n < count; n++)
			length = length << 8 | der[2 + n];
		header += count;
	}
	return length <= size - header ? header + length : size;
}

// A detached CMS signature (RFC 5652) whose content is the checksum
bool Xar::cmsSignatureIsValid(CFDataRef checksum, SecCertificateRef leaf)
{
	CFRef<CFDataRef> signature = copySignature(mSigCMS);
	CFRef<CMSDecoderRef> decoder;
	CFRef<SecPolicyRef> policy = SecPolicyCreateBasicX509();
	CFRef<SecCertificateRef> signer;
	CMSSignerStatus status = kCMSSignerUnsigned;
	size_t signers = 0;

	if (!signature || CMSDecoderCreate(&decoder.aref()) != errSecSuccess)
		return false;
	const UInt8 *bytes = CFDataGetBytePtr(signature);
	// The caller evaluates the certificates. They are the ones in the table of contents, so the signer has to be their first.
	return CMSDecoderUpdateMessage(decoder, bytes, cmsLength(bytes, CFDataGetLength(signature))) == errSecSuccess
		&& CMSDecoderSetDetachedContent(decoder, checksum) == errSecSuccess
		&& CMSDecoderFinalizeMessage(decoder) == errSecSuccess
		&& CMSDecoderGetNumSigners(decoder, &signers) == errSecSuccess && signers > 0
		&& CMSDecoderCopySignerStatus(decoder, 0, policy, false, &status, NULL, NULL) == errSecSuccess
		&& status == kCMSSignerValid
		&& CMSDecoderCopySignerCert(decoder, 0, &signer.aref()) == errSecSuccess
		&& signer && CFEqual(signer, leaf);
}

bool Xar::signatureIsValid()
{
	CFRef<CFArrayRef> certs = copyCertChain();
	CFRef<CFDataRef> checksum = copyTOCChecksum();

	if (!certs || CFArrayGetCount(certs) == 0 || !checksum)
		return false;
	SecCertificateRef leaf = SecCertificateRef(CFArrayGetValueAtIndex(certs, 0));
	// The same choice as in copyCertChain()
	return mSigCMS ? cmsSignatureIsValid(checksum, leaf) : classicSignatureIsValid(checksum, leaf);
}

void Xar::registerStapledNotarization()
{
	registerStapledTicketInPackage(mPath);
}

CFDataRef Xar::createPackageChecksum()
{
	xar_signature_t sig = NULL;

	// Always prefer a CMS signature to a class signature and return early
	// if no appropriate signature has been found.
	if (mSigCMS) {
		sig = mSigCMS;
	} else if (mSigClassic) {
		sig = mSigClassic;
	} else {
		return NULL;
	}

	// What is signed is the checksum of the table of contents, which we use as an identifying hash.
	// The one the xar names has to be the one of the table of contents that was opened.
	uint8_t *data = NULL;
	uint32_t length = 0;
	if (xar_signature_copy_signed_data(sig, &data, &length, NULL, NULL, NULL) != 0) {
		secerror("Unable to extract package hash for package: %s", mPath.c_str());
		return NULL;
	}

	size_t tocLength = 0;
	void *toc = xar_get_toc_checksum(mXar, &tocLength);
	bool same = toc && tocLength == length && memcmp(toc, data, length) == 0;
	free(toc);
	if (!same) {
		secerror("The signed hash is not the one of the package: %s", mPath.c_str());
		free(data);
		// Not NULL: without a checksum nobody asks whether the package was revoked
		MacOSError::throwMe(errSecCSSignatureFailed);
	}

	// xar_signature_copy_signed_data returns malloc'd data that can be used without copying
	// but must be free'd properly later.
	return makeCFDataMalloc(data, length);
}

SecCSDigestAlgorithm Xar::checksumDigestAlgorithm()
{
	int32_t error = 0;
	const char* value = NULL;
	unsigned long size = 0;

	if (mXar == NULL) {
		secerror("Evaluating checksum digest on bad xar: %s", mPath.c_str());
		return kSecCodeSignatureNoHash;
	}

	error = xar_prop_get((xar_file_t)mXar, "checksum/size", &value);
	if (error == -1) {
		secerror("Unable to extract package checksum size: %s", mPath.c_str());
		return kSecCodeSignatureNoHash;
	}

	size = strtoul(value, NULL, 10);
	switch (size) {
		case CC_SHA1_DIGEST_LENGTH:
			return kSecCodeSignatureHashSHA1;
		case CC_SHA256_DIGEST_LENGTH:
			return kSecCodeSignatureHashSHA256;
		case CC_SHA512_DIGEST_LENGTH:
			return kSecCodeSignatureHashSHA512;
		case CC_MD5_DIGEST_LENGTH:
		default:
			return kSecCodeSignatureNoHash;
	}
}

} // end namespace CodeSigning
} // end namespace Security
