#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

(($# == 1)) || { echo "usage: palcheck.sh PLAYER_DIR" >&2; exit 2; }
[[ -d $1 ]] || { echo "palcheck.sh: $1 is not a dir" >&2; exit 2; }
top=$(cd "$1" && pwd)
list=$top/tools/palcheck.txt
[[ -f $list ]] || { echo "palcheck.sh: no $list" >&2; exit 2; }
end='([^A-Za-z0-9_]|$)'
tok="tok::(color_|light_|accent_light_|accent_h[0-9]|accent_default$end|accent_brightDefault$end|kTokens$end)"
white="(^|[^A-Za-z0-9_])kWhite$end"
mask='mip_(view|build|blocks)\(.*(^|[^A-Za-z0-9_])nullptr([^A-Za-z0-9_]|$)|\.m = nullptr'

declare -A allow seen
while IFS= read -r row || [[ -n $row ]]; do
    [[ -n $row ]] || continue
    f=${row%%|*} rest=${row#*|}
    n=${rest##*|} text=${rest%|*}
    if [[ $row != *"|"*"|"* || -z $f || -z $text || ! $n =~ ^[1-9][0-9]*$ ]]; then
        echo "palcheck.sh: bad row in palcheck.txt: $row" >&2
        exit 2
    fi
    key="$f|$text"
    [[ -z ${allow[$key]:-} ]] || { echo "palcheck.sh: palcheck.txt lists a row twice: $row" >&2; exit 2; }
    allow[$key]=$n
done < "$list"

fail=0
while IFS= read -r -d '' path; do
    rel=${path#"$top"/}
    while IFS= read -r hit; do
        no=${hit%%:*} line=${hit#*:}
        kinds=()
        [[ $rel != ui/palette.cpp && $line =~ $tok ]] && kinds+=(token)
        [[ $line =~ $white ]] && kinds+=(kWhite)
        [[ $line =~ $mask ]] && kinds+=(mask)
        ((${#kinds[@]})) || continue
        text=${line#"${line%%[![:space:]]*}"}
        text=${text%"${text##*[![:space:]]}"}
        key="$rel|$text"
        n=$((${seen[$key]:-0} + 1)) a=${allow[$key]:-0}
        seen[$key]=$n
        if ((n > a)); then
            echo "palcheck.sh: $rel:$no ${kinds[*]}: $text" >&2
            fail=1
        fi
    done < <(grep -nE "$tok|$white|$mask" -- "$path" || true)
done < <(find "$top" \( -name out -o -name 'out-*' -o -name cache -o -name work -o -name .git -o -path "$top/tests" -o \
    -path "$top/tools" \) -prune -o -type f \( -name '*.cpp' -o -name '*.h' \) -print0 | sort -z)
for key in "${!allow[@]}"; do
    n=${seen[$key]:-0} a=${allow[$key]}
    if ((n != a)); then
        echo "palcheck.sh: ${key%%|*} has $n lines \"${key#*|}\", palcheck.txt allows $a" >&2
        fail=1
    fi
done
exit "$fail"
