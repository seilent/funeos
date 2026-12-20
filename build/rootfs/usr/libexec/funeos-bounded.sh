bounded_run() {
    local s=$1 tell=$2 out=$3 stuck=$4 c=$5 p i=0 a b st x
    shift 5
    "$c" "$@" < /dev/null >> "$out" 2>&1 &
    p=$!
    bounded_pid=$p
    while read -r a b st x 2>/dev/null < "/proc/$p/stat" && [ "$st" != Z ]; do
        if [ $i -ge $((s * 5)) ]; then
            $stuck
            $tell "${c##*/} $* still running after $s s, left running"
            return 1
        fi
        sleep 0.2
        i=$((i + 1))
    done
    wait "$p"
}

card_host() {
    chost= blk=/dev
    case $1 in
        a105) chost=30b50000.mmc ;;
        dx160) chost=ff0c0000.dwmmc ;;
        m500 | r4) chost=4784000.sdhci ;;
        a30 | a40 | a50) chost=mtk-msdc.1 blk=/dev/block ;;
    esac
}

layout_run() {
    local dev=$1 dir=$2 x=
    shift 2
    [ ! -e "$dir/format.pend" ] || read -r x 2> /dev/null < "$r/sys/block/${dev##*/}/device/cid"
    "$@" --layout "$dev" ${x:+--fmtpend "$dir/format.pend" --cid "$x"}
}

layout_line() {
    local x
    lfs= lnode= lrec=
    read -r lfs lnode x x x lrec x 2> /dev/null < "$1"
    case $lnode in - | "$2" | "$2"p[1-9] | "$2"p[1-9][0-9]) return 0 ;; esac
    return 1
}

card_start() {
    local s
    s=$(cat "$2/$1/stat" 2> /dev/null) || return 0
    s=${s##*\)}
    set -f
    set -- $s
    set +f
    echo "${20:-}"
}

card_holds() {
    { ls -ld "$3/$1/cwd" "$3/$1/root"; ls -l "$3/$1/fd"; } 2> /dev/null | {
        while IFS= read -r l; do
            case $l in *" -> $2" | *" -> $2/"*) exit 0 ;; esac
        done
        exit 1
    }
}

card_adbd() {
    local n u x
    case $(ls -l "$1/exe" 2> /dev/null) in
        *" -> /usr/bin/adbd" | *" -> /sbin/adbd") ;;
        *) return 1 ;;
    esac
    u=
    while read -r n u x; do
        [ "$n" = Uid: ] && break
        u=
    done 2> /dev/null < "$1/status"
    [ "$u" = 0 ]
}

card_holders() {
    local m=$1 at=$2 skip=" 1 ${3:-} " p f c s
    p=$$
    while :; do
        case $p in '' | 0 | 1 | *[!0-9]*) break ;; esac
        case $skip in *" $p "*) break ;; esac
        skip="$skip$p "
        s=$(cat "$at/$p/stat" 2> /dev/null) || break
        s=${s##*\)}
        set -f
        set -- $s
        set +f
        p=${2:-}
    done
    for f in "$at"/[0-9]*; do
        p=${f##*/}
        case $skip in *" $p "*) continue ;; esac
        c=
        read -r c 2> /dev/null < "$f/comm"
        [ "$c" != adbd ] || ! card_adbd "$f" || continue
        card_holds "$p" "$m" "$at" || continue
        s=$(card_start "$p" "$at")
        echo "$p ${s:-?} ${c:-?}"
    done
}

cardrec_line() {
    local b= u= x
    read -r b 2> /dev/null < "$r/proc/sys/kernel/random/boot_id"
    read -r u x 2> /dev/null < "$r/proc/uptime"
    echo "${b:-none} $1 at $(date +%s) up ${u:-?} then $2: $3" | cut -b 1-1019
}

cardrec_put() {
    local f=$1/sd.close.$2.tmp
    [ -d "$1" ] || return 1
    rm -f "$f" && (umask 077 && echo "$3" | cut -b 1-1024 > "$f") && mv -f "$f" "$1/sd.close" &&
        "$r/usr/bin/funeos-syncfs" "$r/data" && return 0
    rm -f "$f"
    return 1
}

cardrec_drop() {
    local a= x
    case $2 in '' | none) return 0 ;; esac
    read -r a x 2> /dev/null < "$1/sd.close"
    [ "$a" = "$2" ] || return 0
    rm -f "$1/sd.close" || return 1
    "$r/usr/bin/funeos-syncfs" "$r/data" || return 2
}

funeos_players() {
    local w="$1/usr/bin/funeos $2/dev/funeos $2/player/funeos" at=$3 b=$4 f a p x
    for f in "$at"/[0-9]*/cmdline; do
        a=$(tr '\0' ' ' 2> /dev/null < "$f")
        set -f
        set -- $a
        set +f
        if [ "$b" = a105 ]; then
            x=
            for p in "$@"; do
                [ "$p" != --recovery ] || x=1
            done
            [ -z "$x" ] || continue
        fi
        for p in $w; do
            [ "${1:-}" = "$p" ] || [ "${2:-}" = "$p" ] || continue
            a=${f%/cmdline}
            echo "${a##*/}"
            break
        done
    done
}
