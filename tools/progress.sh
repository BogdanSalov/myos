#!/bin/bash
# Shows what a build does: on a terminal one line per finished part and a live line
# with a bar, the number of steps and the time left; without a terminal (CI, a log
# file) one plain line per step. Errors and warnings are always printed whole.
#   tools/progress.sh make -f tools/build.mk TARGET...
#       the recipes say what they do with begin_step and end_step (tools/build.mk); a dry
#       run of the same make counts the steps first
#   tools/progress.sh --lines TOTAL LOG COMMAND...
#       a foreign build that prints one line per step (FFmpeg); its output goes to LOG
set -u

# How long a step of a part takes, compared to compiling a file of the kernel: for the
# time left
weight_of() {
    case "$1" in
        musl)               echo 220 ;;
        libcurl)            echo 100 ;;
        git)                echo 180 ;;
        Browser\ libraries) echo 45 ;;
        "Boot loader")      echo 120 ;;
        "Disk image")       echo 10 ;;
        "C++ library")      echo 8 ;;
        "Compiler library") echo 1 ;;
        *)                  echo 2 ;;
    esac
}

lines=0
if [ "${1-}" = --lines ]; then
    lines=$2 log=$3
    shift 3
fi

# make -n, -q, -t, -s: nothing to show
flags=${MAKEFLAGS-}
flags=${flags%% *}
case "$flags" in
    -*|*=*) ;;
    *[nqts]*) exec "$@" ;;
esac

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
    export BUILD_COLOR=1
fi

declare -A part_total=() part_done=() part_start=() part_shown=() weight=()
declare -A step_part=() step_text=() step_start=() step_log=()
parts=() failed=()
total=0 started=0 finished=0
weight_total=0 weight_done=0 busy=0
stray_ends=0 pending='' shown=0 last_draw=0 last_percent=0 ended=''

# Milliseconds
if [ -n "${EPOCHREALTIME-}" ]; then
    clock() { now=${EPOCHREALTIME/[.,]/}; now=$((now / 1000)); }
else
    clock() { now=$((SECONDS * 1000)); }
fi

# Sets text to m:ss
minutes() { printf -v text '%d:%02d' $(($1 / 60000)) $(($1 / 1000 % 60)); }

add_part() {
    [ -n "${weight[$1]-}" ] && return
    parts+=("$1")
    part_total[$1]=0 part_done[$1]=0
    weight[$1]=$(weight_of "$1")
}

