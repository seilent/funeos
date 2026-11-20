#!/usr/bin/env bash
set -euo pipefail

[[ $# == 2 && -d $1 ]] || { echo "usage: devcheck.sh ROOT BUSYBOX_CONFIG" >&2; exit 2; }
r=$1
c=$2
bad=0
m="no sbin/mdev"
[[ -f $r/etc/inittab ]] || { echo "devcheck: no $r/etc/inittab" >&2; exit 1; }
awk '
    { sub(/#.*/, "") }
    NF {
        p = $0
        sub(/^[^:]*:[^:]*:[^:]*:-?/, "", p)
        n = split(p, w, " ")
        gsub(/["\047]/, "", w[n])
        if (w[1] ~ /(^|\/)mount$/ && (w[n] == "/dev" || w[n] == "/dev/")) {
            print "devcheck: etc/inittab:" FNR ": " $0 ": mounts on /dev over the kernel devtmpfs"
            f = 1
        }
    }
    END { exit f }' "$r/etc/inittab" >&2 || bad=1
[[ ! -f $r/etc/fstab ]] || awk '
    { sub(/^[ \t]*#.*/, "") }
    $2 == "/dev" || $2 == "/dev/" { print "devcheck: etc/fstab:" FNR ": " $0 ": mounts on /dev over the kernel devtmpfs"; f = 1 }
    END { exit f }' "$r/etc/fstab" >&2 || bad=1
if [[ -e $r/sbin/mdev || -L $r/sbin/mdev ]]; then
    m="mdev leaves mmcblk0, mmcblk1 and their p1 to devtmpfs"
    for o in MDEV FEATURE_MDEV_CONF FEATURE_MDEV_RENAME; do
        grep -qsx "CONFIG_$o=y" "$c" || { echo "devcheck: $c has no CONFIG_$o=y, so mdev drops the ! rules" >&2; bad=1; }
    done
    if [[ ! -f $r/etc/mdev.conf ]]; then
        echo "devcheck: sbin/mdev with no etc/mdev.conf, mdev makes and removes every node" >&2
        bad=1
    else
        for d in mmcblk0 mmcblk0p1 mmcblk1 mmcblk1p1; do
            awk -v d="$d" '
                { sub(/^[ \t]*#.*/, "") }
                NF >= 3 {
                    x = $1
                    k = sub(/^-/, "", x)
                    if (x ~ /^[$@]/ || d !~ ("^(" x ")$"))
                        next
                    if ($4 != "!")
                        exit
                    if (!k) {
                        f = 1
                        exit
                    }
                }
                END { exit !f }' "$r/etc/mdev.conf" ||
                { echo "devcheck: etc/mdev.conf lets mdev make and remove /dev/$d, which devtmpfs owns" >&2; bad=1; }
        done
    fi
fi
((bad == 0)) || exit 1
echo "devcheck: $r: no mount on /dev in etc/inittab or etc/fstab, $m"
