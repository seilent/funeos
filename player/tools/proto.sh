#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
link=$here/../link
case $# in
    0) src=$link/proto.txt out=$link/proto.h lock=$link/proto.lock ns=fd::proto ;;
    4) src=$1 out=$2 lock=$3 ns=$4 ;;
    *) echo "usage: proto.sh [TABLE HEADER LOCK NAMESPACE]" >&2; exit 2 ;;
esac
[[ $ns =~ ^[a-z][a-z0-9_]*(::[a-z][a-z0-9_]*)*$ ]] || { echo "proto.sh: namespace $ns" >&2; exit 2; }
name=$(basename "$src")
types=
if [[ $ns != fd::proto ]]; then
    types=$(realpath -m --relative-to="$(dirname "$out")" "$link/proto.h")
    [[ -f $link/proto.h ]] || { echo "proto.sh: no $link/proto.h for the shared types" >&2; exit 1; }
fi

ver() {
    LC_ALL=C awk '$1 == "const" && $2 == "major" { a = $3 } $1 == "const" && $2 == "minor" { b = $3 }
        END { print a, b }' "$1"
}

sum=$(sha256sum "$src" | cut -c1-64)
read -r major minor < <(ver "$src")
[[ -n $major && -n $minor ]] || { echo "proto.sh: $name has no const major or minor" >&2; exit 1; }
if [[ -f $lock ]]; then
    read -r lmajor lminor lsum < "$lock"
    if [[ $lsum != "$sum" && $lmajor == "$major" && $lminor == "$minor" ]]; then
        echo "proto.sh: $name changed, bump const minor (or major) before regenerating" >&2
        exit 1
    fi
    if ((major < lmajor || (major == lmajor && minor < lminor))); then
        echo "proto.sh: version $major.$minor is below the lock $lmajor.$lminor" >&2
        exit 1
    fi
fi