window_size() {
    width=$(stty size 2>/dev/null </dev/tty) && width=${width#* }
    [ "${width:-0}" -gt 0 ] || width=80
}

clear_line() {
    [ $shown = 0 ] || printf '\r\e[K'
    shown=0
}

draw() {
    [ $terminal = 1 ] || return
    clock
    [ $((now - last_draw)) -ge "$1" ] || return
    last_draw=$now
    [ $total -gt 0 ] || return

    # Running steps count for the time they already took, but never as finished
    local key part credit=0 share log_lines current='' newest=0 eta='' bar i
    for key in "${!step_start[@]}"; do
        part=${step_part[$key]}
        if [ $busy -gt 0 ]; then
            share=$((1000 * weight_done * (now - step_start[$key]) / busy))
            if [ -n "${step_log[$key]-}" ]; then
                log_lines=$(wc -l 2>/dev/null < "${step_log[$key]#*|}")
                share=$((1000 * weight[$part] * ${log_lines:-0} / ${step_log[$key]%%|*}))
            fi
            [ $share -lt $((900 * weight[$part])) ] || share=$((900 * weight[$part]))
            credit=$((credit + share))
        fi
        if [ ${step_start[$key]} -ge $newest ]; then
            newest=${step_start[$key]} current=${step_text[$key]}
        fi
    done
    [ $lines = 0 ] || current=$last_line
    local done_weight=$((1000 * weight_done + credit)) all=$((1000 * weight_total))
    [ $all -gt 0 ] || all=1
    local percent=$((100 * done_weight / all))
    [ $percent -lt 100 ] || percent=99
    # The guess about running steps may shrink, the bar doesn't
    [ $percent -ge $last_percent ] || percent=$last_percent
    last_percent=$percent
    # Not from the first few files: too early to know
    if [ $((now - begin)) -ge 3000 ] && [ $percent -ge 3 ]; then
        minutes $(((all - done_weight) / 100 * (now - begin) / (done_weight / 100)))
        eta="  $text left"
    fi
    printf -v bar '%*s' $((percent / 5)) ''
    printf -v i '%*s' $((20 - percent / 5)) ''
    local head
    printf -v head '%3d%%  %d/%d%s  ' $percent $finished $total "$eta"
    local room=$((width - 22 - ${#head} - 1))
    [ $room -gt 0 ] || room=0
    if [ $width -lt 50 ]; then
        printf '\r\e[K%s' "${head:0:$((width - 1))}"
    else
        printf '\r\e[K%s%s%s%s %s%s%s' "$green" "${bar// /$full}" "$normal$dim" "${i// /$empty}" \
            "$normal$head" "$dim${current:0:$room}" "$normal"
    fi
    shown=1
}

# A finished part gets its line
show_part() {
    local count
    [ $terminal = 1 ] || return
    clear_line
    minutes $((now - part_start[$1]))
    count="${part_done[$1]} steps"
    [ "${part_done[$1]}" != 1 ] || count=''
    printf '%s%s%s %-14s %10s  %6s\n' "$green" "$tick" "$normal" "$1" "$count" "$text"
    part_shown[$1]=1
}

begin_step() {
    local key=${1%%|*} rest=${1#*|} part
    part=${rest%%|*}
    clock
    add_part "$part"
    step_part[$key]=$part step_text[$key]=${rest#*|} step_start[$key]=$now
    : "${part_start[$part]:=$now}"
    started=$((started + 1))
    part_started[$part]=$((${part_started[$part]-0} + 1))
    # The dry run can't know everything: a file may change during the build
    if [ ${part_started[$part]} -gt ${part_total[$part]} ]; then
        part_total[$part]=${part_started[$part]}
        total=$((total + 1)) weight_total=$((weight_total + weight[$part]))
    fi
    if [ $terminal = 0 ]; then
        printf '[%*d/%d] %s\n' ${#total} $started $total "${step_text[$key]}"
    fi
}

end_step() {
    local part=${step_part[$1]-}
    [ -n "$part" ] || return
    clock
    finished=$((finished + 1)) weight_done=$((weight_done + weight[$part]))
    busy=$((busy + now - step_start[$1]))
    unset "step_start[$1]" "step_log[$1]"
    part_done[$part]=$((part_done[$part] + 1))
    [ ${part_done[$part]} -lt ${part_total[$part]} ] || show_part "$part"
}

message() {
    # make's own line about a failed recipe names its target
    if [[ $1 =~ ^make.*\*\*\*\ \[([^]]*:\ )?([^]]*)\]\ Error ]]; then
        local text=${step_text[${BASH_REMATCH[2]}]-}
        [ -z "$text" ] || failed+=("$text")
    fi
    clear_line
    printf '%s\n' "$1"
}

handle() {
    case "$1" in
        "@@step "*)
            local rest=${1#@@step }
            begin_step "${rest%%@@*}"
            rest=${rest#*@@}
            # Someone else's line came before the end of this one
            if [ -n "$rest" ]; then
                handle "$rest"
                stray_ends=$((stray_ends + 1))
            fi ;;
        "@@log "*)
            local log_of=${1#@@log } key
            key=${log_of%%|*} log_of=${log_of#*|}
            [ "${log_of%%|*}" -gt 0 ] && step_log[$key]=$log_of ;;
        "@@done "*) end_step "${1#@@done }" ;;
        "@@end "*)  ended=${1#@@end } ;;
        # What a long step is doing: only a log needs all of it
        "== "*) [ $terminal = 1 ] || printf '%s\n' "$1" ;;
        "") if [ $stray_ends -gt 0 ]; then stray_ends=$((stray_ends - 1)); else message ""; fi ;;
        make*": Nothing to be done for "*|make*" is up to date.") ;;
        *)
            if [ $lines = 0 ]; then
                message "$1"
            else
                printf '%s\n' "$1" >> "$log"
                last_line=${1//$'\t'/ }
                finished=$((finished + 1)) weight_done=$finished
                [ $finished -le $total ] || { total=$finished; weight_total=$total; }
            fi ;;
    esac
}

declare -A part_started=()
last_line=''
if [ "$lines" != 0 ]; then
    total=$lines weight_total=$lines
    : > "$log"
else
    # FORCE as an old file: the files checked in every build (their recipes rarely change
    # them) would otherwise count as changed, and with them all that is built from them
    count=$(BUILD_PROGRESS=count "$@" -n -o FORCE) || exit
    while IFS='|' read -r _ part _; do
        add_part "$part"
        part_total[$part]=$((part_total[$part] + 1))
        total=$((total + 1)) weight_total=$((weight_total + weight[$part]))
    done < <(grep '^@@step ' <<< "$count")
fi

if [ $terminal = 1 ]; then
    window_size
    trap window_size WINCH
fi
# Ctrl+C is for make: it stops its jobs and says so, then the pipe ends
trap '' INT
clock
begin=$now

{
    trap - INT
    BUILD_PROGRESS=1 "$@" 2>&1
    echo "@@end $?"
} | {
    while [ -z "$ended" ]; do
        IFS= read -r -t 1 line
        status=$?
        pending+=$line
        if [ $status = 0 ]; then
            handle "$pending"
            pending=''
            draw 100
        elif [ $status -gt 128 ]; then
            draw 900
        else
            [ -z "$pending" ] || handle "$pending"
            break
        fi
    done
    clear_line
    clock
    minutes $((now - begin))
    if [ "${ended:-130}" != 0 ]; then
        [ $lines = 0 ] || exit "${ended:-130}"
        printf '%s%s%s The build stopped after %s\n' "$red" "$cross" "$normal" "$text"
        for step in "${failed[@]}"; do
            printf '  %sFailed:%s %s\n' "$red" "$normal" "$step"
        done
        [ ${#failed[@]} = 0 ] || echo "  The errors are above; make V=1 shows the commands"
        exit "${ended:-130}"
    fi
    if [ $lines = 0 ]; then
        for part in "${parts[@]}"; do
            [ ${part_done[$part]} = 0 ] || [ -n "${part_shown[$part]-}" ] || show_part "$part"
        done
        if [ $finished = 0 ]; then
            echo "Everything is up to date"
        else
            minutes $((now - begin))
            echo "Done in $text"
        fi
    fi
    exit 0
}
