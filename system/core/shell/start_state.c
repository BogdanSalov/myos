#include "start_state.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int valid_id(const char *id) {
    if(!id || !*id || strlen(id) >= APP_ID_MAX) return 0;
    for(const unsigned char *p = (const unsigned char *)id; *p; p++)
        if(*p <= ' ' || *p == 127) return 0;
    return 1;
}

int start_state_favorite(const start_state_t *s, const char *id) {
    if(!id) return 0;
    for(unsigned i = 0; i < s->favorite_count; i++)
        if(!strcmp(s->favorites[i], id)) return 1;
    return 0;
}

int start_state_toggle(start_state_t *s, const char *id) {
    if(!valid_id(id)) { errno = EINVAL; return -1; }
    for(unsigned i = 0; i < s->favorite_count; i++) {
        if(strcmp(s->favorites[i], id)) continue;
        memmove(s->favorites + i, s->favorites + i + 1,
                (s->favorite_count - i - 1) * sizeof(s->favorites[0]));
        s->favorite_count--;
        return 0;
    }
    if(s->favorite_count == START_HISTORY_MAX) { errno = ENOSPC; return -1; }
    strcpy(s->favorites[s->favorite_count++], id);
    return 1;
}

void start_state_launched(start_state_t *s, const char *id) {
    if(!valid_id(id)) return;
    unsigned i = 0;
    while(i < s->recent_count && strcmp(s->recent[i], id)) i++;
    if(i == s->recent_count && s->recent_count < START_HISTORY_MAX) s->recent_count++;
    if(i == START_HISTORY_MAX) i--;
    memmove(s->recent + 1, s->recent, i * sizeof(s->recent[0]));
    strcpy(s->recent[0], id);
}

static int state_path(const char *home, char *out, size_t size) {
    if(!home || home[0] != '/' || !home[1]) return 0;
    int n = snprintf(out, size, "%s/.shell-favorites", home);
    if(n < 0 || (size_t)n >= size) { errno = ENAMETOOLONG; return -1; }
    return 1;
}

int start_state_load(start_state_t *s, const char *home) {
    char path[APP_TARGET_MAX];
    int r = state_path(home, path, sizeof(path));
    if(r <= 0) return r;
    FILE *f = fopen(path, "r");
    if(!f) return errno == ENOENT ? 0 : -1;
    start_state_t loaded = {0};
    char line[APP_ID_MAX + 2];
    while(fgets(line, sizeof(line), f)) {
        char *end = strchr(line, '\n');
        if(!end && !feof(f)) {
            int ch;
            while((ch = fgetc(f)) != '\n' && ch != EOF) {}
            continue;
        }
        if(end) *end = 0;
        if(valid_id(line) && !start_state_favorite(&loaded, line) &&
           loaded.favorite_count < START_HISTORY_MAX)
            start_state_toggle(&loaded, line);
    }
    int error = ferror(f);
    if(fclose(f) != 0 || error) { errno = EIO; return -1; }
    memcpy(s->favorites, loaded.favorites, sizeof(s->favorites));
    s->favorite_count = loaded.favorite_count;
    return 0;
}

int start_state_save(const start_state_t *s, const char *home) {
    char path[APP_TARGET_MAX], tmp[APP_TARGET_MAX + 16];
    int r = state_path(home, path, sizeof(path));
    if(r <= 0) return r;
    snprintf(tmp, sizeof(tmp), "%s.tmp.XXXXXX", path);
    int fd = mkstemp(tmp);
    if(fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if(!f) { int e = errno; close(fd); unlink(tmp); errno = e; return -1; }
    int error = 0;
    for(unsigned i = 0; i < s->favorite_count; i++)
        if(fprintf(f, "%s\n", s->favorites[i]) < 0) { error = errno ? errno : EIO; break; }
    if(fclose(f) != 0 && !error) error = errno ? errno : EIO;
    if(!error && rename(tmp, path) < 0) error = errno;
    if(error) { unlink(tmp); errno = error; return -1; }
    return 0;
}

static unsigned char lower(unsigned char ch) {
    return ch >= 'A' && ch <= 'Z' ? ch + 'a' - 'A' : ch;
}
static int contains(const char *text, const char *word, size_t n) {
    for(; *text; text++) {
        size_t k = 0;
        while(k < n && text[k] && lower((unsigned char)text[k]) == lower((unsigned char)word[k])) k++;
        if(k == n) return 1;
    }
    return 0;
}
int start_search_matches(const app_entry_t *app, const char *query) {
    while(*query) {
        query += strspn(query, " \t");
        size_t n = strcspn(query, " \t");
        if(!n) break;
        if(!contains(app->name, query, n) && !contains(app->id, query, n) &&
           !contains(app->categories, query, n)) return 0;
        query += n;
    }
    return 1;
}
