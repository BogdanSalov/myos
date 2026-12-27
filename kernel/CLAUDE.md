# Kernel

Maps of the big parts: `mm/`, `proc/`, `fs/`, `net/`, `drivers/` (a CLAUDE.md in each). Sources are collected by directory patterns in build.mk: a new file needs no rule.

## Rules

- Freestanding: `lib/string.c` (strings, vsnprintf), `kmalloc`/`kfree`, `printk(KERN_ERR "...")`, `panic`, `ASSERT`. No float or SSE (`-mgeneral-regs-only`), no red zone.
- Never sleep with a spinlock held. Spinlocks panic on a double lock, 5 s of holding, sleep under the lock. `mutex_t` sleeps, `waitq_t` = its own lock + the sleeping threads.
- Lock order: `sched_lock` → waitq lock → ONE run queue lock (a second only by trylock); `sched_lock` → `mmap_lock` → pmm; `tty_lock` → `sched_lock`; signal source of an object → `port->lock`.
- **User memory only through `mm/uaccess.h`**: `copy_from_user`, `copy_to_user`, `copy_from_user_string`; `ubuf_t`/`uiov_t` for long data in pieces. Any other access to a user address panics (SMAP). `user_ok` only refuses a bad address early: another thread may unmap it a moment later. File operations, sockets and everything below them get kernel memory; only ioctl gets the user pointer.
- The optimizer: read memory a device writes as volatile or after a barrier; addresses for exception fixups come from labels inside the asm block, never from C labels.
- Errors are negative errno.

## Boot (`main.c`)

`arch/x86_64/boot/init.asm` (UBS record in RDI) → `kmain`: `ubs_parse` fills `boot_info_t` → our page tables, per-CPU data, IDT, serial, log, early console on the framebuffer → pmm, vmm, kheap, kstack → video, FPU, GDT, ACPI, APIC, clock, timer, entropy, PCI → audio, PS/2, `syscall_init` → other CPUs (they wait) → vfs, disks, USB (drives plugged in at boot exist before `root=`), net, `vfs_mount_boot` → `sched_init`: pid 1 starts as a kernel thread (`main_proc`: other CPUs enter the scheduler, IRQ balancing, serial and net threads), `init_main` (`proc/init.c`) then turns it into the user program init. No init found = panic.

Debugging a machine that hangs: `bootdebug[=ms]` prints and holds every step. `crashtest=stack|lockup|spinlock|tsc|tscfail|early` tests the diagnostics. All parameters: README.md.

## CPU and interrupts (`arch/x86_64/`)

- `cpu_t` (`this_cpu()`, `%gs:0`): current thread, preempt count, run queue, TSS, topology, page tables of the CPU. MAX_CPUS 64. `smp.c` starts all CPUs of the MADT and synchronizes their TSC (read it with a fence: AMD reorders `rdtsc`).
- `apic.c`: vectors, I/O APIC, `irq_balance` (round robin at boot), MSI routes in `drivers/pci/pci.c`. No INTx in APIC mode (needs AML): such devices are polled. NMI watchdog on CPU 0.
- Time: `clock.c` (invariant TSC, else HPET, else ACPI PM timer), `timer.c` (local APIC timer, one shot or TSC deadline, no periodic tick).
- `fpu.c`: XSAVE area of 832 bytes (x87, SSE, AVX; no AVX-512), FXSAVE without AVX. Saved only by the switch of threads and in signal frames (Linux layout).
- NMI, #DF, #MC run on IST stacks. A page of a user program is unmapped by `tlb_flush_user(pdir, start, end)` BEFORE its frame is freed; callers do no invlpg of their own. Loops that spin with interrupts off call `tlb_poll`.

## Memory layout

Below 8 MB the kernel (`KERNEL_SPACE_END`), programs from 8 MB to 0x0000800000000000 (image, stack, heap low; mmap 0x100000000000..0x7F0000000000), direct map 0xFFFF800000000000 (64 GB, `PHYS_TO_VIRT`), MMIO 0xFFFF900000000000, kernel stacks with guard pages 0xFFFFA00000000000.

## System calls

- `syscall` instruction, x86_64 Linux ABI: a Linux number means Linux's arguments, structures and errors. Own calls from `SYS_MYOS_BASE` 1000: handles 1001–1047, random numbers 1050, input and net channels 1060–1061, subjects 1070, devices 1080, ports, counters and subscriptions 1100, address spaces and processes in steps 1110, `object_query` 1120.
- New call: number in `include/shared/syscall_nr.h`, `sys_*` in `arch/x86_64/syscall.c` (files: `fs/vfs_syscalls.c`, sockets: `net/socket_syscalls.c`), a `CALL()` line in the table (`FRAME()` if it changes the registers), wrapper in `lib/libsys` + `lib/libsys/abi-check.c`. A call that acts on the whole machine checks a privilege (`subject_privileged`).
- Unknown calls are logged once per process (`dmesg`).
- ABI headers in `include/shared/` are also read by programs; where musl has a header of the same name, programs get musl's.
