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

#include <drivers/device.h>
#include <proc/info.h>
#include <shared/string.h>
#include <fs/vfs.h>
#include <fs/devfs.h>
#include <drivers/video.h>

static device_t *devices[MAX_DEVICES];

void device_register(device_t *dev) {
    if(dev->id < 0 || dev->id >= MAX_DEVICES)
        return;
    if(dev->block_size == 0)
        dev->block_size = 512;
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
 * name: "hda" or a path "/hda/dir/file" (the first component counts)
 */
static int name_matches(device_t *d, char *name) {
    if(name[0] == '/')
        name++;
    int n = strlen(d->mount);
    return strncmp(d->mount, name, n) == 0 && (name[n] == 0 || name[n] == '/');
}

device_t *get_dev_by_name(char *name) {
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

int get_dev_id_by_name(char *name) {
    device_t *d = get_dev_by_name(name);
    return d ? d->id : -1;
}

void disks_list(info_buf_t *b) {
    static const char *drivers[] = {"floppy", "ide", "ahci", "nvme", "usb"};    // DEV_*
    for(int i = 0; i < MAX_DEVICES; i++) {
        device_t *d = devices[i];
        mx_disk_record_t *r = d ? info_next(b) : NULL;
        if(r == NULL)
            continue;
        strncpy(r->name, d->mount, sizeof(r->name) - 1);
        strncpy(r->driver, d->type >= 0 && d->type < 5 ? drivers[d->type] : "?", sizeof(r->driver) - 1);
        strncpy(r->filesystem, d->fsname, sizeof(r->filesystem) - 1);
        strncpy(r->model, d->model, sizeof(r->model) - 1);
        r->size = d->sectors * 512;
        r->sector_size = d->block_size;
    }
}
