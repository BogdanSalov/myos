#!/bin/bash
# MyOS on its own partition of the disk of this PC, beside the running Linux.
# Usage: tools/disk-install.sh space [GiB] | init | update | remove     ESP=/boot/efi: another EFI partition
#
#   space    takes GiB from the end of the root partition of Linux (ext4). It cannot shrink
#            while it is mounted, so the next start of the PC runs tools/disk-space-init.sh
#            once instead of Linux, from an initramfs, and then restarts. 0 calls it off
#   init     makes an ext4 partition in the free space and copies the system there. The kernel
#            and its root=UUID= go beside the boot menu (tools/boot-install.sh)
#   update   copies the system again; the user's files on the partition stay
#   remove   deletes the partition and gives its space back to Linux
#
# Other partitions, loaders and boot entries are neither changed nor removed.

set -e
. tools/disk-layout.sh
. tools/disk-common.sh

ME=disk
KERNEL_FILE=EFI/MyOS/KERNEL.ELF
CONFIG_FILE=EFI/MyOS/BOOT.CFG
MENU_LABEL="MyOS boot menu"
SPACE_LABEL="MyOS disk space"
SPACE_KERNEL=EFI/MyOS/SPACE.EFI
SPACE_INITRD=EFI/MyOS/SPACE.IMG
SPACE_LOG=EFI/MyOS/SPACE.LOG
# What tools/disk-space-init.sh runs
SPACE_TOOLS="bash cat sed awk grep tr tee sleep sync readlink mkdir rm mount umount udevadm blkid sfdisk partx e2fsck resize2fs dumpe2fs efibootmgr"
GIB=2097152         # in sectors
ALIGN=2048

need() {
    local tool
    for tool in "$@"; do
        command -v "$tool" >/dev/null || [ -x "/usr/sbin/$tool" ] || die "$tool not found"
    done
}

# start, size, partition: of a partition, in sectors
sysfs() { cat "/sys/class/block/${1##*/}/$2"; }

gib() { awk -v s="$1" 'BEGIN { printf "%.1f GiB", s / 2097152 }'; }

check_disk() {
    find_system_esp
    [ "$(field LOG-SEC "$DISK")" = 512 ] || die "$DISK does not have 512-byte sectors"
    [ "$(field PTTYPE "$DISK")" = gpt ] || die "$DISK has no GPT"
}

# The largest free space on the disk: "first-sector sectors", aligned
largest_gap() {
    as_root sfdisk -F "$DISK" | awk -v align=$ALIGN '
        $1 ~ /^[0-9]+$/ && $2 ~ /^[0-9]+$/ {
            start = int(($1 + align - 1) / align) * align
            size = int(($2 + 1) / align) * align - start
            if (size > best) { best = size; at = start }
        }
        END { printf "%d %d\n", at, best }
    '
}

# The root partition of the running Linux on this disk, a plain ext4: sets LINUX
find_linux() {
    local type
    read -r LINUX type < <(findmnt -nvo SOURCE,FSTYPE --mountpoint /) || true
    [ "$type" = ext4 ] || die "the root filesystem of this Linux is ${type:-unknown}: only ext4 can be shrunk here"
    [ "$(field TYPE "$LINUX")" = part ] || die "$LINUX is not a plain partition (LVM, encryption)"
    [ "/dev/$(field PKNAME "$LINUX")" = "$DISK" ] || die "Linux ($LINUX) and its EFI partition ($PART) are on different disks"
}

entries() { efibootmgr | sed -n "s/^Boot\([0-9A-F]\{4\}\)[* ] $1.*/\1/p"; }

boot_next() { efibootmgr | sed -n 's/^BootNext: *//p'; }

# What an earlier "space" left. The next start is one of the boot menu again, if it is there:
# some firmware starts it only that way (tools/boot-install.sh)
clean_space() {
    local number menu
    menu=$(entries "$MENU_LABEL" | head -1)
    for number in $(entries "$SPACE_LABEL"); do
        if [ "$(boot_next)" = "$number" ]; then
            if [ -n "$menu" ]; then as_root efibootmgr -q -n "$menu"; else as_root efibootmgr -q -N; fi
        fi
        as_root efibootmgr -q -b "$number" -B
    done
    as_root rm -f "$ESP/$SPACE_KERNEL" "$ESP/$SPACE_INITRD"
}

