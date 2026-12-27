#!/bin/sh
# Sources of other people's libraries, listed in third_party/sources.cfg. Everything
# is kept in external/<name>/ (not in git, `make clean` leaves it); something is
# downloaded only when the version of the list isn't there yet.
#   tools/fetch.sh version NAME
#   tools/fetch.sh key NAME          name, version and checksum: changes with the sources
#   tools/fetch.sh unpack NAME DIR   DIR = the sources, if it doesn't exist yet
#   tools/fetch.sh sources NAME...   the same in external/<name>/<version>-<checksum>;
#                                    prints these directories
set -eu

die() { echo "fetch: $*" >&2; exit 1; }

usage="usage: tools/fetch.sh version NAME | key NAME | unpack NAME DIR | sources NAME..."

# Sets name, version, checksum, urls, archive
find_entry() {
    name=$1
    entry=$(awk -v name="$name" '$1 == name' third_party/sources.cfg)
    [ -n "$entry" ] || die "$name is not in third_party/sources.cfg"
    read -r _ version checksum urls <<END
$entry
END
    [ -n "$urls" ] || die "$name: third_party/sources.cfg needs a version, a checksum and an address"
    # The same name whatever the address calls it; tar finds out the compression
    archive=external/$name/$name-$version.tar
}

archive_ok() { [ -f "$1" ] && [ "$(sha256sum "$1" | cut -d' ' -f1)" = "$checksum" ]; }

# How curl shows a download: bars of several at once would mix
progress=-#
get() {
    if command -v curl >/dev/null; then
        curl -fL "$progress" --retry 3 --connect-timeout 20 -o "$2" "$1"
    elif command -v wget >/dev/null; then
        wget -nv -O "$2" "$1"
    else
        die "curl or wget is needed to download $1"
    fi
}

# address, directory for the sources
from_archive() {
    if ! archive_ok "$archive"; then
        echo "== Downloading $1" >&2
        get "$1" "$archive.part" || return 1
        if ! archive_ok "$archive.part"; then
            echo "fetch: $1 does not have the SHA-256 of third_party/sources.cfg: not used" >&2
            return 1
        fi
        mv "$archive.part" "$archive"
    fi
    tar -xf "$archive" --strip-components=1 -C "$2"
}

# The commit id is the checksum: git checks every file against it. blob:none and the
# sparse checkout: only the files asked for are downloaded, all of them at once
from_git() (
    repository=${1%%#*}
    paths="/*"
    case "$1" in *"#"*) paths=$(echo "/${1#*#}" | sed 's|,|\n/|g') ;; esac
    command -v git >/dev/null || die "git is needed to download $repository"
    echo "== Downloading $repository, version $version" >&2
    export GIT_DIR="external/$name/git" GIT_WORK_TREE="$2"
    # Shown only when it fails: git counts and compresses objects in many lines
    exec 3>&2 >"external/$name/git.log" 2>&1
    git init -q &&
        git config gc.auto 0 &&
        git config core.sparseCheckout true &&
        git config remote.origin.url "$repository" &&
        git config remote.origin.promisor true &&
        git config remote.origin.partialclonefilter blob:none &&
        mkdir -p "$GIT_DIR/info" &&
        echo "$paths" > "$GIT_DIR/info/sparse-checkout" &&
        git fetch -q --depth 1 --filter=blob:none origin "$checksum" &&
        git read-tree --empty &&
        git read-tree -m -u "$checksum" || { cat "external/$name/git.log" >&3; exit 1; }
)

unpack() {
    to=$1
    if [ -d "$to" ]; then
        return
    fi
    mkdir -p "external/$name" "$(dirname "$to")"
    for url in $urls; do
        url=$(echo "$url" | sed -e "s/VERSION/$version/g" -e "s/V_V_V/$(echo "$version" | tr . _)/g")
        part=$(mktemp -d "$to.XXXXXX")
        case "$url" in
            *.git|*.git#*) from_git "$url" "$part" ;;
            *)             from_archive "$url" "$part" ;;
        esac || {
            echo "fetch: nothing from $url" >&2
            rmdir "$part" 2>/dev/null || true
            continue
        }
        chmod 755 "$part"
        # Under its name only when it is complete
        mv "$part" "$to"
        return
    done
    die "no sources of $name $version"
}

command=${1-}
[ $# -ge 2 ] || die "$usage"
shift
case "$command" in
    version) find_entry "$1"; echo "$version" ;;
    key)     find_entry "$1"; echo "$name $version $checksum" ;;
    unpack)  [ $# = 2 ] || die "$usage"; find_entry "$1"; unpack "$2" ;;
    sources)
        directories= downloads= failed=
        for library in "$@"; do
            find_entry "$library"
            dir=external/$name/$version-$(echo "$checksum" | cut -c1-8)
            directories="$directories $dir"
            # All at once: most of the time goes on waiting for servers
            [ -d "$dir" ] || { progress=-sS; unpack "$dir" & downloads="$downloads $!"; }
        done
        for download in $downloads; do
            wait "$download" || failed=1
        done
        [ -z "$failed" ] || exit 1
        printf '%s\n' $directories ;;
    *) die "$usage" ;;
esac
