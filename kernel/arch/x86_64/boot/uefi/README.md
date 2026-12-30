# MyOS UEFI loader

This Rust crate builds `BOOTX64.EFI` for `x86_64-unknown-uefi`.
The loader reads the fixed-address MyOS ELF from `/EFI/MyOS/KERNEL.ELF`
on the same filesystem, or on another one if there is none. It validates its UBS records before and after
exiting Boot Services, then jumps to the C kernel's assembly entry.
Its optional command line comes from `/EFI/MyOS/BOOT.CFG`.

Before that `src/menu.rs` shows a boot menu, when there is something to choose. Other
systems (`src/systems.rs`) are the Boot#### entries of the firmware, the kernels in the
standard `/loader/entries` of FAT volumes (`src/loader_entry.rs`) and the entries of
`/EFI/MyOS/MENU.CFG` (`src/menu_config.rs`); they start with LoadImage and StartImage
and get nothing from UBS. The loader has no filesystem or disk driver of its own: what
the firmware does is left to the firmware.

`tools/boot-install.sh` puts the loader alone onto the EFI partition of a PC, as
`/EFI/MyOS/MYOSX64.EFI`. Without a kernel beside it, it takes MyOS from another volume; `tools/disk-install.sh` puts one
there, with the `BOOT.CFG` that names its root partition.

The bundled profile uses the VeldanOS QEMU/OVMF framebuffer contract.
The first handoff supports disk roots and supplies no boot modules.
See [UPSTREAM.md](UPSTREAM.md) for provenance and the MyOS record format.

## Full physical memory observation

The optional MyOS UBS 1.0 record `0x80004d4d` carries the validated final
UEFI memory map partitioned by the loader's live reservation ledger. It is
encoded before and after ExitBootServices, with the final record authoritative.
All fields are little-endian: common 24-byte UBS header, u32 count at 24,
u16 entry stride (40) at 28, zero reserved bytes 30–39. Each entry has
u64 base, length, EFI attributes; u32 EFI memory type; u16 UBS classification,
reservation kind, flags (bit 0 allocator candidate, bit 1 loader reservation);
six zero reserved bytes. The map is sorted, nonoverlapping, and may have gaps.
Unknown EFI types retain their numeric value. Standard RAM RDRs remain the
only allocator authority; the kernel rejects disagreement between the record
and their union. Older loaders/kernels can ignore the optional record.
