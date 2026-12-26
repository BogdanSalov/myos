#ifndef PROC_HOBJECTS_H
#define PROC_HOBJECTS_H

#include <types.h>
#include <proc/kobject.h>
#include <fs/vfs.h>
#include <mm/memobj.h>
#include <mm/aspace.h>

/*
 * Object types behind handles besides the event (kernel/include/shared/handle.h):
 * timer (kernel/proc/ktimer.c), counter (kernel/proc/counter.c), channel
 * (kernel/proc/channel.c), memory object (kernel/proc/vmo.c). Ports: proc/port.h.
 * The system calls, for the tables of kernel/arch/x86_64/syscall.c
 */

// Timers and counters inside the kernel: the h_* calls and the file descriptors
// of Linux (kernel/fs/eventfd.c) are made of these. The caller has a reference
kobject_t *ktimer_new(void);            // one reference, NULL: no memory
uint64_t ktimer_after(uint64_t ns);     // the deadline that far from now
void ktimer_set(kobject_t *t, uint64_t deadline, uint64_t period);  // clock_ns, period 0: once
void ktimer_cancel(kobject_t *t);
uint64_t ktimer_ack(kobject_t *t);      // times fired since the last one, clears SIGNALED
int ktimer_get(kobject_t *t, uint64_t *deadline, uint64_t *period);     // 1: armed

kobject_t *counter_new(uint64_t value);
int counter_add(kobject_t *c, uint64_t n);                  // -EAGAIN: no room
int counter_take(kobject_t *c, int one, uint64_t *value);   // -EAGAIN: it is 0

uint64_t sys_counter_create(uint64_t value, uint64_t flags);
uint64_t sys_counter_add(uint64_t h, uint64_t n);
uint64_t sys_counter_take(uint64_t h, uint64_t flags, uint64_t value);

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
uint64_t sys_vmo_create_child(uint64_t h, uint64_t options, uint64_t off, uint64_t len);
uint64_t sys_vmo_map(uint64_t h, uint64_t addr, uint64_t len, uint64_t prot, uint64_t flags, uint64_t off);
// Maps the VMO behind handle h of the caller in as. options: PROT_* and MAP_FIXED;
// vma_flags: VMA_LOW or 0 (mm/mmap.h). The address or -errno
int64_t vmo_map_into(aspace_t *as, uint64_t h, uint64_t addr, uint64_t len, uint64_t options, uint64_t off,
                     int vma_flags);

/* Surface and Window are lightweight resource objects; rendering remains in
 * userspace. Surface owns a reference to its backing VMO, Window to Surface. */
uint64_t vmo_object_size(kobject_t *o);

/*
 * VMOs for drivers in user space (kernel/proc/hwdev.c); both
 * return a handle of the caller or -errno. device: size bytes of registers at phys
 * (whole pages), wc: write combining, holding a reference to owner while a
 * handle or a mapping is left. contiguous: ordinary memory in one piece at or below max_addr
 */
int64_t vmo_new_device(uint64_t phys, uint64_t size, int wc, kobject_t *owner, uint32_t rights);
int64_t vmo_new_contiguous(uint64_t size, uint64_t max_addr);
// The memory of VMO o with its pages pinned until vmo_unpin (memobj_pinned_page
// gives them). NULL: device memory
memobj_t *vmo_pin(kobject_t *o);
void vmo_unpin(memobj_t *m);
// Allocates the pages of the first size bytes of VMO o now. 0 or -ENOMEM
int vmo_commit(kobject_t *o, uint64_t size);
uint64_t sys_surface_create(uint64_t vmo, uint64_t width, uint64_t height, uint64_t stride, uint64_t format);
uint64_t sys_surface_get_vmo(uint64_t surface, uint64_t rights);
struct info_buf;
int surface_info(kobject_t *o, struct info_buf *b);      // MX_INFO_SURFACE
uint64_t sys_vmo_from_fd(uint64_t fd);
vfile_t *vmo_file_open(kobject_t *o, uint32_t rights, int *err);

#endif
