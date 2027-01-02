#!/bin/sh
# Boots an image in QEMU (no window, serial on stdout), init (mode
# "autotest" of /config/init/init.cfg) runs systest and powers off. Passes if systest
# reports "systest: 0 failed".
# With a CPU count > 1 QEMU gets that many CPUs and the kernel
# must report all of them started ("SMP: N of N CPUs running").
# Usage: test/run-test.sh image [cpus]
# TEST_NAME: for the names of its files, when several run at once (test/run.py).
IMG=$1
CPUS=${2:-1}
NAME=${TEST_NAME:-systest}-smp$CPUS
LOG=build/test-$NAME.log
QEMU=${QEMU:-qemu-system-x86_64}
if [ "$CPUS" -gt 255 ]; then
    QEMU_MACHINE=${QEMU_MACHINE:-q35}
fi
# max: RDRAND/RDSEED seed the kernel CRNG (QEMU_CPU=qemu64 tests the CPU jitter path)
set -- -cpu "${QEMU_CPU:-max}"
CODE=$(ls /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd 2>/dev/null | head -n 1)
VARS=$(ls /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd 2>/dev/null | head -n 1)
if [ -z "$CODE" ] || [ -z "$VARS" ]; then
    echo "UEFI firmware (OVMF) not found"
    exit 1
fi
cp "$VARS" build/test-vars-$NAME.fd
set -- "$@" -drive "if=pflash,format=raw,readonly=on,file=$CODE" \
    -drive "if=pflash,format=raw,file=build/test-vars-$NAME.fd"
# intel-hda: a sound card nobody hears (system/tests/devtest/audio.c)
# edu: the device of the driver in user space (system/drivers/edu)
RUN=build/test-run-$NAME.img
cp "$IMG" $RUN
set -- "$@" -drive file=$RUN,format=raw,if=none,id=disk -device nvme,drive=disk,serial=TEST
# QEMU_IOMMU=amd-iommu: all the devices with DMA behind it. They sit on the root bus:
# the IOMMU of QEMU 8 mixes up the requesters behind a root port
if [ -n "$QEMU_IOMMU" ]; then
    QEMU_MACHINE=q35,kernel-irqchip=split
    truncate -s 16M build/test-disk-$NAME.img
    set -- -device "$QEMU_IOMMU" "$@" -netdev user,id=net -device e1000e,netdev=net \
        -drive "file=build/test-disk-$NAME.img,format=raw,if=none,id=sata,file.locking=off" -device ide-hd,drive=sata,bus=ide.0 \
        -device qemu-xhci,id=usb -drive "file=build/test-disk-$NAME.img,format=raw,if=none,id=stick,readonly=on,file.locking=off" \
        -device usb-storage,drive=stick,bus=usb.0
fi
timeout ${TEST_TIMEOUT:-180} $QEMU -machine "${QEMU_MACHINE:-pc}" -m "${TEST_MEMORY:-256}" \
    -smp "${QEMU_SMP:-$CPUS}" -display none -no-reboot "$@" \
    -audiodev none,id=snd -device intel-hda -device hda-output,audiodev=snd \
    -device edu -serial file:$LOG
STATUS=$?
if [ $STATUS = 124 ]; then
    echo "test: QEMU did not stop in time (see $LOG)"
fi
grep -aE "FAIL|PANIC|BUG:|SMP:|NOT in step|no program|no group|: [0-9]+ failed" "$LOG" | head -n 20
if [ "$CPUS" -gt 1 ] && ! grep -q "^SMP: $CPUS of $CPUS CPUs running" "$LOG"; then
    echo "test ($CPUS CPUs): not all the CPUs started (see $LOG)"
    exit 1
fi
if [ -n "$QEMU_IOMMU" ]; then
    grep -aE "^iommu: AMD event|DMA backend=direct|direct DMA reason" "$LOG" | head -n 20
    # NVMe, SATA, USB, sound and network, none of them with direct DMA or a refused access
    if [ "$(grep -ac "DMA backend=IOMMU" "$LOG")" -lt 5 ] || grep -aqE "^iommu: AMD event|DMA backend=direct" "$LOG"; then
        echo "test: not every device works through the IOMMU (see $LOG)"
        exit 1
    fi
fi
# A kernel "BUG:" report (e.g. this_cpu() with preemption on) fails the test too
if grep -q "^systest: 0 failed" "$LOG" && grep -q "init: power off" "$LOG" && ! grep -q "BUG:" "$LOG"; then
    echo "test ($CPUS CPUs): passed"
    exit 0
fi
echo "test: FAILED (see $LOG)"
exit 1
