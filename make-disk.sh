#!/bin/bash
#
# Creates a hard disk image that boots with UEFI only (QEMU + OVMF, VirtualBox with EFI, real PCs):
#   - GPT partition table with one EFI System Partition, FAT32 (or FAT16), label MYOS, at 1MiB
#     (the protective MBR is written by sfdisk; there is no BIOS boot code)
#   - GRUB for UEFI (x86_64-efi): /EFI/BOOT/BOOTX64.EFI on the ESP (the removable media
#     path, found by the firmware without a boot entry; Secure Boot must be off: GRUB is unsigned)
#   - /boot/kernel.bin, /boot/grub/grub.cfg and the GRUB modules on the partition
#   - the programs (build/bin) in /apps, where the console looks for commands
#   - the system programs (build/bin/core: init, seatd, consoled) in /apps/core
#   - /config (the config/ tree): init.cfg (what init starts), net/, applications/*.desktop
#   - /assets (the assets/ tree): wallpaper.png of the compositor
#   - /system/lib: musl's libc.so and the dynamic linker ld-myos.so (when built, see Makefile)
#
# No root, loop devices or mounting needed: everything is written into the image file.
#
# Usage:   ./make-disk.sh [image] [size in MB] [32|16]     (default: disk.img 64 32)
#          FAT32 needs at least 40 MB, FAT16 at least 20 MB (and at most 2047 MB)
# Needs:   sfdisk (util-linux), mkfs.fat (dosfstools), mtools,
#          grub2-mkimage / grub-mkimage with the UEFI modules
#          (Fedora: grub2-tools grub2-efi-x64-modules, Debian/Ubuntu: grub-efi-amd64-bin)
# Run `make` first: the script uses kernel.bin and the compiled programs.
#

set -e

IMG=${1:-disk.img}
SIZE_MB=${2:-64}
FAT=${3:-32}
PART_START=2048     # first sector of the partition (1MiB, aligned)
ESP_GUID=C12A7328-F81F-11D2-BA4B-00A0C93EC93B

case "$FAT" in
    32) MIN_MB=40;  MAX_MB=2000000 ;;
    16) MIN_MB=20;  MAX_MB=2047    ;;
    *)  echo "Filesystem must be 32 or 16"; exit 1 ;;
esac
if [ "$SIZE_MB" -lt $MIN_MB ] || [ "$SIZE_MB" -gt $MAX_MB ]; then
    echo "FAT$FAT: size must be between $MIN_MB and $MAX_MB MB"
    exit 1
fi

# GRUB_CFG=file: another GRUB configuration (make test uses one that passes "autotest")
GRUB_CFG=${GRUB_CFG:-grub.cfg}

for f in kernel.bin "$GRUB_CFG" build/bin/ls build/bin/systest build/bin/core/init; do
    if [ ! -f "$f" ]; then
        echo "$f not found: run make first"
        exit 1
    fi
done

MKIMAGE=$(command -v grub2-mkimage || command -v grub-mkimage || true)
if [ -z "$MKIMAGE" ]; then
    echo "grub2-mkimage / grub-mkimage not found"
    exit 1
fi

find_mods() {
    for d in /usr/lib/grub/$1 /usr/lib/grub2/$1 /usr/share/grub2/$1; do
        if [ -f "$d/$2" ]; then
            echo "$d"
            return
        fi
    done
}
GRUB_EFI_MODS=$(find_mods x86_64-efi multiboot2.mod)
if [ -z "$GRUB_EFI_MODS" ]; then
    echo "GRUB UEFI modules not found (Fedora: grub2-efi-x64-modules, Debian/Ubuntu: grub-efi-amd64-bin)"
    exit 1
fi

for tool in sfdisk mkfs.fat mcopy mmd; do
    if ! command -v $tool >/dev/null; then
        echo "$tool not found"
        exit 1
    fi
done

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# mtools would complain that the partition doesn't match a floppy geometry
export MTOOLS_SKIP_CHECK=1
M="$IMG@@$((PART_START * 512))"

echo "== Creating $IMG ($SIZE_MB MB)"
rm -f "$IMG"
truncate -s "${SIZE_MB}M" "$IMG"

# One ESP from sector 2048; its size is a whole number of MiB that leaves room for
# the backup GPT (33 sectors) at the end of the disk
TOTAL_SECTORS=$((SIZE_MB * 2048))
PART_SECTORS=$(((TOTAL_SECTORS - PART_START - 33) / 2048 * 2048))
printf 'label: gpt\nstart=%d, size=%d, type=%s, name="MYOS"\n' \
    $PART_START $PART_SECTORS $ESP_GUID | sfdisk -q "$IMG"

