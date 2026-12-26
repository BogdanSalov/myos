/*
 * /dev/fb: the framebuffer for programs (kernel/include/shared/fb.h)
 *
 *  ioctl FBIOGET_INFO   size and pixel format
 *  mmap                 the framebuffer itself, write combining (MAP_SHARED)
 *  read / write         the pixels at an offset
 *
 * The master: the one open (vfile) that may draw. Like DRM master, it lets a seat
 * manager (seatd) give the screen to one session at a time:
 *  - an open for writing becomes the master if there is none (the early console
 *    stops drawing until the master is gone);
 *  - while there is one, another open for writing is allowed only to a process
 *    that holds the master itself (seatd opens one per session), else EBUSY;
 *  - FBIO_SET_MASTER on an open makes it the master: allowed if there is none,
 *    or if the caller holds the current master;
 *  - FBIO_DROP_MASTER on the master: no master (the early console comes back);
 *  - the master closed by its last descriptor or mapping: no master.
 * write() needs the master (EBUSY). mmap is allowed to any open for writing: a
 * session that is not active must stop drawing when its seat manager says so
 * (the mapping is not taken away). Read only opens are free.
 * Registered only in graphics mode (no /dev/fb in the VGA text mode).
 */

#include <fs/vfs.h>
#include <fs/devfs.h>
#include <drivers/video.h>
#include <mm/memory.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/fb.h>
#include <kmsg.h>

extern struct vbe_mem vbemem;

static spinlock_t fb_lock = SPINLOCK_INIT("fb");
static vfile_t *fb_master = NULL;       // the open that may draw (NULL: the early console)

static uint64_t fb_map_size() {
    return (vbemem.buffer_size + PAGE_SIZE - 1) & ~(uint64_t) (PAGE_SIZE - 1);
}

// p has the master open among its descriptors (call with fb_lock held)
static int holds_master(process_t *p) {
    if(p == NULL || fb_master == NULL)
        return 0;
    for(int i = 0; i < PROC_MAX_FILES; i++)
        if(p->files[i] == fb_master)
            return 1;
    return 0;
}

// The master changed from had to has (1: there is one): show or hide the early console
static void master_changed(int had, int has) {
    if(had != has)
        earlycon_hide(has);
}

static int fb_open(vfile_t *f) {
    if(!(f->mode & VFS_WRITE))
        return 0;
    uint64_t flags = spin_lock_irqsave(&fb_lock);
    if(fb_master && !holds_master(get_cur_proc())) {
        spin_unlock_irqrestore(&fb_lock, flags);
        return VFS_EBUSY;
    }
    int had = fb_master != NULL;
    if(!had)
        fb_master = f;
    spin_unlock_irqrestore(&fb_lock, flags);
    master_changed(had, 1);
    return 0;
}

static void fb_close(vfile_t *f) {
    uint64_t flags = spin_lock_irqsave(&fb_lock);
    int was_master = (fb_master == f);
    if(was_master)
        fb_master = NULL;
    spin_unlock_irqrestore(&fb_lock, flags);
    if(was_master)
        master_changed(1, 0);
}

static int64_t fb_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) f;
    if(off >= vbemem.buffer_size)
        return 0;
    if(n > vbemem.buffer_size - off)
        n = vbemem.buffer_size - off;
    memcpy(buf, vbemem.mem + off, n);
    return n;
}

static int64_t fb_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    if(f != fb_master)
        return VFS_EBUSY;
    if(off >= vbemem.buffer_size)
        return VFS_ENOSPC;
    if(n > vbemem.buffer_size - off)
        n = vbemem.buffer_size - off;
    memcpy(vbemem.mem + off, buf, n);
    return n;
}

static int fb_ioctl(vfile_t *f, uint64_t req, void *arg) {
    process_t *p = get_cur_proc();
    switch(req) {
        case FBIOGET_INFO: {
            if(p == NULL || !vmm_user_ok(proc_pdir(p), (vmm_addr_t) arg, sizeof(fb_info_t), 1))
                return -EFAULT;
            fb_info_t info;
            memset(&info, 0, sizeof(info));
            info.width = vbemem.xres;
            info.height = vbemem.yres;
            info.pitch = vbemem.pitch;
            info.bpp = vbemem.bpp;
            info.bytes_per_pixel = vbemem.bytes;
            info.red_pos = vbemem.red_pos;
            info.red_size = vbemem.red_size;
            info.green_pos = vbemem.green_pos;
            info.green_size = vbemem.green_size;
            info.blue_pos = vbemem.blue_pos;
            info.blue_size = vbemem.blue_size;
            info.size = fb_map_size();
            info.phys = vbemem.phys;
            memcpy(arg, &info, sizeof(info));
            return 0;
        }
        case FBIO_SET_CONSOLE_FONT: {
            if(f != fb_master)
                return -EPERM;
            if(!p || !vmm_user_ok(proc_pdir(p), (vmm_addr_t)arg, sizeof(fb_console_font_t), 0))
                return -EFAULT;
            earlycon_set_font(arg);
            return 0;
        }
        case FBIO_SET_MASTER: {
            if(!(f->mode & VFS_WRITE))
                return -EBADF;
            uint64_t flags = spin_lock_irqsave(&fb_lock);
            if(fb_master && fb_master != f && !holds_master(p)) {
                spin_unlock_irqrestore(&fb_lock, flags);
                return -EPERM;
            }
            int had = fb_master != NULL;
            fb_master = f;
            spin_unlock_irqrestore(&fb_lock, flags);
            master_changed(had, 1);
            return 0;
        }
        case FBIO_DROP_MASTER: {
            uint64_t flags = spin_lock_irqsave(&fb_lock);
            if(fb_master != f) {
                spin_unlock_irqrestore(&fb_lock, flags);
                return -EINVAL;
            }
            fb_master = NULL;
            spin_unlock_irqrestore(&fb_lock, flags);
            master_changed(1, 0);
            return 0;
        }
        case FBIO_IS_MASTER:
            return f == fb_master ? 1 : 0;
    }
    return -ENOTTY;
}

static int fb_mmap(vfile_t *f, uint64_t off, uint64_t len, uint64_t *phys, int *wc) {
    if(!(f->mode & VFS_WRITE))
        return -EACCES;
    uint64_t size = fb_map_size();
    if(off >= size || len > size - off)
        return -EINVAL;
    *phys = vbemem.phys + off;
    *wc = 1;
    return 0;
}

static uint64_t fb_size(vfile_t *f) {
    (void) f;
    return vbemem.buffer_size;
}

static const file_ops_t fb_ops = {
    .open = fb_open,
    .read = fb_read,
    .write = fb_write,
    .size = fb_size,
    .close = fb_close,
    .ioctl = fb_ioctl,
    .mmap = fb_mmap,
};

/**
 * Adds /dev/fb if the screen is in graphics mode (devfs_init)
 */
void fbdev_register() {
    if(is_text_mode() || vbemem.mem == NULL)
        return;
    // The framebuffer must be page aligned to be mapped as it is
    if(vbemem.phys & (PAGE_SIZE - 1)) {
        printk(KERN_WARNING "fb: framebuffer at 0x%lx is not page aligned: no /dev/fb\n", vbemem.phys);
        return;
    }
    devfs_register("fb", &fb_ops, vbemem.buffer_size, NULL);
}
