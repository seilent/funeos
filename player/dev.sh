#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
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
lock=${FUNEOS_DEVLOCK:-/tmp/funeos-devlock}
. "$here/dev/boards.sh"

board_facts "$board" ||
    { echo "usage: dev.sh [BOARD] [SERIAL] [--svc ID], BOARD a row of player/board/boards.txt (default ap80)" >&2; exit 2; }
[[ $board_pick != - && $board_data != - ]] || { echo "dev.sh: the $board has no dev push, it has no device pick" >&2; exit 2; }
dev=$board_data/funeos/dev
out=${FUNEOS_PLAYER_OUT:-$repo/player/out}
[[ $board_out == . ]] || out+=/$board_out
arch=$board_arch
garch=$arch
[[ $board != a30 && $board != a40 && $board != a50 ]] || garch=a32g
[[ $owner =~ ^[A-Za-z0-9._-]+$ ]] || { echo "dev.sh: bad FUNEOS_DEVLOCK_OWNER '$owner'" >&2; exit 2; }
[[ -z $svc || ($board != ap80 && $svc =~ ^[a-z0-9]{1,12}$) ]] ||
    { echo "dev.sh: --svc $svc, want a helper id on the v1 or r1" >&2; exit 2; }
[[ $lock =~ ^/[A-Za-z0-9._/-]+$ ]] || { echo "dev.sh: bad FUNEOS_DEVLOCK '$lock'" >&2; exit 2; }

board_find "$board" "${2:-}" || exit 1
serial=$board_unit

a() { adb -s "$serial" "$@" < /dev/null; }

