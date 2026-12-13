#!/bin/bash
#
# MyOS on a USB flash drive, the same layout as the disk images of make-disk.sh: GPT, one
# EFI System Partition (FAT32, label MYOS), GRUB for UEFI as /EFI/BOOT/BOOTX64.EFI
# (the removable media path: no boot entry needed; Secure Boot must be off), the kernel
# and grub.cfg in /boot, the programs in /apps and /apps/core, /config.
#
#   tools/usb.sh init [/dev/sdX]   once: ERASES the drive and prepares it. Without a
#                                  device it takes the only USB drive plugged in.
#                                  Asks for "yes" before writing anything.
#   tools/usb.sh update            after every build: copies the kernel, grub.cfg,
#                                  the programs and /config, then unmounts the drive
#                                  (unless it was mounted before: then it stays mounted)
#
# The drive is remembered by the UUID of its filesystem in .usb-drive (not in git),
# so update finds it whatever /dev/sdX name it gets. Without that file update looks
# for the only partition labelled MYOS on a USB drive (a drive prepared by hand works too).
# GRUB on the drive looks for its partition by that UUID, so another MYOS disk in the
# same PC doesn't get in the way.
#
# Only USB or removable disks are accepted (USB_ANY_DISK=1 turns that check off, for
# testing on a loop device: losetup -fP --show file.img). A disk with a partition
# mounted on / or /boot is always refused.
# The device commands run through sudo (asked when needed). Mounting for update uses
# udisksctl when there is one (no password on a desktop), else sudo mount.
# The kernel reads the drive itself (xHCI + USB mass storage): GRUB passes
# root=UUID=<the partition's UUID> and the drive is the root filesystem, whatever
# usbN name it gets. /boot/apps.tar (build/apps.tar: /apps and /config) is copied too,
# for the menu entry "programs from memory" (module2, nousb: the kernel unpacks the
# archive into a tmpfs root, fs/initrd.c), the way to boot if the USB driver fails on
# a PC. USB_RAM=yes: every entry boots from memory (the old way, no root=).
# GRUB_CFG=file: another GRUB configuration (as in make-disk.sh), root= or module2 is
# added to its "multiboot2 /boot/kernel.bin" lines.
# The stick's menu also gets debug entries (bootdebug, nosmp, noapic), the entry from
# memory and a 5 s timeout: USB_DEBUG_MENU=no leaves them out, USB_MENU_TIMEOUT=n
# sets the time.
# Needs: lsblk, sfdisk, wipefs, mkfs.fat, grub2-mkimage / grub-mkimage with the UEFI modules
# (Fedora: grub2-tools grub2-efi-x64-modules, Debian/Ubuntu: grub-efi-amd64-bin).
# Run from the project root (make usb-init / make usb do).
#

set -e

STATE=.usb-drive
GRUB_CFG=${GRUB_CFG:-grub.cfg}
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
    for f in kernel.bin "$GRUB_CFG" build/bin/ls build/bin/core/init config/init.cfg config/net/dns.cfg build/apps.tar; do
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

