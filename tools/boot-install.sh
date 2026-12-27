#!/bin/bash
# Make the MyOS loader the first boot entry of this PC, or take it away again. Only the loader
# goes onto the EFI partition of the running Linux: MyOS itself stays on its USB drive.
# Other loaders (GRUB, Windows) and their boot entries are neither changed nor removed.
# Usage: tools/boot-install.sh install | remove     ESP=/boot/efi: another EFI partition

set -e

EFI_LOADER=${EFI_LOADER:-build/uefi/x86_64-unknown-uefi/release/BOOTX64.efi}
LABEL="MyOS boot menu"
# systems.rs knows this path too
FILE=EFI/MyOS/MYOSX64.EFI
MENU=EFI/MyOS/MENU.CFG
EFI_PATH="\\${FILE//\//\\}"
ESP_GUID=c12a7328-f81f-11d2-ba4b-00a0c93ec93b
SECURE_BOOT=/sys/firmware/efi/efivars/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c

die() { echo "boot: $*" >&2; exit 1; }

# A command as root: directly when we are root, else through sudo
as_root() {
    if [ "$(id -u)" = 0 ]; then "$@"; else sudo "$@"; fi
}

field() { lsblk -dno "$1" "$2" 2>/dev/null | head -1 | tr -d ' '; }

check_firmware() {
    [ -d /sys/firmware/efi ] || die "this Linux was not started through UEFI"
    command -v efibootmgr >/dev/null || die "efibootmgr not found"
}

# Sets ESP (where it is mounted), PART and DISK
find_esp() {
    local dir
    for dir in ${ESP:-/boot/efi /efi /boot}; do
        # Looking into it mounts it when systemd does that on demand
        as_root ls "$dir" >/dev/null 2>&1 || continue
        PART=$(findmnt -nro SOURCE -t vfat --mountpoint "$dir" | tail -1)
        if [ -n "$PART" ] && [ "$(field PARTTYPE "$PART" | tr A-F a-f)" = "$ESP_GUID" ]; then
            ESP=$dir
            DISK=$(field PKNAME "$PART")
            [ -n "$DISK" ] || die "$PART is not a partition of a plain disk"
            DISK=/dev/$DISK
            return
        fi
    done
    die "no mounted EFI partition found (name it with ESP=/boot/efi)"
}

# The numbers of our boot entries on this partition
own_entries() {
    local guid
    guid=$(field PARTUUID "$PART")
    efibootmgr -v | tr a-z A-Z | grep -F "$(printf '%s' "$EFI_PATH" | tr a-z A-Z)" |
        grep -F "$(printf '%s' "$guid" | tr a-z A-Z)" | sed -n 's/^BOOT\([0-9A-F]\{4\}\).*/\1/p'
}

boot_order() { efibootmgr | sed -n 's/^BootOrder: *//p'; }

title_of() { efibootmgr | sed -n "s/^Boot$1[* ] *\([^	]*\).*/\1/p" | sed 's/ *\(HD\|PciRoot\|VenHw\|BBS\)(.*//'; }

# An installed system, not a drive or the network
is_system() { efibootmgr -v | grep -i "^Boot$1" | grep -iv 'BOOTX64\.EFI' | grep -q 'HD(.*\\'; }

# The system that starts now: the one that runs, or the first one if this Linux was started
# through another entry (a MyOS USB drive)
current_system() {
    local number
    for number in $(efibootmgr | sed -n 's/^BootCurrent: *//p') $(echo "$1" | tr , ' '); do
        if echo ",$1," | grep -qi ",$number," && is_system "$number"; then
            title_of "$number"
            return
        fi
    done
}

show_order() {
    local number
    for number in $(echo "$1" | tr , ' '); do
        echo "    $number  $(title_of "$number")"
    done
}

confirm() {
    local answer
    read -r -p "Type yes to continue: " answer
    [ "$answer" = yes ] || die "cancelled, nothing was changed"
}

