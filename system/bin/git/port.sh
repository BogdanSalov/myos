# tools/port.sh: Git. Only the programs: its commands in Perl, Python and Tcl have no
# interpreter in MyOS, and the shell of MyOS can't run its shell scripts (git submodule,
# filter-branch, mergetool). No servers (git daemon, http-backend) either
licenses=COPYING

port_build() {
    gitdir=/system/bin/git
    # The version of a release archive. The checkout has no tag to find it by
    echo "$version" > "$src/version"
    # uname_S: nothing of config.mak.uname, which describes this machine. SHELL_PATH stays
    # the shell of this machine, make runs scripts with it; SHELL_PATH_CQ is what the
    # programs get. Regular expressions of Git itself: musl has no REG_STARTEND. NO_RUST:
    # its make would link in what cargo compiled for this machine, not for MyOS
    logged make submake -C "$src" git git-remote-http \
        uname_S=MyOS uname_M="$ARCH" SHELL_PATH=/bin/sh SHELL_PATH_CQ='"/system/bin/sh"' \
        CC="$MUSL_CC" AR="$AR" CFLAGS="$CFLAGS -fPIE" LDFLAGS="-pie $LDFLAGS" \
        CPPFLAGS="$CPPFLAGS -include $root/kernel/include/shared/myos_paths.h -D_PATH_DEFPATH=MYOS_PATH" \
        CURL_CFLAGS= CURL_LDFLAGS=-lcurl \
        prefix=/system bindir=$gitdir gitexecdir=$gitdir template_dir=$gitdir/templates sysconfdir=/config/git \
        DEFAULT_PAGER=cat DEFAULT_EDITOR=editor HAVE_ALLOCA_H=1 HAVE_CLOCK_GETTIME=1 \
        HAVE_CLOCK_MONOTONIC=1 HAVE_GETDELIM=1 CSPRNG_METHOD=getrandom NO_REGEX=1 NO_IPV6=1 \
        NO_OPENSSL=1 NO_EXPAT=1 NO_GETTEXT=1 NO_PERL=1 NO_PYTHON=1 NO_TCLTK=1 NO_RUST=1
    disk=$stage/disk$gitdir
    mkdir -p "$disk/templates/info"
    cp "$src/git" "$src/git-remote-http" "$disk/"
    check_needed "$disk/git" libz.so.1
    check_needed "$disk/git-remote-http" libcurl.so.4
    # For git init, without the examples of hooks: they are shell scripts
    cp "$src/templates/description" "$disk/templates/"
    cp "$src/templates/info/exclude" "$disk/templates/info/"
    "$MUSL_CC" $CFLAGS -fPIE -pie -s -Wall -Wextra -Werror "$root/system/bin/git/alias.c" -o "$work/alias"
    for file in $PORT_FILES; do
        [ -f "$stage/disk/$file" ] || cp "$work/alias" "$stage/disk/$file"
    done
}
