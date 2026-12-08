// Companion of globals-nexus-errsecparam.c: a dylib that makes getpwuid find
// no passwd entry, for DYLD_INSERT_LIBRARIES.
#include <pwd.h>
#include <stddef.h>
#include <sys/types.h>

static struct passwd *no_getpwuid(uid_t uid)
{
	(void)uid;
	return NULL;
}

__attribute__((used)) static struct {
	const void *replacement;
	const void *replacee;
} g_interpose[] __attribute__((section("__DATA,__interpose"))) = {
	{ (const void *)no_getpwuid, (const void *)getpwuid },
};
