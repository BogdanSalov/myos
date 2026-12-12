OUTPUT_FORMAT(elf64-x86-64)
ENTRY (loader)

SECTIONS {
    . = 0x100000;
    
    kernel_start = .;
    
    .mbheader : {
        *(.mbheader)
    }

    .text : {
        *(.text .text.*)
    }
    kernel_text_end = .;

    .rodata ALIGN (0x1000) : {
        *(.rodata .rodata.*)
    }

    .data ALIGN (0x1000) : {
        *(.data .data.*)
    }

    .bss ALIGN (0x1000) : {
        *(COMMON)
        *(.bss .bss.*)
    }
    
    kernel_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
    }
}
