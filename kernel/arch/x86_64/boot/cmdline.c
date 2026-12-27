/*
 * Kernel command line: looks up the value of a parameter (cmdline_get)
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
