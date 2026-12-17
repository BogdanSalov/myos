#!/bin/bash
#
# Create a GPT disk with a FAT ESP, MyOS EFI loader, kernel and userspace.
# Run from the repository root after building the kernel and EFI loader.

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

EFI_LOADER=${EFI_LOADER:-build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi}
for f in kernel.bin "$EFI_LOADER" build/bin/ls build/bin/core/init; do
    if [ ! -f "$f" ]; then
        echo "Missing build artifact: $f" >&2
        exit 1
    fi
done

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

echo "== Copying the MyOS EFI loader, kernel and programs"
mmd -i "$M" ::/EFI ::/EFI/BOOT ::/EFI/MyOS
mcopy -i "$M" "$EFI_LOADER" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$M" kernel.bin ::/EFI/MyOS/KERNEL.ELF
printf '%s' "${BOOT_ARGS:-}" > "$TMP/boot.cfg"
mcopy -i "$M" "$TMP/boot.cfg" ::/EFI/MyOS/BOOT.CFG
mmd -i "$M" ::/apps ::/apps/core
for program in ${MYOS_PROGRAMS-$(find build/bin -maxdepth 2 -type f)}; do
    mcopy -i "$M" "$program" "::/apps/${program#build/bin/}"
done
sh tools/stage-resources.sh "$TMP/rootfs"
mcopy -s -i "$M" "$TMP/rootfs/config" ::/config
if [ -d "$TMP/rootfs/assets" ]; then
    mcopy -s -i "$M" "$TMP/rootfs/assets" ::/assets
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
