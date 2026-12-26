#ifndef LIBSYS_SVC_H
#define LIBSYS_SVC_H

#include <libsys/types.h>
#include <libsys/status.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The service registry of init (system/core/init/init.c serves it). Every program
 * init starts with mx_process_spawn (the entries of init.cfg without a
 * terminal) gets startup handle 0: a channel to init, the "registry
 * channel". Over it a program can
 *   - register a name: init gives back a channel on which it then receives
 *     one MX_SVC_CONNECT message (with one channel end) per client;
 *   - connect to a name: init makes a channel, sends one end to the service
 *     and gives the other to the caller;
 *   - clone the registry channel, to hand the copy to a program it starts
 *     (channel ends have no MX_RIGHT_DUPLICATE). With a subject the copy
 *     speaks for that subject: a login program hands it to the session.
 * A registry channel belongs to a subject (mx_subject_*), the system's for
 * what init starts. A service gets a handle to the subject of each client with
 * the connection, so it knows whom it serves and can act for them. Names
 * registered by the system are open to all and can't be taken by others; a
 * name another subject registers is seen only by that subject.
 * A name stays registered while the service holds its end of the channel
 * register gave; once it closes it (or ends) the name is free again.
 * Calls on one registry channel are synchronous (mx_channel_call): one at a
 * time per channel.
 */

#define MX_SVC_NAME_MAX     32      // with the terminating 0

// Requests (client -> init) and the messages init sends
#define MX_SVC_CONNECT      1       // name -> reply with a channel to the service
#define MX_SVC_REGISTER     2       // name -> reply with the channel connections arrive on
#define MX_SVC_CLONE        3       // [subject] -> reply with another registry channel
#define MX_SVC_REPLY        0x100   // init's answer: status, and one handle when MX_OK

// The one message format of the protocol. Handles: CONNECT to a service has the
// channel and, unless the client is the system, its subject; CLONE may have a
// subject; the reply has one when MX_OK
typedef struct mx_svc_msg {
    uint32_t op;                    // MX_SVC_*
    int32_t status;                 // MX_SVC_REPLY: MX_OK or MX_ERR_*
    char name[MX_SVC_NAME_MAX];     // CONNECT, REGISTER: 0-terminated
} mx_svc_msg_t;

// The registry channel init gave this program (startup handle 0);
// MX_ERR_NOT_FOUND when it has none (not started by init)
mx_status_t mx_svc_root(mx_handle_t *out);
// A channel to the service registered as name. MX_ERR_NOT_FOUND: no such service
mx_status_t mx_svc_connect(mx_handle_t root, const char *name, mx_handle_t *out);
// Registers name; out gets the channel where clients' connections arrive.
// MX_ERR_ALREADY_EXISTS: a running service has it
mx_status_t mx_svc_register(mx_handle_t root, const char *name, mx_handle_t *out);
// The next client of a registered service (waits up to timeout): out gets
// the service's end of a channel to that client
mx_status_t mx_svc_accept(mx_handle_t service, mx_duration_t timeout, mx_handle_t *out);
// The same, and subject gets the client's (MX_RIGHTS_SUBJECT, the caller closes
// it); MX_HANDLE_INVALID: the client is the system
mx_status_t mx_svc_accept_client(mx_handle_t service, mx_duration_t timeout, mx_handle_t *out,
                                 mx_handle_t *subject);
// Another channel to the registry
mx_status_t mx_svc_clone(mx_handle_t root, mx_handle_t *out);
// Another channel that speaks for subject (MX_RIGHTS_SUBJECT: who can start
// programs in it may speak for it). The handle stays the caller's
mx_status_t mx_svc_clone_as(mx_handle_t root, mx_handle_t subject, mx_handle_t *out);

#ifdef __cplusplus
}
#endif

#endif
