#!/bin/bash
#
# Create a GPT disk with a FAT ESP, MyOS EFI loader, kernel and userspace.
# Run from the repository root after building the kernel and EFI loader.

set -e
. tools/disk-layout.sh

IMG=${1:-build/myos.img}
SIZE_MB=${2:-128}
FAT=${3:-32}
case "$FAT" in
    32) MIN_MB=112; MAX_MB=2000000 ;;
    16) MIN_MB=20;  MAX_MB=2047    ;;
    *)  echo "Filesystem must be 32 or 16"; exit 1 ;;
esac
if [ "$SIZE_MB" -lt $MIN_MB ] || [ "$SIZE_MB" -gt $MAX_MB ]; then
    echo "FAT$FAT: size must be between $MIN_MB and $MAX_MB MB"
    exit 1
fi

KERNEL_BIN=${KERNEL_BIN:-build/kernel/kernel.bin}
EFI_LOADER=${EFI_LOADER:-build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi}
for f in "$KERNEL_BIN" "$EFI_LOADER" build/bin/ls build/bin/core/init; do
    if [ ! -f "$f" ]; then
        echo "Missing build artifact: $f" >&2
        exit 1
    fi
done

for tool in sfdisk mkfs.fat mcopy mmd blkid; do
    if ! command -v $tool >/dev/null; then
        echo "$tool not found"
        exit 1
    fi
done

TMP=$(mktemp -d)
image=$(mktemp -- "${IMG}.XXXXXX")
trap 'rm -rf "$TMP"; rm -f "$image"' EXIT
export MTOOLS_SKIP_CHECK=1

echo "== Creating $IMG ($SIZE_MB MiB) with EFI and root partitions"
truncate -s "${SIZE_MB}M" "$image"
myos_partition_table | sfdisk -q "$image"
# Use the actual partition size because sfdisk aligns the final boundary.
root_sectors=$(sfdisk -l -o Start,Sectors "$image" | awk -v start="$ROOT_START" '$1 == start && NF == 2 {print $2}')
[ -n "$root_sectors" ] || { echo "Cannot determine the size of the MyOS root partition" >&2; exit 1; }
mkfs.fat -F 32 -s 1 -n "$ESP_LABEL" -h "$ESP_START" --offset="$ESP_START" \
    "$image" "$((ESP_SECTORS / 2))" >/dev/null
cluster_args=()
if [ "$FAT" = 32 ] && [ "$root_sectors" -lt $((260 * 2048)) ]; then
    cluster_args=(-s 1)
fi
mkfs.fat -F "$FAT" "${cluster_args[@]}" -n "$ROOT_LABEL" -h "$ROOT_START" \
    --offset="$ROOT_START" "$image" "$((root_sectors / 2))" >/dev/null

esp_offset=$((ESP_START * 512))
root_offset=$((ROOT_START * 512))
uuid=$(blkid -p -O "$root_offset" -S "$((root_sectors * 512))" -s UUID -o value "$image")
[ -n "$uuid" ]
myos_boot_config "$uuid" > "$TMP/boot.cfg"

echo "== Copying the EFI loader and kernel onto the ESP"
E="$image@@$esp_offset"
mmd -i "$E" ::/EFI ::/EFI/BOOT ::/EFI/MyOS
mcopy -i "$E" "$EFI_LOADER" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$E" "$KERNEL_BIN" ::/EFI/MyOS/KERNEL.ELF
mcopy -i "$E" "$TMP/boot.cfg" ::/EFI/MyOS/BOOT.CFG

echo "== Copying programs and resources to root UUID=$uuid"
M="$image@@$root_offset"
mmd -i "$M" ::/apps ::/apps/core
for program in ${MYOS_PROGRAMS-$(find build/bin -maxdepth 2 -type f)}; do
    case "$program" in build/bin/windemo|build/bin/fbdemo|build/bin/compdemo|build/bin/demo|build/bin/mproc) continue ;; esac
    mcopy -i "$M" "$program" "::/apps/${program#build/bin/}"
done
sh tools/stage-resources.sh "$TMP/rootfs"
sh tools/stage-fonts.sh "$TMP/rootfs"
mcopy -s -i "$M" "$TMP/rootfs/config" ::/config
mmd -i "$M" ::/Desktop
if [ -d "$TMP/rootfs/assets" ]; then
    mcopy -s -i "$M" "$TMP/rootfs/assets" ::/assets
fi
# musl's dynamic linker and the shared libraries (lib/musl/build.mk: build/rootfs
# = /lib/ld-musl-x86_64.so.1, /usr/lib/*.so), copied onto the root
ROOTFS=${ROOTFS-build/rootfs}
if [ -d "$ROOTFS" ]; then
    for dir in "$ROOTFS"/*; do
        [ -d "$dir" ] && mcopy -s -i "$M" "$dir" ::/
    done
fi
mmd -i "$M" ::/usr/local ::/usr/local/lib 2>/dev/null || true
echo "Hello from MyOS disk" > "$TMP/hello.txt"
mcopy -i "$M" "$TMP/hello.txt" ::/hello.txt
mmd -i "$M" "::/Documents"
echo "A file with a long name in a subdirectory" > "$TMP/readme.txt"
mcopy -i "$M" "$TMP/readme.txt" "::/Documents/Read me first.txt"

mv -f -- "$image" "$IMG"
echo "== Done: $IMG"
