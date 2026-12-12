#!/bin/sh
# make test-usb (part 2): the system boots from a USB drive as its root filesystem.
# The autotest image goes on a usb-storage drive (xHCI) whose GRUB passes
# root=UUID=<its own FAT serial> (as tools/usb.sh does); a SATA/IDE disk with the
# same programs is plugged in too and must not become the root. systest runs from the drive.
set -e
IMG=build/test-usb-root.img
LOG=build/test-usb-root.log
CODE=$(ls /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd 2>/dev/null | head -n 1)
VARS=$(ls /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd 2>/dev/null | head -n 1)
[ -n "$CODE" ] && [ -n "$VARS" ] || { echo "UEFI firmware (OVMF) not found"; exit 1; }
GRUB_CFG=tests/grub-autotest.cfg bash make-disk.sh $IMG >/dev/null
UUID=$(blkid -p -O 1048576 -o value -s UUID $IMG)
sed "s|^\([[:space:]]*multiboot2 /boot/kernel.bin\)\(.*\)$|\1 root=UUID=$UUID\2|" tests/grub-autotest.cfg > build/grub-usb-root.cfg
mcopy -o -i $IMG@@1M build/grub-usb-root.cfg ::boot/grub/grub.cfg
cp build/test.img build/test-usb-root-hda.img
cp "$VARS" build/test-usb-root-vars.fd
timeout ${TEST_TIMEOUT:-180} ${QEMU:-qemu-system-x86_64} -m 256 -smp 2 -display none -no-reboot \
    -drive if=pflash,format=raw,readonly=on,file=$CODE -drive if=pflash,format=raw,file=build/test-usb-root-vars.fd \
    -drive file=build/test-usb-root-hda.img,format=raw \
    -device qemu-xhci,id=xhci -drive if=none,id=root,file=$IMG,format=raw \
    -device usb-storage,bus=xhci.0,drive=root,bootindex=0 -serial file:$LOG || true
grep -aE "Root filesystem|failed|BUG:|PANIC" $LOG | head -n 5
if grep -aq "^Root filesystem: usb0" $LOG && grep -aq "^0 tests failed" $LOG && grep -aq "init: power off" $LOG &&
   ! grep -aq "BUG:" $LOG; then
    echo "usb root test: passed (root=UUID=$UUID)"
    exit 0
fi
echo "usb root test: FAILED (see $LOG)"
exit 1
