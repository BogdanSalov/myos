# MT7921E firmware

MyOS does not redistribute MediaTek firmware binaries. Obtain the two MT7921E
images from a trusted Linux firmware package (for example, upstream
linux-firmware) and place them here:

- `kernel/drivers/net/firmware/mediatek/WIFI_MT7961_patch_mcu_1_2_hdr.bin`
- `kernel/drivers/net/firmware/mediatek/WIFI_RAM_CODE_MT7961_1.bin`

The build copies this firmware tree into the system root, making the images available at `/config/firmware/mediatek/` at runtime.

The driver currently loads and validates both image formats and retains them
for the upcoming WFDMA download implementation. This stage does not transfer
firmware to the adapter and does not enable PCI bus mastering.
