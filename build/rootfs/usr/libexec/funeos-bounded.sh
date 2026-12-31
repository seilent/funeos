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

card_unstamp() {
    local f=$1/fatcheck.vol w=$1/fatcheck.vol.$$.tmp x m y s= k=
    [ -z "$2" ] && [ -f "$f" ] && grep -q ' closed ' "$f" || return 0
    while read -r x m y; do
        [ "$m" != "$3" ] || s=$x
    done < "$r/proc/mounts"
    [ -z "$s" ] || k=$("$r/usr/bin/funeos-fatck" --key "$r$s" 2> /dev/null)
    k=${k%% *}
    case $k in
        *[!0-9a-f:]* | *:*:* | :* | *:) k=^ ;;
        *:*) k="^${k%:*} ${k#*:} " ;;
        *) k=^ ;;
    esac
    grep -q "$k.* closed " "$f" || return 0
    (umask 077 && sed "/$k/s/ closed [^ ]*\$//" "$f" > "$w") && mv -f "$w" "$f" && sync && return 0
    rm -f "$w"
    say "fatcheck.vol lines not reopened, nothing written to the card"
    return 1
}

card_mark() {
    local dev=$1 at=$2 was=$3 x m o y n= num= cid= ckey= cscale= rw=
    while read -r x m y o y; do
        [ "$m" != "$at" ] || rw=,$o,
    done < "$r/proc/mounts"
    case $rw in *,rw,*) ;; *) return 0 ;; esac
    while read -r x y o x m y; do
        [ "$m" != "$at" ] || num=$o
    done < "$r/proc/self/mountinfo"
    card_volkey "$dev" "$4"
    x=${dev##*/}
    read -r n 2> /dev/null < "$r/sys/class/block/$x/dev"
    read -r cid 2> /dev/null < "$r/sys/block/${x%p[0-9]*}/device/cid"
    if [ -z "$ckey" ] || [ -z "$cid" ] || [ "$cid" != "$was" ] || [ -z "$num" ] || [ "$n" != "$num" ]; then
        say "card $x mounted with no record of its volume"
        return 0
    fi
    echo "$cid" > "$t/funeos.cardcid" && echo "$num $ckey" > "$t/funeos.cardrw" || say "funeos.cardrw not written"
}

card_volkey() {
    local v=$t/funeos-rescue.vol x rc=0
    rm -f "$v"
    "$2" 10 sh -c '"$1" --key "$2" > "$3"' sh "$r/usr/bin/funeos-fatck" "$1" "$v" || rc=$?
    ckey= cscale=
    read -r ckey cscale x 2> /dev/null < "$v"
    rm -f "$v"
    case $ckey in *[!0-9A-Za-z:-]*) ckey= ;; esac
    case $cscale in *[!0-9]*) cscale= ;; esac
    return $rc
}

card_fixdue() {
    local x y
    [ -s "$1" ] || return 1
    [ -z "$cscale" ] || return 0
    if [ -z "$ckey" ]; then
        say "no card key, kept as a pending repair"
        return 0
    fi
    if ! y=$(cat "$1" 2> /dev/null); then
        say "fatfix.pend not read, kept as a pending repair"
        return 0
    fi
    while read -r x y; do
        [ "$x" != "$ckey" ] || return 0
    done << EOF
$y
EOF
    return 1
}

card_sound() {
    local dev=$1 at=$2 try=$3 show=$4 seen=$5 out=$t/funeos-rescue.fatck n=0 rc=0 was u x y
    cans=sound ccls= crep=0 cwhy= ckey= cscale=
    "$try" 10 "$r/usr/bin/funeos-fatck" --probe "$dev" --record "$at/fatcheck.vol" --pend "$at/fatfix.pend" || rc=$?
    case $rc in
        0) return 0 ;;
        5) ;;
        125)
            cans=running
            return 1
            ;;
        *)
            say "card check: funeos-fatck --probe exit $rc"
            cans=unchecked
            return 1
            ;;
    esac
    rc=0
    card_volkey "$dev" "$try" || rc=$?
    if [ $rc = 125 ]; then
        cans=running
        return 1
    fi
    if [ -n "$seen" ] && [ -n "$ckey" ] && [ -f "$seen" ]; then
        while read -r u x y; do
            [ "$u" = "$ckey" ] && ccls=${x%%,*} cwhy=${x#*,} crep=${y:-0}
        done < "$seen"
    fi
    if [ -z "$ccls" ] && [ -n "$cscale" ]; then
        say "card check skipped, scale $cscale, CHECK CARD checks it"
        ccls=0
    fi
    while [ -z "$ccls" ]; do
        "$show"
        rm -f "$out"
        rc=0
        "$try" 310 "$r/usr/bin/funeos-fatck" --claim "$dev" --out "$out" --bound 300000 || rc=$?
        if [ $rc = 125 ]; then
            cans=running
            return 1
        fi
        x=
        { read -r ccls y; read -r x cwhy y; } 2> /dev/null < "$out"
        [ "$x" = why ] || cwhy=
        case $ccls in '' | *[!0-9]*) ccls=none ;; esac
        say "card check class $ccls, exit $rc${cwhy:+, why $cwhy}"
        was=$ckey
        rc=0
        card_volkey "$dev" "$try" || rc=$?
        if [ $rc = 125 ]; then
            cans=running
            return 1
        fi
        if [ "$was" != "$ckey" ]; then
            say "card changed during the check"
            n=$((n + 1))
            ccls=
            [ $n -lt 2 ] || {
                cans=changed
                return 1
            }
            continue
        fi
        if [ "$ccls" = 2 ] &&
            "$r/usr/bin/funeos-fatck" --repairable "$out" --record "$at/fatcheck.vol"; then
            crep=1
        fi
        [ -z "$seen" ] || [ -z "$ckey" ] || echo "$ckey $ccls,$cwhy $crep" >> "$seen"
    done
    case $ccls in
        0 | 6) ;;
        2 | 8) cans=errors ;;
        3) [ "$cwhy" = budget ] || cans=unchecked ;;
        *) cans=unchecked ;;
    esac
    if [ $cans != errors ] && card_fixdue "$at/fatfix.pend"; then
        cans=pending
    fi
    [ $cans = sound ]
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
