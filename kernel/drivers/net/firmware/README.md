# MT7921E firmware

MyOS does not redistribute MediaTek firmware binaries. Obtain the two MT7921E
images from a trusted Linux firmware package (for example, upstream
linux-firmware) and place them here:

- `kernel/drivers/net/firmware/mediatek/WIFI_MT7961_patch_mcu_1_2_hdr.bin`
- `kernel/drivers/net/firmware/mediatek/WIFI_RAM_CODE_MT7961_1.bin`

The build copies this firmware tree into the system root, making the images available at `/config/firmware/mediatek/` at runtime.

The driver uploads both files before registering `wlan0`. In MyOS, use
`wifi scan` and check `dmesg | grep mt7921e` for initialization and scan status.
The world discovery profile scans channels 1–13 in 2.4 GHz and, on adapters
that report 5 GHz capability, channels 36–64, 100–144 and 149–165.
`wifi scan` listens passively on all available channels. Use `wifi scan active`
to send probes on 2.4 GHz channels 1–11.

For use indoors in Ukraine, pass `wifi_country=UA` in the kernel boot arguments
(for example, `make BOOT_ARGS=wifi_country=UA` for a disk image). When firmware
provides the corresponding CLC power rules, MyOS allows WPA2-PSK/CCMP association
on 2.4 GHz channels 1–13 and 5 GHz channels 36–48 and 149–165. The driver uses
20 MHz channel width. DFS channels remain passive for discovery. Without that
profile, or when the firmware is missing its country rules, the driver uses
the world profile `00`. In this profile only channels 1–11 allow association.

Select an AP channel when multiple access points advertise the same SSID:

```sh
wifi scan
wifi connect "My network" --password "my passphrase" --channel 36
```

Check `wifi status` for the link and `ifconfig wlan0` for the IPv4 address.
The UA channel ranges follow
[Linux wireless-regdb](https://git.kernel.org/pub/scm/linux/kernel/git/wens/wireless-regdb.git/tree/db.txt).
