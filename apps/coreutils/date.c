#include "util.h"

/*
 * date   date and time of the CMOS clock (QEMU and Linux PCs keep it in UTC,
 *        Windows PCs in local time)
 */
static char *days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static char *months[] = {"January", "February", "March", "April", "May", "June", "July",
                         "August", "September", "October", "November", "December"};

int main() {
    time_info_t t;
    if(gettime(&t) != 0) {
        printf("date: cannot read the clock\n");
        return 1;
    }
    // Day of the week (Sakamoto)
    static int k[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    int y = t.year - (t.month < 3);
    int wd = (y + y / 4 - y / 100 + y / 400 + k[(t.month - 1) % 12] + t.day) % 7;
    printf("%s, %d %s %d  %02d:%02d:%02d\n", days[wd], t.day,
           (t.month >= 1 && t.month <= 12) ? months[t.month - 1] : "?", t.year, t.hour, t.minute, t.second);
    printf("%d-%02d-%02d %02d:%02d:%02d\n", t.year, t.month, t.day, t.hour, t.minute, t.second);
    return 0;
}
