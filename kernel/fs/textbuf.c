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

#include <fs/textbuf.h>
#include <shared/string.h>

void tb_printf(textbuf_t *t, char *format, ...) {
    if(t->len + 1 >= t->cap)
        return;
    va_list args;
    va_start(args, format);
    t->len += vsnprintf(t->buf + t->len, t->cap - t->len, format, args);
    va_end(args);
}

void tb_append(textbuf_t *t, const char *data, uint32_t len) {
    uint32_t room = t->cap - t->len - 1;
    if(len > room)
        len = room;
    memcpy(t->buf + t->len, data, len);
    t->len += len;
    t->buf[t->len] = 0;
}

void tb_kb(textbuf_t *t, char *key, uint64_t kb) {
    tb_printf(t, "%s:", key);
    for(int n = strlen(key) + 1; n < 16; n++)
        tb_printf(t, " ");
    tb_printf(t, "%10lu kB\n", (unsigned long) kb);
}
