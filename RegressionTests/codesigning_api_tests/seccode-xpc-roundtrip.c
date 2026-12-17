#include <Security/Security.h>
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
#include <xpc/xpc.h>

static bool signed_sender_matches(xpc_object_t message, SecRequirementRef requirement)
{
    if (!message || xpc_get_type(message) != XPC_TYPE_DICTIONARY)
        return false;
    SecCodeRef code = NULL;
    OSStatus status = SecCodeCreateWithXPCMessage(message, kSecCSDefaultFlags, &code);
    if (status != errSecSuccess || !code) {
        fprintf(stderr, "message to code: %d\n", (int)status);
        return false;
    }
    status = SecCodeCheckValidity(code, kSecCSNoNetworkAccess, requirement);
    CFRelease(code);
    if (status != errSecSuccess)
        fprintf(stderr, "sender signed requirement: %d\n", (int)status);
    return status == errSecSuccess;
}

int main(void)
{
    alarm(20);
    SecRequirementRef requirement = NULL;
    OSStatus status = SecRequirementCreateWithString(CFSTR("identifier \"org.darling.probe.xpc-message-token\""),
        kSecCSDefaultFlags, &requirement);
    if (status != errSecSuccess || !requirement)
        return 2;

    xpc_object_t local = xpc_dictionary_create(NULL, NULL, 0);
    xpc_object_t otherKind = xpc_bool_create(true);
    SecCodeRef unusedCode = NULL;
    bool badObjectsRejected =
        SecCodeCreateWithXPCMessage(local, kSecCSDefaultFlags, &unusedCode) == errSecCSInvalidObjectRef &&
        SecCodeCreateWithXPCMessage(otherKind, kSecCSDefaultFlags, &unusedCode) == errSecCSInvalidObjectRef &&
        unusedCode == NULL;
    xpc_release(local);
    xpc_release(otherKind);

    xpc_connection_t listener = xpc_connection_create(NULL, NULL);
    xpc_connection_set_event_handler(listener, ^(xpc_object_t event) {
        if (xpc_get_type(event) != XPC_TYPE_CONNECTION)
            return;
        xpc_connection_t peer = (xpc_connection_t)event;
        xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {
            if (xpc_get_type(message) != XPC_TYPE_DICTIONARY)
                return;
            xpc_object_t reply = xpc_dictionary_create_reply(message);
            if (!reply)
                return;
            xpc_dictionary_set_bool(reply, "request verified", signed_sender_matches(message, requirement));
            xpc_connection_send_message(peer, reply);
            xpc_release(reply);
        });
        xpc_connection_activate(peer);
    });
    xpc_connection_activate(listener);

    xpc_endpoint_t endpoint = xpc_endpoint_create(listener);
    xpc_connection_t client = xpc_connection_create_from_endpoint(endpoint);
    xpc_release(endpoint);
    xpc_connection_set_event_handler(client, ^(__unused xpc_object_t event) {});
    xpc_connection_activate(client);

    xpc_object_t request = xpc_dictionary_create(NULL, NULL, 0);
    xpc_object_t reply = xpc_connection_send_message_with_reply_sync(client, request);
    bool syncSender = signed_sender_matches(reply, requirement);
    bool syncRequest = syncSender && xpc_dictionary_get_bool(reply, "request verified");
    if (reply)
        xpc_release(reply);

    __block bool asyncSender = false;
    __block bool asyncRequest = false;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    xpc_connection_send_message_with_reply(client, request, NULL, ^(xpc_object_t asyncReply) {
        asyncSender = signed_sender_matches(asyncReply, requirement);
        asyncRequest = asyncSender && xpc_dictionary_get_bool(asyncReply, "request verified");
        dispatch_semaphore_signal(done);
    });
    xpc_release(request);
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC)))
        return 3;
    dispatch_release(done);
    xpc_connection_cancel(client);
    xpc_connection_cancel(listener);
    xpc_release(client);
    xpc_release(listener);
    CFRelease(requirement);

    printf("invalid objects rejected=%d sync request=%d sync reply=%d async request=%d async reply=%d\n",
        badObjectsRejected, syncRequest, syncSender, asyncRequest, asyncSender);
    return !(badObjectsRejected && syncRequest && syncSender && asyncRequest && asyncSender);
}
