# Functions shared by the scripts that write to a disk: usb.sh, boot-install.sh and
# disk-install.sh. The script sets ME, its name in the messages.

KERNEL_BIN=${KERNEL_BIN:-build/kernel/kernel.bin}
EFI_LOADER=${EFI_LOADER:-build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi}

die() { echo "$ME: $*" >&2; exit 1; }

# A command as root: directly when we are root, else through sudo
as_root() {
    if [ "$(id -u)" = 0 ]; then "$@"; else sudo "$@"; fi
}

field() { lsblk -dno "$1" "$2" 2>/dev/null | head -1 | tr -d ' '; }

# Where a partition is mounted (empty: nowhere)
mountpoint_of() { findmnt -no TARGET -S "$1" 2>/dev/null | head -1; }

confirm() {
    local answer
    read -r -p "Type yes to continue: " answer
    [ "$answer" = yes ] || die "cancelled, nothing was changed"
}

# The only partition of disk $1 with label $2 and one of the type GUIDs $3...
find_partition_by_role() {
    local disk=$1 label=$2
    shift 2
    lsblk -lnpo NAME,PARTTYPE,PARTLABEL "$disk" |
        awk -v types=" $* " -v label="$label" '
            index(tolower(types), " " tolower($2) " ") && $3 == label { found = $1; count++ }
            END { if (count == 1) print found; else exit 1 }
        '
}

# --- The PC that runs this ----------------------------------------------------

check_firmware() {
    [ -d /sys/firmware/efi ] || die "this Linux was not started through UEFI"
    command -v efibootmgr >/dev/null || die "efibootmgr not found"
}

secure_boot() {
    local variable=/sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c
    [ -r "$variable" ] && [ "$(od -An -tu1 -j4 -N1 "$variable" | tr -d ' ')" = 1 ]
}

# The EFI partition of the running Linux: sets ESP (where it is mounted), PART and DISK
find_system_esp() {
    local dir
    for dir in ${ESP:-/boot/efi /efi /boot}; do
        # Looking into it mounts it when systemd does that on demand
        as_root ls "$dir" >/dev/null 2>&1 || continue
        PART=$(findmnt -nro SOURCE -t vfat --mountpoint "$dir" | tail -1)
        if [ -n "$PART" ] && [ "$(field PARTTYPE "$PART" | tr A-F a-f)" = c12a7328-f81f-11d2-ba4b-00a0c93ec93b ]; then
            ESP=$dir
            DISK=$(field PKNAME "$PART")
            [ -n "$DISK" ] || die "$PART is not a partition of a plain disk"
            DISK=/dev/$DISK
            return
        fi
    done
    die "no mounted EFI partition found (name it with ESP=/boot/efi)"
}

# Copies file $1 to $2 on that EFI partition: whole or not at all, also when it is full
copy_to_esp() {
    as_root mkdir -p "$(dirname "$ESP/$2")"
    if as_root cp "$1" "$ESP/$2.new" && as_root cmp "$1" "$ESP/$2.new"; then
        as_root mv -f "$ESP/$2.new" "$ESP/$2"
    else
        as_root rm -f "$ESP/$2.new"
        return 1
    fi
}

check_files() {
    command -v rsync >/dev/null || die "rsync not found: install rsync to copy the system"
    for f in "$KERNEL_BIN" "$EFI_LOADER" build/bin/system/bin/ls build/bin/system/core/init system/core/init/init.cfg system/services/netd/dns.cfg; do
        [ -f "$f" ] || die "$f not found: run make first"
    done
}

# --- Copying the system -------------------------------------------------------

MNT=
UNMOUNT=

# Mounts partition $1 with filesystem $2 (if it isn't mounted yet): sets MNT.
# A partition that was already mounted (by the user, the file manager) stays
# mounted afterwards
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
    MNT=$(mktemp -d /tmp/myos-disk.XXXXXX)
    local options=()
    # ext4 keeps the owners itself: take_files
    [ "$2" = ext4 ] || options=(-o uid="$(id -u)",gid="$(id -g)")
    as_root mount -t "$2" "${options[@]}" "$1" "$MNT" ||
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

# ext4: everything on the root partition belongs to the user who runs this, so
# that the file manager can write there. MyOS doesn't look at owners, and what it
# creates gets the owner of the directory. -h: never the target of a link
take_files() {
    local uid gid
    uid=$(id -u) gid=$(id -g)
    if [ "$uid" = 0 ]; then
        uid=${SUDO_UID:-0} gid=${SUDO_GID:-0}
    fi
    if [ -n "$(find "$MNT" \( ! -uid "$uid" -o ! -gid "$gid" \) -print -quit 2>/dev/null)" ]; then
        as_root chown -hR "$uid:$gid" "$MNT"
    fi
}

copy_partition() (
    local part=$1 fs=$2 source=$3 role=${4-} run=as_root
    mount_part "$part" "$fs"
    trap 'unmount_part' EXIT
    echo "== Copying to $part ($MNT)"
    if [ "$fs" = ext4 ]; then
        take_files
    fi
    if [ -w "$MNT" ]; then
        run=
    fi
    if [ "$role" = root ]; then
        $run env MYOS_PROGRAMS="$MYOS_PROGRAMS" bash tools/migrate-root.sh "$MNT" || exit 1
        sh tools/stage-fonts.sh "$source" "$MNT"
        # Update the programs while keeping the wallpaper setting on the USB.
        if [ -f "$MNT/config/shell/shell.cfg" ]; then
            rm -f -- "$source/config/shell/shell.cfg" || exit 1
        fi
    fi
    $run rsync -rltc --modify-window=2 "$source/" "$MNT/"
    # Again for new files when all of this runs as root (sudo make usb)
    if [ "$fs" = ext4 ]; then
        take_files
    fi
)