LC_ALL=C awk -v ns="$ns" -v types="$types" '
function cstr(s) { gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s); return "\"" s "\"" }
function kind(t) {
    if (t ~ /^(u8|u16|u32|u64|i32|i64)$/) return toupper(substr(t, 1, 1)) substr(t, 2)
    if (t == "bool") return "Bool"
    if (t == "str") return "Str"
    if (t == "bytes") return "Bytes"
    if (t ~ /^[A-Z][A-Z0-9_]*$/) return "Enum"
    return "Rec"
}
function fail(m) { printf "proto.sh: %s\n", m > "/dev/stderr"; bad = 1 }
function ident(n, what) { if (n !~ /^[A-Za-z_][A-Za-z0-9_]*$/ || (n in kw)) fail(what " " n " is not a C++ name") }
function num(v, lo, hi, what) {
    if (v !~ /^[0-9]+$/ || v + 0 < lo || v + 0 > hi) fail(what " " v " not in " lo " to " hi)
}
function once(key, what) { if (key in seen) fail("duplicate " what); seen[key] = 1 }
function visit(s,    k) {
    if (state[s] == 1) {
        fail("record cycle through " s)
        return
    }
    if (state[s] == 2)
        return
    state[s] = 1
    for (k = 0; k < nt; k++)
        if (ts[k] == s && kind(tt[k]) == "Rec")
            visit(tt[k])
    state[s] = 2
}
BEGIN {
    nc = ne = nf = nu = nm = nt = 0
    split("alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t char16_t char32_t " \
        "class compl concept const consteval constexpr constinit const_cast continue co_await co_return co_yield " \
        "decltype default delete do double dynamic_cast else enum explicit export extern false float for friend goto " \
        "if inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq private protected " \
        "public register reinterpret_cast requires return short signed sizeof static static_assert static_cast " \
        "struct switch template this thread_local throw true try typedef typeid typename union unsigned using " \
        "virtual void volatile wchar_t while xor xor_eq", w, " ")
    for (i in w) kw[w[i]] = 1
    split("Kind Const Code EnumValue Msg Tag err feature msg val tag", w, " ")
    for (i in w) top[w[i]] = 1
}
NF == 0 { next }
$1 == "const" && NF == 3 { cn[nc] = $2; cv[nc] = $3; nc++; next }
$1 == "err" && NF == 3 { en[ne] = $2; ev[ne] = $3; ne++; next }
$1 == "feature" && NF == 3 { fn[nf] = $2; fv[nf] = $3; nf++; next }
$1 == "enum" && NF == 4 { uk[nu] = $2; uv[nu] = $3; un[nu] = $4; nu++; next }
$1 == "msg" && NF == 5 { mn[nm] = $2; mi[nm] = $3; md[nm] = $4; mm[nm] = $5; nm++; next }
$1 == "tag" && (NF == 6 || NF == 7) { ts[nt] = $2; tn[nt] = $3; tf[nt] = $4; tt[nt] = $5; tc[nt] = $6; tx[nt] = NF == 7 ? $7 : ""; nt++; next }
{ printf "proto.sh: bad line %s\n", $0 > "/dev/stderr"; bad = 1; exit 1 }
END {
    if (bad) exit 1
    for (i = 0; i < nc; i++) {
        ident(cn[i], "const")
        if ((cn[i] in top) || cn[i] ~ /^k[A-Z]/) fail("const " cn[i] " clashes with a proto.h name")
        once("const " cn[i], "const " cn[i])
    }
    for (i = 0; i < ne; i++) {
        ident(en[i], "err")
        num(ev[i], 1, 255, "err " en[i])
        once("err " en[i], "err " en[i])
        once("errv " ev[i], "err value " ev[i])
    }
    for (i = 0; i < nf; i++) {
        ident(fn[i], "feature")
        num(fv[i], 0, 63, "feature " fn[i])
        once("feature " fn[i], "feature " fn[i])
        once("featurev " fv[i], "feature bit " fv[i])
    }
    for (i = 0; i < nu; i++) {
        if (uk[i] !~ /^[A-Z][A-Z0-9_]*$/) fail("enum name " uk[i])
        ident(un[i], "enum " uk[i] " value")
        num(uv[i], 0, 255, "enum " uk[i] " " un[i])
        once("enum " uk[i] " " un[i], "enum " uk[i] " " un[i])
        once("enumv " uk[i] " " uv[i], "enum " uk[i] " value " uv[i])
        isenum[uk[i]] = 1
    }
    for (i = 0; i < nm; i++) {
        if (mn[i] !~ /^[A-Z][A-Z0-9_]*$/ || (mn[i] in isenum)) fail("msg name " mn[i])
        if (mi[i] !~ /^0x[0-9a-f][0-9a-f]$/) fail("msg " mn[i] " id " mi[i])
        if (md[i] !~ /^(app|dev|funeos|helper|both)$/ || mm[i] !~ /^(req|push)$/) fail("msg " mn[i] " dir or mode")
        once("msg " mn[i], "msg " mn[i])
        once("msgid " mi[i], "msg id " mi[i])
        ismsg[mn[i]] = mm[i]
    }
    for (i = 0; i < nt; i++)
        isscope[ts[i]] = 1
    for (i = 0; i < nt; i++) {
        sc = ts[i]
        base = sc
        sub(/\.reply$/, "", base)
        if (sc == "error") {
        } else if (sc ~ /\.reply$/) {
            if (ismsg[base] != "req") fail("scope " sc " names no request")
        } else if (sc ~ /^[A-Z][A-Z0-9_]*$/) {
            if (!(sc in ismsg)) fail("scope " sc " names no msg")
        } else if (sc !~ /^[A-Z][a-z][A-Za-z0-9]*$/) {
            fail("scope name " sc)
        }
        num(tn[i], 1, 255, "tag " sc "." tf[i])
        ident(tf[i], "tag " sc " field")
        once("tag " sc " " tn[i], "tag number " tn[i] " in " sc)
        once("field " sc " " tf[i], "field " tf[i] " in " sc)
        k = kind(tt[i])
        if (k == "Enum" && !(tt[i] in isenum)) fail("tag " sc "." tf[i] " type " tt[i] " names no enum")
        if (k == "Rec" && (tt[i] !~ /^[A-Z][a-z][A-Za-z0-9]*$/ || !(tt[i] in isscope)))
            fail("tag " sc "." tf[i] " type " tt[i] " names no record")
        tm[i] = 0
        if (tc[i] ~ /^list:[0-9]+$/) {
            tm[i] = substr(tc[i], 6)
            num(tm[i], 1, 65535, "tag " sc "." tf[i] " count")
            tc[i] = "list"
        }
        if (tc[i] != "one" && tc[i] != "list") fail("tag " sc "." tf[i] " card " tc[i])
        if (tx[i] != "") {
            num(tx[i], 1, 4294967295, "tag " sc "." tf[i] " cap")
            if (k != "Str" && k != "Bytes" && k !~ /^U/) fail("tag " sc "." tf[i] " cap on " tt[i])
        }
    }
    for (i = 0; i < nt; i++)
        visit(ts[i])
    if (bad) exit 1
    print "#pragma once"
    print "#include <cstdint>"
    if (types != "") printf "\n#include \"%s\"\n", types
    print ""
    printf "namespace %s {\n\n", ns
    if (types != "") {
        print "using proto::Code;"
        print "using proto::Const;"
        print "using proto::EnumValue;"
        print "using proto::Kind;"
        print "using proto::Msg;"
        print "using proto::Tag;"
        print ""
    } else {
    print "enum class Kind : uint8_t { U8, U16, U32, U64, I32, I64, Bool, Str, Bytes, Enum, Rec };"
    print ""
    print "struct Const {"
    print "    const char* name;"
    print "    const char* value;"
    print "};"
    print ""
    print "struct Code {"
    print "    const char* name;"
    print "    int value;"
    print "};"
    print ""
    print "struct EnumValue {"
    print "    const char* kind;"
    print "    int value;"
    print "    const char* name;"
    print "};"
    print ""
    print "struct Msg {"
    print "    const char* name;"
    print "    uint8_t id;"
    print "    const char* dir;"
    print "    const char* mode;"
    print "};"
    print ""
    print "struct Tag {"
    print "    const char* scope;"
    print "    uint8_t num;"
    print "    const char* field;"
    print "    const char* type;"
    print "    Kind kind;"
    print "    bool list;"
    print "    uint32_t cap;"
    print "    uint16_t count;"
    print "};"
    print ""
    }
    print "inline constexpr Const kConsts[] = {"
    for (i = 0; i < nc; i++) printf "    {%s, %s},\n", cstr(cn[i]), cstr(cv[i])
    print "};"
    printf "inline constexpr int kConstCount = %d;\n\n", nc
    print "inline constexpr Code kErrs[] = {"
    for (i = 0; i < ne; i++) printf "    {%s, %d},\n", cstr(en[i]), ev[i]
    print "};"
    printf "inline constexpr int kErrCount = %d;\n\n", ne
    print "inline constexpr Code kFeatures[] = {"
    for (i = 0; i < nf; i++) printf "    {%s, %d},\n", cstr(fn[i]), fv[i]
    print "};"
    printf "inline constexpr int kFeatureCount = %d;\n\n", nf
    print "inline constexpr EnumValue kEnums[] = {"
    for (i = 0; i < nu; i++) printf "    {%s, %d, %s},\n", cstr(uk[i]), uv[i], cstr(un[i])
    print "};"
    printf "inline constexpr int kEnumCount = %d;\n\n", nu
    print "inline constexpr Msg kMsgs[] = {"
    for (i = 0; i < nm; i++) printf "    {%s, %s, %s, %s},\n", cstr(mn[i]), mi[i], cstr(md[i]), cstr(mm[i])
    print "};"
    printf "inline constexpr int kMsgCount = %d;\n\n", nm
    print "inline constexpr Tag kTags[] = {"
    for (i = 0; i < nt; i++)
        if (tx[i] != "" || tm[i])
            printf "    {%s, %d, %s, %s, Kind::%s, %s, %s, %d},\n", cstr(ts[i]), tn[i], cstr(tf[i]), cstr(tt[i]),
                kind(tt[i]), tc[i] == "list" ? "true" : "false", tx[i] == "" ? "0" : tx[i] "u", tm[i]
        else
            printf "    {%s, %d, %s, %s, Kind::%s, %s},\n", cstr(ts[i]), tn[i], cstr(tf[i]), cstr(tt[i]), kind(tt[i]),
                tc[i] == "list" ? "true" : "false"
    print "};"
    printf "inline constexpr int kTagCount = %d;\n\n", nt
    for (i = 0; i < nc; i++) {
        if (cv[i] ~ /^(0x[0-9a-fA-F]+|[0-9]+)$/)
            printf "inline constexpr int64_t %s = %s;\n", cn[i], cv[i]
        else
            printf "inline constexpr const char* %s = kConsts[%d].value;\n", cn[i], i
    }
    print ""
    print "namespace err {"
    for (i = 0; i < ne; i++) printf "inline constexpr uint8_t %s = %d;\n", en[i], ev[i]
    print "}"
    print ""
    print "namespace feature {"
    for (i = 0; i < nf; i++) printf "inline constexpr int %s = %d;\n", fn[i], fv[i]
    print "}"
    print ""
    print "namespace msg {"
    for (i = 0; i < nm; i++) printf "inline constexpr uint8_t %s = %s;\n", mn[i], mi[i]
    print "}"
    print ""
    print "namespace val {"
    for (i = 0; i < nu; i++) {
        if (i == 0 || uk[i] != uk[i - 1]) printf "namespace %s {\n", uk[i]
        printf "inline constexpr uint8_t %s = %d;\n", un[i], uv[i]
        if (i == nu - 1 || uk[i] != uk[i + 1]) print "}"
    }
    print "}"
    print ""
    print "namespace tag {"
    for (i = 0; i < nt; i++) {
        s = ts[i]
        gsub(/\./, "_", s)
        if (i == 0 || ts[i] != ts[i - 1]) printf "namespace %s {\n", s
        printf "inline constexpr uint8_t %s = %d;\n", tf[i], tn[i]
        if (i == nt - 1 || ts[i] != ts[i + 1]) print "}"
    }
    print "}"
    print ""
    print "}"
}
' "$src" > "$out.tmp"
mv "$out.tmp" "$out"
echo "$major $minor $sum" > "$lock"
echo "proto.sh: $out $major.$minor $sum"
