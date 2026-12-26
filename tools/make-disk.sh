#!/bin/bash
#
# Create a GPT disk with a FAT ESP, MyOS EFI loader, kernel and userspace.
# Usage: tools/make-disk.sh [image] [size in MB] [32|16|ext4]   (the root filesystem)
# Run from the repository root after building the kernel and EFI loader.

set -e
. tools/disk-layout.sh

IMG=${1:-build/myos.img}
SIZE_MB=${2:-512}
FAT=${3:-32}
case "$FAT" in
    32) MIN_MB=112; MAX_MB=2000000 ;;
    16) MIN_MB=20;  MAX_MB=2047    ;;
    ext4) MIN_MB=128; MAX_MB=2000000 ;;
    *)  echo "Filesystem must be 32, 16 or ext4"; exit 1 ;;
esac
if [ "$SIZE_MB" -lt $MIN_MB ] || [ "$SIZE_MB" -gt $MAX_MB ]; then
    echo "Filesystem $FAT: size must be between $MIN_MB and $MAX_MB MB"
    exit 1
fi

KERNEL_BIN=${KERNEL_BIN:-build/kernel/kernel.bin}
EFI_LOADER=${EFI_LOADER:-build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi}
for f in "$KERNEL_BIN" "$EFI_LOADER" build/bin/system/bin/ls build/bin/system/core/init; do
    if [ ! -f "$f" ]; then
        echo "Missing build artifact: $f" >&2
        exit 1
    fi
done

for tool in sfdisk mkfs.fat mcopy mmd blkid $([ "$FAT" != ext4 ] || echo mkfs.ext4); do
    if ! command -v $tool >/dev/null; then
        echo "$tool not found"
        exit 1
    fi
done

TMP=$(mktemp -d)
image=$(mktemp -- "${IMG}.XXXXXX")
trap 'rm -rf "$TMP"; rm -f "$image"' EXIT
export MTOOLS_SKIP_CHECK=1

# Without the warning that the file is longer than the partition
format_fat() {
    mkfs.fat "$@" 2>&1 >/dev/null | { grep -v 'block count mismatch' >&2 || true; }
    return "${PIPESTATUS[0]}"
}

echo "== Creating $IMG ($SIZE_MB MiB) with EFI and root partitions"
truncate -s "${SIZE_MB}M" "$image"
if [ "$FAT" = ext4 ]; then
    ROOT_GUID=$LINUX_GUID
fi
myos_partition_table | sfdisk -q "$image"
# Use the actual partition size because sfdisk aligns the final boundary.
root_sectors=$(sfdisk -l -o Start,Sectors "$image" | awk -v start="$ROOT_START" '$1 == start && NF == 2 {print $2}')
[ -n "$root_sectors" ] || { echo "Cannot determine the size of the MyOS root partition" >&2; exit 1; }
format_fat -F 32 -s 1 -n "$ESP_LABEL" -h "$ESP_START" --offset="$ESP_START" \
    "$image" "$((ESP_SECTORS / 2))"
root=$TMP/rootfs
esp_offset=$((ESP_START * 512))
root_offset=$((ROOT_START * 512))
sh tools/stage-root.sh "$root"
sh tools/stage-fonts.sh "$root"
echo "Hello from MyOS disk" > "$root/hello.txt"
mkdir -p "$root/Documents"
echo "A file with a long name in a subdirectory" > "$root/Documents/Read me first.txt"

echo "== Creating the root filesystem with programs and resources"
cluster_args=()
if [ "$FAT" = 32 ] && [ "$root_sectors" -lt $((260 * 2048)) ]; then
    cluster_args=(-s 1)
fi
if [ "$FAT" = ext4 ]; then
    mkfs.ext4 -q -F -L "$ROOT_LABEL" -E "offset=$root_offset,root_owner=0:0" -d "$root" \
        "$image" "$((root_sectors / 2))k"
else
    format_fat -F "$FAT" "${cluster_args[@]}" -n "$ROOT_LABEL" -h "$ROOT_START" \
        --offset="$ROOT_START" "$image" "$((root_sectors / 2))"
    if ! mcopy -s -i "$image@@$root_offset" "$root"/* ::/; then
        echo "Root partition copy failed: image $SIZE_MB MiB, root $((root_sectors / 2048)) MiB; staged files $(du -sh "$root" | cut -f1)." >&2
        echo "If mtools reports Disk full, retry with make image IMAGE_SIZE=$((SIZE_MB * 2))." >&2
        exit 1
    fi
fi

uuid=$(blkid -p -O "$root_offset" -S "$((root_sectors * 512))" -s UUID -o value "$image")
[ -n "$uuid" ]
myos_boot_config "$uuid" > "$TMP/boot.cfg"

echo "== Copying the EFI loader and kernel onto the ESP"
E="$image@@$esp_offset"
mmd -i "$E" ::/EFI ::/EFI/BOOT ::/EFI/MyOS
mcopy -i "$E" "$EFI_LOADER" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$E" "$KERNEL_BIN" ::/EFI/MyOS/KERNEL.ELF
mcopy -i "$E" "$TMP/boot.cfg" ::/EFI/MyOS/BOOT.CFG

mv -f -- "$image" "$IMG"
echo "== Done: $IMG"
