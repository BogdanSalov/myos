#!/bin/bash
# Shows the downloads of tools/fetch.sh, which starts it: on a terminal a live line for each
# one with a bar, the size, the speed and the time left; without a terminal (CI, a log
# file) a plain line for each one that still runs, every 15 seconds.
#   tools/downloads.sh STATE NAME|VERSION...
# STATE is a directory. The file NAME in it says what that download does now:
#   waiting        nothing yet
#   archive FILE   curl writes FILE; NAME.headers has the HTTP headers
#   list LOG       git gets the commit and its directories; LOG is what git prints
#   files LOG      git gets the files
#   unpacking
#   done [BYTES]   without BYTES: what the logs NAME.list and NAME.files say
#   failed
# messages has lines to print; the file end appears when all downloads are over.
set -u

state=$1
shift
parent=$PPID
exec 3< "$state/messages" >&2

terminal=0
if [ -t 1 ] && [ "${TERM-dumb}" != dumb ]; then
    terminal=1
fi
full='#' empty='.' tick='+' cross='x'
case "${LC_ALL:-${LC_CTYPE:-${LANG-}}}" in
    *UTF-8*|*utf-8*|*UTF8*|*utf8*) full='█' empty='░' tick='✓' cross='✗' ;;
esac
green='' red='' dim='' normal=''
if [ $terminal = 1 ] && [ -z "${NO_COLOR-}" ]; then
    green=$'\e[32m' red=$'\e[31m' dim=$'\e[2m' normal=$'\e[0m'
fi

names=()
# got: bytes of this phase; before: of the one before it; old_* and new_*: two moments of
# the last seconds, for the speed; moved: when the last bytes came
declare -A version=() phase=() percent=() got=() before=() size=() rate=() moved=()
declare -A old_time=() old_bytes=() new_time=() new_bytes=()
ready=0 failed=0 ready_bytes=0 shown=0 out='' pending=''

# Milliseconds
if [ -n "${EPOCHREALTIME-}" ]; then
    clock() { now=${EPOCHREALTIME/[.,]/}; now=$((now / 1000)); }
else
    clock() { now=$((SECONDS * 1000)); }
fi

# Milliseconds: sets text to m:ss
minutes() { printf -v text '%d:%02d' $(($1 / 60000)) $(($1 / 1000 % 60)); }

# Bytes: sets text to KiB or MiB
amount() {
    if [ "$1" -lt 1048576 ]; then
        text="$((($1 + 1023) / 1024)) KiB"
    else
        text="$(($1 / 1048576)).$(($1 % 1048576 * 10 / 1048576)) MiB"
    fi
}

window_size() {
    read -r rows width < <(stty size 2>/dev/null </dev/tty)
    [ "${width:-0}" -gt 0 ] || width=80
    [ "${rows:-0}" -gt 0 ] || rows=24
}

# A line that stays
say() {
    if [ $terminal = 1 ]; then
        out+="$1"$'\e[K\n'
    else
        printf '%s\n' "$1"
    fi
}

