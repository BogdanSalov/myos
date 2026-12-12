OUTPUT_FORMAT(elf64-x86-64)
ENTRY(_start)
SECTIONS {
	. = 8M;
	
	.text BLOCK(4K) : ALIGN(4K) {
		*(.text .text.*)
	}
	
	.rodata BLOCK(4K) : ALIGN(4K) {
		*(.rodata .rodata.*)
	}
	
	.data BLOCK(4K) : ALIGN(4K) {
		*(.data .data.*)
	}
	
	/* Thread-local data (__thread): the initial image of each thread's TLS block
	   (PT_TLS segment, found by lib/crt/crt0.c through the auxiliary vector) */
	.tdata : ALIGN(64) {
		*(.tdata .tdata.*)
	}
	
	.tbss : ALIGN(64) {
		*(.tbss .tbss.*)
		*(.tcommon)
	}
	
	.bss BLOCK(4K) : ALIGN(4K) {
		*(COMMON)
		*(.bss .bss.*)
		*(.bootstrap_stack)
	}
}

