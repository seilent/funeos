#!/usr/bin/env bash
set -euo pipefail
umask 022
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
here=$repo/build/a30
b=${BOARD:-a30}
case $b in
    a30) file=a30.upg magic=FNA030U1 kern=zx300-2.02 tee=zx300-2.02 ups=(a50-1.02 zx300-2.02 a30-1.20) sony=a30-1.20 ;;
    a50) file=a50.upg magic=FNA050U1 kern='' tee=a50-1.02 ups=(a50-1.02) sony=a50-1.02 ;;
    *) echo "fw-a30: BOARD $b, want a30 or a50" >&2; exit 2 ;;
esac
declare -A dmg=([a50-1.02]=NW-A50_V1_02.dmg [a30-1.20]=NW-A30_V1_20.dmg [zx300-2.02]=NW-ZX300_V2_02.dmg)
declare -A key=([a50-1.02]=nw-a50 [a30-1.20]=nw-a30 [zx300-2.02]=nw-zx300)
work=${FUNEOS_WORK:-$repo/work}
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
o=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b
prev=${FUNEOS_A30_PREV:-}
first=${FUNEOS_A30_FIRST:-}
pm=(podman)
[[ -z ${FUNEOS_PODMAN_ROOT:-} ]] || pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
epoch=${SOURCE_DATE_EPOCH:-${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2> /dev/null || true)}}
[[ $epoch =~ ^[0-9]+$ ]] ||
    { echo "fw-$b: no SOURCE_DATE_EPOCH, FUNEOS_BUILD_UTC or git commit time in seconds (got '$epoch')" >&2; exit 2; }

die() {
    echo "fw-$b: $*" >&2
    exit 1
}

