set -eu
: "${KDIR:?KDIR is the dir holding stk/ramdisk}"
: "${BUSYBOX:?BUSYBOX is the static busybox with blkid, tar, gzip, reboot}"
: "${ADBD:?ADBD is the project adbd for aarch64}"
: "${RB:?RB is the reboot helper}"
: "${FLASH:?FLASH is the funeos-m500-flash binary}"
: "${SLOT:?SLOT is the funeos-m500slot binary}"
: "${MODDIR:?MODDIR holds the .ko files named in modules.list}"
: "${OUT:?OUT is the image output dir}"
: "${EXTRA:?EXTRA is the recovery list build/m500/recovery/extra.sh writes}"
HERE=$(cd "$(dirname "$0")" && pwd)
T=${TMPDIR:-/tmp}/m500rel
rm -rf "${T:?}"
mkdir -p $T $OUT
bash --posix -n $HERE/rel.sh || exit 1
echo syntax-ok
MARK=$(sed -n 's/^MARK=//p' $HERE/rel.sh)
[ -n "$MARK" ] && grep -qF "kFormatMark[] = \"$MARK\"" $HERE/../../../installer/core/m500.cpp ||
    { echo "rel.sh MARK and the installer's kFormatMark differ" >&2; exit 1; }
set --
while read -r M A; do
    [ -n "$M" ] || continue
    set -- "$@" "755:m500w/mods/$M=$MODDIR/$M"
done < $HERE/modules.list
while read -r L; do
    [ -n "$L" ] || continue
    set -- "$@" "$L"
done < "$EXTRA"
lz4 -dc $KDIR/stk/ramdisk > $T/stock.cpio
python3 -I $HERE/mkcpio6.py $T/stock.cpio $T/rel.cpio $HERE/rel.sh \
    755:m500w/busybox=$BUSYBOX 755:m500w/adbd=$ADBD 755:m500w/rb=$RB \
    755:usr/libexec/funeos-m500-flash=$FLASH 755:usr/libexec/funeos-m500slot=$SLOT \
    644:m500w/modules.list=$HERE/modules.list 644:m500w/mounts.list=$HERE/mounts.list "$@" | tail -n 40
lz4 -l -9 -c $T/rel.cpio > $T/rel.cpio.lz4
mkbootimg --header_version 4 --ramdisk $T/rel.cpio.lz4 --os_version 13.0.0 --os_patch_level 2024-12 -o $OUT/init_boot_m500rel.img
ls -la $OUT/init_boot_m500rel.img
[ "$(stat -c %s $OUT/init_boot_m500rel.img)" -le 8388608 ] || { echo "init_boot over 8 MiB" >&2; exit 1; }
md5sum $OUT/init_boot_m500rel.img | cut -c1-32
unpack_bootimg --boot_img $OUT/init_boot_m500rel.img --out $T/ub > /dev/null
lz4 -dc $T/ub/ramdisk | cpio -i --to-stdout init 2> /dev/null | cmp -s - $HERE/rel.sh ||
    { echo "the image's init is not rel.sh" >&2; exit 1; }
echo init-is-rel
[ "$(lz4 -dc $T/ub/ramdisk | cpio -t 2> /dev/null | grep -cx usr/libexec/funeos-m500-rec)" = 1 ] ||
    { echo "no usr/libexec/funeos-m500-rec in the image" >&2; exit 1; }
