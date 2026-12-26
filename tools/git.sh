#!/bin/sh
# Build the pinned upstream Git without running any target executables on the host.
set -eu
die() { echo "git-port: $*" >&2; exit 1; }
logged() {
    log=$1
    shift
    "$@" > "$log" 2>&1 || { tail -n 80 "$log" >&2; die "failed, see $log"; }
}

unset CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH
unset PKG_CONFIG_PATH PKG_CONFIG_DIR PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_EXEC_PATH
sdk=$MUSL_SYSROOT/usr
for f in libc.so libz.so libcurl.so; do
    [ -f "$sdk/lib/$f" ] || die "missing target SDK library $f"
done
mkdir -p "$GIT_WORK"
rm -rf "$GIT_WORK/src" "$GIT_WORK/install"
cp -R "$GIT_SRC" "$GIT_WORK/src"
src=$GIT_WORK/src
stage=$GIT_WORK/install
mkdir -p "$stage"
cd "$src"
printf '%s\n' "$GIT_VERSION" > version

# SHELL_PATH is embedded in Git and its generated scripts. Its build-time
# generators must run on the host instead. Keep the downloaded tree intact.
sed -i 's|$(QUIET_GEN)$(SHELL_PATH) |$(QUIET_GEN)/bin/sh |g' Makefile
# musl's paths.h may contain a Linux default PATH. Git must not use it.
sed -i 's|#ifndef _PATH_DEFPATH|#undef _PATH_DEFPATH\n#ifndef _PATH_DEFPATH|; s|"/usr/local/bin:/usr/bin:/bin"|"/system/bin:/apps:/system/core:/system/services:/system/tests"|' git-compat-util.h
grep -q '"/system/bin:/apps:/system/core:/system/services:/system/tests"' git-compat-util.h ||
    die "upstream default PATH changed; review the port"

# Upstream has native support for the bundled hardened SHA-1 and SHA-256,
# bundled regex (musl lacks REG_STARTEND), and the curl IMAP backend.
# Only dependencies not yet available in MyOS are disabled.
# Do not inherit config.mak.uname's Linux-only procinfo or sync_file_range.
git_make() {
    "$MAKE" -j"$GIT_JOBS" \
        uname_S=MyOS uname_M=x86_64 SHELL=/bin/sh SHELL_PATH=/system/bin/sh \
        CC="$MUSL_CC" AR="$AR" \
        CFLAGS="$CFLAGS -fPIE" CPPFLAGS="-I$sdk/include" \
        LDFLAGS="-pie -s -L$sdk/lib -Wl,-rpath-link,$sdk/lib -Wl,-z,defs" \
        CURL_CONFIG="$sdk/bin/curl-config" CURL_CFLAGS="-I$sdk/include" \
        CURL_LDFLAGS="-L$sdk/lib -lcurl" \
        prefix=/system bindir=/system/bin gitexecdir=/system/git \
        template_dir=/system/git/templates sysconfdir=/config/git \
        sharedir=/system/share mandir=/system/share/man \
        PERL_PATH=/system/bin/perl PYTHON_PATH=/system/bin/python3 \
        DEFAULT_PAGER=cat DEFAULT_EDITOR=vi \
        HAVE_ALLOCA_H=YesPlease HAVE_PATHS_H=YesPlease \
        HAVE_CLOCK_GETTIME=YesPlease HAVE_CLOCK_MONOTONIC=YesPlease \
        HAVE_GETDELIM=YesPlease CSPRNG_METHOD=getrandom \
        NO_REGEX=YesPlease NO_IPV6=YesPlease NO_OPENSSL=YesPlease \
        NO_EXPAT=YesPlease NO_GETTEXT=YesPlease NO_PERL=YesPlease \
        NO_PYTHON=YesPlease NO_TCLTK=YesPlease NO_BASH_COMPLETION=YesPlease \
        SKIP_DASHED_BUILT_INS=YesPlease USE_CURL_FOR_IMAP_SEND=YesPlease \
        "$@"
}
logged "$GIT_WORK/make.log" git_make all
logged "$GIT_WORK/install.log" git_make DESTDIR="$stage" install

bin=$stage/system/bin
helpers=$stage/system/git
[ -x "$bin/git" ] && [ -x "$helpers/git-remote-http" ] &&
    [ -x "$helpers/git-remote-https" ] && [ -f "$helpers/templates/description" ] ||
    die "Git install did not produce the expected commands and templates"

# FAT cannot represent links; upstream install uses hardlinks and symlinks
# for command aliases. Materialize them when staging, never copy host paths.
# The public git binary lives in /system/bin; duplicate copies in the helper
# directory are unnecessary because Git prepends its exec directory to PATH.
for f in "$bin/"*; do
    name=$(basename "$f")
    if [ -f "$helpers/$name" ] && cmp -s "$f" "$helpers/$name"; then
        rm "$helpers/$name"
    fi
done

# Verify every installed ELF program, not just the main executable.
# A successful link against the host's libc or curl is an error.
for f in "$bin/"* "$helpers/"*; do
    [ -f "$f" ] || continue
    "$READELF" -h "$f" > /dev/null 2>&1 || continue
    "$READELF" -l "$f" > "$GIT_WORK/program-headers"
    grep -Fq "Requesting program interpreter: $MUSL_LDSO" "$GIT_WORK/program-headers" ||
        die "wrong program interpreter in $f"
    "$READELF" -d "$f" > "$GIT_WORK/dynamic"
    for needed in $(sed -n 's/.*(NEEDED).*\[\([^]]*\)\].*/\1/p' "$GIT_WORK/dynamic"); do
        case "$needed" in
            libc.so|libz.so.1|libcurl.so.4|libmbedtls.so) ;;
            *) die "unexpected shared library $needed in $f" ;;
        esac
    done
    for runpath in $(sed -n 's/.*(\(RPATH\|RUNPATH\)).*\[\([^]]*\)\].*/\2/p' "$GIT_WORK/dynamic"); do
        [ "$runpath" = "$MUSL_LIBDIR" ] || die "unexpected runtime path $runpath"
    done
done
"$READELF" -d "$bin/git" > "$GIT_WORK/git.elf"
"$READELF" -d "$helpers/git-remote-https" > "$GIT_WORK/git-remote-https.elf"
grep -q '(NEEDED).*\[libz.so.1\]' "$GIT_WORK/git.elf" || die "Git is not linked to zlib"
grep -q '(NEEDED).*\[libcurl.so.4\]' "$GIT_WORK/git-remote-https.elf" ||
    die "Git HTTPS helper is not linked to libcurl"

mkdir -p "$(dirname "$GIT_BIN")" "$ROOTFS/system/bin" "$ROOTFS/system/licenses"
rm -rf "$ROOTFS/system/git"
cp -RL "$helpers" "$ROOTFS/system/git"
for f in "$bin/"*; do
    name=$(basename "$f")
    if [ "$name" = git ]; then
        cp -L "$f" "$GIT_BIN"
    else
        cp -L "$f" "$ROOTFS/system/bin/$name"
    fi
done
cp COPYING "$ROOTFS/system/licenses/git.txt"
