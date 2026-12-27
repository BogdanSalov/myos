# Memory

Design notes: MEMORY.md, HEAP.md (Ukrainian). Host tests: `make test T="host-mm host-heap"`; inside: `memtest`, `objtest:vmo`.

| File | What |
|---|---|
| `mm.c`, `frame_map.c` | physical blocks: bitmap + index of free words, per-CPU stocks, a reference count per block (copy-on-write) |
| `paging.c`, `vmm.c`, `../arch/x86_64/{vmm,memory,uaccess}.c` | page tables, checks and copies of user memory |
| `memobj.c` | `memobj_t`: pages by index, the memory under every VMO and every area but device memory |
| `aspace.c` | `aspace_t`: the memory of a program as a kernel object |
| `mmap.c`, `vma_index.c` | the areas in it, page faults, brk, fork, mprotect, msync |
| `pagecache.c`, `page_index.c` | the contents of files on disks (FAT, ext4), for `read` and for the processes that map them |
| `kheap.c`, `heap.c`, `heap_blocks.c`, `object_cache.c` | kmalloc, small objects |
| `kstack.c` | kernel stacks of 16 KB with guard pages |

- **Only the object owns pages.** Page tables and areas hold no references, so nothing that changes or frees user PTEs frees or counts pages. Bit 10 of a PTE = PAGE_DEVICE.
- An address space is a list of `vm_area_t` sorted by address (≤ 4096): image, stack, heap (VMA_IMAGE/STACK/HEAP, below MMAP_BASE) and mmap. MAP_FIXED works only from MMAP_BASE up; munmap and mprotect everywhere.
- All page faults go through `mmap_fault`: it maps the object's page and up to 16 neighbours it already has, and breaks copy-on-write. Never give RW early: the next write faults.
- Private file mappings take pages of the page cache as copy-on-write; the cache holds one reference, so `pmm_shared` is always true for them. A write changes the cached pages, or replaces those that somebody else holds: pages already mapped stay a snapshot.
- `read` copies from the page cache without the mount lock. A missing page is looked up on the disk under it (`file_ops.map`) and read without it; `vn->changes` tells if that was in vain. The cache takes up to 1/4 of the memory and gives pages back when the pmm has none (`pmm_set_reclaim`).
- MAP_SHARED: anonymous memory, VMOs and tmpfs files share the object; a file on a disk has its own pages, dirty ones are written back on msync, munmap, exec and exit.
- fork = `aspace_clone`: `memobj_clone` for each area, the child's page tables start empty.
- `mmap_lock` (spinlock, in memobj.c) guards lists and objects against the fault handler. Longer changes of one address space are serialized by the mutex `as->lock` (`begin_change`).
- An address space whose program ended is cleared; a handle that is left keeps an empty object, changes give `-EBADFD`.
