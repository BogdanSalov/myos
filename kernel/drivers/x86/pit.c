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

#include <arch/x86_64/hal.h>
#include <proc/sched.h>
#include <arch/x86_64/clock.h>
#include <arch/x86_64/timer.h>
#include <proc/spinlock.h>

// Updated by the timer interrupt (kernel/arch/x86_64/idt.c)
volatile uint32_t sched_on = 0;
volatile uint32_t pit_total_ticks = 0;  // PIT interrupts since boot (the clock without a better source)

/**
 * Called by the timer interrupt
 */
void pit_tick() {
    pit_total_ticks++;
}

void sched_state(int on) {
    sched_on = on;
}

// The scheduler runs and may switch on this CPU (preemption on)
int get_sched_state() {
    return sched_on && this_cpu_read(preempt_count) == 0;
}

void pit_send_command(uint8_t cmd) {
    outportb(PIT_REG_COMMAND, cmd);
}

void pit_send_data(uint16_t data, uint8_t counter) {
    if(counter == PIT_COUNTER_0)
        outportb(PIT_REG_COUNTER0, data);
    else if(counter == PIT_COUNTER_1)
        outportb(PIT_REG_COUNTER1, data);
    else if(counter == PIT_COUNTER_2)
        outportb(PIT_REG_COUNTER2, data);
}

uint8_t pit_read_data(uint8_t counter) {
    if(counter == PIT_COUNTER_0)
        return inportb(PIT_REG_COUNTER0);
    else if(counter == PIT_COUNTER_1)
        return inportb(PIT_REG_COUNTER1);
    else if(counter == PIT_COUNTER_2)
        return inportb(PIT_REG_COUNTER2);
    else
        return NULL;
}

void pit_init() {
    // The timer interrupt (vector 32) is handled directly by isr_dispatch (kernel/arch/x86_64/idt.c)
}

void pit_start_counter(uint32_t frequency, uint8_t counter, uint8_t mode) {
    if(frequency == 0)
        return;
    
    // 1193180 doesn't fit in 16 bits: compute the divisor in 32 bits
    uint32_t divisor = 1193180 / frequency;
    if(divisor > 0xFFFF)
        divisor = 0xFFFF;
    if(divisor == 0)
        divisor = 1;
    
    uint8_t ocw = 0;
    ocw = (ocw & ~PIT_MODE_MASK) | mode;
    ocw = (ocw & ~PIT_RL_MASK) | PIT_RL_DATA;
    ocw = (ocw & ~PIT_COUNTER_MASK) | counter;
    pit_send_command(ocw);
    pit_send_data(divisor & 0xFF, counter);
    pit_send_data((divisor >> 8) & 0xFF, counter);
}

/**
 * Gives the CPU to the other threads now (software interrupt: kernel/arch/x86_64/idt.c runs the
 * scheduler). Also with the interrupts off
 */
void sched_yield() {
    assert_no_spinlocks("sched_yield");
    asm volatile("int $0x31" : : : "memory");
}

/**
 * Milliseconds since boot (from the clock source: also with the interrupts off)
 */
uint32_t get_total_ticks() {
    return (uint32_t) (clock_ns() / NSEC_PER_MSEC);
}

uint64_t get_idle_ticks() {
    return this_cpu_read(idle_ns) / NSEC_PER_MSEC;
}
