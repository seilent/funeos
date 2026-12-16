#!/usr/bin/env bash
set -euo pipefail

[[ ($# == 2 || $# == 3) && -d $1 ]] || { echo "usage: devcheck.sh ROOT BUSYBOX_CONFIG [KERNEL_CONFIG]" >&2; exit 2; }
r=$1
c=$2
k=${3:-}
dt=1
if [[ -n $k ]]; then
    [[ -f $k ]] || { echo "devcheck: no kernel config $k" >&2; exit 1; }
    grep -qx 'CONFIG_DEVTMPFS=y' "$k" || dt=0
fi
bad=0
m="no sbin/mdev"
over="over the kernel devtmpfs"
((dt)) || over="over the early init's /dev"
[[ -f $r/etc/inittab ]] || { echo "devcheck: no $r/etc/inittab" >&2; exit 1; }
awk -v over="$over" '
    { sub(/#.*/, "") }
    NF {
        p = $0
        sub(/^[^:]*:[^:]*:[^:]*:-?/, "", p)
        n = split(p, w, " ")
        gsub(/["\047]/, "", w[n])
        if (w[1] ~ /(^|\/)mount$/ && (w[n] == "/dev" || w[n] == "/dev/")) {
            print "devcheck: etc/inittab:" FNR ": " $0 ": mounts on /dev " over
            f = 1
        }
    }
    END { exit f }' "$r/etc/inittab" >&2 || bad=1
[[ ! -f $r/etc/fstab ]] || awk -v over="$over" '
    { sub(/^[ \t]*#.*/, "") }
    $2 == "/dev" || $2 == "/dev/" { print "devcheck: etc/fstab:" FNR ": " $0 ": mounts on /dev " over; f = 1 }
    END { exit f }' "$r/etc/fstab" >&2 || bad=1
if ((dt == 0)) && [[ ! -e $r/sbin/mdev && ! -L $r/sbin/mdev ]]; then
    echo "devcheck: $k has no CONFIG_DEVTMPFS=y and the image has no sbin/mdev to fill /dev" >&2
    bad=1
fi
if [[ -e $r/sbin/mdev || -L $r/sbin/mdev ]]; then
    if ((dt)); then
        m="mdev leaves mmcblk0, mmcblk1 and every partition of them to devtmpfs"
    else
        m="the kernel has no devtmpfs, mdev makes mmcblk0, mmcblk1 and every partition of them under block/"
    fi
    for o in MDEV FEATURE_MDEV_CONF FEATURE_MDEV_RENAME; do
        grep -qsx "CONFIG_$o=y" "$c" || { echo "devcheck: $c has no CONFIG_$o=y, so mdev drops the ! rules" >&2; bad=1; }
    done
    if [[ ! -f $r/etc/mdev.conf ]]; then
        echo "devcheck: sbin/mdev with no etc/mdev.conf, mdev makes and removes every node" >&2
        bad=1
    else
        for d in mmcblk0 mmcblk0p1 mmcblk0p2 mmcblk0p31 mmcblk1 mmcblk1p1 mmcblk1p2 mmcblk1p31; do
            awk -v d="$d" -v dt="$dt" '
                { sub(/^[ \t]*#.*/, "") }
                NF >= 3 {
                    x = $1
                    k = sub(/^-/, "", x)
                    if (x ~ /^[$@]/ || d !~ ("^(" x ")$"))
                        next
                    if (dt ? $4 != "!" : $4 !~ /^>block\//)
                        exit
                    if (!k) {
                        f = 1
                        exit
                    }
                }
                END { exit !f }' "$r/etc/mdev.conf" && continue
            if ((dt)); then
                echo "devcheck: etc/mdev.conf lets mdev make and remove /dev/$d, which devtmpfs owns" >&2
            else
                echo "devcheck: etc/mdev.conf does not make /dev/$d under block/ by the image's own block rule" >&2
            fi
            bad=1
        done
    fi
fi
((bad == 0)) || exit 1
echo "devcheck: $r: no mount on /dev in etc/inittab or etc/fstab, $m"
