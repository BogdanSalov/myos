#!/bin/sh
# The archive work of the file manager (apps/fileman/archives.c) on this machine, with its
# libarchive: every format there and back, names that are taken, archives that must be refused
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
cat > "$tmp/runner.c" <<'EOF'
#include "archives.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <locale.h>
int main(int argc, char **argv) {
    if(argc != 5) return 2;
    setlocale(LC_CTYPE, "C.UTF-8");
    static const char *const names[] = {"zip", "tar", "tgz", "tzst", "gz", "zst", "txz", "tbz2", "7z", "xz", "bz2", "extract"};
    int kind = -1;
    for(unsigned i = 0; i < sizeof(names)/sizeof(names[0]); i++)
        if(!strcmp(names[i], argv[1])) kind = (int)i + ARCHIVE_ZIP;
    if(kind < 0 || strlen(argv[2]) >= FILEOP_PATH) return 2;
    char paths[FILEOP_PATH + 1] = "";
    strcpy(paths, argv[2]);
    fileop_t op = {0};
    if(archives_start(&op, (archive_kind_t)kind, paths, argv[3]) < 0) {
        perror("archives_start"); return 2;
    }
    while(!fileop_end(&op)) usleep(1000);
    if(op.error) fprintf(stderr, "archive: %s: %s %s\n", op.error_name,
                         strerror(op.error), op.detail);
    if(!strcmp(argv[4], "fail")) return op.error ? 0 : 1;
    if(op.error) return 1;
    puts(op.last);
    return 0;
}
EOF
cc_bin=$(command -v clang || command -v cc)
"$cc_bin" -D_GNU_SOURCE -std=gnu99 -Wall -Wextra -Werror -O2 -pthread \
    -Iapps/fileman -Ilib/libfileops/include "$tmp/runner.c" apps/fileman/archives.c lib/libfileops/fileops.c -larchive -o "$tmp/runner"
mkdir -p "$tmp/src/tree/sub" "$tmp/src/tree/empty" "$tmp/out" "$tmp/extracted"
python3 - "$tmp" <<'PY'
import pathlib, sys, tarfile, zipfile
root = pathlib.Path(sys.argv[1])
(root/'src/tree/sub/large.bin').write_bytes(bytes(range(256))*2048)
(root/'src/tree/hello.txt').write_text('hello world\n')
(root/'src/tree/текст.txt').write_text('Привіт\n')
(root/'src/zero').touch()
for path in ('../escape', '/absolute', 'sub/../../escape'):
    with zipfile.ZipFile(root/'src'/('unsafe'+str(len(path))+'.zip'), 'w') as z:
        z.writestr(path, 'bad')
with tarfile.open(root/'src/link.tar', 'w') as t:
    e=tarfile.TarInfo('link')
    e.type=tarfile.SYMTYPE
    e.linkname='../escape'
    t.addfile(e)
(root/'src/broken.zst').write_bytes(b'not a zstd stream')
PY
run="$tmp/runner"
for format in zip tar tgz tzst txz tbz2 7z; do
    name=$("$run" "$format" "$tmp/src/tree" "$tmp/out" ok)
    test -f "$tmp/out/$name"
    target=$("$run" extract "$tmp/out/$name" "$tmp/extracted" ok)
    diff -r "$tmp/src/tree" "$tmp/extracted/$target/tree"
    test -d "$tmp/extracted/$target/tree/empty"
done
for format in gz zst xz bz2; do
    for source in "$tmp/src/tree/sub/large.bin" "$tmp/src/zero"; do
        name=$("$run" "$format" "$source" "$tmp/out" ok)
        target=$("$run" extract "$tmp/out/$name" "$tmp/extracted" ok)
        cmp "$source" "$tmp/extracted/$target"
    done
done
# Compression collisions preserve both outputs with correct multi-part suffix.
name=$("$run" tgz "$tmp/src/tree" "$tmp/out" ok)
test "$name" = 'tree (2).tar.gz'
test -f "$tmp/out/tree.tar.gz"
target=$("$run" extract "$tmp/out/$name" "$tmp/extracted" ok)
diff -r "$tmp/src/tree" "$tmp/extracted/$target/tree"
# Extraction rejects path traversal and links, cleans up its private staging dir.
mkdir "$tmp/rejected"
for file in "$tmp/src"/unsafe*.zip "$tmp/src/link.tar" "$tmp/src/broken.zst"; do
    "$run" extract "$file" "$tmp/rejected" fail
done
test -z "$(find "$tmp/rejected" -mindepth 1 -print -quit)"
test ! -e "$tmp/escape"
test -z "$(find "$tmp/out" "$tmp/extracted" -name '.files-archive-*' -print -quit)"
echo 'Files archive round trips, collision and traversal tests passed'
