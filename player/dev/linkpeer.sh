#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
player=$(cd "$here/.." && pwd)
board=${1:?board}
out=${2:?out dir}
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
case $board in
    v1 | r1 | ap80) arch=mips ;;
    a105) arch=a64 ;;
    host) arch= ;;
    *) echo "linkpeer.sh: board $board, want v1, r1, ap80, a105 or host" >&2; exit 2 ;;
esac
flags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers)
if [[ $arch ]]; then
    eval "$(sed -n '/^tc_vars() {/,/^}/p' "$player/objects.sh")"
    tc_vars "$arch"
    cxx=$cache/$tc_name/bin/$tc_host-g++
    [[ -x $cxx ]] || { echo "linkpeer.sh: no $cxx, run a $board device build first" >&2; exit 1; }
    flags+=(-static "${tc_cpu[@]}")
else
    cxx=${CXX:-g++}
fi
mkdir -p "$out"
"$cxx" "${flags[@]}" -o "$out/funeos-linkpeer" "$player/tools/linkpeer.cpp"
echo "linkpeer.sh: $out/funeos-linkpeer"
