/*
 * fontd: userspace font registry and immutable font-file provider.
 *
 * Discovers fonts in /config/fontd and /assets/fonts and serves read-only
 * VMOs, one per file for all clients. At boot --console supplies the framebuffer console's glyph masks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <libsys.h>
#include <font.h>
#include <fb.h>
#include <gui_terminal.h>

#define FONT_DIR             "/assets/fonts"
#define FONT_MAX_ENTRIES     128u
#define FONT_MAX_FILE_SIZE   (64ULL << 20)
#define FONT_MAX_CLIENTS     16u
#define FONT_IO_CHUNK        4096u

typedef struct font_record {
    font_info_t info;
    char path[256];
    mx_handle_t vmo;            /* The file as its clients share it, once one asked. */
    struct timespec changed;    /* The file's time then. */
} font_record_t;

static font_record_t registry_entries[FONT_MAX_ENTRIES];
static uint32_t registry_count;
static mx_handle_t clients[FONT_MAX_CLIENTS];
static mx_handle_t registry = MX_HANDLE_INVALID;
static mx_handle_t service = MX_HANDLE_INVALID;

static int utf8_valid(const unsigned char *s, size_t length) {
    size_t i = 0;
    while(i < length) {
        unsigned char a = s[i++];
        if(a < 0x80) {
            if(a < 0x20 || a == 0x7f)
                return 0;
            continue;
        }
        if(a >= 0xc2 && a <= 0xdf) {
            if(i >= length || (s[i] & 0xc0) != 0x80)
                return 0;
            i++;
            continue;
        }
        if(a >= 0xe0 && a <= 0xef) {
            if(i + 1 >= length)
                return 0;
            unsigned char b = s[i], c = s[i + 1];
            if((b & 0xc0) != 0x80 || (c & 0xc0) != 0x80 ||
               (a == 0xe0 && b < 0xa0) || (a == 0xed && b >= 0xa0))
                return 0;
            i += 2;
            continue;
        }
        if(a >= 0xf0 && a <= 0xf4) {
            if(i + 2 >= length)
                return 0;
            unsigned char b = s[i], c = s[i + 1], d = s[i + 2];
            if((b & 0xc0) != 0x80 || (c & 0xc0) != 0x80 || (d & 0xc0) != 0x80 ||
               (a == 0xf0 && b < 0x90) || (a == 0xf4 && b >= 0x90))
                return 0;
            i += 3;
            continue;
        }
        return 0;
    }
    return 1;
}

static uint64_t font_id(const char *filename) {
    uint64_t hash = 14695981039346656037ULL;
    for(const unsigned char *p = (const unsigned char *)filename; *p; p++) {
        hash ^= *p;
        hash *= 1099511628211ULL;
    }
    return hash ? hash : 1;
}

