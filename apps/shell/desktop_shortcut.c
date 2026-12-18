#include "desktop_shortcut.h"

#include <app.h>
#include <stdio.h>
#include <string.h>

extern char **environ;

int desktop_is_shortcut(const char *name) {
    size_t len = strlen(name);
    return len > 8 && strcmp(name + len - 8, ".desktop") == 0;
}

static char *trim(char *text) {
    while(*text && strchr(" \t\r\n", *text))
        text++;
    char *end = text + strlen(text);
    while(end > text && strchr(" \t\r\n", end[-1]))
        *--end = 0;
    return text;
}

static mx_status_t launch_shortcut(char *exec, int terminal) {
    char *argv[17];
    int argc = app_split_exec(exec, argv + 1, 16);
    if(argc < 1 || argv[1][0] != '/' || argv[1][1] == 0)
        return MX_ERR_INVALID_ARGS;

    char **command = argv + 1;
    if(terminal) {
        argv[0] = "/apps/term";
        command = argv;
    }
    mx_handle_t root, registry, child;
    mx_status_t status = mx_svc_root(&root);
    if(status != MX_OK)
        return status;
    status = mx_svc_clone(root, &registry);
    if(status != MX_OK)
        return status;
    status = mx_process_spawn(command[0], command, environ, &registry, 1,
                              MX_SPAWN_NEW_PGROUP, &child);
    if(status == MX_OK)
        mx_handle_close(child);
    else
        mx_handle_close(registry);
    return status;
}

mx_status_t desktop_open_shortcut(const char *path, mx_status_t (*open_path)(const char *)) {
    FILE *file = fopen((char *)path, "r");
    if(!file)
        return MX_ERR_NOT_FOUND;
    char line[512], exec[512] = "", url[512] = "";
    enum { NONE, APPLICATION, LINK } type = NONE;
    int in_entry = 0, terminal = 0;
    while(fgets(line, sizeof(line), file)) {
        if(strlen(line) == sizeof(line) - 1 && !strchr(line, '\n'))
            goto done;
        char *key = trim(line);
        if(*key == '[') {
            if(in_entry)
                break;
            in_entry = strcmp(key, "[Desktop Entry]") == 0;
        }
        if(!in_entry || *key == '#')
            continue;
        char *value = strchr(key, '=');
        if(!value)
            continue;
        *value++ = 0;
        key = trim(key);
        value = trim(value);
        if(strcmp(key, "Type") == 0)
            type = strcmp(value, "Application") == 0 ? APPLICATION :
                   strcmp(value, "Link") == 0 ? LINK : NONE;
        else if(strcmp(key, "Exec") == 0)
            strcpy(exec, value);
        else if(strcmp(key, "URL") == 0)
            strcpy(url, value);
        else if(strcmp(key, "Terminal") == 0)
            terminal = strcmp(value, "true") == 0;
    }
    if(ferror(file))
        goto done;
    fclose(file);
    if(type == APPLICATION && !strchr(exec, '%'))
        return launch_shortcut(exec, terminal);
    else if(type == LINK) {
        const char *target = strncmp(url, "file://", 7) == 0 ? url + 7 : url;
        if(target[0] == '/')
            return open_path(target);
    }
    return MX_ERR_INVALID_ARGS;
done:
    fclose(file);
    return MX_ERR_INVALID_ARGS;
}
