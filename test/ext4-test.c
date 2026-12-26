/*
 * Host test of the ext4 core (kernel/fs/ext4/): random operations on an image,
 * compared with a model in memory. Run by test/ext4-test.sh, which checks the
 * image with e2fsck afterwards.
 *
 *   ext4-test work IMAGE SEED OPS    operations, everything compared, unmounted
 *   ext4-test crash IMAGE SEED OPS   the same, but the power goes at a random write:
 *                                    what was written since the last flush is there
 *                                    or not, block by block
 *   ext4-test after IMAGE SEED       mounts what a crash left (recovery), reads all
 *                                    of it, changes something, unmounts
 *   ext4-test verify IMAGE DIR       the image has the same files as DIR
 */

#include <ext4.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>

#define CHECK(c, ...) do { if(!(c)) { fprintf(stderr, "ext4-test:%d: ", __LINE__); \
    fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } } while(0)

/* ---- The disk: the image in memory ---- */

static uint8_t *disk;
static uint64_t disk_size;
static long writes_left = -1;       // before the power goes (-1: it doesn't)
static int power_off, verbose, allow_errors;

typedef struct { uint64_t off; uint32_t len; uint8_t *old; } undo_t;
static undo_t *undo;                // what the writes since the last flush replaced
static int nundo, max_undo;

static int d_read(void *ctx, uint64_t sector, uint32_t count, void *buf) {
    (void) ctx;
    CHECK((sector + count) * 512 <= disk_size, "read outside the disk: %lu", sector);
    memcpy(buf, disk + sector * 512, (size_t) count * 512);
    return 0;
}

static int d_write(void *ctx, uint64_t sector, uint32_t count, const void *buf) {
    (void) ctx;
    CHECK((sector + count) * 512 <= disk_size, "write outside the disk: %lu", sector);
    if(power_off)
        return -EIO;
    if(writes_left >= 0) {
        // Remembered in blocks of 1 KB: each may be lost alone
        for(uint32_t i = 0; i < count; i += 2) {
            if(nundo == max_undo)
                undo = realloc(undo, (max_undo = max_undo * 2 + 64) * sizeof(*undo));
            undo_t *u = &undo[nundo++];
            u->off = (sector + i) * 512;
            u->len = (count - i < 2 ? 1 : 2) * 512;
            u->old = malloc(u->len);
            memcpy(u->old, disk + u->off, u->len);
        }
        if(writes_left-- == 0)
            power_off = 1;
    }
    memcpy(disk + sector * 512, buf, (size_t) count * 512);
    return power_off ? -EIO : 0;
}

static int d_flush(void *ctx) {
    (void) ctx;
    if(power_off)
        return -EIO;
    while(nundo > 0)
        free(undo[--nundo].old);
    return 0;
}

static uint64_t d_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return t.tv_sec * 1000000000ULL + t.tv_nsec;
}

static uint32_t rnd(uint32_t n) { return n ? (uint32_t) (random() % n) : 0; }
static uint32_t d_random(void) { return (uint32_t) random(); }

static void d_log(void *ctx, int level, const char *text) {
    (void) ctx;
    if(verbose || (level == EXT4_LOG_ERR && !power_off))
        fprintf(stderr, "  ext4: %s\n", text);
    CHECK(level != EXT4_LOG_ERR || power_off || allow_errors, "unexpected error");
}

#define READ_ONLY_DISK  0x100       // or-ed to the flags

static ext4_fs_t *mount_image(int flags) {
    ext4_env_t env = {
        .read_only = (flags & READ_ONLY_DISK) != 0,
        .sectors = disk_size / 512, .read = d_read, .write = d_write, .flush = d_flush,
        .alloc = malloc, .free = free, .now = d_now, .random = d_random, .log = d_log,
    };
    int err;
    ext4_fs_t *fs = ext4_mount(&env, flags & ~READ_ONLY_DISK, &err);
    CHECK(fs, "mount: %s", strerror(-err));
    return fs;
}

