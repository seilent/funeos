#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
(($# == 2)) && [[ $1 =~ ^[a-z0-9]+$ && $2 =~ ^[A-Za-z0-9_.]+$ ]] || { echo "usage: trait.sh BOARD KEY" >&2; exit 2; }
dir=$(awk -v b="name=$1" '{n = 0; o = ""; for (i = 1; i <= NF; i++) {if ($i == b) n = 1; if ($i ~ /^out=/) o = substr($i, 5)}}
    n {print o; exit}' "$repo/player/board/boards.txt")
[[ $dir == . || $dir =~ ^[a-z0-9]+$ ]] || { echo "trait.sh: no board $1 with an out dir in player/board/boards.txt" >&2; exit 2; }
f=${FUNEOS_PLAYER_OUT:-$repo/player/out}
[[ $dir == . ]] || f=$f/$dir
f=$f/board.facts
[[ -f $f ]] || { echo "trait.sh: no $f, run build/lib/facts.sh $1" >&2; exit 1; }
awk -v k="$2" 'index($0, k "=") == 1 {print substr($0, length(k) + 2); f = 1; exit} END {exit !f}' "$f" ||
    { echo "trait.sh: no $2 in $f" >&2; exit 1; }
