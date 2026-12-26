#ifndef MUSIC_EQUALIZER_H
#define MUSIC_EQUALIZER_H

#define EQ_BANDS 10

typedef struct {
    double b0, b1, b2, a1, a2;
    double x1[2], x2[2], y1[2], y2[2];
} eq_filter_t;

typedef struct {
    int count;                  /* filters in use; 0: flat */
    float gain;                 /* lowers everything, so boosted bands don't clip */
    eq_filter_t filter[EQ_BANDS];
} equalizer_t;

/* NULL past the last one. 0 is "Flat". */
const char *equalizer_name(int preset);
void equalizer_set(equalizer_t *, int preset, unsigned rate);
void equalizer_run(equalizer_t *, float *stereo, unsigned frames);

#endif
