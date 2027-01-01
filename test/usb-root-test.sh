#!/bin/sh
# The system boots from a USB drive as its root filesystem.
# The autotest image goes on a usb-storage drive (xHCI) whose EFI loader passes
# root=UUID=<its own FAT serial> (as tools/usb.sh does); an NVMe disk with the
# same programs is plugged in too and must not become the root. systest runs from the drive.
set -e
IMG=build/test-usb-root.img
LOG=build/test-usb-root.log
CODE=$(ls /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd 2>/dev/null | head -n 1)
VARS=$(ls /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd 2>/dev/null | head -n 1)
[ -n "$CODE" ] && [ -n "$VARS" ] || { echo "UEFI firmware (OVMF) not found"; exit 1; }
# Only the tests that use the disk: the rest is the same from any root
BOOT_ARGS="autotest systest=fstest;proctest:spawn,exec;memtest:mmap;libtest:dynamic" bash tools/make-disk.sh "$IMG" >/dev/null
. tools/disk-layout.sh
UUID=$(blkid -p -O "$((ROOT_START * 512))" -o value -s UUID "$IMG")
bash tools/make-disk.sh build/test-usb-root-nvme.img >/dev/null
cp "$VARS" build/test-usb-root-vars.fd
timeout ${TEST_TIMEOUT:-180} ${QEMU:-qemu-system-x86_64} -machine q35 -device intel-iommu,aw-bits=48,caching-mode=on -m 256 -smp 2 -display none -no-reboot \
    -drive if=pflash,format=raw,readonly=on,file=$CODE -drive if=pflash,format=raw,file=build/test-usb-root-vars.fd \
    -drive file=build/test-usb-root-nvme.img,format=raw,if=none,id=disk -device nvme,drive=disk,serial=TEST \
    -device qemu-xhci,id=xhci -drive if=none,id=root,file=$IMG,format=raw \
    -device usb-storage,bus=xhci.0,drive=root,bootindex=0 -serial file:$LOG || true
grep -aE "Root filesystem|failed|BUG:|PANIC" $LOG | head -n 5
if grep -aq "^Root filesystem: usb0" $LOG && grep -aq "^systest: 0 failed" $LOG && grep -aq "init: power off" $LOG &&
   ! grep -aq "BUG:" $LOG; then
    echo "usb root test: passed (root=UUID=$UUID)"
    exit 0
fi
echo "usb root test: FAILED (see $LOG)"
exit 1
