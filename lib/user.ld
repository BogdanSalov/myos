OUTPUT_FORMAT(elf64-x86-64)
ENTRY(_start)
SECTIONS {
	. = 8M;
	
	.text BLOCK(4K) : ALIGN(4K) {
		*(.text .text.*)
	}
	
	/* crti.o / crtn.o of other C libraries (musl): _init and _fini in pieces */
	.init : {
		KEEP(*(SORT_NONE(.init)))
	}
	
	.fini : {
		KEEP(*(SORT_NONE(.fini)))
	}
	
	.rodata BLOCK(4K) : ALIGN(4K) {
		*(.rodata .rodata.*)
	}
	
	/* Constructors and destructors (__attribute__((constructor)), C++): the C
	   library runs the functions between these symbols (lib/crt/crt0.c too) */
	.preinit_array : {
		PROVIDE_HIDDEN(__preinit_array_start = .);
		KEEP(*(.preinit_array))
		PROVIDE_HIDDEN(__preinit_array_end = .);
	}
	
	.init_array : {
		PROVIDE_HIDDEN(__init_array_start = .);
		KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
		KEEP(*(.init_array .ctors))
		PROVIDE_HIDDEN(__init_array_end = .);
	}
	
	.fini_array : {
		PROVIDE_HIDDEN(__fini_array_start = .);
		KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
		KEEP(*(.fini_array .dtors))
		PROVIDE_HIDDEN(__fini_array_end = .);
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

