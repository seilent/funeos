#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_A30_KERNEL_OUT:-$repo-a30-kernel-out}
gpl=${FUNEOS_A30_GPL:-$cache/sony/linux-kernel-3.10.26.tar.gz}
gpl_url=https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz
gpl_sha=3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609
icx=$cache/sony/icx
icx_url=https://prodgpl.blob.core.windows.net/download/Audio/NW-A57
zx=$cache/sony/zx300/linux-kernel-3.10.26.tar.gz
zx_url=https://prodgpl.blob.core.windows.net/download/Audio/NW-ZX300/linux-kernel-3.10.26.tar.gz
zx_sha=9ca98ce647656fdc3d8da3d5fdfb9353ac6d230f47e5ff962d244fe060a03442
tc=$cache/arm-eabi-4.8
tc_rev=26e93f6af47f7bd3a9beb5c102a5f45e19bfa38a
tc_url=https://android.googlesource.com/platform/prebuilts/gcc/linux-x86/arm/arm-eabi-4.8/+archive/$tc_rev.tar.gz
tc_sum=8f1c04726c628172380b7fe9fc423f1c5e4eb3fe87d85f0e3dd85cdc699c6f19
v2e=$here/v2e.txt
xp=$repo/build/a105/kernel/patches
xpins=$here/exfat/a105.txt
pins=${FUNEOS_A30_KPINS:-$here/stock.txt}
[[ -f $pins && $(dirname "$(realpath -e "$pins")") == "$(realpath -e "$here")" ]] ||
    { echo "build/a30/kmod/build.sh: pins file $pins, want a file of build/a30/kmod" >&2; exit 2; }

die() {
    echo "build/a30/kmod/build.sh: $*" >&2
    exit 1
}

card=$(awk '$1 == "card" {print $2}' "$pins")
[[ $(grep -c '^card ' "$pins") == 1 && $card =~ ^(a57|zx300)$ ]] ||
    die "$pins holds no single 'card a57' or 'card zx300' row, the kernel tree funeos-card.ko builds against"

pin() {
    awk -v k="$1" '$1 == k {print $3}' "$pins"
}

wifi() {
    awk -v k="$1" '$1 == k {sub(/^[^ ]+ /, ""); print}' "$here/wifi.txt"
}

exfat_patches() {
    (cd "$repo/build" && find "${xp#"$repo/build/"}" -maxdepth 1 -type f -name '*-exfat-*.patch' | LC_ALL=C sort)
}

content_sum() {
    (
        cd "$1"
        find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum
        find . -type l -printf '%p -> %l\n' | LC_ALL=C sort
        find . -type f -perm -u+x | LC_ALL=C sort
    ) | sha256sum | cut -c1-64
}

fetch() {
    local url=$1 dst=$2
    mkdir -p "$(dirname "$dst")"
    curl -sSfL --retry 4 --connect-timeout 30 --max-time 1800 -o "$dst.part.$$" "$url" ||
        { rm -f "$dst.part.$$"; die "$url not fetched"; }
    mv "$dst.part.$$" "$dst"
}

zx_source() {
    if [[ ! -f $zx ]] || ! echo "$zx_sha  $zx" | sha256sum -c --status; then
        fetch "$zx_url" "$zx"
        echo "$zx_sha  $zx" | sha256sum -c --status || die "sha256 mismatch for $zx"
    fi
}

