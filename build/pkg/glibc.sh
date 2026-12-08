#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

src_url=https://launchpad.net/ubuntu/+archive/primary/+files
srcs=(
    glibc_2.23.orig.tar.xz:bf6c528eeebefcacc295270068b79330c1fb2b22458ff66285b4175d23442c96
    glibc_2.23-0ubuntu11.3.debian.tar.xz:3e7cf8a22ae34f2ed85360e761757fd7153f47a676c16b1593831d8cc0cfa155
)
orig=$cache/${srcs[0]%%:*}
ma=arm-linux-gnueabihf
libs=(lib/ld-linux-armhf.so.3 lib/$ma/libc.so.6 lib/$ma/libdl.so.2 lib/$ma/libpthread.so.0 lib/$ma/libm.so.6
    lib/$ma/librt.so.1)
# TODO: libgcc_s.so.1 for wmt_loader and the WMT launcher joins here from Ubuntu's libgcc1 if its versions cover theirs

[[ $arch == a32 ]] || { echo "$me: FUNEOS_PKG_ARCH $arch, want a32" >&2; exit 2; }
for e in "${srcs[@]}"; do
    pkg_fetch "$src_url/${e%%:*}" "$cache/${e%%:*}" "${e#*:}"
done
[[ ${1:-} != source ]] || exit 0
arch=a32g sysroot_unpack
if ! pkg_start glibc "${sysroot##*/}"; then
    echo "$dst"
    exit 0
fi
rm -rf "${dst:?}.part"
mkdir -p "$dst.part/lib/$ma" "$dst.part/licenses"
files=()
for p in "${libs[@]}"; do
    t=$(readlink "$sysroot/$p") && [[ $t != /* && -f $sysroot/${p%/*}/$t && ! -L $sysroot/${p%/*}/$t ]] ||
        { echo "$me: $sysroot/$p is not a relative link to a file" >&2; exit 1; }
    cp "$sysroot/${p%/*}/$t" "$dst.part/${p%/*}/$t"
    ln -s "$t" "$dst.part/$p"
    files+=("${p%/*}/$t")
done
{ cat "$sysroot/usr/share/doc/libc6/copyright"; tar -xJOf "$orig" glibc-2.23/COPYING.LIB; } > "$dst.part/licenses/glibc.txt"
grep -qF 'Version 2.1, February 1999' "$dst.part/licenses/glibc.txt" ||
    { echo "$me: no LGPL 2.1 text in glibc-2.23/COPYING.LIB of $orig" >&2; exit 1; }
pkg_done "${files[@]}"