static void load(const char *path) {
    int fd = open(path, O_RDONLY);
    struct stat st;
    CHECK(fd >= 0 && fstat(fd, &st) == 0, "%s: %s", path, strerror(errno));
    disk_size = st.st_size;
    CHECK((disk = calloc(1, disk_size)), "no memory");
    for(uint64_t n = 0; n < disk_size; ) {
        ssize_t r = pread(fd, disk + n, disk_size - n, n);
        CHECK(r > 0, "%s: %s", path, strerror(errno));
        n += r;
    }
    close(fd);
}

static void save(const char *path) {
    int fd = open(path, O_WRONLY);
    CHECK(fd >= 0, "%s: %s", path, strerror(errno));
    for(uint64_t n = 0; n < disk_size; ) {
        ssize_t r = pwrite(fd, disk + n, disk_size - n, n);
        CHECK(r > 0, "%s: %s", path, strerror(errno));
        n += r;
    }
    close(fd);
}

/* ---- The model: what the directory /work must have ---- */

#define MAX_NODES   3000
#define MAX_SIZE    (3 << 20)

typedef struct node {
    int used, type;                 // 'f', 'd', 'l'
    int parent;
    char name[256];
    struct body *body;              // of files: shared by hard links
    char target[300];
} node_t;

typedef struct body { int links; uint32_t size; uint8_t *data; uint32_t ino; } body_t;

static node_t nodes[MAX_NODES];
static uint32_t inos[MAX_NODES];
static ext4_fs_t *fs;

static ext4_inode_t *get(uint32_t ino) {
    ext4_inode_t *in;
    int r = ext4_iget(fs, ino, &in);
    CHECK(r == 0 || power_off, "inode %u: %s", ino, strerror(-r));
    return r == 0 ? in : NULL;
}

// Files that stay open a while: small writes gather there, deleted ones live on
static ext4_inode_t *held[8];

static void hold(uint32_t ino) {
    int k = rnd(8);
    ext4_iput(held[k]);
    held[k] = ino ? get(ino) : NULL;
}

static void release_held(void) {
    for(int k = 0; k < 8; k++) {
        ext4_iput(held[k]);
        held[k] = NULL;
    }
}

static int pick(int type) {
    for(int tries = 0; tries < 60; tries++) {
        int i = rnd(MAX_NODES);
        if(nodes[i].used && (type == 0 || nodes[i].type == type) && (i > 0 || type == 'd'))
            return i;
    }
    return type == 'd' ? 0 : -1;
}

static int find_child(int parent, const char *name) {
    for(int i = 1; i < MAX_NODES; i++)
        if(nodes[i].used && nodes[i].parent == parent && strcmp(nodes[i].name, name) == 0)
            return i;
    return -1;
}

static int has_children(int d) {
    for(int i = 1; i < MAX_NODES; i++)
        if(nodes[i].used && nodes[i].parent == d)
            return 1;
    return 0;
}

static int inside(int i, int dir) {
    for(; i > 0; i = nodes[i].parent)
        if(i == dir)
            return 1;
    return i == dir;
}

static int free_node(void) {
    for(int i = 1; i < MAX_NODES; i++)
        if(!nodes[i].used)
            return i;
    return -1;
}

static void new_name(char *out) {
    int len = rnd(4) ? 3 + rnd(20) : 1 + rnd(255);
    for(int i = 0; i < len; i++)
        out[i] = (char) (rnd(30) ? 'a' + rnd(26) : 0xC0 + rnd(60));     // also bytes above 127
    out[len] = 0;
}

static void drop_body(node_t *n) {
    if(n->type == 'f' && --n->body->links == 0) {
        free(n->body->data);
        free(n->body);
    }
    n->used = 0;
}

static int bad(int r) {
    if(r == 0)
        return 0;
    if(power_off)
        return 1;
    CHECK(r == -ENOSPC, "unexpected error: %s", strerror(-r));
    return 1;
}

