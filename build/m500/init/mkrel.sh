set -eu
: "${BUSYBOX:?BUSYBOX is the busybox build/pkg/busybox.sh a64 writes}"
: "${FLASH:?FLASH is the funeos-m500-flash binary}"
: "${SLOT:?SLOT is the funeos-m500slot binary}"
: "${MODDIR:?MODDIR holds the .ko files named in modules.list, audio.list and gpu.list}"
: "${OUT:?OUT is the image output dir}"
: "${BOOTIMG:?BOOTIMG is the boot.img of the kernel stage}"
: "${SYMVERS:?SYMVERS is the vmlinux.symvers of the same stage}"
: "${EXTRA:?EXTRA is the recovery list build/m500/recovery/extra.sh writes}"
HERE=$(cd "$(dirname "$0")" && pwd)
T=${TMPDIR:-/tmp}/m500rel
rm -rf "${T:?}"
mkdir -p $T $OUT
bash --posix -n $HERE/rel.sh && bash --posix -n $HERE/nodes.sh &&
    bash --posix -n $HERE/../recovery/storage.sh || exit 1
echo syntax-ok
MARK=$(sed -n 's/^MARK=//p' $HERE/rel.sh)
[ -n "$MARK" ] && grep -qF "kFormatMark[] = \"$MARK\"" $HERE/../../../installer/core/m500.cpp ||
    { echo "rel.sh MARK and the installer's kFormatMark differ" >&2; exit 1; }
grep -qxF "fmark=$MARK" $HERE/../recovery/storage.sh ||
    { echo "rel.sh MARK and the recovery's fmark differ" >&2; exit 1; }
UD=$(sed -n 's/^UD=//p' $HERE/rel.sh)
while read -r K F C; do
    grep -qE "[$]UD/funeos/${F//./[.]}( |\$)" $HERE/rel.sh &&
        grep -qF "$K = \"$UD/funeos/$F\"" $HERE/../../../installer/core/$C ||
        { echo "rel.sh and the installer's $K name different files" >&2; exit 1; }
done << EOF
kM500Window install-window unit.h
kM500HibySlot hiby.slot m500.cpp
EOF
PINS=$HERE/mods.sha256
N=0
set --
for L in modules.list audio.list gpu.list; do
    while read -r M A; do
        [ -n "$M" ] || continue
        [ "$(cut -c67- $PINS | grep -c -x -F "$M")" = 1 ] || { echo "$M has no single pin in mods.sha256" >&2; exit 1; }
        N=$((N + 1))
        set -- "$@" "755:m500w/mods/$M=$MODDIR/$M"
    done < $HERE/$L
done
[ "$(grep -c . $PINS)" = "$N" ] || { echo "mods.sha256 pins a module no list names" >&2; exit 1; }
(cd "$MODDIR" && sha256sum --quiet -c "$PINS") || { echo "a module in $MODDIR differs from mods.sha256" >&2; exit 1; }
echo "modules pinned: $N"
while read -r L; do
    [ -n "$L" ] || continue
    set -- "$@" "$L"
done < "$EXTRA"
REPO=$(cd "$HERE/../../.." && pwd)
FUNEOS_ADBD_OUT=$(realpath -m "${FUNEOS_ADBD_OUT:-$REPO/build/pkg/adbd/out}")
export FUNEOS_ADBD_OUT
(cd "$REPO" && "$REPO/build/pkg/adbd/build.sh" a64) || exit 1
ADBD=$FUNEOS_ADBD_OUT/a64/adbd
"$HERE/../../lib/adbdcheck.sh" "$ADBD" a64
python3 -I $HERE/ksums.py "$BOOTIMG" "$SYMVERS" $T/ksums || exit 1
python3 -I $HERE/mkcpio6.py $T/rel.cpio $HERE/rel.sh \
    755:m500w/busybox=$BUSYBOX 755:m500w/adbd=$ADBD 755:m500w/rb=$HERE/rb.sh \
    644:m500w/nodes.sh=$HERE/nodes.sh 644:etc/mdev.conf=$HERE/mdev.conf \
    755:usr/libexec/funeos-m500-flash=$FLASH 755:usr/libexec/funeos-m500slot=$SLOT \
    644:m500w/modules.list=$HERE/modules.list 644:m500w/audio.list=$HERE/audio.list \
    644:m500w/ksums=$T/ksums 644:m500w/gpu.list=$HERE/gpu.list 644:m500w/mounts.list=$HERE/mounts.list "$@" | tail -n 40
lz4 -l -9 -c $T/rel.cpio > $T/rel.cpio.lz4
mkbootimg --header_version 4 --ramdisk $T/rel.cpio.lz4 --os_version 13.0.0 --os_patch_level 2024-12 -o $OUT/init_boot_m500rel.img
ls -la $OUT/init_boot_m500rel.img
[ "$(stat -c %s $OUT/init_boot_m500rel.img)" -le 8388608 ] || { echo "init_boot over 8 MiB" >&2; exit 1; }
md5sum $OUT/init_boot_m500rel.img | cut -c1-32
unpack_bootimg --boot_img $OUT/init_boot_m500rel.img --out $T/ub > /dev/null
lz4 -dc $T/ub/ramdisk | cpio -i --to-stdout init 2> /dev/null | cmp -s - $HERE/rel.sh ||
    { echo "the image's init is not rel.sh" >&2; exit 1; }
echo init-is-rel
[ "$(lz4 -dc $T/ub/ramdisk | cpio -t 2> /dev/null | grep -cx usr/libexec/funeos-rec)" = 1 ] ||
    { echo "no usr/libexec/funeos-rec in the image" >&2; exit 1; }
