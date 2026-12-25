#include "util.h"
#include <app.h>

/*
 * open <path>...   opens files and folders the way a click in Files does:
 * appd starts the application registered for the file's extension, Files
 * for a folder, or the program of a .desktop shortcut.
 */

// cwd + path, with "." and ".." resolved (appd's cwd is not ours)
static int absolute_path(const char *path, char *out, size_t cap) {
    char joined[APP_TARGET_MAX * 2];
    if(path[0] == '/') {
        snprintf(joined, sizeof(joined), "%s", path);
    } else {
        char cwd[APP_TARGET_MAX];
        if(!getcwd(cwd, sizeof(cwd)))
            return -1;
        snprintf(joined, sizeof(joined), "%s/%s", cwd, path);
    }
    size_t n = 0;
    char *save = joined;
    out[0] = 0;
    for(char *part = joined; part; part = save) {
        save = strchr(part, '/');
        if(save)
            *save++ = 0;
        if(!*part || strcmp(part, ".") == 0)
            continue;
        if(strcmp(part, "..") == 0) {
            while(n && out[n - 1] != '/')
                n--;
            if(n)
                n--;
            out[n] = 0;
            continue;
        }
        size_t len = strlen(part);
        if(n + len + 2 > cap)
            return -1;
        out[n++] = '/';
        memcpy(out + n, part, len);
        n += len;
        out[n] = 0;
    }
    if(!n)
        strcpy(out, "/");
    return 0;
}

int main(int argc, char **argv) {
    if(argc < 2) {
        printf("usage: open <file or folder>...\n");
        return 1;
    }
    app_client_t client;
    mx_status_t st = app_connect(MX_HANDLE_INVALID, &client);
    if(st != MX_OK) {
        fprintf(stderr, "open: application service unavailable: %s\n", strerror(-st));
        return 1;
    }
    int err = 0;
    for(int i = 1; i < argc; i++) {
        char path[APP_TARGET_MAX];
        if(absolute_path(argv[i], path, sizeof(path)) < 0) {
            fprintf(stderr, "open: %s: path too long\n", argv[i]);
            err = 1;
            continue;
        }
        st = app_open(&client, path);
        if(st == MX_ERR_NOT_FOUND) {
            struct stat sb;
            fprintf(stderr, "open: %s: %s\n", argv[i], stat(path, &sb) < 0 ?
                    "no such file or directory" : "no application for this file type");
            err = 1;
        } else if(st != MX_OK) {
            fprintf(stderr, "open: %s: %s\n", argv[i], strerror(-st));
            err = 1;
        }
    }
    app_disconnect(&client);
    return err;
}
