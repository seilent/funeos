#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

(($# == 1)) || { echo "usage: boardifs.sh PLAYER_DIR" >&2; exit 2; }
[[ -d $1 ]] || { echo "boardifs.sh: $1 is not a dir" >&2; exit 2; }
top=$(cd "$1" && pwd)
list=$top/tools/boardifs.txt
[[ -f $list ]] || { echo "boardifs.sh: no $list" >&2; exit 2; }
re='^[[:space:]]*#[[:space:]]*(el)?if(n?def)?([^A-Za-z0-9_].*)?[^A-Za-z0-9_](FD_BOARD_[A-Z0-9_]+|FD_NET|FD_PREFETCH)([^A-Za-z0-9_]|$)'
declare -A row=() step=() mode=() have=()
while read -r f n s m rest; do
    [[ -n $f && $n =~ ^[0-9]+$ && $s =~ ^[A-Za-z0-9]+$ && ($m == warn || $m == fail) && -z $rest ]] ||
        { echo "boardifs.sh: bad row '$f $n $s $m${rest:+ $rest}' in tools/boardifs.txt" >&2; exit 2; }
    [[ -z ${row[$f]:-} ]] || { echo "boardifs.sh: $f has two rows in tools/boardifs.txt" >&2; exit 2; }
    row[$f]=$n step[$f]=$s mode[$f]=$m
done < "$list"
files=()
while IFS= read -r -d '' f; do
    files+=("${f#./}")
done < <(cd "$top" && find . \( -path ./board -o -name out -o -name 'out-*' -o -name work -o -name cache -o -name .git \) \
    -prune -o -type f \( -name '*.c' -o -name '*.cpp' -o -name '*.h' -o -name '*.S' \) -print0)
t=$(mktemp "${TMPDIR:-/tmp}/boardifs.XXXXXX")
trap 'rm -f "${t:?}"' EXIT
rc=0
((${#files[@]} == 0)) || (cd "$top" && grep -aHcE "$re" -- "${files[@]}") > "$t" || rc=$?
((rc <= 1)) || { echo "boardifs.sh: grep failed" >&2; exit 2; }
while IFS= read -r l; do
    have[${l%:*}]=${l##*:}
done < "$t"
fail=0
mapfile -t keys < <(printf '%s\n' "${!have[@]}" | sort)
for f in "${keys[@]}"; do
    [[ -n $f ]] || continue
    n=${have[$f]}
    ((n)) || continue
    if [[ -z ${row[$f]:-} ]]; then
        echo "boardifs.sh: warning: $f has $n board lines and no row in tools/boardifs.txt" >&2
    elif ((n > ${row[$f]})); then
        if [[ ${mode[$f]} == fail ]]; then
            echo "boardifs.sh: $f has $n board lines, its row allows ${row[$f]} (${step[$f]})" >&2
            fail=1
        else
            echo "boardifs.sh: warning: $f has $n board lines, its row says ${row[$f]} (${step[$f]})" >&2
        fi
    fi
done
mapfile -t keys < <(printf '%s\n' "${!row[@]}" | sort)
for f in "${keys[@]}"; do
    [[ -z $f || -n ${have[$f]:-} || ${mode[$f]} == warn ]] ||
        echo "boardifs.sh: warning: tools/boardifs.txt has a fail row for $f, which is gone" >&2
done
exit "$fail"
