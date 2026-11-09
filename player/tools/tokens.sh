#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
ui=$here/../ui

names() { LC_ALL=C awk 'NF { print $1 }' "$1"; }

for f in tokens-v1.txt tokens-r1.txt tokens-a105.txt tokens-pb.txt; do
    if ! cmp -s <(names "$ui/tokens.txt") <(names "$ui/$f"); then
        echo "tokens.sh: tokens.txt and $f name different tokens or order them differently" >&2
        exit 1
    fi
done

gen() {
    local src=$1 out=$2 alt=$3 r1=$4 a105=$5 pb=$6
    LC_ALL=C awk -v alt="$alt" -v r1="$r1" -v a105="$a105" -v pb="$pb" '
BEGIN { n = 0 }
NF == 0 { next }
NF != 3 { printf "tokens.sh: bad line %s\n", $0 > "/dev/stderr"; bad = 1; exit 1 }
{
    name[n] = $1; value[n] = $2; unit[n] = $3
    if ($2 ~ /^-?[0-9]+(\.[0-9]+)?$/) {
        v = $2 * 65536
        num[n] = v < 0 ? int(v - 0.5) : int(v + 0.5)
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
        print "#elif defined(FD_BOARD_R1)"
        printf "#include \"%s\"\n", r1
        print "#elif defined(FD_BOARD_V1)"
        printf "#include \"%s\"\n", alt
        print "#elif defined(FD_BOARD_A105)"
        printf "#include \"%s\"\n", a105
        print "#elif defined(FD_BOARD_PB) || defined(FD_BOARD_PBREC)"
        printf "#include \"%s\"\n", pb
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
    mv "$out.tmp" "$out"
    echo "tokens.sh: $out"
}

gen "$ui/tokens.txt" "$ui/tokens.h" tokens-v1.h tokens-r1.h tokens-a105.h tokens-pb.h
gen "$ui/tokens-v1.txt" "$ui/tokens-v1.h" "" "" "" ""
gen "$ui/tokens-r1.txt" "$ui/tokens-r1.h" "" "" "" ""
gen "$ui/tokens-a105.txt" "$ui/tokens-a105.h" "" "" "" ""
gen "$ui/tokens-pb.txt" "$ui/tokens-pb.h" "" "" "" ""