echo "== Formatting the partition as FAT$FAT"
PART_KB=$((PART_SECTORS / 2))      # less than the rest of the image: mkfs.fat warns about it, filtered below
if [ "$FAT" = 32 ]; then
    # 1 sector per cluster below 260 MB (like Windows), so that small disks are real FAT32
    SPC=""
    [ "$SIZE_MB" -lt 260 ] && SPC="-s 1"
    mkfs.fat -F 32 $SPC -n MYOS -h $PART_START --offset=$PART_START "$IMG" $PART_KB >/dev/null 2> >(grep -v "block count mismatch" >&2)
else
    mkfs.fat -F 16 -n MYOS -r 512 -h $PART_START --offset=$PART_START "$IMG" $PART_KB >/dev/null 2> >(grep -v "block count mismatch" >&2)
fi

# GRUB finds the partition by its label, so the disk can be hd0, hd1...
cat > "$TMP/early.cfg" <<'EOF'
search --no-floppy --label MYOS --set=root
set prefix=($root)/boot/grub
EOF

echo "== Building GRUB for UEFI"
"$MKIMAGE" -O x86_64-efi -d "$GRUB_EFI_MODS" -o "$TMP/BOOTX64.EFI" -c "$TMP/early.cfg" -p /boot/grub \
    part_gpt fat search normal configfile multiboot2 all_video efi_gop echo

echo "== Copying the kernel, GRUB files and programs"
mmd -i "$M" ::/boot ::/boot/grub
mcopy -i "$M" kernel.bin ::/boot/kernel.bin
mcopy -i "$M" "$GRUB_CFG" ::/boot/grub/grub.cfg
# All the modules, so that insmod works from the GRUB command line too
mmd -i "$M" ::/boot/grub/x86_64-efi ::/EFI ::/EFI/BOOT
mcopy -i "$M" "$GRUB_EFI_MODS"/*.mod "$GRUB_EFI_MODS"/*.lst ::/boot/grub/x86_64-efi/
mcopy -i "$M" "$TMP/BOOTX64.EFI" ::/EFI/BOOT/BOOTX64.EFI
mmd -i "$M" ::/apps
mcopy -i "$M" $(find build/bin -maxdepth 1 -type f) ::/apps/
mmd -i "$M" ::/apps/core
mcopy -i "$M" build/bin/core/* ::/apps/core/
# /config = the whole config/ tree: init.cfg (what init, pid 1, starts), net/dns.cfg
# (name servers for host; dhcpc writes net/dhcp.cfg there), applications/*.desktop
# (the programs of shell's start menu)
mcopy -s -i "$M" config ::/config
# /assets = the assets/ tree (the compositor's wallpaper.png); ASSETS_DIR from the
# Makefile (empty: none; unset: assets if it is there)
ASSETS_DIR=${ASSETS_DIR-assets}
if [ -n "$ASSETS_DIR" ] && [ -d "$ASSETS_DIR" ]; then
    mcopy -s -i "$M" "$ASSETS_DIR" ::/assets
fi
# Shared libraries and the dynamic linker (Makefile: build/system from MUSL_DIR;
# SYSTEM_DIR empty: none; unset: build/system if it is there)
SYSTEM_DIR=${SYSTEM_DIR-build/system}
if [ -n "$SYSTEM_DIR" ] && [ -d "$SYSTEM_DIR" ]; then
    mcopy -s -i "$M" "$SYSTEM_DIR" ::/system
fi
echo "Hello from MyOS disk" > "$TMP/hello.txt"
mcopy -i "$M" "$TMP/hello.txt" ::/hello.txt
mmd -i "$M" "::/Documents"
echo "A file with a long name in a subdirectory" > "$TMP/readme.txt"
mcopy -i "$M" "$TMP/readme.txt" "::/Documents/Read me first.txt"

echo "== Done: $IMG"
echo "Run:    make qemu-debug   (QEMU with the OVMF firmware; UEFI only; make qemu-full: KVM + tap)"
echo "Update the kernel:  MTOOLS_SKIP_CHECK=1 mcopy -o -i $M kernel.bin ::/boot/kernel.bin"
echo "Check the filesystem: fsck.fat -n (needs the partition: see README)"
