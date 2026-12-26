#!/bin/bash
# The ext4 core (kernel/fs/ext4/) on the host: random operations compared with a
# model, power cuts at random writes, and e2fsck after each. As root (loop
# mounts) also against the ext4 of Linux, in both directions.
# Usage: test/ext4-test.sh [seeds]   (default 2; each adds about 10 s of one CPU)
set -u
cd "$(dirname "$0")/.."
SEEDS=${1:-2}
command -v mkfs.ext4 >/dev/null || { echo "mkfs.ext4 not found (e2fsprogs)"; exit 1; }
export TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -Ikernel/fs/ext4 test/ext4-test.c kernel/fs/ext4/*.c -o "$TMP/ext4-test" || exit 1

fail() {
    echo "ext4-test: FAILED: $1"
    tail -n 15 "$2"
    exit 1
}

# mode seed size mkfs-options
one() {
    local mode=$1 seed=$2 size=$3 img log ops n
    shift 3
    img=$(mktemp "$TMP/XXXXXX.img") log=$img.log
    truncate -s "$size" "$img"
    mkfs.ext4 -q "$@" "$img" > "$log" 2>&1 || fail "mkfs.ext4 $*" "$log"
    if [ "$mode" = work ]; then
        "$TMP/ext4-test" work "$img" "$seed" 5000 >> "$log" 2>&1 || fail "work, seed $seed, $*" "$log"
    else
        n=$("$TMP/ext4-test" crash "$img" "$seed" 1500 2>> "$log") || fail "crash, seed $seed, $*" "$log"
        # What e2fsck makes of it (1: it replayed the journal and freed orphans)
        cp "$img" "$img.2"
        e2fsck -fp "$img.2" >> "$log" 2>&1
        [ $? -le 1 ] || fail "e2fsck after a crash, seed $seed, $*" "$log"
        "$TMP/ext4-test" after "$img" "$seed" "$n" >> "$log" 2>&1 || fail "recovery, seed $seed, $*" "$log"
    fi
    e2fsck -fn "$img" >> "$log" 2>&1 || fail "e2fsck ($mode), seed $seed, $*" "$log"
    rm -f "$img" "$img.2" "$log"
}
export -f one fail

{
    for s in $(seq "$SEEDS"); do
        echo "work $s 200M"
        echo "work $s 40M"                      # it fills up
        echo "work $s 100M -b 1024"             # deep trees, small journal
        echo "work $s 100M -I 128 -O ^metadata_csum,uninit_bg,^64bit,^orphan_file,^flex_bg"
        for k in $(seq 1 15); do
            echo "crash $((s * 100 + k)) 60M"
            echo "crash $((s * 100 + k)) 40M -b 1024"
        done
    done
} | xargs -P "$(nproc)" -I{} bash -c 'one {} || exit 255' || exit 1
echo "ext4-test: random operations and power cuts: passed"

# ---- Linux ----

mkdir "$TMP/mnt"
truncate -s 300M "$TMP/linux.img"
mkfs.ext4 -q "$TMP/linux.img"
if ! mount -o loop "$TMP/linux.img" "$TMP/mnt" 2> /dev/null; then
    echo "ext4-test: no loop mounts here, the check against Linux was skipped"
    exit 0
fi
trap 'umount "$TMP/mnt" "$TMP/mnt2" 2> /dev/null; rm -rf "$TMP"' EXIT
log=$TMP/linux.log
# A tree with an index of names, fragments, holes and preallocated blocks
mkdir "$TMP/mnt/many" "$TMP/mnt/files"
(cd "$TMP/mnt/many" && seq -f "a rather long name to fill the directory %g" 1 20000 | xargs -d '\n' touch)
cp -r kernel "$TMP/mnt/files/"
ln -s "files/kernel" "$TMP/mnt/short"
ln -s "$(printf '%0100d' 0)" "$TMP/mnt/long"
for i in $(seq 1 400); do
    dd if=/dev/urandom of="$TMP/mnt/files/holes" bs=4k count=1 seek=$((i * 3)) conv=notrunc status=none
done
fallocate -l 20M "$TMP/mnt/files/unwritten"
echo middle | dd of="$TMP/mnt/files/unwritten" bs=1 seek=9000000 conv=notrunc status=none
sync -f "$TMP/mnt"
# As it is on the disk now: in use, the last changes only in the journal
for i in $(seq 1 300); do echo "$i" > "$TMP/mnt/files/late-$i"; done
fsync_dir="import os,sys; f=os.open(sys.argv[1],os.O_RDONLY); os.fsync(f)"
python3 -c "$fsync_dir" "$TMP/mnt/files" && python3 -c "$fsync_dir" "$TMP/mnt/files/late-300"
cp "$TMP/linux.img" "$TMP/dirty.img"
umount "$TMP/mnt"
mkdir "$TMP/mnt2"
mount -o loop,ro "$TMP/linux.img" "$TMP/mnt2"
"$TMP/ext4-test" verify "$TMP/linux.img" "$TMP/mnt2" > "$log" 2>&1 || fail "reading what Linux wrote" "$log"
umount "$TMP/mnt2"
VERBOSE=1 "$TMP/ext4-test" after "$TMP/dirty.img" 1 > "$log" 2>&1 || fail "recovering the journal of Linux" "$log"
grep -q "journal recovered" "$log" || fail "the journal of Linux was empty" "$log"
e2fsck -fn "$TMP/dirty.img" > "$log" 2>&1 || fail "e2fsck of the journal of Linux" "$log"
# Our changes in the tree of Linux, then Linux in ours
"$TMP/ext4-test" work "$TMP/linux.img" 7 3000 > "$log" 2>&1 || fail "work after Linux" "$log"
e2fsck -fn "$TMP/linux.img" > "$log" 2>&1 || fail "e2fsck after both" "$log"
mount -o loop "$TMP/linux.img" "$TMP/mnt" || fail "Linux can't mount it" "$log"
(cp -r test "$TMP/mnt/work/" && rm -r "$TMP/mnt/many" && find "$TMP/mnt" -type f -exec cat {} + | wc -c) > "$log" 2>&1 \
    || fail "Linux can't use it" "$log"
umount "$TMP/mnt"
e2fsck -fn "$TMP/linux.img" > "$log" 2>&1 || fail "e2fsck after Linux" "$log"
echo "ext4-test: with the ext4 of Linux: passed"