sources() {
    local k m t s
    [[ -f $gpl ]] || fetch "$gpl_url" "$gpl"
    id=$(stat -c '%s %Y' "$gpl")
    if [[ ${1:-} == source ]]; then
        echo "$gpl_sha  $gpl" | sha256sum -c --status || die "sha256 mismatch for $gpl"
    elif [[ $(cat "$out/.gpl" 2> /dev/null) != "$id $gpl_sha" ]]; then
        echo "$gpl_sha  $gpl" | sha256sum -c --status || die "sha256 mismatch for $gpl"
        mkdir -p "$out"
        echo "$id $gpl_sha" > "$out/.gpl"
    fi
    [[ $card != zx300 ]] || zx_source
    while read -r k m t s; do
        [[ $k == rebuilt && -n ${s:-} ]] || continue
        [[ $t =~ ^[a-z0-9_]+\.tar\.gz$ && $s =~ ^[0-9a-f]{64}$ ]] ||
            die "$pins row 'rebuilt $m $t $s', want a tarball and its sha256"
        if [[ ! -f $icx/$t ]] || ! echo "$s  $icx/$t" | sha256sum -c --status; then
            fetch "$icx_url/$t" "$icx/$t"
            echo "$s  $icx/$t" | sha256sum -c --status || die "sha256 mismatch for $icx/$t"
        fi
    done < "$pins"
    [[ $(exfat_patches | sed 's|.*/||') == "$(awk '{print $1}' "$xpins")" ]] || {
        diff <(exfat_patches | sed 's|.*/||') <(awk '{print $1}' "$xpins") >&2
        die "the exfat patches in $xp are not the set $xpins pins"
    }
    while read -r m s; do
        [[ $m =~ ^[0-9]{4}-exfat-[A-Za-z0-9._-]+\.patch$ && $s =~ ^[0-9a-f]{64}$ ]] ||
            die "$xpins row '$m $s', want an exfat patch name and its sha256"
        echo "$s  $xp/$m" | sha256sum -c --status || die "sha256 mismatch for $xp/$m, the sum $xpins pins"
    done < "$xpins"
}

