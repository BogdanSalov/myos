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


#include <proc/proc.h>
#include <mm/memory.h>
#include <fs/vfs.h>
#include <shared/string.h>
#include <elf.h>
#include <drivers/video.h>
#include <mm/mmap.h>
#include <shared/errno.h>
#include <proc/mutex.h>
#include <mm/kheap.h>
#include <shared/sys/mman.h>
#include <mm/pagecache.h>

// Biggest alignment of the interpreter's segments honored (2 MB: large pages)
#define INTERP_MAX_ALIGN        (2 * 1024 * 1024)

// Executables are read here (kernel area, identity mapped) before being copied
// Biggest executable file (it is read into contiguous physical memory)
#define MAX_PROGRAM_SIZE        (64 * 1024 * 1024)

// User programs live in the lower half, above the kernel area

/**
 * Checks if the file can be executed in this OS
 */
int elf_validate(elf_header_t *eh, uint64_t file_size) {
    if(eh == NULL || file_size < sizeof(elf_header_t))
        return 0;
    
    if(!((eh->magic[0] == 0x7F) && (eh->magic[1] == 'E') && (eh->magic[2] == 'L') && (eh->magic[3] == 'F'))) {
        printk(KERN_INFO "Not an ELF file\n");
        return 0;
    }
    if(eh->arch != ELF_64BIT || eh->instruction_set != ELF_X86_64) {
        printk(KERN_INFO "Not an x86_64 executable (rebuild the program for 64 bit)\n");
        return 0;
    }
    if(eh->machine != ELF_LITTLE_ENDIAN) {
        printk(KERN_INFO "Not a little endian executable\n");
        return 0;
    }
    if(eh->type != ELF_TYPE_EXEC && eh->type != ELF_TYPE_DYN) {
        printk(KERN_INFO "Not an executable\n");
        return 0;
    }
    if(eh->elf_version2 != 1) {
        printk(KERN_INFO "Wrong ELF version\n");
        return 0;
    }
    if(eh->entry_size_prog_header != sizeof(program_header_t) ||
       eh->program_header + (uint64_t) eh->entry_number_prog_header * sizeof(program_header_t) > file_size) {
        printk(KERN_INFO "Invalid program headers\n");
        return 0;
    }
    // A program interpreter (the dynamic linker): one absolute path ending with
    // its 0 inside the file. Static-pie (ET_DYN without PT_INTERP) relocates itself
    program_header_t *ph = (program_header_t *) ((uint8_t *) eh + eh->program_header);
    for(uint32_t i = 0; i < eh->entry_number_prog_header; i++) {
        if(ph[i].p_type != ELF_PT_INTERP)
            continue;
        uint64_t off = ph[i].p_offset, len = ph[i].p_file_size;
        const char *s = (const char *) eh + off;
        if(off >= file_size || len < 2 || len > VFS_PATH_LEN || len > file_size - off ||
           s[0] != '/' || s[len - 1] != 0 || (uint64_t) strlen((char *) s) != len - 1) {
            printk(KERN_INFO "Invalid program interpreter\n");
            return 0;
        }
    }
    return 1;
}

/**
 * Reads the executable into a buffer of contiguous physical memory (used through
 * the direct map). Returns the buffer and sets *size, NULL on error; *key (if
 * not NULL) gets the file's page cache entry, taken before the read (no
 * mnt: not cached). Free the buffer with free_elf_file.
 */
