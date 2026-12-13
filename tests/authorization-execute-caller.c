// Copyright (C) 2026 Lubos Dolezel
// Link with Security and run as a regular guest user.
#include <Security/Authorization.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int run_child(int argc, char **argv)
{
    if (argc != 4 || getuid() != strtoul(argv[2], NULL, 10) ||
        geteuid() != strtoul(argv[3], NULL, 10))
        return 2;

    AuthorizationRef inherited = NULL;
    if (AuthorizationCopyPrivilegedReference(&inherited, kAuthorizationFlagDefaults) != errAuthorizationSuccess)
        return 3;
    AuthorizationFree(inherited, kAuthorizationFlagDefaults);

    char message[32];
    if (!fgets(message, sizeof(message), stdin) || strcmp(message, "request\n") != 0)
        return 4;
    puts("response");
    return 0;
}

static int expect_status(const char *scenario, OSStatus status, OSStatus expected)
{
    if (status == expected)
        return 0;
    fprintf(stderr, "FAIL %s: got %d, expected %d\n", scenario, (int)status, (int)expected);
    return 1;
}

static int wait_for_child(void)
{
    int status;
    pid_t pid = waitpid(-1, &status, 0);
    if (pid < 0) {
        perror("waitpid");
        return 0;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "helper wait status: %#x\n", status);
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--child") == 0)
        return run_child(argc, argv);

    AuthorizationRef authorization = NULL;
    OSStatus status = AuthorizationCreate(NULL, NULL, kAuthorizationFlagDefaults, &authorization);
    if (expect_status("create authorization", status, errAuthorizationSuccess))
        return 1;

    int failures = 0;
    FILE *stream = NULL;
    status = AuthorizationExecuteWithPrivileges(authorization, "/usr/bin/true", 1, NULL, &stream);
    failures += expect_status("reserved options", status, errAuthorizationInvalidFlags);
    status = AuthorizationExecuteWithPrivileges(authorization, NULL, kAuthorizationFlagDefaults, NULL, &stream);
    failures += expect_status("null helper path", status, errAuthorizationInvalidPointer);

    status = AuthorizationExecuteWithPrivileges(authorization, "/usr/bin/true",
                                                kAuthorizationFlagDefaults, NULL, NULL);
    failures += expect_status("launch without a communications pipe", status, errAuthorizationSuccess);
    if (status == errAuthorizationSuccess && !wait_for_child()) {
        fputs("FAIL: standalone helper did not exit successfully\n", stderr);
        failures++;
    }

    char uid[24], euid[24];
    snprintf(uid, sizeof(uid), "%lu", (unsigned long)getuid());
    snprintf(euid, sizeof(euid), "%lu", (unsigned long)geteuid());
    char *arguments[] = {"--child", uid, euid, NULL};
    status = AuthorizationExecuteWithPrivileges(authorization, argv[0], kAuthorizationFlagDefaults, arguments, &stream);
    failures += expect_status("launch with a communications pipe", status, errAuthorizationSuccess);
    if (status == errAuthorizationSuccess) {
        char response[32];
        int exchanged = stream && fputs("request\n", stream) >= 0 && fflush(stream) == 0 &&
                        fgets(response, sizeof(response), stream) && strcmp(response, "response\n") == 0;
        if (stream)
            fclose(stream);
        if (!wait_for_child() || !exchanged) {
            fputs("FAIL: credentials, inherited authorization, or pipe exchange\n", stderr);
            failures++;
        }
    }

    status = AuthorizationExecuteWithPrivileges(authorization, "/__nonexistent_authorization_test_helper__",
                                                kAuthorizationFlagDefaults, NULL, &stream);
    failures += expect_status("missing helper", status, errAuthorizationToolExecuteFailure);
    if (stream) {
        fclose(stream);
        stream = NULL;
        failures++;
    }

    AuthorizationFree(authorization, kAuthorizationFlagDefaults);
    if (!failures)
        puts("PASS: Authorization Services launches a helper with the caller's credentials");
    return failures != 0;
}
