#ifndef NET_UACCESS_H
#define NET_UACCESS_H

/*
 * Compatibility include for networking code. User-memory access is centralized
 * in kernel/mm/uaccess.c; networking must not define its own unchecked memcpy wrappers.
 */
#include <mm/uaccess.h>

#endif
