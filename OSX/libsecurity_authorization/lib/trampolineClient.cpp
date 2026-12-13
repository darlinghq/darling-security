/*
 * Copyright (c) 2000-2004,2011-2014 Apple Inc. All Rights Reserved.
 * 
 * @APPLE_LICENSE_HEADER_START@
 * 
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this
 * file.
 * 
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 * 
 * @APPLE_LICENSE_HEADER_END@
 */


//
// trampolineClient - Authorization trampoline client-side implementation
//
#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <Security/SecBase.h>
#include <security_utilities/unix++.h>
#include <crt_externs.h>
#include <memory>
#include <new>
#include <spawn.h>
#include <string.h>
#include <vector>
#include <security_utilities/debugging.h>

#include "Security/Authorization.h"
#include "AuthorizationPriv.h"
#include "AuthorizationTrampolinePriv.h"
#include <dispatch/semaphore.h>
#include <unistd.h>
#include <os/log.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <os/log.h>

static os_log_t AUTH_LOG_DEFAULT() {
    static dispatch_once_t once;
    static os_log_t log;
    dispatch_once(&once, ^{ log = os_log_create("com.apple.Authorization", "Trampoline"); });
    return log;
};

#define AUTH_LOG AUTH_LOG_DEFAULT()

// Keep descriptors used by spawn actions distinct from the standard descriptors.
static void takeLaunchDescriptors(int descriptors[2], UnixPlusPlus::AutoFileDesc& first,
                                  UnixPlusPlus::AutoFileDesc& second)
{
    UnixPlusPlus::AutoFileDesc originalFirst(descriptors[0]);
    UnixPlusPlus::AutoFileDesc originalSecond(descriptors[1]);
    first = UnixPlusPlus::AutoFileDesc(fcntl(originalFirst, F_DUPFD_CLOEXEC, STDERR_FILENO + 1));
    second = UnixPlusPlus::AutoFileDesc(fcntl(originalSecond, F_DUPFD_CLOEXEC, STDERR_FILENO + 1));
}

static int spawnAuthorizationTool(const char* tool, char* const argv[], char* const environment[],
                                  int authorizationDescriptor, int communicationsDescriptor)
{
    posix_spawnattr_t attributes;
    int error = posix_spawnattr_init(&attributes);
    if (error != 0)
        return error;

    posix_spawn_file_actions_t actions;
    error = posix_spawn_file_actions_init(&actions);
    if (error != 0) {
        posix_spawnattr_destroy(&attributes);
        return error;
    }

    error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_CLOEXEC_DEFAULT);
    if (error == 0)
        error = posix_spawn_file_actions_addinherit_np(&actions, authorizationDescriptor);
    if (error == 0 && communicationsDescriptor >= 0)
        error = posix_spawn_file_actions_adddup2(&actions, communicationsDescriptor, STDIN_FILENO);
    if (error == 0 && communicationsDescriptor >= 0)
        error = posix_spawn_file_actions_adddup2(&actions, communicationsDescriptor, STDOUT_FILENO);
    if (error == 0 && communicationsDescriptor < 0)
        error = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);

    // Standard output without a communications pipe, and standard error, retain
    // their usual inheritance. Private launch descriptors stay out of other tools.
    const int first = communicationsDescriptor < 0 ? STDOUT_FILENO : STDERR_FILENO;
    for (int fd = first; fd <= STDERR_FILENO && error == 0; ++fd) {
        int flags = fcntl(fd, F_GETFD);
        if (flags >= 0 && !(flags & FD_CLOEXEC))
            error = posix_spawn_file_actions_addinherit_np(&actions, fd);
    }
    if (error == 0)
        error = posix_spawn(nullptr, tool, &actions, &attributes, argv, environment);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attributes);
    return error;
}

OSStatus AuthorizationExecuteWithPrivileges(AuthorizationRef authorization,
                                            const char *pathToTool,
                                            AuthorizationFlags flags,
                                            char *const *arguments,
                                            FILE **communicationsPipe)
{
	// externalize the authorization
	AuthorizationExternalForm extForm;
	if (OSStatus err = AuthorizationMakeExternalForm(authorization, &extForm))
		return err;
    
    return AuthorizationExecuteWithPrivilegesExternalForm(&extForm, pathToTool, flags, arguments, communicationsPipe);
}

