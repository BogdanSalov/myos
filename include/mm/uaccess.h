#ifndef MM_UACCESS_H
#define MM_UACCESS_H

#include <types.h>

/*
 * The only supported boundary for copying data between a process and the
 * kernel. Returns 0 on success, -EFAULT for an inaccessible user range.
 * These routines recover from a page fault in the actual copy operation.
 */
int copy_from_user(void *dst, const void *src, size_t len);
int copy_to_user(void *dst, const void *src, size_t len);
/* Returns the string length including NUL, or 0 if unreadable/unterminated. */
size_t copy_from_user_string(char *dst, const char *src, size_t max);
int copy_from_user_u64(uint64_t *dst, const uint64_t *src);
int copy_to_user_u64(uint64_t *dst, uint64_t value);
int copy_from_user_int(int *dst, const int *src);
int copy_to_user_int(int *dst, int value);

#endif
