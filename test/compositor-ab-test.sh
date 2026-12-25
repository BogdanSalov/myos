#!/bin/sh
# Run the GUI functional workload with both compositor renderers.
set -eu
BASELINE_IMG=${1:-build/test-gui-baseline.img}
OPTIMIZED_IMG=${2:-build/test-gui-optimized.img}
BASELINE_LOG=build/test-gui-baseline.log
OPTIMIZED_LOG=build/test-gui-optimized.log

sh test/gui-e2e-test.sh "$BASELINE_IMG" baseline
sh test/gui-e2e-test.sh "$OPTIMIZED_IMG" optimized

# Functional comparison only; compositor no longer exports performance counters.
echo "COMPOSITOR-AB: both renderer modes passed GUI end-to-end checks"
