#!/bin/sh
# Compare optimized renderer with SceneGraph/cache enabled vs disabled.
set -eu
ON_IMG=${1:-build/test-gui-scene-on.img}
OFF_IMG=${2:-build/test-gui-scene-off.img}
ON_LOG=build/test-gui-scene-on.log
OFF_LOG=build/test-gui-scene-off.log

sh tests/gui-e2e-test.sh "$ON_IMG" scene-on
sh tests/gui-e2e-test.sh "$OFF_IMG" scene-off

stats_line() {
    grep "compositor: stats final renderer=optimized " "$1" | tail -n 1
}
metric() {
    printf '%s\n' "$1" | sed -n "s/.* $2=\\([0-9][0-9]*\\).*/\\1/p"
}
scene_line() {
    grep "compositor: profile scenegraph nodes=" "$1" | tail -n 1
}
ON_STATS=$(stats_line "$ON_LOG")
OFF_STATS=$(stats_line "$OFF_LOG")
ON_SCENE=$(scene_line "$ON_LOG")
OFF_SCENE=$(scene_line "$OFF_LOG")
[ -n "$ON_STATS" ] && [ -n "$OFF_STATS" ] && [ -n "$ON_SCENE" ] && [ -n "$OFF_SCENE" ] || {
    echo "COMPOSITOR-SCENE-AB: missing telemetry"
    exit 1
}
ON_FRAMES=$(metric "$ON_STATS" frames)
OFF_FRAMES=$(metric "$OFF_STATS" frames)
ON_RENDER=$(metric "$ON_STATS" render_ms_avg)
OFF_RENDER=$(metric "$OFF_STATS" render_ms_avg)
ON_REBUILDS=$(metric "$ON_SCENE" rebuilds)
ON_HITS=$(metric "$ON_SCENE" cache_hits)
ON_COMP_REBUILDS=$(metric "$ON_SCENE" composition_rebuilds)
ON_COMP_HITS=$(metric "$ON_SCENE" composition_cache_hits)
OFF_REBUILDS=$(metric "$OFF_SCENE" rebuilds)
OFF_HITS=$(metric "$OFF_SCENE" cache_hits)
for value in "$ON_FRAMES" "$OFF_FRAMES" "$ON_RENDER" "$OFF_RENDER" "$ON_REBUILDS" "$ON_HITS" "$ON_COMP_REBUILDS" "$ON_COMP_HITS" "$OFF_REBUILDS" "$OFF_HITS"; do
    [ -n "$value" ] || { echo "COMPOSITOR-SCENE-AB: invalid telemetry"; exit 1; }
done
# These are separate QEMU boots bounded by wall-clock time. TCG scheduling
# makes the exact frame count nondeterministic, so equality is not a valid
# functional assertion and this test must not claim a controlled perf A/B.
[ "$ON_FRAMES" -ge 3 ] && [ "$OFF_FRAMES" -ge 3 ] || {
    echo "COMPOSITOR-SCENE-AB: insufficient rendered frames"
    exit 1
}
[ "$ON_REBUILDS" -ge 3 ] &&
[ "$ON_COMP_REBUILDS" -ge 3 ] || {
    echo "COMPOSITOR-SCENE-AB: enabled cache did not rebuild and reuse after move/resize/destroy"
    exit 1
}
[ "$OFF_REBUILDS" -eq 0 ] && [ "$OFF_HITS" -eq 0 ] || {
    echo "COMPOSITOR-SCENE-AB: disabled mode still used SceneGraph"
    exit 1
}
if [ "$ON_RENDER" -gt 0 ]; then
    RATIO=$(awk -v on="$ON_RENDER" -v off="$OFF_RENDER" 'BEGIN { printf "%.2fx", off / on }')
else
    RATIO=n/a
fi
echo "COMPOSITOR-SCENE-AB: functional SceneGraph on/off check (separate timed QEMU runs; frame counts may differ)"
echo "COMPOSITOR-SCENE-AB: on  frames=$ON_FRAMES render_ms_avg=$ON_RENDER rebuilds=$ON_REBUILDS cache_hits=$ON_HITS composition_rebuilds=$ON_COMP_REBUILDS composition_cache_hits=$ON_COMP_HITS"
echo "COMPOSITOR-SCENE-AB: off frames=$OFF_FRAMES render_ms_avg=$OFF_RENDER rebuilds=$OFF_REBUILDS cache_hits=$OFF_HITS"
echo "COMPOSITOR-SCENE-AB: render-time ratio off/on=$RATIO"
echo "COMPOSITOR-SCENE-AB: PASS"
