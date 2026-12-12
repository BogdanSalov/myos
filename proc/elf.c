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
    if(eh->type != ELF_TYPE_EXEC) {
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

/**
 * Copies the loadable segments to their addresses in the process address space
 * The process address space (pdir) must be the active one
 */
int load_elf_relocate(thread_t *thread, struct proc_image *img, page_dir_t *pdir, uint8_t *image, uint64_t file_size) {
    elf_header_t *eh = (elf_header_t *) image;
    program_header_t *ph = (program_header_t *) (image + eh->program_header);
    
    uint64_t image_start = (uint64_t) -1;
    uint64_t image_end = 0;
    
    for(uint32_t i = 0; i < eh->entry_number_prog_header; i++) {
        if(ph[i].p_type != ELF_PT_LOAD || ph[i].p_mem_size == 0)
            continue;
        
        uint64_t vaddr = ph[i].p_vaddr;
        uint64_t end = vaddr + ph[i].p_mem_size;
        if(vaddr < USER_SPACE_START || end > USER_SPACE_END || end < vaddr ||
           ph[i].p_file_size > ph[i].p_mem_size ||
           ph[i].p_offset + ph[i].p_file_size > file_size) {
            printk(KERN_INFO "Invalid program segment\n");
            return 0;
        }
        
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
    if(eh->entry < image_start || eh->entry >= image_end) {
        printk(KERN_INFO "Invalid entry point\n");
        return 0;
    }
    
    thread->eip = eh->entry;
    img->image_base = image_start;
    img->image_size = image_end - image_start;
    return 1;
}
