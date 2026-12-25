#!/bin/sh
# Compare optimized renderer with SceneGraph/cache enabled vs disabled.
set -eu
ON_IMG=${1:-build/test-gui-scene-on.img}
OFF_IMG=${2:-build/test-gui-scene-off.img}
ON_LOG=build/test-gui-scene-on.log
OFF_LOG=build/test-gui-scene-off.log

sh test/gui-e2e-test.sh "$ON_IMG" scene-on
sh test/gui-e2e-test.sh "$OFF_IMG" scene-off

# Functional comparison only; compositor no longer exports cache counters.
echo "COMPOSITOR-SCENE-AB: both SceneGraph modes passed GUI end-to-end checks"
