#!/bin/sh
# Boot the real seatd + compositor + GUI client stack and verify protocol progress.
set -u
IMG=${1:-build/test-gui.img}
MODE=${2:-optimized}
RENDERER=$MODE
case "$MODE" in scene-on|scene-off) RENDERER=optimized ;; esac
LOG=build/test-gui-${MODE}.log
QEMU=${QEMU:-qemu-system-x86_64}
CODE=$(ls /usr/share/edk2/ovmf/OVMF_CODE.fd /usr/share/OVMF/OVMF_CODE_4M.fd /usr/share/OVMF/OVMF_CODE.fd 2>/dev/null | head -n 1)
VARS=$(ls /usr/share/edk2/ovmf/OVMF_VARS.fd /usr/share/OVMF/OVMF_VARS_4M.fd /usr/share/OVMF/OVMF_VARS.fd 2>/dev/null | head -n 1)
if [ -z "$CODE" ] || [ -z "$VARS" ]; then
    echo "UEFI firmware (OVMF) not found"
    exit 1
fi
cp "$VARS" "build/test-gui-${MODE}-vars.fd"
RUN="build/test-gui-${MODE}-run.img"
cp "$IMG" "$RUN"
timeout ${TEST_TIMEOUT:-45} "$QEMU" -m 512 -smp 2 -display none -vga std -no-reboot \
    -drive if=pflash,format=raw,readonly=on,file="$CODE" \
    -drive if=pflash,format=raw,file="build/test-gui-${MODE}-vars.fd" \
    -drive file="$RUN",format=raw -serial "file:$LOG"
STATUS=$?
if [ "$STATUS" -eq 124 ]; then
    echo "GUI test: QEMU timed out (see $LOG)"
