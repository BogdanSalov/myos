#include "util.h"
#include <input.h>
#include <fcntl.h>

/*
 * evtest [-g] [-n N] [device]   prints the events of an input device
 *   device   keyboard, mouse or a path (default /dev/input/keyboard)
 *   -g       grab it: the keys don't go to the terminal (Ctrl+C still stops evtest)
 *   -n N     stop after N events (SYN_REPORT not counted)
 * evtest -i [device]             only the information
 */

static char *type_name(int t) {
    switch(t) {
        case EV_SYN: return "SYN";
        case EV_KEY: return "KEY";
        case EV_REL: return "REL";
    }
    return "?";
}

static char *code_name(int type, int code) {
    if(type == EV_REL)
        return code == REL_X ? "X" : code == REL_Y ? "Y" : code == REL_WHEEL ? "WHEEL" : code == REL_HWHEEL ? "HWHEEL" : "?";
    if(type == EV_SYN)
        return code == SYN_REPORT ? "REPORT" : code == SYN_DROPPED ? "DROPPED" : "?";
    if(code == BTN_LEFT) return "BTN_LEFT";
    if(code == BTN_RIGHT) return "BTN_RIGHT";
    if(code == BTN_MIDDLE) return "BTN_MIDDLE";
    if(code == BTN_SIDE) return "BTN_SIDE";
    if(code == BTN_EXTRA) return "BTN_EXTRA";
    return "";
}

int main(int argc, char **argv) {
    int grab = 0, info_only = 0, max = -1, i = 1;
    for(; i < argc && argv[i][0] == '-'; i++) {
        if(strcmp(argv[i], "-g") == 0)
            grab = 1;
        else if(strcmp(argv[i], "-i") == 0)
            info_only = 1;
        else if(strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            max = atoi(argv[++i]);
        else {
            fprintf(stderr, "usage: evtest [-g] [-i] [-n N] [keyboard|mouse|path]\n");
            return 1;
        }
    }
    char path[256] = "/dev/input/keyboard";
    if(i < argc) {
        if(strchr(argv[i], '/'))
            snprintf(path, sizeof(path), "%s", argv[i]);
        else
            snprintf(path, sizeof(path), "/dev/input/%s", argv[i]);
    }
    int fd = open(path, O_RDONLY);
    if(fd < 0) {
        fail(argv[0], path);
        return 1;
    }
    input_info_t info;
    if(ioctl(fd, INPUTIO_GET_INFO, &info) < 0) {
        fail(argv[0], "INPUTIO_GET_INFO");
        return 1;
    }
    printf("%s: %s", path, info.name);
    if(info.type == INPUT_TYPE_MOUSE)
        printf(", pointer at %d,%d, buttons 0x%x%s\n", info.x, info.y, info.buttons, info.has_wheel ? ", wheel" : "");
    else
        printf(", modifiers 0x%x\n", info.mods);
    if(info_only)
        return 0;
    if(grab && ioctl(fd, INPUTIO_GRAB, (void *) 1) < 0) {
        fail(argv[0], "grab");
        return 1;
    }
    printf("Waiting for events (Ctrl+C stops)\n");
    input_event_t ev[16];
    int count = 0;
    while(max < 0 || count < max) {
        long n = read(fd, ev, sizeof(ev));
        if(n <= 0)
            break;
        for(int k = 0; k < (int) (n / sizeof(input_event_t)); k++) {
            input_event_t *e = &ev[k];
            if(e->type == EV_SYN && e->code == SYN_REPORT)
                continue;
            unsigned long ms = (unsigned long) (e->time_ns / 1000000);
            printf("%lu.%03lu %s %d %s value %d", ms / 1000, ms % 1000, type_name(e->type), e->code,
                   code_name(e->type, e->code), e->value);
            if(e->ch >= 32 && e->ch < 127)
                printf(" '%c'", e->ch);
            else if(e->ch)
                printf(" (0x%x)", e->ch);
            printf("\n");
            count++;
        }
    }
    close(fd);
    return 0;
}
