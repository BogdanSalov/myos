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
# shared.mak's version_gen also invokes SHELL_PATH directly, including during
# make's initial remake of GIT-VERSION-FILE. It is a host-only generator.
sed -i 's|$(SHELL_PATH) "$(1)/GIT-VERSION-GEN"|/bin/sh "$(1)/GIT-VERSION-GEN"|' shared.mak
grep -Fq '/bin/sh "$(1)/GIT-VERSION-GEN"' shared.mak ||
    die "upstream version generator changed"
GIT_VERSION="$GIT_VERSION" GIT_BUILT_FROM_COMMIT="$GIT_SOURCE_COMMIT" \
    /bin/sh ./GIT-VERSION-GEN "$src" GIT-VERSION-FILE.in GIT-VERSION-FILE
[ -s GIT-VERSION-FILE ] || die "missing version metadata"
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
        GIT_VERSION="$GIT_VERSION" GIT_BUILT_FROM_COMMIT="$GIT_SOURCE_COMMIT" \
        CC="$MUSL_CC" AR="$AR" \
        CFLAGS="$CFLAGS -fPIE" CPPFLAGS="-I$sdk/include" \
        LDFLAGS="-pie -s -L$sdk/lib -Wl,-rpath-link,$sdk/lib -Wl,-z,defs" \
        CURL_CONFIG="$sdk/bin/curl-config" CURL_CFLAGS="-I$sdk/include" \
        CURL_LDFLAGS="-L$sdk/lib -lcurl" \
        prefix=/system/bin/git bindir=/system/bin/git gitexecdir=/system/bin/git \
        template_dir=/system/bin/git/templates sysconfdir=/config/git \
        sharedir=/system/bin/git/share mandir=/system/bin/git/share/man \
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

bin=$stage/system/bin/git
# With bindir and gitexecdir equal, upstream's SKIP_DASHED_BUILT_INS
# cleanup can remove the three public server-side builtin aliases.
# Restore exactly these files, never all the dashed builtin commands.
for name in git-upload-pack git-upload-archive git-receive-pack; do
    [ -x "$bin/$name" ] || cp -L "$src/$name" "$bin/$name"
done
[ -x "$bin/git" ] && [ -x "$bin/git-remote-http" ] &&
    [ -x "$bin/git-remote-https" ] && [ -f "$bin/templates/description" ] ||
    die "Git install did not produce the expected commands and templates"

# FAT cannot represent links. All aliases will be materialized at staging.

# Verify every installed ELF program, not just the main executable.
# A successful link against the host's libc or curl is an error.
for f in "$bin/"*; do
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
"$READELF" -d "$bin/git-remote-https" > "$GIT_WORK/git-remote-https.elf"
grep -q '(NEEDED).*\[libz.so.1\]' "$GIT_WORK/git.elf" || die "Git is not linked to zlib"
grep -q '(NEEDED).*\[libcurl.so.4\]' "$GIT_WORK/git-remote-https.elf" ||
    die "Git HTTPS helper is not linked to libcurl"

# Migrate build outputs of the original flat port. No other programs or
# user configuration are touched. stage-root merges build/bin with rootfs.
oldbin=$(dirname "$(dirname "$GIT_BIN")")/git
if [ -f "$oldbin" ]; then
    rm -f "$oldbin"
fi
if [ -f "$ROOTFS/system/git/git-remote-https" ]; then
    rm -rf "$ROOTFS/system/git"
    for name in scalar git-shell git-upload-pack git-upload-archive git-receive-pack git-cvsserver; do
        rm -f "$ROOTFS/system/bin/$name"
    done
fi
mkdir -p "$(dirname "$GIT_BIN")" "$ROOTFS/system/bin" "$ROOTFS/system/licenses"
rm -rf "$ROOTFS/system/bin/git"
mkdir -p "$ROOTFS/system/bin/git"
for f in "$bin/"*; do
    name=$(basename "$f")
    if [ "$name" = git ]; then
        cp -L "$f" "$GIT_BIN"
    else
        cp -RL "$f" "$ROOTFS/system/bin/git/$name"
    fi
done
cp COPYING "$ROOTFS/system/licenses/git.txt"
