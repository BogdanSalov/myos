/*
 * ELF loader: a program and its interpreter into a new address space
 */

#include <proc/proc.h>
#include <mm/memory.h>
#include <fs/vfs.h>
#include <shared/string.h>
#include <elf.h>
#include <drivers/video.h>
#include <mm/mmap.h>
#include <mm/memobj.h>
#include <shared/errno.h>
#include <proc/mutex.h>
#include <mm/kheap.h>
#include <shared/sys/mman.h>
#include <mm/pagecache.h>

// Biggest alignment of the interpreter's segments honored (2 MB: large pages)
#define INTERP_MAX_ALIGN        (2 * 1024 * 1024)

// Biggest executable file (it is read into contiguous physical memory)
#define MAX_PROGRAM_SIZE        (64 * 1024 * 1024)

/**
 * A program interpreter (the dynamic linker) is one absolute path that ends with its 0
 * inside the file
 */
static int interp_valid(const uint8_t *image, uint64_t file_size, const program_header_t *ph) {
    if(ph->filesz < 2 || ph->filesz > VFS_PATH_LEN || ph->offset > file_size || ph->filesz > file_size - ph->offset)
        return 0;
    const char *path = (const char *) image + ph->offset;
    return path[0] == '/' && memchr(path, 0, ph->filesz) == path + ph->filesz - 1;
}

int elf_validate(const uint8_t *image, uint64_t file_size) {
    const elf_header_t *eh = (const elf_header_t *) image;
    const char *wrong = NULL;
    if(file_size < sizeof(*eh) || memcmp(eh->ident, "\x7f" "ELF", 4) != 0)
        wrong = "not an ELF file";
    else if(eh->ident[4] != ELF_CLASS_64 || eh->ident[5] != ELF_DATA_LSB || eh->machine != ELF_EM_X86_64)
        wrong = "not built for x86_64";
    else if(eh->type != ELF_ET_EXEC && eh->type != ELF_ET_DYN)
        wrong = "not an executable";
    else if(eh->ident[6] != 1 || eh->version != 1)
        wrong = "unknown ELF version";
    // (the offset is any number of the file: no sum with it may wrap)
    else if(eh->phentsize != sizeof(program_header_t) || eh->phoff > file_size ||
            eh->phnum > (file_size - eh->phoff) / sizeof(program_header_t))
        wrong = "bad program headers";
    if(wrong == NULL) {
        // Static-pie (ET_DYN without PT_INTERP) relocates itself
        const program_header_t *ph = (const program_header_t *) (image + eh->phoff);
        for(int i = 0; i < eh->phnum; i++)
            if(ph[i].type == ELF_PT_INTERP && !interp_valid(image, file_size, &ph[i]))
                wrong = "bad program interpreter";
    }
    if(wrong)
        printk(KERN_INFO "elf: %s\n", wrong);
    return wrong == NULL;
}

/**
 * Reads the executable into a buffer of contiguous physical memory (used through
 * the direct map). Returns the buffer and sets *size, NULL on error; *key (if
 * not NULL) gets the file's page cache entry, taken before the read (no
 * mnt: not cached). Free the buffer with free_elf_file.
 */
