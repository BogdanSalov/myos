#ifndef NET_WIRELESS_H
#define NET_WIRELESS_H

#include <types.h>

/* Driver extension point for wireless ioctls; callbacks never retain uarg. */
typedef int (*wireless_ioctl_fn)(uint64_t request, void *user_argument);

int wireless_register_ioctl(wireless_ioctl_fn handler);
int wireless_ioctl(uint64_t request, void *user_argument);

#endif
