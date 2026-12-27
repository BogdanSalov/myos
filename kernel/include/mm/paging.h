/*
 * Virtual memory: page tables and mappings (kernel/arch/x86_64/vmm.c)
 */

#ifndef PAGING_H
#define PAGING_H

#include <mm/mm.h>
#include <types.h>

void vmm_init();
void vmm_switch(page_dir_t *pml4);  // this CPU goes over to these page tables
page_dir_t *vmm_current();          // those this CPU uses
page_dir_t *vmm_kernel();           // those of the kernel processes
// 0: no memory
int vmm_map(page_dir_t *pdir, vmm_addr_t virt, uint64_t flags);
int vmm_map_phys(page_dir_t *pdir, vmm_addr_t virt, mm_addr_t phys, uint64_t flags);
uint64_t vmm_nx_flag();             // PAGE_NX when the CPU supports NX, otherwise 0
int vmm_smap_active();              // true only after CR4.SMAP is enabled
int vmm_user_ok(page_dir_t *pdir, vmm_addr_t addr, size_t len, int write);
void *vmm_map_mmio(mm_addr_t phys, uint64_t size, int write_combining);
page_dir_t *vmm_tables_new();       // of a program
void vmm_tables_free(page_dir_t *pml4);
void vmm_unmap(page_dir_t *pdir, vmm_addr_t virt);
void vmm_unmap_phys(page_dir_t *pdir, vmm_addr_t virt);
// Mappings (kernel/mm/mmap.c)
uint64_t *vmm_pte(page_dir_t *pdir, vmm_addr_t virt);      // NULL if no page table
void vmm_unmap_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end);
int vmm_take_empty_tables(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end, void **out, int max);
void vmm_protect_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end, int prot);
// Pages of memory objects (kernel/mm/memobj.c), with mmap_lock held: one leaves the page
// tables, a range becomes read only; no CPU uses the old entries after that
void vmm_unmap_object_page(page_dir_t *pdir, vmm_addr_t virt);
void vmm_protect_object_range(page_dir_t *pdir, vmm_addr_t start, vmm_addr_t end);
uint64_t vmm_cache_flags(int write_combining);             // PWT/PCD bits for device memory
void *page_table_malloc();
void page_table_free(void *addr);

#endif
