// Copyright (C) 2026 Lubos Dolezel
//
// Security framework, login keychain on first use with HOME unset. The home
// directory then comes from the passwd entry, as the keychain paths do; it is
// only used when it is an absolute path. A rootless Darling prefix runs the
// user's processes with euid 0, which must not stop the set up either.
//
//   login-keychain-unset-home PATH-TO-login-keychain-unset-home-pw.dylib
//
// Each case runs in a child process with HOME unset and the inserted library
// giving getpwuid a chosen pw_dir, so the user's own keychain is never
// touched. Prints PASSED or FAIL lines; exit status 0 on success.
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <ftw.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <Security/Security.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %d: %s\n", __LINE__, #cond); g_failures++; } } while (0)

static const char *g_self;
static const char *g_dylib;

// Child: SecKeychainCopyDefault with HOME unset. With a usable passwd home it
// is the login keychain there; otherwise it must only not crash (the parent
// checks that nothing was created).
static void child(const char *expect_home)
{
	unsetenv("HOME");
	// The inserted library must be in effect, or the case tests nothing.
	const char *want = getenv("LOGIN_KC_PW_DIR");
	struct passwd *pw = getpwuid(getuid());
	CHECK(pw && (strcmp(want, "(null)") == 0 ? pw->pw_dir == NULL : pw->pw_dir && strcmp(pw->pw_dir, want) == 0));
	SecKeychainRef kc = NULL;
	OSStatus st = SecKeychainCopyDefault(&kc);
	printf("pw_dir=%s SecKeychainCopyDefault: %d\n", getenv("LOGIN_KC_PW_DIR"), (int) st);
	if (*expect_home) {
		CHECK(st == errSecSuccess && kc);
		char expect[PATH_MAX], got[PATH_MAX], real_expect[PATH_MAX], real_got[PATH_MAX];
		snprintf(expect, sizeof(expect), "%s/Library/Keychains/login.keychain-db", expect_home);
		UInt32 len = sizeof(got) - 1;
		CHECK(kc && SecKeychainGetPath(kc, &len, got) == errSecSuccess);
		got[len < sizeof(got) ? len : sizeof(got) - 1] = 0;
		CHECK(realpath(expect, real_expect) && realpath(got, real_got) && strcmp(real_expect, real_got) == 0);
	}
	if (kc)
		CFRelease(kc);
}

// Runs the child with getpwuid's pw_dir set to pw_dir; 0 when it exited 0.
static int run(const char *pw_dir, const char *expect_home)
{
	pid_t pid = fork();
	if (pid == 0) {
		setenv("DYLD_INSERT_LIBRARIES", g_dylib, 1);
		setenv("LOGIN_KC_PW_DIR", pw_dir, 1);
		execl(g_self, g_self, "child", expect_home, (char *) NULL);
		_exit(127);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	if (WIFSIGNALED(status))
		printf("pw_dir=%s: child killed by signal %d\n", pw_dir, WTERMSIG(status));
	return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
	(void) sb; (void) flag; (void) ftw;
	return remove(path);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	g_self = argv[0];

	if (argc == 3 && strcmp(argv[1], "child") == 0) {
		child(argv[2]);
		return g_failures != 0;
	}
	if (argc != 2) {
		fprintf(stderr, "usage: %s PATH-TO-login-keychain-unset-home-pw.dylib\n", argv[0]);
		return 2;
	}
	g_dylib = argv[1];

	// Work in a scratch directory, so a relative pw_dir would land in it.
	char dir[] = "/tmp/login-kc-unset-home.XXXXXX";
	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	if (chdir(dir) != 0) {
		perror("chdir");
		return 2;
	}
	struct stat sb;

	// 1. An absolute passwd home: the login keychain is set up there.
	char home[PATH_MAX];
	snprintf(home, sizeof(home), "%s/home", dir);
	mkdir(home, 0700);
	CHECK(run(home, home) == 0);
	char db[PATH_MAX];
	snprintf(db, sizeof(db), "%s/Library/Keychains/login.keychain-db", home);
	CHECK(stat(db, &sb) == 0 && sb.st_size > 0);

	// 2. No passwd home at all: no crash, no keychain.
	CHECK(run("(null)", "") == 0);

	// 3. A relative passwd home that exists: nothing is created in it.
	mkdir("relhome", 0700);
	CHECK(run("relhome", "") == 0);
	CHECK(stat("relhome/Library", &sb) != 0);

	// 4. An empty passwd home: nothing is created under the root's /Library.
	int had_root_db = stat("/Library/Keychains/login.keychain-db", &sb) == 0;
	// Only meaningful where /Library/Keychains is owned by this euid.
	if (stat("/Library/Keychains", &sb) == 0)
		printf("/Library/Keychains uid=%d euid=%d\n", (int) sb.st_uid, (int) geteuid());
	CHECK(run("", "") == 0);
	if (!had_root_db)
		CHECK(stat("/Library/Keychains/login.keychain-db", &sb) != 0);

	// 5. The root directory as passwd home: the same, nothing under /Library.
	CHECK(run("/", "") == 0);
	if (!had_root_db)
		CHECK(stat("/Library/Keychains/login.keychain-db", &sb) != 0);

	chdir("/");
	nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS);

	if (g_failures == 0)
		printf("PASSED\n");
	return g_failures != 0;
}