usage() {
    cat >&2 <<EOF
usage: build/a30/fw.sh unpack
       build/a30/fw.sh kmod
       build/a30/fw.sh pack
       build/a30/fw.sh verify
       build/a30/fw.sh all
       build/a30/fw.sh info [IMG]
       build/a30/fw.sh imglist
BOARD a30 (default) or a50. Stock: \$FUNEOS_WORK/sony-a30/ (the mirror's link to \$FUNEOS_STOCK_WORK/sony-a30/), Sony's
public updates by the sha256 of build/a30/stock.txt; unpack writes \$FUNEOS_WORK/a30-sony/ by its realpath. Output:
\$FUNEOS_WORK/out/$file and \$FUNEOS_WORK/out/$b/. \$FUNEOS_A30_PREV names the previous release's $file, whose heads
the new heads extend; a build of a seq above 0 needs it, or \$FUNEOS_A30_FIRST set to its version for the first release.
kmod builds the a30's Bluetooth modules (build/a30/kmod/build.sh) from the unpacked ZX300 2.02 parts into
\$FUNEOS_A30_KERNEL_OUT, which pack's payload reads with \$FUNEOS_BT_OUT; all runs unpack, kmod, pack, verify.
imglist prints the path of each file an image compare reads, relative to \$FUNEOS_WORK.
EOF
    exit 2
}

[[ -d $work ]] || die "no work dir $work"
[[ ! -L $(realpath -s -m "$work") ]] || die "$work is a link, give FUNEOS_WORK a dir of its own"
w=$(realpath -e "$work")
stock=$work/sony-a30
u=$w/a30-sony
dir=$w/$b-fw
out=$w/out/$b
upg=$w/out/$file

within() {
    [[ $1 == "$2" || $1 == "$2"/* || $2 == "$1"/* ]]
}

pin() {
    local want
    want=$(awk -v i="$2" -v n="$3" '$1 == i && $2 == n {print $3, $4}' "$here/stock.txt")
    [[ -n $want ]] || die "build/a30/stock.txt has no $2 $3 row"
    [[ "$(stat -L -c %s "$1") $(sha256sum < "$1" | cut -c1-64)" == "$want" ]] ||
        die "$1 is not $2 $3 by build/a30/stock.txt (size and sha256 $want)"
}

tool() {
    awk -v k="$1" '$1 == k {$1 = ""; print substr($0, 2)}' "$here/tools.txt"
}

fetch() {
    [[ -f $2 ]] && echo "$3  $2" | sha256sum -c --status && return 0
    mkdir -p "$(dirname "$2")"
    curl -sSfL --retry 4 --connect-timeout 30 --max-time 1800 -o "$2.part" "$1" || die "$1 not fetched"
    echo "$3  $2.part" | sha256sum -c --status || { rm -f "$2.part"; die "sha256 mismatch for $1"; }
    mv "$2.part" "$2"
}

tool_url() {
    local c=$HOME/.config/funeos/a30-tools.conf v
    [[ -f $c && ! -L $c && -O $c ]] ||
        die "no $c of this user: its '$1 <url>' line names the base URL of $1's sources"
    (((8#$(stat -c %a "$c") & 8#022) == 0)) || die "$c is group or world writable"
    v=$(awk -v k="$1" '$1 == k && NF == 2 {print $2; n++} END {exit n != 1}' "$c") ||
        die "$c holds no single '$1 <url>' line"
    [[ $v =~ ^https://[!-~]+$ ]] || die "$c: $1 $v is not an https URL"
    echo "$v"
}

tools() {
    local ver url sha bin base= n s t
    read -r ver url sha <<< "$(tool 7zip)"
    bin=$(tool 7zzs)
    z=$cache/7zip-$ver/7zzs
    if [[ ! -f $z || $(sha256sum < "$z" | cut -c1-64) != "$bin" ]]; then
        fetch "$url" "$cache/${url##*/}" "$sha"
        rm -rf "${cache:?}/7zip-$ver"
        mkdir -p "$cache/7zip-$ver"
        tar -C "$cache/7zip-$ver" -xJf "$cache/${url##*/}" 7zzs
        [[ $(sha256sum < "$z" | cut -c1-64) == "$bin" ]] || die "$z is not sha256 $bin"
    fi
    s=$( (tool upgtool; cat "$here/upgtool/mg_ossl.c") | sha256sum | cut -c1-16)
    ut=$cache/upgtool-$s/upgtool
    if [[ ! -x $ut ]]; then
        t=$cache/upgtool-$s
        rm -rf "${t:?}"
        mkdir -p "$t"
        while read -r n sha; do
            if ! { [[ -f $cache/upgtool-src/$n ]] && echo "$sha  $cache/upgtool-src/$n" | sha256sum -c --status; }; then
                [[ -n $base ]] || base=$(tool_url upgtool) || exit 1
                fetch "$base/$n" "$cache/upgtool-src/$n" "$sha"
            fi
            cp "$cache/upgtool-src/$n" "$t/$n"
        done <<< "$(tool upgtool)"
        cp "$here/upgtool/mg_ossl.c" "$t/mg_ossl.c"
        (cd "$t" && gcc -O2 -std=c99 -Wall -Wno-deprecated-declarations -o upgtool.part upgtool.c upg.c misc.c \
            keysig_search.c mg_ossl.c -lcrypto -lz -lpthread) > "$t/build.log" 2>&1 || die "upgtool build failed, $t/build.log"
        mv "$t/upgtool.part" "$ut"
    fi
    e2=$("$repo/build/pkg/e2fsprogs.sh" host) || die "build/pkg/e2fsprogs.sh host failed"
}

clear() {
    [[ ! -e $1 ]] || "${pm[@]}" unshare rm -rf "${1:?}" || die "$1 not removed"
}

stamp_of() {
    (awk -v i="$1" '$1 == i' "$here/stock.txt"; cat "$here/tools.txt" "$here/upgtool/mg_ossl.c" "$here/sysimg.py") |
        sha256sum | cut -c1-64
}

scratch_check() {
    local s p
    [[ -d $stock ]] || die "no stock dir $stock, link it to \$FUNEOS_STOCK_WORK/sony-a30"
    s=$(realpath -e "$stock")
    for p in "$u" "$dir" "$w/out"; do
        ! within "$p" "$s" || die "$p is, holds or is inside the stock dir $s"
        [[ $(realpath -m "$p") == "$p" ]] || die "$p is or sits under a link, write it by its own path"
    done
    for p in "$s" "$s"/*; do
        [[ $(realpath -e "$p") != */a30-backup && $(realpath -e "$p") != */a30-backup/* ]] ||
            die "the stock input $p is under an a30-backup dir"
    done
}

cmd_unpack() {
    local id d f p
    scratch_check
    tools
    for id in "${ups[@]}"; do
        d=$u/$id
        if [[ $(cat "$d/stamp" 2> /dev/null) == "$(stamp_of "$id")" ]]; then
            echo "fw-$b: $id unpacked in $d"
            continue
        fi
        clear "$d"
        mkdir -p "$d/part"
        f=$stock/${dmg[$id]}
        [[ -f $f ]] || die "no $f"
        pin "$f" "$id" "${dmg[$id]}"
        "$z" e -so "$f" "${dmg[$id]%.dmg}/.Data/Device/NW_WM_FW.UPG" > "$d/NW_WM_FW.UPG" 2> "$d/7z.log" ||
            die "7zzs did not extract NW_WM_FW.UPG from $f, $d/7z.log"
        pin "$d/NW_WM_FW.UPG" "$id" NW_WM_FW.UPG
        "$ut" -e -m "${key[$id]}" -z 6 -o "$d/part/" "$d/NW_WM_FW.UPG" > "$d/upgtool.log" 2>&1 ||
            die "upgtool did not decrypt $d/NW_WM_FW.UPG, $d/upgtool.log"
        grep -q 'Signature: .* Ok' <(sed 's/\x1b\[[0-9;]*m//g' "$d/upgtool.log") ||
            die "upgtool found no good signature on $d/NW_WM_FW.UPG, $d/upgtool.log"
        for p in 2 5 6; do
            pin "$d/part/$p.bin" "$id" "$p.bin"
        done
        find "$d/part" -type f ! -name 2.bin ! -name 5.bin ! -name 6.bin -delete
        "${pm[@]}" unshare python3 -I "$here/sysimg.py" tree "$e2/debugfs" "$d/part/6.bin" "$d/system" ||
            die "the system tree of $id did not unpack"
        stamp_of "$id" > "$d/stamp"
        echo "fw-$b: unpacked $f to $d"
    done
}

unpack_check() {
    local id p
    scratch_check
    for id in "${ups[@]}"; do
        [[ $(cat "$u/$id/stamp" 2> /dev/null) == "$(stamp_of "$id")" ]] ||
            die "no unpack of $id for this stock.txt, tools.txt and sysimg.py in $u, run build/a30/fw.sh unpack"
        for p in 2 5; do
            pin "$u/$id/part/$p.bin" "$id" "$p.bin"
        done
    done
}

build_facts() {
    local f
    for f in "$o/a32/funeos" "$o/trust" "$o/seq"; do
        [[ -f $f ]] || die "no $f, run BOARD=$b player/build.sh dev"
    done
    class=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$o/a32/funeos") ||
        die "keys.py --trust refuses $o/a32/funeos"
    [[ $(< "$o/trust") == "$class" ]] || die "$o/a32/funeos is a $class build, $o/trust says $(< "$o/trust")"
    seq=$(< "$o/seq")
    version=$(strings -n 8 "$o/a32/funeos" | sed -n 's/^FUNEOS_VERSION //p' | sort -u)
    [[ $version =~ ^[A-Za-z0-9._+-]+$ ]] || die "$o/a32/funeos carries no single FUNEOS_VERSION: ${version//$'\n'/ }"
    [[ $("$repo/build/sign/fwseq.sh" "$version") == "$seq" ]] || die "$o/seq $seq is not the seq of version $version"
    if ((seq > 0)); then
        [[ $class == release ]] || die "seq $seq with a $class build"
        python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$o/a32/funeos" ||
            die "release version (seq $seq) with a test key in $o/a32/funeos"
        if [[ -n $prev ]]; then
            [[ -z $first ]] || die "FUNEOS_A30_FIRST and FUNEOS_A30_PREV both set: a first release has no previous $file"
        else
            [[ $first == "$version" ]] || die "seq $seq with no FUNEOS_A30_PREV: set it to the previous release's $file," \
                "or FUNEOS_A30_FIRST=$version for the first release"
            ! grep -q '^[^ ]* funeos ' "$here/heads-$b.txt" || die "FUNEOS_A30_FIRST is set and build/a30/heads-$b.txt" \
                "holds a funeos row: set FUNEOS_A30_PREV to the previous $file"
        fi
    fi
}

boot_img() {
    local kf=()
    [[ -z $kern ]] || kf=(--kernel-from "$u/$kern/part/2.bin")
    python3 -I "$here/mkboot.py" "$u/a50-1.02/part/2.bin" "$here" "$1" --model "$b" --edits "$here/ramdisk/edits.txt" \
        --rootfs "$u/a50-1.02/system" "${kf[@]}" --list "$2"
}

cmd_pack() {
    local kb
    unpack_check
    tools
    build_facts
    "$repo/build/lib/facts.sh" "$b" || die "build/lib/facts.sh $b failed"
    kb=$(sed -n 's/^kGlBufKb=//p' "$o/board.facts")
    [[ $kb =~ ^[0-9]+$ ]] || die "$o/board.facts has no kGlBufKb"
    grep -qx "    mount tmpfs funeos-gl /dev/funeos-gl nosuid nodev noexec size=${kb}k,mode=0700" \
        "$here/ramdisk/init.funeos.rc" || die "build/a30/ramdisk/init.funeos.rc does not mount /dev/funeos-gl at kGlBufKb ${kb}k"
    "$here/ext4check.sh"
    clear "$dir"
    rm -rf "${out:?}" "$upg"
    mkdir -p "$dir" "$out"
    boot_img "$out/boot.img" "$out/ramdisk.list" > "$out/mkboot.log" || { cat "$out/mkboot.log" >&2; die "mkboot.py failed"; }
    cat "$out/mkboot.log"
    cp "$u/$tee/part/5.bin" "$out/tz.img"
    BOARD=$b FUNEOS_PLAYER_OUT=$(dirname "$o") "$here/payload.sh" "$dir/payload" || die "build/a30/payload.sh failed"
    [[ $(cat "$dir/payload/etc/funeos/board") == "$b" ]] ||
        die "the payload is for board $(cat "$dir/payload/etc/funeos/board"), not $b"
    "${pm[@]}" unshare env SOURCE_DATE_EPOCH="$epoch" bash "$here/mksystem.sh" "$b" "$u" "$dir/payload" \
        "$dir/payload.manifest" "$e2" "$dir/system" "$out/system.img" || die "build/a30/mksystem.sh failed"
    python3 -I "$here/upg.py" pack "$magic" "$seq" "$out" "$upg" "$here/heads-$b.txt" "$version" "${prev:--}" ||
        die "$file not written"
    (cd "$out" && sha256sum boot.img tz.img system.img heads.txt windows.txt) > "$out/sums.txt"
    echo "upg $file sha256 $(sha256sum < "$upg" | cut -c1-64) md5 $(md5sum < "$upg" | cut -c1-32)" > "$out/build.txt"
    echo "fw-$b: $upg $(stat -c %s "$upg") bytes, seq $seq, version $version, class $class"
}

lic_check() {
    local s=$1 l=$1/usr/share/doc/funeos/licenses d f p face lic hit bb e2a lics=("$o/licenses" "$o/audio/$b/licenses")
    [[ $b != a30 ]] || lics+=("${FUNEOS_BT_OUT:-$repo/player/bt/out-a32}/licenses")
    bb=$(BOARD=a30 "$repo/build/pkg/busybox.sh" a32) || die "BOARD=a30 build/pkg/busybox.sh a32 failed"
    e2a=$("$repo/build/pkg/e2fsprogs.sh" a32) || die "build/pkg/e2fsprogs.sh a32 failed"
    cmp -s "$s/usr/share/doc/funeos/LICENSE" "$repo/LICENSE" &&
        cmp -s "$s/usr/share/doc/funeos/THIRD_PARTY.md" "$repo/THIRD_PARTY.md" &&
        cmp -s "$l/linux.txt" "$repo/kernel/COPYING" && cmp -s "$l/busybox.txt" "${bb%/bin}/LICENSE" &&
        cmp -s "$l/e2fsprogs.txt" "$e2a/NOTICE" ||
        die "system.img's LICENSE, THIRD_PARTY.md, or licenses/linux.txt, busybox.txt or e2fsprogs.txt is not its source"
    for d in "${lics[@]}"; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        for f in "$d"/*.txt; do
            cmp -s "$f" "$l/${f##*/}" || die "system.img's licenses/${f##*/} is not $f"
        done
    done
    while IFS= read -r p; do
        hit=
        while read -r face lic; do
            [[ $p == $face ]] || continue
            [[ -s $s/$lic ]] || die "system.img holds $p with no $lic"
            hit=1
            break
        done < "$repo/build/lib/fontlic.txt"
        [[ -n $hit ]] || die "system.img holds $p with no row in build/lib/fontlic.txt"
    done < <(for d in usr/share/funeos usr/resource/fonts; do
        find "$s/$d" -type f \( -iname '*.ttf' -o -iname '*.otf' -o -iname '*.ttc' \) -printf "$d/%P\n"
    done | sort)
    for f in default.otf:cjk_sha Korean.ttf:hangul_sha; do
        p=$(sed -n "s/^${f#*:}=//p" "$repo/player/build.sh")
        [[ -n $p && $(sha256sum < "$s/usr/resource/fonts/${f%%:*}" | cut -c1-64) == "$p" ]] ||
            die "system.img's usr/resource/fonts/${f%%:*} is not the face player/build.sh pins as ${f#*:}"
    done
    echo "fw-$b: system.img ships LICENSE, THIRD_PARTY.md and the license texts of the kernel, busybox, e2fsprogs" \
        "and ${lics[*]}; every face of usr/share/funeos and usr/resource/fonts has its license text; the fallback" \
        "faces are player/build.sh's cjk_sha and hangul_sha"
}

cmd_verify() {
    local v=$dir/verify got want t n
    unpack_check
    tools
    build_facts
    [[ -f $upg && -f $out/sums.txt && -f $dir/payload.manifest ]] || die "no $upg or its build, run build/a30/fw.sh pack"
    (cd "$out" && sha256sum -c --quiet sums.txt) || die "$out/sums.txt does not match the images"
    grep -qxF "upg $file sha256 $(sha256sum < "$upg" | cut -c1-64) md5 $(md5sum < "$upg" | cut -c1-32)" "$out/build.txt" ||
        die "$out/build.txt has no line for these $file bytes"
    python3 -I "$here/upg.py" check "$magic" "$seq" "$out" "$upg" "$here/heads-$b.txt" "$version" "${prev:--}" \
        "$sony=$u/$sony/part" || die "$file check failed"
    diff <(awk -v s="$b" '$1 == "heads" && $2 == s {print $3, $4, $5, $6, $7, $8}' "$here/installer.txt") \
        <(awk '$2 == "sony"' "$here/heads-$b.txt") > /dev/null ||
        die "build/a30/installer.txt's $b heads rows are not the sony rows of build/a30/heads-$b.txt"
    python3 -I - "$here/installer.txt" <<'EOF' || die "build/a30/installer.txt's layout rows do not tile their range"
import re, sys
rows = [l.split(" ") for l in open(sys.argv[1]).read().splitlines()]
def num(x, what):
    if not re.fullmatch(r"0x[0-9a-f]+", x):
        sys.exit("installer.txt: %s is %r, not a hex number" % (what, x))
    return int(x, 16)
for s in [r[1] for r in rows if r[0] == "set"]:
    rng = [r for r in rows if r[0] == "range" and r[1] == s]
    lay = [r for r in rows if r[0] == "layout" and r[1] == s]
    names = [r[2] for r in lay]
    if len(rng) != 1 or names.count("contents") != 1:
        sys.exit("installer.txt: set %s has %d range rows and %d contents rows" % (s, len(rng), names.count("contents")))
    lo, hi = num(rng[0][2], s + " range start"), num(rng[0][3], s + " range end")
    at = lo
    for r in lay[:names.index("contents")]:
        if num(r[4], s + " " + r[2] + " start") != at:
            sys.exit("installer.txt: set %s row %s starts at %s, not at %#x where the row before ends" % (s, r[2], r[4], at))
        at += num(r[5], s + " " + r[2] + " size")
    c = num(lay[names.index("contents")][4], s + " contents start")
    if at != hi or c != hi:
        sys.exit("installer.txt: set %s rows end at %#x, contents starts at %#x, the range ends at %#x" % (s, at, c, hi))
    print("installer.txt: set %s, %d rows before contents tile %#x to %#x" % (s, names.index("contents"), lo, hi))
EOF
    [[ $(sha256sum < "$out/tz.img" | cut -c1-64) == $(awk -v i="$tee" '$1 == i && $2 == "5.bin" {print $4}' "$here/stock.txt") ]] ||
        die "tz.img is not $tee 5.bin"
    clear "$v"
    mkdir -p "$v"
    boot_img "$v/boot.img" "$v/ramdisk.list" > "$v/mkboot.log" || { cat "$v/mkboot.log" >&2; die "mkboot.py failed"; }
    { cmp -s "$v/boot.img" "$out/boot.img" && cmp -s "$v/ramdisk.list" "$out/ramdisk.list"; } ||
        die "boot.img does not rebuild byte equal from Sony's parts and the edit list"
    python3 -I - "$here" "$out/boot.img" "$v/rd" <<'EOF' || die "the ramdisk of boot.img does not unpack"
import gzip, os, stat, sys
sys.path.insert(0, sys.argv[1])
import mkboot
b = mkboot.parse_boot(open(sys.argv[2], "rb").read())
ents, _ = mkboot.cpio_parse(gzip.decompress(mkboot.mtk_split(b["ramdisk"], b"ROOTFS")[1]))
os.makedirs(sys.argv[3], mode=0o700)
for e in ents[:-1]:
    name, mode, p = e["name"], e["f"][1], os.path.join(sys.argv[3], e["name"])
    if name == ".":
        continue
    if stat.S_ISDIR(mode):
        os.makedirs(p, exist_ok=True)
        os.chmod(p, mode & 0o7777 | 0o700)
    elif stat.S_ISLNK(mode):
        os.symlink(e["data"].decode(), p)
    elif stat.S_ISREG(mode):
        open(p, "wb").write(e["data"])
        os.chmod(p, mode & 0o7777 | 0o600)
    else:
        sys.exit("ramdisk entry %s has mode %o" % (name, mode))
EOF
    "${pm[@]}" unshare python3 -I "$here/sysimg.py" expect "$here/system.txt" "$b" "$u" "$dir/payload.manifest" \
        "$v/expect.list" || die "the expected system listing was not made"
    "${pm[@]}" unshare python3 -I "$here/sysimg.py" tree "$e2/debugfs" "$out/system.img" "$v/sys" ||
        die "system.img does not unpack"
    diff "$v/expect.list" "$v/sys.list" > "$v/list.diff" ||
        die "system.img differs from Sony's A50 1.02 system with the listed edits and the payload: $(head -n 6 "$v/list.diff" | tr '\n' '|')"
    echo "fw-$b: system.img holds Sony's A50 1.02 system with exactly build/a30/system.txt's $b edits and the payload," \
        "$(grep -c . "$v/sys.list") entries, owners, modes, md5s and labels"
    n=$(md5sum < "$o/a32/funeos" | cut -c1-32)
    [[ $(< "$v/sys/etc/funeos/build") == "$n" ]] && grep -q "^f 0 0 755 $n [^ ]* usr/bin/funeos\$" "$v/sys.list" ||
        die "system.img's usr/bin/funeos or etc/funeos/build is not $o/a32/funeos (md5 $n)"
    echo "fw-$b: system.img's usr/bin/funeos and etc/funeos/build are $o/a32/funeos, md5 $n"
    lic_check "$v/sys"
    t=$v/feat.img
    truncate -s 64M "$t"
    MKE2FS_CONFIG=$here/rootfs/etc/mke2fs.conf "$e2/mke2fs" -q -F -t ext4 -T default -b 4096 -m 0 "$t" > /dev/null ||
        die "mke2fs of $t failed"
    want=$("$e2/dumpe2fs" -h "$t" 2> /dev/null | sed -n 's/^Filesystem features: *//p')
    got=$("$e2/dumpe2fs" -h "$out/system.img" 2> /dev/null | sed -n 's/^Filesystem features: *//p')
    [[ -n $got && $got == "$want" ]] || die "system.img features '$got', build/a30/rootfs/etc/mke2fs.conf gives '$want'"
    rm -f "$t"
    "$e2/e2fsck" -fn "$out/system.img" > "$v/e2fsck.log" 2>&1 || die "e2fsck -fn finds errors in system.img, $v/e2fsck.log"
    echo "fw-$b: system.img ext4 features $got, e2fsck -fn clean"
    BOARD=$b "$here/verify.sh" "$v/rd" "$v/sys" "$class" || die "build/a30/verify.sh refuses the image"
    clear "$v"
    echo "fw-$b: $file verified: container, windows, heads, boot.img rebuilt, tz.img, system.img listing, class $class," \
        "2.bin and 5.bin of ${ups[*]} re-pinned by sha256, no input under a30-backup"
}

cmd_kmod() {
    [[ $b == a30 ]] || return 0
    unpack_check
    "$repo/build/a30/kmod/build.sh" "$u/$kern/part" || die "build/a30/kmod/build.sh $u/$kern/part failed"
}

cmd_info() {
    local img=${1:-$upg} id
    [[ -f $img ]] || die "info: no image $img"
    python3 -I "$here/upg.py" info "$img" || die "info: $img does not parse"
    if [[ -f $out/sums.txt && $(sha256sum < "$img" | cut -c1-64) == $(awk '$1 == "upg" {print $4}' "$out/build.txt" 2> /dev/null) ]]; then
        sed 's/^/boot /' "$out/mkboot.log"
        grep -v '^= ' "$out/ramdisk.list" | sed 's/^/ramdisk /'
        echo "tee $tee 5.bin to tee1 and tee2"
        for id in "${ups[@]}"; do
            awk -v i="$id" '$1 == i {print "sony", $0}' "$here/stock.txt"
        done
        awk -v m="$b" '$1 == m {$1 = ""; print "edit ramdisk" $0; next} $1 !~ /^a[0-9]+$/ {print "edit ramdisk", $0}' \
            "$here/ramdisk/edits.txt"
        awk -v m="$b" '$1 == m {$1 = ""; print "edit system" $0; next} $1 !~ /^a[0-9]+$/ {print "edit system", $0}' \
            "$here/system.txt"
    fi
    echo "parts heads windows bootimg:bootimg tee:tee1,tee2 android:android"
}

cmd_imglist() {
    local p
    for p in "$upg" "$out/ramdisk.list" "$dir/system/expect.list"; do
        echo "${p#"$w"/}"
    done
}

case ${1:-} in
    unpack) cmd_unpack ;;
    kmod) cmd_kmod ;;
    pack) cmd_pack ;;
    verify) cmd_verify ;;
    info) shift; cmd_info "$@" ;;
    imglist) cmd_imglist ;;
    all)
        "$repo/player/dev/mapkeep.sh" --store > /dev/null || (($? != 3))
        cmd_unpack
        cmd_kmod
        cmd_pack
        cmd_verify
        "$repo/player/dev/mapkeep.sh" --class rest "$o/a32" || (($? != 3))
        ;;
    *) usage ;;
esac
