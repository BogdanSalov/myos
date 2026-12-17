#ifndef PROC_HOBJECTS_H
#define PROC_HOBJECTS_H

#include <types.h>
#include <proc/kobject.h>
#include <fs/vfs.h>

/*
 * Object types behind handles besides the event (kernel/include/shared/handle.h):
 * timer (kernel/proc/ktimer.c), channel (kernel/proc/channel.c), memory object
 * (kernel/proc/vmo.c). The system calls, for the tables of kernel/arch/x86_64/syscall.c
 */

uint64_t sys_timer_create(uint64_t flags);
uint64_t sys_timer_set(uint64_t h, uint64_t deadline, uint64_t period, uint64_t flags);
uint64_t sys_timer_cancel(uint64_t h);
uint64_t sys_timer_ack(uint64_t h);

uint64_t sys_channel_create(uint64_t flags, uint64_t out);
uint64_t sys_channel_write(uint64_t h, uint64_t bytes, uint64_t nbytes, uint64_t handles, uint64_t nhandles);
uint64_t sys_channel_read(uint64_t h, uint64_t args);

uint64_t sys_vmo_create(uint64_t size, uint64_t flags);
uint64_t sys_vmo_read(uint64_t h, uint64_t buf, uint64_t off, uint64_t len);
uint64_t sys_vmo_write(uint64_t h, uint64_t buf, uint64_t off, uint64_t len);
uint64_t sys_vmo_get_size(uint64_t h, uint64_t size);
uint64_t sys_vmo_map(uint64_t h, uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, uint64_t off);

/* Surface and Window are lightweight resource objects; rendering remains in
 * userspace. Surface owns a reference to its backing VMO, Window to Surface. */
uint64_t vmo_object_size(kobject_t *o);
uint64_t sys_surface_create(uint64_t vmo, uint64_t width, uint64_t height, uint64_t stride, uint64_t format);
uint64_t sys_surface_get_vmo(uint64_t surface, uint64_t rights);
uint64_t sys_surface_info(uint64_t surface, uint64_t info);
uint64_t sys_window_create(uint64_t surface);
uint64_t sys_window_set_surface(uint64_t window, uint64_t surface);
uint64_t sys_vmo_from_fd(uint64_t fd);
vfile_t *vmo_file_open(kobject_t *o, uint32_t rights, int *err);

#endif
