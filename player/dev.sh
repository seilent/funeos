#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
svc= args=()
while (($#)); do
    case $1 in
        --svc) (($# >= 2)) || { echo "dev.sh: --svc wants a helper id" >&2; exit 2; }; svc=$2; shift 2 ;;
        *) args+=("$1"); shift ;;
    esac
done
set -- "${args[@]}"
board=${1:-ap80}
owner=${FUNEOS_DEVLOCK_OWNER:-dev.sh}
lock=${FUNEOS_DEVLOCK:-}
arch=mips
. "$here/dev/boardid.sh"

case $board in
ap80)
    serial=${2:-${ANDROID_SERIAL:-0123456789ABCDEF}}
    dev=/data/funeos/dev
    out=${FUNEOS_PLAYER_OUT:-$here/out}
    lock=${lock:-/tmp/funeos-devlock}
    ;;
v1)
    serial=${2:-}
    [[ -n $serial ]] || case ${ANDROID_SERIAL:-} in fune_v1_?*|funeos_v1_?*|ingenic_?*) serial=$ANDROID_SERIAL ;; esac
    [[ -n $serial ]] || serial=$(adb devices -l | awk '$1 ~ /^(fune_v1|funeos_v1|ingenic)_/ && $2 == "device" {print $1}')
    [[ -n $serial && $serial != *$'\n'* ]] || { echo "dev.sh: want one fune_v1_, funeos_v1_ or ingenic_ device, found '${serial//$'\n'/ }'" >&2; exit 1; }
    dev=/usr/data/funeos/dev
    out=${FUNEOS_PLAYER_OUT:-$here/out/v1}
    lock=${lock:-/tmp/funeos-devlock}
    ;;
r1)
    serial=${2:-}
    [[ -n $serial ]] || case ${ANDROID_SERIAL:-} in usb:?*|fune_r1_?*|funeos_r1_?*|r1_?*) serial=$ANDROID_SERIAL ;; esac
    serial=${serial:-usb:${FUNEOS_R1_USB:-5-2}}
    [[ $serial == usb:?* || $serial == fune_r1_?* || $serial == funeos_r1_?* || $serial == r1_?* ]] || { echo "dev.sh: want usb:PATH or a fune_r1_, funeos_r1_ or r1_ serial for the r1, got '$serial'" >&2; exit 1; }
    dev=/usr/data/funeos/dev
    out=${FUNEOS_PLAYER_OUT:-$here/out/r1}
    lock=${lock:-/tmp/funeos-devlock}
    ;;
a105)
    serial=${2:-${ANDROID_SERIAL:-}}
    [[ -n $serial ]] || serial=$(adb devices -l | awk '$1 ~ /^(fune_a105|funeos_a105)_/ && $2 == "device" {print $1}')
    [[ -n $serial && $serial != *$'\n'* ]] || { echo "dev.sh: want one fune_a105_ or funeos_a105_ device, found '${serial//$'\n'/ }'" >&2; exit 1; }
    dev=/data/funeos/dev
    out=${FUNEOS_PLAYER_OUT:-$here/out/a105}
    lock=${lock:-/tmp/funeos-devlock}
    arch=a64
    ;;
pb)
    echo "dev.sh: pb runs under Blockie's image, the dev push is for the boards" >&2
    exit 2
    ;;
*)
    echo "usage: dev.sh [ap80|v1|r1|a105] [SERIAL] [--svc ID]" >&2
    exit 2
    ;;
esac
[[ $owner =~ ^[A-Za-z0-9._-]+$ ]] || { echo "dev.sh: bad FUNEOS_DEVLOCK_OWNER '$owner'" >&2; exit 2; }
[[ -z $svc || ($board != ap80 && $svc =~ ^[a-z0-9]{1,12}$) ]] ||
    { echo "dev.sh: --svc $svc, want a helper id on the v1 or r1" >&2; exit 2; }
[[ $lock =~ ^/[A-Za-z0-9._/-]+$ ]] || { echo "dev.sh: bad FUNEOS_DEVLOCK '$lock'" >&2; exit 2; }

a() { adb -s "$serial" "$@" < /dev/null; }