static uint8_t iobuf[MAX_SIZE], rdbuf[MAX_SIZE + 10000];

static void write_file(body_t *b, uint32_t off, uint32_t n);

static void op_write(void) {
    int i = pick('f');
    if(i < 0)
        return;
    body_t *b = nodes[i].body;
    if(rnd(4) == 0) {
        // A program that writes a file in small pieces
        hold(b->ino);
        for(int k = rnd(200); k > 0 && !power_off; k--)
            write_file(b, b->size, 1 + rnd(3000));
        return;
    }
    uint32_t off = rnd(3) ? b->size : rnd(3) ? rnd(b->size + 1) : rnd(MAX_SIZE);
    uint32_t n = rnd(3) ? 1 + rnd(20000) : 1 + rnd(300000);
    write_file(b, off, n);
}

static void write_file(body_t *b, uint32_t off, uint32_t n) {
    if(off >= MAX_SIZE)
        return;
    if(n > MAX_SIZE - off)
        n = MAX_SIZE - off;
    memset(iobuf, 'A' + rnd(50), n);
    for(int k = 0; k < 20; k++)
        iobuf[rnd(n)] = (uint8_t) random();
    ext4_inode_t *in = get(b->ino);
    if(!in)
        return;
    int64_t r = ext4_write(in, iobuf, off, n);
    ext4_iput(in);
    if(r < 0) {
        bad((int) r);
        return;
    }
    if(r > 0 && off + r > b->size) {
        b->data = realloc(b->data, off + r);
        memset(b->data + b->size, 0, off + r - b->size);
        b->size = off + (uint32_t) r;
    }
    memcpy(b->data + off, iobuf, r);
}

static void op_truncate(void) {
    int i = pick('f');
    if(i < 0)
        return;
    body_t *b = nodes[i].body;
    uint32_t size = rnd(3) ? rnd(b->size + 1) : rnd(2) ? 0 : rnd(MAX_SIZE);
    ext4_inode_t *in = get(b->ino);
    if(!in)
        return;
    int r = ext4_truncate(in, size);
    ext4_iput(in);
    if(bad(r))
        return;
    b->data = realloc(b->data, size ? size : 1);
    if(size > b->size)
        memset(b->data + b->size, 0, size - b->size);
    b->size = size;
}

static void op_create(void) {
    int i = free_node(), d = pick('d'), r;
    if(i < 0)
        return;
    node_t *n = &nodes[i];
    memset(n, 0, sizeof(*n));
    new_name(n->name);
    if(find_child(d, n->name) >= 0)
        return;
    ext4_inode_t *dir = get(inos[d]);
    if(!dir)
        return;
    n->parent = d;
    int what = rnd(20);
    if(what < 14) {
        n->type = 'f';
        n->body = calloc(1, sizeof(body_t));
        n->body->links = 1;
        n->body->data = malloc(1);
        r = ext4_create(dir, n->name, 0100644, &n->body->ino);
        if(r) {
            free(n->body->data);
            free(n->body);
        }
    } else if(what < 17) {
        n->type = 'd';
        r = ext4_create(dir, n->name, 040755, &inos[i]);
    } else if(what < 19) {
        n->type = 'l';
        int len = 1 + rnd(rnd(2) ? 70 : 299);
        for(int k = 0; k < len; k++)
            n->target[k] = 'a' + rnd(26);
        r = ext4_symlink(dir, n->name, n->target, &inos[i]);
    } else {
        int o = pick('f');
        if(o < 0) {
            ext4_iput(dir);
            return;
        }
        n->type = 'f';
        n->body = nodes[o].body;
        ext4_inode_t *in = get(n->body->ino);
        r = in ? ext4_link(dir, n->name, in) : -EIO;
        ext4_iput(in);
        if(r == 0)
            n->body->links++;
    }
    ext4_iput(dir);
    if(!bad(r))
        n->used = 1;
}

static uint32_t ino_of(int i) { return nodes[i].type == 'f' ? nodes[i].body->ino : inos[i]; }

