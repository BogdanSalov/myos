#ifndef MYOS_AUTH_H
#define MYOS_AUTH_H

/*
 * Users: the client side and the protocol of authd (system/services/authd, service "auth").
 *
 * The kernel knows only subjects (mx_subject_*). authd keeps the accounts and
 * makes the subject of a user, and gives a handle to it to whoever proves to be
 * that user. The handle is the session: programs started in it (auth_spawn)
 * run as the user. The ids of the user are in the subject's badge, where the
 * POSIX calls (getuid) and services find them (auth_badge_uid).
 */

#include <libsys.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUTH_SERVICE_NAME   "auth"
#define AUTH_NAME_MAX       MX_SUBJECT_NAME_MAX
#define AUTH_PATH_MAX       96
#define AUTH_PASSWORD_MAX   128

// What the user may do
#define AUTH_ROLE_SYSTEM    0u      // everything: runs in the system's own subject
#define AUTH_ROLE_ADMIN     1u      // own files, other disks, network settings, power
#define AUTH_ROLE_USER      2u      // own files

// flags of auth_user_t. The system sees them all, a user those of the own account
#define AUTH_USER_NO_PASSWORD (1u << 0)     // only the system can start a session (the consoles)
#define AUTH_USER_DESKTOP     (1u << 1)     // the desktop of this account comes first at the start
#define AUTH_USER_AUTOMATIC   (1u << 2)     // and opens without asking for the password

typedef struct auth_user {
    uint32_t uid, gid;
    uint32_t role;                  // AUTH_ROLE_*
    uint32_t flags;                 // AUTH_USER_*
    char name[AUTH_NAME_MAX];
    char home[AUTH_PATH_MAX];
    char shell[AUTH_PATH_MAX];
    char new_name[AUTH_NAME_MAX];   // it gets this one once no program of the user runs; "": none
} auth_user_t;

typedef enum auth_opcode {
    AUTH_OP_LOGIN = 1,      // name, password -> user, handle to the subject
    AUTH_OP_SESSION,        // the same without a password, only for the system
    AUTH_OP_LOOKUP,         // name, or uid if it is empty -> user
    AUTH_OP_SET_PASSWORD,   // name, password (the old one; the system needs none), new_password
    AUTH_OP_ADD,            // name, role -> user (without a password); only the system
    AUTH_OP_REMOVE,         // name; only the system. Its home directory stays
    AUTH_OP_LIST,           // uid: a number from 0 on -> the user with that place in the list
    AUTH_OP_DESKTOP,        // -> the user with AUTH_USER_DESKTOP
    AUTH_OP_SET_DESKTOP,    // name, flags (AUTH_USER_AUTOMATIC), password -> user. The system or an
                            // admin, who can set AUTOMATIC only for the own account and proves it
    AUTH_OP_RENAME          // name, new_name, password -> user. The system, or an admin the own account
} auth_opcode_t;

typedef struct auth_request {
    uint32_t op;
    uint32_t uid;
    uint32_t role;
    uint32_t flags;
    char name[AUTH_NAME_MAX];
    char new_name[AUTH_NAME_MAX];
    char password[AUTH_PASSWORD_MAX];
    char new_password[AUTH_PASSWORD_MAX];
} auth_request_t;

typedef struct auth_reply {
    uint32_t op;
    int32_t status;
    auth_user_t user;
} auth_reply_t;

static inline uint32_t auth_badge_uid(uint64_t badge) {
    return (uint32_t) badge;
}

static inline uint32_t auth_badge_gid(uint64_t badge) {
    return (uint32_t) (badge >> 32);
}

// A channel to authd. registry MX_HANDLE_INVALID: the one this program was
// started with. Waits up to timeout for authd to start
mx_status_t auth_connect(mx_handle_t registry, mx_duration_t timeout, mx_handle_t *out);
// The user's subject, MX_ERR_ACCESS_DENIED: wrong name or password. user may be NULL
mx_status_t auth_login(mx_handle_t auth, const char *name, const char *password, auth_user_t *user,
                       mx_handle_t *subject);
