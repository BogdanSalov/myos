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

#include <drivers/audio.h>
#include <drivers/io.h>

/**
 * Turns the PC speaker on at ~1000 Hz using PIT channel 2
 * outportb takes (port, value): the arguments were swapped before
 */
void beep() {
    uint32_t divisor = 1193180 / 1000;
    outportb(0x43, 0xB6);                       // channel 2, lobyte/hibyte, square wave
    outportb(0x42, divisor & 0xFF);
    outportb(0x42, (divisor >> 8) & 0xFF);
    
    outportb(0x61, inportb(0x61) | 3);          // connect the speaker to channel 2
}

/**
 * Turns the PC speaker off
 */
void beep_off() {
    outportb(0x61, inportb(0x61) & ~3);
}