static void op_remove(void) {
    int i = pick(0);
    if(i <= 0)
        return;
    node_t *n = &nodes[i];
    ext4_inode_t *dir = get(inos[n->parent]), *in = get(ino_of(i));
    if(!dir || !in)
        return;
    int r = ext4_unlink(dir, n->name, in);
    if(n->type == 'd' && has_children(i)) {
        CHECK(r == -ENOTEMPTY || power_off, "removed a directory with files");
    } else if(!bad(r)) {
        // Deleted but open: still there
        if(n->type == 'f' && n->body->links == 1 && n->body->size) {
            CHECK(ext4_read(in, rdbuf, 0, 100) == (n->body->size < 100 ? n->body->size : 100) &&
                  memcmp(rdbuf, n->body->data, n->body->size < 100 ? n->body->size : 100) == 0, "deleted open file");
        }
        drop_body(n);
    }
    ext4_iput(in);
    ext4_iput(dir);
}

static void op_rename(void) {
    int i = pick(0), d = pick('d');
    if(i <= 0 || (nodes[i].type == 'd' && inside(d, i)))
        return;
    node_t *n = &nodes[i];
    char name[256];
    int t = -1;
    new_name(name);
    if(rnd(3) == 0) {
        // Over something that is there
        t = pick(nodes[i].type == 'd' ? 'd' : 'f');
        if(t <= 0 || t == i || ino_of(t) == ino_of(i) || inside(nodes[t].parent, i) || (n->type == 'd' && inside(i, t)))
            return;
        d = nodes[t].parent;
        strcpy(name, nodes[t].name);
    } else if(find_child(d, name) >= 0) {
        return;
    }
    ext4_inode_t *dir = get(inos[n->parent]), *in = get(ino_of(i)), *nd = get(inos[d]);
    ext4_inode_t *tg = t > 0 ? get(ino_of(t)) : NULL;
    if(!dir || !in || !nd || (t > 0 && !tg))
        return;
    int r = ext4_rename(dir, n->name, in, nd, name, tg);
    if(t > 0 && nodes[t].type == 'd' && has_children(t)) {
        CHECK(r == -ENOTEMPTY || power_off, "replaced a directory with files");
    } else if(!bad(r)) {
        if(t > 0)
            drop_body(&nodes[t]);
        n->parent = d;
        strcpy(n->name, name);
    }
    ext4_iput(tg);
    ext4_iput(nd);
    ext4_iput(in);
    ext4_iput(dir);
}

static void compare(void) {
    for(int i = 0; i < MAX_NODES; i++) {
        node_t *n = &nodes[i];
        if(!n->used)
            continue;
        if(i > 0) {
            uint32_t ino = 0;
            ext4_inode_t *dir = get(inos[n->parent]);
            int r = ext4_lookup(dir, n->name, &ino);
            CHECK(r == 0 && ino == ino_of(i), "lookup of node %d: %d", i, r);
            ext4_iput(dir);
        }
        ext4_inode_t *in = get(ino_of(i));
        ext4_stat_t st;
        ext4_stat(in, &st);
        if(n->type == 'f') {
            body_t *b = n->body;
            CHECK(st.size == b->size && st.nlink == (uint32_t) b->links, "size %lu, not %u; links %u, not %d",
                  st.size, b->size, st.nlink, b->links);
            // In one piece or in small ones
            uint32_t step = rnd(2) ? sizeof(rdbuf) : 1 + rnd(9000), got = 0;
            int64_t k;
            while((k = ext4_read(in, rdbuf + got, got, step < sizeof(rdbuf) - got ? step : sizeof(rdbuf) - got)) > 0)
                got += k;
            CHECK(k == 0 && got == b->size && memcmp(rdbuf, b->data, b->size) == 0,
                  "wrong contents");
        } else if(n->type == 'l') {
            CHECK(ext4_readlink(in, (char *) rdbuf, 1000) > 0 && strcmp((char *) rdbuf, n->target) == 0, "wrong link");
        } else {
            uint64_t pos = 0;
            ext4_dirent_t e;
            int count = 0, r;
            while((r = ext4_readdir(in, &pos, &e)) == 1) {
                int c = find_child(i, e.name);
                CHECK(c > 0 && ino_of(c) == e.ino, "unknown entry %s", e.name);
                count++;
            }
            for(int k = 1; k < MAX_NODES; k++)
                count -= nodes[k].used && nodes[k].parent == i;
            CHECK(r == 0 && count == 0, "%d entries too many", count);
        }
        ext4_iput(in);
    }
}

