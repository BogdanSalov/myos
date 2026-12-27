# MyOS UEFI loader

This Rust crate builds `BOOTX64.EFI` for `x86_64-unknown-uefi`.
The loader reads the fixed-address MyOS ELF from `/EFI/MyOS/KERNEL.ELF`
on the same filesystem. It validates its UBS records before and after
exiting Boot Services, then jumps to the C kernel's assembly entry.
Its optional command line comes from `/EFI/MyOS/BOOT.CFG`.

Before that `src/menu.rs` shows a boot menu, when there is something to choose. Other
systems (`src/systems.rs`) are the Boot#### entries of the firmware and those of
`/EFI/MyOS/MENU.CFG` (`src/menu_config.rs`); they start with LoadImage and StartImage
and get nothing from UBS. The loader searches no directories and has no filesystem or
disk driver of its own: what the firmware does is left to the firmware.

The bundled profile uses the VeldanOS QEMU/OVMF framebuffer contract.
The first handoff supports disk roots and supplies no boot modules.
See [UPSTREAM.md](UPSTREAM.md) for provenance and the MyOS record format.
