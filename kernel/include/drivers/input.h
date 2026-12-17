#ifndef DRIVERS_INPUT_H
#define DRIVERS_INPUT_H

#include <types.h>
#include <shared/input.h>

/*
 * Input devices of the kernel's drivers (kernel/drivers/input/input.c), handed to
 * programs as channels (mx_input_connect, kernel/include/shared/input.h). The drivers
 * report events from their interrupt handlers; input_sync ends a group
 * (SYN_REPORT) and sends it
 */

// One event (interrupt context is fine); input_sync ends a group (SYN_REPORT)
void input_report(int dev, uint16_t type, uint16_t code, int32_t value, uint32_t ch);
void input_sync(int dev);

// input_connect(dev, flags, int32_t *out): a new connection to a device
uint64_t sys_input_connect(uint64_t dev, uint64_t flags, uint64_t out);

#endif