// /sync: the number of syncs that finished, 4 bytes
static uint32_t read_counter(uint32_t *ino) {
    ext4_inode_t *root = get(EXT4_ROOT_INO);
    uint32_t v = 0;
    if(ext4_lookup(root, "sync", ino) == 0) {
        ext4_inode_t *in = get(*ino);
        ext4_read(in, &v, 0, 4);
        ext4_iput(in);
    } else {
        *ino = 0;
    }
    ext4_iput(root);
    return v;
}

static uint32_t work(long ops) {
    uint32_t syncs = 0, counter;
    ext4_inode_t *root = get(EXT4_ROOT_INO);
    nodes[0] = (node_t) {.used = 1, .type = 'd', .parent = -1};
    int r = ext4_create(root, "work", 040755, &inos[0]);
    if(r == 0)
        r = ext4_create(root, "sync", 0100644, &counter);
    CHECK(r == 0 || power_off, "can't start: %s", strerror(-r));
    ext4_iput(root);
    for(long k = 0; k < ops && !power_off; k++) {
        int w = rnd(100);
        if(w < 35)
            op_create();
        else if(w < 65)
            op_write();
        else if(w < 75)
            op_truncate();
        else if(w < 88)
            op_remove();
        else
            op_rename();
        if(!power_off && rnd(200) == 0) {
            ext4_inode_t *in = get(counter);
            uint32_t v = syncs + 1;
            if(in && ext4_write(in, &v, 0, 4) == 4 && ext4_sync(fs, rnd(2)) == 0)
                syncs = v;
            ext4_iput(in);
        }
        if(writes_left < 0 && rnd(1500) == 0)
            compare();
    }
    return syncs;
}

// Every file of a tree can be read
static long read_all(uint32_t ino, int depth) {
    ext4_inode_t *in = get(ino);
    ext4_stat_t st;
    long n = 1;
    ext4_stat(in, &st);
    if((st.mode & 0170000) == 0040000) {
        uint64_t pos = 0;
        ext4_dirent_t e;
        int r;
        while((r = ext4_readdir(in, &pos, &e)) == 1)
            n += read_all(e.ino, depth + 1);
        CHECK(r == 0, "readdir: %s", strerror(-r));
    } else if((st.mode & 0170000) == 0100000) {
        int64_t r = ext4_read(in, rdbuf, 0, sizeof(rdbuf));
        CHECK(r >= 0, "read: %s", strerror((int) -r));
    } else {
        CHECK(ext4_readlink(in, (char *) rdbuf, 5000) > 0, "readlink");
    }
    ext4_iput(in);
    return n;
}

