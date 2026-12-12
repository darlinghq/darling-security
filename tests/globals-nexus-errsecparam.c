// Security framework, keychain calls made while the process has no home
// directory. globals() is a ModuleNexus: when constructing it throws, the
// exception used to be swallowed and every later keychain call in the process
// failed with errSecParam (-50), the status of ModuleNexusError, for the rest
// of the process's life. A process with HOME unset and no passwd entry for its
// uid (a container or a launcher that clears the environment) hit this, because
// StorageManager's preferences list expanded "~" while it was constructed.
//
// The preferences are now read on first use, inside the keychain call, so the
// real failure reaches the caller and nothing is cached. Four cases, each in
// its own process, run with getpwuid failing (globals-nexus-no-getpwuid.c,
// inserted with DYLD_INSERT_LIBRARIES):
//   nohome                no HOME: the Chromium "Safe Storage" lookup, twice,
//                         is not errSecParam; works once HOME is set
//   domain-default,
//   domain-search-list    HOME set: the first call of the process reads a
//                         preferences list nothing has loaded yet
//   set-user-list-nohome  no HOME: setting the user domain's search list is an
//                         error, not an abort from a destructor
//
// Build and run, with the paths of a Darling SDK:
//   clang -dynamiclib globals-nexus-no-getpwuid.c -o no-getpwuid.dylib
//   clang globals-nexus-errsecparam.c -framework Security -framework CoreFoundation -o t
//   DYLD_INSERT_LIBRARIES=$PWD/no-getpwuid.dylib ./t
// Prints PASSED or FAIL lines; exit status 0 on success.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ftw.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <Security/Security.h>
#include <CoreFoundation/CoreFoundation.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static int g_failures = 0;

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
	(void)sb; (void)flag; (void)ftw;
	return remove(path);
}

static OSStatus find_safe_storage(void)
{
	const char *service = "Chromium Safe Storage";
	const char *account = "Chromium";
	UInt32 len = 0;
	void *pw = NULL;
	OSStatus st = SecKeychainFindGenericPassword(NULL,
		(UInt32)strlen(service), service, (UInt32)strlen(account), account, &len, &pw, NULL);
	if (st == errSecSuccess)
		SecKeychainItemFreeContent(NULL, pw);
	return st;
}

// With no home directory the call has to fail, and not with errSecParam. That
// it fails also shows the getpwuid replacement took effect.
static void check_not_errsecparam(const char *what)
{
	OSStatus st = find_safe_storage();
	int ok = st != errSecParam && st != errSecSuccess && st != errSecItemNotFound;
	printf("%s %s: status %d\n", ok ? "PASSED" : "FAIL", what, (int)st);
	if (!ok)
		g_failures++;
}

// Case 1: the Chromium call, twice, then with HOME set in the same process.
static int case_nohome(void)
{
	unsetenv("HOME");
	check_not_errsecparam("no HOME, first call");
	check_not_errsecparam("no HOME, second call");

	char dir[] = "/tmp/globals-nexus-XXXXXX";
	if (!mkdtemp(dir)) {
		printf("FAIL mkdtemp\n");
		return 1;
	}
	setenv("HOME", dir, 1);
	OSStatus st = find_safe_storage();
	int ok = st == errSecSuccess || st == errSecItemNotFound;
	printf("%s HOME set afterwards, same process: status %d\n", ok ? "PASSED" : "FAIL", (int)st);
	if (!ok)
		g_failures++;

	nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
	return g_failures ? 1 : 0;
}

// Cases 2 and 3: with HOME set, the first keychain call of the process reads a
// domain's preferences that StorageManager's own list has not loaded.
static int case_domain_first_call(int search_list)
{
	char dir[] = "/tmp/globals-nexus-XXXXXX";
	if (!mkdtemp(dir)) {
		printf("FAIL mkdtemp\n");
		return 1;
	}
	setenv("HOME", dir, 1);
	OSStatus st;
	if (search_list) {
		CFArrayRef list = NULL;
		st = SecKeychainCopyDomainSearchList(kSecPreferencesDomainSystem, &list);
		if (list)
			CFRelease(list);
	} else {
		SecKeychainRef kc = NULL;
		st = SecKeychainCopyDomainDefault(kSecPreferencesDomainSystem, &kc);
		if (kc)
			CFRelease(kc);
	}
	int ok = st != errSecParam;
	printf("%s HOME set, first call %s: status %d\n", ok ? "PASSED" : "FAIL",
		search_list ? "SecKeychainCopyDomainSearchList" : "SecKeychainCopyDomainDefault", (int)st);
	nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
	return ok ? 0 : 1;
}

// Case 4: no home, the process works in the system domain and sets the user
// domain's search list. The temporary preferences object used to throw from
// its destructor, which aborts the process; it has to be an error.
static int case_set_user_list_nohome(void)
{
	unsetenv("HOME");
	OSStatus st1 = SecKeychainSetPreferenceDomain(kSecPreferencesDomainSystem);
	CFArrayRef empty = CFArrayCreate(NULL, NULL, 0, &kCFTypeArrayCallBacks);
	OSStatus st2 = SecKeychainSetDomainSearchList(kSecPreferencesDomainUser, empty);
	CFRelease(empty);
	int ok = st1 != errSecParam && st2 != errSecParam && st2 != errSecSuccess;
	printf("%s no HOME, SecKeychainSetDomainSearchList(user): status %d (domain switch %d)\n",
		ok ? "PASSED" : "FAIL", (int)st2, (int)st1);
	return ok ? 0 : 1;
}

// Each case runs in its own process: they depend on being the first call.
static int run_case(const char *self, const char *name)
{
	pid_t pid = fork();
	if (pid == 0) {
		execl(self, self, name, (char *)NULL);
		_exit(127);
	}
	int status;
	pid_t waited = -1;
	if (pid > 0)
		do
			waited = waitpid(pid, &status, 0);
		while (waited < 0 && errno == EINTR);
	if (waited < 0) {
		printf("FAIL %s: %s: %s\n", name, pid < 0 ? "fork" : "waitpid", strerror(errno));
		return 0;
	}
	if (WIFSIGNALED(status))
		printf("FAIL %s: killed by signal %d\n", name, WTERMSIG(status));
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int main(int argc, char **argv)
{
	if (argc > 1) {
		if (!strcmp(argv[1], "nohome"))
			return case_nohome();
		if (!strcmp(argv[1], "domain-default"))
			return case_domain_first_call(0);
		if (!strcmp(argv[1], "domain-search-list"))
			return case_domain_first_call(1);
		if (!strcmp(argv[1], "set-user-list-nohome"))
			return case_set_user_list_nohome();
		return 2;
	}

	static const char *const cases[] = { "nohome", "domain-default", "domain-search-list", "set-user-list-nohome" };
	int failed = 0;
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		failed += !run_case(argv[0], cases[i]);
	printf("%s\n", failed ? "FAIL" : "PASSED all");
	return failed ? 1 : 0;
}
