#!/bin/bash
# Install or update a MyOS GPT/FAT32 UEFI USB drive.
# The EFI loader passes root=UUID through the UBS command-line record.

set -e

STATE=.usb-drive
EFI_LOADER=${EFI_LOADER:-build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi}
ESP_GUID=C12A7328-F81F-11D2-BA4B-00A0C93EC93B
LABEL=MYOS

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
    for f in kernel.bin "$EFI_LOADER" build/bin/ls build/bin/core/init apps/init/init.cfg apps/netd/dns.cfg; do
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
    sync
    if [ "$UNMOUNT" = no ]; then
        return
    elif [ "$UNMOUNT" = tmp ]; then
        as_root umount "$MNT" && rmdir "$MNT"
    elif ! { command -v udisksctl >/dev/null &&
             udisksctl unmount -b "$1" --no-user-interaction >/dev/null 2>&1; }; then
        as_root umount "$1"
    fi
}

# Copy the EFI loader, kernel, arguments and runtime files to the ESP.
copy_files() {
    local part=$1 stage uuid
    uuid=$(lsblk -no UUID "$part" | head -1)
    [ -n "$uuid" ] || die "no UUID on $part"
    mount_part "$part"
    stage=$(mktemp -d)
    mkdir -p "$stage/EFI/BOOT" "$stage/EFI/MyOS" "$stage/apps/core" "$stage/config"
    cp "$EFI_LOADER" "$stage/EFI/BOOT/BOOTX64.EFI"
    cp kernel.bin "$stage/EFI/MyOS/KERNEL.ELF"
    printf 'root=UUID=%s%s' "$uuid" "${BOOT_ARGS:+ $BOOT_ARGS}" > "$stage/EFI/MyOS/BOOT.CFG"
    for program in ${MYOS_PROGRAMS-$(find build/bin -maxdepth 2 -type f)}; do
        cp "$program" "$stage/apps/${program#build/bin/}"
    done
    sh tools/stage-resources.sh "$stage" ||
        { rm -rf "$stage"; unmount_part "$part"; die "cannot stage resources"; }
    # /system/lib: libc.so and the dynamic linker (Makefile: from MUSL_DIR)
    SYSTEM_DIR=${SYSTEM_DIR-build/system}
    if [ -n "$SYSTEM_DIR" ] && [ -d "$SYSTEM_DIR" ]; then
        cp -r "$SYSTEM_DIR" "$stage/system"
    fi
    echo "== Copying to $part ($MNT)"
    # FAT keeps no owners or modes: a plain copy, as root if the mount isn't ours
    local cp_as=
    [ -w "$MNT" ] || cp_as=as_root
    if ! $cp_as cp -r "$stage/." "$MNT/"; then
        rm -rf "$stage"; unmount_part "$part"; die "copy failed"
    fi
    rm -rf "$stage"
    if [ "$UNMOUNT" = no ]; then
        echo "== Written (sync); left mounted on $MNT as it was: unmount it before removing the drive"
    else
        echo "== Unmounting"
    fi
    unmount_part "$part"
}

cmd_init() {
    local dev=$1
    check_files
    for tool in sfdisk wipefs mkfs.fat lsblk findmnt; do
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

    echo "== Partitioning $dev: GPT, one EFI System Partition"
    # The signatures of the old partitions first (Ventoy's exFAT and VTOYEFI...),
    # then the partition tables (GPT at both ends, MBR)
    for p in $(lsblk -lnpo NAME,TYPE "$dev" | awk '$2 == "part" { print $1 }'); do
        as_root wipefs -qa "$p"
    done
    as_root wipefs -qa "$dev"
    printf 'label: gpt\nstart=2048, type=%s, name="%s"\n' $ESP_GUID $LABEL | as_root sfdisk -q "$dev"
    command -v udevadm >/dev/null && as_root udevadm settle 2>/dev/null || true

    local part='' _
    for _ in $(seq 50); do
        part=$(lsblk -lnpo NAME,TYPE "$dev" | awk '$2 == "part" { print $1; exit }')
        [ -n "$part" ] && [ -b "$part" ] && break
        part=
        sleep 0.1
    done
    [ -n "$part" ] || die "the new partition of $dev didn't appear"

    echo "== Formatting $part as FAT32"
    as_root mkfs.fat -F 32 -n $LABEL "$part" >/dev/null
    local uuid
    uuid=$(as_root blkid -p -s UUID -o value "$part")
    [ -n "$uuid" ] || die "no UUID on $part after formatting"
    echo "$uuid" > "$STATE"

    copy_files "$part"
    echo "== Done: $dev (filesystem UUID $uuid, saved in $STATE)"
    echo "Boot the PC from it in UEFI mode (Secure Boot off). After changes: make usb"
}

# --- update -------------------------------------------------------------------

find_part() {
    local uuid p
    if [ -f "$STATE" ]; then
        uuid=$(cat "$STATE")
        p=$(lsblk -lnpo NAME,UUID | awk -v u="$uuid" '$2 == u { print $1; exit }')
        [ -n "$p" ] || p=$(blkid -U "$uuid" 2>/dev/null || true)
        [ -n "$p" ] || die "the drive (UUID $uuid) is not plugged in. Another drive: make usb-init"
        echo "$p"
        return
    fi
    # No saved drive: the only MYOS partition on a USB drive
    local found='' d
    for d in $(usb_disks); do
        for p in $(lsblk -lnpo NAME,LABEL "$d" | awk -v l=$LABEL '$2 == l { print $1 }'); do
            found="$found $p"
        done
    done
    set -- $found
    [ $# = 1 ] || die "no drive prepared by make usb-init found (MYOS partitions on USB:${found:- none})"
    uuid=$(lsblk -no UUID "$1" | head -1)
    [ -n "$uuid" ] && echo "$uuid" > "$STATE"
    echo "$1"
}

cmd_update() {
    check_files
    local part
    part=$(find_part)
    copy_files "$part"
    echo "== Done: the kernel and programs are on $part"
}

case "$1" in
    init)   cmd_init "$2" ;;
    update) cmd_update ;;
    *)      echo "Usage: $0 init [/dev/sdX] | update"; exit 1 ;;
esac
