#!/bin/bash
# Install or update a MyOS GPT/FAT32 UEFI USB drive.
# The EFI loader passes root=UUID through the UBS command-line record.

set -e
. tools/disk-layout.sh

STATE=.usb-drive
KERNEL_BIN=${KERNEL_BIN:-build/kernel/kernel.bin}
EFI_LOADER=${EFI_LOADER:-build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi}

die() { echo "usb: $*" >&2; exit 1; }

# A command as root: directly when we are root, else through sudo
as_root() {
    if [ "$(id -u)" = 0 ]; then "$@"; else sudo "$@"; fi
}

field() { lsblk -dno "$1" "$2" 2>/dev/null | head -1 | tr -d ' '; }

# A whole disk on USB (or removable, like an SD card reader)
is_usb_disk() {
    [ "$(field TYPE "$1")" = disk ] || return 1
    [ "$(field TRAN "$1")" = usb ] || [ "$(field RM "$1")" = 1 ]
}

usb_disks() {
    lsblk -dnpo NAME | while read -r d; do
        is_usb_disk "$d" && echo "$d"
    done
    return 0
}

# Where a partition is mounted (empty: nowhere)
mountpoint_of() { findmnt -no TARGET -S "$1" 2>/dev/null | head -1; }

check_files() {
    command -v rsync >/dev/null || die "rsync not found: install rsync to update USB drives"
    for f in "$KERNEL_BIN" "$EFI_LOADER" build/bin/ls build/bin/core/init apps/init/init.cfg apps/netd/dns.cfg; do
        [ -f "$f" ] || die "$f not found: run make first"
    done
}

# --- Copying ------------------------------------------------------------------

MNT=
UNMOUNT=

# Mounts partition $1 (if it isn't mounted yet): sets MNT. A partition that was
# already mounted (by the user, the file manager) stays mounted afterwards
mount_part() {
    MNT=$(mountpoint_of "$1")
    UNMOUNT=udisks
    if [ -n "$MNT" ]; then
        UNMOUNT=no
        return
    fi
    if command -v udisksctl >/dev/null &&
       udisksctl mount -b "$1" --no-user-interaction >/dev/null 2>&1; then
        MNT=$(mountpoint_of "$1")
        [ -n "$MNT" ] && return
    fi
    MNT=$(mktemp -d /tmp/myos-usb.XXXXXX)
    as_root mount -t vfat -o uid="$(id -u)",gid="$(id -g)" "$1" "$MNT" ||
        { rmdir "$MNT"; die "cannot mount $1"; }
    UNMOUNT=tmp
}

unmount_part() {
    local mounted
    sync
    if [ "$UNMOUNT" = no ]; then
        return
    elif [ "$UNMOUNT" = tmp ]; then
        as_root umount "$MNT" && rmdir "$MNT"
    elif ! { command -v udisksctl >/dev/null &&
             udisksctl unmount -b "$1" --no-user-interaction >/dev/null 2>&1; }; then
        mounted=$(mountpoint_of "$1")
        [ -z "$mounted" ] || as_root umount "$mounted"
    fi
}

copy_partition() (
    local part=$1 source=$2 role=${3-}
    mount_part "$part"
    trap 'unmount_part' EXIT
    echo "== Copying to $part ($MNT)"
    if [ "$role" = root ]; then
        sh tools/stage-fonts.sh "$source" "$MNT"
        # Update the programs while keeping the wallpaper setting on the USB.
        if [ -f "$MNT/config/shell.cfg" ]; then
            rm -f -- "$source/config/shell.cfg" || exit 1
        fi
        as_root rm -f -- "$MNT/apps/windemo" "$MNT/apps/fbdemo" \
            "$MNT/apps/compdemo" "$MNT/apps/demo" "$MNT/apps/mproc" \
            "$MNT/config/applications/window-demo.desktop" \
            "$MNT/config/applications/framebuffer-demo.desktop"
    fi
    if [ -w "$MNT" ]; then
        rsync -rltc --modify-window=2 "$source/" "$MNT/"
    else
        as_root rsync -rltc --modify-window=2 "$source/" "$MNT/"
    fi
)

