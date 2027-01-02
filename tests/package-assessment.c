/*
 * Copyright (C) 2027 Lubos Dolezel
 *
 * SecAssessmentCreate for installing packages that are signed, damaged, or signed with the wrong key. The policy is one of
 * its own: the initial one, and then a rule that allows every package with the root certificate of the test packages.
 * Without that rule the results are those of spctl -a -t install and SecAssessmentCreate on macOS 10.14.4, 26.7.3 and 27.3. With it, a package whose
 * signature is not valid must not be allowed; that was not compared, since it takes a change of the policy of a Mac.
 *
 *   t <signed-packages.tar.gz of darling-installer> <syspolicy.sql>
 */

#include <Security/SecAssessment.h>
#include <Security/Security.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define UNUSABLE "no usable signature"
#define ORIGIN(name) "Darling Test " name

typedef struct {
	const char* package;
	// Without the rule: the code of the error, or the verdict "no" with this source and originator
	OSStatus error;
	const char* source;
	const char* originator;
	// With the rule: allowed, or else the source
	bool allowed;
	const char* ruleSource;
} Case;

static const Case cases[] = {
	{ "rsa", 0, "", ORIGIN("Installer"), true },
	{ "both", 0, "", ORIGIN("Installer"), true },
	{ "cms", 0, "", ORIGIN("Installer"), true },
	{ "cms-sha256", 0, "", ORIGIN("Installer"), true },
	{ "rsa-sha256", 0, "", ORIGIN("Installer"), true },
	{ "reordered", 0, "", ORIGIN("Installer"), true },
	// Whether a certificate is still valid and what it is for is up to the rules
	{ "expired", 0, "", ORIGIN("Expired"), true },
	{ "server", 0, "", ORIGIN("Server"), true },
	// The table of contents is the one that was signed. Whether the files match it is for whoever reads them, as on macOS,
	// where these three get the same answer as the undamaged package.
	{ "payload", 0, "", ORIGIN("Installer"), true },
	{ "truncated", 0, "", ORIGIN("Installer"), true },
	{ "no-file-checksums", 0, "", ORIGIN("Installer"), true },

	{ "wrong-key", 0, "", ORIGIN("Installer"), false, UNUSABLE },
	{ "damaged-rsa", 0, "", ORIGIN("Installer"), false, UNUSABLE },
	{ "damaged-cms", 0, "", ORIGIN("Installer"), false, UNUSABLE },
	{ "other-cms", 0, "", ORIGIN("Installer"), false, UNUSABLE },
	{ "toc-rehashed", 0, "", ORIGIN("Installer"), false, UNUSABLE },
	{ "toc-rehashed-cms", 0, "", ORIGIN("Installer"), false, UNUSABLE },
	{ "far-checksum", 0, "", ORIGIN("Installer"), false, UNUSABLE },

	{ "alone", 0, "", ORIGIN("Alone"), false, "" },
	{ "leaf-only", CSSMERR_TP_NOT_TRUSTED },
	{ "no-certificates", errSecParam },
	// These do not open as archives
	{ "toc", 0, UNUSABLE, "", false, UNUSABLE },
	{ "no-toc-checksum", 0, UNUSABLE, "", false, UNUSABLE },
	{ "unsigned", 0, UNUSABLE, "", false, UNUSABLE },
	{ "unsigned-payload", 0, UNUSABLE, "", false, UNUSABLE },
};

static int failures;

static void fail(const char* what)
{
	printf("FAIL %s\n", what);
	exit(1);
}

static void string(CFDictionaryRef dict, CFStringRef key, char out[256])
{
	CFStringRef value = dict ? CFDictionaryGetValue(dict, key) : NULL;
	if (!value || !CFStringGetCString(value, out, 256, kCFStringEncodingUTF8))
		out[0] = 0;
}