uint8_t *load_elf_file(const char *name, uint64_t *size, pc_key_t *key) {
    int err;
    vfile_t *f = vfs_open(name, "r", &err);
    if(f == NULL) {
        printk(err == VFS_EISDIR ? "Is a directory\n" : "Failed opening file\n");
        return NULL;
    }
    uint64_t len = vfs_fsize(f);
    if(len == 0 || len > MAX_PROGRAM_SIZE) {
        printk(len ? "Executable too big (max %d MB)\n" : "Empty file\n", MAX_PROGRAM_SIZE >> 20);
        vfs_close(f);
        return NULL;
    }

    // Rounded up like free_elf_file
    uint64_t blocks = (len + 511 + PAGE_SIZE - 1) / PAGE_SIZE;
    void *phys = pmm_malloc_contiguous(blocks);
    if(phys == NULL) {
        printk(KERN_INFO "Not enough memory to load the program\n");
        vfs_close(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *) PHYS_TO_VIRT(phys);
    if(key && !pagecache_open(f->vn, len, key))
        key->mnt = NULL;
    uint64_t loaded = 0;
    while(loaded < len) {
        int64_t r = vfs_read(f, buf + loaded, len - loaded);
        if(r <= 0)
            break;
        loaded += r;
    }
    vfs_close(f);
    if(loaded < len) {
        printk(KERN_INFO "Read error\n");
        free_elf_file(buf, len);
        return NULL;
    }
    *size = len;
    return buf;
}

void free_elf_file(uint8_t *buf, uint64_t size) {
    if(buf == NULL)
        return;
    uint64_t blocks = (size + 511 + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t phys = virt_to_phys(buf);
    for(uint64_t i = 0; i < blocks; i++)
        pmm_free((void *) (phys + i * PAGE_SIZE));
}

/*
 * Where the segments of one ELF file went: [start, end) page aligned, the
 * entry point, the program headers in memory (0: not in a segment) and the
 * load bias (added to every address of an ET_DYN file)
 */
typedef struct {
    uint64_t start, end;
    uint64_t entry, phdr, bias;
} elf_map_t;

#define PAGE_MASK_LOW   ((uint64_t) PAGE_SIZE - 1)

static int put_bytes(memobj_t *o, const void *from, uint64_t off, uint64_t n) {
    return memobj_write(o, from, off, n) == n ? 0 : -ENOMEM;
}

/**
 * Puts the segment ph of image into the object o, at off. A page of a read-only
 * segment is the page cache's (key) if it holds only bytes of the file: no bss in
 * it. The rest is copied; a page without bytes of the file stays missing and
 * reads as zeros. Pages before the offset `used` have data of earlier segments.
 * 0 or -ENOMEM
 */
static int fill_segment(memobj_t *o, uint64_t off, program_header_t *ph, uint8_t *image, uint64_t file_size,
                        pc_key_t *key, uint64_t used) {
    uint64_t end = off + ph->memsz, file_end = off + ph->filesz;
    // Its bss in a page with an earlier segment: a cached page has other bytes there
    for(uint64_t at = file_end > off ? file_end : off; at < used && at < end; at++)
        if(put_bytes(o, "", at, 1) < 0)
            return -ENOMEM;
    if(key == NULL || key->mnt == NULL || (ph->flags & ELF_PF_W) || ((off ^ ph->offset) & PAGE_MASK_LOW))
        return put_bytes(o, image + ph->offset, off, ph->filesz);
    for(uint64_t at = off; at < file_end; ) {
        uint64_t page = at & ~PAGE_MASK_LOW, next = page + PAGE_SIZE;
        uint64_t foff = ph->offset + (at - off), phys;
        if(page >= used && file_end >= (next < end ? next : end) &&
           pagecache_get_buf(key, foff / PAGE_SIZE, image, file_size, &phys) == 0) {
            if(memobj_set_page(o, page / PAGE_SIZE, phys, 1) < 0) {
                pmm_free((void *) phys);
                return -ENOMEM;
            }
        } else if(put_bytes(o, image + foff, at, (next < file_end ? next : file_end) - at) < 0) {
            return -ENOMEM;
        }
        at = next;
    }
    return 0;
}

/**
 * Loads the segments of image into one object and adds their areas to as. ET_EXEC
 * goes to its own addresses; ET_DYN is moved so that its lowest segment starts at
 * base (page aligned). The segments must be in
 * [USER_SPACE_START, MMAP_BASE), in the order of their addresses. 0 or -errno
 */
static int load_segments(uint8_t *image, uint64_t file_size, pc_key_t *key, uint64_t base, aspace_t *as,
                         elf_map_t *out) {
    elf_header_t *eh = (elf_header_t *) image;
    program_header_t *ph = (program_header_t *) (image + eh->phoff);
    uint64_t phsize = (uint64_t) eh->phnum * sizeof(program_header_t);
    int n = eh->phnum;

    // Where they go
    uint64_t bias = 0, first = 0, start = 0, end = 0, phdr = 0;
    int found = 0;
    for(int i = 0; i < n; i++) {
        // The headers themselves: PT_PHDR, or the part of a loaded segment that holds them
        if(ph[i].type == ELF_PT_PHDR)
            phdr = ph[i].vaddr;
        if(ph[i].type != ELF_PT_LOAD || ph[i].memsz == 0)
            continue;
        if(!found) {
            first = ph[i].vaddr;
            if(eh->type == ELF_ET_DYN)
                bias = base - (first & ~PAGE_MASK_LOW);
            start = end = first + bias;
        }
        found = 1;
        uint64_t vaddr = ph[i].vaddr + bias;
        if(vaddr < end || vaddr < USER_SPACE_START || vaddr >= MMAP_BASE || ph[i].memsz > MMAP_BASE - vaddr ||
           vaddr + ph[i].memsz - start > MMAP_MAX_LEN || ph[i].filesz > ph[i].memsz ||
           ph[i].offset > file_size || ph[i].filesz > file_size - ph[i].offset) {
            printk(KERN_INFO "Invalid program segment (link programs at 8 MB or above)\n");
            return -ENOEXEC;
        }
        end = vaddr + ph[i].memsz;
        if(phdr == 0 && eh->phoff >= ph[i].offset &&
           eh->phoff + phsize <= ph[i].offset + ph[i].filesz)
            phdr = ph[i].vaddr + (eh->phoff - ph[i].offset);
    }
    if(!found) {
        printk(KERN_INFO "No loadable segments\n");
        return -ENOEXEC;
    }
    out->start = start & ~PAGE_MASK_LOW;
    out->end = (end + PAGE_MASK_LOW) & ~PAGE_MASK_LOW;
    out->entry = eh->entry + bias;
    out->bias = bias;
    if(out->entry < out->start || out->entry >= out->end) {
        printk(KERN_INFO "Invalid entry point\n");
        return -ENOEXEC;
    }
    // PT_PHDR must point into the image, else the copy on the stack is used
    out->phdr = phdr ? phdr + bias : 0;
    if(out->phdr < out->start || out->phdr > out->end || phsize > out->end - out->phdr)
        out->phdr = 0;

    memobj_t *o = memobj_new(out->end - out->start, 0);
    if(o == NULL)
        return -ENOMEM;
    int r = 0;
    uint64_t used = 0;
    for(int i = 0; i < n && r == 0; i++) {
        if(ph[i].type != ELF_PT_LOAD || ph[i].memsz == 0)
            continue;
        uint64_t off = ph[i].vaddr + bias - out->start;
        r = fill_segment(o, off, &ph[i], image, file_size, key, used);
        used = (off + ph[i].memsz + PAGE_MASK_LOW) & ~PAGE_MASK_LOW;
    }
    // An area for the pages of each; the rights of a page two segments share are
    // those of the later one
    uint64_t area = 0, area_end = 0;
    int prot = 0;
    for(int i = 0; i <= n && r == 0; i++) {
        if(i < n && (ph[i].type != ELF_PT_LOAD || ph[i].memsz == 0))
            continue;
        uint64_t at = i < n ? (ph[i].vaddr + bias) & ~PAGE_MASK_LOW : area_end;
        if(at < area_end)
            area_end = at;
        if(area < area_end)
            r = mmap_add(as, area, area_end, prot, VMA_IMAGE, o, area - out->start);
        if(i == n)
            break;
        area = at;
        area_end = (ph[i].vaddr + bias + ph[i].memsz + PAGE_MASK_LOW) & ~PAGE_MASK_LOW;
        prot = PROT_READ | ((ph[i].flags & ELF_PF_W) ? PROT_WRITE : 0) | ((ph[i].flags & ELF_PF_X) ? PROT_EXEC : 0);
    }
    memobj_put(o);
    return r;
}

/**
 * The interpreter (PT_INTERP) of a dynamically linked program: its path in
 * the file (checked by elf_validate), NULL for a static program
 */
static const char *elf_interp(uint8_t *image) {
    elf_header_t *eh = (elf_header_t *) image;
    program_header_t *ph = (program_header_t *) (image + eh->phoff);
    for(uint32_t i = 0; i < eh->phnum; i++)
        if(ph[i].type == ELF_PT_INTERP)
            return (const char *) (image + ph[i].offset);
    return NULL;
}

/*
 * The interpreter's file, read once and kept: every dynamic program starts it
 * (musl's libc.so, ~750 KB) and reading it again for each exec costs most of the
 * start. The copy is used while the file's path,
 * mount, inode, size and FAT date/time stay the same (FAT keeps the time in 2 s
 * steps: a file of the same size replaced within 2 s is not seen).
 * One entry; an exec still loading an old copy holds a reference to it
 */
typedef struct {
    char path[VFS_PATH_LEN];
    vfs_stat_t st;
    uint8_t *buf;
    uint64_t size;
    pc_key_t key;               // its pages in the page cache
    int refs;                   // the cache's own + one per user, under interp_lock
} elf_interp_t;

static mutex_t interp_lock = MUTEX_INIT;
static elf_interp_t *interp_cache;

static void interp_unref(elf_interp_t *e) {
    if(e && --e->refs == 0) {
        free_elf_file(e->buf, e->size);
        kfree(e);
    }
}

static void elf_interp_put(elf_interp_t *e) {
    if(e == NULL)
        return;
    mutex_lock(&interp_lock);
    interp_unref(e);
    mutex_unlock(&interp_lock);
}

static int same_file(vfs_stat_t *a, vfs_stat_t *b) {
    return a->dev == b->dev && a->ino == b->ino && a->size == b->size &&
           a->date == b->date && a->time == b->time;
}

/**
 * Where the interpreter is: its absolute path ("/system/libs/ld-musl-x86_64.so.1"), or when
 * the program runs from another disk than the root ("/mnt/sdb/apps/x") and the
 * root has no such file, the same path on the program's disk ("/mnt/sdb").
 * 0 and the path in out, or -ENOENT
 */
static int find_interp(const char *interp, const char *path, char *out, vfs_stat_t *st) {
    strcpy(out, interp);
    if(vfs_stat(out, st) == 0 && st->type == FS_FILE)
        return 0;
    if(path && strncmp(path, "/mnt/", 5) == 0) {
        uint64_t n = 5;
        while(path[n] && path[n] != '/')
            n++;
        if(n + strlen(interp) < VFS_PATH_LEN) {
            memcpy(out, path, n);
            strcpy(out + n, interp);
            if(vfs_stat(out, st) == 0 && st->type == FS_FILE)
                return 0;
        }
    }
    printk(KERN_INFO "%s: interpreter %s not found\n", path ? path : "", interp);
    return -ENOENT;
}

/**
 * The interpreter of the program image (path: its file name), checked: an
 * ET_DYN without an interpreter of its own. *out = NULL for a static program.
 * Give it back with elf_interp_put. 0, or -errno (ENOENT, ELIBBAD, ENOMEM)
 */
static int elf_interp_get(uint8_t *image, const char *path, elf_interp_t **out) {
    *out = NULL;
    const char *interp = elf_interp(image);
    if(interp == NULL)
        return 0;
    char real[VFS_PATH_LEN];
    vfs_stat_t st;
    int err = find_interp(interp, path, real, &st);
    if(err < 0)
        return err;
    mutex_lock(&interp_lock);
    elf_interp_t *e = interp_cache;
    if(e && strcmp(e->path, real) == 0 && same_file(&e->st, &st)) {
        e->refs++;
        mutex_unlock(&interp_lock);
        *out = e;
        return 0;
    }
    err = -ENOMEM;
    e = kmalloc(sizeof(*e));
    if(e == NULL)
        goto fail;
    memset(e, 0, sizeof(*e));
    e->buf = load_elf_file(real, &e->size, &e->key);
    if(e->buf == NULL) {
        kfree(e);
        err = -ENOENT;
        goto fail;
    }
    elf_header_t *ieh = (elf_header_t *) e->buf;
    if(!elf_validate(e->buf, e->size) || ieh->type != ELF_ET_DYN || elf_interp(e->buf)) {
        printk(KERN_INFO "%s: bad interpreter %s\n", path ? path : "", real);
        free_elf_file(e->buf, e->size);
        kfree(e);
        err = -ELIBBAD;
        goto fail;
    }
    strcpy(e->path, real);
    e->st = st;
    e->refs = 2;            // the cache and the caller
    interp_unref(interp_cache);
    interp_cache = e;
    mutex_unlock(&interp_lock);
    *out = e;
    return 0;
fail:
    mutex_unlock(&interp_lock);
    return err;
}

/**
 * Loads a program (image: its file, checked by elf_validate; key: from
 * load_elf_file; path: its name) into the address space as, that no process
 * has yet, and fills its mem: image range, entry point
 * (AT_ENTRY), the program headers inside the image (AT_PHDR), load bias,
 * interpreter base (AT_BASE). ET_EXEC is loaded at its own addresses; an ET_DYN
 * (PIE, static-pie) is moved so that its lowest segment starts at USER_SPACE_START.
 * A dynamically linked program (PT_INTERP) also gets its interpreter, the dynamic
 * linker (musl's libc.so), right after its image, and starts there: the
 * linker maps the libraries with mmap, relocates and jumps to AT_ENTRY.
 * *start: where the thread starts. 0, or -errno (ENOENT, ELIBBAD: the interpreter)
 */
int elf_load(uint8_t *image, uint64_t file_size, pc_key_t *key, const char *path, aspace_t *as,
             uintptr_t *start) {
    proc_image_t *img = &as->mem;
    elf_interp_t *interp;
    int r = elf_interp_get(image, path, &interp);
    if(r < 0)
        return r;
    elf_map_t prog, ld;
    r = load_segments(image, file_size, key, USER_SPACE_START, as, &prog);
    if(r < 0)
        goto out;
    img->entry = prog.entry;
    img->phdr = prog.phdr;
    img->load_bias = prog.bias;
    img->interp_base = 0;
    img->image_base = prog.start;
    img->image_size = prog.end - prog.start;
    *start = prog.entry;
    if(interp == NULL)
        return 0;

    // After the program, one unmapped page between them, aligned like its segments
    elf_header_t *ieh = (elf_header_t *) interp->buf;
    uint64_t align = PAGE_SIZE;
    program_header_t *ph = (program_header_t *) (interp->buf + ieh->phoff);
    for(uint32_t i = 0; i < ieh->phnum; i++)
        if(ph[i].type == ELF_PT_LOAD && ph[i].align > align && ph[i].align <= INTERP_MAX_ALIGN &&
           !(ph[i].align & (ph[i].align - 1)))
            align = ph[i].align;
    uint64_t base = (prog.end + PAGE_SIZE + align - 1) & ~(align - 1);
    r = load_segments(interp->buf, interp->size, &interp->key, base, as, &ld);
    if(r == -ENOEXEC)
        r = -ELIBBAD;
    if(r == 0) {
        img->interp_base = ld.start;
        img->image_size = ld.end - prog.start;
        *start = ld.entry;
    }
out:
    elf_interp_put(interp);
    return r;
}
