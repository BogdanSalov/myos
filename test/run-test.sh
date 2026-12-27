#!/bin/sh
# Boots an image in QEMU (no window, serial on stdout), init (mode
# "autotest" of /config/init/init.cfg) runs systest and powers off. Passes if systest
# reports "0 tests failed".
# With a CPU count > 1 QEMU gets that many CPUs and the kernel
# must report all of them started ("SMP: N of N CPUs running").
# Usage: test/run-test.sh image [uefi|bios] [cpus]   (the disk images boot only with UEFI)
# TEST_NAME: for the names of its files, when several run at once (test/run.py).
# TEST_DISK: nvme (the fastest in QEMU without KVM) or ide.
IMG=$1
FW=${2:-uefi}
CPUS=${3:-1}
NAME=${TEST_NAME:-$FW}-smp$CPUS
LOG=build/test-$NAME.log
QEMU=${QEMU:-qemu-system-x86_64}
if [ "$CPUS" -gt 255 ]; then
    QEMU_MACHINE=${QEMU_MACHINE:-q35}
fi
# max: RDRAND/RDSEED seed the kernel CRNG (QEMU_CPU=qemu64 tests the CPU jitter path)
set -- -cpu "${QEMU_CPU:-max}"
if [ "$FW" = uefi ]; then
    CODE=$(ls /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd 2>/dev/null | head -n 1)
    VARS=$(ls /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd 2>/dev/null | head -n 1)
    if [ -z "$CODE" ] || [ -z "$VARS" ]; then
        echo "UEFI firmware (OVMF) not found"
        exit 1
    fi
    cp "$VARS" build/test-vars-$NAME.fd
    set -- "$@" -drive "if=pflash,format=raw,readonly=on,file=$CODE" \
        -drive "if=pflash,format=raw,file=build/test-vars-$NAME.fd"
fi
# intel-hda: a sound card nobody hears (system/tests/systest/audio.c)
# edu: the device of the driver in user space (system/drivers/edu)
RUN=build/test-run-$NAME.img
cp "$IMG" $RUN
if [ "${TEST_DISK:-nvme}" = nvme ]; then
    set -- "$@" -drive file=$RUN,format=raw,if=none,id=disk -device nvme,drive=disk,serial=TEST
else
    set -- "$@" -drive file=$RUN,format=raw
fi
timeout ${TEST_TIMEOUT:-180} $QEMU -machine "${QEMU_MACHINE:-pc}" -m "${TEST_MEMORY:-256}" \
    -smp "${QEMU_SMP:-$CPUS}" -display none -no-reboot "$@" \
    -audiodev none,id=snd -device intel-hda -device hda-output,audiodev=snd \
    -device edu -serial file:$LOG
STATUS=$?
if [ $STATUS = 124 ]; then
    echo "test ($FW): QEMU did not stop in time (see $LOG)"
fi
grep -aE "failed|FAIL|PANIC|BUG:|SMP:|not in step|NOT in step|not all of these|^The groups:" "$LOG" | head -n 20
if [ "$CPUS" -gt 1 ] && ! grep -q "^SMP: $CPUS of $CPUS CPUs running" "$LOG"; then
    echo "test ($FW, $CPUS CPUs): not all the CPUs started (see $LOG)"
    exit 1
fi
# A kernel "BUG:" report (e.g. this_cpu() with preemption on) fails the test too
if grep -q "^0 tests failed" "$LOG" && grep -q "init: power off" "$LOG" && ! grep -q "BUG:" "$LOG"; then
    echo "test ($FW$([ "$CPUS" -gt 1 ] && echo ", $CPUS CPUs")): passed"
    exit 0
fi
echo "test ($FW): FAILED (see $LOG)"
exit 1
