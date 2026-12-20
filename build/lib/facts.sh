#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
p=$repo/player
lconf=
[[ ${1:-} != --lists ]] || { lconf=${2:?}; shift 2; }
(($# == 1)) && [[ $1 =~ ^[a-z0-9]+$ ]] || { echo "usage: facts.sh [--lists CONF] BOARD" >&2; exit 2; }
board=$1
row=$(awk -v b="name=$1" '{for (i = 1; i <= NF; i++) if ($i == b) {print; exit}}' "$p/board/boards.txt")
[[ -n $row ]] || { echo "facts.sh: no board $board in player/board/boards.txt" >&2; exit 2; }
read -r -a fields <<< "$row"
field() {
    local f
    for f in "${fields[@]}"; do
        [[ $f != "$1="* ]] || { printf '%s\n' "${f#*=}"; return 0; }
    done
    echo "facts.sh: board $board has no $1 in player/board/boards.txt" >&2
    return 1
}
flag=$(field flag)
dir=$(field out)
[[ $flag == - || $flag =~ ^FD_BOARD_[A-Z0-9]+$ ]] || { echo "facts.sh: board $board flag $flag, want FD_BOARD_* or -" >&2; exit 2; }
[[ $dir == . || $dir =~ ^[a-z0-9]+$ ]] || { echo "facts.sh: board $board out $dir, want a dir name or ." >&2; exit 2; }
o=${FUNEOS_PLAYER_OUT:-$p/out}
[[ $dir == . ]] || o=$o/$dir
dst=$o/board.facts
defs=()
[[ $flag == - ]] || defs=(-D"$flag")
cxx=(g++ -std=c++17 -Wall -Wextra -Werror=switch "${defs[@]}")
if [[ -n $lconf ]]; then
    printf '%s o @tmp/funeos-facts %s -c %s\n' "$lconf" "${cxx[*]}" "$p/tools/facts.cpp"
    exit 0
fi
src=("$0" "$p/tools/facts.cpp" "$p/board/boards.txt" "$p"/board/*.h "$p/svc/uids.h")
sum=$({ printf '%s\n' "$flag"; cat "${src[@]}"; } | md5sum | cut -c1-32)
[[ -f $dst && -f $dst.sum && $(< "$dst.sum") == "$sum" ]] && exit 0
t=$(mktemp -d "${TMPDIR:-/tmp}/facts.XXXXXX")
trap 'rm -rf "${t:?}"' EXIT
"${cxx[@]}" -o "$t/funeos-facts" "$p/tools/facts.cpp" ||
    { echo "facts.sh: player/tools/facts.cpp does not build for board $board" >&2; exit 1; }
"$t/funeos-facts" > "$t/board.facts" || { echo "facts.sh: the facts printer failed for board $board" >&2; exit 1; }
mkdir -p "$o"
cp "$t/board.facts" "$dst.$$.tmp"
mv -f "$dst.$$.tmp" "$dst"
printf '%s\n' "$sum" > "$dst.sum.$$.tmp"
mv -f "$dst.sum.$$.tmp" "$dst.sum"
