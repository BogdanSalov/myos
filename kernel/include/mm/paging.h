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


#ifndef PAGING_H
#define PAGING_H

#include <mm/mm.h>
#include <types.h>

#define PAGE_SIZE           4096
#define PAGE_PRESENT        0x1
#define PAGE_RW             0x2
#define PAGE_USER           0x4
#define PAGE_PWT            0x8     // with the PAT set by vmm_init: write combining
#define PAGE_PCD            0x10    // (PWT + PCD: uncached)
#define PAGE_ACCESSED       0x20
#define PAGE_HUGE           0x80    // 2MB page (in a page directory entry)
#define PAGE_DIRTY          0x40    // written since mapped (or since the last msync)
#define PAGE_COW            0x200   // available bit: read only until written (fork)
#define PAGE_DEVICE         0x400   // available bit: device memory (mmap of /dev/fb): never
                                    // freed or counted, fork maps the same page
#define PAGE_SHARED         0x800   // available bit: MAP_SHARED memory: fork maps the
                                    // same page writable (one more reference, no copy)
#define PAGE_NX             (1ULL << 63) // no instruction fetch when EFER.NXE is enabled
#define PAGE_FRAME_MASK     0x000FFFFFFFFFF000ULL

// A page_dir_t * is a PML4 (512 64 bit entries), reached through the direct map
typedef uint64_t page_dir_t;
#define PAGEDIR_SIZE        512

void vmm_init();
void change_page_directory(page_dir_t *p);
page_dir_t *get_page_directory();
page_dir_t *get_kern_directory();
int vmm_map(page_dir_t *pdir, vmm_addr_t virt, uint64_t flags);
int vmm_map_phys(page_dir_t *pdir, vmm_addr_t virt, mm_addr_t phys, uint64_t flags);
void *get_phys_addr(page_dir_t *pdir, vmm_addr_t virt);
uint64_t vmm_nx_flag();             // PAGE_NX when the CPU supports NX, otherwise 0
int vmm_smap_active();              // true only after CR4.SMAP is enabled
int vmm_user_ok(page_dir_t *pdir, vmm_addr_t addr, size_t len, int write);
size_t vmm_user_str_ok(page_dir_t *pdir, char *str, size_t max);
void *vmm_map_mmio(mm_addr_t phys, uint64_t size, int write_combining);
page_dir_t *create_address_space();
void delete_address_space(page_dir_t *pdir);
void vmm_unmap(page_dir_t *pdir, vmm_addr_t virt);
void vmm_unmap_phys(page_dir_t *pdir, vmm_addr_t virt);
page_dir_t *vmm_fork_address_space(page_dir_t *parent);
int vmm_cow_fault(page_dir_t *pdir, vmm_addr_t virt);
// Mappings (kernel/mm/mmap.c)
uint64_t *vmm_pte(page_dir_t *pdir, vmm_addr_t virt);      // NULL if no page table
void vmm_unmap_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end);
int vmm_take_empty_tables(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end, void **out, int max);
void vmm_protect_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end, int prot);
uint64_t vmm_cache_flags(int write_combining);             // PWT/PCD bits for device memory
void *page_table_malloc();
void page_table_free(void *addr);

#endif
