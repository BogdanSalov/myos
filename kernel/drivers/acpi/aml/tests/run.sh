#!/bin/sh
set -eu
cd "$(dirname "$0")/../../../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
mkdir -p "$tmp/shared" "$tmp/mm"
printf '#include <stdint.h>\n#include <stddef.h>\n' > "$tmp/types.h"
printf '#include <string.h>\n' > "$tmp/shared/string.h"
printf '#include <stddef.h>\nvoid *kmalloc(size_t);\nvoid kfree(void *);\n' > "$tmp/mm/kheap.h"
"${CC:-cc}" -std=c99 -Wall -Wextra -Werror -g -fsanitize=address,undefined \
    -I "$tmp" -I kernel/include \
    kernel/drivers/acpi/aml/*.c kernel/drivers/acpi/aml/tests/test_aml.c \
    -o "$tmp/test-aml" "$@"
"$tmp/test-aml"
