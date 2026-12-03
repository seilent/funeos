#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
p=$repo/player
lconf=
[[ ${1:-} != --lists ]] || { lconf=${2:?}; shift 2; }
(($# >= 1)) && [[ $1 =~ ^[a-z0-9]+$ ]] || { echo "usage: values.sh [--lists CONF] BOARD [FLAG...]" >&2; exit 2; }
board=$1
shift
dir=$(awk -v b="name=$board" '{n = 0; o = ""; for (i = 1; i <= NF; i++) {if ($i == b) n = 1; if ($i ~ /^out=/) o = substr($i, 5)}}
    n {print o; exit}' "$p/board/boards.txt")
[[ $dir == . || $dir =~ ^[a-z0-9]+$ ]] || { echo "values.sh: no board $board with an out dir in player/board/boards.txt" >&2; exit 2; }
o=${FUNEOS_PLAYER_OUT:-$p/out}
[[ $dir == . ]] || o=$o/$dir
dst=$o/values.txt
cxx=(g++ -std=c++17 -Wall -Wextra -Werror=switch -DFD_FACTS_VALUES "$@")
if [[ -n $lconf ]]; then
    printf '%s o @tmp/funeos-facts %s -c %s\n' "$lconf" "${cxx[*]}" "$p/tools/facts.cpp"
    exit 0
fi
stamp() {
    local deps
    deps=$(sed -e ':a' -e '/\\$/{N;s/\\\n//;ba' -e '}' -e q "$1")
    read -r -a deps <<< "${deps#*:}"
    { printf '%s\n' "$@"; md5sum "${deps[@]}"; } | md5sum | cut -c1-32
}
if [[ -f $dst && -f $dst.d && -f $dst.sum ]] && [[ $(stamp "$dst.d" "$@" 2> /dev/null) == "$(< "$dst.sum")" ]]; then
    cat "$dst"
    exit 0
fi
t=$(mktemp -d "${TMPDIR:-/tmp}/values.XXXXXX")
trap 'rm -rf "${t:?}"' EXIT
"${cxx[@]}" -MMD -MF "$t/facts.d" -MT funeos-facts -o "$t/funeos-facts" "$p/tools/facts.cpp" ||
    { echo "values.sh: player/tools/facts.cpp does not build for board $board" >&2; exit 1; }
"$t/funeos-facts" values > "$t/values.txt" || { echo "values.sh: the values printer failed for board $board" >&2; exit 1; }
h=$board
case $board in a40 | a50) h=a30 ;; esac
want=$({ python3 "$repo/build/lib/traitdiff.py" --names "$p/board/$h.h"
    python3 "$repo/build/lib/traitdiff.py" --names "$p/board/board.h"; } | sort -u)
got=$(awk '$1 == "trait" {print $2}' "$t/values.txt" | sort)
[[ $got == "$want" ]] || { echo "values.sh: player/tools/facts.cpp prints other traits than player/board/$h.h declares:" \
    "$(comm -3 <(echo "$want") <(echo "$got") | tr -s ' \t\n' ' ')" >&2; exit 1; }
want=$({ sed -n 's/^#define \(FD_[A-Z0-9_]*\) .*/\1/p' "$p/board/board.h"; echo FD_NET; } | sort -u)
got=$(awk '$1 == "macro" {print $2}' "$t/values.txt" | sort)
[[ $got == "$want" ]] || { echo "values.sh: player/tools/facts.cpp prints other macros than player/board/board.h defines:" \
    "$(comm -3 <(echo "$want") <(echo "$got") | tr -s ' \t\n' ' ')" >&2; exit 1; }
mkdir -p "$o"
cp "$t/values.txt" "$dst.$$.tmp"
mv -f "$dst.$$.tmp" "$dst"
cp "$t/facts.d" "$dst.d"
stamp "$dst.d" "$@" > "$dst.sum.$$.tmp"
mv -f "$dst.sum.$$.tmp" "$dst.sum"
cat "$dst"
