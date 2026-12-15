#!/bin/sh
# Run the exact same GUI client benchmark once with each compositor renderer.
set -eu
BASELINE_IMG=${1:-build/test-gui-baseline.img}
OPTIMIZED_IMG=${2:-build/test-gui-optimized.img}
BASELINE_LOG=build/test-gui-baseline.log
OPTIMIZED_LOG=build/test-gui-optimized.log

sh tests/gui-e2e-test.sh "$BASELINE_IMG" baseline
sh tests/gui-e2e-test.sh "$OPTIMIZED_IMG" optimized

stats_line() {
    grep "compositor: stats final renderer=$1 " "$2" | tail -n 1
}
metric() {
    printf '%s\n' "$1" | sed -n "s/.* $2=\\([0-9][0-9]*\\).*/\\1/p"
}
BASELINE=$(stats_line baseline "$BASELINE_LOG")
OPTIMIZED=$(stats_line optimized "$OPTIMIZED_LOG")
[ -n "$BASELINE" ] && [ -n "$OPTIMIZED" ] || {
    echo "COMPOSITOR-AB: missing final telemetry"
    exit 1
}

B_FRAMES=$(metric "$BASELINE" frames)
O_FRAMES=$(metric "$OPTIMIZED" frames)
B_RENDER=$(metric "$BASELINE" render_ms_avg)
O_RENDER=$(metric "$OPTIMIZED" render_ms_avg)
B_PIXELS=$(metric "$BASELINE" pixels)
O_PIXELS=$(metric "$OPTIMIZED" pixels)
B_BYTES=$(metric "$BASELINE" bytes)
O_BYTES=$(metric "$OPTIMIZED" bytes)
O_SAVED=$(metric "$OPTIMIZED" partial_saved_pixels)

for value in "$B_FRAMES" "$O_FRAMES" "$B_RENDER" "$O_RENDER" "$B_PIXELS" "$O_PIXELS" "$B_BYTES" "$O_BYTES" "$O_SAVED"; do
    [ -n "$value" ] || {
        echo "COMPOSITOR-AB: invalid telemetry"
        exit 1
    }
done
[ "$O_SAVED" -gt 0 ] || {
    echo "COMPOSITOR-AB: optimized mode did not save any pixels"
    exit 1
}
[ "$B_FRAMES" -ge 3 ] && [ "$O_FRAMES" -ge 3 ] || {
    echo "COMPOSITOR-AB: insufficient frames for comparison"
    exit 1
}
# Normalize totals by completed frames: QEMU TCG can produce different
# frame counts even with the same scripted GUI workload.
[ $((O_PIXELS * B_FRAMES)) -lt $((B_PIXELS * O_FRAMES)) ] &&
[ $((O_BYTES * B_FRAMES)) -lt $((B_BYTES * O_FRAMES)) ] || {
    echo "COMPOSITOR-AB: optimized mode did not reduce framebuffer work per frame"
    exit 1
}

if [ "$O_RENDER" -gt 0 ]; then
    SPEEDUP=$(awk -v b="$B_RENDER" -v o="$O_RENDER" 'BEGIN { printf "%.2fx", b / o }')
else
    SPEEDUP="n/a"
fi

echo "COMPOSITOR-AB: same GUI workload (frame counts may vary under QEMU TCG)"
echo "COMPOSITOR-AB: baseline  frames=$B_FRAMES render_ms_avg=$B_RENDER pixels=$B_PIXELS bytes=$B_BYTES"
echo "COMPOSITOR-AB: optimized frames=$O_FRAMES render_ms_avg=$O_RENDER pixels=$O_PIXELS bytes=$O_BYTES partial_saved_pixels=$O_SAVED"
echo "COMPOSITOR-AB: average render-time ratio baseline/optimized=$SPEEDUP"
echo "COMPOSITOR-AB: PASS"
