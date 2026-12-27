/*
 * What a driver tells about its hardware (MX_INFO_DRIVER_STATE): a list of named
 * values, for people and tests. A PCI driver gives them in pci_driver_t.inspect, which
 * runs in a thread that asks and may take the driver's locks
 */

#ifndef PROC_PROPS_H
#define PROC_PROPS_H

#include <proc/info.h>

typedef struct props {
    info_buf_t *b;
    char device[24];
    char part[16];              // set with prop_part, "" for the whole device
} props_t;

void prop_part(props_t *p, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void prop_number(props_t *p, const char *name, uint64_t v);
void prop_hex(props_t *p, const char *name, uint64_t v);
void prop_flag(props_t *p, const char *name, int on);
void prop_text(props_t *p, const char *name, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
// How the device interrupts ("MSI", "MSI-X"; vector 0: it is polled) and how often it did
void prop_interrupts(props_t *p, const char *kind, uint32_t vector, uint64_t count);

void driver_state_list(info_buf_t *b);      // MX_INFO_DRIVER_STATE

#endif