locked=0 pulled=
cleanup() {
    [[ -z $pulled ]] || rm -rf "${pulled:?}"
    ((locked)) || return 0
    [[ $(a shell "rm -rf $lock; [ -e $lock ] || echo ok; true" | tr -d '\r') == ok ]] ||
        echo "dev.sh: left to undo: adb -s $serial shell 'rm -rf $lock'" >&2
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

if [[ $(a shell "umask 077; mkdir $lock 2>/dev/null && echo $owner > $lock/owner && echo ok; true" | tr -d '\r') == ok ]]; then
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
if [[ -z $svc ]]; then
    [[ $(a shell "[ -e $board_data/funeos/player ] || [ -L $board_data/funeos/player ] || echo none; true" |
        tr -d '\r') == none ]] ||
        { echo "dev.sh: $serial holds a player package: Settings > system > ABOUT > BUILT IN PLAYER" >&2; exit 1; }
fi
BOARD=$board "$here/build.sh" dev
if [[ -n $svc ]]; then
    src=$out/svc/$svc d=$dev/svc/$svc
    [[ -f $src/funeos-$svc && -f $src/manifest ]] ||
        { echo "dev.sh: no $src/funeos-$svc and manifest, $svc is not in build/lib/svc.txt" >&2; exit 1; }
    a shell "umask 077; mkdir -p $dev/svc && chown 0:0 $dev/svc && chmod 700 $dev/svc && rm -rf $d.tmp && mkdir -m 700 $d.tmp"
    for f in "funeos-$svc" manifest; do
        a push "$src/$f" "$d.tmp/$f"
        have=$(a shell "md5sum $d.tmp/$f" | cut -c1-32)
        [[ $have == "$(md5sum < "$src/$f" | cut -c1-32)" ]] || { echo "dev.sh: pushed $f md5 $have differs" >&2; exit 1; }
    done
    res=$(a shell "umask 077; chmod 755 $d.tmp/funeos-$svc && chmod 644 $d.tmp/manifest && chown -R 0:0 $d.tmp && rm -rf $d && mv $d.tmp $d 2>&1")
    res=${res//$'\r'/}
    [[ -z $res ]] || { echo "dev.sh: $res" >&2; exit 1; }
    modes=$(a shell "ls -ldn $dev/svc $d" | tr -d '\r' | tr -s ' ' | cut -d' ' -f1,3,4)
    [[ $modes == $'drwx------ 0 0\ndrwx------ 0 0' ]] ||
        { echo "dev.sh: $dev/svc and $d read ${modes//$'\n'/, }, want drwx------ 0 0" >&2; exit 1; }
    echo "dev.sh: $d pushed, read by a test key funeos at the helper's next start (a new id at the next funeOS start)"
    exit 0
fi
mix=$(a shell "[ -f $dev/trustmix ] && [ ! -L $dev/trustmix ] && echo yes; true" | tr -d '\r')
cls=$(a shell "cat /etc/funeos/trust 2> /dev/null; true" | tr -d '\r')
mixed=
if [[ -n $cls ]]; then
    bcls=$(python3 "$here/sig/keys.py" --trust "$repo/build/sign" "$out/$arch/funeos") || bcls=none
    ucls=$cls
    why="$out/$arch/funeos is a $bcls build on a $cls image, its launcher starts /usr/bin/funeos"
else
    pulled=$(mktemp -d "${TMPDIR:-/tmp}/devsh.XXXXXX")
    a pull /usr/bin/funeos "$pulled/funeos" > /dev/null && [[ -s $pulled/funeos ]] ||
        { echo "dev.sh: could not pull /usr/bin/funeos from $serial to compare its test keys" >&2; exit 1; }
    ucls=$(python3 "$here/sig/keys.py" --points "$repo/build/sign" "$pulled/funeos") || exit 1
    bcls=$(python3 "$here/sig/keys.py" --points "$repo/build/sign" "$out/$arch/funeos") || exit 1
    why="$out/$arch/funeos carries the test keys of a $bcls build, the unit's /usr/bin/funeos those of a $ucls build"
fi
if [[ $bcls != "$ucls" || $bcls == mixed ]]; then
    [[ $mix == yes ]] || { echo "dev.sh: $why; $dev/trustmix allows the mix" >&2; exit 1; }
    mixed="dev.sh: pushed under $dev/trustmix, a $bcls build on a $ucls unit"
fi
"$here/dev/mapkeep.sh" --class push "$out/$arch"
want=$(md5sum < "$out/$arch/funeos" | cut -c1-32)
cwant=
if [[ -f $out/devctl && $(cat "$out/devctl") == 1 ]]; then
    [[ -f $out/$arch/funeos-devctl ]] || { echo "dev.sh: no $out/$arch/funeos-devctl, $out/devctl reads 1" >&2; exit 1; }
    cwant=$(md5sum < "$out/$arch/funeos-devctl" | cut -c1-32)
fi
gwant=
if [[ -f $out/$garch/funeos-gl ]]; then
    gwant=$(md5sum < "$out/$garch/funeos-gl" | cut -c1-32)
fi
a shell "umask 077; mkdir -p $dev"
a push "$out/$arch/funeos" "$dev/funeos.tmp"
have=$(a shell "md5sum $dev/funeos.tmp" | cut -c1-32)
[[ $have == "$want" ]] || { echo "dev.sh: pushed md5 $have, local $want" >&2; exit 1; }
if [[ -n $cwant ]]; then
    a push "$out/$arch/funeos-devctl" "$dev/funeos-devctl.tmp"
    have=$(a shell "md5sum $dev/funeos-devctl.tmp" | cut -c1-32)
    [[ $have == "$cwant" ]] || { echo "dev.sh: pushed funeos-devctl md5 $have, local $cwant" >&2; exit 1; }
    ctl="chmod 700 $dev/funeos-devctl.tmp && chown 0:0 $dev/funeos-devctl.tmp"
    ctl+=" && mv $dev/funeos-devctl.tmp $dev/funeos-devctl 2>&1"
else
    ctl="rm -f $dev/funeos-devctl 2>&1"
fi
if [[ -n $gwant ]]; then
    a push "$out/$garch/funeos-gl" "$dev/funeos-gl.tmp"
    have=$(a shell "md5sum $dev/funeos-gl.tmp" | cut -c1-32)
    [[ $have == "$gwant" ]] || { echo "dev.sh: pushed funeos-gl md5 $have, local $gwant" >&2; exit 1; }
    ctl+=" && chmod 755 $dev/funeos-gl.tmp && chown 0:0 $dev/funeos-gl.tmp"
    ctl+=" && mv $dev/funeos-gl.tmp $dev/funeos-gl 2>&1"
else
    ctl+=" && rm -f $dev/funeos-gl 2>&1"
fi
[[ -z $mixed ]] || echo "$mixed"
if [[ $board != ap80 ]]; then
    res=$(a shell "umask 077; $ctl && chmod 755 $dev/funeos.tmp && mv $dev/funeos.tmp $dev/funeos 2>&1")
    res=${res//$'\r'/}
    [[ -z $res ]] || { echo "dev.sh: $res" >&2; exit 1; }
    echo "dev.sh: $dev/funeos md5 $want${cwant:+, $dev/funeos-devctl md5 $cwant}${gwant:+, $dev/funeos-gl md5 $gwant}," \
        "runs at the next boot"
    exit 0
fi
res=$(a shell "umask 077; $ctl && chmod 755 $dev/funeos.tmp && mv $dev/funeos.tmp $dev/funeos && /usr/bin/funeos.sh restart 2>&1")
res=${res//$'\r'/}
[[ -z $res ]] || { echo "dev.sh: $res" >&2; exit 1; }
sleep 3
a shell "echo runs \$(cat /data/funeos/runs) crashes \$(cat /tmp/funeos/funeos.crashes 2>/dev/null); tail -n 3 /tmp/funeos/funeos.log"
