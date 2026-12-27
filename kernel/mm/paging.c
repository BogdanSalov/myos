/*
 * Page tables (PML4, PDPT, PD, PT) are ordinary 4KB blocks from the physical
 * memory manager, used through the direct map.
 */

#include <mm/arch_memory.h>
#include <mm/memory.h>

/**
 * Allocates a zeroed page table, returns its direct map address
 */
void *page_table_malloc() {
    void *phys = pmm_malloc();
    if(phys == NULL)
        return NULL;
    void *table = PHYS_TO_VIRT(phys);
    arch_clear_page(table);
    return table;
}

/**
 * Frees a page table (direct map address)
 */
void page_table_free(void *addr) {
    if(addr == NULL)
        return;
    pmm_free((void *) virt_to_phys(addr));
}
