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
