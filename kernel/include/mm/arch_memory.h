#ifndef ARCH_MEMORY_H
#define ARCH_MEMORY_H
#include <mm/paging.h>
int arch_uaccess_copy(void *kernel, void *user, size_t len, int to_user);
int arch_user_page_ok(page_dir_t *pdir, vmm_addr_t virt, int write);
unsigned arch_memory_cpu(void);
void arch_clear_page(void *page);
void arch_copy_page(void *to, const void *from);
void tlb_flush_user(void *pdir, uint64_t start, uint64_t end);
void tlb_flush_kernel(uint64_t addr);
#endif
