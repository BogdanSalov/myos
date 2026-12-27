#ifndef PROC_EVENT_H
#define PROC_EVENT_H

#include <types.h>

/*
 * Events and their subscriptions (kernel/include/shared/handle.h for programs,
 * kernel/proc/event.c). To make something in the kernel an event that programs can
 * subscribe to, see "News" in proc/kobject.h: nothing here changes for it.
 */

uint64_t sys_event_create(uint64_t flags);
uint64_t sys_event_subscribe(uint64_t event, uint64_t h, uint64_t signals, uint64_t set);
uint64_t sys_event_unsubscribe(uint64_t event, uint64_t h);

#endif
