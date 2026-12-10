// Copyright (C) 2026 Lubos Dolezel
// SPDX-License-Identifier: APSL-2.0

#include "SecTrustSettingsServer.h"
#include "trustdFileLocations.h"

#include <Security/Authorization.h>
#include <Security/SecTrustSettings.h>
#include <Security/TrustSettingsSchema.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// Keep settings within the same bound on disk and over XPC. The file is a
// property-list dictionary of explicit administrator or user trust decisions.
enum { kTrustSettingsMaximumSize = 16 * 1024 * 1024 };

static OSStatus validate_domain(uid_t uid, uint32_t domain)
{
    switch (domain) {
    case kSecTrustSettingsDomainUser:
        // An agent must never open the trust settings of a different user.
        return uid == geteuid() ? errSecSuccess : errSecAuthFailed;
    case kSecTrustSettingsDomainAdmin:
        return errSecSuccess;
    case kSecTrustSettingsDomainSystem:
        return errSecReadOnly;
    default:
        return errSecInvalidPrefsDomain;
    }
}

static OSStatus open_settings_directory(uid_t uid, uint32_t domain, bool create,
                                        int *directory, const char **name)
{
    OSStatus status = validate_domain(uid, domain);
    if (status)
        return status;

    char subdirectory[64];
    if (domain == kSecTrustSettingsDomainUser) {
        snprintf(subdirectory, sizeof(subdirectory), "settings-%lu", (unsigned long)uid);
        *name = "TrustSettings.plist";
    } else {
        strlcpy(subdirectory, "settings", sizeof(subdirectory));
        *name = ADMIN_TRUST_SETTINGS;
    }
    CFURLRef base = SecCopyURLForFileInPrivateTrustdDirectory(NULL);
    char path[PATH_MAX];
    bool have_path = base && CFURLGetFileSystemRepresentation(base, true, (UInt8 *)path, sizeof(path));
    if (base)
        CFRelease(base);
    if (!have_path)
        return errSecInternalComponent;

    int parent = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent == -1)
        return errno == ENOENT && !create ? errSecNoTrustSettings : errSecWrPerm;

    mode_t mode = domain == kSecTrustSettingsDomainUser ? 0700 : 0755;
    if (create && mkdirat(parent, subdirectory, mode) == -1 && errno != EEXIST) {
        close(parent);
        return errSecWrPerm;
    }
    *directory = openat(parent, subdirectory, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    int open_error = errno;
    close(parent);
    if (*directory == -1)
        return open_error == ENOENT && !create ? errSecNoTrustSettings : errSecWrPerm;
    struct stat info;
    if (fstat(*directory, &info) == -1 || info.st_uid != geteuid() ||
        (info.st_mode & (0777 & ~mode))) {
        close(*directory);
        return errSecWrPerm;
    }
    return errSecSuccess;
}

static OSStatus verify_authorization(uint32_t domain, CFDataRef authorization)
{
    AuthorizationExternalForm form;
    if (!authorization || CFDataGetLength(authorization) != sizeof(form))
        return errSecParam;
    memcpy(&form, CFDataGetBytePtr(authorization), sizeof(form));

    AuthorizationRef session = NULL;
    OSStatus status = AuthorizationCreateFromExternalForm(&form, &session);
    if (status)
        return status;
    const char *right = domain == kSecTrustSettingsDomainUser ? TRUST_SETTINGS_RIGHT_USER : TRUST_SETTINGS_RIGHT_ADMIN;
    AuthorizationItem item = { right, 0, NULL, 0 };
    AuthorizationRights rights = { 1, &item };
    // Re-evaluate the right against the original authorization creator.
    // Time-limited rules can require authentication when the token is used,
    // even after preauthorization succeeds in the caller's session.
    status = AuthorizationCopyRights(session, &rights, NULL,
        kAuthorizationFlagExtendRights | kAuthorizationFlagInteractionAllowed, NULL);
    AuthorizationFree(session, kAuthorizationFlagDestroyRights);
    return status;
}

