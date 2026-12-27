// Security framework: SecStaticCodeCheckValidity of a bundle whose resources
// are not those that were sealed.
//
// Resources on the root volume are exempt from the check, because on macOS
// that volume is sealed: the system finds a change to any file on it by
// itself. A root volume without a seal gives no such guarantee, and there a
// changed, missing or added resource has to be found like on every other
// volume. <sys/attr.h> has the seal as VOL_CAP_FMT_SEALED.
//
// The test makes a bundle, signs it with codesign, changes copies of it and
// checks each copy with the flags callers commonly use. It also runs the
// program of each copy, which checks itself: SecCodeCheckValidity does not look
// at resources, a check of its static code does.
//
// Build and run in an empty directory. Only one on the root volume shows the
// exemption; the first line of the output says whether it is:
//   clang static-code-resources.c -framework Security -framework CoreFoundation -o t
//   ./t <directory>
// Prints ok or FAIL lines; exit status 0 on success. Expected values observed
// on macOS 26.7.3 (arm64), where the directory is on the data volume.
#include <Security/Security.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

static int failures;

static OSStatus check_path(const char* path, SecCSFlags flags) {
	CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*)path, strlen(path), true);
	SecStaticCodeRef code = NULL;
	OSStatus status = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
	if (status == errSecSuccess) {
		status = SecStaticCodeCheckValidity(code, flags, NULL);
		CFRelease(code);
	}
	CFRelease(url);
	return status;
}

// what the program of a bundle does: exit status 0 if its running code is valid, plus 1 if its static code is refused
static int check_self(void) {
	SecCodeRef self = NULL;
	SecStaticCodeRef code = NULL;
	if (SecCodeCopySelf(kSecCSDefaultFlags, &self) || SecCodeCheckValidity(self, kSecCSDefaultFlags, NULL) ||
	    SecCodeCopyStaticCode(self, kSecCSDefaultFlags, &code))
		return 2;
	OSStatus status = SecStaticCodeCheckValidity(code, kSecCSDefaultFlags, NULL);
	return status == errSecSuccess ? 0 : status == errSecCSBadResource ? 1 : 3;
}

static void expect(const char* name, const char* what, int got, int wanted) {
	printf("%s: %s, %s: %d", got == wanted ? "ok" : "FAIL", name, what, got);
	printf(got == wanted ? "\n" : ", not %d\n", wanted);
	failures += got != wanted;
}

static void run(const char* command) {
	if (system(command) != 0) {
		printf("cannot set up the test: %s\n", command);
		exit(2);
	}
}

int main(int argc, char** argv) {
	static const struct { const char* name; SecCSFlags flags; } checks[] = {
		{ "default flags", kSecCSDefaultFlags },
		{ "strict", kSecCSStrictValidate },
		{ "nested code", kSecCSCheckNestedCode },
		{ "all architectures", kSecCSCheckAllArchitectures },
		{ "strict, nested code, all architectures", kSecCSStrictValidate | kSecCSCheckNestedCode | kSecCSCheckAllArchitectures },
	};
	static const struct { const char* name; const char* change; bool valid; } cases[] = {
		{ "unchanged", ":", true },
		{ "changed resource", "echo changed > case.bundle/Contents/Resources/sealed.txt", false },
		{ "missing resource", "rm case.bundle/Contents/Resources/sealed.txt", false },
		{ "added resource", "echo added > case.bundle/Contents/Resources/added.txt", false },
		{ "changed link", "ln -sfh /etc/hosts case.bundle/Contents/Resources/link", false },
		{ "missing optional resource", "rm case.bundle/Contents/Resources/en.lproj/optional.txt", true },
	};

	if (argc == 2 && strcmp(argv[1], "--self") == 0)
		return check_self();
	if (argc != 2) {
		fprintf(stderr, "usage: %s <empty directory>\n", argv[0]);
		return 2;
	}
	char program[4096];
	struct statfs volume;
	if (!realpath(argv[0], program) || chdir(argv[1]) != 0 || statfs(".", &volume) != 0) {
		perror(argv[1]);
		return 2;
	}
	printf("%s is %son the root volume\n", argv[1], volume.f_flags & MNT_ROOTFS ? "" : "not ");

	setenv("PROGRAM", program, 1);
	run("mkdir -p good.bundle/Contents/MacOS good.bundle/Contents/Resources/en.lproj && cp \"$PROGRAM\" good.bundle/Contents/MacOS/main &&"
	    "echo sealed > good.bundle/Contents/Resources/sealed.txt && echo optional > good.bundle/Contents/Resources/en.lproj/optional.txt &&"
	    "ln -s sealed.txt good.bundle/Contents/Resources/link &&"
	    "echo '<plist version=\"1.0\"><dict><key>CFBundleIdentifier</key><string>org.test.resources</string>"
	    "<key>CFBundleExecutable</key><string>main</string></dict></plist>' > good.bundle/Contents/Info.plist &&"
	    "codesign -f -s - good.bundle 2> /dev/null");
	for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
		run("rm -rf case.bundle && cp -R good.bundle case.bundle");
		run(cases[i].change);
		for (size_t j = 0; j < sizeof(checks) / sizeof(*checks); ++j)
			expect(cases[i].name, checks[j].name, check_path("case.bundle", checks[j].flags), cases[i].valid ? errSecSuccess : errSecCSBadResource);
		expect(cases[i].name, "no resources", check_path("case.bundle", kSecCSDoNotValidateResources), errSecSuccess);
		int status = system("./case.bundle/Contents/MacOS/main --self");
		expect(cases[i].name, "a running program and its static code", WIFEXITED(status) ? WEXITSTATUS(status) : -1, cases[i].valid ? 0 : 1);
	}
	printf(failures ? "%d failures\n" : "PASSED\n", failures);
	return failures != 0;
}
