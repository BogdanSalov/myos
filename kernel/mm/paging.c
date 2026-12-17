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


#include <shared/string.h>
#include <mm/memory.h>

/*
 * Page tables (PML4, PDPT, PD, PT) are ordinary 4KB blocks from the physical
 * memory manager, used through the direct map.
 */

/**
 * Allocates a zeroed page table, returns its direct map address
 */
void *page_table_malloc() {
    void *phys = pmm_malloc();
    if(phys == NULL)
        return NULL;
    void *table = PHYS_TO_VIRT(phys);
    memset(table, 0, PAGE_SIZE);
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
