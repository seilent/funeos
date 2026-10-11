#!/bin/sh
cd "$(dirname "$0")" || exit 1
if ! mkdir /tmp/funeos-devlock 2>/dev/null; then
    echo "device busy: $(cat /tmp/funeos-devlock/owner 2>/dev/null)"
    exit 75
fi
root=${ROOT:-/mnt/sd_0/.funeos-scale}
data=${DATA:-/data/funeos-scale}
trap 'rm -rf "$root" "$data"; /usr/bin/funeos.sh restart; rm -rf /tmp/funeos-devlock' EXIT
trap 'exit 1' HUP INT TERM
echo player-scale > /tmp/funeos-devlock/owner
/usr/bin/funeos.sh stop
rm -rf "$root" "$data"
t0=$(date +%s)
./funeos-gen "$root" ${ARTISTS:-500} ${ALBUMS:-10} ${TRACKS:-10} || exit 1
sync
t1=$(date +%s)
echo "gen $((t1 - t0)) s"
echo 3 > /proc/sys/vm/drop_caches
echo "== fresh"
./funeos --scan "$root" "$data" /tmp
sync
echo 3 > /proc/sys/vm/drop_caches
echo "== cold rescan"
./funeos --scan "$root" "$data" /tmp
du -s "$data"
t2=$(date +%s)
echo "scans $((t2 - t1)) s"
