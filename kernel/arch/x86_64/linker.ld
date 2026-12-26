OUTPUT_FORMAT(elf64-x86-64)
ENTRY (loader)

SECTIONS {
    . = 0x100000;
    
    kernel_start = .;
    

    .text : {
        *(.text .text.*)
    }
    kernel_text_end = .;

    .rodata : ALIGN (0x1000) {
        *(.rodata .rodata.*)
    }

    .data : ALIGN (0x1000) {
        *(.data .data.*)
    }

    .bss : ALIGN (0x1000) {
        *(COMMON)
        *(.bss .bss.*)
    }
    
    kernel_end = .;

    /* kheap owns the bytes between kernel_end and the start of userspace.
       Include them in the last PT_LOAD so UEFI reserves them before handoff. */
    boot_heap_size = 0x800000 - ABSOLUTE(kernel_end);
    .boot_heap (NOLOAD) : {
        . += boot_heap_size;
    }
    ASSERT(kernel_end < 0x800000, "kernel leaves no space for its bootstrap heap")

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
    }
}
