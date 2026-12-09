#import <Foundation/Foundation.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "trust/trustd/trustdFileLocations.h"
#include "utilities/SecFileLocations.h"

static void cleanup_tmp_home(const char *tmp_home) {
    static const char *const rel_dirs[] = {
        "private/var/protected/trustd",
        "private/var/protected",
        "private/var",
        "private",
    };
    char path[PATH_MAX];

    if (!tmp_home) {
        return;
    }

    if (snprintf(path, sizeof(path), "%s/private/var/protected/trustd/valid.sqlite3", tmp_home) < (int)sizeof(path)) {
        unlink(path);
    }
    for (size_t i = 0; i < sizeof(rel_dirs) / sizeof(rel_dirs[0]); i++) {
        if (snprintf(path, sizeof(path), "%s/%s", tmp_home, rel_dirs[i]) < (int)sizeof(path)) {
            rmdir(path);
        }
    }
    rmdir(tmp_home);
}

static int create_test_valid_db(const char *tmp_home) {
    static const char *const rel_dirs[] = {
        "private",
        "private/var",
        "private/var/protected",
        "private/var/protected/trustd",
    };
    char path[PATH_MAX];

    for (size_t i = 0; i < sizeof(rel_dirs) / sizeof(rel_dirs[0]); i++) {
        if (snprintf(path, sizeof(path), "%s/%s", tmp_home, rel_dirs[i]) >= (int)sizeof(path)) {
            return -1;
        }
        if (mkdir(path, 0755) != 0 && errno != EEXIST) {
            return -1;
        }
    }

    if (snprintf(path, sizeof(path), "%s/private/var/protected/trustd/valid.sqlite3", tmp_home) >= (int)sizeof(path)) {
        return -1;
    }
    int fd = open(path, O_CREAT | O_RDWR, 0666);
    if (fd < 0) {
        return -1;
    }
    close(fd);
    return 0;
}

int main(void) {
    char tmpl[] = "/tmp/trustd-perms-XXXXXX";
    char *tmp_home = mkdtemp(tmpl);
    if (!tmp_home) {
        perror("mkdtemp");
        return 2;
    }

    if (create_test_valid_db(tmp_home) != 0) {
        perror("create_test_valid_db");
        cleanup_tmp_home(tmp_home);
        return 2;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        cleanup_tmp_home(tmp_home);
        return 2;
    }
    if (pid == 0) {
        @autoreleasepool {
            SetCustomHomePath(tmp_home);
            FixTrustdFilePermissions();
            SetCustomHomePath(NULL);
        }
        _exit(0);
    }

    int status = 0;
    int finished = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            finished = 1;
            break;
        }
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("waitpid");
            break;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long long elapsed_ms = ((long long)(now.tv_sec - start.tv_sec) * 1000LL) +
                               ((long long)(now.tv_nsec - start.tv_nsec) / 1000000LL);
        if (elapsed_ms >= 2000) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            fprintf(stderr, "FAIL: FixTrustdFilePermissions timed out after %lld ms\n", elapsed_ms);
            cleanup_tmp_home(tmp_home);
            return 1;
        }
        usleep(50000);
    }

    cleanup_tmp_home(tmp_home);

    if (!finished || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "FAIL: child did not exit cleanly (status=%d)\n", status);
        return 1;
    }

    puts("PASS");
    return 0;
}
