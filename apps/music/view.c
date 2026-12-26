#include "view.h"

#include <gui_text.h>
#include <libsys.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* --- What is played ------------------------------------------------------- */

static void now_paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    (void)state;
    now_playing_t *now = (now_playing_t *)widget;
    gui_rect_t cover = { r.x, r.y, COVER_SIZE, COVER_SIZE };
    if(now->cover) {
        gui_render_image(renderer, cover, now->cover->rgba, now->cover->width,
                         (gui_rect_t){0, 0, (int)now->cover->width, (int)now->cover->height});
    } else {
        gui_render_fill(renderer, cover, 0x2C3B55);
        gui_symbol_draw(renderer, GUI_SYMBOL_NOTE, r.x + 24, r.y + 22, 56, 0x6F8FC4);
    }
    int x = r.x + COVER_SIZE + 18, w = r.w - COVER_SIZE - 18;
    gui_render_text(renderer, x, r.y + 2, w, now->title, C_TEXT, 2);
    gui_render_text(renderer, x, r.y + 40, w, now->artist, C_TEXT, 1);
    gui_render_text(renderer, x, r.y + 61, w, now->album, C_MUTED, 1);
    gui_render_text(renderer, x, r.y + 88, w, now->format, C_MUTED, 1);
}

void now_playing_init(now_playing_t *now) {
    static const gui_widget_ops_t ops = { .paint = now_paint, .ignores_state = 1, .passive = 1 };
    *now = (now_playing_t){0};
    gui_widget_init(&now->widget, &ops, (gui_rect_t){0});
}

/* --- Spectrum ------------------------------------------------------------- */

static uint32_t mix(uint32_t a, uint32_t b, int part, int whole) {
    uint32_t out = 0;
    for(int shift = 0; shift < 24; shift += 8) {
        int ca = (int)(a >> shift & 255), cb = (int)(b >> shift & 255);
        out |= (uint32_t)(ca + (cb - ca) * part / whole) << shift;
    }
    return out;
}

static void spectrum_paint(gui_widget_t *widget, gui_renderer_t *renderer, gui_rect_t r, unsigned state) {
    (void)state;
    const spectrum_t *s = (const spectrum_t *)widget;
    int step = r.w / SPECTRUM_BARS;
    gui_render_fill(renderer, r, C_PANEL);
    if(step < 3)
        return;
    int left = r.x + r.w - step * SPECTRUM_BARS;
    for(int i = 0; i < SPECTRUM_BARS; i++) {
        int x = left + i * step, h = (int)(s->level[i] * (float)(r.h - 4)), top = r.y + r.h;
        uint32_t color = mix(C_ACCENT, 0xB08CFF, i, SPECTRUM_BARS);
        gui_render_fill(renderer, (gui_rect_t){x, top - 2, step - 2, 2}, mix(C_PANEL, color, 1, 3));
        gui_render_fill(renderer, (gui_rect_t){x, top - h, step - 2, h}, color);
        int peak = (int)(s->peak[i] * (float)(r.h - 4));
        if(peak > 2)
            gui_render_fill(renderer, (gui_rect_t){x, top - peak - 3, step - 2, 2}, mix(color, 0xFFFFFF, 1, 3));
    }
}

void spectrum_init(spectrum_t *s) {
    static const gui_widget_ops_t ops = { .paint = spectrum_paint, .ignores_state = 1, .passive = 1 };
    *s = (spectrum_t){0};
    gui_widget_init(&s->widget, &ops, (gui_rect_t){0});
}

/* In place, n a power of two */
static void fourier(float *re, float *im, int n) {
    for(int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for(; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if(i < j) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
        }
    }
    for(int half = 1; half < n; half *= 2)
        for(int k = 0; k < half; k++) {
            float a = -(float)M_PI * (float)k / (float)half, c = cosf(a), s = sinf(a);
            for(int i = k; i < n; i += 2 * half) {
                float *r0 = re + i, *i0 = im + i, *r1 = r0 + half, *i1 = i0 + half;
                float x = *r1 * c - *i1 * s, y = *r1 * s + *i1 * c;
                *r1 = *r0 - x;
                *i1 = *i0 - y;
                *r0 += x;
                *i0 += y;
            }
        }
}

