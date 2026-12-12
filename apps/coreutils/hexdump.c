#include "util.h"

/*
 * hexdump [-s offset] [-n length] [file]   bytes in hexadecimal and as text
 *   hexdump /dev/acpi/FACP, lspci | hexdump, hexdump -s 0x40 -n 64 /dev/pci/00:01.0
 */
static long number(char *s) {
    long v = 0;
    if(s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        for(s += 2; *s; s++) {
            int d = (*s >= '0' && *s <= '9') ? *s - '0' : (*s >= 'a' && *s <= 'f') ? *s - 'a' + 10 :
                    (*s >= 'A' && *s <= 'F') ? *s - 'A' + 10 : -1;
            if(d < 0)
                break;
            v = v * 16 + d;
        }
        return v;
    }
    return atoi(s);
}

int main(int argc, char **argv) {
    long skip = 0, length = -1;
    char *path = NULL;
    for(int i = 1; i < argc; i++) {
        if(strcmp(argv[i], "-s") == 0 && i + 1 < argc)
            skip = number(argv[++i]);
        else if(strcmp(argv[i], "-n") == 0 && i + 1 < argc)
            length = number(argv[++i]);
        else
            path = argv[i];
    }
    FILE *f = stdin;
    if(path) {
        f = fopen(path, "r");
        if(f == NULL) {
            fail(argv[0], path);
            return 1;
        }
    }
    static unsigned char buf[4096];
    long pos = 0;
    // Skip: seek if possible, otherwise read and drop
    if(skip > 0) {
        if(f != stdin && fseek(f, skip, SEEK_SET) == 0) {
            pos = skip;
        } else {
            while(pos < skip) {
                long k = (skip - pos > (long) sizeof(buf)) ? (long) sizeof(buf) : skip - pos;
                long r = fread(buf, 1, k, f);
                if(r <= 0)
                    break;
                pos += r;
            }
        }
    }
    long done = 0;
    while(length < 0 || done < length) {
        long want = sizeof(buf);
        if(length >= 0 && length - done < want)
            want = length - done;
        // Whole lines of 16 bytes when the data comes in pieces (pipes)
        long got = 0, r;
        while(got < want && (r = fread(buf + got, 1, want - got, f)) > 0)
            got += r;
        if(got <= 0)
            break;
        hex_dump(buf, got, pos + done);
        done += got;
        if(got < want)
            break;
    }
    printf("%08lx\n", (unsigned long) (pos + done));
    if(f != stdin)
        fclose(f);
    return 0;
}
