#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

(($# == 1)) || { echo "usage: playercmds.sh PLAYER_DIR" >&2; exit 2; }
[[ -d $1 ]] || { echo "playercmds.sh: $1 is not a dir" >&2; exit 2; }
top=$(cd "$1" && pwd)
repo=$(cd "$top/.." && pwd)
list=$repo/build/lib/playercmds.txt
[[ -f $list ]] || { echo "playercmds.sh: no $list" >&2; exit 2; }
names='"(/usr)?/s?bin/[A-Za-z0-9_.+-]+"|"/usr/libexec/[A-Za-z0-9_.+/-]+"|"/usr/lib/funeos/[A-Za-z0-9_.+/-]+"'
names+='|"/etc/init\.d/[A-Za-z0-9_.+/-]+"'
calls='(^|[^A-Za-z0-9_])((system|popen)[[:space:]]*\([[:space:](]*"[^" ]+'
calls+='|(execlp|execvp|execvpe)[[:space:]]*\([[:space:]]*"[^"]+"'
calls+='|posix_spawnp[[:space:]]*\([^,]*,[[:space:]]*"[^"]+")'
cond='k[A-Za-z0-9_]+!?=[^[:space:]|]*'
when_re="^(all|-|$cond(\\|$cond)*)\$"

declare -A have called
order=()
fail=0
while IFS= read -r row || [[ -n $row ]]; do
    [[ -n ${row//[[:space:]]/} ]] || continue
    read -r cmd when f extra <<< "$row"
    if [[ -n ${extra:-} || -z ${f:-} || $f == *:* || ! $when =~ $when_re ]]; then
        echo "playercmds.sh: build/lib/playercmds.txt: bad row \"$row\", want COMMAND" \
            "all|-|kTRAIT=VALUE|kTRAIT!=VALUE[|...] FILE" >&2
        exit 2
    fi
    [[ -z ${have[$cmd]:-} ]] || { echo "playercmds.sh: build/lib/playercmds.txt: $cmd listed twice" >&2; exit 2; }
    have[$cmd]=1
    order+=("$cmd $when $f")
done < "$list"

while IFS= read -r -d '' path; do
    rel=${path#"$repo"/}
    while IFS= read -r m; do
        if [[ $m == \"* ]]; then
            m=${m#\"} m=${m%\"}
        else
            m=${m#*\"} m=${m%\"} m=${m%% *}
        fi
        [[ -n $m && -z ${called["$rel $m"]:-} ]] || continue
        called["$rel $m"]=1
        [[ -z ${have[$m]:-} ]] || continue
        echo "playercmds.sh: $rel: $m is not in build/lib/playercmds.txt" >&2
        fail=1
    done < <(grep -oE "$names|$calls" -- "$path" || true)
done < <(find "$top" \( -name out -o -name 'out-*' -o -name cache -o -name work -o -name .git \) -prune -o -type f \
    \( -name '*.cpp' -o -name '*.h' -o -name '*.c' -o -name '*.cc' \) -print0 | sort -z)

for row in "${order[@]}"; do
    read -r cmd when f <<< "$row"
    [[ -z ${called["$f $cmd"]:-} ]] || continue
    if [[ -f $repo/$f ]]; then
        echo "playercmds.sh: build/lib/playercmds.txt: stale row \"$row\": $f no longer calls $cmd" >&2
    else
        echo "playercmds.sh: build/lib/playercmds.txt: stale row \"$row\": no file $f" >&2
    fi
    fail=1
done
((fail == 0)) || exit 1
