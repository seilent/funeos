#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
work=${FUNEOS_WORK:-$repo/work}
out=${FUNEOS_KERNEL_OUT:-$repo-kernel-out}
stock=${FUNEOS_V1_STOCK_DIR:-$work/tempotec-v1}
r1=${FUNEOS_R1_UNPACK:-$repo/work/hiby-r1}
tar=$cache/ingenic/ingenic-linux-kernel4.4.94-x1600-v6.0-20240606.tar.bz2
sha=3e8c101b7c12667dcfed888e2eda63cfa833c6e20f22569e2b646c40f8523641
aic=$cache/aic8800/aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz
aic_sha=69200aa0bf268e480af6f6ba4fa472f5bf6869341062c32b627c8cd6f64f88b4
v2e=vmlinux-to-elf==1.3.6

die() {
    echo "kernel/build.sh: $*" >&2
    exit 1
}

tree_hash() {
    local p n
    if [[ ${1:-} == ap80 ]]; then
        p=$(sed -n '/^patches=(/,/^)/s|^ *\([^ ]*\.patch\)$|./patches/\1|p' "$here/build-ap80.sh")
        n=$({ sed -n '/^patches=(/,/^)/p' "$here/build-ap80.sh"; echo 'echo ${#patches[@]}'; } | bash)
        [[ $(grep -c . <<< "$p") == "$n" ]] ||
            die "the ap80 hash read $(grep -c . <<< "$p") of the $n patches in kernel/build-ap80.sh, one name per line"
    fi
    (
        cd "$here"
        if [[ ${1:-} == ap80 ]]; then
            {
                printf '%s\n' ./build.sh ./build-ap80.sh ./Containerfile "$p"
                find . -type f \( -name 'ap80*' -o -path './initramfs-ap80/*' \) ! -name '*.pyc'
            } | LC_ALL=C sort -u | tr '\n' '\0'
        else
            find . -type f ! -name '*.pyc' ! -path './rootfs/etc/*' ! -path './configs/ap80-*.config' \
                ! -path './patches/ap80-*.patch' ! -path './dts/ap80.dts' ! -path './ap80check.py' ! -path './build-ap80.sh' \
                ! -path './initramfs-ap80/*' -print0 | LC_ALL=C sort -z
        fi | xargs -0 sha256sum
    ) | sha256sum | cut -c1-64
}

source_assets() {
    local dst=$1 level=${2:-} k=$out/sdk/kernel/kernel-4.4.94 dts=arch/mips/boot/dts/ingenic/x1600_halley6_module_base.dts
    local t=(tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner) own extra=()
    own=funeos-kernel-$(tree_hash "$level" | cut -c1-12).tar.gz
    [[ $level == ap80 ]] || extra=(-C "$out/tree" "$dts")
    [[ -f $out/sdk/.ok && -d $k && ( $level == ap80 || -f $out/tree/$dts ) ]] ||
        die "no extracted SDK or built tree in $out, run kernel/build.sh first"
    mkdir -p "$dst"
    "${t[@]}" --exclude=.git -C "$(dirname "$k")" -c kernel-4.4.94 | gzip -n > "$dst/ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz"
    "${t[@]}" --exclude='*.pyc' --transform 's|^arch/|kernel/dts/arch/|' \
        -C "$repo" -c kernel "${extra[@]}" | gzip -n > "$dst/$own"
    if [[ $level == ap80 ]]; then
        (cd "$dst" && sha256sum ingenic-linux-kernel4.4.94-*-kernel.tar.gz "$own")
        return
    fi
    echo "$aic_sha  $aic" | sha256sum -c --status || die "sha256 mismatch for $aic, run kernel/fetch.sh"
    cp "$aic" "$dst/"
    (cd "$dst" && sha256sum ingenic-linux-kernel4.4.94-*-kernel.tar.gz "$own" "$(basename "$aic")")
}

