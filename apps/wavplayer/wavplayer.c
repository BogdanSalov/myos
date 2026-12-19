#include <audio_service.h>
#include <gui.h>
#include <gui_redraw.h>
#include <gui_text.h>
#include <input.h>
#include <keymap.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define WIDTH 560
#define HEIGHT 250
#define BACKGROUND 0x151C2B
#define PANEL 0x202D42
#define TEXT 0xE9F0FA
#define MUTED 0xA0B2C8
#define ACCENT 0x4D8DFF

static gui_window_t *window;
static gui_redraw_t dirty = { .full = 1 };
static mx_handle_t channel = MX_HANDLE_INVALID;
static char path[AUDIO_PATH_SIZE];
static char status[AUDIO_ERROR_SIZE] = "Enter an absolute path to a WAV file";
static unsigned playback;

static void show_playback_state(const audio_reply_t *reply) {
    playback = reply->state;
    if(playback == AUDIO_PLAYING)
        snprintf(status, sizeof(status), "Playing");
    else if(playback == AUDIO_FINISHED)
        snprintf(status, sizeof(status), "Playback finished");
    else if(playback == AUDIO_FAILED && reply->error[0])
        snprintf(status, sizeof(status), "%.*s", (int)sizeof(reply->error), reply->error);
    else if(playback == AUDIO_FAILED)
        snprintf(status, sizeof(status), "Playback failed (code %d)", reply->exit_code);
    else
        snprintf(status, sizeof(status), "Stopped");
}

static void label(int x, int y, int width, const char *value, uint32_t color) {
    gui_canvas_text_ellipsized(&window->canvas, x, y, width, value, color, 1);
}

static void draw(gui_window_t *win) {
    int width = win->canvas.width;
    gui_fill(win, 0, 0, width, win->canvas.height, BACKGROUND);
    label(20, 20, width - 40, "WAV Player", TEXT);
    label(20, 52, width - 40, "File path", MUTED);
    gui_fill(win, 20, 70, width - 40, 34, PANEL);
    label(30, 80, width - 60, path[0] ? path : "/path/to/file.wav", path[0] ? TEXT : MUTED);
    gui_fill(win, 20, 120, 100, 34, ACCENT);
    gui_fill(win, 130, 120, 100, 34, PANEL);
    label(50, 130, 66, "Play", 0xffffff);
    label(160, 130, 66, "Stop", TEXT);
    char line[65];
    size_t length = strlen(status);
    for(unsigned row = 0; row < 3 && row * 64 < length; row++) {
        size_t offset = row * 64;
        size_t count = length - offset;
        if(count > 64) count = 64;
        memcpy(line, status + offset, count);
        line[count] = 0;
        label(20, 175 + (int)row * 18, width - 40, line, MUTED);
    }
}

static int connect_audio(void) {
    if(channel != MX_HANDLE_INVALID)
        return 1;
    mx_status_t st = audio_connect(&channel);
    if(st != MX_OK) {
        snprintf(status, sizeof(status), "Audio service unavailable (%d)", st);
        gui_redraw_all(&dirty);
        return 0;
    }
    return 1;
}

static void command(unsigned op) {
    if(op == AUDIO_PLAY && path[0] != '/') {
        snprintf(status, sizeof(status), "Enter an absolute file path");
        gui_redraw_all(&dirty);
        return;
    }
    if(!connect_audio())
        return;
    audio_reply_t reply;
    mx_status_t st = audio_call(channel, op, op == AUDIO_PLAY ? path : NULL, &reply);
    if(st != MX_OK) {
        snprintf(status, sizeof(status), "Audio request failed: %s", strerror(-st));
        if(st == MX_ERR_PEER_CLOSED || st == MX_ERR_TIMED_OUT) {
            mx_handle_close(channel);
            channel = MX_HANDLE_INVALID;
        }
    } else {
        show_playback_state(&reply);
    }
    gui_redraw_all(&dirty);
}

static void update_status(void) {
    if(channel == MX_HANDLE_INVALID || playback != AUDIO_PLAYING)
        return;
    audio_reply_t reply;
    mx_status_t st = audio_call(channel, AUDIO_STATUS, NULL, &reply);
    if(st != MX_OK) {
        snprintf(status, sizeof(status), "Audio service disconnected");
        mx_handle_close(channel);
        channel = MX_HANDLE_INVALID;
        playback = AUDIO_IDLE;
        gui_redraw_all(&dirty);
    } else if(reply.state != playback) {
        show_playback_state(&reply);
        gui_redraw_all(&dirty);
    }
}

int main(int argc, char **argv) {
    if(argc > 1) {
        if(strlen(argv[1]) >= sizeof(path)) {
            fprintf(stderr, "wavplayer: path is too long\n");
            return 1;
        }
        if(argv[1][0] == '/') {
            strcpy(path, argv[1]);
        } else {
            if(!getcwd(path, sizeof(path)))
                return 1;
            size_t length = strlen(path);
            if(length + strlen(argv[1]) + 2 > sizeof(path))
                return 1;
            if(length > 1)
                strcat(path, "/");
            strcat(path, argv[1]);
        }
    }
    if(gui_connect() < 0)
        return 1;
    window = gui_create("WAV Player", WIDTH, HEIGHT, GUI_FLAG_NORESIZE);
    if(!window) {
        gui_disconnect();
        return 1;
    }
    if(argc > 1)
        command(AUDIO_PLAY);
    unsigned ticks = 0;
    for(;;) {
        gui_redraw_run(&dirty, window, draw);
        gui_event_t ev;
        int r = gui_event(&ev, 100);
        if(r < 0)
            break;
        if(++ticks >= 5) {
            ticks = 0;
            update_status();
        }
        if(r == 0 || ev.win != window->id)
            continue;
        if(ev.type == GUI_CLOSE)
            break;
        if(ev.type == GUI_BUTTON && ev.value == 1 && ev.code == BTN_LEFT && ev.y >= 120 && ev.y < 154) {
            if(ev.x >= 20 && ev.x < 120)
                command(AUDIO_PLAY);
            else if(ev.x >= 130 && ev.x < 230)
                command(AUDIO_STOP);
        } else if(ev.type == GUI_KEY && ev.value != 0) {
            size_t length = strlen(path);
            if(ev.ch == '\n' || ev.ch == '\r')
                command(AUDIO_PLAY);
            else if((ev.ch == '\b' || ev.ch == 127) && length) {
                // One character: a UTF-8 sequence
                while(length > 0 && ((unsigned char) path[--length] & 0xC0) == 0x80)
                    ;
                path[length] = 0;
                gui_redraw_all(&dirty);
            } else if(keymap_is_text(ev.ch) && !(ev.mods & (INPUT_MOD_CTRL | INPUT_MOD_ALT))) {
                char u[4];
                int n = keymap_utf8(ev.ch, u);
                if(n > 0 && length + n < sizeof(path)) {
                    memcpy(path + length, u, n);
                    path[length + n] = 0;
                    gui_redraw_all(&dirty);
                }
            }
        }
    }
    if(channel != MX_HANDLE_INVALID)
        mx_handle_close(channel);
    gui_destroy(window);
    gui_disconnect();
    return 0;
}
