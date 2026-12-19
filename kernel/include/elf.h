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


#ifndef ELF_H
#define ELF_H

#include <proc/proc.h>
#include <fs/vfs.h>
#include <types.h>
#include <mm/pagecache.h>

#define ELF_X86_64          0x3E
#define ELF_LITTLE_ENDIAN   1
#define ELF_64BIT           2
#define ELF_TYPE_EXEC       2
#define ELF_TYPE_DYN        3           // position independent (static-pie)
#define ELF_PT_LOAD         1
#define ELF_PT_DYNAMIC      2
#define ELF_PT_INTERP       3
#define ELF_PT_PHDR         6

// ELF64 file header (64 bytes)
typedef struct elf_header {
    uint8_t magic[4];
    uint8_t arch;                       // 2 = 64 bit
    uint8_t machine;                    // 1 = little endian
    uint8_t elf_version;
    uint8_t abi;
    uint8_t unused[8];
    uint16_t type;                      // 2 = executable, 3 = position independent
    uint16_t instruction_set;           // 0x3E = x86_64
    uint32_t elf_version2;
    uint64_t entry;
    uint64_t program_header;            // offset of the program headers
    uint64_t section_header;
    uint32_t flags;
    uint16_t header_size;
    uint16_t entry_size_prog_header;
    uint16_t entry_number_prog_header;
    uint16_t entry_size_sect_header;
    uint16_t entry_number_sect_header;
    uint16_t index_sect_header_names;
} __attribute__((__packed__)) elf_header_t;

// ELF64 program header (56 bytes)
typedef struct program_header {
    uint32_t p_type;                    // 1 = load
    uint32_t p_flags;                   // 1 = executable, 2 = writable, 4 = readable
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_file_size;
    uint64_t p_mem_size;
    uint64_t align;
} __attribute__((__packed__)) program_header_t;

int elf_validate(elf_header_t *eh, uint64_t file_size);
uint8_t *load_elf_file(char *name, uint64_t *size, pc_key_t *key);
void free_elf_file(uint8_t *buf, uint64_t size);
struct proc_image;
/*
 * What load_elf_relocate needs, made before the address space is filled (may
 * sleep): the dynamic linker of a program (PT_INTERP, read once and kept for
 * the next programs) and the page cache pages of the read-only segments of
 * both (kernel/proc/elf.c). key: from load_elf_file. 0, or -errno (ENOENT,
 * ELIBBAD, ENOMEM); give it back with elf_prepare_put
 */
typedef struct elf_interp elf_interp_t;
typedef struct elf_prep elf_prep_t;
int elf_prepare(uint8_t *image, uint64_t file_size, pc_key_t *key, const char *path, elf_prep_t **out);
void elf_prepare_put(elf_prep_t *p);
int load_elf_relocate(thread_t *thread, struct proc_image *img, page_dir_t *pdir, uint8_t *image,
                      uint64_t file_size, elf_prep_t *prep);

#endif
