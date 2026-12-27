#include "folder.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The same as in video.desktop, but for the sound files */
const char folder_videos[] = "*.mkv;*.mp4;*.m4v;*.webm;*.avi;*.mov;"
                             "*.mpg;*.mpeg;*.vob;*.ts;*.mts;*.m2ts;*.flv;*.ogv;*.3gp";
const char folder_subtitles[] = "*.srt;*.ass;*.ssa;*.vtt";

static int has_extension(const char *name, const char *patterns) {
    const char *dot = strrchr(name, '.');
    if(!dot || dot == name)
        return 0;
    size_t n = strlen(dot);
    for(const char *p = patterns; p; p = strchr(p, ';')) {
        p += *p == ';';
        size_t length = strcspn(p, ";");
        if(length == n + 1 && !strncasecmp(p + 1, dot, n))
            return 1;
    }
    return 0;
}

int folder_is_subtitles(const char *name) {
    return has_extension(name, folder_subtitles);
}

typedef struct {
    char **name;
    int count;
} names_t;

static int compare(const void *a, const void *b) {
    return strcasecmp(*(char *const *)a, *(char *const *)b);
}

static void free_names(names_t *n) {
    for(int i = 0; i < n->count; i++)
        free(n->name[i]);
    free(n->name);
}

/* Those of the folder of path that begin with the first n bytes of its name */
static names_t list(const char *path, size_t n, const char *patterns) {
    names_t out = {0};
    const char *file = strrchr(path, '/');
    char *folder = file ? strndup(path, (size_t)(file - path) + 1) : strdup("./");
    file = file ? file + 1 : path;
    DIR *d = folder ? opendir(folder) : NULL;
    free(folder);
    for(struct dirent *e; d && (e = readdir(d));) {
        if(e->d_name[0] == '.' || strncasecmp(e->d_name, file, n) || !has_extension(e->d_name, patterns))
            continue;
        char **more = realloc(out.name, sizeof(char *) * (size_t)(out.count + 1));
        if(!more)
            break;
        out.name = more;
        if((out.name[out.count] = strdup(e->d_name)))
            out.count++;
    }
    if(d)
        closedir(d);
    if(out.count)
        qsort(out.name, (size_t)out.count, sizeof(char *), compare);
    return out;
}

static char *beside(const char *path, const char *name) {
    const char *file = strrchr(path, '/');
    size_t n = file ? (size_t)(file - path) + 1 : 0, size = n + strlen(name) + 1;
    char *out = malloc(size);
    if(out)
        snprintf(out, size, "%.*s%s", (int)n, path, name);
    return out;
}

char *folder_step(const char *path, int direction) {
    names_t n = list(path, 0, folder_videos);
    const char *file = strrchr(path, '/');
    file = file ? file + 1 : path;
    char *out = NULL;
    for(int i = 0; i < n.count && !out; i++) {
        int at = direction > 0 ? i : n.count - 1 - i;
        if(strcasecmp(n.name[at], file) * direction > 0)
            out = beside(path, n.name[at]);
    }
    free_names(&n);
    return out;
}

char *folder_subtitles_for(const char *path, int index) {
    const char *file = strrchr(path, '/'), *dot = strrchr(path, '.');
    file = file ? file + 1 : path;
    if(!dot || dot <= file)
        return NULL;
    names_t n = list(path, (size_t)(dot - file) + 1, folder_subtitles);
    char *out = index < n.count ? beside(path, n.name[index]) : NULL;
    free_names(&n);
    return out;
}