copy_files() (
    local esp=$1 root=$2 stage uuid
    uuid=$(lsblk -dno UUID "$root")
    [ -n "$uuid" ] || die "no FAT UUID on $root"
    stage=$(mktemp -d)
    trap 'rm -rf "$stage"' EXIT
    mkdir -p "$stage/esp/EFI/BOOT" "$stage/esp/EFI/MyOS" "$stage/root/apps/core"
    cp "$EFI_LOADER" "$stage/esp/EFI/BOOT/BOOTX64.EFI"
    cp "$KERNEL_BIN" "$stage/esp/EFI/MyOS/KERNEL.ELF"
    myos_boot_config "$uuid" > "$stage/esp/EFI/MyOS/BOOT.CFG"
    for program in ${MYOS_PROGRAMS-$(find build/bin -maxdepth 2 -type f)}; do
        case "$program" in build/bin/windemo|build/bin/fbdemo|build/bin/compdemo|build/bin/demo|build/bin/mproc) continue ;; esac
        cp "$program" "$stage/root/apps/${program#build/bin/}"
    done
    sh tools/stage-resources.sh "$stage/root"
    # musl's linker and the shared libraries (/lib, /usr/lib)
    local rootfs=${ROOTFS-build/rootfs}
    if [ -d "$rootfs" ]; then
        cp -r "$rootfs/." "$stage/root/"
    fi
    mkdir -p "$stage/root/usr/local/lib"
    copy_partition "$root" "$stage/root" root
    copy_partition "$esp" "$stage/esp"
)

find_partition_by_role() {
    local disk=$1 type=$2 label=$3
    lsblk -lnpo NAME,PARTTYPE,PARTLABEL "$disk" |
        awk -v type="$type" -v label="$label" '
            tolower($2) == tolower(type) && $3 == label { found = $1; count++ }
            END { if (count == 1) print found; else exit 1 }
        '
}

cmd_init() {
    local dev=$1
    check_files
    for tool in sfdisk wipefs mkfs.fat lsblk findmnt blkid; do
        command -v $tool >/dev/null || die "$tool not found"
    done

    if [ -z "$dev" ]; then
        local disks
        disks=$(usb_disks)
        [ -n "$disks" ] || die "no USB drive found: plug it in, or give one: make usb-init DEV=/dev/sdX"
        if [ "$(echo "$disks" | wc -l)" -gt 1 ]; then
            echo "Several USB drives:" >&2
            lsblk -dpo NAME,SIZE,TRAN,MODEL $disks >&2
            die "choose one: make usb-init DEV=/dev/sdX"
        fi
        dev=$disks
    fi
    [ -b "$dev" ] || die "$dev is not a block device"
    dev=$(readlink -f "$dev")       # /dev/disk/by-id/... -> /dev/sdX
    [ "$(field TYPE "$dev")" = disk ] || [ "$(field TYPE "$dev")" = loop ] ||
        die "$dev is not a whole disk (give /dev/sdX, not /dev/sdX1)"
    if [ -z "$USB_ANY_DISK" ] && ! is_usb_disk "$dev"; then
        die "$dev is not a USB or removable disk: refusing to erase it"
    fi
    [ "$(field LOG-SEC "$dev")" = 512 ] || die "$dev requires a 512-byte logical sector layout"
    [ "$(lsblk -bdno SIZE "$dev")" -ge $((44 * 1024 * 1024)) ] ||
        die "$dev is too small (minimum: 44 MiB)"
    local p m
    for p in $(lsblk -lnpo NAME "$dev"); do
        m=$(mountpoint_of "$p")
        case "$m" in
            /|/boot|/boot/efi|/home|/usr|/var) die "$p is mounted on $m: this is a system disk" ;;
        esac
    done

    echo
    lsblk -po NAME,SIZE,TRAN,MODEL,FSTYPE,LABEL,MOUNTPOINT "$dev"
    echo
    echo "EVERYTHING on $dev ($(field MODEL "$dev") $(field SIZE "$dev")) will be erased."
    if lsblk -no LABEL "$dev" | grep -qi '^ventoy$\|^vtoyefi$'; then
        echo "It is a Ventoy drive: Ventoy and all the ISO files on it will be gone."
    fi
    local answer
    read -r -p "Type yes to continue: " answer
    [ "$answer" = yes ] || die "cancelled"

    for p in $(lsblk -lnpo NAME "$dev" | tac); do
        if [ -n "$(mountpoint_of "$p")" ]; then
            echo "== Unmounting $p"
            as_root umount "$p"
        fi
    done

    echo "== Partitioning $dev: GPT, EFI System and MyOS root partitions"
    # The signatures of the old partitions first (Ventoy's exFAT and VTOYEFI...),
    # then the partition tables (GPT at both ends, MBR)
    for p in $(lsblk -lnpo NAME,TYPE "$dev" | awk '$2 == "part" { print $1 }'); do
        as_root wipefs -qa "$p"
    done
    as_root wipefs -qa "$dev"
    myos_partition_table | as_root sfdisk -q "$dev"
    command -v udevadm >/dev/null && as_root udevadm settle 2>/dev/null || true

    local esp root _
    for _ in $(seq 50); do
        esp=$(find_partition_by_role "$dev" "$ESP_GUID" "$ESP_LABEL") || esp=
        root=$(find_partition_by_role "$dev" "$ROOT_GUID" "$ROOT_LABEL") || root=
        [ -b "$esp" ] && [ -b "$root" ] && break
        sleep 0.1
    done
    [ -b "$esp" ] && [ -b "$root" ] || die "the two new partitions of $dev did not appear"

    echo "== Formatting $esp (FAT32) and $root (FAT32)"
    as_root mkfs.fat -F 32 -s 1 -n "$ESP_LABEL" "$esp" >/dev/null
    as_root mkfs.fat -F 32 -n "$ROOT_LABEL" "$root" >/dev/null
    local uuid
    uuid=$(as_root blkid -p -s UUID -o value "$root")
    [ -n "$uuid" ] || die "no UUID on $root after formatting"
    copy_files "$esp" "$root"
    echo "$uuid" > "$STATE"
    echo "== Done: $dev (root UUID $uuid, saved in $STATE)"
    echo "Boot the PC from it in UEFI mode (Secure Boot off). After changes: make usb"
}

