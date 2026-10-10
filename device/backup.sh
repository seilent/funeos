#!/bin/sh
here=$(cd "$(dirname "$0")" && pwd)
. "$here/player.sh"

sd=/mnt/sd_0
dst=${1:-$sd/funeos-backup}
case $dst in
    *..*) echo "destination must not contain .."; exit 1 ;;
    $sd/*) ;;
    *) echo "destination must be under $sd"; exit 1 ;;
esac
if ! grep -q " $sd " /proc/mounts; then
    echo "$sd is not mounted"
    exit 1
fi
need=0
for size in $(sed -n 's/^mtd[0-9]*: \([0-9a-f]*\) .*/\1/p' /proc/mtd); do
    need=$((need + 0x$size / 1024))
done
free=$(df -k "$sd" | awk 'NR > 1 {l = l " " $0} END {n = split(l, a, " "); for (i = 2; i <= n; i++) if (a[i] ~ /%$/) print a[i - 1]}')
case $free in
    ''|*[!0-9]*) echo "cannot read free space of $sd"; exit 1 ;;
esac
if [ "$free" -lt $((need + 4096)) ]; then
    echo "$sd has $free kB free, need $need kB plus 4096"
    exit 1
fi
mkdir -p "$dst" || exit 1
cd "$dst" || exit 1

{
    echo "== date"; date
    echo "== uname"; uname -a
    echo "== cmdline"; cat /proc/cmdline
    echo "== mtd"; cat /proc/mtd
    echo "== mounts"; cat /proc/mounts
    echo "== df"; df
    echo "== meminfo"; cat /proc/meminfo
    echo "== cpuinfo"; cat /proc/cpuinfo
    echo "== version"; cat /etc/version* /usr/resource/system_attribute/* 2>/dev/null
    for u in /sys/class/ubi/ubi*; do
        [ -d "$u" ] || continue
        echo "== $u"
        for f in "$u"/*; do
            [ -f "$f" ] && echo "$(basename "$f")=$(cat "$f" 2>/dev/null)"
        done
    done
    echo "== ps"; ps
    echo "== dmesg"; dmesg
} > info.txt 2>&1

ro_mounts=""
quiesce() {
    trap 'release; restart_player' EXIT
    trap 'exit 1' HUP INT TERM
    stop_player || exit 1
    sync
    for m in /data /; do
        if mount -o remount,ro "$m" 2>/dev/null; then
            ro_mounts="$ro_mounts $m"
            echo "$m remounted ro for the dump" >> info.txt
        else
            echo "$m stayed rw during the dump, its partition may be inconsistent" >> info.txt
        fi
    done
}
release() {
    for m in $ro_mounts; do
        mount -o remount,rw "$m"
    done
    ro_mounts=""
}

sed -n 's/^\(mtd[0-9]*\): \([0-9a-f]*\) \([0-9a-f]*\) "\(.*\)"$/\1 \2 \3 \4/p' /proc/mtd > mtd.list
: > md5.txt
quiesce
while read -r dev size erase name; do
    bytes=$((0x$size))
    bs=$((0x$erase))
    count=$((bytes / bs))
    echo "dumping /dev/$dev ($name, $bytes bytes)"
    dd if="/dev/$dev" of="$dev.bin" bs="$bs" count="$count" conv=noerror,sync 2> "$dev.dd.log"
    md5sum "$dev.bin" >> md5.txt
done < mtd.list
release
sync
echo "backup in $dst"
cat md5.txt
