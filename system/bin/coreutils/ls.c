#include "util.h"

/*
 * ls [-l] [-a] [path...]   lists directories ("ls /" lists the mounts) or files
 *   -l: size and date of every entry, where a symbolic link leads
 *   -a: also the names that start with '.' ("." and ".." too)
 */
// Output to a file or a pipe: one name per line (ls | wc counts the entries)
static int one_per_line = 0;
static int longfmt = 0, all = 0;

/**
 * Date of seconds since 1970 (UTC): "2026-12-11 13:05"
 */
static void fmt_date(char *out, int len, long t) {
    long days = t / 86400, secs = t % 86400;
    if(secs < 0) {
        secs += 86400;
        days--;
    }
    // Civil date from days (March-based years)
    days += 719468;
    long era = (days >= 0 ? days : days - 146096) / 146097;
    long doe = days - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = yoe + era * 400;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    long d = doy - (153 * mp + 2) / 5 + 1;
    long m = mp < 10 ? mp + 3 : mp - 9;
    if(m <= 2)
        y++;
    if(snprintf(out, len, "%ld-%02ld-%02ld %02ld:%02ld", y, m, d, secs / 3600, (secs / 60) % 60) >= len)
        snprintf(out, len, "?");
}

// One entry: st NULL if it can't be read, dir the open directory it is in
static void show(int dir, char *name, struct stat *st, int is_dir) {
    if(longfmt) {
        char size[16], date[32];
        if(st == NULL)
            strcpy(size, "?");
        else if(is_dir)
            strcpy(size, "<DIR>");
        else if(S_ISCHR(st->st_mode))
            strcpy(size, "<CHR>");
        else if(S_ISLNK(st->st_mode))
            strcpy(size, "<LINK>");
        else if(S_ISBLK(st->st_mode))
            fmt_size(size, sizeof(size), st->st_size);
        else
            snprintf(size, sizeof(size), "%ld", (long) st->st_size);
        if(st)
            fmt_date(date, sizeof(date), st->st_mtime);
        else
            date[0] = 0;
        char target[256];
        ssize_t n = st && S_ISLNK(st->st_mode) ? readlinkat(dir, name, target, sizeof(target) - 1) : -1;
        target[n > 0 ? n : 0] = 0;
        printf("%10s  %16s  %s%s%s%s\n", size, date, name, is_dir ? "/" : "", n > 0 ? " -> " : "", target);
    } else if(one_per_line) {
        printf("%s%s\n", name, is_dir ? "/" : "");
    } else {
        printf("%s%s  ", name, is_dir ? "/" : "");
    }
}

static int list(char *path) {
    struct stat st;
    // A link to nothing (or, with -l, to a file) is shown itself
    if(stat(path, &st) < 0 && lstat(path, &st) < 0) {
        fail("ls", path);
        return 1;
    }
    if(!S_ISDIR(st.st_mode)) {
        // A file: itself
        if(longfmt)
            lstat(path, &st);
        show(AT_FDCWD, path, &st, 0);
        if(!longfmt && !one_per_line)
            printf("\n");
        return 0;
    }
    DIR *d = opendir(path);
    if(d == NULL) {
        fail("ls", path);
        return 1;
    }
    int files = 0, dirs = 0, shown = 0;
    uint64_t total = 0;
    struct dirent *e;
    while((e = readdir(d)) != NULL) {
        if(e->d_name[0] == '.' && !all)
            continue;
        int is_dir = (e->d_type == DT_DIR);
        struct stat es;
        int have = 1;
        if(longfmt)
            have = fstatat(dirfd(d), e->d_name, &es, AT_SYMLINK_NOFOLLOW) == 0;
        if(is_dir)
            dirs++;
        else {
            files++;
            if(longfmt && have && S_ISREG(es.st_mode))
                total += es.st_size;
        }
        show(dirfd(d), e->d_name, have ? &es : NULL, is_dir);
        shown++;
    }
    closedir(d);
    if(!longfmt) {
        if(shown && !one_per_line)
            printf("\n");
    } else {
        char t[16];
        fmt_size(t, sizeof(t), total);
        printf("%d files (%s), %d directories\n", files, t, dirs);
    }
    return 0;
}

int main(int argc, char **argv) {
    int paths = 0, err = 0, npaths = 0;
    one_per_line = !isatty(1);
    for(int i = 1; i < argc; i++) {
        if(argv[i][0] == '-') {
            for(char *c = argv[i] + 1; *c; c++) {
                if(*c == 'l')
                    longfmt = 1;
                else if(*c == 'a')
                    all = 1;
            }
        } else {
            npaths++;
        }
    }
    for(int i = 1; i < argc; i++) {
        if(argv[i][0] == '-')
            continue;
        if(paths++ || npaths > 1)
            printf("%s:\n", argv[i]);
        err |= list(argv[i]);
    }
    if(paths == 0)
        err = list(".");
    return err;
}
