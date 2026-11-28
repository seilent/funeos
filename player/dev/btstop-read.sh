#!/bin/sh

usage() {
    echo "usage: btstop-read.sh BLUETOOTHD_LOG [START_BYTE]" >&2
    exit 2
}
[ $# -ge 1 ] && [ $# -le 2 ] || usage
f=$1
o=${2:-0}
case $o in
    '' | *[!0-9]*) usage ;;
esac
[ -f "$f" ] && [ -r "$f" ] || { echo "btstop-read: $f is not a readable file" >&2; exit 2; }
n=$(wc -c < "$f")
[ "$o" -le $n ] || { echo "btstop-read: start $o is past the end of $f ($n bytes)" >&2; exit 2; }
tail -c +$((o + 1)) "$f" | awk '
/Endpoint (un)?registered: sender=[^ ]* path=/ {
    p = $0
    sub(/.* path=/, "", p)
    sub(/ .*/, "", p)
}
/Endpoint registered: sender=[^ ]* path=/ { delete gone[p] }
/Endpoint unregistered: sender=[^ ]* path=/ {
    n++
    if ((p in gone) && !(p in twice)) {
        twice[p] = 1
        d = d "doubled endpoint removal: " p "\n"
    }
    gone[p] = 1
}
END {
    printf "endpoint removals %d\n%s", n, d
    exit d != ""
}'