dev=
case ${1:-all} in
    hash) [[ -z ${2:-} || $2 == ap80 ]] || die "usage: kernel/build.sh hash [ap80]"; tree_hash "${2:-}"; exit 0 ;;
    source)
        [[ -n ${2:-} ]] || die "usage: kernel/build.sh source DIR [ap80]"
        [[ -z ${3:-} || $3 == ap80 ]] || die "usage: kernel/build.sh source DIR [ap80]"
        source_assets "$2" "${3:-}"
        exit 0
        ;;
    parity | all | abineg) level=${1:-all} ;;
    ap80) level=ap80 dev=${2:-} ;;
    *) echo "usage: kernel/build.sh [all | parity | abineg | ap80 [DEV] | hash [ap80] | source DIR [ap80]]" >&2; exit 2 ;;
esac
[[ -z $dev || ( $dev != base && -f $here/configs/ap80-$dev.config ) ]] || die "no dev fragment kernel/configs/ap80-$dev.config"

[[ -f $tar ]] || die "no SDK tarball $tar, run kernel/fetch.sh"
[[ $level == ap80 || ( -f $stock/xImage && -d $stock/rootfs/module_driver ) ]] || die "no stock V1 xImage and rootfs in $stock"
if [[ $level == all ]]; then
    [[ -f $r1/xImage && -d $r1/rootfs/module_driver ]] || die "no stock R1 xImage and rootfs in $r1, run build/fw-r1.sh unpack"
    r1=$(cd "$r1" && pwd)
    [[ -f $aic ]] || die "no AIC8800 source $aic, run kernel/fetch.sh"
    echo "$aic_sha  $aic" | sha256sum -c --status || die "sha256 mismatch for $aic"
fi
[[ $level != abineg || ( -f $out/abi/a/.ok && -f $out/abi/b/.ok ) ]] || die "no ABI scratch trees in $out/abi, run kernel/build.sh all"
mkdir -p "$out/stock"
exec 9> "$out/.lock"
flock -n 9 || die "another build holds $out/.lock"

id=$(stat -c '%s %Y' "$tar")
if [[ $(cat "$out/.sdk" 2> /dev/null) != "$id $sha" ]]; then
    echo "$sha  $tar" | sha256sum -c --status || die "sha256 mismatch for $tar"
    echo "$id $sha" > "$out/.sdk"
fi

stock_syms() {
    local x=$1 d=$2 sum venv
    sum=$(md5sum < "$x" | cut -c1-32)
    [[ $(cat "$d/.src" 2> /dev/null) != "$sum $v2e" ]] || return 0
    mkdir -p "$d"
    venv=$cache/kernel-venv
    [[ -x $venv/bin/kallsyms-finder ]] || { python3 -m venv "$venv" && "$venv/bin/pip" install -q "$v2e"; }
    python3 - "$x" "$d" <<'PY'
import re, struct, sys, zlib
data = open(sys.argv[1], "rb").read()
raw = zlib.decompressobj(31).decompress(data[data.find(b"\x1f\x8b\x08"):])
open(sys.argv[2] + "/vmlinux", "wb").write(raw)
for m in re.finditer(b"\xd0\x0d\xfe\xed", raw):
    size = struct.unpack(">I", raw[m.start() + 4:m.start() + 8])[0]
    if 1000 < size < 200000:
        open(sys.argv[2] + "/stock.dtb", "wb").write(raw[m.start():m.start() + size])
        break
else:
    sys.exit("kernel/build.sh: no device tree in the stock kernel")
PY
    "$venv/bin/kallsyms-finder" "$d/vmlinux" 2> /dev/null |
        sed -nE 's/^ *([0-9a-fA-F]{8,16} [A-Za-z] [^ ]+) *$/\1/p' > "$d/stock.kallsyms"
    (( $(wc -l < "$d/stock.kallsyms") > 40000 )) || die "kallsyms-finder found too few stock symbols in $x"
    echo "$sum $v2e" > "$d/.src"
}

