#include "equalizer.h"

#include <math.h>
#include <string.h>

/* Ten peaking filters, an octave apart (R. Bristow-Johnson's cookbook) */

static const float centers[EQ_BANDS] = { 31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 };

static const struct {
    const char *name;
    signed char db[EQ_BANDS];
} presets[] = {
    { "Flat",         { 0 } },
    { "Bass boost",   { 6, 6, 5, 3, 1, 0, 0, 0, 0, 0 } },
    { "Treble boost", { 0, 0, 0, 0, 0, 1, 3, 5, 6, 6 } },
    { "Rock",         { 5, 4, 3, 1, -1, -1, 1, 3, 4, 5 } },
    { "Pop",          { -1, 0, 2, 4, 5, 4, 2, 0, -1, -1 } },
    { "Jazz",         { 4, 3, 1, 2, -1, -1, 0, 2, 3, 4 } },
    { "Classical",    { 4, 3, 2, 1, 0, 0, 0, 2, 3, 3 } },
    { "Electronic",   { 5, 4, 2, 0, -2, 1, 0, 2, 4, 5 } },
    { "Voice",        { -4, -3, -1, 2, 4, 5, 4, 2, 0, -2 } },
    { "Small speakers", { -6, -3, 3, 4, 2, 0, 1, 2, 3, 2 } },
};

const char *equalizer_name(int preset) {
    return preset >= 0 && preset < (int)(sizeof(presets) / sizeof(presets[0])) ? presets[preset].name : NULL;
}

void equalizer_set(equalizer_t *eq, int preset, unsigned rate) {
    memset(eq, 0, sizeof(*eq));
    eq->gain = 1;
    if(!equalizer_name(preset))
        return;
    int most = 0;
    for(int i = 0; i < EQ_BANDS; i++) {
        int db = presets[preset].db[i];
        if(db > most)
            most = db;
        if(db == 0 || centers[i] > rate * 0.45)
            continue;
        eq_filter_t *f = &eq->filter[eq->count++];
        double a = pow(10, db / 40.0), w = 2 * M_PI * centers[i] / rate;
        double alpha = sin(w) / (2 * 1.41), a0 = 1 + alpha / a;
        f->b0 = (1 + alpha * a) / a0;
        f->b1 = f->a1 = -2 * cos(w) / a0;
        f->b2 = (1 - alpha * a) / a0;
        f->a2 = (1 - alpha / a) / a0;
    }
    eq->gain = (float)pow(10, -most / 20.0);
}

void equalizer_run(equalizer_t *eq, float *samples, unsigned frames) {
    if(!eq->count)
        return;
    for(unsigned i = 0; i < 2 * frames; i++)
        samples[i] *= eq->gain;
    for(int k = 0; k < eq->count; k++) {
        eq_filter_t *f = &eq->filter[k];
        for(unsigned i = 0; i < 2 * frames; i++) {
            unsigned c = i & 1;
            double x = samples[i];
            double y = f->b0 * x + f->b1 * f->x1[c] + f->b2 * f->x2[c] - f->a1 * f->y1[c] - f->a2 * f->y2[c];
            f->x2[c] = f->x1[c];
            f->x1[c] = x;
            f->y2[c] = f->y1[c];
            /* Silence would decay into slow denormal numbers */
            f->y1[c] = fabs(y) < 1e-20 ? 0 : y;
            samples[i] = (float)y;
        }
    }
}