# Sets git_percent (-1: nothing came yet) and git_bytes from the last counter in a log:
#   Receiving objects:  45% (450/1000), 1.20 MiB | 512.00 KiB/s
read_git() {
    local line='' unit=1 fraction
    git_percent=-1 git_bytes=0
    [ ! -f "$1" ] || line=$(tr '\r' '\n' < "$1" | grep -E '^(Receiving|Unpacking) objects:' | tail -n 1)
    [[ $line =~ objects:\ +([0-9]+)% ]] || return 0
    git_percent=${BASH_REMATCH[1]}
    [[ $line =~ ,\ ([0-9]+)(\.([0-9][0-9]))?\ (bytes|KiB|MiB|GiB) ]] || return 0
    fraction=${BASH_REMATCH[3]:-00}
    case "${BASH_REMATCH[4]}" in
        KiB) unit=1024 ;;
        MiB) unit=1048576 ;;
        GiB) unit=1073741824 ;;
    esac
    git_bytes=$(((BASH_REMATCH[1] * 100 + 10#$fraction) * unit / 100))
}

# The length of the file, 0 when the server doesn't say. Redirects have headers too
content_length() {
    awk '/^ *HTTP\// { n = 0 }
         tolower($1) == "content-length:" { n = $2 + 0 }
         END { printf "%d", n }' "$1" 2>/dev/null
}

# Reads what a download does and how far it is
look() {
    local name=$1 what='' argument='' bytes=0 elapsed
    # Empty while fetch.sh writes it
    read -r what argument 2>/dev/null < "$state/$name"
    [ -n "$what" ] || return 0
    if [ "$what" != "${phase[$name]}" ]; then
        phase[$name]=$what got[$name]=0 rate[$name]=0 moved[$name]=$now
        old_time[$name]=$now old_bytes[$name]=0 new_time[$name]=$now new_bytes[$name]=0
        if [ "$what" = files ]; then
            read_git "$state/$name.list"
            before[$name]=$git_bytes
        fi
    fi
    percent[$name]=-1 size[$name]=0
    case "$what" in
        archive)
            bytes=$(stat -c %s "$argument" 2>/dev/null) || bytes=0
            if [ "$bytes" -gt 0 ]; then
                size[$name]=$(content_length "$state/$name.headers")
                [ "${size[$name]:-0}" -ge "$bytes" ] || size[$name]=0
                [ "${size[$name]}" = 0 ] || percent[$name]=$((100 * bytes / size[$name]))
            fi ;;
        list|files)
            read_git "$argument"
            bytes=$git_bytes percent[$name]=$git_percent ;;
        done)
            before[$name]=0
            if [ -n "$argument" ]; then
                bytes=$argument
            else
                read_git "$state/$name.list"
                bytes=$git_bytes
                read_git "$state/$name.files"
                bytes=$((bytes + git_bytes))
            fi
            got[$name]=$bytes
            return 0 ;;
        *) return 0 ;;
    esac
    [ "$bytes" = "${got[$name]}" ] || moved[$name]=$now
    got[$name]=$bytes
    elapsed=$((now - old_time[$name]))
    if [ $elapsed -ge 1000 ]; then
        rate[$name]=$(((bytes - old_bytes[$name]) * 1000 / elapsed))
        # A download that began again
        [ "${rate[$name]}" -ge 0 ] || rate[$name]=0
    fi
    if [ $((now - new_time[$name])) -ge 4000 ]; then
        old_time[$name]=${new_time[$name]} old_bytes[$name]=${new_bytes[$name]}
        new_time[$name]=$now new_bytes[$name]=$bytes
    fi
}

# Sets detail: the size, the speed and the time left of a download in words
describe() {
    local name=$1 bytes=${got[$1]} done_percent=${percent[$1]} left=0 have
    case "${phase[$name]}" in
        archive) [ "$bytes" -gt 0 ] || { detail='connecting'; return; } ;;
        list|files)
            [ "$done_percent" -ge 0 ] || { detail='waiting for the server'; return; }
            [ "$done_percent" -lt 100 ] || { detail='unpacking'; return; } ;;
        *) detail=${phase[$name]}; return ;;
    esac
    amount "$bytes"
    have=$text
    if [ "${size[$name]}" -gt 0 ]; then
        amount "${size[$name]}"
        # 1.2/3.4 MiB
        [ "${have#* }" != "${text#* }" ] || have=${have% *}
        have="$have/$text"
        left=$((size[$name] - bytes))
    elif [ "$done_percent" -gt 0 ]; then
        # git counts files, not bytes: a guess
        left=$((bytes * (100 - done_percent) / done_percent))
    fi
    if [ $((now - moved[$name])) -ge 5000 ]; then
        minutes $((now - moved[$name]))
        detail="$have  no data for $text"
        return
    fi
    amount "${rate[$name]}"
    printf -v detail '%15s  %10s' "$have" "$text/s"
    if [ "${phase[$name]}" = list ]; then
        detail+='  file list'
    elif [ $left -gt 0 ] && [ "${rate[$name]}" -gt 0 ]; then
        minutes $((left * 1000 / rate[$name]))
        detail+="  $text left"
    fi
}

