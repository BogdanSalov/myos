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
#include <lib/string.h>
#include <elf.h>
#include <drivers/video.h>
#include <mm/mmap.h>
#include <lib/errno.h>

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
 * the direct map). Returns the buffer and sets *size, NULL on error.
 * Free the buffer with free_elf_file.
 */
uint8_t *load_elf_file(char *name, uint64_t *size) {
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

/**
 * Copies the loadable segments of image into pdir (the active address space).
 * ET_EXEC goes to its own addresses; ET_DYN is moved so that its lowest segment
 * starts at base (page aligned). Every segment must be in [USER_SPACE_START, MMAP_BASE)
 */
static int map_segments(page_dir_t *pdir, uint8_t *image, uint64_t file_size, uint64_t base, elf_map_t *out) {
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
        
        // Map the pages (segments can share a page)
        for(uint64_t page = first_page; page < last_page; page += PAGE_SIZE) {
            if(get_phys_addr(pdir, page) == NULL) {
                if(!vmm_map(pdir, page, PAGE_PRESENT | PAGE_RW | PAGE_USER)) {
                    printk(KERN_INFO "Error mapping memory\n");
                    return 0;
                }
            }
        }
        
        // Copy the segment and clear the bss (pages from vmm_map are already zeroed)
        memcpy((void *) vaddr, (void *) (image + ph[i].p_offset), ph[i].p_file_size);
        memset((void *) (vaddr + ph[i].p_file_size), 0, ph[i].p_mem_size - ph[i].p_file_size);
        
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

/**
 * Reads the interpreter. Its path is absolute ("/system/lib/ld-myos.so"); when
 * the program runs from another disk than the root ("/mnt/sdb/apps/x") and the
 * root has no such file, the same path on the program's disk (the part before
 * "/apps/", like init's PATH)
 */
static uint8_t *load_interp(const char *interp, const char *path, uint64_t *size) {
    if(vfs_type((char *) interp) == FS_FILE)
        return load_elf_file((char *) interp, size);
    const char *apps = NULL;
    for(const char *c = path; c && *c && apps == NULL; c++)
        if(strncmp((char *) c, "/apps/", 6) == 0)
            apps = c;
    if(apps && apps != path) {
        char alt[VFS_PATH_LEN];
        uint64_t n = apps - path;
        if(n + strlen(interp) < sizeof(alt)) {
            memcpy(alt, path, n);
            strcpy(alt + n, interp);
            if(vfs_type(alt) == FS_FILE)
                return load_elf_file(alt, size);
        }
    }
    printk(KERN_INFO "%s: interpreter %s not found\n", path ? path : "", interp);
    return NULL;
}

/**
 * Loads a program into the process address space pdir (it must be the active
 * one) and fills img: image range, entry point (AT_ENTRY), the program headers
 * inside the image (AT_PHDR), load bias, interpreter base (AT_BASE). ET_EXEC
 * is loaded at its own addresses; an ET_DYN (PIE, static-pie) is moved so that
 * its lowest segment starts at USER_SPACE_START.
 * A dynamically linked program (PT_INTERP) also gets its interpreter, the
 * dynamic linker (ld-myos.so = musl's libc.so), right after its image, and the
 * thread starts there: the linker maps the libraries with mmap, relocates and
 * jumps to AT_ENTRY. image/file_size: the program's file (validated), path: its name.
 * Sets thread->eip. 0, or -errno
 */
int load_elf_relocate(thread_t *thread, struct proc_image *img, page_dir_t *pdir, uint8_t *image,
                      uint64_t file_size, const char *path) {
    elf_map_t prog;
    if(!map_segments(pdir, image, file_size, USER_SPACE_START, &prog))
        return -ENOEXEC;
    img->entry = prog.entry;
    img->phdr = prog.phdr;
    img->load_bias = prog.bias;
    img->interp_base = 0;
    img->image_base = prog.start;
    img->image_size = prog.end - prog.start;
    thread->eip = prog.entry;
    
    const char *interp = elf_interp(image);
    if(interp == NULL)
        return 0;
    uint64_t isize = 0;
    uint8_t *iimage = load_interp(interp, path, &isize);
    if(iimage == NULL)
        return -ENOENT;
    int err = -ELIBBAD;
    elf_header_t *ieh = (elf_header_t *) iimage;
    if(!elf_validate(ieh, isize) || ieh->type != ELF_TYPE_DYN || elf_interp(iimage)) {
        printk(KERN_INFO "%s: bad interpreter %s\n", path ? path : "", interp);
        goto out;
    }
    // After the program, one unmapped page between them, aligned like its segments
    uint64_t align = PAGE_SIZE;
    program_header_t *ph = (program_header_t *) (iimage + ieh->program_header);
    for(uint32_t i = 0; i < ieh->entry_number_prog_header; i++)
        if(ph[i].p_type == ELF_PT_LOAD && ph[i].align > align && ph[i].align <= INTERP_MAX_ALIGN &&
           !(ph[i].align & (ph[i].align - 1)))
            align = ph[i].align;
    uint64_t base = (prog.end + PAGE_SIZE + align - 1) & ~(align - 1);
    elf_map_t ld;
    if(!map_segments(pdir, iimage, isize, base, &ld))
        goto out;
    img->interp_base = ld.start;
    img->image_size = ld.end - prog.start;
    thread->eip = ld.entry;
    err = 0;
out:
    free_elf_file(iimage, isize);
    return err;
}
