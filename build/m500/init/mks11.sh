set -eu
: "${KDIR:?KDIR is the dir holding stk/ramdisk and rd8/bin}"
: "${GT9XX:?GT9XX is the gt9xx.ko from vendor_dlkm}"
: "${OUT:?OUT is the image output dir}"
HERE=$(cd "$(dirname "$0")" && pwd)
T=${TMPDIR:-/tmp}/m500s11
rm -rf "${T:?}"
mkdir -p $T $OUT
bash --posix -n $HERE/w11.sh && echo syntax-ok
lz4 -dc $KDIR/stk/ramdisk > $T/stock.cpio
python3 -I $HERE/mkcpio5.py $T/stock.cpio $T/w11.cpio $HERE/w11.sh busybox=$KDIR/rd8/bin/busybox adbd=$KDIR/rd8/bin/adbd rb=$KDIR/rd8/bin/rb gt9xx.ko=$GT9XX drmfill=$KDIR/tools/drmfill | tail -6
lz4 -l -9 -c $T/w11.cpio > $T/w11.cpio.lz4
mkbootimg --header_version 4 --ramdisk $T/w11.cpio.lz4 --os_version 13.0.0 --os_patch_level 2024-12 -o $OUT/init_boot_m500s11.img
ls -la $OUT/init_boot_m500s11.img
md5sum $OUT/init_boot_m500s11.img | cut -c1-32
unpack_bootimg --boot_img $OUT/init_boot_m500s11.img --out $T/ub >/dev/null
lz4 -dc $T/ub/ramdisk | cpio -i --to-stdout init 2>/dev/null | cmp - $HERE/w11.sh && echo init-is-w11
