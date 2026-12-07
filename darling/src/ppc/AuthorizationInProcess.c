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

// The Authorization API of Mac OS X 10.5 for the ppc slice of Security, answered in the process.
//
// Darling grants every right (as its authd does for the other slices): an authorization reference holds no
// state but its own, AuthorizationCopyRights grants what is asked, and AuthorizationExecuteWithPrivileges runs the
// tool as the calling user. The contract otherwise follows Authorization.h: the errors for missing references,
// pointers and reserved flags, the item sets that AuthorizationFreeItemSet releases, the external form, and the
// communications pipe of AuthorizationExecuteWithPrivileges (the tool's standard input and output).

#include <Security/Authorization.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define AUTHORIZATION_MAGIC 0x41555448 // 'AUTH'

struct AuthorizationOpaqueRef {
	uint32_t magic;
};

static Boolean isAuthorization(AuthorizationRef authorization)
{
	return authorization != NULL && authorization->magic == AUTHORIZATION_MAGIC;
}

static OSStatus createReference(AuthorizationRef *authorization)
{
	struct AuthorizationOpaqueRef *reference = malloc(sizeof(*reference));
	if (reference == NULL)
		return errAuthorizationInternal;
	reference->magic = AUTHORIZATION_MAGIC;
	*authorization = reference;
	return errAuthorizationSuccess;
}

// A copy of the set in one block, which AuthorizationFreeItemSet frees
static AuthorizationItemSet *copyItemSet(const AuthorizationItemSet *set)
{
	UInt32 count = set != NULL ? set->count : 0;
	size_t size = sizeof(AuthorizationItemSet) + count * sizeof(AuthorizationItem);
	for (UInt32 i = 0; i < count; i++) {
		if (set->items[i].name != NULL)
			size += strlen(set->items[i].name) + 1;
		if (set->items[i].value != NULL)
			size += set->items[i].valueLength;
	}
	AuthorizationItemSet *copy = calloc(1, size);
	if (copy == NULL)
		return NULL;
	AuthorizationItem *items = (AuthorizationItem *)(copy + 1);
	char *next = (char *)(items + count);
	copy->count = count;
	copy->items = count > 0 ? items : NULL;
	for (UInt32 i = 0; i < count; i++) {
		items[i] = set->items[i];
		if (set->items[i].name != NULL) {
			strcpy(next, set->items[i].name);
			items[i].name = next;
			next += strlen(next) + 1;
		}
		if (set->items[i].value != NULL) {
			memcpy(next, set->items[i].value, set->items[i].valueLength);
			items[i].value = next;
			next += set->items[i].valueLength;
		} else {
			items[i].valueLength = 0;
		}
	}
	return copy;
}

OSStatus AuthorizationCreate(const AuthorizationRights *rights, const AuthorizationEnvironment *environment,
	AuthorizationFlags flags, AuthorizationRef *authorization)
{
	(void)rights;
	(void)environment;
	(void)flags;
	// every right is granted; without a reference to return the call only checks the rights
	if (authorization == NULL)
		return errAuthorizationSuccess;
	return createReference(authorization);
}

OSStatus AuthorizationFree(AuthorizationRef authorization, AuthorizationFlags flags)
{
	(void)flags;
	if (!isAuthorization(authorization))
		return errAuthorizationInvalidRef;
	struct AuthorizationOpaqueRef *reference = (struct AuthorizationOpaqueRef *)authorization;
	reference->magic = 0;
	free(reference);
	return errAuthorizationSuccess;
}

OSStatus AuthorizationCopyRights(AuthorizationRef authorization, const AuthorizationRights *rights,
	const AuthorizationEnvironment *environment, AuthorizationFlags flags, AuthorizationRights **authorizedRights)
{
	(void)environment;
	(void)flags;
	if (!isAuthorization(authorization))
		return errAuthorizationInvalidRef;
	if (rights == NULL || (rights->count > 0 && rights->items == NULL))
		return errAuthorizationInvalidSet;
	if (authorizedRights != NULL) {
		*authorizedRights = copyItemSet(rights);
		if (*authorizedRights == NULL)
			return errAuthorizationInternal;
	}
	return errAuthorizationSuccess;
}

OSStatus AuthorizationCopyInfo(AuthorizationRef authorization, AuthorizationString tag, AuthorizationItemSet **info)
{
	(void)tag;
	if (!isAuthorization(authorization))
		return errAuthorizationInvalidRef;
	if (info == NULL)
		return errAuthorizationInvalidPointer;
	// nothing was obtained from an authentication, so there is no information
	*info = copyItemSet(NULL);
	return *info != NULL ? errAuthorizationSuccess : errAuthorizationInternal;
}

