#include "audiod.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* A windowed sinc, tabulated at PHASES places between two input samples and
 * interpolated linearly. The position is a fraction of whole numbers
 * (frac / out_rate), so it never drifts. For a lower output rate the filter gets
 * longer and its cutoff lower, or what is above it would fold back. */

#define PHASES 128
#define HALF_TAPS 16

struct resampler {
    unsigned in, out, taps, frac;
    unsigned held, capacity;            /* frames in history */
    float *history;
    float table[];                      /* (PHASES + 1) * taps */
};

static double window(double x) {        /* Blackman, x from -1 to 1 */
    return 0.42 + 0.5 * cos(M_PI * x) + 0.08 * cos(2 * M_PI * x);
}

resampler_t *resampler_create(unsigned in, unsigned out) {
    unsigned half = HALF_TAPS;
    double cutoff = 0.95;
    if(in > out) {
        half = (HALF_TAPS * in + out - 1) / out;
        cutoff = cutoff * out / in;
    }
    unsigned taps = 2 * half;
    resampler_t *r = malloc(sizeof(*r) + (size_t)(PHASES + 1) * taps * sizeof(float));
    if(!r)
        return NULL;
    *r = (resampler_t){ .in = in, .out = out, .taps = taps };
    r->capacity = taps + (unsigned)((uint64_t)MIX_FRAMES * in / out) + 2;
    r->history = malloc(r->capacity * MIX_CHANNELS * sizeof(float));
    if(!r->history) {
        free(r);
        return NULL;
    }
    for(unsigned p = 0; p <= PHASES; p++) {
        float *row = r->table + p * taps;
        double sum = 0, value[2 * HALF_TAPS * RESAMPLER_MAX_RATIO];
        for(unsigned t = 0; t < taps; t++) {
            double x = (double)t - (half - 1) - (double)p / PHASES;
            double w = fabs(x) < half ? window(x / half) : 0;
            value[t] = w * (x == 0 ? cutoff : sin(M_PI * x * cutoff) / (M_PI * x));
            sum += value[t];
        }
        for(unsigned t = 0; t < taps; t++)
            row[t] = (float)(value[t] / sum);
    }
    resampler_reset(r);
    return r;
}

void resampler_destroy(resampler_t *r) {
    if(!r)
        return;
    free(r->history);
    free(r);
}

void resampler_reset(resampler_t *r) {
    r->frac = 0;
    r->held = r->taps / 2 - 1;          /* the first output is the first input */
    memset(r->history, 0, r->held * MIX_CHANNELS * sizeof(float));
}

unsigned resampler_need(const resampler_t *r, unsigned out) {
    uint64_t last = (r->frac + (uint64_t)(out - 1) * r->in) / r->out;
    uint64_t total = last + r->taps;
    return total > r->held ? (unsigned)(total - r->held) : 0;
}

float *resampler_push(resampler_t *r, unsigned frames) {
    float *at = r->history + r->held * MIX_CHANNELS;
    r->held += frames;
    return at;
}

void resampler_run(resampler_t *r, float *out, unsigned frames) {
    uint64_t position = r->frac;
    unsigned taps = r->taps;
    for(unsigned i = 0; i < frames; i++, position += r->in) {
        const float *in = r->history + position / r->out * MIX_CHANNELS;
        float phase = (float)(position % r->out) * PHASES / r->out;
        unsigned p = (unsigned)phase;
        if(p >= PHASES)
            p = PHASES - 1;
        float between = phase - p;
        const float *a = r->table + p * taps, *b = a + taps;
        float left = 0, right = 0;
        for(unsigned t = 0; t < taps; t++) {
            float k = a[t] + (b[t] - a[t]) * between;
            left += k * in[2 * t];
            right += k * in[2 * t + 1];
        }
        out[2 * i] = left;
        out[2 * i + 1] = right;
    }
    unsigned used = (unsigned)(position / r->out);
    r->frac = (unsigned)(position % r->out);
    r->held -= used;
    memmove(r->history, r->history + used * MIX_CHANNELS, r->held * MIX_CHANNELS * sizeof(float));
}
