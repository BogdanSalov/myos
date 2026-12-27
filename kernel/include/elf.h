/*
 * ELF64 file format and the loader (kernel/proc/elf.c)
 */

#ifndef ELF_H
#define ELF_H

#include <proc/proc.h>
#include <fs/vfs.h>
#include <types.h>
#include <mm/pagecache.h>

/*
 * The parts of the format the loader uses (System V gABI and its x86_64 supplement)
 */
#define ELF_CLASS_64        2           // ident[4]
#define ELF_DATA_LSB        1           // ident[5]
#define ELF_ET_EXEC         2
#define ELF_ET_DYN          3           // position independent (static-pie)
#define ELF_EM_X86_64       62
#define ELF_PT_LOAD         1
#define ELF_PT_DYNAMIC      2
#define ELF_PT_INTERP       3
#define ELF_PT_PHDR         6
#define ELF_PF_X            1
#define ELF_PF_W            2

typedef struct elf_header {
    uint8_t ident[16];                  // 7F "ELF", class, byte order...
    uint16_t type;                      // ELF_ET_*
    uint16_t machine;
    uint32_t version;
    uint64_t entry;
    uint64_t phoff;                     // where the program headers are in the file
    uint64_t shoff;
    uint32_t flags;
    uint16_t ehsize;
    uint16_t phentsize, phnum;
    uint16_t shentsize, shnum, shstrndx;
} __attribute__((__packed__)) elf_header_t;
_Static_assert(sizeof(elf_header_t) == 64, "ELF64 file header");

typedef struct program_header {
    uint32_t type;                      // ELF_PT_*
    uint32_t flags;                     // ELF_PF_*
    uint64_t offset;                    // in the file
    uint64_t vaddr, paddr;
    uint64_t filesz;                    // the rest up to memsz is zeros
    uint64_t memsz;
    uint64_t align;
} __attribute__((__packed__)) program_header_t;
_Static_assert(sizeof(program_header_t) == 56, "ELF64 program header");

// image: the whole file. 1: it can be loaded here, its headers are inside it
int elf_validate(const uint8_t *image, uint64_t file_size);
uint8_t *load_elf_file(const char *name, uint64_t *size, pc_key_t *key);
void free_elf_file(uint8_t *buf, uint64_t size);
// The memory of a new program, not in a process yet (kernel/proc/elf.c). May sleep
int elf_load(uint8_t *image, uint64_t file_size, pc_key_t *key, const char *path, aspace_t *as,
             uintptr_t *start);

#endif
