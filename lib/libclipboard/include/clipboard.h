#ifndef MYOS_CLIPBOARD_H
#define MYOS_CLIPBOARD_H

/*
 * The clipboard of all programs: the client side and the protocol of clipd
 * (system/services/clipd, service "clipboard").
 *
 * GUI programs need nothing of this: the widgets of libgui and term copy and
 * paste by themselves (gui_edit.h).
 *
 * The contents travel as VMOs, not in messages: SET gives clipd one to copy
 * from, GET returns a read-only handle to clipd's copy. That copy never
 * changes: the next SET makes a new one, so a reader isn't disturbed. Every
 * subject (user) has a clipboard of its own, chosen by the subject init's
 * registry reports for the connection.
 */

#include <libsys.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLIPBOARD_SERVICE_NAME  "clipboard"
#define CLIPBOARD_MAX_SIZE      (8u << 20)

// What the bytes are
#define CLIPBOARD_TEXT          1u      // UTF-8, lines end with \n, no terminating 0
/* Files and folders to paste: CLIPBOARD_FILES_COPY or _CUT, then absolute paths,
 * every one of these strings with its terminating 0. Files (apps/fileman) */
#define CLIPBOARD_FILES         2u
#define CLIPBOARD_FILES_COPY    "copy"
#define CLIPBOARD_FILES_CUT     "cut"

typedef enum clipboard_opcode {
    CLIPBOARD_OP_SET = 1,   // format, size + a VMO (READ) -> status. Size 0, no VMO: empties it
    CLIPBOARD_OP_GET,       // format -> size + a VMO (READ, MAP). MX_ERR_NOT_FOUND: nothing of that format
    CLIPBOARD_OP_INFO       // format -> size, without the VMO
} clipboard_opcode_t;

typedef struct clipboard_msg {      // requests and replies
    uint32_t op;                    // CLIPBOARD_OP_*, the same in the reply
    int32_t status;                 // reply: MX_OK or MX_ERR_*
    uint32_t format;
    uint32_t size;
} clipboard_msg_t;

/* registry: a registry channel, MX_HANDLE_INVALID = the one this program was
 * started with. Each call makes its own connection, so a restart of clipd
 * goes unnoticed; one that doesn't answer gives MX_ERR_TIMED_OUT. */
mx_status_t clipboard_set(mx_handle_t registry, uint32_t format, const void *data, size_t size);
/* A malloc'd copy with a 0 after it (not counted in size). */
mx_status_t clipboard_get(mx_handle_t registry, uint32_t format, char **data, size_t *size);
mx_status_t clipboard_info(mx_handle_t registry, uint32_t format, size_t *size);

#ifdef __cplusplus
}
#endif

#endif