static void check(const Case* c, bool rule)
{
	char path[64], source[256], originator[256];
	const void *key = kSecAssessmentContextKeyOperation, *value = kSecAssessmentOperationTypeInstall;
	CFDictionaryRef context = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFErrorRef error = NULL;
	OSStatus code = 0;
	bool allowed = false;

	snprintf(path, sizeof(path), "%s.pkg", c->package);
	CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*) path, strlen(path), false);
	// In this process, and even if assessments are switched off
	const SecAssessmentFlags flags = kSecAssessmentFlagDirect | kSecAssessmentFlagEnforce | kSecAssessmentFlagRequestOrigin;
	SecAssessmentRef assessment = SecAssessmentCreate(url, flags, context, &error);
	source[0] = originator[0] = 0;
	if (assessment) {
		CFDictionaryRef result = SecAssessmentCopyResult(assessment, flags, &error);
		if (!result)
			fail("SecAssessmentCopyResult");
		allowed = CFDictionaryGetValue(result, kSecAssessmentAssessmentVerdict) == kCFBooleanTrue;
		string(CFDictionaryGetValue(result, kSecAssessmentAssessmentAuthority), kSecAssessmentAssessmentSource, source);
		string(result, kSecAssessmentAssessmentOriginator, originator);
		CFRelease(result);
		CFRelease(assessment);
	} else {
		code = error ? (OSStatus) CFErrorGetCode(error) : -1;
	}

	const char* wantSource = c->error ? "" : !rule ? c->source : c->allowed ? "Test" : c->ruleSource;
	const bool good = code == c->error && allowed == (rule && c->allowed) && strcmp(source, wantSource) == 0
			&& strcmp(originator, c->originator ?: "") == 0;
	printf("%s %s%s: error %d, %s, source '%s', originator '%s'\n", good ? "ok  " : "FAIL", c->package, rule ? " with the rule" : "",
			(int) code, allowed ? "allowed" : "not allowed", source, originator);
	failures += !good;
	CFRelease(context);
	CFRelease(url);
}

static void execute(sqlite3* db, const char* sql)
{
	char* error = NULL;
	if (sqlite3_exec(db, sql, NULL, NULL, &error) != SQLITE_OK)
		fail(error ?: "sqlite3_exec");
}

static char* contents(const char* path)
{
	FILE* f = fopen(path, "r");
	static char text[65536];
	if (!f)
		fail(path);
	text[fread(text, 1, sizeof(text) - 1, f)] = 0;
	fclose(f);
	return text;
}

// The root certificate is in root.pem; rules name it by its SHA-1 hash
static void addRule(sqlite3* db)
{
	char hash[64] = "", sql[512];
	FILE* f = popen("/usr/bin/openssl x509 -in root.pem -noout -fingerprint -sha1 | sed 's/.*=//' | tr -d ':\\n'", "r");
	if (!f || !fgets(hash, sizeof(hash), f) || strlen(hash) != 40)
		fail("the hash of the root certificate");
	pclose(f);
	snprintf(sql, sizeof(sql), "INSERT INTO authority (type, allow, priority, label, requirement)"
			" VALUES (2, 1, 1, 'Test', 'certificate root = H\"%s\"')", hash);
	execute(db, sql);
}

int main(int argc, char** argv)
{
	char directory[] = "/tmp/package-assessment.XXXXXX", command[2048];
	sqlite3* db;

	if (argc != 3)
		fail("arguments");
	char* sql = contents(argv[2]);
	if (!mkdtemp(directory))
		fail("mkdtemp");
	snprintf(command, sizeof(command), "tar xzf '%s' -C %s", argv[1], directory);
	if (system(command) != 0 || chdir(directory) != 0 || system("sh ./far-checksum.sh 2>/dev/null") != 0)
		fail("the packages");

	setenv("SYSPOLICYDATABASE", "policy", 1);
	if (sqlite3_open("policy", &db) != SQLITE_OK)
		fail("sqlite3_open");
	execute(db, sql);
	for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++)
		check(&cases[i], false);
	addRule(db);
	for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++)
		check(&cases[i], true);
	sqlite3_close(db);

	snprintf(command, sizeof(command), "rm -rf %s", directory);
	system(command);
	puts(failures ? "FAILED" : "PASS");
	return failures != 0;
}
