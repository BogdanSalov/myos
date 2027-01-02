/*
 * /dev/fb: the framebuffer for programs (kernel/include/shared/fb.h)
 *
 *  ioctl FBIOGET_INFO   size and pixel format
 *  ioctl FBIO_BLIT      rows from a buffer to the screen, by a device (screen_blit_register)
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
 * Registered only when the loader found a screen (UEFI GOP).
 */

#include <fs/vfs.h>
#include <fs/devfs.h>
#include <drivers/video.h>
#include <mm/memory.h>
#include <mm/uaccess.h>
#include <proc/proc.h>
#include <proc/sched.h>
#include <proc/spinlock.h>
#include <shared/string.h>
#include <shared/errno.h>
#include <shared/fb.h>
#include <kmsg.h>


static spinlock_t fb_lock = SPINLOCK_INIT("fb");
static vfile_t *fb_master = NULL;       // the open that may draw (NULL: the early console)

static screen_blit_t blit;
static int has_blit;                    // set once, after blit
#define BLIT_MAP_OFFSET (1ULL << 40)    // far behind any framebuffer

int screen_blit_register(const screen_blit_t *b) {
    if(has_blit || b->size < screen.buffer_size)
        return -1;
    blit = *b;
    __atomic_store_n(&has_blit, 1, __ATOMIC_RELEASE);
    return 0;
}

// The next one to draw must not be overwritten by a copy of the last one
static void blit_finish() {
    if(__atomic_load_n(&has_blit, __ATOMIC_ACQUIRE))
        (void) blit.wait(blit.owner);
}

static uint64_t fb_map_size() {
    return (screen.buffer_size + PAGE_SIZE - 1) & ~(uint64_t) (PAGE_SIZE - 1);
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
    if(was_master) {
        blit_finish();
        master_changed(1, 0);
    }
}

static int64_t fb_read(vfile_t *f, void *buf, uint64_t off, uint64_t n) {
    (void) f;
    if(off >= screen.buffer_size)
        return 0;
    if(n > screen.buffer_size - off)
        n = screen.buffer_size - off;
    memcpy(buf, screen.mem + off, n);
    return n;
}

static int64_t fb_write(vfile_t *f, const void *buf, uint64_t off, uint64_t n) {
    if(f != fb_master)
        return VFS_EBUSY;
    if(off >= screen.buffer_size)
        return VFS_ENOSPC;
    if(n > screen.buffer_size - off)
        n = screen.buffer_size - off;
    memcpy(screen.mem + off, buf, n);
    return n;
}

static int fb_ioctl(vfile_t *f, uint64_t req, void *arg) {
    process_t *p = get_cur_proc();
    switch(req) {
        case FBIOGET_INFO: {
            fb_info_t info;
            memset(&info, 0, sizeof(info));
            info.width = screen.xres;
            info.height = screen.yres;
            info.pitch = screen.pitch;
            info.bpp = 32;
            info.bytes_per_pixel = 4;
            info.red_pos = screen.red_pos;
            info.red_size = screen.red_size;
            info.green_pos = screen.green_pos;
            info.green_size = screen.green_size;
            info.blue_pos = screen.blue_pos;
            info.blue_size = screen.blue_size;
            info.size = fb_map_size();
            info.phys = screen.phys;
            return copy_to_user(arg, &info, sizeof(info));
        }
        case FBIO_SET_CONSOLE_FONT: {
            if(f != fb_master)
                return -EPERM;
            fb_console_font_t *font = kmalloc(sizeof(*font));
            if(font == NULL)
                return -ENOMEM;
            int r = copy_from_user(font, arg, sizeof(*font));
            if(r == 0)
                earlycon_set_font(font);
            kfree(font);
            return r;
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
            blit_finish();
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
            blit_finish();
            master_changed(1, 0);
            return 0;
        }
        case FBIO_GET_BLIT: {
            if(!__atomic_load_n(&has_blit, __ATOMIC_ACQUIRE))
                return -ENODEV;
            fb_blit_info_t info = { .map_offset = BLIT_MAP_OFFSET, .size = blit.size };
            return copy_to_user(arg, &info, sizeof(info));
        }
        case FBIO_BLIT: {
            fb_blit_t rows;
            if(!__atomic_load_n(&has_blit, __ATOMIC_ACQUIRE))
                return -ENODEV;
            if(f != fb_master)
                return -EPERM;
            if(copy_from_user(&rows, arg, sizeof(rows)) < 0)
                return -EFAULT;
            if(rows.height == 0 || rows.y >= screen.yres || rows.height > screen.yres - rows.y)
                return -EINVAL;
            return blit.copy(blit.owner, (uint64_t) rows.y * screen.pitch,
                             (uint64_t) rows.height * screen.pitch) < 0 ? -EIO : 0;
        }
        case FBIO_BLIT_WAIT:
            if(!__atomic_load_n(&has_blit, __ATOMIC_ACQUIRE))
                return -ENODEV;
            return blit.wait(blit.owner) < 0 ? -EIO : 0;
        case FBIO_IS_MASTER:
            return f == fb_master ? 1 : 0;
    }
    return -ENOTTY;
}

static int fb_mmap(vfile_t *f, uint64_t off, uint64_t len, uint64_t *phys, int *wc) {
    if(!(f->mode & VFS_WRITE))
        return -EACCES;
    uint64_t size = fb_map_size();
    if(off >= BLIT_MAP_OFFSET && __atomic_load_n(&has_blit, __ATOMIC_ACQUIRE)) {
        off -= BLIT_MAP_OFFSET;
        if(off >= blit.size || len > blit.size - off)
            return -EINVAL;
        *phys = blit.phys + off;
        *wc = 0;
        return 0;
    }
    if(off >= size || len > size - off)
        return -EINVAL;
    *phys = screen.phys + off;
    *wc = 1;
    return 0;
}

static uint64_t fb_size(vfile_t *f) {
    (void) f;
    return screen.buffer_size;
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
 * Adds /dev/fb if there is a framebuffer (devfs_init)
 */
void fbdev_register() {
    if(screen.mem == NULL)
        return;
    // The framebuffer must be page aligned to be mapped as it is
    if(screen.phys & (PAGE_SIZE - 1)) {
        printk(KERN_WARNING "fb: framebuffer at 0x%lx is not page aligned: no /dev/fb\n", screen.phys);
        return;
    }
    devfs_register("fb", &fb_ops, screen.buffer_size, NULL);
}