// The same in two steps, for a program that can't wait: a wrong password is
// answered after a delay. finish: once auth is readable (or its peer closed); one
// login at a time on a channel
mx_status_t auth_login_start(mx_handle_t auth, const char *name, const char *password);
mx_status_t auth_login_finish(mx_handle_t auth, auth_user_t *user, mx_handle_t *subject);
// Without the password: only for programs of the system
mx_status_t auth_session(mx_handle_t auth, const char *name, auth_user_t *user, mx_handle_t *subject);
// name NULL: the user with uid
mx_status_t auth_lookup(mx_handle_t auth, const char *name, uint32_t uid, auth_user_t *user);
// An empty new_password removes it
mx_status_t auth_set_password(mx_handle_t auth, const char *name, const char *old_password,
                              const char *new_password);
mx_status_t auth_add_user(mx_handle_t auth, const char *name, uint32_t role, auth_user_t *user);
mx_status_t auth_remove_user(mx_handle_t auth, const char *name);
// The accounts one after the other: n from 0 on, until MX_ERR_NOT_FOUND
mx_status_t auth_list(mx_handle_t auth, uint32_t n, auth_user_t *user);

// Whose desktop comes first at the start (system/core/greeter). There is always one, unless
// all accounts are of the system: MX_ERR_NOT_FOUND, they get no desktop. An
// account without a password opens without a question, automatic or not
mx_status_t auth_desktop(mx_handle_t auth, auth_user_t *user);
mx_status_t auth_set_desktop(mx_handle_t auth, const char *name, int automatic, const char *password);

/*
 * Another name for an account; password, groups and files stay. /home/<name>
 * is renamed too, unless there is such a directory. While programs of the user
 * run, they need the old one: then user->new_name says that it waits until they
 * have ended (the user logged out) or the next start. The old name as new_name:
 * it doesn't wait any more
 */
mx_status_t auth_rename_user(mx_handle_t auth, const char *name, const char *new_name,
                             const char *password, auth_user_t *user);

const char *auth_role_name(uint32_t role);      // "system", "admin", "user"
int auth_role_parse(const char *name, uint32_t *role);  // 1 if it is one

#define AUTH_ENV_MAX        64
// The environment of a user's program: base with the user's HOME, USER,
// LOGNAME and SHELL. env.envp points into env and base: keep both
typedef struct auth_env {
    char *envp[AUTH_ENV_MAX + 1];
    char home[AUTH_PATH_MAX + 8], user[AUTH_NAME_MAX + 8], logname[AUTH_NAME_MAX + 8],
         shell[AUTH_PATH_MAX + 8];
} auth_env_t;
void auth_environment(const auth_user_t *user, char *const base[], auth_env_t *env);

/*
 * Starts a program as the user: mx_spawn_as in its subject, in its environment
 * (made from s->envp) and with a registry channel of its own as startup handle 0
 * before s->handles (which move, like with mx_spawn). registry as in auth_connect
 */
mx_status_t auth_spawn(mx_handle_t registry, mx_handle_t subject, const auth_user_t *user,
                       const mx_spawn_t *s, mx_handle_t *proc);

// The shell of the user at home (in / without a home directory): what a login
// starts. path and argv NULL: the user's shell, else this program. options:
// MX_SPAWN_*, envp: the base of its environment
mx_status_t auth_spawn_session(mx_handle_t registry, mx_handle_t subject, const auth_user_t *user,
                               const char *path, char *const argv[], char *const envp[],
                               uint32_t options, mx_handle_t *proc);

// auth_spawn_session with the caller's registry and environment, then waits: the exit
// code of the program, 1 if it was killed or didn't start (said why). Closes subject
int auth_run_session(mx_handle_t subject, const auth_user_t *user, const char *path, char *const argv[]);

// A new system says who can log in: "Accounts without a password: root, user".
// out is "" when they all have one
void auth_open_accounts(mx_handle_t auth, char *out, size_t size);

// Asks on the terminal: a line from descriptor 0, without the echo if hidden
// (passwords). 0 at the end of input
int auth_ask(const char *prompt, char *out, size_t size, int hidden);

#ifdef __cplusplus
}
#endif

#endif
