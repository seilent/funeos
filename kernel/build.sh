#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
work=${FUNEOS_WORK:-$repo/work}
out=${FUNEOS_KERNEL_OUT:-$repo-kernel-out}
stock=${FUNEOS_V1_STOCK_DIR:-$work/tempotec-v1}
tar=$cache/ingenic/ingenic-linux-kernel4.4.94-x1600-v6.0-20240606.tar.bz2
sha=3e8c101b7c12667dcfed888e2eda63cfa833c6e20f22569e2b646c40f8523641
v2e=vmlinux-to-elf==1.3.6

die() {
    echo "kernel/build.sh: $*" >&2
    exit 1
}

tree_hash() {
    (cd "$here" && find . -type f ! -name '*.pyc' ! -name boot-test.sh ! -path './rootfs/etc/*' -print0 | LC_ALL=C sort -z |
        xargs -0 sha256sum) | sha256sum | cut -c1-64
}

source_assets() {
    local dst=$1 k=$out/sdk/kernel/kernel-4.4.94 dts=arch/mips/boot/dts/ingenic/x1600_halley6_module_base.dts
    local t=(tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner)
    [[ -f $out/sdk/.ok && -d $k && -f $out/tree/$dts ]] || die "no extracted SDK or built tree in $out, run kernel/build.sh first"
    mkdir -p "$dst"
    "${t[@]}" --exclude=.git -C "$(dirname "$k")" -c kernel-4.4.94 | gzip -n > "$dst/ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz"
    "${t[@]}" --exclude='*.pyc' --transform 's|^arch/|kernel/dts/arch/|' \
        -C "$repo" -c kernel -C "$out/tree" "$dts" | gzip -n > "$dst/funeos-kernel-$(tree_hash | cut -c1-12).tar.gz"
    (cd "$dst" && sha256sum ingenic-linux-kernel4.4.94-*-kernel.tar.gz "funeos-kernel-$(tree_hash | cut -c1-12).tar.gz")
}

case ${1:-all} in
    hash) tree_hash; exit 0 ;;
    source) [[ -n ${2:-} ]] || die "usage: kernel/build.sh source DIR"; source_assets "$2"; exit 0 ;;
    parity | all) level=${1:-all} ;;
    *) echo "usage: kernel/build.sh [all | parity | hash | source DIR]" >&2; exit 2 ;;
esac

[[ -f $tar ]] || die "no SDK tarball $tar, run kernel/fetch.sh"
[[ -f $stock/xImage && -d $stock/rootfs/module_driver ]] || die "no stock V1 xImage and rootfs in $stock"
mkdir -p "$out/stock"
exec 9> "$out/.lock"
flock -n 9 || die "another build holds $out/.lock"

id=$(stat -c '%s %Y' "$tar")
if [[ $(cat "$out/.sdk" 2> /dev/null) != "$id $sha" ]]; then
    echo "$sha  $tar" | sha256sum -c --status || die "sha256 mismatch for $tar"
    echo "$id $sha" > "$out/.sdk"
fi

ximd5=$(md5sum < "$stock/xImage" | cut -c1-32)
if [[ $(cat "$out/stock/.src" 2> /dev/null) != "$ximd5 $v2e" ]]; then
    venv=$cache/kernel-venv
    [[ -x $venv/bin/kallsyms-finder ]] || { python3 -m venv "$venv" && "$venv/bin/pip" install -q "$v2e"; }
    python3 - "$stock/xImage" "$out/stock" <<'PY'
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
    "$venv/bin/kallsyms-finder" "$out/stock/vmlinux" 2> /dev/null |
        sed -nE 's/^ *([0-9a-fA-F]{8,16} [A-Za-z] [^ ]+) *$/\1/p' > "$out/stock/stock.kallsyms"
    (( $(wc -l < "$out/stock/stock.kallsyms") > 40000 )) || die "kallsyms-finder found too few stock symbols"
    echo "$ximd5 $v2e" > "$out/stock/.src"
fi

image=funeos-kernel:$(sha256sum < "$here/Containerfile" | cut -c1-12)
engine=podman
if ! podman image exists "$image" 2> /dev/null; then
    if ! podman build -q -t "$image" -f "$here/Containerfile" "$here" > /dev/null; then
        command -v docker > /dev/null || die "podman build failed and no docker"
        engine=docker
        docker image inspect "$image" > /dev/null 2>&1 || docker build -q -t "$image" -f "$here/Containerfile" "$here" > /dev/null
    fi
fi

hash=$(tree_hash)
start=$(date +%s)
if ! "$engine" run --rm -v "$here:/kernel:ro" -v "$out:/out" -v "$tar:/sdk.tar.bz2:ro" \
    -v "$stock/rootfs:/stock:ro" "$image" bash /kernel/build-in.sh "$level" "$(nproc)" "$hash" > "$out/build.log" 2>&1; then
    grep -E '^(kernel|check):' "$out/build.log" || true
    tail -n 30 "$out/build.log"
    die "build failed, log $out/build.log"
fi
grep -E '^(kernel|check):' "$out/build.log" || true
[[ -f $out/report.txt ]] || die "no report, log $out/build.log"
echo "engine $engine" >> "$out/report.txt"
echo "time $(( $(date +%s) - start )) s" >> "$out/report.txt"
cat "$out/report.txt"