mounts=()
[[ $level == ap80 ]] || {
    stock_syms "$stock/xImage" "$out/stock"
    md5sum < "$stock/xImage" | cut -c1-32 > "$out/stock/xImage.md5"
    mounts=(-v "$stock/rootfs:/stock:ro")
}
if [[ $level == all ]]; then
    stock_syms "$r1/xImage" "$out/stock-r1"
    python3 "$here/kcmp.py" "$r1/xImage" "$stock/xImage" > "$out/stock-r1/kcmp.txt" ||
        { cat "$out/stock-r1/kcmp.txt"; die "the stock R1 kernel is not the stock V1 build"; }
    md5sum < "$r1/xImage" | cut -c1-32 > "$out/stock-r1/xImage.md5"
    mounts+=(-v "$r1/rootfs:/stock-r1:ro" -v "$aic:/aic8800.tar.gz:ro")
fi

image=funeos-kernel:$(sha256sum < "$here/Containerfile" | cut -c1-12)
pm=(podman)
[[ -z ${FUNEOS_PODMAN_ROOT:-} ]] || pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
if ! "${pm[@]}" image exists "$image" 2> /dev/null; then
    "${pm[@]}" build -q -t "$image" -f "$here/Containerfile" "$here" > "$out/image.log" 2>&1 ||
        { tail -n 30 "$out/image.log"; die "podman build failed, log $out/image.log"; }
fi

hash=$(tree_hash "$level")
log=$out/build.log
[[ $level != abineg ]] || log=$out/abi/negatives.log
start=$(date +%s)
epoch=${SOURCE_DATE_EPOCH:-${FUNEOS_BUILD_UTC:-$(git -C "$here/.." log -1 --format=%ct 2> /dev/null || date +%s)}}
[[ $epoch =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH $epoch, want seconds"
inner=(bash /kernel/build-in.sh "$level" "$(nproc)" "$hash")
if [[ $level == ap80 ]]; then
    ad=$out/ap80${dev:+-$dev}
    log=$ad/build.log
    mkdir -p "$ad"
    if [[ $dev == initramfs ]]; then
        SOURCE_DATE_EPOCH=$epoch "$here/initramfs-ap80/build.sh" "$ad/initramfs" > "$ad/initramfs.log" 2>&1 ||
            { tail -n 30 "$ad/initramfs.log"; die "initramfs build failed, log $ad/initramfs.log"; }
        tail -n 1 "$ad/initramfs.log"
    fi
    inner=(bash /kernel/build-ap80.sh "$(nproc)" "$hash" ${dev:+"$dev"})
fi
if ! "${pm[@]}" run --rm -e SOURCE_DATE_EPOCH="$epoch" -v "$here:/kernel:ro" -v "$out:/out" -v "$tar:/sdk.tar.bz2:ro" \
    "${mounts[@]}" "$image" "${inner[@]}" > "$log" 2>&1; then
    grep -E '^(kernel|check|abi):' "$log" || true
    tail -n 30 "$log"
    die "build failed, log $log"
fi
grep -E '^(kernel|check|abi):' "$log" || true
if [[ $level == abineg ]]; then
    echo "kernel/build.sh: abi negatives done in $(( $(date +%s) - start )) s, log $log"
    exit 0
fi
report=$out/report.txt
[[ $level != ap80 ]] || report=$ad/report.txt
[[ -f $report ]] || die "no report, log $log"
if [[ $level != ap80 ]]; then
    low=$(sed -n 's/^rates_test: min //p' "$out/rates_test.txt")
    floor=$(sed -n 's/^constexpr uint32_t kPcmRateMin = \([0-9]*\);$/\1/p' "$repo/player/board/v1.h")
    [[ -n $low && $low == "$floor" ]] ||
        die "the V1 HBC3000 table starts at ${low:-?} Hz, player/board/v1.h kPcmRateMin is ${floor:-missing}"
    echo "kernel/build.sh: V1 rate floor $low Hz, equal to player/board/v1.h kPcmRateMin"
fi
echo "engine podman" >> "$report"
echo "time $(( $(date +%s) - start )) s" >> "$report"
cat "$report"
