#include "util.h"
#include <input.h>
#include <libsys.h>

/*
 * evtest [-n N] [device]   prints the events of an input device
 *   device   keyboard (default) or mouse: a connection of its own to the
 *            kernel's device (mx_input_connect), beside seatd's, for
 *            debugging: it sees every event, whichever session is shown
 *   -n N     stop after N events (SYN_REPORT not counted)
 * evtest -i [device]       only the information
 */

static char *type_name(int t) {
    switch(t) {
        case EV_SYN: return "SYN";
        case EV_KEY: return "KEY";
        case EV_REL: return "REL";
    }
    return "?";
}

// The keys without a character that laptops have on Fn+F1..F12
static const struct { int code; char *name; } keys[] = {
    { KC_MUTE, "MUTE" }, { KC_VOLUMEDOWN, "VOLUMEDOWN" }, { KC_VOLUMEUP, "VOLUMEUP" },
    { KC_BRIGHTNESSDOWN, "BRIGHTNESSDOWN" }, { KC_BRIGHTNESSUP, "BRIGHTNESSUP" },
    { KC_WLAN, "WLAN" }, { KC_BLUETOOTH, "BLUETOOTH" }, { KC_MICMUTE, "MICMUTE" },
    { KC_SWITCHVIDEOMODE, "SWITCHVIDEOMODE" }, { KC_F22, "TOUCHPAD_ON" }, { KC_F23, "TOUCHPAD_OFF" },
    { KC_SLEEP, "SLEEP" }, { KC_BATTERY, "BATTERY" }, { KC_HELP, "HELP" }, { KC_SETUP, "SETUP" },
    { KC_PROG1, "PROG1" }, { KC_PROG2, "PROG2" },
};

static char *code_name(int type, int code) {
    if(type == EV_REL)
        return code == REL_X ? "X" : code == REL_Y ? "Y" : code == REL_WHEEL ? "WHEEL" : code == REL_HWHEEL ? "HWHEEL" : "?";
    if(type == EV_SYN)
        return code == SYN_REPORT ? "REPORT" : code == SYN_DROPPED ? "DROPPED" : "?";
    for(unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if(keys[i].code == code)
            return keys[i].name;
    if(code == BTN_LEFT) return "BTN_LEFT";
    if(code == BTN_RIGHT) return "BTN_RIGHT";
    if(code == BTN_MIDDLE) return "BTN_MIDDLE";
    if(code == BTN_SIDE) return "BTN_SIDE";
    if(code == BTN_EXTRA) return "BTN_EXTRA";
    return "";
}

static void print_info(const char *name, input_info_t *info) {
    printf("%s: %s", name, info->name);
    if(info->type == INPUT_TYPE_MOUSE)
        printf(", pointer at %d,%d, buttons 0x%x%s", info->x, info->y, info->buttons,
               info->has_wheel ? ", wheel" : "");
    else
        printf(", modifiers 0x%x", info->mods);
    printf(", %u connections\n", info->readers);
}

int main(int argc, char **argv) {
    int info_only = 0, max = -1, i = 1;
    for(; i < argc && argv[i][0] == '-'; i++) {
        if(strcmp(argv[i], "-i") == 0)
            info_only = 1;
        else if(strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            max = atoi(argv[++i]);
        else
            break;
    }
    const char *name = i < argc ? argv[i] : "keyboard";
    uint32_t dev;
    if(strcmp(name, "keyboard") == 0)
        dev = MX_INPUT_KEYBOARD;
    else if(strcmp(name, "mouse") == 0)
        dev = MX_INPUT_MOUSE;
    else {
        fprintf(stderr, "usage: evtest [-i] [-n N] [keyboard|mouse]\n");
        return 1;
    }
    mx_handle_t h;
    mx_status_t st = mx_input_connect(dev, 0, &h);
    if(st != MX_OK) {
        fprintf(stderr, "%s: %s: %s\n", argv[0], name, strerror(-st));
        return 1;
    }
    static input_msg_t m;
    int count = 0, said = 0;
    while(max < 0 || count < max) {
        int r = input_read(h, &m);
        if(r < 0)
            break;
        if(r == 0) {
            if(mx_object_wait_one(h, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, MX_TIME_INFINITE, NULL) != MX_OK)
                break;
            continue;
        }
        if(m.type == INPUT_MSG_INFO) {
            print_info(name, &m.info);
            if(info_only)
                break;
            if(!said)
                printf("Waiting for events (Ctrl+C stops)\n");
            said = 1;
            continue;
        }
        for(uint32_t k = 0; k < m.count && (max < 0 || count < max); k++) {
            input_event_t *e = &m.ev[k];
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
    mx_handle_close(h);
    return 0;
}
