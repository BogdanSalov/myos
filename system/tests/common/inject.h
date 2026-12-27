/*
 * Input events made by a test: INJECT(h, EV(EV_REL, REL_X, 5), EV(EV_SYN, SYN_REPORT, 0))
 * sends one group over the connection h of an input device
 */

#ifndef INJECT_H
#define INJECT_H

#include <input.h>

#define EV(t, c, v) { 0, (t), (c), (v), 0, 0 }
#define INJECT(h, ...) do { \
        input_event_t _g[] = { __VA_ARGS__ }; \
        input_inject((h), _g, (int) (sizeof(_g) / sizeof(_g[0]))); \
    } while(0)

#endif
