// Copyright (C) 2026 Lubos Dolezel
//
// Inserted library for login-keychain-unset-home.c: getpwuid returns an entry
// whose pw_dir is LOGIN_KC_PW_DIR ("(null)" for a NULL pw_dir). Without that
// variable getpwuid is not changed. Build it as a dylib and pass its path to
// the test; the main executable cannot interpose (dyld only registers
// interposing tuples of loaded libraries).
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

static struct passwd g_pw;

static struct passwd *test_getpwuid(uid_t uid)
{
	const char *dir = getenv("LOGIN_KC_PW_DIR");
	if (!dir)
		return getpwuid(uid);
	memset(&g_pw, 0, sizeof(g_pw));
	g_pw.pw_name = "kctest";
	g_pw.pw_uid = uid;
	g_pw.pw_shell = "/bin/sh";
	g_pw.pw_dir = strcmp(dir, "(null)") == 0 ? NULL : (char *) dir;
	return &g_pw;
}

__attribute__((used)) static const struct {
	const void *replacement;
	const void *replacee;
} interposers[] __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *) test_getpwuid, (const void *) getpwuid },
};
