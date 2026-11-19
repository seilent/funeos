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
bt=${FUNEOS_BT_OUT:-$here/player/bt/out}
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
    printf 'img_type=%s\nimg_name=%s\nimg_size=%s\nimg_md5=%s\n\n' "$type" "$name" "$(stat -c %s "$file")" "$first"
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
        printf 'tree %s\nstock xImage %s\n' "$h" "$(md5sum < "$5" | cut -c1-32)" > "$o/r1/report.txt"
        : > "$o/r1/sets-need.txt"
    fi
    printf 'tree %s\nuname 4.4.94+ fwneg\nxImage %s %s\n' "$h" "$size" "$(md5sum < "$o/xImage" | cut -c1-32)" > "$o/report.txt"
    : > "$o/sets-need.txt"
}

player() {
    local o=$1/$2 seq=$3 f
    mkdir -p "$o/mips" "$o/fonts" "$o/ca"
    for f in funeos funeos-fbmsg funeos-rescue funeos-fatck funeos-syncfs funeos-fwsig funeos-wdt; do
        echo "$f" > "$o/mips/$f"
    done
    for f in selawkl.ttf selawk.ttf selawkb.ttf selawksl.ttf OFL.txt NotoSansArabic-Regular.ttf NotoSansHebrew-Regular.ttf \
        NotoSansArabic-OFL.txt NotoSansHebrew-OFL.txt; do
        echo "$f" > "$o/fonts/$f"
    done
    echo der > "$o/ca/ca.der"
    echo idx > "$o/ca/ca.idx"
    echo "$seq" > "$o/seq"
    echo datatable > "$o/datatable"
    printf 'kName=%s\nkMtpId=%s\n' "$2" "$(sed -n 's/^constexpr int kMtpId = \([0-9]*\);$/\1/p' "$tree/player/board/$2.h")" > \
        "$o/board.facts"
    mkdir -p "$1/mtp/mips"
    echo umtprd > "$1/mtp/mips/umtprd"
}

stockroot() {
    mkdir -p "$1/etc" "$1/module_driver"
    echo 'root:x:0:0:root:/root:/bin/sh' > "$1/etc/passwd"
    echo 'root:x:0:' > "$1/etc/group"
    grep -m 1 '^insmod lcd_lg35583.ko ' "$tree/build/r1/rootfs/module_driver/lcd_lg35583.sh" > \
        "$1/module_driver/lcd_lg35583.sh"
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
        args=(FUNEOS_WORK="$c/w" FUNEOS_V1_STOCK="$c/none" FUNEOS_V1_KERNEL="$c/k" FUNEOS_V1_SETS=kernel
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
        args=(FUNEOS_WORK="$c/w" FUNEOS_R1_UNPACK="$c/u" FUNEOS_R1_SCRATCH="$c/s" FUNEOS_R1_KERNEL="$c/k" FUNEOS_R1_SETS=kernel
            FUNEOS_PLAYER_OUT="$c" FUNEOS_MTP_OUT="$c/mtp" FUNEOS_BT_OUT="$bt" "$r/build/r1/fw.sh" pack)
    fi
}

light() {
    local b=$1 c lim point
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
    else
        fake ximage r1 0 $((cap + 1))
        run "r1 pack uImage cap" "fw-r1: $k/ximage/k/xImage $((cap + 1)) bytes, $lim" "${args[@]}"
        fake nosets r1 0 4096
        run "r1 empty FUNEOS_R1_SETS" "fw-r1: FUNEOS_R1_SETS '' has no kernel set" "${args[@]/#FUNEOS_R1_SETS=kernel/FUNEOS_R1_SETS=}"
        [[ $side != head ]] ||
            run "r1 FUNEOS_R1_XIMAGE=stock" "fw-r1: FUNEOS_R1_XIMAGE is no option" FUNEOS_R1_XIMAGE=stock "${args[@]}"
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
    fake testkey "$b" 3 4096
    for point in "$tree"/build/sign/fw-keys/test/*.pub; do
        python3 -c 'import sys; open(sys.argv[2], "ab").write(bytes.fromhex(open(sys.argv[1]).read().strip()))' \
            "$point" "$k/testkey/$b/mips/funeos"
    done
    run "$b release with a test key" "fw-$b: release version (seq 3) with a test key in funeos or funeos-fwsig" "${args[@]}"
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
    local c=$1 x=$2 r=$3 s=$4 o=$5 id=${6:-$d/isotree/funeos.id}
    rm -rf "${c:?}/isotree"
    ota "$c/isotree" "$x" "$r"
    { [[ ! -f $id ]] || cp "$id" "$c/isotree/funeos.id"; } &&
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
    local b=$1 c x m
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

    c=$k/$b-tarrows
    place "$b" "$c" || missing "$c not placed"
    po=${FUNEOS_PLAYER_OUT:-$tree/player/out}/$b
    mkdir -p "$c/po/$b" || missing "$c/po not made"
    for f in "$po"/*; do
        [[ ${f##*/} == datatable ]] || ln -s "$f" "$c/po/$b/" || missing "$c/po not made"
    done
    grep -vxF 'path secret scrob/auth*' "$po/datatable" > "$c/po/$b/datatable" && ! cmp -s "$po/datatable" "$c/po/$b/datatable" &&
        sudo -n cp -a "$d/stage" "$c/stage" && sudo -n cp "$c/po/$b/datatable" "$c/stage/etc/funeos/datatable" &&
        cp "$c/po/$b/datatable" "$nd/gen/etc/funeos/datatable" &&
        squash "$c" stage rootfs.new && mkiso "$c" "$x" "$c/rootfs.new" "$u/iso" "$c/w/out/$b.upt" || missing "$c image not made"
    run "$b datatable without the scrobble login tar row" \
        "fw-$b: etc/funeos/datatable has no tar row path secret scrob/auth*, so funeos-cardfw tars it" \
        FUNEOS_PLAYER_OUT="$c/po" "${nargs[@]}" verify
    sudo -n rm -rf "${c:?}"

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
}

for tree in "${trees[@]}"; do
    [[ $tree == "$here" ]] && side=head || side=base
    for b in "${boards[@]}"; do
        if ((built)); then
            builtcases "$b"
        else
            light "$b"
        fi
    done
done
echo "fwneg: $pass passed, $fail failed"
((fail == 0))
