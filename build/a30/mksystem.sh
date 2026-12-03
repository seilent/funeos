#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
size=$((0x32000000))
die() {
    echo "mksystem: $*" >&2
    exit 1
}
(($# == 7)) || { echo "usage: mksystem.sh MODEL STOCK PAYLOAD MANIFEST E2FS NEWDIR IMG, in podman unshare" >&2; exit 2; }
model=$1 stock=$2 pay=$3 man=$4 e2=$5 d=$6 img=$7
[[ $(id -u) == 0 ]] || die "uid $(id -u), run it inside podman unshare"
[[ ${SOURCE_DATE_EPOCH:-} =~ ^[0-9]+$ ]] || die "no SOURCE_DATE_EPOCH"
[[ ! -e $d && ! -e $img ]] || die "$d or $img exists"
mkdir "$d"
python3 "$here/sysimg.py" expect "$here/system.txt" "$model" "$stock" "$man" "$d/expect.list"
python3 "$here/sysimg.py" compose "$here/system.txt" "$model" "$stock" "$pay" "$man" "$d/tree"
h=$(sha256sum < "$d/expect.list" | cut -c1-64)
u=${h:0:8}-${h:8:4}-${h:12:4}-${h:16:4}-${h:20:12}
s=${h:32:8}-${h:40:4}-${h:44:4}-${h:48:4}-${h:52:12}
truncate -s "$size" "$img"
MKE2FS_CONFIG=$here/rootfs/etc/mke2fs.conf "$e2/mke2fs" -q -F -t ext4 -T default -b 4096 -m 0 -U "$u" \
    -E "hash_seed=$s,root_owner=0:0" -d "$d/tree" "$img" $((size / 4096)) > /dev/null ||
    die "mke2fs of ${img##*/} from $d/tree failed"
python3 "$here/sysimg.py" meta "$d/expect.list" "$d/labels" "$d/meta.cmds"
"$e2/debugfs" -w -f "$d/meta.cmds" "$img" > "$d/meta.out" 2> "$d/meta.err" ||
    die "debugfs sif and ea_set failed, $d/meta.err"
! grep -qv '^debugfs [0-9]' "$d/meta.err" ||
    die "debugfs sif or ea_set: $(grep -v '^debugfs [0-9]' "$d/meta.err" | head -n 3)"
rm -rf "${d:?}/tree"
echo "mksystem: ${img##*/} $size bytes, uuid $u, $(grep -c . "$d/expect.list") entries as $d/expect.list"
