#!/bin/bash
# Host regression: update an existing root without requiring a disk or firmware.
set -eu
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
mkdir -p "$root/config/firmware/mediatek"
printf '%s' patch > "$root/config/firmware/mediatek/patch.bin"
bash tools/migrate-root.sh "$root"
test ! -e "$root/config/firmware"
test "$(cat "$root/system/firmware/mediatek/patch.bin")" = patch

mkdir -p "$root/config/firmware/amdgpu" "$root/config/firmware/mediatek"
printf '%s' sdma > "$root/config/firmware/amdgpu/sdma.bin"
printf '%s' old > "$root/config/firmware/mediatek/patch.bin"
bash tools/migrate-root.sh "$root"
test ! -e "$root/config/firmware"
test "$(cat "$root/system/firmware/mediatek/patch.bin")" = patch
test "$(cat "$root/system/firmware/amdgpu/sdma.bin")" = sdma
bash tools/migrate-root.sh "$root"
test "$(cat "$root/system/firmware/amdgpu/sdma.bin")" = sdma
echo "firmware migration test: passed"
