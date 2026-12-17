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

#ifndef RTC_H
#define RTC_H

#include <types.h>

// Same layout as time_info_t of the programs (lib/libc/include/unistd.h)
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
