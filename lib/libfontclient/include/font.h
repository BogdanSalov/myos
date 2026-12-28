#ifndef MYOS_FONT_H
#define MYOS_FONT_H

/* Public client API and wire protocol for fontd. All text fields are UTF-8. */
#include <libsys.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FONT_SERVICE_NAME       "font"
#define FONT_PROTOCOL_VERSION   1u
#define FONT_PAGE_SIZE          16u
#define FONT_NAME_MAX           96u
#define FONT_FILENAME_MAX       128u

#define FONT_FORMAT_TTF         1u
#define FONT_FORMAT_OTF         2u

typedef enum font_opcode {
    FONT_OP_LIST = 1,
    FONT_OP_OPEN,
    FONT_OP_REFRESH
} font_opcode_t;

/* Stable while the font's filename remains unchanged. */
typedef struct font_info {
    uint64_t id;
    uint64_t size;
    uint32_t format;
    uint32_t flags;             /* Reserved; zero in protocol version 1. */
    char name[FONT_NAME_MAX];   /* UTF-8 filename without the extension. */
    char filename[FONT_FILENAME_MAX];
} font_info_t;

typedef struct font_request {
    uint32_t version;
    uint32_t op;
    uint32_t start;             /* FONT_OP_LIST: first entry in this page. */
    uint32_t reserved;
    uint64_t id;                /* FONT_OP_OPEN: font identifier. */
} font_request_t;

typedef struct font_reply {
    uint32_t version;
    uint32_t op;
    int32_t status;
    uint32_t count;
    uint32_t total;
    uint32_t next;              /* UINT32_MAX when there is no next page. */
    uint32_t reserved;
    union {
        font_info_t fonts[FONT_PAGE_SIZE];
        font_info_t opened;     /* FONT_OP_OPEN only. */
    } data;
} font_reply_t;

typedef struct font_client {
    mx_handle_t channel;
} font_client_t;

mx_status_t font_connect(mx_handle_t registry, font_client_t *client);
void font_disconnect(font_client_t *client);

/* One page of the registry. count/total/next may be NULL. */
mx_status_t font_list(font_client_t *client, uint32_t start,
                      font_info_t *out, uint32_t capacity,
                      uint32_t *count, uint32_t *total, uint32_t *next);

/* Returns a read-only VMO containing the complete font file. Close it with
 * mx_handle_close(); map it with MX_VM_PERM_READ when parsing/rasterizing. */
mx_status_t font_open(font_client_t *client, uint64_t id,
                      mx_handle_t *out_vmo, font_info_t *out_info);

/* Match installed fonts using their actual OpenType family, style and cmap.
 * family may be NULL; weight 100..900 (0 = 400). Required codepoints must all
 * be present, even when a different family is selected as a fallback.
 * The returned VMO is read-only and owned by the caller. No wire ABI change. */
mx_status_t font_match(font_client_t *, const char *family, unsigned weight, int italic,
                       const uint32_t *required, size_t required_count,
                       mx_handle_t *out_vmo, font_info_t *out_info);

/* Rescan /assets/fonts. Existing open VMOs remain valid and immutable. */
mx_status_t font_refresh(font_client_t *client);

#ifdef __cplusplus
}
#endif

#endif
