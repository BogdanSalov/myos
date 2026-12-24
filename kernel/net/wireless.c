/*
 * Generic wireless control.
 *
 * Wi-Fi drivers fill netdev_t.wireless; the core knows only these operations
 * and the shared userspace ABI (shared/net/wireless.h), not individual
 * devices. The control channel (netctl.c) calls the operations directly; the
 * socket ioctls below copy the user structures and do the same.
 */
#include <net/wireless.h>
#include <net/netdev.h>
#include <net/uaccess.h>
#include <shared/errno.h>
#include <shared/string.h>
#include <proc/subject.h>

struct netdev *wireless_dev(int ifindex) {
    if(ifindex > 0) {
        netdev_t *dev = netdev_by_index(ifindex);
        return dev && dev->wireless ? dev : NULL;
    }
    int n = netdev_count();
    for(int i = 0; i < n; i++) {
        netdev_t *dev = netdev_get(i);
        if(dev->wireless)
            return dev;
    }
    return NULL;
}

int wireless_ioctl(uint64_t request, void *user_argument) {
    switch(request) {
    case SIOCWIFISCAN: case SIOCGWIFISTATUS: case SIOCGWIFISCANRESULT:
    case SIOCWIFICONNECT: case SIOCGWIFICONNECT: case SIOCWIFIDISCONNECT:
        break;
    default:
        return -ENOIOCTLCMD;
    }
    if((request == SIOCWIFISCAN || request == SIOCWIFICONNECT || request == SIOCWIFIDISCONNECT) &&
       !subject_privileged(H_SUBJECT_PRIV_NET))
        return -EPERM;
    netdev_t *dev = wireless_dev(0);
    if(dev == NULL)
        return -ENODEV;
    const wireless_ops_t *ops = dev->wireless;
    if(request == SIOCWIFIDISCONNECT)
        return ops->disconnect(dev);
    if(user_argument == NULL)
        return -EFAULT;

    switch(request) {
    case SIOCWIFISCAN: {
        wifi_scan_request_t scan;
        if(copy_from_user(&scan, user_argument, sizeof(scan)) < 0)
            return -EFAULT;
        return ops->scan_start(dev, &scan);
    }
    case SIOCGWIFISTATUS: {
        wifi_scan_status_t status;
        memset(&status, 0, sizeof(status));
        int r = ops->scan_status(dev, &status);
        if(r < 0)
            return r;
        return copy_to_user(user_argument, &status, sizeof(status)) < 0 ? -EFAULT : 0;
    }
    case SIOCGWIFISCANRESULT: {
        wifi_scan_result_t result;
        if(copy_from_user(&result, user_argument, sizeof(result)) < 0)
            return -EFAULT;
        uint32_t index = result.index;
        memset(&result, 0, sizeof(result));
        int r = ops->scan_result(dev, index, &result);
        if(r < 0)
            return r;
        return copy_to_user(user_argument, &result, sizeof(result)) < 0 ? -EFAULT : 0;
    }
    case SIOCWIFICONNECT: {
        wifi_connect_request_t connect;
        if(copy_from_user(&connect, user_argument, sizeof(connect)) < 0)
            return -EFAULT;
        int r = ops->connect(dev, &connect);
        // The passphrase does not stay on the kernel stack
        volatile uint8_t *p = (volatile uint8_t *) &connect;
        for(size_t i = 0; i < sizeof(connect); i++)
            p[i] = 0;
        return r;
    }
    default: {   // SIOCGWIFICONNECT
        wifi_connect_status_t status;
        memset(&status, 0, sizeof(status));
        int r = ops->connect_status(dev, &status);
        if(r < 0)
            return r;
        return copy_to_user(user_argument, &status, sizeof(status)) < 0 ? -EFAULT : 0;
    }
    }
}