OSStatus SecTrustSettingsCopyData(uid_t uid, uint32_t domain, CFDataRef *settings)
{
    *settings = NULL;
    int directory;
    const char *name;
    OSStatus status = open_settings_directory(uid, domain, false, &directory, &name);
    if (status)
        return status;

    int file = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int open_error = errno;
    close(directory);
    if (file == -1)
        return open_error == ENOENT ? errSecNoTrustSettings : errSecWrPerm;

    struct stat info;
    status = errSecInvalidTrustSettings;
    if (fstat(file, &info) == -1 || !S_ISREG(info.st_mode) || info.st_uid != geteuid() ||
        (info.st_mode & 0022) || info.st_size < 0 || info.st_size > kTrustSettingsMaximumSize)
        goto done;
    // A clear operation writes a tombstone so previously imported settings
    // cannot reappear when an older installation is migrated.
    if (!info.st_size) {
        *settings = CFDataCreate(NULL, NULL, 0);
        status = *settings ? errSecSuccess : errSecAllocate;
        goto done;
    }
    CFMutableDataRef data = CFDataCreateMutable(NULL, (CFIndex)info.st_size);
    if (!data) {
        status = errSecAllocate;
        goto done;
    }
    CFDataSetLength(data, (CFIndex)info.st_size);
    size_t have = 0;
    while (have < (size_t)info.st_size) {
        ssize_t amount = read(file, CFDataGetMutableBytePtr(data) + have, (size_t)info.st_size - have);
        if (amount < 0 && errno == EINTR)
            continue;
        if (amount <= 0)
            break;
        have += (size_t)amount;
    }
    if (have == (size_t)info.st_size) {
        *settings = data;
        status = errSecSuccess;
    } else {
        CFRelease(data);
    }
done:
    close(file);
    return status;
}

static OSStatus write_settings(int directory, const char *name, mode_t mode, CFDataRef settings)
{
    char temporary[64];
    int file = -1;
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        snprintf(temporary, sizeof(temporary), ".settings-%08x%08x", arc4random(), arc4random());
        file = openat(directory, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
        if (file != -1 || errno != EEXIST)
            break;
    }
    if (file == -1)
        return errSecWrPerm;

    const UInt8 *bytes = settings ? CFDataGetBytePtr(settings) : NULL;
    size_t length = settings ? (size_t)CFDataGetLength(settings) : 0;
    size_t written = 0;
    while (written < length) {
        ssize_t amount = write(file, bytes + written, length - written);
        if (amount < 0 && errno == EINTR)
            continue;
        if (amount <= 0)
            break;
        written += (size_t)amount;
    }
    bool flushed = written == length && fsync(file) == 0;
    int closed = close(file);
    if (!flushed || closed == -1 || renameat(directory, temporary, directory, name) == -1) {
        unlinkat(directory, temporary, 0);
        return errSecIO;
    }
    return fsync(directory) == 0 ? errSecSuccess : errSecIO;
}

OSStatus SecTrustSettingsStoreData(uid_t uid, uint32_t domain, CFDataRef authorization, CFDataRef settings)
{
    OSStatus status = validate_domain(uid, domain);
    if (status)
        return status;
    if (settings) {
        if (CFDataGetLength(settings) > kTrustSettingsMaximumSize)
            return errSecInvalidTrustSettings;
        CFPropertyListRef plist = CFPropertyListCreateWithData(NULL, settings, kCFPropertyListImmutable, NULL, NULL);
        bool valid = plist && CFGetTypeID(plist) == CFDictionaryGetTypeID();
        if (valid) {
            CFTypeRef version = CFDictionaryGetValue(plist, kTrustRecordVersion);
            CFTypeRef list = CFDictionaryGetValue(plist, kTrustRecordTrustList);
            valid = version && CFGetTypeID(version) == CFNumberGetTypeID() &&
                    list && CFGetTypeID(list) == CFDictionaryGetTypeID();
        }
        if (plist)
            CFRelease(plist);
        if (!valid)
            return errSecInvalidTrustSettings;
    }

    status = verify_authorization(domain, authorization);
    if (status)
        return status;
    int directory;
    const char *name;
    status = open_settings_directory(uid, domain, true, &directory, &name);
    if (status)
        return status;
    status = write_settings(directory, name, domain == kSecTrustSettingsDomainUser ? 0600 : 0644, settings);
    close(directory);
    return status;
}
