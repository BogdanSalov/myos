/*
 * Table of the block devices (kernel/include/drivers/device.h)
 */

#include <drivers/device.h>
#include <proc/info.h>
#include <shared/string.h>
#include <fs/vfs.h>
#include <fs/devfs.h>

static device_t *devices[MAX_DEVICES];

void device_register(device_t *dev) {
    if(dev->id < 0 || dev->id >= MAX_DEVICES)
        return;
    if(dev->block_size == 0)
        dev->block_size = 512;
    spinlock_init(&dev->latency_lock, "disk latency");
    if(dev->io_lock == NULL) {
        dev->own_lock = (mutex_t) MUTEX_INIT;
        dev->io_lock = &dev->own_lock;
    }
    devices[dev->id] = dev;
    devfs_register_disk(dev);
}

int device_count() {
    return MAX_DEVICES;
}

/**
 * name: "sda" or a path "/sda/dir/file" (the first component counts)
 */
static int name_matches(const device_t *d, const char *name) {
    if(name[0] == '/')
        name++;
    int n = strlen(d->mount);
    return strncmp(d->mount, name, n) == 0 && (name[n] == 0 || name[n] == '/');
}

device_t *get_dev_by_name(const char *name) {
    if(name == NULL)
        return NULL;
    for(int i = 0; i < MAX_DEVICES; i++)
        if(devices[i] && name_matches(devices[i], name))
            return devices[i];
    return NULL;
}

device_t *get_dev_by_id(int id) {
    return (id >= 0 && id < MAX_DEVICES) ? devices[id] : NULL;
}

int get_dev_id_by_name(const char *name) {
    device_t *d = get_dev_by_name(name);
    return d ? d->id : -1;
}

void disks_list(info_buf_t *b) {
    static const char *const drivers[] = {[DEV_AHCI] = "ahci", [DEV_NVME] = "nvme", [DEV_USB] = "usb"};
    for(int i = 0; i < MAX_DEVICES; i++) {
        device_t *d = devices[i];
        mx_disk_record_t *r = d ? info_next(b) : NULL;
        if(r == NULL)
            continue;
        strlcpy(r->name, d->mount, sizeof(r->name));
        strlcpy(r->driver, drivers[d->type], sizeof(r->driver));
        strlcpy(r->filesystem, d->fsname, sizeof(r->filesystem));
        strlcpy(r->model, d->model, sizeof(r->model));
        r->size = d->sectors * 512;
        r->sector_size = d->block_size;
    }
}
