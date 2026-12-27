#!/bin/sh
# Sources of other people's libraries, listed in third_party/sources.cfg. Everything
# is kept in external/<name>/ (not in git, `make clean` leaves it); something is
# downloaded only when the version of the list isn't there yet.
#   tools/fetch.sh version NAME
#   tools/fetch.sh key NAME          name, version and checksum: changes with the sources
#   tools/fetch.sh unpack NAME DIR   DIR = the sources, if it doesn't exist yet
#   tools/fetch.sh sources NAME...   the same in external/<name>/<version>-<checksum>;
#                                    prints these directories
# Downloads run in the background, all at once; tools/downloads.sh shows how far each is.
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

# What this download does now, for tools/downloads.sh (the words are described there)
now() { echo "$*" > "$state/$name"; }

# The headers say how long the file is
get() {
    rm -f "$2"
    : > "$state/$name.headers"
    now archive "$2"
    if command -v curl >/dev/null; then
        curl -fsSL -D "$state/$name.headers" --retry 3 --connect-timeout 20 -o "$2" "$1"
    elif command -v wget >/dev/null; then
        wget -nv -S -O "$2" "$1" 2>"$state/$name.headers" || { cat "$state/$name.headers" >&2; return 1; }
    else
        die "curl or wget is needed to download $1"
    fi
}

# address, directory for the sources
from_archive() {
    if ! archive_ok "$archive"; then
        get "$1" "$archive.part" || return 1
        if ! archive_ok "$archive.part"; then
            echo "fetch: $1 does not have the SHA-256 of third_party/sources.cfg: not used" >&2
            return 1
        fi
        mv "$archive.part" "$archive"
        bytes=$(wc -c < "$archive")
    fi
    now unpacking
    tar -xf "$archive" --strip-components=1 -C "$2"
}

# The commit id is the checksum: git checks every file against it. blob:none and the
# sparse checkout: only the files asked for are downloaded, all of them at once
from_git() (
    repository=${1%%#*}
    paths=
    case "$1" in *"#"*) paths=$(echo "${1#*#}" | tr , ' ') ;; esac
    command -v git >/dev/null || die "git is needed to download $repository"
    # The messages of git are read by a program: not in the language of the user
    export GIT_DIR="external/$name/git" GIT_WORK_TREE="$2" LC_ALL=C
    log=$state/$name
    {
        git init -q &&
            git config gc.auto 0 &&
            git config core.sparseCheckout true &&
            git config remote.origin.url "$repository" &&
            git config remote.origin.promisor true &&
            git config remote.origin.partialclonefilter blob:none &&
            mkdir -p "$GIT_DIR/info" &&
            printf '/%s\n' ${paths:-"*"} > "$GIT_DIR/info/sparse-checkout"
    } > "$log.setup" 2>&1 &&
        now list "$log.list" &&
        git fetch --progress --depth 1 --filter=blob:none origin "$checksum" > "$log.list" 2>&1 &&
        now files "$log.files" &&
        get_files > "$log.files" 2>&1 &&
        now unpacking &&
        git read-tree --empty > "$log.checkout" 2>&1 &&
        git read-tree -m -u "$checksum" >> "$log.checkout" 2>&1 || {
        # Without the counters
        cat "$log.setup" "$log.list" "$log.files" "$log.checkout" 2>/dev/null |
            tr '\r' '\n' | grep -v '%' >&2
        exit 1
    }
)

# The files of $paths that git doesn't have yet. read-tree would download them itself, but
# without a word about how far it is; it still does that when something is missing here
get_files() {
    {
        git rev-list --objects --missing=print "$checksum" | sed -n 's/^?/missing /p'
        git ls-tree -r "$checksum" -- $paths
    } | awk '$1 == "missing" { missing[$2] = 1; next }
             $2 == "blob" && ($3 in missing) { delete missing[$3]; print $3 }' > "$state/$name.blobs"
    # With an empty list git would fetch the branches
    [ ! -s "$state/$name.blobs" ] ||
        git -c fetch.negotiationAlgorithm=noop fetch --progress --no-tags --no-write-fetch-head \
            --recurse-submodules=no --filter=blob:none --stdin origin < "$state/$name.blobs" || true
}

unpack() {
    to=$1
    mkdir -p "external/$name" "$(dirname "$to")"
    for url in $urls; do
        # Not in the paths after the #: SQLite has a file VERSION
        files=
        case "$url" in *"#"*) files="#${url#*#}" ;; esac
        url=$(echo "${url%%#*}" | sed -e "s/VERSION/$version/g" -e "s/V_V_V/$(echo "$version" | tr . _)/g")$files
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

state= downloads= shown= display=

stop() {
    # Whole sessions: the shell of a download and its curl or git
    for download in $downloads; do
        kill -s TERM -- "-$download" 2>/dev/null || true
    done
    [ -z "$display" ] || kill "$display" 2>/dev/null || true
    rm -rf "$state"
}

# Starts the download of the entry into a directory, if that doesn't exist yet. In a session
# of its own: what a script runs in the background ignores Ctrl+C, so stop has to end it
start() {
    [ ! -d "$1" ] || return 0
    if [ -z "$state" ]; then
        state=$(mktemp -d)
        trap stop EXIT
        trap 'exit 130' INT TERM HUP
        : > "$state/messages"
    fi
    now waiting
    setsid sh "$0" download "$name" "$1" "$state" >> "$state/messages" 2>&1 &
    downloads="$downloads $!" shown="$shown $name|$version"
}

# Waits for what was started; fails when one of them did
finish() {
    [ -n "$downloads" ] || return 0
    bash tools/downloads.sh "$state" $shown &
    display=$!
    failed=
    for download in $downloads; do
        wait "$download" || failed=1
    done
    downloads=
    touch "$state/end"
    wait "$display" || true
    display=
    [ -z "$failed" ]
}

command=${1-}
[ $# -ge 2 ] || die "$usage"
shift
case "$command" in
    version) find_entry "$1"; echo "$version" ;;
    key)     find_entry "$1"; echo "$name $version $checksum" ;;
    unpack)  [ $# = 2 ] || die "$usage"; find_entry "$1"; start "$2"; finish || exit 1 ;;
    sources)
        directories=
        for library in "$@"; do
            find_entry "$library"
            dir=external/$name/$version-$(echo "$checksum" | cut -c1-8)
            directories="$directories $dir"
            # All at once: most of the time goes on waiting for servers
            start "$dir"
        done
        finish || exit 1
        printf '%s\n' $directories ;;
    # Only for start: NAME DIR STATE
    download)
        [ $# = 3 ] || die "$usage"
        find_entry "$1"
        state=$3 bytes=
        trap '[ $? = 0 ] || now failed' EXIT
        unpack "$2"
        now "done" $bytes ;;
    *) die "$usage" ;;
esac
