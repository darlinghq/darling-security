/*
 * Copyright (C) 2027 Lubos Dolezel
 *
 * SecStaticCodeCheckValidity of a signed framework whose Info.plist names no executable. The fixture, built by
 * generic-framework/make.sh, is signed by Apple's codesign; the test changes copies of it. The expected codes are
 * those of macOS 10.14.4 and 26.7.3.
 *
 *   t <directory that holds Outer.framework>
 */

#include <Security/Security.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define V "case/Outer.framework/Versions/A/"
#define I V "Frameworks/Inner.framework/Versions/A/"

static OSStatus check(const char* path, SecCSFlags flags)
{
	CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*) path, strlen(path), true);
	SecStaticCodeRef code = NULL;
	OSStatus status = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
	if (status == errSecSuccess) {
		status = SecStaticCodeCheckValidity(code, flags, NULL);
		CFRelease(code);
	}
	CFRelease(url);
	return status;
}

static const struct { const char* name; const char* change; } cases[] = {
	{ "unchanged", ":" },
	{ "changed Info.plist", "sed -i.bak s/tests.outer/tests.other/ " V "Resources/Info.plist && rm " V "Resources/Info.plist.bak" },
	{ "removed Info.plist", "rm " V "Resources/Info.plist" },
	{ "changed resource", "echo changed > " V "Resources/sealed.txt" },
	{ "added resource", "echo added > " V "Resources/added.txt" },
	{ "removed resource", "rm " V "Resources/sealed.txt" },
	{ "changed binary", "echo x >> " V "Outer" },
	{ "added file beside the binary", "echo x > " V "extra" },
	{ "changed nested resource", "echo changed > " I "Resources/sealed.txt" },
	{ "added nested resource", "echo added > " I "Resources/added.txt" },
	{ "changed nested Info.plist", "sed -i.bak s/tests.inner/tests.other/ " I "Resources/Info.plist && rm " I "Resources/Info.plist.bak" },
	{ "removed nested framework", "rm -rf " V "Frameworks/Inner.framework" },
};

static const struct { const char* name; const char* path; } paths[] = {
	{ "framework", "case/Outer.framework" },
	{ "version", "case/Outer.framework/Versions/A" },
};

static const struct { const char* name; SecCSFlags flags; } checks[] = {
	{ "default", kSecCSDefaultFlags },
	{ "strict, nested", kSecCSStrictValidate | kSecCSCheckNestedCode | kSecCSCheckAllArchitectures },
};

#include "generic-framework/expected.h"

int main(int argc, char** argv)
{
	int failures = 0, n = 0;
	char command[4096];

	if (argc != 2)
		return 2;
	setenv("FIXTURE", argv[1], 1);
	char work[] = "/tmp/generic-framework-XXXXXX";
	system("mkdir -p /tmp");
	if (!mkdtemp(work) || system("true") != 0)
		return 2;
	char source[4096];
	if (!realpath(argv[1], source) || chdir(work) != 0)
		return 2;
	setenv("FIXTURE", source, 1);

	for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
		snprintf(command, sizeof(command), "rm -rf case && mkdir case && cp -R \"$FIXTURE/Outer.framework\" case/ && %s", cases[i].change);
		if (system(command) != 0) {
			printf("FAIL cannot set up: %s\n", cases[i].name);
			return 2;
		}
		for (size_t p = 0; p < sizeof(paths) / sizeof(*paths); p++) {
			for (size_t c = 0; c < sizeof(checks) / sizeof(*checks); c++, n++) {
				int got = (int) check(paths[p].path, checks[c].flags);
#ifdef RECORD
				printf("%d, /* %s, %s, %s */\n", got, cases[i].name, paths[p].name, checks[c].name);
#else
				if (got != expected[n]) {
					printf("FAIL %s, %s, %s: %d, not %d\n", cases[i].name, paths[p].name, checks[c].name, got, expected[n]);
					failures++;
				}
#endif
			}
		}
	}
	system("rm -rf case");
	chdir("/");
	rmdir(work);
#ifndef RECORD
	printf("%s: generic framework signatures\n", failures ? "FAIL" : "PASS");
#endif
	return failures != 0;
}
