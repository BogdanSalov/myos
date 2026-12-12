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

/*
 * Real time clock (CMOS). The time is what the firmware keeps: usually local
 * time on PCs with Windows, UTC in QEMU and on Linux machines.
 */

#include <proc/spinlock.h>
#include <drivers/rtc.h>
#include <drivers/io.h>
#include <proc/mutex.h>

#define CMOS_ADDR   0x70
#define CMOS_DATA   0x71

static spinlock_t rtc_lock = SPINLOCK_INIT("rtc");

static uint8_t cmos_read(uint8_t reg) {
    outportb(CMOS_ADDR, reg | 0x80);    // bit 7: keep NMIs disabled while reading
    return inportb(CMOS_DATA);
}

static int bcd(uint8_t v) {
    return (v & 0x0F) + (v >> 4) * 10;
}

static void rtc_read_raw(uint8_t *r) {
    // Wait for the end of an update (register A, bit 7)
    for(int i = 0; i < 100000 && (cmos_read(0x0A) & 0x80); i++);
    r[0] = cmos_read(0x00);     // seconds
    r[1] = cmos_read(0x02);     // minutes
    r[2] = cmos_read(0x04);     // hours
    r[3] = cmos_read(0x07);     // day
    r[4] = cmos_read(0x08);     // month
    r[5] = cmos_read(0x09);     // year (2 digits)
    r[6] = cmos_read(0x32);     // century (if the firmware keeps it)
}

void rtc_read(rtc_time_t *t) {
    uint8_t a[7], b[7];
    uint64_t flags = spin_lock_irqsave(&rtc_lock);
    // Read until two reads are equal: the clock may change in the middle
    rtc_read_raw(a);
    for(int tries = 0; tries < 10; tries++) {
        rtc_read_raw(b);
        int same = 1;
        for(int i = 0; i < 7; i++)
            if(a[i] != b[i])
                same = 0;
        if(same)
            break;
        for(int i = 0; i < 7; i++)
            a[i] = b[i];
    }
    uint8_t status_b = cmos_read(0x0B);
    spin_unlock_irqrestore(&rtc_lock, flags);

    int pm = a[2] & 0x80;
    a[2] &= 0x7F;
    if(!(status_b & 0x04)) {    // BCD values
        for(int i = 0; i < 7; i++)
            a[i] = bcd(a[i]);
    }
    int hour = a[2];
    if(!(status_b & 0x02)) {    // 12 hours format
        hour %= 12;
        if(pm)
            hour += 12;
    }
    int century = (a[6] >= 19 && a[6] <= 30) ? a[6] : 20;

    t->second = a[0];
    t->minute = a[1];
    t->hour = hour;
    t->day = a[3];
    t->month = a[4];
    t->year = century * 100 + a[5];
}

/**
 * Date and time in the format of FAT directory entries
 */
uint16_t rtc_fat_date() {
    rtc_time_t t;
    rtc_read(&t);
    if(t.year < 1980 || t.year > 2107 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31)
        return (46 << 9) | (1 << 5) | 1;    // 2026-01-01
    return ((t.year - 1980) << 9) | (t.month << 5) | t.day;
}

uint16_t rtc_fat_time() {
    rtc_time_t t;
    rtc_read(&t);
    return (t.hour << 11) | (t.minute << 5) | (t.second / 2);
}
