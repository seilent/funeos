#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")/.." && pwd)
repo=$(cd "$here/.." && pwd)
f=$here/board/configs.txt
check=0
for a in "$@"; do
    case $a in
        --check) check=1 ;;
        --lists) ;;
        *) echo "usage: configs.sh [--check] [--lists]" >&2; exit 2 ;;
    esac
done
t=$(mktemp -d "${TMPDIR:-/tmp}/configs.XXXXXX")
trap 'rm -rf "${t:?}"' EXIT
mapfile -t boards < <(awk '{for (i = 1; i <= NF; i++) if ($i ~ /^name=/) print substr($i, 6)}' "$here/board/boards.txt")
for b in "${boards[@]}"; do
    env BOARD="$b" "$here/build.sh" lists > "$t/$b" || { echo "configs.sh: player/build.sh lists failed for $b" >&2; exit 1; }
done
parts=("${boards[@]}")
for b in "${boards[@]}"; do
    grep -q ' @aout/' "$t/$b" || continue
    env BOARD="$b" "$here/audio/build.sh" lists > "$t/audio-$b" ||
        { echo "configs.sh: player/audio/build.sh lists failed for $b" >&2; exit 1; }
    parts+=("audio-$b")
done
declare -A btseen=()
for b in "${boards[@]}"; do
    a=$(awk -v b="name=$b" '{n = 0; a = ""; for (i = 1; i <= NF; i++) {if ($i == b) n = 1; if ($i ~ /^arch=/) a = substr($i, 6)}}
        n {print a; exit}' "$here/board/boards.txt")
    [[ $b != pbrec && -z ${btseen[$a]:-} ]] || continue
    btseen[$a]=1
    env BOARD="$b" "$here/bt/build.sh" lists > "$t/bt-$a" ||
        { echo "configs.sh: player/bt/build.sh lists failed for $b" >&2; exit 1; }
    parts+=("bt-$a")
done
"$repo/installer/build.sh" lists > "$t/installer" || { echo "configs.sh: installer/build.sh lists failed" >&2; exit 1; }
parts+=(installer)
(cd "$t" && cat "${parts[@]}") > "$t/configs.txt"
bad=0
declare -A named=()
pats=()
while read -r f; do
    case $f in *[*?[]*) pats+=("$f") ;; *) named[$f]=1 ;; esac
done < <(grep -oE '@repo/[^ ]+\.(c|cc|cpp)' "$t/configs.txt" | sed -E -e 's|^@repo/||' -e ':a' -e 's#[^/]+/\.\./##' -e 'ta' |
    sort -u)
while read -r f s; do
    [[ -f $repo/$f && -f $repo/$s ]] ||
        { echo "configs.sh: player/board/tools.txt row '$f $s' names a missing file" >&2; bad=1; }
    named[$f]=1
done < "$here/board/tools.txt"
while read -r f; do
    [[ -z ${named[$f]:-} ]] || continue
    for p in "${pats[@]}"; do
        [[ $f != $p ]] || continue 2
    done
    echo "configs.sh: $f is on no player/board/configs.txt line and not in player/board/tools.txt" >&2
    bad=1
done < <(cd "$repo" && find player installer \( -name out -o -name 'out-*' -o -name work -o -name __pycache__ \) -prune -o \
    -type f \( -name '*.c' -o -name '*.cc' -o -name '*.cpp' \) -print | sort)
((bad == 0)) || exit 1
f=$here/board/configs.txt
if ((check)); then
    cmp -s "$t/configs.txt" "$f" || { echo "configs.sh: player/board/configs.txt differs from the build lists, run player/tools/configs.sh" >&2; exit 1; }
    echo "configs.sh: player/board/configs.txt holds the build lists, $(wc -l < "$f") lines"
    exit 0
fi
cmp -s "$t/configs.txt" "$f" 2> /dev/null || cp "$t/configs.txt" "$f"
echo "configs.sh: $f, $(wc -l < "$f") lines"
