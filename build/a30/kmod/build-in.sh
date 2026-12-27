#!/usr/bin/env bash
set -euo pipefail

jobs=$1 gpl_sha=$2 zx_sha=$4
a=/a30
pins=$a/$3
o=/out
src=$o/src
ours=(net/bluetooth/bluetooth.ko net/bluetooth/rfcomm/rfcomm.ko drivers/bluetooth/hci_vhci.ko)

export PATH=/tc/bin:$PATH
command -v arm-eabi-gcc > /dev/null || { echo "kernel: no arm-eabi-gcc in /tc/bin" >&2; exit 1; }
echo "kernel: $(arm-eabi-gcc -v 2>&1 | tail -n 1)"
tree="$gpl_sha $(cat "$a"/patches/bt/*.patch | sha256sum | cut -c1-64)"
if [[ $(cat "$src/.funeos-gpl" 2> /dev/null) != "$tree" ]]; then
    echo "kernel: extracting the GPL tree"
    rm -rf "${src:?}"
    mkdir -p "$src"
    tar --no-same-owner -xzf /gpl.tar.gz -C "$src"
    for p in "$a"/patches/bt/*.patch; do
        patch -d "$src" -p1 -F0 -N -t --no-backup-if-mismatch < "$p" ||
            { echo "kernel: ${p##*/} does not apply clean to the GPL tree" >&2; exit 1; }
    done
    echo "$tree" > "$src/.funeos-gpl"
fi
cd "$src"
MK=(make ARCH=arm CROSS_COMPILE=arm-eabi- "HOSTCC=gcc -fcommon" LOCALVERSION=)

frag=$o/frag.config
cp "$a/bt.config" "$frag"
while IFS= read -r l; do
    [[ $l =~ ^[[:space:]]*off([[:space:]]|$) ]] || continue
    [[ $l =~ ^off\ (CONFIG_[A-Za-z0-9_]+)$ ]] ||
        { echo "kernel: ${pins##*/} row '$l', want 'off CONFIG_NAME'" >&2; exit 1; }
    k=${BASH_REMATCH[1]}
    ! grep -q -E "^$k=" "$o/stock/config" ||
        { echo "kernel: ${pins##*/} row '$l' turns off $k, which the stock config sets" >&2; exit 1; }
    echo "# $k is not set" >> "$frag"
