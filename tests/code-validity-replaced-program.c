// Security framework: SecCodeCheckValidity of a process whose program file was
// replaced after it started.
//
// The file has to be the code that the process runs. For a process that was
// signed when it started, its recorded code directory hash shows that. A
// process that was not signed has no recorded hash, and must not be taken for
// valid because the file that is at its path now is.
//
// The test starts copies of itself, replaces their files with validly signed
// ones and checks the processes by process id.
//
// Build without a signature and run in an empty directory:
//   clang code-validity-replaced-program.c -framework Security -framework CoreFoundation -o t
//   ./t <directory>
// Prints ok or FAIL lines; exit status 0 on success. The cases for signed
// programs were observed on macOS 26.7.3 (arm64). A Mac with Apple silicon does
// not run unsigned programs, so those cases are skipped if this one is signed.
#include <Security/Security.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
static int failures;

static OSStatus check_file(const char* path) {
	CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8*)path, strlen(path), false);
	SecStaticCodeRef code = NULL;
	OSStatus status = SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code);
	if (status == errSecSuccess) {
		status = SecStaticCodeCheckValidity(code, kSecCSDefaultFlags, NULL);
		CFRelease(code);
	}
	CFRelease(url);
	return status;
}

static OSStatus check_process(pid_t pid) {
	CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &pid);
	const void* key = kSecGuestAttributePid;
	const void* value = number;
	CFDictionaryRef attributes = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	SecCodeRef code = NULL;
	OSStatus status = SecCodeCopyGuestWithAttributes(NULL, attributes, kSecCSDefaultFlags, &code);
	if (status == errSecSuccess) {
		status = SecCodeCheckValidity(code, kSecCSDefaultFlags, NULL);
		CFRelease(code);
	}
	CFRelease(attributes);
	CFRelease(number);
	return status;
}

static void expect(const char* name, OSStatus got, OSStatus wanted) {
	printf("%s: %s: %d", got == wanted ? "ok" : "FAIL", name, (int)got);
	printf(got == wanted ? "\n" : ", not %d\n", (int)wanted);
	failures += got != wanted;
}

static void run(const char* command) {
	if (system(command) != 0) {
		printf("cannot set up the test: %s\n", command);
		exit(2);
	}
}

// runs a copy of `file` as ./program; it says on its standard output when it has started
static pid_t start(const char* file) {
	char command[64], ready;
	int fds[2];
	pid_t pid;
	posix_spawn_file_actions_t actions;
	char* arguments[] = { "./program", "--wait", NULL };
	snprintf(command, sizeof(command), "cp %s new && mv -f new program", file);
	run(command);
	pipe(fds);
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, fds[1], 1);
	int error = posix_spawn(&pid, "./program", &actions, NULL, arguments, environ);
	close(fds[1]);
	if (error != 0 || read(fds[0], &ready, 1) != 1) {
		printf("cannot start %s\n", file);
		exit(2);
	}
	posix_spawn_file_actions_destroy(&actions);
	close(fds[0]);
	return pid;
}

static void stop(pid_t pid) {
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
}

int main(int argc, char** argv) {
	char program[4096];

	if (argc == 2 && strcmp(argv[1], "--wait") == 0) {
		alarm(60);
		write(1, "", 1);
		for (;;)
			pause();
	}
	if (argc != 2 || !realpath(argv[0], program) || chdir(argv[1]) != 0) {
		fprintf(stderr, "usage: %s <empty directory>\n", argv[0]);
		return 2;
	}
	setenv("PROGRAM", program, 1);
	run("cp \"$PROGRAM\" original && cp original one && cp original two &&"
	    "codesign -f -s - -i org.test.one one 2> /dev/null && codesign -f -s - -i org.test.two two 2> /dev/null");

	pid_t pid = start("one");
	expect("a signed program", check_process(pid), errSecSuccess);
	run("cp two new && mv -f new program");
	expect("the other signed program", check_file("program"), errSecSuccess);
	expect("another signed program in the place of a signed one", check_process(pid), errSecCSStaticCodeChanged);
	stop(pid);

	if (check_file("original") != errSecCSUnsigned) {
		printf("skipped: unsigned programs\n");
	} else {
		pid = start("original");
		expect("an unsigned program", check_process(pid), errSecCSUnsigned);
		run("cp one new && mv -f new program");
		expect("a signed program in the place of an unsigned one", check_process(pid), errSecCSGuestInvalid);
		stop(pid);
	}
	printf(failures ? "%d failures\n" : "PASSED\n", failures);
	return failures != 0;
}
