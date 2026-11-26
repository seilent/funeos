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
p=$(tail -c +$((o + 1)) "$f" | sed -n 's/.*Endpoint unregistered: sender=[^ ]* path=\([^ ]*\).*/\1/p' | sort)
d=$(printf '%s\n' "$p" | uniq -d)
echo "endpoint removals $(printf '%s\n' "$p" | grep -c .)"
[ -n "$d" ] || exit 0
printf 'doubled endpoint removal: %s\n' $d
exit 1
