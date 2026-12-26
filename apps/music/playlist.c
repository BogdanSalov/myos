#include "playlist.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define DEPTH_MAX 8
#define PATH_SIZE 1024

/* What the threads hand each other: files found, tags read */
typedef struct item {
    struct item *next;
    enum { ITEM_ADD, ITEM_TRACK, ITEM_READ, ITEM_INFO, ITEM_BAD } kind;
    int id, play;
    unsigned generation;        /* playlist_clear makes older results void */
    char *path, *title, *artist, *album;
    int64_t length_ms;
    unsigned number;
} item_t;

typedef struct {
    item_t *first, **last;
} queue_t;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t work;
    queue_t add, read, done;    /* folders first, then tags */
    unsigned generation;
    int active;
} shared = { .lock = PTHREAD_MUTEX_INITIALIZER, .work = PTHREAD_COND_INITIALIZER };

static mx_handle_t wake_window;
static track_t **tracks;
static int count, capacity, last_id;

/* --- Queues --------------------------------------------------------------- */

static void put(queue_t *q, item_t *item) {
    if(!q->first)
        q->last = &q->first;
    item->next = NULL;
    *q->last = item;
    q->last = &item->next;
}

static item_t *get(queue_t *q) {
    item_t *item = q->first;
    if(item)
        q->first = item->next;
    return item;
}

static void item_free(item_t *item) {
    if(!item)
        return;
    free(item->path);
    free(item->title);
    free(item->artist);
    free(item->album);
    free(item);
}

static item_t *item_new(int kind, const char *path) {
    item_t *item = calloc(1, sizeof(*item));
    if(item && path && !(item->path = strdup(path))) {
        free(item);
        return NULL;
    }
    if(item)
        item->kind = kind;
    return item;
}

static void hand_over(item_t *item) {
    pthread_mutex_lock(&shared.lock);
    if(item->generation == shared.generation) {
        put(&shared.done, item);
        item = NULL;
    }
    pthread_mutex_unlock(&shared.lock);
    item_free(item);
    mx_object_signal(wake_window, 0, MX_SIGNAL_SIGNALED);
}

/* --- The second thread ---------------------------------------------------- */

