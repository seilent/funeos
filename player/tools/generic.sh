#!/usr/bin/env bash
set -euo pipefail

usage="usage: generic.sh [--set generic|engine|app|apptest] [--gen FILE] PLAYER_DIR OUT_DIR [-I DIR ...]"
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
hooks=(board/board.h ui/tokens.h) outs=()
case $sel in
    generic) lsts=(generic.txt) main=tools/generic.cpp extra=(gfx/present.h) refs=() gens=() ;;
    engine) lsts=(engine.txt) main=tools/engine.cpp extra=() refs=(board/v1.h) gens=(tube_tables.h) ;;
    app) lsts=(appset.txt) main=tools/app.cpp extra=() gens=() hooks=()
        refs=(board/a105.h board/ap80.h board/dx160.h board/pb.h board/pbrec.h board/r1.h board/v1.h
            net/funeos_net_mbedtls.h) ;;
    apptest) lsts=(apptest.txt appset.txt engine.txt) main=tools/apptest.cpp extra=() gens=(tube_tables.h) hooks=()
        refs=(ui/tokens-a105.h ui/tokens-dx160.h ui/tokens-pb.h ui/tokens-pbrec.h ui/tokens-r1.h ui/tokens-v1.h)
        outs=(sig/keys.inc sig/svcmin.inc) ;;
    *) echo "generic.sh: --set $sel, want generic, engine, app or apptest" >&2; exit 2 ;;
esac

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
for lst in "${lsts[@]}"; do
    [[ -f $top/$lst ]] || { echo "generic.sh: no $top/$lst" >&2; exit 2; }
done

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

declare -A ok hook ref own
list=()
fail=0
for lst in "${lsts[@]}"; do
    while IFS= read -r f || [[ -n $f ]]; do
        [[ -n $f && -z ${ok[$f]:-} ]] || continue
        list+=("$f")
        ok[$f]=1
        [[ $lst == "${lsts[0]}" ]] && own[$f]=1
        [[ -f $top/$f ]] || { echo "generic.sh: $f is listed but missing" >&2; fail=1; }
        [[ $sel != app || ! ( $f == *.patch || $f == *.diff || $f == patches/* || $f == */patches/* ) ]] ||
            { echo "generic.sh: $f is listed but not funeOS's own code" >&2; fail=1; }
    done < "$top/$lst"
done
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
        [[ $hit == "$gen"/* && " ${outs[*]} " == *" $r "* ]] && continue
        [[ -n ${ok[$r]:-} ]] || { echo "generic.sh: $f:$no includes $r" >&2; fail=1; }
    done < <(grep -n -E '^[[:space:]]*#[[:space:]]*include' "$top/$f" || true)
done

[[ -f $top/$main ]] || { echo "generic.sh: no $main" >&2; exit 1; }
declare -A want got
for f in "${list[@]}"; do
    [[ $f == *.h && -n ${own[$f]:-} && -z ${hook[$f]:-} && -z ${ref[$f]:-} ]] && want[$f]=1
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
