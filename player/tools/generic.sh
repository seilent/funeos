#!/usr/bin/env bash
set -euo pipefail

usage="usage: generic.sh [--set generic|engine] [--gen FILE] PLAYER_DIR OUT_DIR [-I DIR ...]"
sel=generic genf=
while (($#)) && [[ $1 == --* ]]; do
    case $1 in
        --set) (($# >= 2)) || { echo "$usage" >&2; exit 2; }
            sel=$2; shift 2 ;;
        --gen) (($# >= 2)) || { echo "$usage" >&2; exit 2; }
            genf=$2; shift 2 ;;
        *) echo "generic.sh: $1, want --set or --gen" >&2; exit 2 ;;
    esac
done
(($# >= 2)) || { echo "$usage" >&2; exit 2; }
case $sel in
    generic) lst=generic.txt main=tools/generic.cpp extra=(gfx/present.h) refs=() gens=() ;;
    engine) lst=engine.txt main=tools/engine.cpp extra=() refs=(board/v1.h) gens=(tube_tables.h) ;;
    *) echo "generic.sh: --set $sel, want generic or engine" >&2; exit 2 ;;
esac
hooks=(board/board.h ui/tokens.h)

norm() {
    local p=$1 part parts out=()
    [[ $p == /* ]] || p=$PWD/$p
    IFS=/ read -r -a parts <<< "$p"
    for part in "${parts[@]}"; do
        case $part in
            "" | .) ;;
            ..) out=("${out[@]:0:${#out[@]}-1}") ;;
            *) out+=("$part") ;;
        esac
    done
    local IFS=/
    n="/${out[*]}"
}

norm "$1"
top=$n
norm "$2"
gen=$n
shift 2
[[ -z $genf ]] || { norm "$genf"; genf=$n; }
inc=()
while (($#)); do
    case $1 in
        -I) (($# >= 2)) || { echo "generic.sh: -I wants a dir" >&2; exit 2; }
            norm "$2"; inc+=("$n"); shift 2 ;;
        -I*) norm "${1#-I}"; inc+=("$n"); shift ;;
        *) echo "generic.sh: $1, want -I DIR" >&2; exit 2 ;;
    esac
done
[[ -f $top/$lst ]] || { echo "generic.sh: no $top/$lst" >&2; exit 2; }

rel() {
    if [[ $1 == "$gen"/* ]]; then
        r=${1#"$gen"/}
    elif [[ $1 == "$top"/* ]]; then
        r=${1#"$top"/}
    else
        r=
        return 1
    fi
}

declare -A ok hook ref
list=()
fail=0
while IFS= read -r f || [[ -n $f ]]; do
    [[ -n $f ]] || continue
    list+=("$f")
    ok[$f]=1
    [[ -f $top/$f ]] || { echo "generic.sh: $f is listed but missing" >&2; fail=1; }
done < "$top/$lst"
for f in "${hooks[@]}"; do
    ok[$f]=1
    hook[$f]=1
done
for f in "${refs[@]}"; do
    ref[$f]=1
done

re='^[[:space:]]*#[[:space:]]*include[[:space:]]*([<"])([^>"]+)[>"]'
for f in "${list[@]}"; do
    [[ -f $top/$f && -z ${hook[$f]:-} && $f =~ \.(h|c|cpp)$ ]] || continue
    dir=$top
    [[ $f == */* ]] && dir=$top/${f%/*}
    while IFS=: read -r no line; do
        [[ $line =~ $re ]] || continue
        kind=${BASH_REMATCH[1]} name=${BASH_REMATCH[2]} hit=
        dirs=("${inc[@]}")
        [[ $kind == '"' ]] && dirs=("$dir" "${inc[@]}")
        for d in "${dirs[@]}"; do
            if [[ -f $d/$name ]]; then
                norm "$d/$name"
                hit=$n
                break
            fi
        done
        if [[ -z $hit ]]; then
            [[ $kind == '"' ]] && { echo "generic.sh: $f:$no includes $name" >&2; fail=1; }
            continue
        fi
        if ((${#gens[@]})) && [[ " ${gens[*]} " == *" ${hit##*/} "* ]]; then
            [[ $hit == "$genf" ]] || { echo "generic.sh: $f:$no includes $hit, not the --gen file" >&2; fail=1; }
            continue
        fi
        rel "$hit" || continue
        [[ -n ${ok[$r]:-} ]] || { echo "generic.sh: $f:$no includes $r" >&2; fail=1; }
    done < <(grep -n -E '^[[:space:]]*#[[:space:]]*include' "$top/$f" || true)
done

[[ -f $top/$main ]] || { echo "generic.sh: no $main" >&2; exit 1; }
declare -A want got
for f in "${list[@]}"; do
    [[ $f == *.h && -z ${hook[$f]:-} && -z ${ref[$f]:-} ]] && want[$f]=1
done
for f in "${extra[@]}"; do
    want[$f]=1
done
while IFS= read -r line || [[ -n $line ]]; do
    [[ $line =~ $re && ${BASH_REMATCH[1]} == '"' ]] || continue
    norm "$top/${main%/*}/${BASH_REMATCH[2]}"
    rel "$n" || r=${BASH_REMATCH[2]}
    got[$r]=1
    [[ -n ${want[$r]:-} ]] || { echo "generic.sh: $main includes $r" >&2; fail=1; }
done < "$top/$main"
for f in "${list[@]}" "${extra[@]}"; do
    [[ -z ${want[$f]:-} || -n ${got[$f]:-} ]] || { echo "generic.sh: $main misses $f" >&2; fail=1; }
done
exit "$fail"
