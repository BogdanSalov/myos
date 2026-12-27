/*
 * Real time clock (kernel/drivers/x86/rtc.c)
 */

#ifndef RTC_H
#define RTC_H

#include <types.h>

typedef struct {
    int year;
    int month;      // 1-12
    int day;        // 1-31
    int hour;
    int minute;
    int second;
} rtc_time_t;

void rtc_read(rtc_time_t *t);
uint16_t rtc_fat_date();
uint16_t rtc_fat_time();

#endif
