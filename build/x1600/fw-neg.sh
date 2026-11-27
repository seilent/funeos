#!/usr/bin/env bash
set -uo pipefail

here=$(cd "$(dirname "$0")/../.." && pwd)
built=0
[[ ${1:-} == --built ]] && { built=1; shift; }
boards=("$@")
((${#boards[@]})) || boards=(v1 r1)
for b in "${boards[@]}"; do
    [[ $b == v1 || $b == r1 ]] || { echo "usage: build/x1600/fw-neg.sh [--built] [v1] [r1]" >&2; exit 2; }
done
if ((built)); then
    trees=("$(cd "${FUNEOS_NEG_REPO:-$here}" && pwd)")
else
    trees=("$here")
    [[ -z ${FUNEOS_GATE_BASE:-} ]] || trees+=("$(cd "$FUNEOS_GATE_BASE" && pwd)")
fi
tree=${trees[0]}
work=${FUNEOS_WORK:-$tree/work}
cap=4980736
mtd2=47185920
chunk=524288
r1stock=${FUNEOS_R1_UNPACK:-$here/work/hiby-r1}/rootfs
pass=0 fail=0 side=head

missing() {
    echo "fwneg: $1" >&2
    echo "fwneg: 0 passed, 1 failed"
    exit 2
}

if ((built)); then
    [[ -n ${FUNEOS_WORK:-} ]] || missing "--built needs FUNEOS_WORK, the work dir of the fw.sh all it checks"
    mkdir -p "$work" || missing "no $work"
    k=$(mktemp -d "$work/fwneg.XXXXXX") || missing "no scratch dir in $work"
else
    k=$(mktemp -d "${TMPDIR:-/tmp}/fwneg.XXXXXX") || missing "no scratch dir"
fi

clean() {
    local m
    for m in $(awk -v d="$k/" 'index($2, d) == 1 {print $2}' /proc/mounts | LC_ALL=C sort -r); do
        sudo -n umount "$m"
    done
    if ((built)); then
        sudo -n rm -rf "${k:?}"
    else
        rm -rf "${k:?}"
    fi
}
trap clean EXIT

run() {
    local what=$1 want=$2 out rc=0
    shift 2
    out=$(env "$@" < /dev/null 2>&1) || rc=$?
    if ((rc != 0)) && [[ $out == *"$want"* ]]; then
        echo "PASS $side $what: $(grep -F -m 1 -- "$want" <<< "$out")"
        pass=$((pass + 1))
    else
        echo "FAIL $side $what (rc $rc), want: $want"
        tail -3 <<< "$out"
        fail=$((fail + 1))
    fi
}

check_case() {
    grep -qF -- "$2" "$tree/build/lib/image.sh" && return 0
    if grep -qF -- "$2" "$here/build/lib/image.sh"; then
        echo "SKIP $side $1: no $2 check in $tree/build/lib/image.sh"
    else
        echo "FAIL $side $1: no $2 check in $tree/build/lib/image.sh or $here/build/lib/image.sh"
        fail=$((fail + 1))
    fi
    return 1
}

chain() {
    local o=$1 name=$2 file=$3 type=$4 md5 first next part
    md5=$(md5sum < "$file" | cut -c1-32)
    first=$md5
    (cd "$o" && split -d -a 4 -b "$chunk" "$file" "$name.")
    : > "$o/ota_md5_$name.$first"
    for part in $(cd "$o" && ls "$name".[0-9][0-9][0-9][0-9] | LC_ALL=C sort); do
        next=$(md5sum < "$o/$part" | cut -c1-32)
        echo "$next" >> "$o/ota_md5_$name.$first"
        mv "$o/$part" "$o/$part.$md5"
        md5=$next
    done
    printf 'img_type=%s\nimg_name=%s\nimg_size=%s\nimg_md5=%s\n\n' "$type" "$name" "$(stat -L -c %s "$file")" "$first"
}

ota() {
    local o=$1/ota_v0
    mkdir -p "$o"
    {
        printf 'ota_version=0\n\n'
        chain "$o" xImage "$2" kernel
        chain "$o" rootfs.squashfs "$3" rootfs
    } > "$o/ota_update.in"
}

uimage() {
    python3 - "$1" "$2" <<'EOF'
import struct, sys
data = bytes(int(sys.argv[2]) - 64)
open(sys.argv[1], "wb").write(struct.pack(">IIIIII", 0x27051956, 0, 0, len(data), 0x80f00000, 0x80f00000) + bytes(40) + data)
EOF
}

kout() {
    local o=$1 b=$2 size=$3 r=$4 h
    mkdir -p "$o/r1"
    h=$("$r/kernel/build.sh" hash)
    if [[ $b == v1 ]]; then
        head -c "$size" /dev/zero > "$o/xImage"
    else
        uimage "$o/xImage" "$size"
        mkdir -p "$o/r1/modules"
        echo cst8xx_touch > "$o/r1/modules/cst8xx_touch.ko"
        printf 'tree %s\nstock xImage %s\nmodule cst8xx_touch.ko %s\n' "$h" "$(md5sum < "$5" | cut -c1-32)" \
            "$(md5sum < "$o/r1/modules/cst8xx_touch.ko" | cut -c1-32)" > "$o/r1/report.txt"
        : > "$o/r1/sets-need.txt"
    fi
    printf 'tree %s\nuname 4.4.94+ fwneg\nxImage %s %s\n' "$h" "$size" "$(md5sum < "$o/xImage" | cut -c1-32)" > "$o/report.txt"
    : > "$o/sets-need.txt"
}

player() {
    local o=$1/$2 seq=$3 f
    mkdir -p "$o/mips" "$o/fonts" "$o/ca" "$o/web"
    for f in funeos funeos-fbmsg funeos-rescue funeos-fatck funeos-syncfs funeos-fwsig funeos-wdt funeos-socid funeos-web; do
        echo "$f" > "$o/mips/$f"
    done
    for f in selawkl.ttf selawk.ttf selawkb.ttf selawksl.ttf OFL.txt NotoSansArabic-Regular.ttf NotoSansHebrew-Regular.ttf \
        NotoSansArabic-OFL.txt NotoSansHebrew-OFL.txt NotoSerifJP-Regular.otf NotoSerifJP-OFL.txt; do
        echo "$f" > "$o/fonts/$f"
    done
    echo der > "$o/ca/ca.der"
    echo idx > "$o/ca/ca.idx"
    echo "$seq" > "$o/seq"
    echo datatable > "$o/datatable"
    : > "$o/web/manifest"
    printf 'kName=%s\nkMtpId=%s\nkWebId=%s\n' "$2" \
        "$(sed -n 's/^constexpr int kMtpId = \([0-9]*\);$/\1/p' "$tree/player/board/$2.h")" \
        "$(sed -n 's/^constexpr int kWebId = \([0-9]*\);$/\1/p' "$tree/player/board/$2.h")" > "$o/board.facts"
    mkdir -p "$1/mtp/mips"
    echo umtprd > "$1/mtp/mips/umtprd"
}

stockroot() {
    mkdir -p "$1/etc" "$1/module_driver"
    echo 'root:x:0:0:root:/root:/bin/sh' > "$1/etc/passwd"
    echo 'root:x:0:' > "$1/etc/group"
    grep -m 1 '^insmod lcd_lg35583.ko ' "$tree/build/r1/rootfs/module_driver/lcd_lg35583.sh" > \
        "$1/module_driver/lcd_lg35583.sh"
    grep -m 1 '^insmod axp2101.ko ' "$tree/build/r1/rootfs/module_driver/axp2101.sh" |
        sed 's/\$v/1200000/g; s/\$bv/2800000/g' > "$1/module_driver/axp2101.sh"
}

fake() {
    local c=$k/$1 b=$2 seq=$3 size=$4 r=${5:-$tree} f
    rm -rf "${c:?}"
    mkdir -p "$c"
    player "$c" "$b" "$seq"
    if [[ $b == v1 ]]; then
        stockroot "$c/w/v1/rootfs"
        head -c 4096 /dev/zero > "$c/w/v1/xImage"
        echo d3301d3930309b5433331a2aed741652 > "$c/w/v1/stock.md5"
        kout "$c/k" v1 "$size" "$r"
        args=(FUNEOS_WORK="$c/w" FUNEOS_V1_STOCK="$c/none" FUNEOS_V1_KERNEL="$c/k" FUNEOS_V1_SETS=kernel,touch
            FUNEOS_PLAYER_OUT="$c" FUNEOS_MTP_OUT="$c/mtp" FUNEOS_BT_OUT="$bt" "$r/build/v1/fw.sh" pack)
    else
        stockroot "$c/u/rootfs"
        for f in etc/init.d/S21mount_ubifs usr/bin/mount_ubifs.sh; do
            install -D -m 755 "$r1stock/$f" "$c/u/rootfs/$f" || missing "no stock R1 $f in $r1stock"
        done
        uimage "$c/u/xImage" 4096
        echo squashfs > "$c/u/rootfs.squashfs"
        ota "$c/u/iso" "$c/u/xImage" "$c/u/rootfs.squashfs"
        kout "$c/k" r1 "$size" "$r" "$c/u/xImage"
        args=(FUNEOS_WORK="$c/w" FUNEOS_R1_UNPACK="$c/u" FUNEOS_R1_SCRATCH="$c/s" FUNEOS_R1_KERNEL="$c/k" FUNEOS_R1_SETS=kernel,touch
            FUNEOS_PLAYER_OUT="$c" FUNEOS_MTP_OUT="$c/mtp" FUNEOS_BT_OUT="$bt" "$r/build/r1/fw.sh" pack)
    fi
}

light() {
    local b=$1 c lim point ax
    lim="the V1 limit is $cap"
    [[ $b == r1 ]] && lim="the R1 limit is $cap"
    if [[ $b == v1 ]]; then
        c=$k/stockmd5
        mkdir -p "$c/w/tempotec-v1"
        echo stock > "$c/w/tempotec-v1/v1.upt"
        kout "$c/k" v1 4096 "$tree"
        run "v1 stock image md5" "fw-v1: stock image $c/w/tempotec-v1/v1.upt md5 " \
            -u FUNEOS_V1_STOCK FUNEOS_WORK="$c/w" FUNEOS_V1_KERNEL="$c/k" FUNEOS_V1_SETS=kernel "$tree/build/v1/fw.sh" unpack
        fake unpacked v1 0 4096
        echo 0 > "$k/unpacked/w/v1/stock.md5"
        run "v1 unpacked stock md5" "fw-v1: $k/unpacked/w/v1 was not unpacked from the stock image d3301d3930309b5433331a2aed741652" \
            -u FUNEOS_V1_STOCK FUNEOS_WORK="$k/unpacked/w" FUNEOS_V1_KERNEL="$k/unpacked/k" FUNEOS_V1_SETS=kernel \
            "$tree/build/v1/fw.sh" pack
        fake ximage v1 0 $((cap + 1))
        run "v1 pack xImage cap" "fw-v1: xImage $((cap + 1)) bytes, $lim" "${args[@]}"
        if [[ $side == head ]]; then
            fake notouch v1 0 4096
            run "v1 FUNEOS_V1_SETS without touch" "fw-v1: FUNEOS_V1_SETS 'kernel' has no touch set" \
                "${args[@]/#FUNEOS_V1_SETS=kernel,touch/FUNEOS_V1_SETS=kernel}"
        fi
    else
        fake ximage r1 0 $((cap + 1))
        run "r1 pack uImage cap" "fw-r1: $k/ximage/k/xImage $((cap + 1)) bytes, $lim" "${args[@]}"
        fake ximagelink r1 0 $((cap + 1))
        mv "$k/ximagelink/k/xImage" "$k/ximagelink/xImage" && ln -s "$k/ximagelink/xImage" "$k/ximagelink/k/xImage" ||
            missing "$k/ximagelink uImage not linked"
        run "r1 pack uImage cap through a link" "fw-r1: $k/ximagelink/k/xImage $((cap + 1)) bytes, $lim" "${args[@]}"
        fake nosets r1 0 4096
        run "r1 empty FUNEOS_R1_SETS" "fw-r1: FUNEOS_R1_SETS '' has no kernel set" \
            "${args[@]/#FUNEOS_R1_SETS=kernel,touch/FUNEOS_R1_SETS=}"
        [[ $side != head ]] ||
            run "r1 FUNEOS_R1_XIMAGE=stock" "fw-r1: FUNEOS_R1_XIMAGE is no option" FUNEOS_R1_XIMAGE=stock "${args[@]}"
        if [[ $side == head ]]; then
            fake notouch r1 0 4096
            run "r1 FUNEOS_R1_SETS without touch" "fw-r1: FUNEOS_R1_SETS 'kernel' has no touch set" \
                "${args[@]/#FUNEOS_R1_SETS=kernel,touch/FUNEOS_R1_SETS=kernel}"
            ax="fw-r1: build/r1/rootfs/module_driver/axp2101.sh at DCDC4 1200000 is not the stock axp2101.sh line"
            fake axptwo r1 0 4096
            echo 'sleep 0.01' >> "$k/axptwo/u/rootfs/module_driver/axp2101.sh"
            run "r1 stock axp2101.sh of two lines" "$ax" "${args[@]}"
            fake axpdcdc4 r1 0 4096
            sed -i 's/\(regulator_name=dcdc4 boot_on=enable work_voltage=\)1200000 suspend_volage=1200000/\11800000 suspend_volage=1800000/' \
                "$k/axpdcdc4/u/rootfs/module_driver/axp2101.sh"
            run "r1 stock axp2101.sh with DCDC4 at 1800000" "$ax" "${args[@]}"
        fi
    fi
    fake con "$b" 3 4096
    echo 1 > "$k/con/$b/con"
    run "$b release with FUNEOS_CON=1" "fw-$b: release version (seq 3) built with FUNEOS_CON=1" "${args[@]}"
    fake conbin "$b" 3 4096
    echo con > "$k/conbin/$b/mips/funeos-con"
    run "$b release with funeos-con" "fw-$b: release version (seq 3) with funeos-con in the player out" "${args[@]}"
    rm -rf "${k:?}/tree"
    mkdir -p "$k/tree/player"
    cp -a "$tree/build" "$k/tree/build" && cp -a "$tree/kernel" "$k/tree/kernel" && cp -a "$tree/player/sig" "$k/tree/player/sig" &&
        rm -f "${k:?}"/tree/build/sign/fw-keys/*.pub
    fake nokey "$b" 3 4096 "$k/tree"
    run "$b release with no release key" "fw-$b: release version (seq 3) with no build/sign/fw-keys key" "${args[@]}"
    if check_case "$b ota_compat line other than its md5" 'conf ota_compat'; then
        rm -rf "${k:?}/tree"
        mkdir -p "$k/tree/player"
        cp -a "$tree/build" "$k/tree/build" && cp -a "$tree/kernel" "$k/tree/kernel" && cp -a "$tree/player/sig" "$k/tree/player/sig" &&
            awk '$1 == "ota_compat" {$2 = $2 "x"; f = 1} {print} END {exit !f}' "$tree/build/$b/image.conf" > \
                "$k/tree/build/$b/image.conf" || missing "$k/tree not made"
        fake compat "$b" 0 4096 "$k/tree"
        run "$b ota_compat line other than its md5" "fw-$b: $k/tree/build/$b/image.conf ota_compat is not LINE MD5" "${args[@]}"
    fi
    fake testkey "$b" 3 4096
    for point in "$tree"/build/sign/fw-keys/test/*.pub; do
        python3 -c 'import sys; open(sys.argv[2], "ab").write(bytes.fromhex(open(sys.argv[1]).read().strip()))' \
            "$point" "$k/testkey/$b/mips/funeos"
    done
    run "$b release with a test key" "fw-$b: release version (seq 3) with a test key in funeos or funeos-fwsig" "${args[@]}"
    if check_case "$b player with the web dev hooks" 'FUNEOS_WEB_HOOKS 1'; then
        fake hooks "$b" 0 4096
        printf '\0FUNEOS_WEB_HOOKS 1\0' >> "$k/hooks/$b/mips/funeos"
        run "$b player with the web dev hooks" "fw-$b: $k/hooks/$b/mips/funeos carries the web dev hooks" "${args[@]}"
    fi
    if check_case "$b player with the fatck size seam" 'FUNEOS_FATCK_SIZE 1'; then
        fake seam "$b" 0 4096
        printf '\0FUNEOS_FATCK_SIZE 1\0' >> "$k/seam/$b/mips/funeos-fatck"
        run "$b player with the fatck size seam" \
            "fw-$b: $k/seam/$b/mips/funeos-fatck carries the fatck test size seam" "${args[@]}"
    fi
    if [[ ! -f $bt/stamp/out ]]; then
        echo "FAIL $side $b funeCON cases: no Bluetooth build in $bt, run player/bt/build.sh"
        fail=$((fail + 1))
        return
    fi
    fake con0 "$b" 0 4096
    echo 1 > "$k/con0/$b/con"
    run "$b funeCON with no funeos-con" "fw-$b: FUNEOS_CON=1 build with no $k/con0/$b/mips/funeos-con" "${args[@]}"
    fake contag "$b" 0 4096
    echo 1 > "$k/contag/$b/con"
    echo con > "$k/contag/$b/mips/funeos-con"
    run "$b funeCON helper tag" "fw-$b: funeos-con carries no FD_CON tag" "${args[@]}"
    fake conseam "$b" 0 4096
    echo 1 > "$k/conseam/$b/con"
    printf 'FUNECON_FD_CON_HELPER --test-serve\n' > "$k/conseam/$b/mips/funeos-con"
    run "$b funeCON test seam" "fw-$b: funeos-con carries the --test-serve seam" "${args[@]}"
    fake conplay "$b" 0 4096
    echo 1 > "$k/conplay/$b/con"
    echo FUNECON_FD_CON_HELPER > "$k/conplay/$b/mips/funeos-con"
    run "$b funeCON player tag" "fw-$b: FUNEOS_CON=1 player carries no FD_CON tag" "${args[@]}"
}

holds() {
    local what=$1 want=$2 out rc=0
    shift 2
    out=$(env "$@" < /dev/null 2>&1) || rc=$?
    if ((rc == 0)) && [[ $out == *"$want"* ]]; then
        echo "PASS $side $what: $(grep -F -m 1 -- "$want" <<< "$out")"
        pass=$((pass + 1))
    else
        echo "FAIL $side $what (rc $rc), want: $want"
        tail -3 <<< "$out"
        fail=$((fail + 1))
    fi
}

synth() {
    python3 - "$@" <<'EOF'
import os
import struct
import sys

kind, out = sys.argv[1:3]
interp = sys.argv[3:] == ["interp"]
plant = open(sys.argv[3], "rb").read() if len(sys.argv) > 3 and not interp else b""
head = "<16sHHIIIIIHHHHHH"
ident = b"\x7fELF\x01\x01\x01" + bytes(9)
if kind == "ko":
    parts = [os.urandom(256), os.urandom(256) + plant, os.urandom(256), b"\0.text\0.rodata\0.data\0.shstrtab\0"]
    body, sh = b"", struct.pack("<10I", *[0] * 10)
    for p, name, typ, flags in zip(parts, (1, 7, 15, 21), (1, 1, 1, 3), (6, 2, 3, 0)):
        sh += struct.pack("<10I", name, typ, flags, 0, 52 + len(body), len(p), 0, 0, 1, 0)
        body += p
    open(out, "wb").write(struct.pack(head, ident, 1, 8, 1, 0, 0, 52 + len(body), 0, 52, 0, 0, 40, 5, 4) + body + sh)
else:
    path = b"/lib/ld-musl-mipsel.so.1\0" if interp else b""
    n = 2 if interp else 1
    start = 52 + 32 * n
    body = path + os.urandom(4096) + plant
    size = start + len(body)
    ph = struct.pack("<8I", 1, 0, 0x400000, 0x400000, size, size, 5, 0x1000)
    if interp:
        ph += struct.pack("<8I", 3, start, 0x400000 + start, 0x400000 + start, len(path), len(path), 4, 1)
    open(out, "wb").write(struct.pack(head, ident, 2, 8, 1, 0x400000 + start, 52, 0, 0, 52, 32, n, 40, 0, 0) + ph + body)
EOF
}

slice() {
    python3 - "$@" <<'EOF'
import struct
import sys

path, name, start, end, out = sys.argv[1:6]
d = open(path, "rb").read()
shoff, = struct.unpack_from("<I", d, 0x20)
size, num, strndx = struct.unpack_from("<HHH", d, 0x2e)
sh = [struct.unpack_from("<10I", d, shoff + i * size) for i in range(num)]
names = sh[strndx][4]
for s in sh:
    if d[names + s[0]:d.index(b"\0", names + s[0])] == name.encode():
        open(out, "wb").write(d[s[4] + int(start, 16):s[4] + int(end, 16)])
        sys.exit(0)
sys.exit(f"slice: no {name} in {path}")
EOF
}

apimage() {
    local b=$1 c=$2 s=$3 ko=${4:-} plant=${5:-} x p y z f
    rm -rf "${c:?}"
    mkdir -p "$c/rn/etc/funeos"
    echo 0 > "$c/rn/etc/funeos/seq"
    : > "$c/report.txt"
    while read -r x p y z; do
        [[ $x == "$b" ]] || continue
        f=$c/rn/${p%/}
        mkdir -p "$(dirname "$f")"
        case $p in
            */) cp -a "$bt/alsa" "$f" ;;
            lib/firmware/hbc3000.fw) cp "$tree/kernel/hbc3000/hbc3000.fw" "$f" ;;
            *.ko)
                if [[ ${p##*/} == "$ko" ]]; then synth ko "$f" "$plant"; else synth ko "$f"; fi &&
                    echo "module ${p##*/} $(md5sum < "$f" | cut -c1-32)" >> "$c/report.txt"
                ;;
            *.sh) echo "insmod /${p%.sh}.ko fwneg=$RANDOM$RANDOM" > "$f" ;;
            *) synth exe "$f" ;;
        esac || return 1
    done < "$tree/build/lib/audio-path.txt"
    (cd "$c/rn" && find . -type f | LC_ALL=C sort | sed 's/$/ f 664 build/') > "$c/overlay"
}

audiopath() {
    local b=$1 c=$k/ap-$b s d t m tab want
    if [[ $b == v1 ]]; then
        s=${FUNEOS_V1_STOCK_DIR:-$tree/work/tempotec-v1}/rootfs
        tab=(sa_sound_hbc3000.ko .rodata 17c 204 "128 bytes as v1:module_driver/sa_sound_hbc3000.ko .rodata+0x180 (dsd_i2s_table_ak4493+0x4)" "hardware fact" 9)
    else
        s=${FUNEOS_R1_UNPACK:-$tree/work/hiby-r1}/rootfs
        tab=(codec_cs43131.ko .rodata 1dc 2a0 "128 bytes as r1:module_driver/codec_cs43131.ko .rodata+0x200 (__param_str_cs43131_po_sel_gpio+0xc)" "interface names" 2)
    fi
    if [[ ! -f $s/module_driver/soc_aic.ko || ! -f $bt/alsa/alsa.conf ]]; then
        echo "FAIL $side $b audio path cases: no stock rootfs in $s or no $bt/alsa, run player/bt/build.sh"
        fail=$((fail + 1))
        return
    fi
    slice "$s/module_driver/${tab[0]}" "${tab[1]}" "${tab[2]}" "${tab[3]}" "$k/ap-$b.table" &&
        apimage "$b" "$c" "$s" "${tab[0]}" "$k/ap-$b.table" || missing "$c not made"
    copy() { d=$k/ap-$b-$1; rm -rf "${d:?}"; cp -a "$c" "$d"; }
    holds "$b audio path: a clean image, dpl.conf by its pin" \
        "usr/share/alsa/pcm/dpl.conf: the bytes of v1,r1,r3proii:usr/share/alsa/pcm/dpl.conf, upstream alsa-lib-1.2.16.1.tar.bz2 alsa-lib-1.2.16.1/src/conf/pcm/dpl.conf (pin f740db7f)" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$c/rn" "$c/overlay" "$s" "$c/report.txt"
    holds "$b audio path: a clean image, the ${tab[0]} table window by its row" "${tab[6]} windows allowed (${tab[5]} ${tab[6]})" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$c/rn" "$c/overlay" "$s" "$c/report.txt"
    if [[ $b == v1 ]]; then
        copy release
        echo 3 > "$d/rn/etc/funeos/seq"
        holds "v1 audio path: our hbc3000.fw in a release" "9 windows allowed (hardware fact 9)" \
            python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
        copy vendorfw
        slice "$s/module_driver/sa_sound_hbc3000.ko" .data 0 ac00 "$d/rn/lib/firmware/hbc3000.fw" || missing "no FS_data in $s"
        run "v1 audio path: the vendor FS_data as hbc3000.fw" \
            "lib/firmware/hbc3000.fw+0x40: 64 bytes as v1:module_driver/sa_sound_hbc3000.ko .data+0x40 (FS_data+0x40), no allow row" \
            python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
        slice "$s/module_driver/sa_sound_hbc3000.ko" .data 1 80 "$k/ap-$b.plant" || missing "no FS_data in $s"
        want="bytes as v1:module_driver/sa_sound_hbc3000.ko .data+0x40 (FS_data+0x40), no allow row"
    else
        slice "$s/module_driver/codec_cs43131.ko" .data 3c1 440 "$k/ap-$b.plant" || missing "no codec_cs43131.ko .data in $s"
        want="bytes as r1:module_driver/codec_cs43131.ko .data+0x400 (cs43131_reg+0x48), no allow row"
    fi
    copy window
    synth exe "$d/rn/usr/bin/funeos" "$k/ap-$b.plant"
    run "$b audio path: a 127 byte stock window in usr/bin/funeos" "$want" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy module
    cp "$s/module_driver/sa_sound_switch.ko" "$d/rn/module_driver/sa_sound_switch.ko"
    run "$b audio path: a planted stock audio module" \
        "module_driver/sa_sound_switch.ko: sha256 $(sha256sum < "$s/module_driver/sa_sound_switch.ko" | cut -c1-16) is the stock" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy logline
    slice "$s/module_driver/soc_aic.ko" .rodata.str1.4 c1 140 "$k/ap-$b.log" &&
        synth ko "$d/rn/module_driver/soc_aic.ko" "$k/ap-$b.log" &&
        sed -i "s/^module soc_aic.ko .*/module soc_aic.ko $(md5sum < "$d/rn/module_driver/soc_aic.ko" | cut -c1-32)/" "$d/report.txt" ||
        missing "$d not made"
    run "$b audio path: a vendor log string window in a module" \
        "bytes as $b:module_driver/soc_aic.ko .rodata.str1.4+0x100, no allow row" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    t=$k/ap-$b-tree
    rm -rf "${t:?}"
    mkdir -p "$t/build/lib" "$t/player/bt"
    cp "$tree/build/lib/audiopath.py" "$tree/build/lib/audio-path.txt" "$tree/build/lib/stock.sha256" "$t/build/lib/" &&
        cp "$tree/player/bt/build.sh" "$t/player/bt/" &&
        awk -F'\t' -v s="$b:module_driver/${tab[0]}" -v w="${tab[1]}+0x" '!($2 == s && index($3, w) == 1)' \
            "$tree/build/lib/stock-allow.txt" > "$t/build/lib/stock-allow.txt" || missing "$t not made"
    run "$b audio path: the ${tab[0]} table window without its row" "${tab[4]}, no allow row" \
        python3 "$t/build/lib/audiopath.py" "$b" "$c/rn" "$c/overlay" "$s" "$c/report.txt"
    copy amixer
    cp "$s/usr/bin/amixer" "$d/rn/usr/bin/amixer"
    run "$b audio path: the stock amixer" \
        "usr/bin/amixer: sha256 $(sha256sum < "$s/usr/bin/amixer" | cut -c1-16) is the stock" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy vendor
    mkdir -p "$d/rn/module_driver/vendor" && cp "$s/module_driver/soc_aic.ko" "$d/rn/module_driver/vendor/"
    run "$b audio path: a module_driver/vendor/ path" "module_driver/vendor/ in the image" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy alsaconf
    cp "$s/usr/share/alsa/alsa.conf" "$d/rn/usr/share/alsa/alsa.conf"
    run "$b audio path: a stock ALSA file no pin names" \
        "usr/share/alsa/alsa.conf: sha256 $(sha256sum < "$s/usr/share/alsa/alsa.conf" | cut -c1-16) is the stock v1,r1,r3proii:usr/share/alsa/alsa.conf, no upstream pin" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy report
    m=$(md5sum < "$d/rn/module_driver/soc_aic.ko" | cut -c1-32)
    sed -i '/^module soc_aic.ko /d' "$d/report.txt"
    run "$b audio path: a module in no kernel report" "module_driver/soc_aic.ko: md5 $m is in no kernel report" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy libasound
    mkdir -p "$d/rn/usr/lib" && cp "$s/usr/lib/libasound.so.2.0.0" "$d/rn/usr/lib/"
    run "$b audio path: a stock libasound" "usr/lib/libasound.so.2.0.0: a libasound or libatopology in the image" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy needed
    mkdir -p "$d/rn/usr/sbin" && cp "$s/usr/sbin/alsactl" "$d/rn/usr/sbin/"
    run "$b audio path: an ELF that NEEDS libasound" "usr/sbin/alsactl: NEEDS libasound.so.2" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy interp
    synth exe "$d/rn/usr/bin/funeos" interp
    run "$b audio path: a dynamic usr/bin/funeos" "usr/bin/funeos: has a PT_INTERP" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy truncated
    head -c 40 "$c/rn/usr/bin/funeos" > "$d/rn/usr/bin/funeos"
    run "$b audio path: a truncated ELF" "usr/bin/funeos: an ELF header that does not parse" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
    copy overlay
    sed -i '\|^\./usr/libexec/funeos-bt/bluealsad |d' "$d/overlay"
    run "$b audio path: a file left from stock" "usr/libexec/funeos-bt/bluealsad: the stock file, not an overlay" \
        python3 "$tree/build/lib/audiopath.py" "$b" "$d/rn" "$d/overlay" "$s" "$d/report.txt"
}

disjoint() {
    local b=$1
    cat > "$k/disjoint.py" <<'EOF'
import os
import sys

tree, board, alsa = sys.argv[1:4]
conf = [line.split() for line in open(os.path.join(tree, "build", board, "image.conf")) if line.split()]
gone = [line.strip() for line in open(os.path.join(tree, next(c[1] for c in conf if c[0] == "delete"))) if line.strip()]
paths = {}
for c in conf:
    if c[0] != "overlay":
        continue
    if len(c) > 3:
        paths.update({p: c[2] for p in c[3:]})
        continue
    top = os.path.join(tree, c[2])
    for base, dirs, files in os.walk(top):
        paths.update({os.path.relpath(os.path.join(base, n), top): c[2] for n in files})
tsv = "kernel/modules.tsv" if board == "v1" else f"kernel/boards/{board}/modules.tsv"
for line in open(os.path.join(tree, tsv)).read().splitlines()[1:]:
    c = line.split("\t")
    if c[4] != "-":
        paths[c[3]] = tsv
for line in open(alsa):
    paths[line.split()[1]] = os.path.relpath(alsa, tree)
bad = [f"{p} is under the deleted {g} ({src})" for p, src in sorted(paths.items()) for g in gone
       if p == g or p.startswith(g + "/")]
bad += [f"{g} deletes {d}" for g in gone for d in ("usr/share/alsa", "etc/alsa") if d == g or d.startswith(g + "/")]
if bad:
    sys.exit("disjoint: " + "; ".join(bad))
print(f"disjoint: {board}: {len(paths)} overlay paths, {len(gone)} deleted paths, no overlay path at or under a deleted one")
EOF
    holds "$b overlay and delete sets disjoint" "disjoint: $b: " python3 "$k/disjoint.py" "$tree" "$b" "$tree/build/x1600/alsa.txt"
    { cat "$tree/build/x1600/alsa.txt"; echo "add usr/share/alsa/init/fwneg"; } > "$k/alsa-under.txt"
    run "$b an ALSA overlay under a deleted dir" \
        "usr/share/alsa/init/fwneg is under the deleted usr/share/alsa/init" \
        python3 "$k/disjoint.py" "$tree" "$b" "$k/alsa-under.txt"
}

image=funeos-fw:$(cat "$tree/build/lib/container/Containerfile" "$tree/build/lib/container/ubi-requirements.txt" \
    "$tree/build/lib/container/sortdir.c" | sha256sum | cut -c1-12)
pm=(podman)
read -r -a sglob <<< "${FUNEOS_PODMAN_SUDO:-}"
spm=(sudo -n podman "${sglob[@]}")
read -r -a ctr <<< "${FUNEOS_PODMAN_RUN:-}"
if [[ -n ${FUNEOS_PODMAN_ROOT:-} ]]; then
    pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
    spm+=(--root "$FUNEOS_PODMAN_ROOT/root" --runroot "$FUNEOS_PODMAN_ROOT/root-run")
fi
epoch=$(git -C "$tree" log -1 --format=%ct 2> /dev/null || date +%s)

squash() {
    sudo -n rm -f "$1/$3"
    "${spm[@]}" run --rm "${ctr[@]}" --network none -v "$1:/w" "$image" mksquashfs "/w/$2" "/w/$3" -comp "${5:-lzo}" \
        -b "${4:-$blk}" -noappend -no-xattrs -quiet -no-progress -all-time "$epoch" -mkfs-time "$epoch" > /dev/null &&
        sudo -n chown "$(id -u):$(id -g)" "$1/$3"
}

mkiso() {
    local c=$1 x=$2 r=$3 s=$4 o=$5 id=${6:-$d/isotree/funeos.id} oc=${7:-$d/isotree/ota_v0/ota_compatibility.in}
    rm -rf "${c:?}/isotree"
    ota "$c/isotree" "$x" "$r"
    { [[ ! -f $id ]] || cp "$id" "$c/isotree/funeos.id"; } &&
        { [[ ! -f $oc ]] || cp "$oc" "$c/isotree/ota_v0/ota_compatibility.in"; } &&
        cp "$s/ota_v0/ota_v0.ok" "$c/isotree/ota_v0/ota_v0.ok" && cp "$s/ota_config.in" "$c/isotree/ota_config.in" &&
        "${pm[@]}" run --rm --network none -v "$c:/w" "$image" xorriso -as mkisofs -quiet -J -r -V CDROM -sysid LINUX \
            -o /w/neg.iso /w/isotree && mkdir -p "$(dirname "$o")" && mv "$c/neg.iso" "$o"
}

place() {
    local b=$1 c=$2 f
    mkdir -p "$c/w"
    if [[ $b == v1 ]]; then
        nd=$c/w/v1 nu=$c/w/v1
        mkdir -p "$nd"
        for f in iso xImage rootfs.squashfs stock.md5 gen kgen v1.overlay v1.deleted v1.modes; do
            [[ ! -e $d/$f ]] || cp -a "$d/$f" "$nd/" || return 1
        done
        sudo -n cp -a "$d/rootfs" "$nd/rootfs" || return 1
        nargs=(FUNEOS_WORK="$c/w" "$tree/build/v1/fw.sh")
    else
        nd=$c/s nu=$u
        mkdir -p "$nd"
        for f in gen kgen r1.overlay r1.deleted r1.modes; do
            [[ ! -e $d/$f ]] || cp -a "$d/$f" "$nd/" || return 1
        done
        nargs=(FUNEOS_WORK="$c/w" FUNEOS_R1_UNPACK="$u" FUNEOS_R1_SCRATCH="$nd" "$tree/build/r1/fw.sh")
    fi
}

stockcopy() {
    local c=$1 s
    nu=$c/u
    s=$(realpath -e "$u") && sudo -n cp -a "$s" "$nu" || return 1
    nargs=(FUNEOS_WORK="$c/w" FUNEOS_R1_UNPACK="$nu" FUNEOS_R1_SCRATCH="$nd" "$tree/build/r1/fw.sh")
}

packfill() {
    local b=$1 c=$k/$1-$2 n=$3 what=$4 want=$5
    if [[ $b == v1 ]]; then
        place v1 "$c" || missing "$c not placed"
        sudo -n dd if=/dev/urandom of="$c/w/v1/rootfs/fwneg.bin" bs=4096 count="$n" status=none
        run "$what" "$want" FUNEOS_WORK="$c/w" "$tree/build/v1/fw.sh" pack
    else
        mkdir -p "$c/s"
        nd=$c/s
        stockcopy "$c" || missing "$c not placed"
        sudo -n dd if=/dev/urandom of="$c/u/rootfs/fwneg.bin" bs=4096 count="$n" status=none
        run "$what" "$want" "${nargs[@]}" pack
    fi
    sudo -n rm -rf "${c:?}"
}

builtcases() {
    local b=$1 c x m o
    if [[ $b == v1 ]]; then
        d=$work/v1 u=$d
        kernel=${FUNEOS_V1_KERNEL:-${FUNEOS_KERNEL_OUT:-$tree-kernel-out}}
        x=$kernel/xImage
    else
        d=${FUNEOS_R1_SCRATCH:-$work/r1-fw} u=${FUNEOS_R1_UNPACK:-$tree/work/hiby-r1}
        kernel=${FUNEOS_R1_KERNEL:-${FUNEOS_KERNEL_OUT:-$tree-kernel-out}}
        x=$kernel/xImage
    fi
    for f in "$work/out/$b.upt" "$d/stage" "$d/rootfs.new" "$d/gen" "$d/$b.overlay" "$u/rootfs" "$u/iso" "$x"; do
        [[ -e $f ]] || missing "no $f, run build/$b/fw.sh all with this environment first"
    done
    "${spm[@]}" image exists "$image" && "${pm[@]}" image exists "$image" ||
        missing "no podman image $image, run build/$b/fw.sh all first"

    blk=$(awk '$1 == "fs" {print $4}' "$tree/build/$b/image.conf")
    room=$(awk '$1 == "rootroom" {print $2 * 131072}' "$tree/build/$b/image.conf")
    packfill "$b" packcap 11776 "$b pack rootfs cap" "bytes, mtd2 holds $mtd2"
    if [[ -n $room ]]; then
        packfill "$b" packroom $(((mtd2 - room / 2 - $(stat -c %s "$d/rootfs.new")) / 4096)) "$b pack rootfs allowance" \
            "bytes, over mtd2 less $room bytes of bad block room"
    else
        echo "SKIP $side $b allowance and block cases: no rootroom line in build/$b/image.conf"
    fi

    c=$k/$b-verifycap
    place "$b" "$c" || missing "$c not placed"
    cp "$d/rootfs.new" "$c/big.sq" && truncate -s $((mtd2 + 1)) "$c/big.sq" &&
        mkiso "$c" "$x" "$c/big.sq" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b verify rootfs cap" "fw-$b: rootfs above $mtd2 bytes" "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

    if check_case "$b verify logmask" 'funeos-logmask.sed is not the build/rootfs one'; then
        c=$k/$b-logmask
        place "$b" "$c" || missing "$c not placed"
        sudo -n cp -a "$d/stage" "$c/stage" && sudo -n rm -f "$c/stage/usr/libexec/funeos-logmask.sed" &&
            squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" ||
            missing "$c image not made"
        run "$b verify logmask" "fw-$b: usr/libexec/funeos-logmask.sed is not the build/rootfs one" "${nargs[@]}" verify
        sudo -n rm -rf "${c:?}"
    fi

    c=$k/$b-super
    place "$b" "$c" || missing "$c not placed"
    sudo -n cp -a "$d/stage" "$c/stage" && squash "$c" stage gzip.sq "$blk" gzip &&
        mkiso "$c" "$x" "$c/gzip.sq" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b verify gzip" "fw-$b: squashfs compression" "${nargs[@]}" verify
    if [[ -n $room ]]; then
        cp "$d/rootfs.new" "$c/room.sq" && truncate -s $((mtd2 - room + 1)) "$c/room.sq" &&
            mkiso "$c" "$x" "$c/room.sq" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
        run "$b verify rootfs allowance" "fw-$b: rootfs $((mtd2 - room + 1)) bytes, over mtd2 less $room bytes of bad block room" \
            "${nargs[@]}" verify
        squash "$c" stage big.sq 262144 && mkiso "$c" "$x" "$c/big.sq" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
        run "$b verify block 262144" "fw-$b: squashfs block 262144 bytes, not a power of two from 4096 to 131072" "${nargs[@]}" verify
        cp "$d/rootfs.new" "$c/small.sq" && printf '\000\010\000\000' | dd of="$c/small.sq" bs=1 seek=12 conv=notrunc status=none &&
            printf '\013\000' | dd of="$c/small.sq" bs=1 seek=22 conv=notrunc status=none &&
            mkiso "$c" "$x" "$c/small.sq" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
        run "$b verify block 2048" "fw-$b: squashfs block 2048 bytes, not a power of two from 4096 to 131072" "${nargs[@]}" verify
        alt=$((blk == 131072 ? 65536 : blk * 2))
        squash "$c" stage alt.sq "$alt" && mkiso "$c" "$x" "$c/alt.sq" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
        run "$b verify block $alt" "fw-$b: squashfs block $alt bytes, the recipe packs $blk" "${nargs[@]}" verify
    fi
    sudo -n rm -rf "${c:?}"

    if [[ $b == v1 ]]; then
        c=$k/v1-ximagecap
        place v1 "$c" || missing "$c not placed"
        mkdir -p "$c/k"
        cp "$kernel/sets-need.txt" "$c/k/" && cp "$kernel/xImage" "$c/k/xImage" &&
            truncate -s $((cap + 1)) "$c/k/xImage" || missing "$c kernel not made"
        awk -v m="$(md5sum < "$c/k/xImage" | cut -c1-32)" '$1 == "xImage" {$3 = m} {print}' "$kernel/report.txt" > "$c/k/report.txt"
        mkiso "$c" "$c/k/xImage" "$d/rootfs.new" "$u/iso" "$c/w/out/v1.upt" || missing "$c image not made"
        run "v1 verify xImage cap" "fw-v1: xImage above $cap bytes" FUNEOS_V1_KERNEL="$c/k" "${nargs[@]}" verify
        sudo -n rm -rf "${c:?}"

        c=$k/v1-ximagelink
        place v1 "$c" || missing "$c not placed"
        mkdir -p "$c/k"
        cp "$kernel/sets-need.txt" "$c/k/" && truncate -s $((cap + 1)) "$c/xImage" && ln -s "$c/xImage" "$c/k/" ||
            missing "$c kernel not made"
        awk -v m="$(md5sum < "$c/xImage" | cut -c1-32)" '$1 == "xImage" {$3 = m} {print}' "$kernel/report.txt" > "$c/k/report.txt"
        run "v1 pack xImage cap through a link" "fw-v1: xImage $((cap + 1)) bytes, the V1 limit is $cap" \
            FUNEOS_V1_KERNEL="$c/k" "${nargs[@]}" pack
        sudo -n rm -rf "${c:?}"

        c=$k/v1-ximagelinkok
        place v1 "$c" || missing "$c not placed"
        mkdir -p "$c/k" || missing "$c kernel not made"
        for f in "$kernel"/*; do
            ln -s "$(realpath -e "$f")" "$c/k/${f##*/}" || missing "$c kernel link ${f##*/} not made"
        done
        rc=0
        out=$(env FUNEOS_V1_KERNEL="$c/k" "${nargs[@]}" pack < /dev/null 2>&1) &&
            out=$(env FUNEOS_V1_KERNEL="$c/k" "${nargs[@]}" verify < /dev/null 2>&1) || rc=$?
        if ((rc == 0)) && [[ -L $c/k/xImage && $out == *"fw-v1: verify ok "* ]]; then
            echo "PASS $side v1 pack and verify with a linked xImage under the cap: $(grep -F -m 1 'fw-v1: verify ok ' <<< "$out")"
            pass=$((pass + 1))
        else
            echo "FAIL $side v1 pack and verify with a linked xImage under the cap (rc $rc)"
            tail -3 <<< "$out"
            fail=$((fail + 1))
        fi
        sudo -n rm -rf "${c:?}"

        c=$k/v1-nomemavail
        place v1 "$c" || missing "$c not placed"
        mkdir -p "$c/k"
        cp "$kernel/sets-need.txt" "$c/k/" &&
            { head -c 64 "$kernel/xImage" && printf 'MemTotal: 1 kB\n' | gzip -c; } > "$c/k/xImage" ||
            missing "$c kernel not made"
        awk -v m="$(md5sum < "$c/k/xImage" | cut -c1-32)" '$1 == "xImage" {$3 = m} {print}' "$kernel/report.txt" > "$c/k/report.txt"
        mkiso "$c" "$c/k/xImage" "$d/rootfs.new" "$u/iso" "$c/w/out/v1.upt" || missing "$c image not made"
        run "v1 verify kernel with no MemAvailable" "fw-v1: xImage has no MemAvailable" FUNEOS_V1_KERNEL="$c/k" \
            "${nargs[@]}" verify
        sudo -n rm -rf "${c:?}"
    fi

    if [[ $x == "$kernel/xImage" ]]; then
        for m in DEVTMPFS DEVTMPFS_MOUNT; do
            c=$k/$b-${m,,}
            place "$b" "$c" || missing "$c not placed"
            mkdir -p "$c/k" "$c/w/out" && grep -qx "CONFIG_$m=y" "$kernel/config" &&
                grep -vx "CONFIG_$m=y" "$kernel/config" > "$c/k/config" && cp "$work/out/$b.upt" "$c/w/out/$b.upt" ||
                missing "$c kernel not made"
            for f in "$kernel"/*; do
                [[ ${f##*/} == config ]] || ln -s "$f" "$c/k/" || missing "$c kernel not made"
            done
            run "$b kernel config without CONFIG_$m=y" \
                "fw-$b: /dev as the kernel's devtmpfs needs CONFIG_$m=y, $c/k/config does not have it" \
                FUNEOS_V1_KERNEL="$c/k" FUNEOS_R1_KERNEL="$c/k" "${nargs[@]}" verify
            sudo -n rm -rf "${c:?}"
        done
    fi

    for m in "version v0.0.0-neg" "cardfw no"; do
        c=$k/$b-id-${m%% *}
        place "$b" "$c" || missing "$c not placed"
        [[ -f $d/isotree/funeos.id ]] && awk -v m="$m" 'index($0, substr(m, 1, index(m, " "))) == 1 {$0 = m} {print}' \
            "$d/isotree/funeos.id" > "$c/funeos.id" && ! cmp -s "$c/funeos.id" "$d/isotree/funeos.id" &&
            mkiso "$c" "$x" "$d/rootfs.new" "$u/iso" "$c/w/out/$b.upt" "$c/funeos.id" || missing "$c image not made"
        run "$b funeos.id ${m%% *} line differs" "fw-$b: funeos.id differs from the rootfs: " "${nargs[@]}" verify
        run "$b info, funeos.id ${m%% *} line differs" "funeos.id differs from its rootfs: " "${nargs[@]}" info "$c/w/out/$b.upt"
        sudo -n rm -rf "${c:?}"
    done

    if check_case "$b ota_compatibility.in cases" 'conf ota_compat'; then
        c=$k/$b-compat
        o=$([[ $b == v1 ]] && echo r1 || echo v1)
        place "$b" "$c" || missing "$c not placed"
        [[ -f $d/isotree/ota_v0/ota_compatibility.in ]] && head -c -1 "$d/isotree/ota_v0/ota_compatibility.in" > "$c/short" &&
            awk '$1 == "ota_compat" {print $2; f = 1} END {exit !f}' "$tree/build/$o/image.conf" > "$c/other" &&
            ! cmp -s "$c/other" "$d/isotree/ota_v0/ota_compatibility.in" &&
            mkiso "$c" "$x" "$d/rootfs.new" "$u/iso" "$c/w/out/$b.upt" "$d/isotree/funeos.id" "$c/none" ||
            missing "$c image not made"
        run "$b verify without ota_compatibility.in" "fw-$b: ota_v0/ota_compatibility.in is not the ota_compat line of " \
            "${nargs[@]}" verify
        holds "$b info without ota_compatibility.in, an older image" "board $b" "${nargs[@]}" info "$c/w/out/$b.upt"
        for m in "short:its line without the newline" "other:the $o line"; do
            mkiso "$c" "$x" "$d/rootfs.new" "$u/iso" "$c/w/out/$b.upt" "$d/isotree/funeos.id" "$c/${m%%:*}" ||
                missing "$c image not made"
            run "$b verify with ${m#*:} as ota_compatibility.in" "fw-$b: ota_v0/ota_compatibility.in is not the ota_compat line of " \
                "${nargs[@]}" verify
            run "$b info with ${m#*:} as ota_compatibility.in" \
                "fw-$b: info: $c/w/out/$b.upt ota_v0/ota_compatibility.in is not the ota_compat line of " \
                "${nargs[@]}" info "$c/w/out/$b.upt"
        done
        cp "$work/out/$b.upt" "$c/w/out/$b.upt" || missing "$c image not copied"
        holds "$b verify of the built image" "fw-$b: iso file set as stock with funeos.id and ota_v0/ota_compatibility.in, " \
            "${nargs[@]}" verify
        sudo -n rm -rf "${c:?}"
    fi

    c=$k/$b-con
    place "$b" "$c" || missing "$c not placed"
    sudo -n cp -a "$d/stage" "$c/stage" && sudo -n install -m 775 -o 0 -g 0 "$d/gen/usr/bin/funeos-fbmsg" "$c/stage/usr/bin/funeos-con" &&
        echo 7 | sudo -n tee "$c/stage/etc/funeos/seq" > /dev/null && cp "$d/gen/usr/bin/funeos-fbmsg" "$nd/gen/usr/bin/funeos-con" &&
        echo 7 > "$nd/gen/etc/funeos/seq" && echo "./usr/bin/funeos-con f 775 build" >> "$nd/$b.overlay" &&
        squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b release image with funeos-con" "fw-$b: release image (seq 7) packs usr/bin/funeos-con" "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

    c=$k/$b-version
    place "$b" "$c" || missing "$c not placed"
    sudo -n cp -a "$d/stage" "$c/stage" && echo v0.0.0-neg | sudo -n tee "$c/stage/etc/funeos/version" > /dev/null &&
        echo v0.0.0-neg > "$nd/gen/etc/funeos/version" &&
        squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b etc/funeos/version other than the binary's tag" "fw-$b: /etc/funeos/version is not the FUNEOS_VERSION" \
        "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

    po=${FUNEOS_PLAYER_OUT:-$tree/player/out}/$b
    for m in 'path secret scrob/auth*' 'path secret web/'; do
        check_case "$b datatable without the tar row $m" "'$m'" || continue
        c=$k/$b-tarrows
        place "$b" "$c" || missing "$c not placed"
        mkdir -p "$c/po/$b" || missing "$c/po not made"
        for f in "$po"/*; do
            [[ ${f##*/} == datatable ]] || ln -s "$f" "$c/po/$b/" || missing "$c/po not made"
        done
        grep -vxF "$m" "$po/datatable" > "$c/po/$b/datatable" && ! cmp -s "$po/datatable" "$c/po/$b/datatable" &&
            sudo -n cp -a "$d/stage" "$c/stage" && sudo -n cp "$c/po/$b/datatable" "$c/stage/etc/funeos/datatable" &&
            cp "$c/po/$b/datatable" "$nd/gen/etc/funeos/datatable" &&
            squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" ||
            missing "$c image not made"
        run "$b datatable without the tar row $m" "fw-$b: etc/funeos/datatable has no tar row $m, so funeos-cardfw tars it" \
            FUNEOS_PLAYER_OUT="$c/po" "${nargs[@]}" verify
        sudo -n rm -rf "${c:?}"
    done

    c=$k/$b-tags
    place "$b" "$c" || missing "$c not placed"
    po=${FUNEOS_PLAYER_OUT:-$tree/player/out}/$b
    mkdir -p "$c/po/$b/mips" || missing "$c/po not made"
    for f in "$po"/*; do
        [[ ${f##*/} == mips ]] || ln -s "$f" "$c/po/$b/" || missing "$c/po not made"
    done
    for f in "$po"/mips/*; do
        [[ ${f##*/} == funeos ]] || ln -s "$f" "$c/po/$b/mips/" || missing "$c/po not made"
    done
    cp "$po/mips/funeos" "$c/po/$b/mips/funeos" && printf '\nFUNEOS_VERSION neg-second\n' >> "$c/po/$b/mips/funeos" ||
        missing "$c/po not made"
    run "$b pack of a player with two version tags" "fw-$b: $c/po/$b/mips/funeos carries no single FUNEOS_VERSION tag" \
        FUNEOS_PLAYER_OUT="$c/po" "${nargs[@]}" pack
    sudo -n rm -rf "${c:?}"

    c=$k/$b-marker
    place "$b" "$c" || missing "$c not placed"
    m=$(sudo -n cat "$d/stage/etc/funeos/testkey")
    [[ $m == 0 || $m == 1 ]] || missing "no etc/funeos/testkey in $d/stage"
    sudo -n cp -a "$d/stage" "$c/stage" && echo $((1 - m)) | sudo -n tee "$c/stage/etc/funeos/testkey" > /dev/null &&
        echo $((1 - m)) > "$nd/gen/etc/funeos/testkey" &&
        squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b flipped testkey marker" "svcpack: marker: etc/funeos/testkey $((1 - m)), want $m" "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

    c=$k/$b-initexit
    place "$b" "$c" || missing "$c not placed"
    printf '#!/bin/sh\ntrue\n' > "$c/S99_fwneg" && sudo -n cp -a "$d/stage" "$c/stage" &&
        sudo -n install -m 775 -o 0 -g 0 "$c/S99_fwneg" "$c/stage/etc/init.d/S99_fwneg" &&
        install -D -m 775 "$c/S99_fwneg" "$nd/gen/etc/init.d/S99_fwneg" && echo "./etc/init.d/S99_fwneg f 775 build" >> "$nd/$b.overlay" &&
        squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b init script without exit 0" "fw-$b: etc/init.d/S99_fwneg does not end in exit 0" "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

    if check_case "$b web dev hooks image cases" 'FUNEOS_WEB_HOOKS 1'; then
        c=$k/$b-hooks
        place "$b" "$c" || missing "$c not placed"
        cp "$d/gen/usr/bin/funeos" "$c/funeos" && printf '\0FUNEOS_WEB_HOOKS 1\0' >> "$c/funeos" &&
            m=$(md5sum < "$c/funeos" | cut -c1-32) && sudo -n cp -a "$d/stage" "$c/stage" &&
            sudo -n install -m 775 -o 0 -g 0 "$c/funeos" "$c/stage/usr/bin/funeos" &&
            echo "$m" | sudo -n tee "$c/stage/etc/funeos/build" > /dev/null && cp "$c/funeos" "$nd/gen/usr/bin/funeos" &&
            echo "$m" > "$nd/gen/etc/funeos/build" &&
            squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
        run "$b image whose funeos carries the web dev hooks" "fw-$b: usr/bin/funeos carries the web dev hooks" "${nargs[@]}" verify
        run "$b info, funeos carries the web dev hooks" "fw-$b: info: $c/w/out/$b.upt usr/bin/funeos carries the web dev hooks" \
            "${nargs[@]}" info "$c/w/out/$b.upt"
        sudo -n rm -rf "${c:?}"
    fi

    c=$k/$b-helper
    place "$b" "$c" || missing "$c not placed"
    sudo -n cp -a "$d/stage" "$c/stage" && sudo -n chmod 664 "$c/stage/usr/libexec/funeos-late" &&
        sed -i 's|^\./usr/libexec/funeos-late f 775 |./usr/libexec/funeos-late f 664 |' "$nd/$b.overlay" &&
        squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b helper not executable" "usr/libexec/funeos-late: not an executable file in the image (kLateStage is 1)" "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

    c=$k/$b-setgid
    place "$b" "$c" || missing "$c not placed"
    if [[ $b == r1 ]]; then
        stockcopy "$c" || missing "$c not placed"
    fi
    sudo -n cp -a "$u/rootfs" "$c/stock" && sudo -n chmod g+s "$c/stock/etc" && squash "$c" stock stock.sq &&
        sudo -n cp -a "$d/stage" "$c/stage" && sudo -n chmod g+s "$c/stage/etc" && squash "$c" stage rootfs.new ||
        missing "$c squashfs not made"
    if [[ $b == v1 ]]; then
        cp "$c/stock.sq" "$nd/rootfs.squashfs"
    else
        sudo -n rm -rf "${nu:?}/iso/ota_v0" && sudo -n chown -R "$(id -u):$(id -g)" "$nu/iso" &&
            mkdir -p "$c/siso" && ota "$c/siso" "$nu/xImage" "$c/stock.sq" && cp -a "$c/siso/ota_v0" "$nu/iso/" &&
            cp "$u/iso/ota_v0/ota_v0.ok" "$nu/iso/ota_v0/" && sudo -n cp "$c/stock.sq" "$nu/rootfs.squashfs" ||
            missing "$c stock unpack not made"
    fi
    mkiso "$c" "$x" "$c/rootfs.new" "$nu/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b setuid or setgid" "fw-$b: setuid or setgid in the image: /etc" "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

    c=$k/$b-alsa
    place "$b" "$c" || missing "$c not placed"
    if [[ $b == v1 ]]; then
        m=$c/w/v1/rootfs
    else
        stockcopy "$c" || missing "$c not placed"
        m=$nu/rootfs
    fi
    sudo -n install -m 644 /dev/null "$m/usr/share/alsa/fwneg.conf" || missing "$c not made"
    run "$b pack with a stock ALSA file stock.delete leaves" \
        "fw-$b: build/$b/stock.delete does not delete the usr/share/alsa paths build/lib/alsalist.py lists" "${nargs[@]}" pack
    sudo -n rm -rf "${c:?}"

    c=$k/$b-alsabt
    place "$b" "$c" || missing "$c not placed"
    mkdir -p "$c/bt" && cp -a "$bt/stamp" "$bt/bin" "$bt/alsa" "$bt/licenses" "$c/bt/" && : > "$c/bt/alsa/fwneg.conf" ||
        missing "$c/bt not made"
    run "$b pack with an ALSA file build/x1600/alsa.txt leaves" \
        "fw-$b: build/x1600/alsa.txt is not what build/lib/alsalist.py lists for the stock and the bt out usr/share/alsa" \
        FUNEOS_BT_OUT="$c/bt" "${nargs[@]}" pack
    sudo -n rm -rf "${c:?}"

    if [[ $b == v1 ]]; then
        c=$k/$b-nohook
        place "$b" "$c" || missing "$c not placed"
        sudo -n cp -a "$d/stage" "$c/stage" && sudo -n rm -f "$c/stage/sbin/usb_adb_enable.sh" &&
            squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" ||
            missing "$c image not made"
        run "$b image without the adbd hook" "sbin/usb_adb_enable.sh: image" "${nargs[@]}" verify
        sudo -n rm -rf "${c:?}"
    else
        c=$k/$b-adbd
        place "$b" "$c" || missing "$c not placed"
        stockcopy "$c" || missing "$c not placed"
        m=$(sudo -n md5sum < "$(realpath -e "$u")/rootfs/usr/bin/adbd" | cut -c1-32)
        for f in "$nu/rootfs/usr/bin/adbd" "$c/stage/usr/bin/adbd"; do
            [[ $f == "$nu"/* ]] || sudo -n cp -a "$d/stage" "$c/stage" || missing "$c stage not copied"
            sudo -n python3 -c 'import sys; p = sys.argv[1]; b = open(p, "rb").read()
n = b.replace(b"/sbin/usb_adb_enable.sh", b"/sbin/usb_adb_fwnegx.sh")
sys.exit(n == b or open(p, "wb").write(n) != len(n))' "$f" || missing "$f hook string not changed"
        done
        squash "$c" u/rootfs stock.sq && squash "$c" stage rootfs.new && sudo -n rm -rf "${nu:?}/iso/ota_v0" &&
            sudo -n chown -R "$(id -u):$(id -g)" "$nu/iso" && mkdir -p "$c/siso" && ota "$c/siso" "$nu/xImage" "$c/stock.sq" &&
            cp -a "$c/siso/ota_v0" "$nu/iso/" && cp "$u/iso/ota_v0/ota_v0.ok" "$nu/iso/ota_v0/" &&
            sudo -n cp "$c/stock.sq" "$nu/rootfs.squashfs" && mkiso "$c" "$x" "$c/rootfs.new" "$nu/iso" "$c/w/out/$b.upt" ||
            missing "$c image not made"
        run "$b adbd without the hook name" "fw-$b: usr/bin/adbd does not run /sbin/usb_adb_enable.sh" "${nargs[@]}" verify
        if [[ $(sudo -n md5sum < "$(realpath -e "$u")/rootfs/usr/bin/adbd" | cut -c1-32) == "$m" ]]; then
            echo "PASS $side $b adbd case: the shared stock adbd unchanged ($m)"
            pass=$((pass + 1))
        else
            echo "FAIL $side $b adbd case: the shared stock adbd changed from $m"
            fail=$((fail + 1))
        fi
        sudo -n rm -rf "${c:?}"
    fi
}

strictcases() {
    local c=$k/strict out
    rm -rf "${c:?}"
    mkdir -p "$c/module_driver" "$c/etc/funeos"
    { printf 'codec\0DRE_EN\0NOS_EN\0Output Full Scale\0'; yes padding | head -n 30000 | tr '\n' '\0'; } > "$c/module_driver/codec.ko"
    echo remote > "$c/module_driver/sa_earpods_adc.ko"
    echo insmod > "$c/module_driver/sa_earpods_adc.sh"
    printf 'boot utils.sh\nboot sa_earpods_adc.sh\n' > "$c/etc/funeos/modules.order"
    if out=$("$tree/build/lib/strictcheck.sh" "$c" /sys/sw DRE_EN NOS_EN "Output Full Scale" 2>&1); then
        echo "PASS $side strictcheck: every mixer control in a 240 KB module and the remote module in the image"
        pass=$((pass + 1))
    else
        echo "FAIL $side strictcheck: a full image refused: $out"
        fail=$((fail + 1))
    fi
    printf 'codec\0DRE_EN\0Output Full Scale\0' > "$c/module_driver/codec.ko"
    run "strictcheck without NOS_EN" "strictcheck: nothing in $c holds the mixer control NOS_EN" \
        "$tree/build/lib/strictcheck.sh" "$c" "" DRE_EN NOS_EN "Output Full Scale"
    printf 'codec\0DRE_EN\0NOS_EN\0' > "$c/module_driver/codec.ko"
    run "strictcheck without Output Full Scale" \
        "strictcheck: nothing in $c holds the mixer control Output Full Scale" \
        "$tree/build/lib/strictcheck.sh" "$c" "" DRE_EN NOS_EN "Output Full Scale"
    rm "$c/module_driver/sa_earpods_adc.ko"
    run "strictcheck without the remote module" \
        "strictcheck: remote switch /sys/sw with no module_driver/sa_earpods_adc.ko and its loader" \
        "$tree/build/lib/strictcheck.sh" "$c" /sys/sw DRE_EN
    printf 'Linux\0master volume\0playback mute\0' > "$c/Image"
    if out=$("$tree/build/lib/strictcheck.sh" "$c/Image" "" "playback mute" 2>&1); then
        echo "PASS $side strictcheck: a kernel Image that holds the control"
        pass=$((pass + 1))
    else
        echo "FAIL $side strictcheck: a kernel Image refused: $out"
        fail=$((fail + 1))
    fi
    run "strictcheck on a kernel Image without output device" \
        "strictcheck: nothing in $c/Image holds the mixer control output device" \
        "$tree/build/lib/strictcheck.sh" "$c/Image" "" "playback mute" "output device"
    echo remote > "$c/module_driver/sa_earpods_adc.ko"
    printf 'boot utils.sh\n' > "$c/etc/funeos/modules.order"
    run "strictcheck without the remote row" \
        "strictcheck: remote switch /sys/sw with no boot sa_earpods_adc.sh row in etc/funeos/modules.order" \
        "$tree/build/lib/strictcheck.sh" "$c" /sys/sw DRE_EN
    rm -rf "${c:?}"
}

for tree in "${trees[@]}"; do
    [[ $tree == "$here" ]] && side=head || side=base
    bt=${FUNEOS_BT_OUT:-$here/player/bt/out}
    [[ $side == head || -z ${FUNEOS_GATE_BASE_BT:-} ]] || bt=$FUNEOS_GATE_BASE_BT
    ((built)) || [[ ! -f $tree/build/lib/strictcheck.sh ]] || strictcases
    for b in "${boards[@]}"; do
        if ((built)); then
            builtcases "$b"
        else
            light "$b"
            [[ $side != head ]] || { audiopath "$b"; disjoint "$b"; }
        fi
    done
done
echo "fwneg: $pass passed, $fail failed"
((fail == 0))