int spectrum_update(spectrum_t *s, const float *samples, unsigned rate) {
    float re[SPECTRUM_SAMPLES], im[SPECTRUM_SAMPLES] = {0}, want[SPECTRUM_BARS] = {0};
    if(samples) {
        for(int i = 0; i < SPECTRUM_SAMPLES; i++)
            re[i] = samples[i] * (0.5f - 0.5f * cosf(2 * (float)M_PI * (float)i / SPECTRUM_SAMPLES));
        fourier(re, im, SPECTRUM_SAMPLES);
        /* Bars at equal musical distances from 50 Hz to 16 kHz */
        float edge = 50, ratio = powf(16000.0f / 50, 1.0f / SPECTRUM_BARS);
        for(int b = 0; b < SPECTRUM_BARS; b++, edge *= ratio) {
            int from = (int)(edge * SPECTRUM_SAMPLES / (float)rate + 0.5f);
            int to = (int)(edge * ratio * SPECTRUM_SAMPLES / (float)rate + 0.5f);
            float most = 0;
            for(int i = from < 1 ? 1 : from; i <= (to > from ? to - 1 : from) && i < SPECTRUM_SAMPLES / 2; i++)
                most = fmaxf(most, re[i] * re[i] + im[i] * im[i]);
            /* A full scale sine is 1 = 0 dB; music falls about 3 dB an octave */
            float db = 10 * log10f(most * 16 / ((float)SPECTRUM_SAMPLES * SPECTRUM_SAMPLES) + 1e-9f);
            want[b] = (db + 62 + 24.0f * (float)b / SPECTRUM_BARS) / 62;
        }
    }
    int moves = 0;
    for(int b = 0; b < SPECTRUM_BARS; b++) {
        float now = fminf(fmaxf(want[b], 0), 1);
        s->level[b] = now > s->level[b] ? now : fmaxf(now, s->level[b] - 0.07f);
        s->peak[b] = fmaxf(s->level[b], s->peak[b] - 0.02f);
        moves |= s->peak[b] > 0;
    }
    gui_widget_invalidate(&s->widget);
    return moves;
}

/* --- Covers --------------------------------------------------------------- */

typedef struct {
    uint8_t *file;
    size_t size;
    unsigned serial;
    mx_handle_t wake;
} cover_job_t;

static pthread_mutex_t cover_lock = PTHREAD_MUTEX_INITIALIZER;
static image_t cover_ready;
static unsigned cover_serial;

/* The middle square of the picture, each pixel the average of what it covers */
static int shrink(const image_t *in, image_t *out) {
    uint32_t side = in->width < in->height ? in->width : in->height;
    uint32_t left = (in->width - side) / 2, top = (in->height - side) / 2;
    uint8_t *p = malloc(COVER_SIZE * COVER_SIZE * 4);
    if(!p || !side) {
        free(p);
        return -1;
    }
    *out = (image_t){ COVER_SIZE, COVER_SIZE, p };
    for(uint32_t y = 0; y < COVER_SIZE; y++)
        for(uint32_t x = 0; x < COVER_SIZE; x++, p += 4) {
            uint32_t x0 = x * side / COVER_SIZE, x1 = (x + 1) * side / COVER_SIZE;
            uint32_t y0 = y * side / COVER_SIZE, y1 = (y + 1) * side / COVER_SIZE;
            uint64_t sum[4] = {0}, n = 0;
            for(uint32_t sy = y0; sy < y1 || sy == y0; sy++)
                for(uint32_t sx = x0; sx < x1 || sx == x0; sx++, n++)
                    for(int c = 0; c < 4; c++)
                        sum[c] += in->rgba[((size_t)(top + sy) * in->width + left + sx) * 4 + (size_t)c];
            for(int c = 0; c < 4; c++)
                p[c] = (uint8_t)(sum[c] / n);
        }
    return 0;
}

static void *cover_main(void *arg) {
    cover_job_t *job = arg;
    image_t full, small;
    if(image_decode_png(job->file, job->size, &full) == IMAGE_OK) {
        if(shrink(&full, &small) == 0) {
            pthread_mutex_lock(&cover_lock);
            free(cover_ready.rgba);
            cover_ready = small;
            cover_serial = job->serial;
            pthread_mutex_unlock(&cover_lock);
            mx_object_signal(job->wake, 0, MX_SIGNAL_SIGNALED);
        }
        image_free(&full);
    }
    free(job->file);
    free(job);
    return NULL;
}

void cover_load(uint8_t *file, size_t size, unsigned serial, mx_handle_t wake) {
    cover_job_t *job = malloc(sizeof(*job));
    pthread_t thread;
    if(job) {
        *job = (cover_job_t){ file, size, serial, wake };
        if(pthread_create(&thread, NULL, cover_main, job) == 0) {
            pthread_detach(thread);
            return;
        }
    }
    free(job);
    free(file);
}

int cover_take(unsigned serial, image_t *out) {
    pthread_mutex_lock(&cover_lock);
    int ready = cover_ready.rgba && cover_serial == serial;
    if(ready) {
        *out = cover_ready;
        cover_ready.rgba = NULL;
    }
    pthread_mutex_unlock(&cover_lock);
    return ready;
}