static int has_suffix(const char *name, const char *suffix) {
    size_t n = strlen(name), m = strlen(suffix);
    if(n <= m)
        return 0;
    name += n - m;
    while(*name && *suffix) {
        char a = *name++, b = *suffix++;
        if(a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if(b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if(a != b)
            return 0;
    }
    return *name == 0 && *suffix == 0;
}

static void scan_font_directory(const char *directory, unsigned depth) {
    DIR *dir;
    struct dirent *entry;
    if(depth > 4)
        return;
    dir = opendir(directory);
    if(dir == 0)
        return;

    while((entry = readdir(dir)) != 0 && registry_count < FONT_MAX_ENTRIES) {
        size_t n = strlen(entry->d_name);
        char path[256];
        struct stat st;
        if(entry->d_name[0] == '.')
            continue;
        if(snprintf(path, sizeof(path), "%s/%s", directory,
                    entry->d_name) >= (int)sizeof(path))
            continue;
        if(stat(path, &st) != 0)
            continue;
        if(S_ISDIR(st.st_mode)) {
            scan_font_directory(path, depth + 1);
            continue;
        }
        if(!S_ISREG(st.st_mode) ||
           !utf8_valid((const unsigned char *)entry->d_name, n))
            continue;

        size_t ext = 4;
        uint32_t format = 0;
        if(has_suffix(entry->d_name, ".ttf"))
            format = FONT_FORMAT_TTF;
        else if(has_suffix(entry->d_name, ".otf"))
            format = FONT_FORMAT_OTF;
        else
            continue;
        if(n <= ext || n - ext >= FONT_NAME_MAX ||
           n >= FONT_FILENAME_MAX || st.st_size <= 0 ||
           (uint64_t)st.st_size > FONT_MAX_FILE_SIZE)
            continue;

        uint64_t id = font_id(path);
        int duplicate = 0;
        for(uint32_t i = 0; i < registry_count; i++)
            if(registry_entries[i].info.id == id)
                duplicate = 1;
        if(duplicate)
            continue;

        font_record_t *record = &registry_entries[registry_count++];
        memset(record, 0, sizeof(*record));
        record->vmo = MX_HANDLE_INVALID;
        record->info.id = id;
        record->info.size = (uint64_t)st.st_size;
        record->info.format = format;
        memcpy(record->info.name, entry->d_name, n - ext);
        record->info.name[n - ext] = 0;
        memcpy(record->info.filename, entry->d_name, n + 1);
        memcpy(record->path, path, strlen(path) + 1);
        printf("fontd: discovered '%s' (%s, %llu bytes, id=%llu)\n",
               record->path, format == FONT_FORMAT_TTF ? "TTF" : "OTF",
               (unsigned long long)record->info.size,
               (unsigned long long)record->info.id);
    }
    closedir(dir);
}

static void scan_fonts(void) {
    for(uint32_t i = 0; i < registry_count; i++)
        if(registry_entries[i].vmo != MX_HANDLE_INVALID)
            mx_handle_close(registry_entries[i].vmo);
    registry_count = 0;
    /* Support both the documented configuration location and packaged assets.
     * Walk subdirectories so families such as noto-sans/regular.ttf are found. */
    scan_font_directory("/config/fontd", 0);
    scan_font_directory("/assets/fonts", 0);

    /* Keep the registry deterministic without depending on libc qsort. */
    for(uint32_t i = 1; i < registry_count; i++) {
        font_record_t item = registry_entries[i];
        uint32_t j = i;
        while(j > 0 && strcmp(registry_entries[j - 1].info.name, item.info.name) > 0) {
            registry_entries[j] = registry_entries[j - 1];
            j--;
        }
        registry_entries[j] = item;
    }
}

static font_record_t *find_font(uint64_t id) {
    for(uint32_t i = 0; i < registry_count; i++)
        if(registry_entries[i].info.id == id)
            return &registry_entries[i];
    return 0;
}

static mx_status_t load_font(font_record_t *record, mx_handle_t *out) {
    int fd;
    struct stat st;
    mx_handle_t vmo = MX_HANDLE_INVALID;
    unsigned char *file_data;
    uint64_t offset = 0;
    mx_status_t status = MX_OK;

    *out = MX_HANDLE_INVALID;
    printf("fontd: opening '%s'\n", record->path);
    fd = open(record->path, O_RDONLY);
    if(fd < 0) {
        fprintf(stderr, "fontd: open('%s') failed: %d\n", record->path, errno);
        return MX_ERR_NOT_FOUND;
    }
    if(fstat(fd, &st) != 0 || st.st_size <= 0 ||
       (uint64_t)st.st_size > FONT_MAX_FILE_SIZE) {
        close(fd);
        return MX_ERR_INVALID_ARGS;
    }

    file_data = (unsigned char *)malloc((size_t)st.st_size);
    if(file_data == 0) {
        close(fd);
        return MX_ERR_NO_MEMORY;
    }
    while(offset < (uint64_t)st.st_size) {
        ssize_t got = read(fd, file_data + offset, (size_t)((uint64_t)st.st_size - offset));
        if(got < 0 && errno == EINTR)
            continue;
        if(got <= 0) {
            status = MX_ERR_CANCELED;
            break;
        }
        offset += (uint64_t)got;
    }
    close(fd);
    if(status != MX_OK) {
        free(file_data);
        return status;
    }

    status = mx_vmo_create((uint64_t)st.st_size, 0, &vmo);
    if(status != MX_OK)
        fprintf(stderr, "fontd: VMO creation for '%s' failed (%d)\n",
                record->path, status);
    offset = 0;
    while(status == MX_OK && offset < (uint64_t)st.st_size) {
        uint64_t chunk = (uint64_t)st.st_size - offset;
        if(chunk > FONT_IO_CHUNK)
            chunk = FONT_IO_CHUNK;
        uint64_t written = 0;
        status = mx_vmo_write(vmo, file_data + offset, offset, chunk, &written);
        if(status == MX_OK && written != chunk)
            status = MX_ERR_CANCELED;
        offset += status == MX_OK ? chunk : 0;
    }
    free(file_data);
    if(status != MX_OK) {
        fprintf(stderr, "fontd: VMO population for '%s' failed (%d)\n",
                record->path, status);
        if(vmo != MX_HANDLE_INVALID)
            mx_handle_close(vmo);
        return status;
    }

    mx_handle_t readonly = MX_HANDLE_INVALID;
    status = mx_handle_replace(vmo,
        MX_RIGHT_READ | MX_RIGHT_MAP | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER,
        &readonly);
    if(status != MX_OK) {
        fprintf(stderr, "fontd: read-only handle creation for '%s' failed (%d)\n",
                record->path, status);
        mx_handle_close(vmo);
        return status;
    }
    /* Only what FreeType can read goes to the clients */
    gui_font_t *font;
    int parsed = gui_font_create_from_vmo(&font, readonly, 12);
    if(parsed != GUI_FONT_OK) {
        fprintf(stderr, "fontd: '%s' is not a usable font (error=%d, size=%llu)\n",
                record->path, parsed, (unsigned long long)st.st_size);
        mx_handle_close(readonly);
        return MX_ERR_INVALID_ARGS;
    }
    gui_font_destroy(font);
    printf("fontd: loaded '%s' as read-only VMO (%llu bytes)\n",
           record->path, (unsigned long long)st.st_size);
    *out = readonly;
    record->info.size = (uint64_t)st.st_size;
    return MX_OK;
}

/* All clients map the same read-only memory. A file that was replaced is read
 * again; who has the old one keeps it. */
static mx_status_t share_font(font_record_t *record, mx_handle_t *out) {
    struct stat st;
    *out = MX_HANDLE_INVALID;
    if(stat(record->path, &st) != 0)
        return MX_ERR_NOT_FOUND;
    if(record->vmo != MX_HANDLE_INVALID &&
       ((uint64_t)st.st_size != record->info.size || st.st_mtim.tv_sec != record->changed.tv_sec ||
        st.st_mtim.tv_nsec != record->changed.tv_nsec)) {
        mx_handle_close(record->vmo);
        record->vmo = MX_HANDLE_INVALID;
    }
    if(record->vmo == MX_HANDLE_INVALID) {
        mx_status_t status = load_font(record, &record->vmo);
        if(status != MX_OK)
            return status;
        record->changed = st.st_mtim;
    }
    return mx_handle_duplicate(record->vmo, MX_RIGHT_READ | MX_RIGHT_MAP | MX_RIGHT_DUPLICATE | MX_RIGHT_TRANSFER, out);
}

static void reply_header(font_reply_t *reply, uint32_t op, mx_status_t status) {
    memset(reply, 0, sizeof(*reply));
    reply->version = FONT_PROTOCOL_VERSION;
    reply->op = op;
    reply->status = status;
    reply->next = UINT32_MAX;
}

static int serve_request(mx_handle_t channel) {
    font_request_t request;
    font_reply_t reply;
    mx_handle_t received[MX_CHANNEL_MAX_HANDLES];
    mx_handle_t result_handle = MX_HANDLE_INVALID;
    uint32_t bytes = 0, handles = 0;
    mx_status_t status = mx_channel_read(channel, &request, sizeof(request),
                                         received, MX_CHANNEL_MAX_HANDLES,
                                         &bytes, &handles);
    if(status != MX_OK || bytes != sizeof(request)) {
        for(uint32_t i = 0; i < handles; i++)
            mx_handle_close(received[i]);
        mx_handle_close(channel);
        return 0;
    }
    if(handles) {
        for(uint32_t i = 0; i < handles; i++)
            mx_handle_close(received[i]);
        mx_handle_close(channel);
        return 0;
    }

    reply_header(&reply, request.op, MX_OK);
    if(request.version != FONT_PROTOCOL_VERSION || request.reserved != 0) {
        reply.status = MX_ERR_INVALID_ARGS;
    } else if(request.op == FONT_OP_LIST) {
        uint32_t start = request.start;
        if(start > registry_count) {
            reply.status = MX_ERR_OUT_OF_RANGE;
        } else {
            uint32_t remaining = registry_count - start;
            reply.count = remaining > FONT_PAGE_SIZE ? FONT_PAGE_SIZE : remaining;
            reply.total = registry_count;
            for(uint32_t i = 0; i < reply.count; i++)
                reply.data.fonts[i] = registry_entries[start + i].info;
            reply.next = start + reply.count < registry_count ?
                         start + reply.count : UINT32_MAX;
        }
    } else if(request.op == FONT_OP_OPEN) {
        font_record_t *record = find_font(request.id);
        if(record == 0) {
            reply.status = MX_ERR_NOT_FOUND;
        } else {
            status = share_font(record, &result_handle);
            reply.status = status;
            if(status == MX_OK)
                reply.data.opened = record->info;
        }
    } else if(request.op == FONT_OP_REFRESH) {
        scan_fonts();
        reply.total = registry_count;
    } else {
        reply.status = MX_ERR_INVALID_ARGS;
    }

    uint32_t reply_size = (uint32_t)offsetof(font_reply_t, data);
    if(reply.status == MX_OK && request.op == FONT_OP_LIST)
        reply_size += reply.count * sizeof(font_info_t);
    else if(reply.status == MX_OK && request.op == FONT_OP_OPEN)
        reply_size += sizeof(font_info_t);

    status = mx_channel_write(channel, &reply, reply_size,
                              result_handle != MX_HANDLE_INVALID ? &result_handle : 0,
                              result_handle != MX_HANDLE_INVALID ? 1 : 0);
    if(status != MX_OK) {
        if(result_handle != MX_HANDLE_INVALID)
            mx_handle_close(result_handle);
        mx_handle_close(channel);
        return 0;
    }
    return 1;
}

static void accept_clients(void) {
    while(1) {
        mx_handle_t channel;
        mx_status_t status = mx_svc_accept(service, 0, &channel);
        if(status != MX_OK)
            break;
        int slot = -1;
        for(uint32_t i = 0; i < FONT_MAX_CLIENTS; i++) {
            if(clients[i] == MX_HANDLE_INVALID) {
                slot = (int)i;
                break;
            }
        }
        if(slot < 0)
            mx_handle_close(channel);
        else
            clients[slot] = channel;
    }
}

/* Runs before seatd takes the framebuffer. The kernel only receives fixed
 * size pixel masks, never a font file or a userspace pointer to retain. */
static int install_console_font(void) {
    static fb_console_font_t masks;
    uint32_t pixels[FB_FONT_HEIGHT * FB_FONT_WIDTH];
    gui_canvas_t canvas;
    gui_font_t *font = NULL;
    int best = -1;
    scan_fonts();
    for(uint32_t i = 0; i < registry_count && best < 3; i++) {
        gui_font_t *candidate;
        mx_handle_t vmo;
        if(load_font(&registry_entries[i], &vmo) != MX_OK)
            continue;
        int rc = gui_font_create_from_vmo(&candidate, vmo, 12);
        mx_handle_close(vmo);
        if(rc != GUI_FONT_OK) continue;
        int rank = gui_font_preference(candidate, 1);
        if(rank > best) {
            gui_font_destroy(font);
            font = candidate;
            best = rank;
        } else {
            gui_font_destroy(candidate);
        }
    }
    if(!font) {
        fprintf(stderr, "fontd: no usable font for the framebuffer console\n");
        return 1;
    }
    gui_canvas_init(&canvas, pixels, FB_FONT_WIDTH, FB_FONT_HEIGHT, FB_FONT_WIDTH);
    for(unsigned slot = 32; slot < FB_FONT_COUNT; slot++) {
        memset(pixels, 0, sizeof(pixels));
        gui_terminal_glyph(font, &canvas, 0, 0, 1, fb_font_codepoint(slot), 0xffffff);
        /* White on black gives 8-bit coverage in each color channel. */
        for(unsigned y = 0; y < FB_FONT_HEIGHT; y++)
            for(unsigned x = 0; x < FB_FONT_WIDTH; x++)
                masks.alpha[slot][y][x] = (uint8_t)pixels[y * FB_FONT_WIDTH + x];
    }
    gui_font_destroy(font);
    int fd = open("/dev/fb", O_RDWR);
    if(fd < 0) return 1;
    int rc = ioctl(fd, FBIO_SET_CONSOLE_FONT, &masks);
    close(fd);
    return rc < 0;
}

int main(int argc, char **argv) {
    if(argc == 2 && strcmp(argv[1], "--console") == 0)
        return install_console_font();
    for(uint32_t i = 0; i < FONT_MAX_CLIENTS; i++)
        clients[i] = MX_HANDLE_INVALID;

    mx_status_t status = mx_svc_root(&registry);
    if(status == MX_OK)
        status = mx_svc_register(registry, FONT_SERVICE_NAME, &service);
    if(status != MX_OK) {
        fprintf(stderr, "fontd: cannot register service '%s' (%d)\n",
                FONT_SERVICE_NAME, status);
        return 1;
    }

    scan_fonts();
    printf("fontd: registered '%s', %u font files in %s\n",
           FONT_SERVICE_NAME, registry_count, FONT_DIR);

    for(;;) {
        mx_waitset_t waitset;
        mx_wait_result_t results[1 + FONT_MAX_CLIENTS];
        uint32_t count = 0;
        mx_waitset_init(&waitset);
        mx_waitset_add(&waitset, service,
                       MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        for(uint32_t i = 0; i < FONT_MAX_CLIENTS; i++) {
            if(clients[i] != MX_HANDLE_INVALID)
                mx_waitset_add(&waitset, clients[i],
                               MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i + 1);
        }
        status = mx_waitset_wait(&waitset, MX_TIME_INFINITE, results,
                                 1 + FONT_MAX_CLIENTS, &count);
        if(status != MX_OK && status != MX_ERR_INTERRUPTED)
            continue;
        if(mx_object_wait_one(service, MX_SIGNAL_PEER_CLOSED, 0, 0) == MX_OK) {
            fprintf(stderr, "fontd: service registry disconnected\n");
            return 1;
        }
        accept_clients();
        for(uint32_t i = 0; i < FONT_MAX_CLIENTS; i++) {
            if(clients[i] == MX_HANDLE_INVALID)
                continue;
            mx_signals_t pending = 0;
            mx_status_t ws = mx_object_wait_one(clients[i],
                MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, &pending);
            if(ws != MX_OK)
                continue;
            if((pending & MX_SIGNAL_READABLE) && !serve_request(clients[i])) {
                clients[i] = MX_HANDLE_INVALID;
                continue;
            }
            if(clients[i] != MX_HANDLE_INVALID &&
               mx_object_wait_one(clients[i], MX_SIGNAL_PEER_CLOSED, 0, 0) == MX_OK) {
                mx_handle_close(clients[i]);
                clients[i] = MX_HANDLE_INVALID;
            }
        }
    }
    return 0;
}