on_battery() {
    local supply
    for supply in /sys/class/power_supply/*; do
        # Not the battery of a mouse
        [ "$(cat "$supply/type" 2>/dev/null)" = Battery ] && [ "$(cat "$supply/scope" 2>/dev/null)" != Device ] &&
            [ "$(cat "$supply/status" 2>/dev/null)" = Discharging ] && return 0
    done
    return 1
}

cmd_space() {
    local want=${1:-20} start size new free at gap kernel stage tool number room
    if [ "$want" = 0 ]; then
        check_firmware
        find_system_esp
        clean_space
        echo "== Called off: the next start of the PC is a usual one"
        return
    fi
    [[ "$want" =~ ^[1-9][0-9]{0,4}$ ]] || die "how many GiB? make disk-space SIZE=20"
    check_firmware
    need dracut lsinitrd sfdisk resize2fs e2fsck blkid partx
    ! secure_boot || die "Secure Boot is on: turn it off in the firmware settings first"
    check_disk
    find_linux
    ! on_battery || die "plug in the charger first: losing power while the filesystem shrinks can destroy it"
    # The memory of a hibernated system would overwrite the filesystem
    ! ls /sys/firmware/efi/efivars/HibernateLocation-* >/dev/null 2>&1 || die "this Linux was hibernated: restart it first"

    read -r at gap < <(largest_gap)
    [ "$gap" -lt $((want * GIB)) ] || die "$DISK already has $(gib "$gap") of free space: make disk-init"
    start=$(sysfs "$LINUX" start) size=$(sysfs "$LINUX" size)
    [ $((start % 8)) = 0 ] || die "$LINUX is not aligned to 4 KiB"
    new=$(((start + size - want * GIB) / ALIGN * ALIGN - start))
    # In sectors. Room to live in stays, and resize2fs has less to move
    free=$(($(df --output=avail -B512 / | tail -1) - want * GIB))
    [ "$new" -gt 0 ] && [ "$free" -ge $((new / 20)) ] ||
        die "too little free space on $LINUX: $(gib $((free > -want * GIB ? free + want * GIB : 0))), and 5% must stay free after taking $want GiB"
    for kernel in "/lib/modules/$(uname -r)/vmlinuz" "/boot/vmlinuz-$(uname -r)" ""; do
        ! as_root test -f "$kernel" || break
    done
    [ -n "$kernel" ] || die "the kernel $(uname -r) is not on the disk any more: restart Linux first"

    echo "$want GiB at the end of $LINUX, the root of this Linux, become free space for MyOS:"
    echo "    $LINUX  $(gib "$size") -> $(gib "$new")"
    echo "The next start of the PC does this once, before Linux: it checks the filesystem, moves"
    echo "what is at its end, shrinks it and then the partition, and restarts. This takes minutes,"
    echo "sometimes much longer. Nothing is changed when a check fails."
    echo
    echo "HAVE A BACKUP of the files you cannot lose: a power cut or a failing disk during the"
    echo "move can destroy the filesystem. Do not turn the PC off then."
    confirm

    stage=$(mktemp -d)
    trap 'as_root rm -rf "$stage"' EXIT
    cat > "$stage/conf" <<END
LINUX=$(field PARTUUID "$LINUX")
UUID=$(field UUID "$LINUX")
ESP=$(field PARTUUID "$PART")
START=$start
OLD=$size
NEW=$new
NEXT=$(entries "$MENU_LABEL" | head -1)
SPACE_LABEL="$SPACE_LABEL"
SPACE_FILES="$SPACE_KERNEL $SPACE_INITRD"
SPACE_LOG=$SPACE_LOG
END
    install -m 755 tools/disk-space-init.sh "$stage/init"
    # The usual initramfs of this PC, so its disk drivers are there, without the start screen.
    # The modules it may lack are the ones that mounted the EFI partition here
    echo "== Building the initramfs"
    as_root dracut --quiet --force --hostonly --no-hostonly-cmdline --omit "plymouth drm" \
        --add-drivers " $(awk '/^(fat|vfat|nls_[^ ]*|efivarfs) / { printf "%s ", $1 }' /proc/modules)" \
        --install "$SPACE_TOOLS" \
        --include "$stage/init" /usr/bin/myos-disk-space --include "$stage/conf" /etc/myos-disk-space.conf \
        "$stage/initrd" "$(uname -r)" || die "dracut failed, nothing was changed"
    as_root lsinitrd "$stage/initrd" > "$stage/list"
    for tool in $SPACE_TOOLS systemd-udevd myos-disk-space myos-disk-space.conf; do
        grep -q "/$tool\( \|$\)" "$stage/list" || die "$tool is not in the initramfs, nothing was changed"
    done

    clean_space
    room=$(($(as_root df --output=avail -B1M "$ESP" | tail -1) - $(as_root du -cm "$kernel" "$stage/initrd" | tail -1 | cut -f1)))
    [ "$room" -ge 8 ] || die "$ESP is too full: $((8 - room)) MiB more are needed"
    copy_to_esp "$kernel" "$SPACE_KERNEL" && copy_to_esp "$stage/initrd" "$SPACE_INITRD" ||
        { clean_space; die "cannot copy to $ESP, nothing was changed"; }
    as_root rm -f "$ESP/$SPACE_LOG"
    sync
    # Not in the boot order: only the next start uses it. Without a disk it restarts by itself
    as_root efibootmgr -q -C -d "$DISK" -p "$(sysfs "$PART" partition)" -L "$SPACE_LABEL" -l "\\${SPACE_KERNEL//\//\\}" \
        -u "initrd=\\${SPACE_INITRD//\//\\} rdinit=/usr/bin/myos-disk-space panic=30 loglevel=4"
    number=$(entries "$SPACE_LABEL" | head -1)
    [ -z "$number" ] || as_root efibootmgr -q -n "$number"
    [ -n "$number" ] && [ "$(boot_next)" = "$number" ] ||
        { clean_space; die "the firmware did not take the boot entry, nothing was changed"; }
    echo "== Ready. Close your programs and restart the PC (do not hibernate it)."
    echo "Then, in Linux again: make disk-init. To call it off before the restart: make disk-space SIZE=0"
}

find_myos() { find_partition_by_role "$DISK" "$ROOT_LABEL" "$LINUX_GUID"; }

copy_system() (
    local part=$1 uuid stage
    uuid=$(as_root blkid -p -s UUID -o value "$part")
    [ -n "$uuid" ] || die "no UUID on $part"
    stage=$(mktemp -d)
    trap 'rm -rf "$stage"' EXIT
    mkdir "$stage/root"
    sh tools/stage-root.sh "$stage/root"
    copy_partition "$part" ext4 "$stage/root" root
    myos_boot_config "$uuid" > "$stage/boot.cfg"
    echo "== Copying the kernel to $ESP/$KERNEL_FILE"
    copy_to_esp "$KERNEL_BIN" "$KERNEL_FILE" && copy_to_esp "$stage/boot.cfg" "$CONFIG_FILE" ||
        die "cannot copy the kernel to $ESP"
    sync
)

cmd_init() {
    local part at gap _
    check_firmware
    check_files
    need sfdisk partx mkfs.ext4 blkid
    check_disk
    ! as_root test -f "$ESP/$SPACE_KERNEL" || [ -z "$(entries "$SPACE_LABEL")" ] ||
        die "restart the PC first: that makes the free space"
    if as_root test -f "$ESP/$SPACE_LOG"; then
        echo "What the last start did ($ESP/$SPACE_LOG):"
        as_root grep '^== ' "$ESP/$SPACE_LOG" | sed 's/^== /    /'
    fi

    if part=$(find_myos); then
        [ -z "$(as_root blkid -p -s TYPE -o value "$part")" ] || die "MyOS is already on $part: make disk updates it"
        echo "The empty partition $part ($(gib "$(sysfs "$part" size)")) gets an ext4 filesystem with MyOS."
        at=$(sysfs "$part" start)
    else
        read -r at gap < <(largest_gap)
        [ "$gap" -ge $GIB ] || die "$DISK has no free space ($(gib "$gap")): make disk-space first"
        echo "MyOS gets its own partition in the free space of $DISK: $(gib "$gap"), ext4."
    fi
    echo "Its kernel goes to $ESP/$KERNEL_FILE. The other partitions stay as they are."
    lsblk -po NAME,SIZE,FSTYPE,PARTLABEL,MOUNTPOINTS "$DISK"
    confirm

    if [ -z "$part" ]; then
        echo "start=$at, size=$gap, type=$LINUX_GUID, name=\"$ROOT_LABEL\"" |
            as_root sfdisk -q --no-reread --no-tell-kernel --append "$DISK"
        # Linux uses the disk: it only learns about the new partition
        as_root partx -u "$DISK"
        for _ in $(seq 50); do
            ! part=$(find_myos) || break
            sleep 0.1
        done
    fi
    [ -b "$part" ] && [ "$(sysfs "$part" start)" = "$at" ] || die "the new partition did not appear: restart and try again"
    echo "== Formatting $part (ext4)"
    as_root mkfs.ext4 -q -F -L "$ROOT_LABEL" -E root_owner=0:0 "$part"
    copy_system "$part"
    echo "== Done: MyOS is on $part. After changes: make disk"
    [ -n "$(entries "$MENU_LABEL")" ] || echo "It starts from the boot menu of MyOS: make boot-install"
}

cmd_update() {
    local part
    check_files
    check_disk
    part=$(find_myos) || die "no MyOS partition on $DISK: make disk-init"
    copy_system "$part"
    echo "== Done: the system is on $part, the kernel on $PART"
}

cmd_remove() {
    local part start size at end= grow= old
    check_firmware
    need sfdisk partx resize2fs
    check_disk
    find_linux
    part=$(find_myos) || part=
    # Free space after Linux, also after an earlier "space" without "init"
    start=$(sysfs "$LINUX" start) old=$(sysfs "$LINUX" size)
    if [ -n "$part" ]; then
        [ -z "$(mountpoint_of "$part")" ] || die "$part is mounted: unmount it first"
        echo "The partition $part ($(gib "$(sysfs "$part" size)")) with MyOS and ALL FILES on it is deleted."
        if [ $(((start + old + ALIGN - 1) / ALIGN * ALIGN)) = "$(sysfs "$part" start)" ]; then
            end=$(($(sysfs "$part" start) + $(sysfs "$part" size)))
        fi
    else
        read -r at size < <(largest_gap)
        [ "$size" = 0 ] || [ "$at" != $(((start + old + ALIGN - 1) / ALIGN * ALIGN)) ] || end=$((at + size))
    fi
    if [ -n "$end" ] && [ "$end" -gt $((start + old)) ]; then
        grow=$((end - start))
        echo "$LINUX, the root of this Linux, gets the space: $(gib "$old") -> $(gib "$grow")"
    fi
    [ -n "$part$grow" ] || die "there is no MyOS on $DISK and no free space after $LINUX"
    echo "The boot menu stays (make boot-remove)."
    confirm

    clean_space
    if [ -n "$part" ]; then
        as_root sfdisk -q --no-reread --no-tell-kernel --delete "$DISK" "$(sysfs "$part" partition)"
        as_root partx -d "$part"
    fi
    as_root rm -f "$ESP/$KERNEL_FILE" "$ESP/$CONFIG_FILE" "$ESP/$SPACE_LOG"
    as_root rmdir "$ESP/EFI/MyOS" 2>/dev/null || true
    if [ -n "$grow" ]; then
        echo "start=$start, size=$grow" |
            as_root sfdisk -q --no-reread --no-tell-kernel -N "$(sysfs "$LINUX" partition)" "$DISK"
        as_root partx -u --nr "$(sysfs "$LINUX" partition)" "$DISK"
        [ "$(sysfs "$LINUX" size)" = "$grow" ] || die "Linux does not see the larger partition: restart, then sudo resize2fs $LINUX"
        as_root resize2fs "$LINUX"
    fi
    echo "== Done"
}

case "$1" in
    space)  cmd_space "$2" ;;
    init)   cmd_init ;;
    update) cmd_update ;;
    remove) cmd_remove ;;
    *)      echo "Usage: [ESP=/boot/efi] $0 space [GiB] | init | update | remove"; exit 1 ;;
esac
