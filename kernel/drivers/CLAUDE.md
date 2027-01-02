# Drivers in the kernel

Drivers in user space: `system/drivers/`, `lib/libdriver`, `include/shared/device.h`.

- **PCI** (`pci/pci.c`): `pci_register_driver` with `{name, ids, probe, inspect}` (inspect: what `diag drivers` shows); MSI/MSI-X via `pci_irq_attach`. `userdrv=vvvv:dddd` leaves a device alone.
- **Disks** (`block/`): `device_t`; `block_read` (cached, for metadata), `block_read_direct` (contents of files), `block_write`, `block_flush` (only this one puts it on the medium); volumes in `partition.c` ("sda2", "nvme0p2"). One request at a time, unless the driver sets `parallel`. `nvme/` does: a queue for each CPU with its own vector (`irq_set_home`), DMA into the caller's buffer; a command that hangs resets the controller.
- **Input** (`input/input.c`): devices are channels (`mx_input_connect`, protocol `include/shared/input.h`), only seatd connects. IRQ handlers call `input_report` + `input_sync`; a thread sends whole groups. The kernel gives key codes, never characters. Every pointing device goes through `mouse_report`. `i8042.c` has one locked handler for both PS/2 ports; `keyboard/` translates scan codes (also Fn codes of Acer).
- **USB** (`usb/`): `xhci.c` (controller), `usb.c` (core, `usb_class_driver_t`), `usb_storage.c`, `usb_hid.c` (mice only). Root ports only, no hubs. The "usb" thread attaches and detaches, "usb-io" completes asynchronous transfers; after `port_detach` no `complete()` runs any more.
- **Video** (`video/`): `video.c` = early console and panic screen; `fbdev.c` = `/dev/fb` with one master at a time, held by seatd's sessions; `screen_blit_register` (video.h) lets a driver copy to the screen (`FBIO_BLIT`). `amd/`: `core/core.c` has the order of the bring-up and the modes, `docs/amd-gpu-bootstrap.md` explains them; `amdgpu=on` is the one for daily use. Host tests: `sh test/amd-gpu-host-test.sh`.
- **Network** (`net/`): `e1000.c`, `r8168.c` (from Linux r8169; full setup only for 8168H; not in QEMU), `mt7921e*.c` (Wi-Fi MT7921: firmware, MCU, WPA2-PSK; parts without hardware are tested by `make test T=host-wifi`), `wifisim.c` (`wifisim` parameter: a simulated wlan0, access points through `/dev/wifisim`).
- **Audio** (`audio/intel_hda.c`): `/dev/pcm0`, one stream (audiod's); ABI `include/shared/pcm.h`. Codecs need power D0, unmuted amplifiers and EAPD.
- **ACPI** (`acpi/`): MADT, FADT, MCFG, HPET, `_S5`; no AML interpreter.
- **Entropy** (`random/random.c`): BLAKE2s pool + ChaCha20 generator like Linux; `get_random_bytes` never waits.
- `x86/serial.c`: COM1, the kernel log and `/dev/ttyS0`.