// Launch through the ordinary guest process API. Authorization Services carries
// the reference and communications channel without changing the caller's credentials.
OSStatus AuthorizationExecuteWithPrivilegesExternalForm(const AuthorizationExternalForm* extForm,
    const char* pathToTool, AuthorizationFlags flags, char* const* arguments, FILE** communicationsPipe)
{
    if (communicationsPipe)
        *communicationsPipe = nullptr;
    if (!extForm || !pathToTool)
        return errAuthorizationInvalidPointer;
    if (flags != 0)
        return errAuthorizationInvalidFlags;

    try {
        std::vector<char*> argv{ const_cast<char*>(pathToTool) };
        if (arguments) {
            for (auto argument = arguments; *argument; ++argument)
                argv.push_back(*argument);
        }
        argv.push_back(nullptr);

        int descriptors[2];
        if (pipe(descriptors) != 0)
            return errAuthorizationToolExecuteFailure;

        UnixPlusPlus::AutoFileDesc reference, writer;
        takeLaunchDescriptors(descriptors, reference, writer);
        if (!reference.isOpen() || !writer.isOpen())
            return errAuthorizationToolExecuteFailure;

        // A single external form fits in an empty pipe. Fill it before spawning
        // so an exec error or an early exit cannot break the write.
        ssize_t written;
        do {
            written = write(writer, extForm, sizeof(*extForm));
        } while (written < 0 && errno == EINTR);
        if (written != sizeof(*extForm))
            return errAuthorizationInternal;

        char referenceVariable[64];
        snprintf(referenceVariable, sizeof(referenceVariable), "__AUTHORIZATION=auth %d", reference.fd());
        std::vector<char*> environment;
        for (auto entry = *_NSGetEnviron(); entry && *entry; ++entry) {
            if (strncmp(*entry, "__AUTHORIZATION=", sizeof("__AUTHORIZATION=") - 1) != 0)
                environment.push_back(*entry);
        }
        environment.push_back(referenceVariable);
        environment.push_back(nullptr);

        UnixPlusPlus::AutoFileDesc local, remote;
        std::unique_ptr<FILE, decltype(&fclose)> stream(nullptr, fclose);
        if (communicationsPipe) {
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, descriptors) != 0)
                return errAuthorizationToolExecuteFailure;
            takeLaunchDescriptors(descriptors, local, remote);
            if (!local.isOpen() || !remote.isOpen())
                return errAuthorizationToolExecuteFailure;
            stream.reset(fdopen(local, "r+"));
            if (!stream)
                return errAuthorizationInternal;
            local.clear();
        }

        if (spawnAuthorizationTool(pathToTool, argv.data(), environment.data(), reference, remote) != 0)
            return errAuthorizationToolExecuteFailure;
        if (communicationsPipe)
            *communicationsPipe = stream.release();
        return errAuthorizationSuccess;
    } catch (const std::bad_alloc&) {
        return errAuthorizationInternal;
    }
}

OSStatus AuthorizationExecuteWithPrivilegesInternal(const AuthorizationRef authorization,
                                                    const char * _Nonnull pathToTool,
                                                    const char * _Nonnull const * arguments,
                                                    pid_t * newProcessPid,
                                                    const uid_t uid,
                                                    int stdOut,
                                                    int stdErr,
                                                    int stdIn,
                                                    void(^processFinished)(const int exitStatus))
{
    // externalize the authorization
    AuthorizationExternalForm extForm;
    if (OSStatus err = AuthorizationMakeExternalForm(authorization, &extForm))
        return err;
    
    return AuthorizationExecuteWithPrivilegesExternalFormInternal(&extForm, pathToTool, arguments, newProcessPid, uid, stdOut, stdErr, stdIn, processFinished);
}

