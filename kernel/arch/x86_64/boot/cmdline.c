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

#include <boot_info.h>
#include <shared/string.h>

int cmdline_get(const char *key, char *out, int len) {
    if(key == NULL || out == NULL || len <= 0)
        return 0;

    const char *s = get_boot_info()->cmdline;
    int klen = strlen((char *) key);
    if(klen == 0)
        return 0;

    while(*s) {
        while(*s == ' ')
            s++;
        const char *w = s;
        while(*s && *s != ' ')
            s++;
        if(strncmp((char *) w, (char *) key, klen) == 0 &&
           (w + klen == s || w[klen] == '=')) {
            int n = 0;
            if(w + klen < s && w[klen] == '=')
                for(const char *v = w + klen + 1; v < s && n < len - 1; v++)
                    out[n++] = *v;
            out[n] = 0;
            return 1;
        }
    }
    return 0;
}
