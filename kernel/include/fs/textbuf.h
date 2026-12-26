/*
 *  Copyright 2016 Davide Pianca
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#ifndef TEXTBUF_H
#define TEXTBUF_H

#include <types.h>

/*
 * A text being built (the content of a /proc file): printf into a fixed buffer. What
 * doesn't fit is left out: len is cap - 1 then
 */
typedef struct {
    char *buf;
    uint32_t len;
    uint32_t cap;
} textbuf_t;

void tb_printf(textbuf_t *t, char *format, ...);
void tb_append(textbuf_t *t, const char *data, uint32_t len);     // as much as fits
void tb_kb(textbuf_t *t, char *key, uint64_t kb);   // "Key:        1234 kB"

#endif
