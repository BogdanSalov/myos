/* Settings and picture of the desktop (wallpaper.h) */
#include "wallpaper.h"
#include <errno.h>
#include <myos.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHELL_CONFIG "/config/shell/shell.cfg"
#define DEFAULT_WALLPAPER "/assets/wallpaper.png"
#define WALLPAPER_LIMIT (32u * 1024u * 1024u)

static char *trim(char *value) {
    while(*value && strchr(" \t\r\n", *value))
        value++;
    char *end = value + strlen(value);
    while(end > value && strchr(" \t\r\n", end[-1]))
        *--end = 0;
    return value;
}

int shell_setting(const char *key, char *out, size_t size) {
    FILE *file = fopen(SHELL_CONFIG, "r");
    if(!file) {
        if(errno != ENOENT)
            fprintf(stderr, "shell: %s: %s\n", SHELL_CONFIG, strerror(errno));
        return 0;
    }
    char line[512];
    int found = 0;
    while(fgets(line, sizeof(line), file)) {
        if(!strchr(line, '\n') && strlen(line) == sizeof(line) - 1) {
            int ch;
            while((ch = fgetc(file)) != '\n' && ch != EOF)
                ;
            continue;
        }
        char *name = trim(line), *value = strchr(name, '=');
        if(!*name || *name == '#' || !value)
            continue;
        *value++ = 0;
        value = trim(value);
        if(strcmp(trim(name), key) == 0 && strlen(value) < size) {
            strcpy(out, value);
            found = 1;
        }
    }
    if(ferror(file))
        fprintf(stderr, "shell: cannot read %s\n", SHELL_CONFIG);
    fclose(file);
    return found;
}

void wallpaper_load(image_t *out) {
    char path[512];
    *out = (image_t){0};
    if(!shell_setting("wallpaper", path, sizeof(path)))
        strcpy(path, DEFAULT_WALLPAPER);
    if(strcmp(path, "none") == 0)
        return;
    if(path[0] != '/') {
        fprintf(stderr, "shell: %s: wallpaper must be an absolute path or none\n", SHELL_CONFIG);
        strcpy(path, DEFAULT_WALLPAPER);
    }
    FILE *file = fopen(path, "rb");
    if(!file) {
        fprintf(stderr, "shell: %s: %s\n", path, strerror(errno));
        return;
    }
    long size = fsize(file);
    if(size <= 0 || size > WALLPAPER_LIMIT) {
        fprintf(stderr, "shell: %s: invalid wallpaper file size\n", path);
        fclose(file);
        return;
    }
    uint8_t *data = malloc((size_t)size);
    if(!data || fread(data, 1, (size_t)size, file) != (size_t)size) {
        fprintf(stderr, "shell: cannot load wallpaper %s\n", path);
    } else {
        int result = image_decode_png(data, (size_t)size, out);
        if(result != IMAGE_OK) {
            fprintf(stderr, "shell: %s: %s\n", path, image_strerror(result));
            image_free(out);
        }
    }
    free(data);
    fclose(file);
}