done < "$pins"
syms=$(sed -nE 's/^(# )?(CONFIG_[A-Za-z0-9_]+)[= ].*/\2/p' "$frag" | paste -sd'|')
grep -v -E "^(# )?($syms)[= ]" "$o/stock/config" > .config
cat "$frag" >> .config
"${MK[@]}" olddefconfig > /dev/null
cp .config "$o/config"
awk '
function parse(line, s) {
    if (line ~ /^CONFIG_[A-Za-z0-9_]+=/) {
        s = line
        sub(/=.*/, "", s)
        key = s
        val = substr(line, length(s) + 2)
        return 1
    }
    if (line ~ /^# CONFIG_[A-Za-z0-9_]+ is not set$/) {
        s = line
        sub(/^# /, "", s)
        sub(/ is not set$/, "", s)
        key = s
        val = "n"
        return 1
    }
    return 0
}
FILENAME == ARGV[1] { if (parse($0)) frag[key] = val; next }
FILENAME == ARGV[2] { if (parse($0)) stock[key] = val; next }
{ if (parse($0)) { now[key] = val; order[++n] = key } }
END {
    bad = 0
    for (k in frag)
        if (!(k in now) || now[k] != frag[k]) { print "lost " k " want " frag[k] " got " (k in now ? now[k] : "absent"); bad = 1 }
    for (k in stock)
        if (!(k in frag) && (!(k in now) || now[k] != stock[k])) { print "moved " k " " stock[k] " to " (k in now ? now[k] : "absent"); bad = 1 }
    for (i = 1; i <= n; i++) {
        k = order[i]
        if (k in stock || k in frag)
            continue
        print "added " k "=" now[k]
        if (now[k] != "n" && k !~ /^CONFIG_BT_/)
            bad = 1
    }
    exit bad
}' "$frag" "$o/stock/config" .config > "$o/config-delta.txt" ||
    { cat "$o/config-delta.txt"; echo "kernel: the config moved or set an option outside CONFIG_BT_" >&2; exit 1; }
echo "kernel: config: the stock config with bt.config, $(grep -c '^added ' "$o/config-delta.txt") options added" \
    "($(grep -c '^added .*=[^n]' "$o/config-delta.txt" || true) set), none moved"

echo "kernel: make -j$jobs modules"
"${MK[@]}" -j"$jobs" modules
rm -rf "${o:?}/modules" "${o:?}/rebuilt"
mkdir -p "$o/modules" "$o/rebuilt"
for m in "${ours[@]}"; do
    [[ -f $m ]] || { echo "kernel: no $m" >&2; exit 1; }
    arm-eabi-strip --strip-debug -o "$o/modules/${m##*/}" "$m"
done
declare -A differs=()
while IFS= read -r l; do
    [[ $l =~ ^[[:space:]]*differs([[:space:]]|$) ]] || continue
    [[ $l =~ ^differs\ ([A-Za-z0-9_-]+\.ko)$ ]] ||
        { echo "kernel: ${pins##*/} row '$l', want 'differs NAME.ko'" >&2; exit 1; }
    differs[${BASH_REMATCH[1]}]=1
done < "$pins"
for k in "${!differs[@]}"; do
    echo "$k"
done | LC_ALL=C sort > "$o/differs.txt"
n=0
while read -r m; do
    m=${m#kernel/}
    [[ -f $o/stock/modules/${m##*/} && -z ${differs[${m##*/}]:-} ]] || continue
    arm-eabi-strip --strip-debug -o "$o/rebuilt/${m##*/}" "$m"
    n=$((n + 1))
done < modules.order
rm -rf "${o:?}/oot"
while read -r k m t s; do
    [[ $k == rebuilt && -n ${s:-} ]] || continue
    d=$o/oot/${t%.tar.gz}
    mkdir -p "$d"
    tar --no-same-owner -xzf "/icx/$t" -C "$d"
    pd=$a/patches/${t%.tar.gz}
    if [[ -e $pd || -L $pd ]]; then
        [[ -d $pd && ! -L $pd ]] || { echo "kernel: $pd is not a directory" >&2; exit 1; }
        ps=()
        while IFS= read -r -d '' p; do
            [[ $p == *.patch && -f $p && ! -L $p ]] || { echo "kernel: $p is not a regular .patch file" >&2; exit 1; }
            ps+=("$p")
        done < <(find "$pd" -mindepth 1 -maxdepth 1 -print0 | sort -z)
        ((${#ps[@]})) || { echo "kernel: $pd holds no patch" >&2; exit 1; }
        for p in "${ps[@]}"; do
            patch -d "$d" -p1 -F0 -N -t --no-backup-if-mismatch < "$p" ||
                { echo "kernel: ${p##*/} does not apply clean to $t" >&2; exit 1; }
        done
    fi
    echo "kernel: make M=oot/${t%.tar.gz} modules"
    "${MK[@]}" -C "$src" M="$d" modules
    [[ -f $d/$m ]] || { echo "kernel: $t built no $m" >&2; exit 1; }
    arm-eabi-strip --strip-debug -o "$o/rebuilt/$m" "$d/$m"
    n=$((n + 1))
done < "$pins"
d=$o/oot/exfat
mkdir -p "$d"
ps=(/a105/*-exfat-*.patch)
[[ -f ${ps[0]} ]] || { echo "kernel: no exfat patch in build/a105/kernel/patches" >&2; exit 1; }
for p in "${ps[@]}"; do
    [[ -f $p && ! -L $p ]] || { echo "kernel: $p is not a regular exfat patch file" >&2; exit 1; }
    awk '/^diff --git /{keep = $3 ~ /^a\/fs\/exfat\//} keep' "$p" |
        patch -d "$d" -p3 -F0 -N -t --no-backup-if-mismatch ||
        { echo "kernel: ${p##*/} does not apply clean to fs/exfat" >&2; exit 1; }
done
for p in "$a"/exfat/*.patch; do
    patch -d "$d" -p1 -F0 -N -t --no-backup-if-mismatch < "$p" ||
        { echo "kernel: exfat/${p##*/} does not apply clean to fs/exfat" >&2; exit 1; }
done
echo "kernel: make M=oot/exfat modules, fs/exfat of ${#ps[@]} build/a105/kernel/patches"
"${MK[@]}" -C "$src" M="$d" CONFIG_EXFAT_FS=m modules
[[ -f $d/exfat.ko ]] || { echo "kernel: fs/exfat built no exfat.ko" >&2; exit 1; }
arm-eabi-strip --strip-debug -o "$o/modules/exfat.ko" "$d/exfat.ko"
card=$(awk '$1 == "card" {print $2}' "$pins")
d=$o/oot/card
mkdir -p "$d"
cp "$a/card/Makefile" "$a/card/funeos-card.c" "$d/"
uac() {
    local t=$1 d=$o/oot/uac
    mkdir -p "$d"
    cp "$a/droid.h" "$a/uac/Makefile" "$a/uac/funeos-uac.c" "$d/"
    echo "kernel: make M=oot/uac modules"
    "${MK[@]}" -C "$t" M="$d" modules 2>&1 | tee "$o/uac.log"
    ! grep -E 'Section mismatch|warning:' "$o/uac.log" || { echo "kernel: oot/uac warns" >&2; exit 1; }
    [[ -f $d/funeos-uac.ko ]] || { echo "kernel: oot/uac built no funeos-uac.ko" >&2; exit 1; }
    arm-eabi-strip --strip-debug -o "$o/modules/funeos-uac.ko" "$d/funeos-uac.ko"
}
ncm() {
    local t=$1 d=$o/oot/ncm p
    mkdir -p "$d"
    cp "$t/drivers/usb/gadget/"{u_ether.c,u_ether.h,f_ncm.c} "$a/ncm/Makefile" "$a/ncm/droid.c" "$a/droid.h" "$d/"
    for p in "$a"/ncm/*.patch; do
        patch -d "$d" -p1 -F0 -N -t --no-backup-if-mismatch < "$p" ||
            { echo "kernel: ncm/${p##*/} does not apply clean to the gadget sources" >&2; exit 1; }
    done
    echo "kernel: make M=oot/ncm modules"
    "${MK[@]}" -C "$t" M="$d" modules 2>&1 | tee "$o/ncm.log"
    ! grep -E 'Section mismatch|warning:' "$o/ncm.log" || { echo "kernel: oot/ncm warns" >&2; exit 1; }
    [[ -f $d/funeos-ncm.ko ]] || { echo "kernel: oot/ncm built no funeos-ncm.ko" >&2; exit 1; }
    arm-eabi-strip --strip-debug -o "$o/modules/funeos-ncm.ko" "$d/funeos-ncm.ko"
}
swi() {
    local t=$1 d=$o/oot/swi
    mkdir -p "$d"
    cp "$a/swi/Makefile" "$a/swi/funeos-swi.c" "$d/"
    echo "kernel: make M=oot/swi modules"
    "${MK[@]}" -C "$t" M="$d" modules 2>&1 | tee "$o/swi.log"
    ! grep -E 'Section mismatch|warning:' "$o/swi.log" || { echo "kernel: oot/swi warns" >&2; exit 1; }
    [[ -f $d/funeos-swi.ko ]] || { echo "kernel: oot/swi built no funeos-swi.ko" >&2; exit 1; }
    arm-eabi-strip --strip-debug -o "$o/modules/funeos-swi.ko" "$d/funeos-swi.ko"
}
gadget() {
    local t=$1 p
    rm -rf "${o:?}/gadget"
    mkdir "$o/gadget"
    for p in composite epautoconf config android; do
        "${MK[@]}" -C "$t" "drivers/usb/gadget/$p.o"
        cp "$t/drivers/usb/gadget/$p.o" "$o/gadget/"
    done
}
case $card in
    a57)
        echo "kernel: make M=oot/card modules against the NW-A57 tree"
        "${MK[@]}" -C "$src" M="$d" modules
        uac "$src"
        ncm "$src"
        swi "$src"
        gadget "$src"
        ;;
    zx300)
        zs=$o/zsrc
        if [[ $(cat "$zs/.funeos-zx" 2> /dev/null) != "$zx_sha" ]]; then
            echo "kernel: extracting the NW-ZX300 tree"
            rm -rf "${zs:?}"
            mkdir -p "$zs"
            tar --no-same-owner -xzf /zx.tar.gz -C "$zs"
            echo "$zx_sha" > "$zs/.funeos-zx"
        fi
        cp "$o/stock/config" "$zs/.config"
        "${MK[@]}" -C "$zs" olddefconfig > /dev/null
        grep -E '^(# )?CONFIG_' "$o/stock/config" > "$o/zconfig-stock.txt"
        grep -E '^(# )?CONFIG_' "$zs/.config" > "$o/zconfig-zx.txt"
        { grep -v -x -F -f "$o/zconfig-zx.txt" "$o/zconfig-stock.txt" | sed 's/^/lost /' || true; } > "$o/zconfig-delta.txt"
        { grep -v -x -F -f "$o/zconfig-stock.txt" "$o/zconfig-zx.txt" | grep -E '^CONFIG_' | sed 's/^/set /' || true; } >> "$o/zconfig-delta.txt"
        [[ ! -s $o/zconfig-delta.txt ]] ||
            { cat "$o/zconfig-delta.txt"; echo "kernel: the stock config does not stand as it is in the NW-ZX300 tree" >&2; exit 1; }
        echo "kernel: config: the stock config stands in the NW-ZX300 tree, make modules_prepare"
        "${MK[@]}" -C "$zs" -j"$jobs" modules_prepare
        echo "kernel: make M=oot/card modules against the NW-ZX300 tree"
        "${MK[@]}" -C "$zs" M="$d" FUNEOS_CARD_ZX300=y modules
        uac "$zs"
        ncm "$zs"
        swi "$zs"
        gadget "$zs"
        ;;
    *)
        echo "kernel: ${pins##*/} names card '${card:-none}', want a57 or zx300" >&2
        exit 1
        ;;
esac
[[ -f $d/funeos-card.ko ]] || { echo "kernel: oot/card built no funeos-card.ko" >&2; exit 1; }
arm-eabi-strip --strip-debug -o "$o/modules/funeos-card.ko" "$d/funeos-card.ko"
echo "kernel: $(ls "$o/modules" | paste -sd' '), $n shipped modules rebuilt: $(ls "$o/rebuilt" | paste -sd' ')"
echo "kernel: ok"
