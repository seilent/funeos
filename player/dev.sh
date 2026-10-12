#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
out=${FUNEOS_PLAYER_OUT:-$here/out}
serial=${ANDROID_SERIAL:-0123456789ABCDEF}
dev=/data/funeos/dev

a() { adb -s "$serial" "$@"; }

held=$(a shell "[ -d /tmp/funeos-devlock ] && cat /tmp/funeos-devlock/owner 2>/dev/null || echo free" | tr -d '\r')
if [[ $held != free && $held != "${FUNEOS_DEVLOCK_OWNER:-}" ]]; then
    echo "dev.sh: device lock held by '$held'" >&2
    exit 75
fi

"$here/build.sh" mips
want=$(md5sum < "$out/mips/funeos" | cut -c1-32)
a shell "mkdir -p $dev"
a push "$out/mips/funeos" "$dev/funeos.tmp"
have=$(a shell "md5sum $dev/funeos.tmp" | cut -c1-32)
[[ $have == "$want" ]] || { echo "dev.sh: pushed md5 $have, local $want" >&2; exit 1; }
res=$(a shell "chmod 755 $dev/funeos.tmp && mv $dev/funeos.tmp $dev/funeos && /usr/bin/funeos.sh restart 2>&1")
res=${res//$'\r'/}
[[ -z $res ]] || { echo "dev.sh: $res" >&2; exit 1; }
sleep 3
a shell "echo runs \$(cat /data/funeos/runs) crashes \$(cat /tmp/funeos.crashes 2>/dev/null); tail -n 3 /tmp/funeos.log"
