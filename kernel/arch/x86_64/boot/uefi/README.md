# MyOS UEFI loader

This Rust crate builds `BOOTX64.EFI` for `x86_64-unknown-uefi`.
The loader reads the fixed-address MyOS ELF from `/EFI/MyOS/KERNEL.ELF`
on the same filesystem. It validates its UBS records before and after
exiting Boot Services, then jumps to the C kernel's assembly entry.
Its optional command line comes from `/EFI/MyOS/BOOT.CFG`.

The bundled profile uses the VeldanOS QEMU/OVMF framebuffer contract.
The first handoff supports disk roots and supplies no boot modules.
See [UPSTREAM.md](UPSTREAM.md) for provenance and the MyOS record format.