# --- update -------------------------------------------------------------------

find_root() {
    local uuid part disk
    if [ -f "$STATE" ]; then
        uuid=$(cat "$STATE")
        part=$(lsblk -lnpo NAME,UUID | awk -v u="$uuid" 'toupper($2) == toupper(u) { print $1 }')
        [ -n "$part" ] || die "the root volume (UUID $uuid) is not plugged in"
    else
        part=$(for disk in $(usb_disks); do
            find_partition_by_role "$disk" "$ROOT_GUID" "$ROOT_LABEL" || true
        done)
    fi
    [ -n "$part" ] && [ -b "$part" ] ||
        die "expected exactly one MyOS root volume; select or prepare a two-partition USB drive"
    printf '%s\n' "$part"
}

cmd_update() {
    check_files
    local root esp disk uuid
    root=$(find_root)
    disk=$(lsblk -dno PKNAME "$root")
    [ -n "$disk" ] || die "$root has no parent disk"
    disk="/dev/$disk"
    if [ -z "$USB_ANY_DISK" ] && ! is_usb_disk "$disk"; then
        die "$disk is not a USB or removable disk"
    fi
    [ "$(find_partition_by_role "$disk" "$ROOT_GUID" "$ROOT_LABEL")" = "$root" ] ||
        die "$root is not a MyOS root partition. Back up an older USB before using make usb-init"
    esp=$(find_partition_by_role "$disk" "$ESP_GUID" "$ESP_LABEL") ||
        die "no matching MyOS EFI partition on $disk"
    copy_files "$esp" "$root"
    uuid=$(lsblk -dno UUID "$root")
    printf '%s\n' "$uuid" > "$STATE"
    echo "== Done: EFI files on $esp, system files on $root"
}

case "$1" in
    init)   cmd_init "$2" ;;
    update) cmd_update ;;
    *)      echo "Usage: $0 init [/dev/sdX] | update"; exit 1 ;;
esac