OSStatus AuthorizationFreeItemSet(AuthorizationItemSet *set)
{
	if (set == NULL)
		return errAuthorizationInvalidSet;
	free(set);
	return errAuthorizationSuccess;
}

OSStatus AuthorizationMakeExternalForm(AuthorizationRef authorization, AuthorizationExternalForm *externalForm)
{
	if (!isAuthorization(authorization))
		return errAuthorizationInvalidRef;
	if (externalForm == NULL)
		return errAuthorizationInvalidPointer;
	// any reference stands for every right, so the form only needs to be recognised
	memset(externalForm, 0, sizeof(*externalForm));
	memcpy(externalForm->bytes, "darling-authorization", sizeof("darling-authorization"));
	return errAuthorizationSuccess;
}

OSStatus AuthorizationCreateFromExternalForm(const AuthorizationExternalForm *externalForm, AuthorizationRef *authorization)
{
	if (externalForm == NULL || authorization == NULL)
		return errAuthorizationInvalidPointer;
	return createReference(authorization);
}

OSStatus AuthorizationExecuteWithPrivileges(AuthorizationRef authorization, const char *pathToTool,
	AuthorizationFlags options, char *const *arguments, FILE **communicationsPipe)
{
	if (!isAuthorization(authorization))
		return errAuthorizationInvalidRef;
	if (pathToTool == NULL)
		return errAuthorizationInvalidPointer;
	// the options are reserved
	if (options != 0)
		return errAuthorizationInvalidFlags;

	// the argument vector is built before the fork
	size_t count = 0;
	while (arguments != NULL && arguments[count] != NULL)
		count++;
	char **argv = malloc((count + 2) * sizeof(char *));
	if (argv == NULL)
		return errAuthorizationInternal;
	argv[0] = (char *)pathToTool;
	for (size_t i = 0; i < count; i++)
		argv[i + 1] = arguments[i];
	argv[count + 1] = NULL;

	// the tool's standard input and output are one end of a socket pair, the caller gets the other
	int comm[2] = { -1, -1 };
	if (communicationsPipe != NULL && socketpair(AF_UNIX, SOCK_STREAM, 0, comm) != 0) {
		free(argv);
		return errAuthorizationToolExecuteFailure;
	}
	// the exec reports its failure through a pipe that closes when it succeeds
	int notify[2];
	if (pipe(notify) != 0) {
		if (comm[0] >= 0) {
			close(comm[0]);
			close(comm[1]);
		}
		free(argv);
		return errAuthorizationToolExecuteFailure;
	}
	fcntl(notify[1], F_SETFD, FD_CLOEXEC);

	pid_t pid = fork();
	if (pid == 0) {
		close(notify[0]);
		if (communicationsPipe != NULL) {
			close(comm[0]);
			dup2(comm[1], STDIN_FILENO);
			dup2(comm[1], STDOUT_FILENO);
			if (comm[1] > STDOUT_FILENO)
				close(comm[1]);
		} else {
			int null = open("/dev/null", O_RDWR);
			if (null >= 0) {
				dup2(null, STDIN_FILENO);
				if (null > STDERR_FILENO)
					close(null);
			}
		}
		execv(pathToTool, argv);
		int error = errno;
		write(notify[1], &error, sizeof(error));
		_exit(127);
	}
	free(argv);
	close(notify[1]);
	if (comm[1] >= 0)
		close(comm[1]);
	OSStatus status = errAuthorizationSuccess;
	if (pid < 0) {
		status = errAuthorizationToolExecuteFailure;
	} else {
		int error;
		ssize_t got;
		do
			got = read(notify[0], &error, sizeof(error));
		while (got < 0 && errno == EINTR);
		if (got != 0) {
			status = errAuthorizationToolExecuteFailure;
			// the child that could not run the tool is not the caller's to wait for
			waitpid(pid, NULL, 0);
		}
	}
	close(notify[0]);
	if (communicationsPipe != NULL) {
		if (status == errAuthorizationSuccess) {
			*communicationsPipe = fdopen(comm[0], "r+");
			if (*communicationsPipe == NULL) {
				close(comm[0]);
				status = errAuthorizationInternal;
			}
		} else {
			close(comm[0]);
		}
	}
	return status;
}
