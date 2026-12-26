#!/bin/sh
# Sources of other people's libraries, listed in third_party/sources.cfg. Archives are
# kept in external/<name>/ (not in git, `make clean` leaves them); one is downloaded
# only when the version of the list isn't there yet.
#   tools/fetch.sh version NAME
#   tools/fetch.sh key NAME         name, version and SHA-256: changes with the sources
#   tools/fetch.sh unpack NAME DIR  DIR = the unpacked sources, if it doesn't exist yet
set -eu

die() { echo "fetch: $*" >&2; exit 1; }

command=${1-} name=${2-}
[ -n "$name" ] || die "usage: tools/fetch.sh version NAME | key NAME | unpack NAME DIR"
entry=$(awk -v name="$name" '$1 == name' third_party/sources.cfg)
[ -n "$entry" ] || die "$name is not in third_party/sources.cfg"
read -r _ version sha256 urls <<END
$entry
END
[ -n "$urls" ] || die "$name: third_party/sources.cfg needs a version, a SHA-256 and an address"
# The same name whatever the address calls it; tar finds out the compression
archive=external/$name/$name-$version.tar

archive_ok() { [ -f "$1" ] && [ "$(sha256sum "$1" | cut -d' ' -f1)" = "$sha256" ]; }

get() {
    if command -v curl >/dev/null; then
        curl -fL --retry 3 --connect-timeout 20 -o "$2" "$1"
    elif command -v wget >/dev/null; then
        wget -O "$2" "$1"
    else
        die "curl or wget is needed to download $1"
    fi
}

download() {
    if archive_ok "$archive"; then
        return
    fi
    mkdir -p "external/$name"
    for url in $urls; do
        url=$(echo "$url" | sed "s/VERSION/$version/g")
        echo "== Downloading $url"
        if ! get "$url" "$archive.part"; then
            echo "fetch: cannot download $url" >&2
        elif ! archive_ok "$archive.part"; then
            echo "fetch: $url does not have the SHA-256 of third_party/sources.cfg: not used" >&2
        else
            mv "$archive.part" "$archive"
            return
        fi
    done
    die "no sources of $name $version"
}

case "$command" in
    version) echo "$version" ;;
    key)     echo "$name $version $sha256" ;;
    unpack)
        to=${3:?usage: tools/fetch.sh unpack NAME DIR}
        if [ -d "$to" ]; then
            exit 0
        fi
        download
        # Under its name only when it is complete
        mkdir -p "$(dirname "$to")"
        part=$(mktemp -d "$to.XXXXXX")
        tar -xf "$archive" --strip-components=1 -C "$part"
        chmod 755 "$part"
        mv "$part" "$to"
        ;;
    *) die "unknown command $command" ;;
esac