# Copies the files of the build onto partition $1. With "full", or when the drive has
# no GRUB yet (a drive formatted by hand), GRUB too
copy_files() {
    local part=$1 full=$2 stage
    mount_part "$part"
    if [ "$full" != full ] && [ ! -f "$MNT/EFI/BOOT/BOOTX64.EFI" ]; then
        echo "== No GRUB on $part yet: installing it"
        full=full
        build_grub "$(lsblk -no UUID "$part" | head -1)" ||
            { unmount_part "$part"; die "cannot build GRUB"; }
    fi

    stage=$(mktemp -d)
    mkdir -p "$stage/boot/grub" "$stage/apps/core" "$stage/config"
    cp kernel.bin "$stage/boot/kernel.bin"
    # The kernel finds its root filesystem by the partition's UUID (the USB driver
    # reads the drive); USB_RAM=yes: GRUB loads the programs too (module2) and the
    # kernel unpacks them into memory (fs/initrd.c)
    cp build/apps.tar "$stage/boot/apps.tar"
    ROOT_ARG="root=UUID=$(lsblk -no UUID "$part" | head -1)"
    [ "$ROOT_ARG" != "root=UUID=" ] || { rm -rf "$stage"; unmount_part "$part"; die "no UUID on $part"; }
    if [ "$USB_RAM" = yes ]; then
        sed 's|^\([[:space:]]*\)multiboot2 /boot/kernel.bin.*$|&\
\1# The programs from memory\
\1module2 /boot/apps.tar|' "$GRUB_CFG" > "$stage/boot/grub/grub.cfg"
    else
        sed "s|^\([[:space:]]*multiboot2 /boot/kernel.bin\)\(.*\)$|\1 $ROOT_ARG\2|" "$GRUB_CFG" > "$stage/boot/grub/grub.cfg"
    fi
    grep -q "multiboot2 /boot/kernel.bin" "$stage/boot/grub/grub.cfg" ||
        { rm -rf "$stage"; unmount_part "$part"; die "$GRUB_CFG has no line 'multiboot2 /boot/kernel.bin'"; }
    [ "$USB_DEBUG_MENU" = no ] || debug_menu "$stage/boot/grub/grub.cfg"
    find build/bin -maxdepth 1 -type f -exec cp {} "$stage/apps/" \;
    cp build/bin/core/* "$stage/apps/core/"
    # The whole config/ tree (init.cfg, net/, applications/*.desktop), as make-disk.sh
    cp -r config/. "$stage/config/"
    # /assets (the compositor's wallpaper.png), as make-disk.sh
    ASSETS_DIR=${ASSETS_DIR-assets}
    if [ -n "$ASSETS_DIR" ] && [ -d "$ASSETS_DIR" ]; then
        mkdir -p "$stage/assets"
        cp -r "$ASSETS_DIR/." "$stage/assets/"
    fi
    # /system/lib: libc.so and the dynamic linker (Makefile: from MUSL_DIR)
    SYSTEM_DIR=${SYSTEM_DIR-build/system}
    if [ -n "$SYSTEM_DIR" ] && [ -d "$SYSTEM_DIR" ]; then
        cp -r "$SYSTEM_DIR" "$stage/system"
    fi
    if [ "$full" = full ]; then
        mkdir -p "$stage/boot/grub/x86_64-efi" "$stage/EFI/BOOT"
        cp "$GRUB_EFI_MODS"/*.mod "$GRUB_EFI_MODS"/*.lst "$stage/boot/grub/x86_64-efi/"
        cp "$TMP/BOOTX64.EFI" "$stage/EFI/BOOT/BOOTX64.EFI"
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

# Debug entries for a real PC (USB_DEBUG_MENU=no: none): the menu is shown for
# USB_MENU_TIMEOUT seconds (default 5), the first entry stays the default.
# bootdebug = every boot step printed and held 1.5 s, all kernel messages: when the PC
# resets or hangs, the last line on the screen says where
debug_menu() {
    local cfg=$1 mod= root="$ROOT_ARG "
    if [ "$USB_RAM" = yes ]; then
        mod="    module2 /boot/apps.tar"
        root=
    fi
    sed -i "s/^set timeout=.*/set timeout=${USB_MENU_TIMEOUT:-5}/" "$cfg"
    entry() {   # title, kernel arguments, gfxpayload
        printf '\nmenuentry "%s" {\n    multiboot2 /boot/kernel.bin %s\n%s%s    set gfxpayload=%s\n    boot\n}\n' \
            "$1" "$2" "$mod" "${mod:+
}" "$3" >> "$cfg"
    }
    local fhd=1920x1080x32,1920x1080,auto
    entry "MyOS: debug (slow boot, every step on screen)" "${root}bootdebug" $fhd
    entry "MyOS: debug, one CPU (nosmp)" "${root}bootdebug nosmp" $fhd
    entry "MyOS: debug, one CPU, 8259 PIC (nosmp noapic)" "${root}bootdebug nosmp noapic" $fhd
    entry "MyOS: debug, the firmware's video mode" "${root}bootdebug" keep
    # Without the USB driver: the programs from memory (if the driver fails on this PC)
    mod="    module2 /boot/apps.tar"
    entry "MyOS: programs from memory, USB off (nousb)" "nousb" $fhd
}

# GRUB for UEFI in $TMP/BOOTX64.EFI. It finds its partition by the filesystem UUID $1
# (by the label when there is none): the drive can be hd0, hd1... and another MYOS disk
# in the same PC (a disk image written to a disk) is not taken by mistake
build_grub() {
    find_grub
    TMP=$(mktemp -d)
    trap 'rm -rf "$TMP"' EXIT
    if [ -n "$1" ]; then
        echo "search --no-floppy --fs-uuid $1 --set=root" > "$TMP/early.cfg"
    else
        echo "search --no-floppy --label $LABEL --set=root" > "$TMP/early.cfg"
    fi
    echo 'set prefix=($root)/boot/grub' >> "$TMP/early.cfg"
    echo "== Building GRUB for UEFI"
    "$MKIMAGE" -O x86_64-efi -d "$GRUB_EFI_MODS" -o "$TMP/BOOTX64.EFI" -c "$TMP/early.cfg" -p /boot/grub \
        part_gpt part_msdos fat search normal configfile multiboot2 all_video efi_gop echo
}

# --- init ---------------------------------------------------------------------

find_grub() {
    MKIMAGE=$(command -v grub2-mkimage || command -v grub-mkimage || true)
    [ -n "$MKIMAGE" ] || die "grub2-mkimage / grub-mkimage not found"
    GRUB_EFI_MODS=
    for d in /usr/lib/grub/x86_64-efi /usr/lib/grub2/x86_64-efi /usr/share/grub2/x86_64-efi; do
        if [ -f "$d/multiboot2.mod" ]; then GRUB_EFI_MODS=$d; break; fi
    done
    [ -n "$GRUB_EFI_MODS" ] ||
        die "GRUB UEFI modules not found (Fedora: grub2-efi-x64-modules, Debian/Ubuntu: grub-efi-amd64-bin)"
}

cmd_init() {
    local dev=$1
    check_files
    find_grub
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

    build_grub "$uuid"
    copy_files "$part" full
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