OSStatus AuthorizationExecuteWithPrivilegesExternalFormInternal(const AuthorizationExternalForm *extAuthorization,
                                                                const char * _Nonnull pathToTool,
                                                                const char * _Nullable const * _Nullable arguments,
                                                                pid_t * newProcessPid,
                                                                const uid_t uid,
                                                                int stdOut,
                                                                int stdErr,
                                                                int stdIn,
                                                                void(^processFinished)(const int exitStatus))
{
    xpc_object_t message;
    __block OSStatus retval = errAuthorizationInternal;
    dispatch_semaphore_t sema = dispatch_semaphore_create(0);
    if (!sema) {
        os_log_error(AUTH_LOG, "Unable to create trampoline semaphore");
        return retval;
    }
    __block xpc_connection_t trampolineConnection = xpc_connection_create_mach_service("com.apple.security.authtrampoline", NULL, XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
    
    if (!trampolineConnection) {
        os_log_error(AUTH_LOG, "Unable to create trampoline mach service");
        dispatch_release(sema);
        return retval;
    }
    
    xpc_connection_set_event_handler(trampolineConnection, ^(xpc_object_t event) {
        xpc_type_t type = xpc_get_type(event);
        
        if (type == XPC_TYPE_ERROR) {
            if (trampolineConnection) {
                xpc_release(trampolineConnection);
                trampolineConnection = NULL;
            }
            if (event == XPC_ERROR_CONNECTION_INTERRUPTED && processFinished) {
                os_log_error(AUTH_LOG, "Connection with trampoline was interruped");
                processFinished(134); // simulate killed by SIGABRT
            }
        } else {
            const char *requestId = xpc_dictionary_get_string(event, XPC_REQUEST_ID);
            if (requestId && strncmp(XPC_EVENT_MSG, requestId, strlen(XPC_EVENT_MSG)) == 0) {
                const char *eventType = xpc_dictionary_get_string(event, XPC_EVENT_TYPE);
                if (eventType && strncmp(XPC_EVENT_TYPE_CHILDEND, eventType, strlen(XPC_EVENT_TYPE_CHILDEND)) == 0) {
                    int exitStatus = (int)xpc_dictionary_get_int64(event, RETVAL_STATUS);
                    os_log_debug(AUTH_LOG, "Child process ended with exit status %d", exitStatus);
                    
                    if (trampolineConnection) {
                        xpc_connection_cancel(trampolineConnection);
                        xpc_release(trampolineConnection);
                        trampolineConnection = NULL;
                    }
                    if (processFinished) {
                        processFinished(exitStatus);
                    };
                } else {
                    os_log_error(AUTH_LOG, "Unknown event type [%s] arrived from trampoline", eventType);
                }
            } else {
                os_log_error(AUTH_LOG, "Unknown request [%s] arrived from trampoline", requestId);
            }
        }
    });
    
    xpc_connection_resume(trampolineConnection);
    
    message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(message, XPC_REQUEST_ID, XPC_REQUEST_CREATE_PROCESS);
    
    Boolean waitForEndNeeded = (processFinished != NULL);
    if (stdIn >= 0) {
        xpc_object_t xpcInFd = xpc_fd_create(stdIn);
        if (!xpcInFd) {
            os_log_error(AUTH_LOG, "Unable to create XPC stdin FD");
            goto finish;
        }
        xpc_dictionary_set_value(message, PARAM_STDIN, xpcInFd);
        xpc_release(xpcInFd);
        waitForEndNeeded = true;
    }
    
    if (stdOut >= 0) {
        xpc_object_t xpcOutFd = xpc_fd_create(stdOut);
        if (!xpcOutFd) {
            os_log_error(AUTH_LOG, "Unable to create XPC stdout FD");
            goto finish;
        }
        xpc_dictionary_set_value(message, PARAM_STDOUT, xpcOutFd);
        xpc_release(xpcOutFd);
        waitForEndNeeded = true;
    }

    if (stdErr >= 0) {
        xpc_object_t xpcErrFd = xpc_fd_create(stdErr);
        if (!xpcErrFd) {
            os_log_error(AUTH_LOG, "Unable to create XPC stderr FD");
            goto finish;
        }
        xpc_dictionary_set_value(message, PARAM_STDERR, xpcErrFd);
        xpc_release(xpcErrFd);
        waitForEndNeeded = true;
    }

    extern char** environ;

    if (environ) {
        xpc_object_t envArray = xpc_array_create(NULL, 0);
        char **ptr = environ;

        while (*ptr) {
            xpc_object_t xpcString = xpc_string_create(*ptr++);
            xpc_array_append_value(envArray, xpcString);
            xpc_release(xpcString);
        }
        xpc_dictionary_set_value(message, PARAM_ENV, envArray);
        xpc_release(envArray);
    }

    xpc_dictionary_set_string(message, PARAM_TOOL_PATH, pathToTool);
    xpc_dictionary_set_uint64(message, PARAM_EUID, uid);
    {
        const char *cwd = getcwd(NULL, 0);
        if (cwd) {
            xpc_dictionary_set_string(message, PARAM_CWD, cwd);
        }
    }
    xpc_dictionary_set_bool(message, PARAM_CHILDEND_NEEDED, waitForEndNeeded);

    if (arguments) {
        xpc_object_t paramsArray = xpc_array_create(NULL, 0);
        int i = 0;
        while (arguments[i] != NULL) {
            xpc_object_t xpcString = xpc_string_create(arguments[i++]);
            xpc_array_append_value(paramsArray, xpcString);
            xpc_release(xpcString);
        }
        xpc_dictionary_set_value(message, PARAM_TOOL_PARAMS, paramsArray);
        xpc_release(paramsArray);
    }
    xpc_dictionary_set_data(message, PARAM_AUTHREF, extAuthorization, sizeof(*extAuthorization));
    
    retval = errAuthorizationToolExecuteFailure;
    if (trampolineConnection) {
        xpc_connection_send_message_with_reply(trampolineConnection, message, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_BACKGROUND, 0), ^(xpc_object_t event) {
            xpc_type_t type = xpc_get_type(event);
            const char *requestId = xpc_dictionary_get_string(event, XPC_REQUEST_ID);
            if (type == XPC_TYPE_ERROR) {
                os_log_error(AUTH_LOG, "Error when trying to communicate with the trampoline");
            }
            else if (requestId && strncmp(XPC_REPLY_MSG, requestId, strlen(XPC_REPLY_MSG)) == 0) {
                retval = (OSStatus)xpc_dictionary_get_int64(event, RETVAL_STATUS);
                if (newProcessPid && retval == errAuthorizationSuccess) {
                    *newProcessPid = (OSStatus)xpc_dictionary_get_uint64(event, RETVAL_CHILD_PID);
                }
            } else {
                os_log_error(AUTH_LOG, "Trampoline returned invalid data");
            }
            dispatch_semaphore_signal(sema);
        });
        dispatch_semaphore_wait(sema, DISPATCH_TIME_FOREVER);
    } else {
        os_log_error(AUTH_LOG, "Unable to establish connection to the trampoline");
    }
    dispatch_release(sema);
    
finish:
    if (message) {
        xpc_release(message);
    }
    return retval;
}
