#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
list=${FUNEOS_SVC_LIST:-$repo/build/lib/svc.txt}
owner=${FUNEOS_SVC_OWNER:-0}
group=${FUNEOS_SVC_GROUP:-0}
target=1572864
die() {
    echo "svcpack: $*" >&2
    exit 1
}
usage() {
    cat >&2 <<EOF
usage: build/lib/svcpack.sh list
       build/lib/svcpack.sh pack BOARD PLAYER_OUT GEN
       build/lib/svcpack.sh verify BOARD PLAYER_OUT ROOT
EOF
    exit 2
}

entries() {
    awk '
        NF == 0 { next }
        NF != 2 || length($1) > 12 || $1 !~ /^[a-z0-9]+$/ || $1 == "phone" || ($2 != "release" && $2 != "dev") {
            bad = bad sprintf("line %d: %s\n", NR, $0)
            next
        }
        seen[$1]++ { bad = bad sprintf("line %d: %s twice\n", NR, $1); next }
        { rows = rows $1 " " $2 "\n" }
        END {
            if (bad != "") { printf "%s", bad > "/dev/stderr"; exit 1 }
            printf "%s", rows
        }' "$list" || die "$list: want lines of <id> release|dev"
}

testkey() {
    local rc=0
    [[ -f $1 ]] || die "no $1"
    python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$1" 2> /dev/null || rc=$?
    ((rc == 0 || rc == 3)) || die "keys.py --absent failed on $1, rc $rc"
    ((rc == 3))
}

field() { awk -v k="$1" '$1 == k {$1 = ""; print substr($0, 2)}' <<< "$2"; }

for_board() { [[ " $(field boards "$1") " == *" $2 "* ]]; }

pack() {
    local board=$1 out=$2 gen=$3 rows id kind m b info test=0
    local tool=${FUNEOS_SVCIMAGE:-$out/svc-host/funeos-svcimage}
    [[ -x $tool ]] || die "no $tool, run BOARD=$board player/build.sh mips"
    rows=$(entries)
    if testkey "$out/mips/funeos"; then
        test=1
    fi
    while read -r id kind; do
        [[ -n $id ]] || continue
        m=$out/svc/$id/manifest b=$out/svc/$id/funeos-$id
        [[ -f $m && -f $b ]] || die "no $b or $m, run BOARD=$board player/build.sh mips"
        info=$("$tool" manifest "$m") || die "$m does not parse"
        [[ $(field id "$info") == "$id" ]] || die "$m is not the manifest of $id"
        [[ $(field dev "$info") == "$([[ $kind == dev ]] && echo 1 || echo 0)" ]] ||
            die "$m dev flag $(field dev "$info"), build/lib/svc.txt has $id $kind"
        [[ $(field band "$info") == "0 0" ]] || die "$m has an image band ($(field band "$info")), a built in helper has none"
        if ! for_board "$info" "$board"; then
            echo "svcpack: $id is not for $board, not packed"
            continue
        fi
        if [[ $kind == dev ]] && ((!test)); then
            echo "svcpack: $id is dev, not packed in an image with no test key"
            continue
        fi
        install -D -m 755 "$b" "$gen/usr/libexec/funeos-svc/$id/funeos-$id"
        install -D -m 644 "$m" "$gen/usr/libexec/funeos-svc/$id/manifest"
        echo "svcpack: $id $kind packed, $(stat -c %s "$b") bytes"
        (($(stat -c %s "$b") <= target)) || echo "svcpack: $id is over the $target byte helper target"
    done <<< "$rows"
}

verify() {
    local board=$1 out=$2 root=$3 d=$3/usr/libexec/funeos-svc rows got id st size flag mach want info kind=release
    local tool=${FUNEOS_SVCIMAGE:-$out/svc-host/funeos-svcimage} bad=() packed=() p t m u g rc=0
    [[ -x $tool ]] || die "no $tool, run BOARD=$board player/build.sh mips"
    rows=$(entries)
    if testkey "$root/usr/bin/funeos"; then
        kind=test
    fi
    got=$("$tool" check "$root" "$board" "$kind" "$owner") || rc=$?
    ((rc <= 1)) || die "$tool check $root $board failed, rc $rc"
    while read -r id st size flag mach; do
        [[ -n $id ]] || continue
        if [[ $st != ok ]]; then
            bad+=("$id refused, $size")
            continue
        fi
        want=$(awk -v i="$id" '$1 == i {print $2}' <<< "$rows")
        [[ -n $want ]] || bad+=("$id is not in build/lib/svc.txt")
        [[ -z $want || $flag == "$want" ]] || bad+=("$id manifest is $flag, build/lib/svc.txt has $want")
        [[ $mach == mips32el ]] || bad+=("$id is a $mach binary, not mips32el")
        [[ $(sha256sum < "$d/$id/funeos-$id") == "$(sha256sum < "$out/svc/$id/funeos-$id" 2> /dev/null)" ]] ||
            bad+=("$id differs from $out/svc/$id/funeos-$id")
        info=$("$tool" manifest "$d/$id/manifest" 2> /dev/null) || info=
        [[ $(field band "$info") == "0 0" ]] || bad+=("$id has an image band ($(field band "$info"))")
        packed+=("$id")
        echo "svcpack: $id $flag, $size bytes"
    done <<< "$got"
    if [[ -e $d || -L $d ]]; then
        while read -r p t m u g; do
            id=${p%%/*}
            if [[ " ${packed[*]} " != *" $id "* ]]; then
                bad+=("$p is not a packed helper")
            elif [[ $p == "$id" ]]; then
                [[ "$t $m $u $g" == "d 755 $owner $group" ]] || bad+=("$p is $t $m $u $g, want d 755 $owner $group")
            elif [[ $p == "$id/funeos-$id" ]]; then
                [[ "$t $m $u $g" == "f 755 $owner $group" ]] || bad+=("$p is $t $m $u $g, want f 755 $owner $group")
            elif [[ $p == "$id/manifest" ]]; then
                [[ "$t $m $u $g" == "f 644 $owner $group" ]] || bad+=("$p is $t $m $u $g, want f 644 $owner $group")
            else
                bad+=("$p is not a helper file")
            fi
        done < <(find "$d" -mindepth 1 -printf '%P %y %m %U %G\n')
        [[ $(find "$d" -maxdepth 0 -printf '%y %m %U %G') == "d 755 $owner $group" ]] ||
            bad+=("usr/libexec/funeos-svc is not d 755 $owner $group")
    fi
    while read -r id want; do
        [[ -n $id && $want == release ]] || continue
        info=$("$tool" manifest "$out/svc/$id/manifest" 2> /dev/null) || { bad+=("no manifest for $id in $out"); continue; }
        if for_board "$info" "$board" && [[ " ${packed[*]} " != *" $id "* ]]; then
            bad+=("release helper $id is not packed")
        fi
    done <<< "$rows"
    if ((${#bad[@]})); then
        printf 'svcpack: %s\n' "${bad[@]}" >&2
        die "the image's helpers do not match the build ($kind key image)"
    fi
    echo "svcpack: ${#packed[@]} helpers verified ($kind key image)"
}

case ${1:-} in
    list) (($# == 1)) || usage; entries ;;
    pack) (($# == 4)) || usage; pack "$2" "$3" "$4" ;;
    verify) (($# == 4)) || usage; verify "$2" "$3" "$4" ;;
    *) usage ;;
esac