# A download that is over gets its line
report() {
    local name=$1 label
    label="$name ${version[$name]}"
    minutes $((now - begin))
    if [ "${phase[$name]}" = failed ]; then
        failed=$((failed + 1))
        if [ $terminal = 1 ]; then
            say "$red$cross$normal $label: not downloaded"
        else
            say "== $label: not downloaded"
        fi
        return
    fi
    local time=$text
    ready=$((ready + 1)) ready_bytes=$((ready_bytes + got[$name]))
    amount "${got[$name]}"
    if [ $terminal = 1 ]; then
        printf -v label '%-20s %10s  %6s' "$label" "$text" "$time"
        say "$green$tick$normal $label"
    else
        say "== $label: ready, $text in $time"
    fi
}

# The live lines. Each has to fit: a wrapped one would break the way back up
draw() {
    local name label bar rest room count=0 more=0 share all_bytes=$ready_bytes all_rate=0
    for name in "${names[@]}"; do
        all_bytes=$((all_bytes + before[$name] + got[$name])) all_rate=$((all_rate + rate[$name]))
        if [ $((count + 3)) -ge "$rows" ]; then
            more=$((more + 1))
            continue
        fi
        describe "$name"
        printf -v label '  %-19s ' "$name ${version[$name]}"
        share=${percent[$name]}
        if [ "$share" -ge 0 ] && [ "$width" -ge 60 ]; then
            printf -v bar '%*s' $((share * 12 / 100)) ''
            printf -v rest '%*s' $((12 - share * 12 / 100)) ''
            room=$((width - ${#label} - 19))
            printf -v share '%3d%%' "$share"
            detail="${detail:0:$room}"
            out+="$label$green${bar// /$full}$normal$dim${rest// /$empty}$normal $share $detail"
        else
            [ "$share" -lt 0 ] || detail="$share%  $detail"
            label+=$detail
            out+=${label:0:$((width - 1))}
        fi
        out+=$'\e[K\n'
        count=$((count + 1))
    done
    if [ $all -gt 1 ]; then
        amount $all_bytes
        label="  $ready of $all ready, $text"
        amount $all_rate
        label+=", $text/s"
        [ $more = 0 ] || label+=", $more more not shown"
        out+=$dim${label:0:$((width - 1))}$normal$'\e[K\n'
        count=$((count + 1))
    fi
    drawn=$count
}

for entry in "$@"; do
    name=${entry%%|*}
    names+=("$name")
    version[$name]=${entry#*|}
    phase[$name]='' percent[$name]=-1 got[$name]=0 before[$name]=0 size[$name]=0 rate[$name]=0
done
all=${#names[@]}
clock
begin=$now last_lines=$now
if [ $terminal = 1 ]; then
    window_size
    trap window_size WINCH
else
    say "== Downloading ${names[*]}"
fi

while :; do
    ended=0
    [ ! -e "$state/end" ] || ended=1
    # fetch.sh was killed
    kill -0 "$parent" 2>/dev/null || exit 0
    clock
    out='' drawn=0
    while IFS= read -r line <&3; do
        say "$pending$line"
        pending=''
    done
    pending+=$line
    running=()
    for name in "${names[@]}"; do
        look "$name"
        case "${phase[$name]}" in
            done|failed) report "$name" ;;
            *)           running+=("$name") ;;
        esac
    done
    names=(${running[@]+"${running[@]}"})
    if [ $terminal = 1 ]; then
        [ $ended = 1 ] || [ ${#names[@]} = 0 ] || draw
        # Over the lines of the last time, in one piece: no flicker
        [ $shown = 0 ] || out=$'\e['"${shown}A$out"
        printf '%s\e[J' "$out"
        shown=$drawn
    elif [ $ended = 0 ] && [ $((now - last_lines)) -ge 15000 ]; then
        last_lines=$now
        for name in ${names[@]+"${names[@]}"}; do
            describe "$name"
            [ "${percent[$name]}" -lt 0 ] || detail="${percent[$name]}%  $detail"
            say "== $name ${version[$name]}: $detail"
        done
    fi
    [ $ended = 0 ] || break
    sleep 0.5
done
[ -z "$pending" ] || printf '%s\n' "$pending"
if [ "$all" -gt 1 ] && [ $failed = 0 ]; then
    amount $ready_bytes
    size_text=$text
    minutes $((now - begin))
    echo "Downloaded $ready libraries, $size_text in $text"
fi
