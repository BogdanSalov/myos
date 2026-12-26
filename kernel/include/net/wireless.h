#ifndef NET_WIRELESS_H
#define NET_WIRELESS_H

#include <types.h>
#include <shared/net/wireless.h>

struct netdev;

/*
 * Wireless control (kernel/net/wireless.c): a Wi-Fi driver gives its netdev
 * these operations (netdev_t.wireless); the network core and the control
 * channel (kernel/net/netctl.c) only see them. All arguments are kernel
 * memory; a driver keeps no pointer after returning.
 *
 * The driver says when the state behind scan_status or connect_status
 * changes: netdev_event_post(dev, NETCTL_EV_WIFI_SCAN / NETCTL_EV_WIFI_CONNECT)
 * after the change. That includes a join that ends by itself (the access point
 * left or is out of range): state FAILED, failed_stage CONNECTED.
 */
typedef struct wireless_ops {
    int (*scan_start)(struct netdev *dev, const wifi_scan_request_t *request);
    int (*scan_status)(struct netdev *dev, wifi_scan_status_t *out);
    // One BSS of the latest scan: 0, -ENOENT past the last one
    int (*scan_result)(struct netdev *dev, uint32_t index, wifi_scan_result_t *out);
    int (*connect)(struct netdev *dev, const wifi_connect_request_t *request);
    int (*connect_status)(struct netdev *dev, wifi_connect_status_t *out);
    int (*disconnect)(struct netdev *dev);
} wireless_ops_t;

// The wireless device with this ifindex; 0: the first one. NULL if none
struct netdev *wireless_dev(int ifindex);
// SIOC*WIFI* socket ioctls (POSIX compatibility): on the first wireless device
int wireless_ioctl(uint64_t request, void *user_argument);

#endif
