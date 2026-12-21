#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
ui=$here/../ui

names() { LC_ALL=C awk 'NF { print $1 }' "$1"; }

for f in tokens-v1.txt tokens-r1.txt tokens-a105.txt tokens-pb.txt tokens-pbrec.txt tokens-dx160.txt tokens-r4.txt; do
    if ! cmp -s <(names "$ui/tokens.txt") <(names "$ui/$f"); then
        echo "tokens.sh: tokens.txt and $f name different tokens or order them differently" >&2
        exit 1
    fi
done

pbrec_own=(u canvasW canvasH minTextPx formLand motion.perspective motion.volumeTiltDepth qpTiltDepth)
shared() { LC_ALL=C awk -v own="${pbrec_own[*]}" 'BEGIN { split(own, o, " "); for (i in o) skip[o[i]] = 1 } NF && !($1 in skip)' "$1"; }
if ! cmp -s <(shared "$ui/tokens-pb.txt") <(shared "$ui/tokens-pbrec.txt"); then
    echo "tokens.sh: tokens-pbrec.txt and tokens-pb.txt differ outside ${pbrec_own[*]}: pbrec keeps its own canvas, scale, form, perspective and tilt depths, every other value follows tokens-pb.txt" >&2
    exit 1
fi

landscape_sites=23
n=$(cat "$ui"/*.cpp "$ui"/*.h "$here"/../lib/*.h | { grep -v 'constexpr bool landscape()' || true; } |
    { grep -o '\blandscape()' || true; } | wc -l)
if ((n > landscape_sites)); then
    echo "tokens.sh: ui/ and lib/ headers call landscape() $n times, the recorded count is $landscape_sites" >&2
    exit 1
fi

gen() {
    local src=$1 out=$2 alt=$3 r1=$4 a105=$5 pb=$6 pbrec=$7 dx160=$8 r4=$9
    LC_ALL=C awk -v alt="$alt" -v r1="$r1" -v a105="$a105" -v pb="$pb" -v pbrec="$pbrec" -v dx160="$dx160" -v r4="$r4" '
BEGIN { n = 0 }
NF == 0 { next }
NF != 3 { printf "tokens.sh: bad line %s\n", $0 > "/dev/stderr"; bad = 1; exit 1 }
{
    name[n] = $1; value[n] = $2; unit[n] = $3
    if ($2 ~ /^-?[0-9]+(\.[0-9]+)?$/) {
        v = $2 * 65536
        num[n] = v < 0 ? int(v - 0.5) : int(v + 0.5)
        if (num[n] > 2147483647 || num[n] < -2147483648) {
            printf "tokens.sh: %s:%d: %s %s %s leaves int32 as Q16\n", FILENAME, FNR, $1, $2, $3 > "/dev/stderr"
            bad = 1
            exit 1
        }
        kind[n] = "num"
    } else if ($2 ~ /^#[0-9A-Fa-f]{6}$/) {
        num[n] = sprintf("0x%s", toupper(substr($2, 2)))
        kind[n] = "rgb"
    } else {
        num[n] = 0
        kind[n] = "str"
    }
    n++
}
END {
    if (bad) exit 1
    print "#pragma once"
    if (alt != "") {
        print "#ifdef FD_TOKENS_HEADER"
        print "#include FD_TOKENS_HEADER"
        print "#elif defined(FD_BOARD_R1) || defined(FD_BOARD_A30) || defined(FD_BOARD_A40) || defined(FD_BOARD_A50)"
        printf "#include \"%s\"\n", r1
        print "#elif defined(FD_BOARD_V1)"
        printf "#include \"%s\"\n", alt
        print "#elif defined(FD_BOARD_A105) || defined(FD_BOARD_M500)"
        printf "#include \"%s\"\n", a105
        print "#elif defined(FD_BOARD_PB)"
        printf "#include \"%s\"\n", pb
        print "#elif defined(FD_BOARD_PBREC)"
        printf "#include \"%s\"\n", pbrec
        print "#elif defined(FD_BOARD_DX160)"
        printf "#include \"%s\"\n", dx160
        print "#elif defined(FD_BOARD_R4)"
        printf "#include \"%s\"\n", r4
        print "#else"
    }
    print "#include <cstdint>"
    print ""
    print "namespace fd::tok {"
    print ""
    print "struct Token {"
    print "    const char* name;"
    print "    const char* value;"
    print "    const char* unit;"
    print "    int64_t num;"
    print "};"
    print ""
    print "inline constexpr Token kTokens[] = {"
    for (i = 0; i < n; i++)
        printf "    {\"%s\", \"%s\", \"%s\", %s},\n", name[i], value[i], unit[i], num[i]
    print "};"
    printf "inline constexpr int kTokenCount = %d;\n", n
    print ""
    for (i = 0; i < n; i++) {
        id = name[i]
        gsub(/\./, "_", id)
        if (kind[i] == "num")
            printf "inline constexpr int32_t %s = (int32_t)kTokens[%d].num;\n", id, i
        else if (kind[i] == "rgb")
            printf "inline constexpr uint32_t %s = (uint32_t)kTokens[%d].num;\n", id, i
        else
            printf "inline constexpr const char* %s = kTokens[%d].value;\n", id, i
    }
    print ""
    print "}"
    if (alt != "")
        print "#endif"
}
' "$src" > "$out.tmp"
    cmp -s "$out.tmp" "$out" || mv "$out.tmp" "$out"
    rm -f "$out.tmp"
    echo "tokens.sh: $out"
}

if [[ ${1:-} == land ]]; then
    (($# == 2)) || { echo "usage: tokens.sh [land OUT_DIR]" >&2; exit 2; }
    for n in u canvasW canvasH; do
        c=$(LC_ALL=C awk -v n="$n" '$1 == n { c++ } END { print c + 0 }' "$ui/tokens.txt")
        ((c == 1)) || { echo "tokens.sh: tokens.txt has $c $n lines, want one" >&2; exit 1; }
    done
    mkdir -p "$2"
    LC_ALL=C awk '$1 == "u" { $2 = "2.0" } $1 == "canvasW" { $2 = "480" } $1 == "canvasH" { $2 = "360" } { print }' \
        "$ui/tokens.txt" > "$2/tokens-land.txt"
    if ! cmp -s <(names "$ui/tokens.txt") <(names "$2/tokens-land.txt"); then
        echo "tokens.sh: tokens.txt and tokens-land.txt name different tokens or order them differently" >&2
        exit 1
    fi
    gen "$2/tokens-land.txt" "$2/tokens-land.h" "" "" "" "" "" "" ""
    exit 0
fi

gen "$ui/tokens.txt" "$ui/tokens.h" tokens-v1.h tokens-r1.h tokens-a105.h tokens-pb.h tokens-pbrec.h tokens-dx160.h \
    tokens-r4.h
gen "$ui/tokens-v1.txt" "$ui/tokens-v1.h" "" "" "" "" "" "" ""
gen "$ui/tokens-r1.txt" "$ui/tokens-r1.h" "" "" "" "" "" "" ""
gen "$ui/tokens-a105.txt" "$ui/tokens-a105.h" "" "" "" "" "" "" ""
gen "$ui/tokens-pb.txt" "$ui/tokens-pb.h" "" "" "" "" "" "" ""
gen "$ui/tokens-pbrec.txt" "$ui/tokens-pbrec.h" "" "" "" "" "" "" ""
gen "$ui/tokens-dx160.txt" "$ui/tokens-dx160.h" "" "" "" "" "" "" ""
gen "$ui/tokens-r4.txt" "$ui/tokens-r4.h" "" "" "" "" "" "" ""