fi
grep -E "GUI-E2E:|compositor:|seatd:|PANIC|BUG:|init: power off" "$LOG" | tail -n 30 || true
if grep -q "GUI-E2E: PASS:" "$LOG" &&
   grep -q "GUI-E2E: BENCH windows=12 rounds=12 updates=144 moves=144 resizes=3" "$LOG" &&
   grep -q "compositor: .* frames" "$LOG" &&
   grep -Eq "compositor: stats final renderer=${RENDERER} frames=[1-9][0-9]* .*pixels=[1-9][0-9]* bytes=[1-9][0-9]*" "$LOG" &&
   grep -Eq "windows_avg=[1-9][0-9]* .*surface_blits=[1-9][0-9]* .*surface_pixels=[1-9][0-9]* .*stage_bg_ms=[0-9]+" "$LOG" &&
   grep -Eq "rect_calls=[1-9][0-9]* rect_pixels=[1-9][0-9]* blit_pixels=[1-9][0-9]* blit_bytes=[1-9][0-9]*" "$LOG" &&
   grep -Eq "frame_hist_le_1ms=[0-9]+ le_4ms=[0-9]+ le_8ms=[0-9]+ le_16ms=[0-9]+ le_33ms=[0-9]+ gt_33ms=[0-9]+" "$LOG" &&
   grep -Eq "full_redraw_frames=[1-9][0-9]* partial_redraw_frames=[0-9]+" "$LOG" &&
   grep -Eq "full_redraw_pixels=[1-9][0-9]* partial_redraw_pixels=[0-9]+ partial_saved_pixels=[0-9]+" "$LOG" &&
   grep -Eq "full_redraw_ns_avg=[1-9][0-9]* partial_redraw_ns_avg=[0-9]+" "$LOG" &&
   grep -Eq "rect_samples=[1-9][0-9]* rect_clip_ns_avg=[0-9]+ rect_draw_samples=[1-9][0-9]* rect_draw_ns_avg=[0-9]+" "$LOG" &&
   grep -Eq "blit_samples=[1-9][0-9]* blit_clip_ns_avg=[0-9]+ blit_draw_samples=[1-9][0-9]* blit_draw_ns_avg=[0-9]+" "$LOG" &&
   grep -Eq "compositor: profile timing render_ns_avg=[1-9][0-9]* .*render_ns_p95=[1-9][0-9]* render_ns_p99=[1-9][0-9]* .*interval_ns_p95=[1-9][0-9]* interval_ns_p99=[1-9][0-9]* samples=[1-9][0-9]*" "$LOG" &&
   grep -Eq "compositor: profile work sample_rate=64 coverage_pct_x100=[0-9]+ damage_region_max=[1-9][0-9]* .*stage_bg_ns_avg=[1-9][0-9]* .*stage_present_ns_avg=[1-9][0-9]*" "$LOG" &&
   grep -Eq "compositor: profile detail text_samples=[1-9][0-9]* text_ns_avg=[0-9]+ text_system_ns_avg=[0-9]+ text_fallback_ns_avg=[0-9]+ text_chars=[1-9][0-9]* wait_ns_avg=[1-9][0-9]* wait_ns_max=[1-9][0-9]* wait_samples=[1-9][0-9]*" "$LOG" &&
   grep -Eq "compositor: profile scheduler frame_wait_ns_avg=[0-9]+ frame_wait_ns_max=[1-9][0-9]* frame_wait_samples=[1-9][0-9]* idle_wait_ns_avg=[1-9][0-9]* idle_wait_ns_max=[1-9][0-9]* idle_wait_samples=[1-9][0-9]* .*precompose_ns_avg=[0-9]+ precompose_ns_max=[0-9]+ precompose_samples=[1-9][0-9]*" "$LOG" &&
   grep -Eq "compositor: profile window id=[1-9][0-9]* role=[0-9]+ .*frames=[1-9][0-9]* render_ns_avg=[1-9][0-9]* .*surface_ns_avg=[1-9][0-9]* .*surface_pixels=[1-9][0-9]* blits=[1-9][0-9]*" "$LOG" && \
   grep -q "init: power off" "$LOG" &&
   ! grep -q "GUI-E2E: FAIL:" "$LOG" &&
   ! grep -q "PANIC\|BUG:" "$LOG"; then
    if [ "$RENDERER" = optimized ]; then
        grep -q "compositor: framebuffer warmup renderer=optimized " "$LOG" || exit 1
        grep -q "compositor: renderer_features partial=1 occlusion=1 scenegraph=1 composition_cache=1 framebuffer_warmup=1" "$LOG" || exit 1
        grep -Eq "partial_redraw_frames=[1-9][0-9]* .*partial_saved_pixels=[1-9][0-9]*" "$LOG" || exit 1
        if [ "$MODE" = scene-off ]; then
            grep -Eq "compositor: profile occlusion pixels_saved=0 surfaces=0 spans=0 enabled=0" "$LOG" || exit 1
        else
            grep -Eq "compositor: profile occlusion pixels_saved=[1-9][0-9]* surfaces=[1-9][0-9]* spans=[1-9][0-9]* enabled=1" "$LOG" || exit 1
        fi
    else
        grep -q "compositor: framebuffer warmup skipped renderer=baseline" "$LOG" || exit 1
        grep -q "compositor: renderer_features partial=0 occlusion=0 scenegraph=0 composition_cache=0 framebuffer_warmup=0" "$LOG" || exit 1
        grep -Eq "partial_redraw_frames=0 .*partial_saved_pixels=0" "$LOG" || exit 1
        grep -Eq "compositor: profile occlusion pixels_saved=0 surfaces=0 spans=0 enabled=0" "$LOG" || exit 1
    fi
    if [ "$MODE" = scene-on ]; then
        grep -Eq "compositor: profile scenegraph nodes=[0-9]+ rebuilds=[1-9][0-9]* cache_hits=[0-9]+ composition_rebuilds=[1-9][0-9]* composition_cache_hits=[0-9]+ enabled=1" "$LOG" || exit 1
        grep -Eq "compositor: profile scenegraph_state enabled=1 current_nodes=[0-9]+ peak_nodes=[1-9][0-9]*" "$LOG" || exit 1
    elif [ "$MODE" = scene-off ]; then
        grep -Eq "compositor: profile scenegraph nodes=0 rebuilds=0 cache_hits=0 composition_rebuilds=0 composition_cache_hits=0 enabled=0" "$LOG" || exit 1
        grep -Eq "compositor: profile scenegraph_state enabled=0 current_nodes=0 peak_nodes=0" "$LOG" || exit 1
    fi
    echo "GUI end-to-end test ($MODE): passed"
    exit 0
fi
echo "GUI end-to-end test: FAILED (see $LOG)"
exit 1
