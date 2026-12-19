#include "util.h"

/*
 * date   date and time of the clock (the CMOS clock: QEMU and Linux PCs keep it in
 *        UTC, Windows PCs in local time). In the time zone of TZ, else UTC
 */
int main() {
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    if(now == (time_t) -1 || t == NULL) {
        printf("date: cannot read the clock\n");
        return 1;
    }
    char line[64];
    strftime(line, sizeof(line), "%A, %-d %B %Y  %H:%M:%S", t);
    printf("%s\n", line);
    strftime(line, sizeof(line), "%Y-%m-%d %H:%M:%S", t);
    printf("%s\n", line);
    return 0;
}
