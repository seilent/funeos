#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
. "$here/boards.sh"
serial=${ANDROID_SERIAL:-}
owner=${FUNEOS_DEVLOCK_OWNER:-drainlog}
dev=/data/funeos/dev
mixd=/data/funeos-drain
remote=${FUNEOS_ADB_HOST:-}
rdir=${FUNEOS_ADB_DIR:-}

usage() { echo "usage: drainlog.sh [--serial SERIAL] start [interval] | stop | status | pull" >&2; exit 2; }
while (($#)); do
    case $1 in
        --serial) (($# > 1)) && [[ -n $2 ]] || usage; serial=$2; shift 2 ;;
        *) break ;;
    esac
done
(($#)) || usage
cmd=$1
shift
case $cmd in
    start) (($# <= 1)) || usage; iv=${1:-60}; [[ $iv =~ ^[1-9][0-9]*$ ]] || usage ;;
    stop|status|pull) (($# == 0)) || usage ;;
    *) usage ;;
esac
[[ $owner =~ ^[A-Za-z0-9._-]+$ ]] || { echo "drainlog.sh: bad FUNEOS_DEVLOCK_OWNER '$owner'" >&2; exit 2; }

board_facts v1 && pre=${board_serials[*]} && board_facts ap80 && pre+=" ${board_serials[*]}" || exit 1

list() {
    if [[ $1 == local ]]; then
        adb devices -l < /dev/null 2>/dev/null
    else
        ssh -o ConnectTimeout=5 "$remote" adb devices -l < /dev/null 2>/dev/null
    fi | awk -v want="$serial" -v at="$1" -v pre="$pre" 'function ours(s, i, n, p) { n = split(pre, p, " "); for (i = 1; i <= n; i++) if (index(s, p[i]) == 1) return 1; return 0 } $2 == "device" && (want == "" ? ours($1) : $1 == want || (want ~ /^usb:/ && index(" " $0 " ", " " want " "))) {print at, want == "" ? $1 : want}'
}
mapfile -t found < <(list local || true; [[ -z $remote ]] || list remote || true)
((${#found[@]} == 1)) || { echo "drainlog.sh: want one device on this host${remote:+ or $remote}, found ${#found[@]}: ${found[*]}" >&2; exit 1; }
read -r at serial <<< "${found[0]}"
[[ $at == local || -n $rdir ]] || { echo "drainlog.sh: $serial is on $remote, set FUNEOS_ADB_DIR to a dir there" >&2; exit 2; }

a() {
    if [[ $at == local ]]; then
        adb -s "$serial" "$@" < /dev/null
    else
        ssh "$remote" "$(printf '%q ' adb -s "$serial" "$@")" < /dev/null
    fi
}
D() { a shell "umask 077; $*" | tr -d '\r'; }
id=$(D "$boardid" | head -n 1)
board_facts ap80 && board_ours "$serial" && want=ap80 || want=v1
board_facts "$want" || exit 1
[[ $id == "$board_idname" ]] || { echo "drainlog.sh: $serial on $at is board '$id', not the $want" >&2; exit 1; }

locked=0
cleanup() {
    ((locked)) || return 0
    [[ $(D "rm -rf /tmp/funeos-devlock; [ -e /tmp/funeos-devlock ] || echo ok; true") == ok ]] ||
        echo "drainlog.sh: left to undo: adb -s $serial shell 'rm -rf /tmp/funeos-devlock'" >&2
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

lock() {
    if [[ $(D "mkdir /tmp/funeos-devlock 2>/dev/null && echo $owner > /tmp/funeos-devlock/owner && echo ok; true") == ok ]]; then
        locked=1
        return
    fi
    held=$(D "cat /tmp/funeos-devlock/owner 2>/dev/null; true")
    if [[ -z ${FUNEOS_DEVLOCK_OWNER:-} || $held != "$FUNEOS_DEVLOCK_OWNER" ]]; then
        echo "drainlog.sh: device lock held by '$held'" >&2
        exit 75
    fi
}

cardir() { D "for m in /usr/data/mnt/sd_0 /mnt/sd_0; do grep -q \" \$m \" /proc/mounts && { echo \$m/funeos/drain; break; }; done; true"; }

clean() {
    local left
    left=$(D "sh $dev/drain.sh status 2>/dev/null | head -n 1 | grep -qx 'not running' && rm -f $dev/drain.sh /tmp/funeos-drain.pid; rm -rf /tmp/funeos-drain.log $dev/drain.sh.tmp $mixd; ls -d /tmp/funeos-drain.log /tmp/funeos-drain.pid $dev/drain.sh $dev/drain.sh.tmp $mixd 2>/dev/null; true")
    [[ -z $left ]] || { echo "drainlog.sh: left on $serial: $left" >&2; exit 1; }
    echo "drainlog.sh: no drain file left on $serial"
}

push() {
    local src=$here/drain.sh want have res
    want=$(md5sum < "$src" | cut -c1-32)
    if [[ $at == local ]]; then
        a push "$src" "$dev/drain.sh.tmp" > /dev/null
    else
        ssh "$remote" "mkdir -p $rdir && cat > $rdir/drain.sh" < "$src"
        ssh "$remote" "adb -s $serial push $rdir/drain.sh $dev/drain.sh.tmp > /dev/null && rm -f $rdir/drain.sh" < /dev/null
    fi
    have=$(D "md5sum $dev/drain.sh.tmp" | cut -c1-32)
    [[ $have == "$want" ]] || { echo "drainlog.sh: pushed md5 $have, local $want" >&2; exit 1; }
    res=$(D "chmod 600 $dev/drain.sh.tmp && mv $dev/drain.sh.tmp $dev/drain.sh 2>&1")
    [[ -z $res ]] || { echo "drainlog.sh: $res" >&2; exit 1; }
}

push_mixer() {
    local bt=${FUNEOS_BT_OUT:-$repo/player/bt/out} tar want have free
    [[ $(D "[ -x /usr/bin/amixer ] && [ -f /usr/share/alsa/alsa.conf ] && echo yes; true") != yes ]] || return 0
    [[ -x $bt/bin/amixer && -f $bt/alsa/alsa.conf ]] ||
        { echo "drainlog.sh: no amixer in the image and none in $bt, run player/bt/build.sh" >&2; exit 1; }
    free=$(D "df -k /data | tail -n 1 | sed 's/.* \([0-9][0-9]*\)  *[0-9][0-9]*% .*/\1/'")
    [[ $free =~ ^[0-9]+$ ]] && ((free >= 3072)) ||
        { echo "drainlog.sh: /data has '$free' kB free, amixer needs 3072" >&2; exit 1; }
    tar=$(mktemp)
    tar -C "$bt" --owner=0 --group=0 -cf "$tar" bin/amixer alsa || { rm -f "$tar"; exit 1; }
    want=$(md5sum < "$tar" | cut -c1-32)
    D "rm -rf $mixd; mkdir -m 700 $mixd; true"
    if [[ $at == local ]]; then
        a push "$tar" "$mixd/set.tar" > /dev/null || true
    else
        ssh "$remote" "mkdir -p $rdir && cat > $rdir/set.tar" < "$tar" &&
            ssh "$remote" "adb -s $serial push $rdir/set.tar $mixd/set.tar > /dev/null; rm -f $rdir/set.tar" < /dev/null || true
    fi
    rm -f "$tar"
    have=$(D "md5sum $mixd/set.tar" | cut -c1-32)
    [[ $have == "$want" && $(D "cd $mixd && tar -xf set.tar && rm set.tar && ALSA_CONFIG_DIR=$mixd/alsa bin/amixer info > /dev/null 2>&1 && echo ok; true") == ok ]] || {
        D "rm -rf $mixd; true"
        echo "drainlog.sh: amixer was not placed or does not run in $mixd (pushed md5 $have, local $want)" >&2
        exit 1
    }
}

case $cmd in
start)
    lock
    D "mkdir -p $dev; true"
    [[ $(D "sh $dev/drain.sh status 2>/dev/null | head -n 1; true") != running* ]] ||
        { echo "drainlog.sh: already running on $serial" >&2; D "sh $dev/drain.sh status"; exit 1; }
    push
    (push_mixer) || { clean; exit 1; }
    res=$(D "sh $dev/drain.sh start $iv 2>&1; true")
    grep -q '^drain\.sh: pid ' <<< "$res" || { echo "$res" >&2; clean; exit 1; }
    echo "$res"
    ;;
stop)
    lock
    D "[ -f $dev/drain.sh ] && sh $dev/drain.sh stop || echo 'drainlog.sh: no drain.sh on the device'"
    ended=0
    for ((i = 0; i < 50; i++)); do
        [[ $(D "[ -e $dev/drain.sh ] || [ -e /tmp/funeos-drain.pid ] || echo ended; true") == ended ]] && { ended=1; break; }
        sleep 0.1
    done
    ((ended)) || [[ $(D "sh $dev/drain.sh status 2>/dev/null | head -n 1; true") == "not running" ]] || { echo "drainlog.sh: the drain did not end on $serial: $dev/drain.sh or /tmp/funeos-drain.pid left" >&2; exit 1; }
    D "rm -rf $mixd; true"
    dir=$(cardir)
    if [[ -n $dir && -n $(D "ls $dir/*.csv 2>/dev/null; true") ]]; then
        echo "drainlog.sh: the drain ended, its CSV waits for drainlog.sh pull"
    else
        clean
    fi
    ;;
status)
    echo "drainlog.sh: $serial on $at"
    D "[ -f $dev/drain.sh ] && sh $dev/drain.sh status || echo 'no drain.sh on the device'"
    ;;
pull)
    lock
    dir=$(cardir)
    [[ $dir =~ ^/[A-Za-z0-9._/-]+/funeos/drain$ ]] || { echo "drainlog.sh: no card mounted on $serial" >&2; exit 1; }
    mapfile -t csvs < <(D "for f in $dir/*.csv; do [ -f \"\$f\" ] && echo \"\$f\"; done; true")
    ((${#csvs[@]})) || { echo "drainlog.sh: no CSV in $dir" >&2; exit 1; }
    for f in "${csvs[@]}"; do
        [[ ${f%/*} == "$dir" && ${f##*/} =~ ^[A-Za-z0-9._+-]+\.csv$ ]] || { echo "drainlog.sh: '$f' in $dir is not a CSV name drainlog.sh pulls" >&2; exit 1; }
    done
    if [[ $at == local ]]; then
        dest=$repo/bench/out/drain
        mkdir -p "$dest"
    else
        dest=$rdir/drain
        ssh "$remote" "mkdir -p $dest" < /dev/null
    fi
    for f in "${csvs[@]}"; do
        if [[ $at == local ]]; then
            a pull "$f" "$dest/" > /dev/null
        else
            ssh "$remote" "adb -s $serial pull $f $dest/ > /dev/null" < /dev/null
        fi
        echo "drainlog.sh: $at:$dest/${f##*/}"
    done
    [[ $(D "[ -e /tmp/funeos-drain.pid ] && echo running; true") == running ]] || clean
    ;;
esac
