#ifndef MYOS_APP_H
#define MYOS_APP_H

/* Public client API and wire protocol for appd. */
#include <libsys.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APP_SERVICE_NAME       "app"
#define APP_MAX_APPS           64u
#define APP_MAX_INSTANCES       64u
#define APP_ID_MAX             64u
#define APP_NAME_MAX           96u
#define APP_EXEC_MAX           128u
#define APP_ARGS_MAX           192u
#define APP_ICON_MAX           96u
#define APP_CATEGORIES_MAX     128u
#define APP_TARGET_SHORT_MAX   256u  /* Original request size, used for short paths. */
#define APP_TARGET_MAX         512u

#define APP_FLAG_TERMINAL      (1u << 0)
#define APP_FLAG_WINDOWED      (1u << 1)
#define APP_FLAG_HIDDEN        (1u << 2)
#define APP_FLAG_NO_DISPLAY    (1u << 3)

#define APP_INSTANCE_RUNNING   (1u << 0)
#define APP_INSTANCE_EXITED    (1u << 1)

typedef enum app_opcode {
    APP_OP_LIST = 1,
    APP_OP_GET,
    APP_OP_LAUNCH,
    APP_OP_OPEN,          /* Open a file with its registered application. */
    APP_OP_SUBSCRIBE,     /* Transfers one event-channel endpoint to appd. */
    APP_OP_LIST_RUNNING,
    APP_OP_TERMINATE,
    APP_OP_REFRESH
} app_opcode_t;

typedef struct app_entry {
    char id[APP_ID_MAX];
    char name[APP_NAME_MAX];
    char exec[APP_EXEC_MAX];
    char args[APP_ARGS_MAX];
    char icon[APP_ICON_MAX];
    char categories[APP_CATEGORIES_MAX];
    uint32_t flags;
} app_entry_t;

typedef struct app_instance {
    char id[APP_ID_MAX];
    int32_t pid;
    int32_t status;             /* MX_WAIT_* status; meaningful after exit. */
    uint32_t flags;             /* APP_INSTANCE_* */
} app_instance_t;

typedef struct app_request {
    uint32_t op;
    uint32_t flags;             /* Reserved for future operation options. */
    int32_t value;              /* PID for APP_OP_TERMINATE. */
    char id[APP_ID_MAX];
    char target[APP_TARGET_MAX];/* Path for APP_OP_OPEN. */
} app_request_t;

typedef struct app_reply {
    uint32_t op;
    int32_t status;
    uint32_t count;
    uint32_t reserved;
    union {
        app_entry_t apps[APP_MAX_APPS];
        app_entry_t app;
        app_instance_t instances[APP_MAX_INSTANCES];
        struct { int32_t pid; } launch;
    } data;
} app_reply_t;

typedef enum app_event_type {
    APP_EVENT_CATALOG_CHANGED = 1
} app_event_type_t;

typedef struct app_event {
    uint32_t type;
    uint32_t count;             /* Number of applications in the new catalog. */
    uint64_t generation;        /* Monotonically increasing catalog revision. */
} app_event_t;

typedef struct app_client {
    mx_handle_t channel;
    mx_handle_t event_channel;  /* One-way event stream; invalid until subscribed. */
} app_client_t;

/* Connect through a registry channel; MX_HANDLE_INVALID means the process's own
 * registry (startup handle 0, as given by init, appd, sh or the compositor). */
mx_status_t app_connect(mx_handle_t registry, app_client_t *client);
void app_disconnect(app_client_t *client);
mx_status_t app_list(app_client_t *client, app_entry_t *out, uint32_t capacity, uint32_t *count);
mx_status_t app_get(app_client_t *client, const char *id, app_entry_t *out);
mx_status_t app_launch(app_client_t *client, const char *id, int32_t *pid);
mx_status_t app_launch_with_handles(app_client_t *client, const char *id,
                                    const int32_t *handles, uint32_t nhandles, int32_t *pid);
mx_status_t app_list_running(app_client_t *client, app_instance_t *out, uint32_t capacity, uint32_t *count);
mx_status_t app_terminate(app_client_t *client, int32_t pid);
/* Re-scan the application catalog; subscribers are notified if it changed. */
mx_status_t app_refresh(app_client_t *client);
/* Split Exec in place into a NULL-terminated argv. max includes the terminator.
 * Double quotes and backslash escapes are supported. Returns argc or -1. */
int app_split_exec(char *text, char **argv, int max);
/* Open an absolute path: a directory in Files, a .desktop shortcut (Application:
 * its Exec, Link: its URL target), or a file with its extension's application. */
mx_status_t app_open(app_client_t *client, const char *target);
/* Subscribe once; app_event_read is non-blocking (SHOULD_WAIT when empty). */
mx_status_t app_subscribe(app_client_t *client);
mx_status_t app_event_read(app_client_t *client, app_event_t *event);

#ifdef __cplusplus
}
#endif

#endif
