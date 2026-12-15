#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *compositor_resolve_program(const char *name, char *out, size_t capacity) {
    if(strchr(name, '/')) return name;
    const char *path = getenv("PATH");
    while(path && *path) {
        const char *end = strchr(path, ':');
        size_t dirlen = end ? (size_t)(end - path) : strlen(path);
        int n = snprintf(out, capacity, "%.*s/%s", (int)dirlen, path, name);
        if(n > 0 && (size_t)n < capacity && access(out, 0) == 0)
            return out;
        if(!end) break;
        path = end + 1;
    }
    return name;
}
