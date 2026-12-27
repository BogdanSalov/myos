/*
 * What kernel/mm needs from the CPU (kernel/include/mm/arch_memory.h)
 */

#include <mm/arch_memory.h>
#include <arch/x86_64/percpu.h>
#include <shared/string.h>

unsigned arch_memory_cpu(void) {
    return this_cpu_read(id);
}

void arch_clear_page(void *page) {
    memset(page, 0, PAGE_SIZE);
}

void arch_copy_page(void *to, const void *from) {
    memcpy(to, from, PAGE_SIZE);
}