if [[ ${1:-} == source ]]; then
    (( $# == 2 )) && [[ -d $2 ]] || { echo "usage: build/a30/kmod/build.sh source DST" >&2; exit 2; }
    sources source
    cp "$gpl" "$2/nw-a57-linux-kernel-3.10.26.tar.gz"
    zx_source
    cp "$zx" "$2/nw-zx300-linux-kernel-3.10.26.tar.gz"
    mapfile -t ts < <(awk '$1 == "rebuilt" && NF == 4 {print $3}' "$pins")
    for t in "${ts[@]}"; do
        cp "$icx/$t" "$2/$t"
    done
    mapfile -t xs < <(exfat_patches)
    ((${#xs[@]})) || die "no exfat patch in $xp"
    tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --mode=go-w,a+rX --format=gnu --exclude=__pycache__ \
        --exclude='*.pyc' -C "$repo/build" -cf - a30/kmod "${xs[@]}" | gzip -n > "$2/funeos-a30-kmod.tar.gz"
    (cd "$2" && sha256sum nw-zx300-linux-kernel-3.10.26.tar.gz nw-a57-linux-kernel-3.10.26.tar.gz "${ts[@]}" \
        funeos-a30-kmod.tar.gz)
    exit 0
fi

(( $# == 1 )) || [[ $# == 2 && $2 == wifi ]] ||
    { echo "usage: build/a30/kmod/build.sh PARTS [wifi] (PARTS: the dir of Sony's update parts 2.bin and 6.bin pinned by \$FUNEOS_A30_KPINS, default build/a30/kmod/stock.txt)" >&2; exit 2; }
stage=${2:-}
boot=$1/2.bin
sys=$1/6.bin
command -v debugfs > /dev/null || die "no debugfs to read the system image with"
mkdir -p "$out"
exec 9> "$out/.lock"
flock -n 9 || die "another build holds $out/.lock"

tcd=$tc/$tc_rev
if [[ ! -d $tcd || $(content_sum "$tcd") != "$tc_sum" ]]; then
    a=$tc/arm-eabi-4.8-$tc_rev.tar.gz
    [[ -f $a ]] || fetch "$tc_url" "$a"
    x=$(mktemp -d "$tc/x.XXXXXX")
    tar -C "$x" -xzf "$a"
    got=$(content_sum "$x")
    [[ $got == "$tc_sum" ]] || { rm -rf "${x:?}"; die "$a holds content $got, want $tc_sum; remove it to fetch it again"; }
    rm -rf "${tcd:?}"
    mv "$x" "$tcd"
fi
echo "build/a30/kmod/build.sh: toolchain $tcd content $tc_sum"

sources

[[ $(md5sum < "$boot" | cut -c1-32) == "$(pin bootimg)" ]] || die "$boot is not md5 $(pin bootimg), the bootimg ${pins##*/} pins"
[[ $(md5sum < "$sys" | cut -c1-32) == "$(pin system)" ]] || die "$sys is not md5 $(pin system), the system ${pins##*/} pins"
st=$out/stock
stamp="$(md5sum < "$pins" | cut -c1-32) $(md5sum < "$v2e" | cut -c1-32)"
if [[ $(cat "$st/.src" 2> /dev/null) != "$stamp" ]]; then
    rm -rf "${st:?}"
    mkdir -p "$st/modules"
    python3 - "$boot" "$st" <<'PY'
import lzma
import struct
import sys
import zlib

d = open(sys.argv[1], "rb").read()
o = 2048
if d[o:o + 4] != b"\x88\x16\x88\x58" or d[o + 8:o + 14] != b"KERNEL":
    sys.exit("build/a30/kmod/build.sh: no MTK KERNEL header at 2048 of the bootimg")
size, = struct.unpack_from("<I", d, o + 4)
z = d[o + 512:o + 512 + size]
i = 0
while True:
    i = z.find(b"\xfd7zXZ\x00", i)
    if i < 0:
        sys.exit("build/a30/kmod/build.sh: no xz stream in the zImage decompresses")
    try:
        raw = lzma.LZMADecompressor(format=lzma.FORMAT_XZ).decompress(z[i:])
        break
    except lzma.LZMAError:
        i += 1
c = raw.find(b"IKCFG_ST")
k = raw.find(b"Linux version ")
if c < 0 or k < 0:
    sys.exit("build/a30/kmod/build.sh: no IKCONFIG or banner in the kernel")
open(sys.argv[2] + "/Image", "wb").write(raw)
open(sys.argv[2] + "/config", "wb").write(zlib.decompressobj(31).decompress(raw[c + 8:]))
open(sys.argv[2] + "/banner", "wb").write(raw[k:raw.index(b"\n", k) + 1])
PY
    [[ $(cat "$st/banner") == "$(sed -n 's/^banner //p' "$pins")" ]] || die "the bootimg kernel says '$(cat "$st/banner")'"
    [[ $(md5sum < "$st/config" | cut -c1-32) == "$(pin config)" ]] || die "the bootimg IKCONFIG is not md5 $(pin config)"
    venv=$cache/a30-kmod-venv-$(sha256sum < "$v2e" | cut -c1-12)
    if [[ ! -x $venv/bin/kallsyms-finder ]]; then
        { python3 -m venv "$venv" &&
            "$venv/bin/pip" install -q --require-hashes --no-deps --only-binary :all: -r "$v2e"; } ||
            die "the kallsyms venv $venv did not install from $v2e"
    fi
    "$venv/bin/python3" "$venv/bin/kallsyms-finder" "$st/Image" 2> "$st/kallsyms.err" |
        sed -nE 's/^ *([0-9a-fA-F]{8,16} [A-Za-z] [^ ]+) *$/\1/p' > "$st/kallsyms" ||
        die "kallsyms-finder failed on $st/Image, $st/kallsyms.err"
    (( $(grep -c ' __ksymtab_' "$st/kallsyms") > 1000 )) || die "kallsyms-finder found too few exports in $st/Image"
    python3 - "$st/Image" "$st/kallsyms" "$pins" <<'PY'
import struct
import sys

img = open(sys.argv[1], "rb").read()
syms = {"_text": [], "port_info_table": []}
for line in open(sys.argv[2]):
    f = line.split()
    if len(f) == 3 and f[2] in syms:
        syms[f[2]].append(int(f[0], 16))
for n, a in syms.items():
    if len(a) != 1:
        sys.exit(f"build/a30/kmod/build.sh: {len(a)} kallsyms lines for {n}, want 1")
base = syms["_text"][0]


def off(a, n):
    o = a - base
    if o < 0 or o + n > len(img):
        sys.exit(f"build/a30/kmod/build.sh: {a:08x} falls outside the Image")
    return o


want = {}
for line in open(sys.argv[3]):
    f = line.split()
    if not f or f[0] != "port":
        continue
    if len(f) != 3 or not f[2].isdigit() or f[1] in want:
        sys.exit(f"build/a30/kmod/build.sh: stock.txt line '{line.strip()}', want one 'port NAME SIZE' per name")
    want[f[1]] = int(f[2])
ports = {}
e = syms["port_info_table"][0]
while True:
    o = off(e, 32)
    p, = struct.unpack_from("<I", img, o)
    if p == 0:
        break
    s = off(p, 1)
    z = img.find(b"\0", s, s + 64)
    name = img[s:z] if z > s else b""
    if not name or not all(0x21 <= c < 0x7f for c in name):
        sys.exit(f"build/a30/kmod/build.sh: the port_info_table entry at {e:08x} names no printable string within 64 bytes")
    name = name.decode()
    if name in ports:
        sys.exit(f"build/a30/kmod/build.sh: port_info_table names {name} twice")
    ports[name], = struct.unpack_from("<i", img, o + 12)
    e += 32
for n, z in want.items():
    if ports.get(n) != z:
        sys.exit(f"build/a30/kmod/build.sh: stock.txt pins port {n} at {z} bytes, port_info_table has {ports.get(n, 'no such port')}")
rows = f"{' and '.join(f'{n} {z}' for n, z in want.items())} as the port rows pin" if want else "no port rows"
print(f"build/a30/kmod/build.sh: port_info_table {len(ports)} ports, {rows}")
PY
    while read -r k m sum; do
        [[ $k == module ]] || continue
        debugfs -R "dump /lib/modules/$m $st/modules/$m" "$sys" 2> /dev/null
        [[ -f $st/modules/$m && $(md5sum < "$st/modules/$m" | cut -c1-32) == "$sum" ]] ||
            die "/lib/modules/$m in $sys is not md5 $sum"
    done < "$pins"
    echo "$stamp" > "$st/.src"
fi
echo "build/a30/kmod/build.sh: stock $(cat "$st/banner")"

image=funeos-kernel:$(sha256sum < "$repo/kernel/Containerfile" | cut -c1-12)
pm=(podman)
[[ -z ${FUNEOS_PODMAN_ROOT:-} ]] || pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
if ! "${pm[@]}" image exists "$image" 2> /dev/null; then
    "${pm[@]}" build -q -t "$image" -f "$repo/kernel/Containerfile" "$repo/kernel" > "$out/image.log" 2>&1 ||
        { tail -n 30 "$out/image.log"; die "podman build failed, log $out/image.log"; }
fi

hash=$({
    (cd "$here" && find . -type f ! -name '*.pyc' -print0 | LC_ALL=C sort -z | xargs -0 sha256sum)
    (cd "$repo/build" && exfat_patches | tr '\n' '\0' | xargs -0 -r sha256sum)
} | sha256sum | cut -c1-64)
log=$out/build.log
wo=$out/wifi
start=$(date +%s)
zxv=()
[[ $card != zx300 ]] || zxv=(-v "$zx:/zx.tar.gz:ro")
if ! "${pm[@]}" run --rm -v "$here:/a30:ro" -v "$out:/out" -v "$gpl:/gpl.tar.gz:ro" -v "$icx:/icx:ro" \
    -v "$xp:/a105:ro" -v "$tcd:/tc:ro" "${zxv[@]}" "$image" \
    bash -c 'bash /a30/build-in.sh "$1" "$2" "$4" "$5" && { [[ $3 != wifi ]] || bash /a30/wifi-in.sh "$1" "$2"; }' bash \
    "$(nproc)" "$gpl_sha" "$stage" "${pins##*/}" "$zx_sha" > "$log" 2>&1; then
    grep -E '^(kernel|wifi):' "$log" || true
    tail -n 30 "$log"
    die "build failed, log $log"
fi
grep -E '^(kernel|wifi):' "$log" || true
want=$(awk '$1 == "rebuilt" {print $2}' "$pins" | paste -sd,)
free=$(awk '$1 == "rebuilt" && NF == 4 {print $2}' "$pins" | paste -sd,)
load=$(awk '$1 == "load" {print $2}' "$pins" | paste -sd,)
mapfile -t oot < <(awk -v d="$out/rebuilt" '$1 == "rebuilt" && NF == 4 {print d "/" $2}' "$pins")
lay=()
while read -r obj fns; do
    lay+=(--layout "$out/gadget/$obj:${fns// /,}")
done < "$here/ncm/layout.txt"
python3 "$here/modcheck.py" --stock "$st/modules" --rebuilt "$out/rebuilt" --exports "$st/kallsyms" --want "$want" \
    --free "$free" --load "$load" --image "$st/Image" --symbols "$st/kallsyms" "${lay[@]}" "$out"/modules/*.ko \
    "${oot[@]}" > "$out/check.txt" ||
    { cat "$out/check.txt"; die "module checks failed, $out/check.txt"; }
cat "$out/check.txt"
if [[ $stage == wifi ]]; then
    lay=()
    while read -r obj fns; do
        lay+=(--layout "$out/wsrc/$obj:${fns// /,}")
    done < <(wifi layout)
    intree=$(awk '$1 == "rebuilt" && NF == 2 {print $2}' "$pins" | paste -sd,)
    python3 "$here/modcheck.py" --stock "$st/modules" --rebuilt "$wo/rebuilt" --exports "$st/kallsyms" --want "$intree" \
        --order "$(wifi order | tr ' ' ,)" --uses "$(wifi uses | tr ' ' ,)" --image "$st/Image" --symbols "$st/kallsyms" \
        "${lay[@]}" "$wo"/modules/*.ko > "$wo/check.txt" ||
        { cat "$wo/check.txt"; die "Wi-Fi module checks failed, $wo/check.txt"; }
    grep -q -a -F /etc/firmware/WIFI_RAM_CODE_ "$wo/modules/wlan_mt.ko" ||
        die "wlan_mt.ko holds no /etc/firmware/WIFI_RAM_CODE_ firmware path"
    { cat "$wo/config.txt"; echo "check: firmware path /etc/firmware/WIFI_RAM_CODE_ in wlan_mt.ko ok"; } >> "$wo/check.txt"
    cat "$wo/check.txt"
fi
{
    echo "tree $hash"
    echo "toolchain arm-eabi-4.8 $tc_rev content $tc_sum"
    echo "gpl $gpl_sha"
    echo "card $card$([[ $card != zx300 ]] || echo " $zx_sha")"
    echo "stock bootimg $(pin bootimg) system $(pin system) config $(pin config)"
    echo "config $(md5sum < "$out/config" | cut -c1-32)"
    awk '$1 == "off" {print "off", $2}' "$pins"
    sed 's/^/delta /' "$out/config-delta.txt"
    for f in "$out"/modules/*.ko; do
        echo "module ${f##*/} $(stat -c %s "$f") $(md5sum < "$f" | cut -c1-32)"
    done
    for f in "${oot[@]}"; do
        echo "oot ${f##*/} $(stat -c %s "$f") $(md5sum < "$f" | cut -c1-32)" \
            "$(cmp -s "$f" "$st/modules/${f##*/}" && echo "equal to Sony's" || echo "differs from Sony's")"
    done
    sed 's/^/differs /' "$out/differs.txt"
    sed -n 's/^check: //p' "$out/check.txt"
    if [[ $stage == wifi ]]; then
        echo "wifi bp.config $(md5sum < "$wo/bp.config" | cut -c1-32)"
        for f in "$wo"/modules/*.ko; do
            echo "wifi module ${f##*/} $(stat -c %s "$f") $(md5sum < "$f" | cut -c1-32)"
        done
        sed -n 's/^check: /wifi /p' "$wo/check.txt"
    fi
    echo "time $(( $(date +%s) - start )) s"
} > "$out/report.txt"
cat "$out/report.txt"
