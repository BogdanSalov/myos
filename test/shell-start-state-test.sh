#!/bin/sh
set -eu
mkdir -p build/test
${HOST_CC:-clang} -std=gnu99 -Wall -Wextra -Werror \
    -I system/core/shell -I lib/libapp/include -I lib/libsys/include \
    -idirafter kernel/include/shared \
    system/core/shell/start_state.c test/shell-start-state-test.c \
    -o build/test/shell-start-state
build/test/shell-start-state