static long verify(ext4_inode_t *dir, const char *path) {
    DIR *d = opendir(path);
    CHECK(d, "%s: %s", path, strerror(errno));
    struct dirent *e;
    long n = 0;
    while((e = readdir(d))) {
        if(strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        char p[4096], link[4096];
        snprintf(p, sizeof(p), "%s/%s", path, e->d_name);
        struct stat hs;
        ext4_stat_t st;
        uint32_t ino;
        CHECK(lstat(p, &hs) == 0, "%s: %s", p, strerror(errno));
        CHECK(ext4_lookup(dir, e->d_name, &ino) == 0, "%s: not in the image", p);
        ext4_inode_t *in = get(ino);
        ext4_stat(in, &st);
        CHECK(st.mode == hs.st_mode && st.mtime == hs.st_mtime, "%s: mode %o or time %ld", p, st.mode, st.mtime);
        n++;
        if(S_ISDIR(hs.st_mode)) {
            n += verify(in, p);
        } else if(S_ISLNK(hs.st_mode)) {
            ssize_t len = readlink(p, link, sizeof(link) - 1);
            link[len > 0 ? len : 0] = 0;
            CHECK(ext4_readlink(in, (char *) rdbuf, 5000) == len && strcmp((char *) rdbuf, link) == 0, "%s: link", p);
        } else {
            int fd = open(p, O_RDONLY);
            uint64_t off = 0;
            ssize_t k;
            CHECK(st.size == (uint64_t) hs.st_size, "%s: size", p);
            while((k = read(fd, iobuf, 1 + rnd(200000))) > 0) {
                CHECK(ext4_read(in, rdbuf, off, k) == k && memcmp(rdbuf, iobuf, k) == 0, "%s: contents at %lu", p, off);
                off += k;
            }
            close(fd);
        }
        ext4_iput(in);
    }
    closedir(d);
    return n;
}

int main(int argc, char **argv) {
    CHECK(argc >= 4, "usage: see the top of test/ext4-test.c");
    verbose = getenv("VERBOSE") != NULL;
    load(argv[2]);
    if(strcmp(argv[1], "verify") == 0) {
        fs = mount_image(EXT4_MOUNT_RDONLY);
        ext4_inode_t *root = get(EXT4_ROOT_INO);
        printf("%ld files are the same\n", verify(root, argv[3]));
        ext4_iput(root);
        ext4_unmount(fs);
        return 0;
    }
    srandom(atoi(argv[3]));
    if(strcmp(argv[1], "after") == 0) {
        // Without the recovery being written the files must be the same
        uint32_t ino, want = argc > 4 ? atoi(argv[4]) : 0;
        // (NO_REPLAY replays what this driver left)
        fs = mount_image(argc > 4 ? READ_ONLY_DISK : EXT4_MOUNT_NO_REPLAY);
        CHECK(argc > 4 || ext4_needs_replay(fs), "a journal of somebody else was replayed");
        long n = read_all(EXT4_ROOT_INO, 0);
        uint32_t v = read_counter(&ino);
        CHECK(v >= want, "%u syncs were done, the image has %u", want, v);
        ext4_unmount(fs);
        fs = mount_image(argc > 4 ? EXT4_MOUNT_NO_REPLAY : 0);      // ours: replayed all the same
        CHECK(!ext4_is_readonly(fs), "read only");
        long m = read_all(EXT4_ROOT_INO, 0);
        CHECK(m == n, "%ld files without the recovery written, %ld with", n, m);
        ext4_inode_t *root = get(EXT4_ROOT_INO);
        int r = ext4_create(root, "after", 0100644, &ino);
        CHECK(r == 0 || r == -ENOSPC, "create: %s", strerror(-r));
        ext4_iput(root);
        ext4_unmount(fs);
        save(argv[2]);
        return 0;
    }
    int crash = strcmp(argv[1], "crash") == 0;
    long ops = atol(argv[4]);
    fs = mount_image(0);
    CHECK(!ext4_is_readonly(fs), "read only");
    if(crash)
        writes_left = 1 + rnd(ops * 2);
    uint32_t syncs = work(ops);
    if(!crash)
        compare();
    release_held();
    ext4_unmount(fs);
    if(crash) {
        // The disk may have written the last blocks in any order: some are lost
        int lost = rnd(3);
        while(power_off && nundo-- > 0)
            if(lost && rnd(2))
                memcpy(disk + undo[nundo].off, undo[nundo].old, undo[nundo].len);
    } else {
        fs = mount_image(EXT4_MOUNT_RDONLY);
        compare();
        ext4_unmount(fs);
    }
    save(argv[2]);
    printf("%u\n", syncs);
    return 0;
}
