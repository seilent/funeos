#!/usr/bin/env bash
set -euo pipefail

[[ $# == 1 && -d $1 ]] || { echo "usage: buscheck.sh ETC_FUNEOS_BT_DIR" >&2; exit 2; }
d=$1
conf=$d/system.conf
[[ -f $conf ]] || { echo "buscheck: no $conf" >&2; exit 1; }
users=$(grep -o '<[a-z]* user="[^"]*"' "$conf" | grep -v '<policy ' || true)
[[ $users == '<allow user="root"' ]] || { echo "buscheck: $conf lets [$users] connect, want root only" >&2; exit 1; }
for f in "$d"/system.d/*.conf; do
    [[ -e $f ]] || continue
    awk -v f="$f" '
        /<policy[^>]*user="root"/ { root = 1 }
        /<policy/ && !/user="root"/ { root = 0 }
        /<\/policy>/ { root = 0 }
        /<allow[^>]*(own|own_prefix|send_destination)=/ && !root { print "buscheck: " f ":" NR ": " $0; bad = 1 }
        /<allow[^>]*[ \t](user|group)=/ { print "buscheck: " f ":" NR ": " $0; bad = 1 }
        END { exit bad }' "$f" || exit 1
done
echo "buscheck: $d lets only root connect and own or call a name, no system.d file lets a user or group connect"
