#!/usr/bin/env bash
set -euo pipefail

mtd=$1
out=$2
shift 2
dev=9
vol=/dev/ubi${dev}_0
mnt=/mnt/rootfs

die() {
    echo "kverify: $*" >&2
    exit 1
}

cleanup() {
    umount "$mnt" 2>/dev/null || true
    ubidetach -d "$dev" 2>/dev/null || true
}
trap cleanup EXIT

listing() {
    local root=$1 name=$2
    (cd "$root" && find . -printf '%p\t%y\t%m\t%U\t%G\t%s\t%n\t%l\n' | LC_ALL=C sort) > "$out/$name.list"
    (cd "$root" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) > "$out/$name.sha"
    (cd "$root" && find . -type f -links +1 -printf '%i %p\n' | sort -n \
        | awk '{g[$1]=g[$1] " " $2} END {for (i in g) print g[i]}' | LC_ALL=C sort) > "$out/$name.links"
    (cd "$root" && getfattr -R -h -d -m - . 2>/dev/null || true) > "$out/$name.xattr"
}

update() {
    local n res
    for n in 0 1 2 3 4 5; do
        res=$(ubiupdatevol "$vol" "$1" 2>&1) && return 0
        grep -q "error 16" <<< "$res" && ((n < 5)) || { echo "$res" >&2; return 1; }
        echo "kverify: $vol busy, update retry $((n + 1)) of 5"
        sleep 0.2
    done
}

mkdir -p "$mnt" "$out"
ubiformat -y -q -O 2048 "/dev/mtd$mtd"
ubiattach -m "$mtd" -d "$dev" -O 2048 > /dev/null
leb=$(cat /sys/class/ubi/ubi$dev/eraseblock_size)
[[ $leb == 126976 ]] || die "simulated LEB size $leb, expected 126976"
ubimkvol "/dev/ubi$dev" -N rootfs -S 480 > /dev/null
db=/run/udev/data/c$(cat "/sys/class/ubi/ubi${dev}_0/dev")
for _ in $(seq 100); do
    [[ -e $db ]] && break
    sleep 0.1
done
[[ -e $db ]] || die "udev has not handled $vol after 10 s, no $db"

for spec in "$@"; do
    name=${spec%%=*}
    img=${spec#*=}
    update "$img"
    mount -t ubifs -o ro "$vol" "$mnt"
    listing "$mnt" "$name"
    umount "$mnt"

    mount -t ubifs "$vol" "$mnt"
    echo funeos > "$mnt/tmp/kverify"
    sync
    rm "$mnt/tmp/kverify"
    df -k "$mnt" | tail -1 | awk -v n="$name" '{print n, "rw mount ok, free kB", $4}'
    umount "$mnt"
    mount -t ubifs -o ro "$vol" "$mnt"
    umount "$mnt"
    echo "kverify: $name mounted ro, rw, ro"
done
