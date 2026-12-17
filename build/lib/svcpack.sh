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
       build/lib/svcpack.sh files BOARD PLAYER_OUT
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

testbuild() {
    local mark=$1/testkey t probe=0
    [[ -f $mark ]] || die "no $mark, run BOARD=$board player/build.sh $arch"
    t=$(< "$mark")
    [[ $t == 0 || $t == 1 ]] || die "$mark holds $t, want 0 or 1"
    testkey "$2" && probe=1
    ((t <= probe)) || die "$mark says a FUNEOS_SIG_TESTKEY=1 build, $2 carries no test key"
    ((t))
}

marker() {
    local m s want=0
    m=$(cat "$2/etc/funeos/testkey" 2> /dev/null) || die "marker: no etc/funeos/testkey in the image"
    s=$(< "$1/seq")
    [[ $3 == release ]] || want=1
    [[ $m == "$want" ]] || die "marker: etc/funeos/testkey $m, want $want (a $3 build)"
    [[ $s == 0 || $m == 0 ]] || die "marker: etc/funeos/testkey $m on a release pack (seq $s)"
    echo "svcpack: marker etc/funeos/testkey $m (a $3 build)"
}

field() { awk -v k="$1" '$1 == k {$1 = ""; print substr($0, 2)}' <<< "$2"; }

for_board() { [[ " $(field boards "$1") " == *" $2 "* ]]; }

files() {
    local board=$1 out=$2 rows id kind m b info test=0
    local tool=${FUNEOS_SVCIMAGE:-$out/svc-host/funeos-svcimage}
    [[ -x $tool ]] || die "no $tool, run BOARD=$board player/build.sh $arch"
    rows=$(entries)
    if testbuild "$out" "$out/$arch/funeos"; then
        test=1
    fi
    while read -r id kind; do
        [[ -n $id ]] || continue
        m=$out/svc/$id/manifest b=$out/svc/$id/funeos-$id
        [[ -f $m && -f $b ]] || die "no $b or $m, run BOARD=$board player/build.sh $arch"
        info=$("$tool" manifest "$m") || die "$m does not parse"
        [[ $(field id "$info") == "$id" ]] || die "$m is not the manifest of $id"
        [[ $(field dev "$info") == "$([[ $kind == dev ]] && echo 1 || echo 0)" ]] ||
            die "$m dev flag $(field dev "$info"), build/lib/svc.txt has $id $kind"
        [[ $(field band "$info") == "0 0" ]] || die "$m has an image band ($(field band "$info")), a built in helper has none"
        if ! for_board "$info" "$svcboard"; then
            echo "svcpack: $id is not for $svcboard, not packed" >&2
            continue
        fi
        if [[ $kind == dev ]] && ((!test)); then
            echo "svcpack: $id is dev, not packed in an image with no test key" >&2
            continue
        fi
        echo "755 usr/libexec/funeos-svc/$id/funeos-$id $b"
        echo "644 usr/libexec/funeos-svc/$id/manifest $m"
        echo "svcpack: $id $kind packed, $(stat -c %s "$b") bytes" >&2
        (($(stat -c %s "$b") <= target)) || echo "svcpack: $id is over the $target byte helper target" >&2
    done <<< "$rows"
}

pack() {
    local gen=$3 rows mode dst src
    rows=$(files "$1" "$2")
    while read -r mode dst src; do
        [[ -n $mode ]] || continue
        install -D -m "$mode" "$src" "$gen/$dst"
    done <<< "$rows"
}

verify() {
    local board=$1 out=$2 root=$3 d=$3/usr/libexec/funeos-svc rows got id st size flag mach want info kind=release
    local tool=${FUNEOS_SVCIMAGE:-$out/svc-host/funeos-svcimage} bad=() packed=() p t m u g rc=0 tc
    [[ -x $tool ]] || die "no $tool, run BOARD=$board player/build.sh $arch"
    rows=$(entries)
    if testbuild "$out" "$root/usr/bin/funeos"; then
        kind=test
    fi
    tc=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$root/usr/bin/funeos") ||
        die "keys.py --trust refuses $root/usr/bin/funeos"
    [[ -f $root/etc/funeos/trust ]] || die "no etc/funeos/trust in $root"
    [[ $(< "$root/etc/funeos/trust") == "$tc" ]] ||
        die "etc/funeos/trust holds $(< "$root/etc/funeos/trust"), usr/bin/funeos is a $tc build"
    [[ $kind == test && $tc == testkey || $kind == release && $tc != testkey ]] ||
        die "$out/testkey says a $kind key image, usr/bin/funeos is a $tc build"
    [[ -f $out/trust && $(< "$out/trust") == "$tc" ]] ||
        die "$out/trust says $(cat "$out/trust" 2> /dev/null || echo nothing), usr/bin/funeos is a $tc build"
    [[ $tc != fwtest || $board == a105 ]] || die "usr/bin/funeos is a fwtest build for $board, fwtest is the a105's"
    echo "svcpack: etc/funeos/trust $tc, the class of usr/bin/funeos"
    marker "$out" "$root" "$tc"
    got=$("$tool" check "$root" "$svcboard" "$kind" "$owner") || rc=$?
    ((rc <= 1)) || die "$tool check $root $svcboard failed, rc $rc"
    while read -r id st size flag mach; do
        [[ -n $id ]] || continue
        if [[ $st != ok ]]; then
            bad+=("$id refused, $size")
            continue
        fi
        want=$(awk -v i="$id" '$1 == i {print $2}' <<< "$rows")
        [[ -n $want ]] || bad+=("$id is not in build/lib/svc.txt")
        [[ -z $want || $flag == "$want" ]] || bad+=("$id manifest is $flag, build/lib/svc.txt has $want")
        [[ $mach == "$machine" ]] || bad+=("$id is a $mach binary, not $machine")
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
        [[ -n $id && ($want == release || $kind == test) ]] || continue
        info=$("$tool" manifest "$out/svc/$id/manifest" 2> /dev/null) || { bad+=("no manifest for $id in $out"); continue; }
        if for_board "$info" "$svcboard" && [[ " ${packed[*]} " != *" $id "* ]]; then
            bad+=("$want helper $id is not packed")
        fi
    done <<< "$rows"
    if ((${#bad[@]})); then
        printf 'svcpack: %s\n' "${bad[@]}" >&2
        die "the image's helpers do not match the build ($kind key image)"
    fi
    echo "svcpack: ${#packed[@]} helpers verified ($kind key image)"
}

board=${2:-} svcboard=${2:-} arch=mips
if [[ -n $board ]]; then
    . "$repo/player/dev/boards.sh"
    board_facts "$board" || usage
    arch=$board_arch
    svcboard=${board_image##*/}
fi
case $arch in
    mips) machine=mips32el ;;
    a64 | a64g) machine=aarch64 ;;
    a32) machine=arm ;;
    *) die "board $board arch $arch, want mips, a64, a64g or a32" ;;
esac
case ${1:-} in
    list) (($# == 1)) || usage; entries ;;
    files) (($# == 3)) || usage; files "$2" "$3" ;;
    pack) (($# == 4)) || usage; pack "$2" "$3" "$4" ;;
    verify) (($# == 4)) || usage; verify "$2" "$3" "$4" ;;
    *) usage ;;
esac
