#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")/.." && pwd)
repo=$(cd "$here/.." && pwd)
d=$here/board
check=0 lists=0 keep=0
for a in "$@"; do
    case $a in
        --check) check=1 ;;
        --lists) lists=1 ;;
        --keep) keep=1 ;;
        *) echo "usage: configs.sh [--check] [--lists] [--keep]" >&2; exit 2 ;;
    esac
done
mapfile -t boards < <(awk '{for (i = 1; i <= NF; i++) if ($i ~ /^name=/) print substr($i, 6)}' "$d/boards.txt")
keep_h() {
    local b img v sizes=()
    for b in "${boards[@]}"; do
        img=$(awk -v b="name=$b" '{n = 0; m = ""; for (i = 1; i <= NF; i++) {if ($i == b) n = 1; if ($i ~ /^image=/) m = substr($i, 7)}}
            n {print m; exit}' "$d/boards.txt")
        [[ -n $img ]] || { echo "configs.sh: board $b has no image in player/board/boards.txt" >&2; return 1; }
        [[ $img != - ]] || continue
        v=$(awk '$1 == "thumbs" {$1 = ""; print; exit}' "$1/values-$b.txt" 2> /dev/null) || v=
        [[ -n $v ]] || { echo "configs.sh: $1/values-$b.txt has no thumbs line" >&2; return 1; }
        read -r -a v <<< "$v"
        sizes+=("${v[@]}")
    done
    ((${#sizes[@]})) || { echo "configs.sh: no player/board/boards.txt row has an image, so no thumbnail sizes" >&2; return 1; }
    printf '#pragma once\n\nnamespace fd {\n\nconstexpr int kThumbKeep[] = {\n'
    printf '%s\n' "${sizes[@]}" | sort -n -u | sed 's/^/    /; s/$/,/'
    printf '};\n\n}\n'
}
if ((keep)); then
    keep_h "$d"
    exit
fi
t=$(mktemp -d "${TMPDIR:-/tmp}/configs.XXXXXX")
trap 'rm -rf "${t:?}"' EXIT
for b in "${boards[@]}"; do
    ((lists == 0)) || break
    env BOARD="$b" "$here/build.sh" values > "$t/values-$b.txt" ||
        { echo "configs.sh: player/build.sh values failed for $b" >&2; exit 1; }
    if ((check == 0)) && ! cmp -s "$t/values-$b.txt" "$d/values-$b.txt" 2> /dev/null; then
        cp "$t/values-$b.txt" "$d/values-$b.txt"
        echo "configs.sh: wrote player/board/values-$b.txt"
    fi
done
((lists)) || keep_h "$t" > "$t/thumbkeep.h"
parts=()
declare -A seen=() btseen=()
for b in "${boards[@]}"; do
    env BOARD="$b" "$here/build.sh" lists > "$t/$b" || { echo "configs.sh: player/build.sh lists failed for $b" >&2; exit 1; }
    parts+=("$b")
    a=$(awk -v b="name=$b" '{n = 0; a = ""; for (i = 1; i <= NF; i++) {if ($i == b) n = 1; if ($i ~ /^arch=/) a = substr($i, 6)}}
        n {print a; exit}' "$d/boards.txt")
    [[ -n ${seen[$a]:-} || $lists == 1 ]] && continue
    seen[$a]=1
    env BOARD="$b" "$here/build.sh" arch dev > "$t/arch-$a.txt" ||
        { echo "configs.sh: player/build.sh arch dev failed for $b" >&2; exit 1; }
done
((lists)) || env BOARD="${boards[0]}" "$here/build.sh" arch host > "$t/arch-host.txt" ||
    { echo "configs.sh: player/build.sh arch host failed" >&2; exit 1; }
for b in "${boards[@]}"; do
    grep -q ' @aout/' "$t/$b" || continue
    env BOARD="$b" "$here/audio/build.sh" lists > "$t/audio-$b" ||
        { echo "configs.sh: player/audio/build.sh lists failed for $b" >&2; exit 1; }
    parts+=("audio-$b")
done
for b in "${boards[@]}"; do
    a=$(awk -v b="name=$b" '{n = 0; a = ""; for (i = 1; i <= NF; i++) {if ($i == b) n = 1; if ($i ~ /^arch=/) a = substr($i, 6)}}
        n {print a; exit}' "$d/boards.txt")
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
done < "$d/tools.txt"
while read -r f; do
    [[ -z ${named[$f]:-} ]] || continue
    for p in "${pats[@]}"; do
        [[ $f != $p ]] || continue 2
    done
    echo "configs.sh: $f is on no player/board/configs.txt line and not in player/board/tools.txt" >&2
    bad=1
done < <(cd "$repo" && find player installer \( -name out -o -name 'out-*' -o -name work -o -name __pycache__ \) -prune -o \
    -type f \( -name '*.c' -o -name '*.cc' -o -name '*.cpp' \) -print | sort)
for f in configs.txt values-*.txt arch-*.txt thumbkeep.h; do
    for g in "$t"/$f; do
        [[ -f $g ]] || continue
        g=${g##*/}
        cmp -s "$t/$g" "$d/$g" 2> /dev/null && continue
        if ((check)); then
            echo "configs.sh: player/board/$g differs from what the builds print" >&2
            bad=1
        else
            cp "$t/$g" "$d/$g"
            echo "configs.sh: wrote player/board/$g"
        fi
    done
done
for g in "$d"/values-*.txt "$d"/arch-*.txt; do
    ((lists == 0)) || break
    [[ -f $t/${g##*/} ]] || { echo "configs.sh: player/board/${g##*/} belongs to no board or compiler" >&2; bad=1; }
done
fs=$repo/build/rootfs/usr/bin/funeos.sh
dfam=
declare -A fam=()
while read -r b f; do
    case $b in '*') dfam=$f ;; *) fam[$b]=$f ;; esac
done < <(awk '/^case \$board in$/ {c = 1; next}
    c && /^esac$/ {exit}
    c && /^    [^ ].*\)/ {l = $0; sub(/\).*/, "", l); gsub(/ /, "", l)}
    c && l != "" && match($0, / fam=[a-z0-9]+/) {
        f = substr($0, RSTART + 5, RLENGTH - 5)
        n = split(l, ls, "|")
        for (i = 1; i <= n; i++)
            print ls[i], f
        l = ""
    }' "$fs")
for b in "${boards[@]}"; do
    f=${fam[$b]:-$dfam} v= got=missing want=0640
    [[ $f != ap80 && $f != none ]] || want=0644
    [[ ! -f $d/values-$b.txt ]] || v=$(awk '$1 == "trait" && $2 == "kDataMode" {print $3}' "$d/values-$b.txt")
    [[ ! $v =~ ^[0-9]+$ ]] || printf -v got '0%o' "$v"
    [[ -z $f || $got != "$want" ]] || continue
    echo "configs.sh: player/board/$b.h kDataMode $got, want $want for launcher family ${f:-unknown}" \
        "in build/rootfs/usr/bin/funeos.sh" >&2
    bad=1
done
awk '{s = $0; sub(/^ +/, "", s)}
    p == 2 && s == "dm=go-w,o-rwx" {f = 1; exit}
    {p = (p == 1 && s == "if [ $fam != ap80 ]; then") ? 2 : (s == "dm=go-w") ? 1 : 0}
    END {exit !f}' "$fs" ||
    { echo "configs.sh: build/rootfs/usr/bin/funeos.sh lacks the dm=go-w, if [ \$fam != ap80 ]; then," \
        "dm=go-w,o-rwx lines kDataMode follows" >&2; bad=1; }
((bad == 0)) || { ((check)) && echo "configs.sh: run player/tools/configs.sh," \
    "or with --lists when only configs.txt differs" >&2; exit 1; }
((lists)) && echo "configs.sh: player/board/configs.txt $(wc -l < "$d/configs.txt") lines, lists only" ||
    echo "configs.sh: player/board/configs.txt $(wc -l < "$d/configs.txt") lines, values for ${#boards[@]} boards," \
        "${#seen[@]} cross compilers"