uint8_t *load_elf_file(char *name, uint64_t *size, pc_key_t *key) {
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

/*
 * Pages of a file from the page cache, by page of the file (0: none), taken
 * before the address space is filled (elf_pages_get may sleep, the loader
 * does not): the pages of its segments that are never written
 */
typedef struct {
    uint64_t n;
    uint64_t *phys;
} elf_pages_t;

#define PF_X    1
#define PF_W    2

static void elf_pages_put(elf_pages_t *pg) {
    if(pg->phys == NULL)
        return;
    for(uint64_t i = 0; i < pg->n; i++)
        if(pg->phys[i])
            pmm_free((void *) pg->phys[i]);
    kfree(pg->phys);
    pg->phys = NULL;
    pg->n = 0;
}

static void elf_pages_get(uint8_t *image, uint64_t file_size, pc_key_t *key, elf_pages_t *pg) {
    pg->n = 0;
    pg->phys = NULL;
    if(key == NULL || key->mnt == NULL)
        return;
    uint64_t n = (file_size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t *phys = kmalloc(n * sizeof(uint64_t));
    if(phys == NULL)
        return;
    memset(phys, 0, n * sizeof(uint64_t));
    pg->n = n;
    pg->phys = phys;
    elf_header_t *eh = (elf_header_t *) image;
    program_header_t *ph = (program_header_t *) (image + eh->program_header);
    for(uint32_t i = 0; i < eh->entry_number_prog_header; i++) {
        uint64_t off = ph[i].p_offset, len = ph[i].p_file_size;
        if(ph[i].p_type != ELF_PT_LOAD || (ph[i].p_flags & PF_W) || len == 0 ||
           off >= file_size || len > file_size - off ||
           ((ph[i].p_vaddr ^ off) & (PAGE_SIZE - 1)))
            continue;
        for(uint64_t idx = off / PAGE_SIZE; idx < n && idx * PAGE_SIZE < off + len; idx++)
            if(phys[idx] == 0 && pagecache_get_buf(key, idx, image, file_size, &phys[idx]) < 0)
                phys[idx] = 0;
    }
}

/*
 * The page at page (part of segment ph, at vaddr) mapped read only from the page
 * cache if it holds only bytes of the file: no bss in it. 1 if mapped
 */
static int share_page(page_dir_t *pdir, program_header_t *ph, uint64_t vaddr, uint64_t page, elf_pages_t *pg) {
    if(pg == NULL || pg->phys == NULL || (ph->p_flags & PF_W) || ((vaddr ^ ph->p_offset) & (PAGE_SIZE - 1)))
        return 0;
    uint64_t end = vaddr + ph->p_mem_size;
    uint64_t page_end = page + PAGE_SIZE < end ? page + PAGE_SIZE : end;
    if(vaddr + ph->p_file_size < page_end)
        return 0;
    uint64_t idx = ((ph->p_offset & ~(uint64_t) (PAGE_SIZE - 1)) + (page - (vaddr & ~(uint64_t) (PAGE_SIZE - 1)))) / PAGE_SIZE;
    if(idx >= pg->n || pg->phys[idx] == 0 || !pmm_ref((void *) pg->phys[idx]))
        return 0;
    if(!vmm_map_phys(pdir, page, pg->phys[idx], PAGE_PRESENT | PAGE_USER | vmm_nx_flag())) {
        pmm_free((void *) pg->phys[idx]);
        return 0;
    }
    return 1;
}

/*
 * A page already mapped by an earlier segment that this one writes: writable
 * and its own (a page from the cache is copied). 0 if out of memory
 */
static int own_page(page_dir_t *pdir, uint64_t page) {
    uint64_t *pte = vmm_pte(pdir, page);
    if(pte == NULL || !(*pte & PAGE_PRESENT))
        return 0;
    uint64_t frame = *pte & PAGE_FRAME_MASK;
    if(pmm_shared((void *) frame)) {
        void *copy = pmm_malloc();
        if(copy == NULL)
            return 0;
        memcpy(PHYS_TO_VIRT(copy), PHYS_TO_VIRT(frame), PAGE_SIZE);
        *pte = (uint64_t) copy | (*pte & ~PAGE_FRAME_MASK);
        pmm_free((void *) frame);
    }
    *pte |= PAGE_RW;
    flush_tlb(page);        // pdir is the active one, no other CPU uses it yet
    return 1;
}

/**
 * Maps the loadable segments of image into pdir (the active address space):
 * pages of read-only segments from the page cache when pg has them, the rest
 * copied. ET_EXEC goes to its own addresses; ET_DYN is moved so that its lowest
 * segment starts at base (page aligned). Every segment must be in
 * [USER_SPACE_START, MMAP_BASE)
 */
static int map_segments(page_dir_t *pdir, uint8_t *image, uint64_t file_size, uint64_t base, elf_pages_t *pg,
                        elf_map_t *out) {
    elf_header_t *eh = (elf_header_t *) image;
    program_header_t *ph = (program_header_t *) (image + eh->program_header);
    uint64_t phsize = (uint64_t) eh->entry_number_prog_header * sizeof(program_header_t);
    
    uint64_t bias = 0;
    if(eh->type == ELF_TYPE_DYN) {
        uint64_t low = (uint64_t) -1;
        for(uint32_t i = 0; i < eh->entry_number_prog_header; i++)
            if(ph[i].p_type == ELF_PT_LOAD && ph[i].p_mem_size && ph[i].p_vaddr < low)
                low = ph[i].p_vaddr;
        if(low == (uint64_t) -1 || low >= MMAP_BASE) {
            printk(KERN_INFO "No loadable segments\n");
            return 0;
        }
        bias = base - (low & ~(uint64_t) (PAGE_SIZE - 1));
    }
    
    uint64_t image_start = (uint64_t) -1;
    uint64_t image_end = 0;
    uint64_t phdr = 0;
    
    for(uint32_t i = 0; i < eh->entry_number_prog_header; i++) {
        // The headers themselves: PT_PHDR, or the part of a loaded segment that holds them
        if(ph[i].p_type == ELF_PT_PHDR)
            phdr = ph[i].p_vaddr + bias;
        if(ph[i].p_type != ELF_PT_LOAD || ph[i].p_mem_size == 0)
            continue;
        
        uint64_t vaddr = ph[i].p_vaddr + bias;
        uint64_t end = vaddr + ph[i].p_mem_size;
        if(vaddr < USER_SPACE_START || end > MMAP_BASE || end < vaddr ||
           ph[i].p_file_size > ph[i].p_mem_size ||
           ph[i].p_offset + ph[i].p_file_size > file_size) {
            printk(KERN_INFO "Invalid program segment (link programs at 8 MB or above)\n");
            return 0;
        }
        if(phdr == 0 && eh->program_header >= ph[i].p_offset &&
           eh->program_header + phsize <= ph[i].p_offset + ph[i].p_file_size)
            phdr = vaddr + (eh->program_header - ph[i].p_offset);
        
        uint64_t first_page = vaddr & ~(uint64_t) (PAGE_SIZE - 1);
        uint64_t last_page = (end + PAGE_SIZE - 1) & ~(uint64_t) (PAGE_SIZE - 1);
        
        // Map the pages (segments can share a page) and copy what is not
        // shared; the bss is cleared (pages from vmm_map are already zeroed)
        for(uint64_t page = first_page; page < last_page; page += PAGE_SIZE) {
            if(get_phys_addr(pdir, page) == NULL) {
                if(share_page(pdir, &ph[i], vaddr, page, pg))
                    continue;
                if(!vmm_map(pdir, page, PAGE_PRESENT | PAGE_RW | PAGE_USER)) {
                    printk(KERN_INFO "Error mapping memory\n");
                    return 0;
                }
            } else if(!own_page(pdir, page)) {
                printk(KERN_INFO "Error mapping memory\n");
                return 0;
            }
            uint64_t lo = page > vaddr ? page : vaddr;
            uint64_t hi = page + PAGE_SIZE < end ? page + PAGE_SIZE : end;
            uint64_t file_end = vaddr + ph[i].p_file_size;
            uint64_t copy_end = hi < file_end ? hi : file_end;
            if(lo < copy_end)
                memcpy((void *) lo, image + ph[i].p_offset + (lo - vaddr), copy_end - lo);
            if(copy_end < hi)
                memset((void *) (lo > copy_end ? lo : copy_end), 0, hi - (lo > copy_end ? lo : copy_end));
        }

        // ELF PF_X/PF_W become page permissions only after the loader has copied
        // the segment. All newly allocated user pages start non-executable.
        int prot = PROT_READ;
        if(ph[i].p_flags & PF_W)
            prot |= PROT_WRITE;
        if(ph[i].p_flags & PF_X)
            prot |= PROT_EXEC;
        vmm_protect_range(pdir, first_page, last_page, prot);
        
        if(first_page < image_start)
            image_start = first_page;
        if(last_page > image_end)
            image_end = last_page;
    }
    
    if(image_end == 0) {
        printk(KERN_INFO "No loadable segments\n");
        return 0;
    }
    uint64_t entry = eh->entry + bias;
    if(entry < image_start || entry >= image_end) {
        printk(KERN_INFO "Invalid entry point\n");
        return 0;
    }
    // PT_PHDR must point into the image, else the copy on the stack is used
    if(phdr && (phdr < image_start || phdr + phsize > image_end))
        phdr = 0;
    out->start = image_start;
    out->end = image_end;
    out->entry = entry;
    out->phdr = phdr;
    out->bias = bias;
    return 1;
}

/**
 * The interpreter (PT_INTERP) of a dynamically linked program: its path in
 * the file (checked by elf_validate), NULL for a static program
 */
static const char *elf_interp(uint8_t *image) {
    elf_header_t *eh = (elf_header_t *) image;
    program_header_t *ph = (program_header_t *) (image + eh->program_header);
    for(uint32_t i = 0; i < eh->entry_number_prog_header; i++)
        if(ph[i].p_type == ELF_PT_INTERP)
            return (const char *) (image + ph[i].p_offset);
    return NULL;
}

/*
 * The interpreter's file, read once and kept: every dynamic program starts it
 * (musl's libc.so, ~750 KB) and reading it again for each exec costs most of the
 * start (0.6 s on an IDE disk in QEMU). The copy is used while the file's path,
 * mount, inode, size and FAT date/time stay the same (FAT keeps the time in 2 s
 * steps: a file of the same size replaced within 2 s is not seen).
 * One entry; an exec still mapping an old copy holds a reference to it
 */
struct elf_interp {
    char path[VFS_PATH_LEN];
    vfs_stat_t st;
    uint8_t *buf;
    uint64_t size;
    pc_key_t key;               // its pages in the page cache
    int refs;                   // the cache's own + one per user, under interp_lock
};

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
 * root has no such file, the same path on the program's disk (the part before
 * "/apps/", like init's PATH). 0 and the path in out, or -ENOENT
 */
static int find_interp(const char *interp, const char *path, char *out, vfs_stat_t *st) {
    strcpy(out, (char *) interp);
    if(vfs_stat(out, st) == 0 && st->type == FS_FILE)
        return 0;
    const char *apps = NULL;
    for(const char *c = path; c && *c && apps == NULL; c++)
        if(strncmp((char *) c, "/apps/", 6) == 0)
            apps = c;
    if(apps && apps != path) {
        uint64_t n = apps - path;
        if(n + strlen((char *) interp) < VFS_PATH_LEN) {
            memcpy(out, path, n);
            strcpy(out + n, (char *) interp);
            if(vfs_stat(out, st) == 0 && st->type == FS_FILE)
                return 0;
        }
    }
    printk(KERN_INFO "%s: interpreter %s not found\n", path ? path : "", interp);
    return -ENOENT;
}

/**
 * The interpreter of the program image (path: its file name), checked: an
 * ET_DYN without an interpreter of its own. Call before the new address space
 * is filled (it reads a file: may sleep). *out = NULL for a static program.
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
    if(!elf_validate(ieh, e->size) || ieh->type != ELF_TYPE_DYN || elf_interp(e->buf)) {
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

// What the loader needs ready before it runs (it must not sleep)
struct elf_prep {
    elf_interp_t *interp;
    elf_pages_t pages;          // of the program
    elf_pages_t ipages;         // of the interpreter
};

int elf_prepare(uint8_t *image, uint64_t file_size, pc_key_t *key, const char *path, elf_prep_t **out) {
    *out = NULL;
    elf_prep_t *p = kmalloc(sizeof(*p));
    if(p == NULL)
        return -ENOMEM;
    memset(p, 0, sizeof(*p));
    int err = elf_interp_get(image, path, &p->interp);
    if(err < 0) {
        kfree(p);
        return err;
    }
    elf_pages_get(image, file_size, key, &p->pages);
    if(p->interp)
        elf_pages_get(p->interp->buf, p->interp->size, &p->interp->key, &p->ipages);
    *out = p;
    return 0;
}

void elf_prepare_put(elf_prep_t *p) {
    if(p == NULL)
        return;
    elf_pages_put(&p->pages);
    elf_pages_put(&p->ipages);
    elf_interp_put(p->interp);
    kfree(p);
}

/**
 * Loads a program into the process address space pdir (it must be the active
 * one) and fills img: image range, entry point (AT_ENTRY), the program headers
 * inside the image (AT_PHDR), load bias, interpreter base (AT_BASE). ET_EXEC
 * is loaded at its own addresses; an ET_DYN (PIE, static-pie) is moved so that
 * its lowest segment starts at USER_SPACE_START.
 * A dynamically linked program (PT_INTERP) also gets its interpreter (from
 * elf_prepare), the dynamic linker (musl's libc.so), right after
 * its image, and the thread starts there: the linker maps the libraries with
 * mmap, relocates and jumps to AT_ENTRY. image/file_size: the program's file
 * (validated). Read-only segments map the page cache's pages that elf_prepare
 * took. Nothing here sleeps. Sets thread->eip. 0, or -errno
 */
int load_elf_relocate(thread_t *thread, struct proc_image *img, page_dir_t *pdir, uint8_t *image,
                      uint64_t file_size, elf_prep_t *prep) {
    elf_interp_t *interp = prep->interp;
    elf_map_t prog;
    if(!map_segments(pdir, image, file_size, USER_SPACE_START, &prep->pages, &prog))
        return -ENOEXEC;
    img->entry = prog.entry;
    img->phdr = prog.phdr;
    img->load_bias = prog.bias;
    img->interp_base = 0;
    img->image_base = prog.start;
    img->image_size = prog.end - prog.start;
    thread->eip = prog.entry;
    if(interp == NULL)
        return 0;

    // After the program, one unmapped page between them, aligned like its segments
    uint8_t *iimage = interp->buf;
    elf_header_t *ieh = (elf_header_t *) iimage;
    uint64_t align = PAGE_SIZE;
    program_header_t *ph = (program_header_t *) (iimage + ieh->program_header);
    for(uint32_t i = 0; i < ieh->entry_number_prog_header; i++)
        if(ph[i].p_type == ELF_PT_LOAD && ph[i].align > align && ph[i].align <= INTERP_MAX_ALIGN &&
           !(ph[i].align & (ph[i].align - 1)))
            align = ph[i].align;
    uint64_t base = (prog.end + PAGE_SIZE + align - 1) & ~(align - 1);
    elf_map_t ld;
    if(!map_segments(pdir, iimage, interp->size, base, &prep->ipages, &ld))
        return -ELIBBAD;
    img->interp_base = ld.start;
    img->image_size = ld.end - prog.start;
    thread->eip = ld.entry;
    return 0;
}
