#!/bin/sh
# Kernel symbol table as C (include/ksyms.h): the functions of the ELF file $1, sorted
# Usage: tools/gen-ksyms.sh kernel.bin > ksyms.c       (/dev/null: an empty table)
NM=${NM:-nm}
echo '#include <ksyms.h>'
echo 'const ksym_t ksyms[] = {'
if [ "$1" != /dev/null ]; then
    "$NM" -n "$1" | awk '$2 == "T" || $2 == "t" { printf "    {0x%s, \"%s\"},\n", $1, $3 }'
fi
echo '    {0, 0}'
echo '};'
if [ "$1" != /dev/null ]; then
    echo "const int ksyms_count = $("$NM" -n "$1" | awk '$2 == "T" || $2 == "t"' | wc -l);"
else
    echo 'const int ksyms_count = 0;'
fi