cmd_install() {
    local own order rest default= stage new
    check_firmware
    [ -f "$EFI_LOADER" ] || die "$EFI_LOADER not found: run make first"
    if [ -r "$SECURE_BOOT" ] && [ "$(od -An -tu1 -j4 -N1 "$SECURE_BOOT" | tr -d ' ')" = 1 ]; then
        die "Secure Boot is on and the loader is not signed: turn it off in the firmware settings first"
    fi
    find_esp
    own=$(own_entries | head -1)
    order=$(boot_order)
    rest=$(echo "$order" | tr , '\n' | grep -vix "${own:-none}" | paste -sd, -)

    echo "The MyOS boot menu becomes the first boot entry of this PC:"
    echo "  - copy the loader to $ESP/$FILE ($PART)"
    if ! as_root test -f "$ESP/$MENU"; then
        # What starts by itself now also does so in the menu, whether it is a kernel from
        # loader/entries (Fedora Linux 43...) or the entry of its own loader (Fedora)
        default=$(current_system "$rest")
        [ -z "$default" ] || echo "  - write $ESP/$MENU: $default starts after 5 seconds"
    fi
    [ -n "$own" ] && echo "  - put its boot entry $own first" || echo "  - make a boot entry for it"
    echo "Boot order after that:"
    echo "    ${own:-new }  $LABEL"
    show_order "$rest"
    echo "The other loaders and their entries stay. If the menu fails, choose one of them in the"
    echo "boot menu of the firmware. To undo this: make boot-remove"
    confirm

    stage=$(mktemp -d)
    trap 'rm -rf "$stage"' EXIT
    as_root mkdir -p "$ESP/EFI/MyOS"
    # Whole or not at all, also when the partition is full
    as_root cp "$EFI_LOADER" "$ESP/$FILE.new" && as_root cmp "$EFI_LOADER" "$ESP/$FILE.new" ||
        { as_root rm -f "$ESP/$FILE.new"; die "cannot copy the loader, the boot entries were not changed"; }
    as_root mv -f "$ESP/$FILE.new" "$ESP/$FILE"
    if [ -n "$default" ]; then
        printf 'timeout=5\ndefault=%s*\n' "$default" > "$stage/menu.cfg"
        as_root cp "$stage/menu.cfg" "$ESP/$MENU"
    fi
    sync
    if [ -z "$own" ]; then
        as_root efibootmgr -q -C -d "$DISK" -p "$(cat "/sys/class/block/${PART##*/}/partition")" -L "$LABEL" -l "$EFI_PATH"
        own=$(own_entries | head -1)
        [ -n "$own" ] || die "the firmware did not keep the new boot entry; the boot order was not changed"
    fi
    as_root efibootmgr -q -o "$own${rest:+,$rest}"
    # Some firmware changes the order at every start. The loader then keeps itself first in
    # the same way (stay_first in systems.rs), but it has to run once
    as_root efibootmgr -q -n "$own"
    new=$(boot_order)
    [ "${new%%,*}" = "$own" ] || die "the firmware did not take the new boot order: choose $LABEL in its settings"
    echo "== Done: $LABEL is boot entry $own and starts first"
}

cmd_remove() {
    local own number file
    check_firmware
    find_esp
    own=$(own_entries)
    echo "The MyOS boot menu is removed from this PC:"
    for number in $own; do
        echo "  - boot entry $number  $(title_of "$number")"
    done
    for file in "$FILE" "$MENU"; do
        ! as_root test -f "$ESP/$file" || echo "  - $ESP/$file"
    done
    echo "Boot order after that:"
    show_order "$(boot_order | tr , '\n' | grep -vixF "${own:-none}" | paste -sd, -)"
    confirm
    # The firmware takes it out of the boot order as well
    for number in $own; do
        [ "$(efibootmgr | sed -n 's/^BootNext: *//p')" != "$number" ] || as_root efibootmgr -q -N
        as_root efibootmgr -q -b "$number" -B
    done
    as_root rm -f "$ESP/$FILE" "$ESP/$MENU"
    as_root rmdir "$ESP/EFI/MyOS" 2>/dev/null || true
    echo "== Done: this PC starts as before"
}

case "$1" in
    install) cmd_install ;;
    remove)  cmd_remove ;;
    *)       echo "Usage: [ESP=/boot/efi] $0 install | remove"; exit 1 ;;
esac
