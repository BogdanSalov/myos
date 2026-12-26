/* Places and sizes for programs that show files (lib/libgui/include/gui_files.h) */
#include <gui_files.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define C_TEXT   0xE8EDF5
#define C_FOLDER 0xE4B65B
#define C_DISK   0x7FB0E8
#define C_LED    0x141A24

static int is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static size_t read_mounts(char *out, size_t size) {
    int fd = open("/proc/mounts", O_RDONLY | O_CLOEXEC);
    size_t n = 0;
    if(fd >= 0) {
        ssize_t r;
        while(n < size - 1 && (r = read(fd, out + n, size - 1 - n)) > 0) n += (size_t)r;
        close(fd);
    }
    out[n] = 0;
    return n;
}

uint32_t gui_files_mounts(void) {
    char text[4096];
    size_t n = read_mounts(text, sizeof(text));
    uint32_t hash = 2166136261u;    /* FNV-1a */
    for(size_t i = 0; i < n; i++) hash = (hash ^ (unsigned char)text[i]) * 16777619u;
    return hash;
}

typedef struct {
    gui_files_place_t *out;
    int count, max;
} places_t;

static void add(places_t *p, const char *label, const char *path, int disk) {
    if(p->count >= p->max || strlen(path) >= sizeof(p->out->path)) return;
    gui_files_place_t *place = &p->out[p->count++];
    snprintf(place->label, sizeof(place->label), "%s", label);
    strcpy(place->path, path);
    place->disk = disk;
}

/* "<source> <directory> <type> <mode>" per line. A disk is what isn't one of
 * the kernel's own filesystems; anything in /mnt was put there to be found. */
static void add_mounts(places_t *p) {
    char text[4096], *line = text;
    read_mounts(text, sizeof(text));
    while(*line) {
        char *next = line + strcspn(line, "\n");
        if(*next) *next++ = 0;
        char source[32], path[128], type[16], label[64];
        if(sscanf(line, "%31s %127s %15s", source, path, type) == 3 && strcmp(path, "/") != 0 &&
           (strncmp(path, "/mnt/", 5) == 0 || strncasecmp(type, "fat", 3) == 0 || strcmp(type, "ext4") == 0)) {
            const char *name = strrchr(path, '/') + 1;
            snprintf(label, sizeof(label), strncmp(source, "usb", 3) == 0 ? "USB drive (%s)" : "Disk (%s)", name);
            add(p, label, path, 1);
        }
        line = next;
    }
}

int gui_files_places(gui_files_place_t *out, int max) {
    static const char *const folders[] = {"Desktop", "Documents"};
    places_t p = {out, 0, max};
    const char *home = getenv("HOME");
    add(&p, "Root", "/", 1);
    /* "/": a program of the system, its folders are in the root */
    if(home && strcmp(home, "/") != 0 && is_dir(home)) add(&p, "Home", home, 0);
    else home = "";
    for(size_t i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
        char path[128];
        if(snprintf(path, sizeof(path), "%s/%s", home, folders[i]) < (int)sizeof(path) && is_dir(path))
            add(&p, folders[i], path, 0);
    }
    if(is_dir("/tmp")) add(&p, "tmp", "/tmp", 0);
    add_mounts(&p);
    return p.count;
}

void gui_files_paint_place(gui_renderer_t *r, gui_rect_t row, const gui_files_place_t *place) {
    int y = row.y + (row.h - 14) / 2;
    if(place->disk) {
        gui_render_fill(r, (gui_rect_t){row.x + 10, y + 2, 16, 10}, C_DISK);
        gui_render_fill(r, (gui_rect_t){row.x + 21, y + 8, 3, 2}, C_LED);
    } else {
        gui_render_fill(r, (gui_rect_t){row.x + 10, y, 7, 3}, C_FOLDER);
        gui_render_fill(r, (gui_rect_t){row.x + 10, y + 2, 15, 11}, C_FOLDER);
    }
    gui_render_text(r, row.x + 32, row.y + (row.h - 12) / 2, row.w - 40, place->label, C_TEXT, 1);
}

void gui_files_format_size(uint64_t bytes, char *out, size_t size) {
    static const char *const units[] = {"KB", "MB", "GB", "TB"};
    if(bytes < 1024) {
        snprintf(out, size, "%u B", (unsigned)bytes);
        return;
    }
    /* Tenths of the unit, rounded; what rounds to 1024 of it goes on to the next. */
    int unit = 0, shift = 10;
    uint64_t tenths;
    for(;; unit++, shift += 10) {
        uint64_t whole = bytes >> shift, rest = bytes & ((1ull << shift) - 1);
        tenths = whole * 10 + ((rest * 10 + (1ull << (shift - 1))) >> shift);
        if(tenths < 10235 || unit == 3) break;
    }
    if(tenths >= 1000 || tenths % 10 == 0)
        snprintf(out, size, "%llu %s", (unsigned long long)(tenths + 5) / 10, units[unit]);
    else
        snprintf(out, size, "%llu.%llu %s", (unsigned long long)tenths / 10,
                 (unsigned long long)tenths % 10, units[unit]);
}
