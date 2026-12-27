#!/bin/bash
# The only program of one start of the PC: shrinks the root filesystem of Linux and its
# partition, then restarts. tools/disk-install.sh space puts it into an initramfs with the
# numbers it computed (/etc/myos-disk-space.conf) and makes the boot entry.
#
# The filesystem shrinks first, then the partition: whatever stops this in between leaves a
# filesystem in a partition that is too large, which Linux starts from as usual.

export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C
LOG=/run/space.log

restart() {
    save_log
    echo "The PC restarts in 10 seconds"
    sleep 10
    sync
    echo b > /proc/sysrq-trigger
    sleep 60
}

say() { echo "== $*" | tee -a $LOG; }

stop() {
    say "$*"
    restart
}

# Shows what a command prints and keeps it for the log
run() {
    echo "+ $*" >> $LOG
    "$@" 2>&1 | tee -a $LOG
    return "${PIPESTATUS[0]}"
}

by_partuuid() {
    local _
    for _ in {1..60}; do
        if [ -b "/dev/disk/by-partuuid/$1" ]; then
            readlink -f "/dev/disk/by-partuuid/$1"
            return
        fi
        sleep 0.5
    done
    return 1
}

mount_esp() { mkdir -p /run/esp && mount -t vfat "$esp" /run/esp; }

save_log() {
    if [ -n "$esp" ] && mount_esp; then
        # Without the progress bars
        sed 's/.*[\x08\r]//' $LOG > "/run/esp/$SPACE_LOG"
        umount /run/esp
    fi
}

partition() { cat "/sys/class/block/${part##*/}/$1"; }

# The partition is what the numbers were computed for, $1 sectors long
is_partition() {
    [ "$(partition start)" = "$START" ] && [ "$(partition size)" = "$1" ] &&
        [ "$(blkid -p -s UUID -o value "$part")" = "$UUID" ] && [ "$(blkid -p -s TYPE -o value "$part")" = ext4 ]
}

# Sectors of the filesystem
filesystem_size() {
    dumpe2fs -h "$part" 2>/dev/null | awk '/^Block count:/ { n = $3 } /^Block size:/ { b = $3 } END { printf "%d", n * b / 512 }'
}

mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev 2>/dev/null
mount -t tmpfs tmpfs /run
mount -t efivarfs efivarfs /sys/firmware/efi/efivars 2>/dev/null
exec </dev/null >/dev/console 2>&1
trap restart EXIT
. /etc/myos-disk-space.conf

echo
say "MyOS: making free space on the disk. DO NOT TURN THE PC OFF"
if [ -x /usr/lib/systemd/systemd-udevd ]; then
    /usr/lib/systemd/systemd-udevd --daemon
else
    /lib/systemd/systemd-udevd --daemon
fi
udevadm trigger --type=subsystems --action=add
udevadm trigger --type=devices --action=add
udevadm settle --timeout=60

# First of all this start must not repeat, whatever the firmware does with the boot entry
esp=$(by_partuuid "$ESP") || stop "Nothing was changed: the EFI partition was not found"
mount_esp || stop "Nothing was changed: cannot mount the EFI partition"
for file in $SPACE_FILES; do
    rm -f "/run/esp/$file" || stop "Nothing was changed: cannot write to the EFI partition"
done
umount /run/esp
for number in $(efibootmgr | sed -n "s/^Boot\([0-9A-F]\{4\}\)[* ] $SPACE_LABEL.*/\1/p"); do
    efibootmgr -q -b "$number" -B
done
[ -z "$NEXT" ] || efibootmgr -q -n "$NEXT"

part=$(by_partuuid "$LINUX") || stop "Nothing was changed: the partition of Linux was not found"
# It would read the partition table again by itself, at the same time as we do
udevadm control --exit
disk=$(readlink -f "/sys/class/block/${part##*/}/..")
disk=/dev/${disk##*/}
number=$(partition partition)
is_partition "$OLD" || stop "Nothing was changed: $part is not as it was"
! blkid | grep -q swsuspend || stop "Nothing was changed: Linux is hibernated"
sfdisk --dump "$disk" > /run/table || stop "Nothing was changed: cannot read the partition table"
echo "Partition table before:" >> $LOG
cat /run/table >> $LOG

say "Checking the filesystem of $part"
run e2fsck -f -p -C 0 "$part"
[ $? -le 1 ] || stop "The size was not changed: e2fsck found errors it does not repair by itself"

say "Shrinking the filesystem of $part. DO NOT TURN THE PC OFF"
run resize2fs -p "$part" "${NEW}s" || stop "The partition was not changed: resize2fs failed"
say "Checking the filesystem again"
run e2fsck -f -p -C 0 "$part"
[ $? -le 1 ] || stop "The partition was not changed: e2fsck found errors"
size=$(filesystem_size)
[ "$size" -gt 0 ] && [ "$size" -le "$NEW" ] || stop "The partition was not changed: the filesystem has $size sectors, not $NEW"
sync

say "Shrinking the partition $part"
if ! { echo "start=$START, size=$NEW" | run sfdisk --no-reread --no-tell-kernel -N "$number" "$disk"; } ||
   ! run partx -u --nr "$number" "$disk" || ! is_partition "$NEW" ||
   [ "$(sfdisk --part-uuid "$disk" "$number" | tr A-F a-f)" != "$LINUX" ]; then
    run sfdisk --no-reread "$disk" < /run/table
    stop "The old partition table was written back"
fi
run e2fsck -f -n "$part"
stop "Done: $part is smaller now. In Linux: make disk-init"