if [[ $board != ap80 ]]; then
    [[ $(a get-state 2>/dev/null) == device ]] || { echo "dev.sh: no device $serial" >&2; exit 1; }
    if [[ $board == a105 ]]; then
        soc=$(a shell "grep -o androidboot.hardware=icx1293 /proc/cmdline | head -n 1" | tr -d '\r')
        [[ $soc == androidboot.hardware=icx1293 ]] || { echo "dev.sh: $serial is not an icx1293 (NW-A105) unit" >&2; exit 1; }
    else
        soc=$(a shell "grep -o x1600_halley6 /proc/cpuinfo | head -n 1" | tr -d '\r')
        [[ $soc == x1600_halley6 ]] || { echo "dev.sh: $serial is not an x1600_halley6 board" >&2; exit 1; }
    fi
    id=$(a shell "$boardid" | tr -d '\r' | head -n 1)
    [[ $id == "$board" ]] || { echo "dev.sh: $serial is board '$id', not the $board" >&2; exit 1; }
fi

locked=0
cleanup() {
    ((locked)) || return 0
    [[ $(a shell "rm -rf $lock; [ -e $lock ] || echo ok; true" | tr -d '\r') == ok ]] ||
        echo "dev.sh: left to undo: adb -s $serial shell 'rm -rf $lock'" >&2
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

if [[ $(a shell "mkdir $lock 2>/dev/null && echo $owner > $lock/owner && echo ok; true" | tr -d '\r') == ok ]]; then
    locked=1
else
    held=$(a shell "cat $lock/owner 2>/dev/null; true" | tr -d '\r')
    if [[ -z ${FUNEOS_DEVLOCK_OWNER:-} || $held != "$FUNEOS_DEVLOCK_OWNER" ]]; then
        echo "dev.sh: device lock held by '$held'" >&2
        exit 75
    fi
fi

[[ $(a shell "[ -d /tmp/funeos ] && echo ok; true" | tr -d '\r') == ok ]] ||
    { echo "dev.sh: $serial has no /tmp/funeos, its image is older than this binary's run dir; flash a newer image first" >&2; exit 1; }
BOARD=$board "$here/build.sh" dev
if [[ -n $svc ]]; then
    src=$out/svc/$svc d=$dev/svc/$svc
    [[ -f $src/funeos-$svc && -f $src/manifest ]] ||
        { echo "dev.sh: no $src/funeos-$svc and manifest, $svc is not in build/lib/svc.txt" >&2; exit 1; }
    a shell "mkdir -p $dev/svc && chmod 700 $dev/svc && rm -rf $d.tmp && mkdir -m 700 $d.tmp"
    for f in "funeos-$svc" manifest; do
        a push "$src/$f" "$d.tmp/$f"
        have=$(a shell "md5sum $d.tmp/$f" | cut -c1-32)
        [[ $have == "$(md5sum < "$src/$f" | cut -c1-32)" ]] || { echo "dev.sh: pushed $f md5 $have differs" >&2; exit 1; }
    done
    res=$(a shell "chmod 755 $d.tmp/funeos-$svc && chmod 644 $d.tmp/manifest && chown -R 0:0 $d.tmp && rm -rf $d && mv $d.tmp $d 2>&1")
    res=${res//$'\r'/}
    [[ -z $res ]] || { echo "dev.sh: $res" >&2; exit 1; }
    echo "dev.sh: $d pushed, read by a test key funeos at the helper's next start (a new id at the next funeOS start)"
    exit 0
fi
"$here/dev/mapkeep.sh" --class push "$out/$arch"
want=$(md5sum < "$out/$arch/funeos" | cut -c1-32)
a shell "mkdir -p $dev"
a push "$out/$arch/funeos" "$dev/funeos.tmp"
have=$(a shell "md5sum $dev/funeos.tmp" | cut -c1-32)
[[ $have == "$want" ]] || { echo "dev.sh: pushed md5 $have, local $want" >&2; exit 1; }
if [[ $board != ap80 ]]; then
    res=$(a shell "chmod 755 $dev/funeos.tmp && mv $dev/funeos.tmp $dev/funeos 2>&1")
    res=${res//$'\r'/}
    [[ -z $res ]] || { echo "dev.sh: $res" >&2; exit 1; }
    echo "dev.sh: $dev/funeos md5 $want, runs at the next boot"
    exit 0
fi
res=$(a shell "chmod 755 $dev/funeos.tmp && mv $dev/funeos.tmp $dev/funeos && /usr/bin/funeos.sh restart 2>&1")
res=${res//$'\r'/}
[[ -z $res ]] || { echo "dev.sh: $res" >&2; exit 1; }
sleep 3
a shell "echo runs \$(cat /data/funeos/runs) crashes \$(cat /tmp/funeos/funeos.crashes 2>/dev/null); tail -n 3 /tmp/funeos/funeos.log"