/* Like strcasecmp, but numbers in the names compare as numbers: 2 before 10 */
static int compare_names(const char *a, const char *b) {
    while(*a && *b) {
        if(isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while(*a == '0') a++;
            while(*b == '0') b++;
            size_t na = strspn(a, "0123456789"), nb = strspn(b, "0123456789");
            if(na != nb)
                return na < nb ? -1 : 1;
            int c = strncmp(a, b, na);
            if(c)
                return c;
            a += na;
            b += nb;
            continue;
        }
        int c = tolower((unsigned char)*a) - tolower((unsigned char)*b);
        if(c)
            return c;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int by_name(const void *a, const void *b) {
    return compare_names(*(char *const *)a, *(char *const *)b);
}

static int is_list(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot && (!strcasecmp(dot, ".m3u") || !strcasecmp(dot, ".m3u8"));
}

static void found(const item_t *job, const char *path, int *play) {
    item_t *item = item_new(ITEM_TRACK, path);
    if(!item)
        return;
    item->generation = job->generation;
    item->play = *play;
    *play = 0;
    hand_over(item);
}

static void add_folder(const item_t *job, const char *path, int depth, int *play) {
    DIR *dir = opendir(path);
    if(!dir)
        return;
    char **names = NULL;
    int n = 0, room = 0;
    for(struct dirent *e; (e = readdir(dir));) {
        if(e->d_name[0] == '.')
            continue;
        if(n == room) {
            char **more = realloc(names, (size_t)(room = room ? 2 * room : 64) * sizeof(*names));
            if(!more)
                break;
            names = more;
        }
        if((names[n] = strdup(e->d_name)))
            n++;
    }
    closedir(dir);
    if(n)
        qsort(names, (size_t)n, sizeof(*names), by_name);
    /* The files of a folder before the ones below it */
    for(int folders = 0; folders < 2; folders++)
        for(int i = 0; i < n; i++) {
            char full[PATH_SIZE];
            struct stat st;
            if(snprintf(full, sizeof(full), "%s/%s", strcmp(path, "/") ? path : "", names[i]) >= (int)sizeof(full))
                continue;
            if(!folders && media_is_playable_name(full) && stat(full, &st) == 0 && S_ISREG(st.st_mode))
                found(job, full, play);
            else if(folders && depth < DEPTH_MAX && !media_is_playable_name(full) &&
                    stat(full, &st) == 0 && S_ISDIR(st.st_mode))
                add_folder(job, full, depth + 1, play);
        }
    for(int i = 0; i < n; i++)
        free(names[i]);
    free(names);
}

static void add_list(const item_t *job, int *play) {
    FILE *f = fopen(job->path, "r");
    if(!f)
        return;
    char line[PATH_SIZE], full[2 * PATH_SIZE];
    const char *slash = strrchr(job->path, '/');
    int folder = slash ? (int)(slash - job->path) : 0;
    while(fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        const char *p = strncmp(line, "\xEF\xBB\xBF", 3) ? line : line + 3;
        if(!*p || *p == '#' || strstr(p, "://"))
            continue;
        if(*p == '/')
            snprintf(full, sizeof(full), "%s", p);
        else
            snprintf(full, sizeof(full), "%.*s/%s", folder, job->path, p);
        found(job, full, play);
    }
    fclose(f);
}

static void add(const item_t *job) {
    struct stat st;
    int play = job->play;
    if(stat(job->path, &st) == 0 && S_ISDIR(st.st_mode))
        add_folder(job, job->path, 0, &play);
    else if(is_list(job->path))
        add_list(job, &play);
    else
        found(job, job->path, &play);
}

static void read_tags(item_t *job) {
    media_t *m;
    item_t *item = item_new(ITEM_BAD, NULL);
    if(!item)
        return;
    item->id = job->id;
    item->generation = job->generation;
    if(media_open(job->path, MEDIA_INFO_ONLY, &m) == MEDIA_OK) {
        const media_info_t *info = media_info(m);
        item->kind = ITEM_INFO;
        item->title = info->title[0] ? strdup(info->title) : NULL;
        item->artist = strdup(info->artist);
        item->album = strdup(info->album);
        item->number = info->track;
        item->length_ms = (int64_t)(info->frames * 1000 / info->rate);
        media_close(m);
    }
    hand_over(item);
}

static void *scan_main(void *unused) {
    (void)unused;
    pthread_mutex_lock(&shared.lock);
    for(;;) {
        item_t *job = get(&shared.add);
        if(!job)
            job = get(&shared.read);
        shared.active = job != NULL;
        if(!job) {
            pthread_cond_wait(&shared.work, &shared.lock);
            continue;
        }
        int stale = job->generation != shared.generation;
        pthread_mutex_unlock(&shared.lock);
        if(!stale && job->kind == ITEM_ADD)
            add(job);
        else if(!stale)
            read_tags(job);
        item_free(job);
        pthread_mutex_lock(&shared.lock);
        if(!shared.add.first && !shared.read.first) {
            shared.active = 0;          /* the window stops saying "reading" */
            mx_object_signal(wake_window, 0, MX_SIGNAL_SIGNALED);
        }
    }
    return NULL;
}

/* --- The list ------------------------------------------------------------- */

int playlist_start(mx_handle_t wake) {
    wake_window = wake;
    srand((unsigned)mx_clock_get_monotonic());
    pthread_t thread;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&thread, &attr, scan_main, NULL);
    pthread_attr_destroy(&attr);
    return rc == 0 ? 0 : -1;
}

static void send_job(queue_t *q, item_t *job) {
    if(!job)
        return;
    pthread_mutex_lock(&shared.lock);
    job->generation = shared.generation;
    put(q, job);
    pthread_cond_signal(&shared.work);
    pthread_mutex_unlock(&shared.lock);
}

int playlist_busy(void) {
    pthread_mutex_lock(&shared.lock);
    int busy = shared.active || shared.add.first || shared.read.first;
    pthread_mutex_unlock(&shared.lock);
    return busy;
}

static void track_free(track_t *t) {
    free(t->path);
    free(t->title);
    free(t->artist);
    free(t->album);
    free(t);
}

static track_t *append(const char *path) {
    if(count == PLAYLIST_MAX)
        return NULL;
    if(count == capacity) {
        track_t **more = realloc(tracks, (size_t)(capacity ? 2 * capacity : 64) * sizeof(*tracks));
        if(!more)
            return NULL;
        tracks = more;
        capacity = capacity ? 2 * capacity : 64;
    }
    track_t *t = calloc(1, sizeof(*t));
    if(!t)
        return NULL;
    const char *slash = strrchr(path, '/');
    t->path = strdup(path);
    t->title = strdup(slash ? slash + 1 : path);
    t->artist = strdup("");
    t->album = strdup("");
    if(!t->path || !t->title || !t->artist || !t->album) {
        track_free(t);
        return NULL;
    }
    t->id = ++last_id;
    t->order = (uint32_t)rand();
    tracks[count++] = t;
    return t;
}

static void replace(char **text, char **with) {
    if(!*with)
        return;
    free(*text);
    *text = *with;
    *with = NULL;
}

int playlist_update(int *added) {
    int changed = 0;
    *added = 0;
    for(;;) {
        pthread_mutex_lock(&shared.lock);
        item_t *item = get(&shared.done);
        pthread_mutex_unlock(&shared.lock);
        if(!item)
            return changed;
        if(item->kind == ITEM_TRACK) {
            int same = -1;
            for(int i = 0; item->play && i < count && same < 0; i++)
                if(!strcmp(tracks[i]->path, item->path))
                    same = i;
            track_t *t = same >= 0 ? tracks[same] : append(item->path);
            if(t && item->play)
                *added = t->id;
            if(t && same < 0) {
                item_t *job = item_new(ITEM_READ, t->path);
                if(job)
                    job->id = t->id;
                send_job(&shared.read, job);
                changed = 1;
            }
        } else {
            int i = playlist_find(item->id);
            if(i >= 0) {
                track_t *t = tracks[i];
                t->failed = item->kind == ITEM_BAD;
                replace(&t->title, &item->title);
                replace(&t->artist, &item->artist);
                replace(&t->album, &item->album);
                t->number = item->number;
                if(item->length_ms)
                    t->length_ms = item->length_ms;
                changed = 1;
            }
        }
        item_free(item);
    }
}

int playlist_count(void) {
    return count;
}

track_t *playlist_at(int i) {
    return i >= 0 && i < count ? tracks[i] : NULL;
}

int playlist_find(int id) {
    for(int i = 0; i < count; i++)
        if(tracks[i]->id == id)
            return i;
    return -1;
}

int64_t playlist_length(void) {
    int64_t sum = 0;
    for(int i = 0; i < count; i++)
        sum += tracks[i]->length_ms;
    return sum;
}

void playlist_add(const char *path, int play) {
    item_t *job = item_new(ITEM_ADD, path);
    if(job)
        job->play = play;
    send_job(&shared.add, job);
}

void playlist_remove(int i) {
    if(i < 0 || i >= count)
        return;
    track_free(tracks[i]);
    memmove(tracks + i, tracks + i + 1, (size_t)(--count - i) * sizeof(*tracks));
}

void playlist_clear(void) {
    pthread_mutex_lock(&shared.lock);
    shared.generation++;
    item_t *old = shared.done.first;
    shared.done.first = NULL;
    pthread_mutex_unlock(&shared.lock);
    while(old) {
        item_t *next = old->next;
        item_free(old);
        old = next;
    }
    while(count)
        track_free(tracks[--count]);
}

void playlist_move(int i, int to) {
    if(i < 0 || i >= count || to < 0 || to >= count)
        return;
    track_t *t = tracks[i];
    memmove(tracks + i, tracks + i + 1, (size_t)(count - 1 - i) * sizeof(*tracks));
    memmove(tracks + to + 1, tracks + to, (size_t)(count - 1 - to) * sizeof(*tracks));
    tracks[to] = t;
}

static int sort_column, sort_sign;

static int compare_tracks(const void *pa, const void *pb) {
    const track_t *a = *(track_t *const *)pa, *b = *(track_t *const *)pb;
    int c = 0;
    if(sort_column == SORT_TITLE)
        c = compare_names(a->title, b->title);
    else if(sort_column == SORT_ARTIST)
        c = compare_names(a->artist, b->artist);
    else if(sort_column == SORT_LENGTH)
        c = (a->length_ms > b->length_ms) - (a->length_ms < b->length_ms);
    if(c)
        return c * sort_sign;
    /* The tracks of an album stay together, in its order */
    if(sort_column != SORT_PATH && (c = compare_names(a->album, b->album)))
        return sort_column == SORT_ALBUM ? c * sort_sign : c;
    if(sort_column != SORT_PATH && a->number != b->number)
        return a->number < b->number ? -1 : 1;
    c = compare_names(a->path, b->path);
    return c ? c : a->id - b->id;
}

void playlist_sort(int column, int descending) {
    sort_column = column;
    sort_sign = descending ? -1 : 1;
    if(count)
        qsort(tracks, (size_t)count, sizeof(*tracks), compare_tracks);
}

void playlist_set_info(int i, const media_info_t *info) {
    track_t *t = playlist_at(i);
    if(t && info->frames && info->rate)
        t->length_ms = (int64_t)(info->frames * 1000 / info->rate);
}

void playlist_shuffle(int first) {
    for(int i = 0; i < count; i++)
        tracks[i]->order = tracks[i]->id == first ? 0 : 1 + (uint32_t)rand();
}

/* Whether a comes before b in the order */
static int before(int a, int b, int shuffled) {
    if(shuffled && tracks[a]->order != tracks[b]->order)
        return tracks[a]->order < tracks[b]->order;
    return a < b;
}

int playlist_step(int index, int direction, int shuffled, int wrap) {
    int best = -1, end = -1;    /* the nearest one that way; the one farthest the other way */
    for(int i = 0; i < count; i++) {
        if(tracks[i]->failed)
            continue;
        #define FIRST(a, b) (direction > 0 ? before(a, b, shuffled) : before(b, a, shuffled))
        if(end < 0 || FIRST(i, end))
            end = i;
        if(index >= 0 && i != index && FIRST(index, i) && (best < 0 || FIRST(i, best)))
            best = i;
        #undef FIRST
    }
    return best >= 0 ? best : index < 0 || wrap ? end : -1;
}

int playlist_save(const char *path) {
    FILE *f = fopen(path, "w");
    if(!f)
        return -1;
    fprintf(f, "#EXTM3U\n");
    for(int i = 0; i < count; i++) {
        const track_t *t = tracks[i];
        fprintf(f, "#EXTINF:%lld,%s%s%s\n%s\n", t->length_ms ? (long long)(t->length_ms / 1000) : -1LL,
                t->artist, t->artist[0] ? " - " : "", t->title, t->path);
    }
    int bad = ferror(f), error = errno;
    if(fclose(f) != 0)
        return -1;
    errno = error;
    return bad ? -1 : 0;
}
