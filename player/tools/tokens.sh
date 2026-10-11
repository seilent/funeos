#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
design=${1:-$here/../../docs/DESIGN.md}
out=${2:-$here/../ui/tokens.h}

LC_ALL=C awk '
BEGIN { n = 0 }
/^```tokens$/ { on = 1; next }
on && /^```$/ { on = 0; next }
!on || NF == 0 { next }
NF != 5 { printf "tokens.sh: bad line %s\n", $0 > "/dev/stderr"; bad = 1; exit 1 }
{
    name[n] = $1; value[n] = $2; unit[n] = $3; tag[n] = $4; src[n] = $5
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
    print "#include <cstdint>"
    print ""
    print "namespace fd::tok {"
    print ""
    print "struct Token {"
    print "    const char* name;"
    print "    const char* value;"
    print "    const char* unit;"
    print "    const char* tag;"
    print "    const char* source;"
    print "    int64_t num;"
    print "};"
    print ""
    print "inline constexpr Token kTokens[] = {"
    for (i = 0; i < n; i++)
        printf "    {\"%s\", \"%s\", \"%s\", \"%s\", \"%s\", %s},\n", name[i], value[i], unit[i], tag[i], src[i], num[i]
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
}
' "$design" > "$out.tmp"
mv "$out.tmp" "$out"
echo "tokens.sh: $out"
