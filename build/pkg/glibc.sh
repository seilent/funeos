#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

src_url=https://launchpad.net/ubuntu/+archive/primary/+files
gcc_url=https://ports.ubuntu.com/ubuntu-ports/pool/main/g/gccgo-6
srcs=(
    glibc_2.23.orig.tar.xz:bf6c528eeebefcacc295270068b79330c1fb2b22458ff66285b4175d23442c96
    glibc_2.23-0ubuntu11.3.debian.tar.xz:3e7cf8a22ae34f2ed85360e761757fd7153f47a676c16b1593831d8cc0cfa155
)
gccs=(
    gccgo-6_6.0.1.orig.tar.gz:daff7478ce52d00572683547c810bf50652a9057c33e3ce703c9f0baae28f4c3
    gccgo-6_6.0.1-0ubuntu1.diff.gz:839eea6c2d23670f09b642864ff61e3097b47391cb508a5997538750ff8678f6
    gccgo-6_6.0.1-0ubuntu1.dsc:4c02817baac83492323ebe7800d44de609eca147518682307a3bad2bd5134129
)
orig=$cache/${srcs[0]%%:*}
gorig=$cache/${gccs[0]%%:*}
ma=arm-linux-gnueabihf
libs=(lib/ld-linux-armhf.so.3 lib/$ma/libc.so.6 lib/$ma/libdl.so.2 lib/$ma/libpthread.so.0 lib/$ma/libm.so.6
    lib/$ma/librt.so.1)
gcc_s=lib/$ma/libgcc_s.so.1
gcc_s_sha=56a467167f25a2fccf6655ed9b0757cd76c3731648882c131a7b8b50a85560a7

[[ $arch == a32 ]] || { echo "$me: FUNEOS_PKG_ARCH $arch, want a32" >&2; exit 2; }
for e in "${srcs[@]}"; do
    pkg_fetch "$src_url/${e%%:*}" "$cache/${e%%:*}" "${e#*:}"
done
for e in "${gccs[@]}"; do
    pkg_fetch "$gcc_url/${e%%:*}" "$cache/${e%%:*}" "${e#*:}"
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
[[ -f $sysroot/$gcc_s && ! -L $sysroot/$gcc_s && $(sha256sum < "$sysroot/$gcc_s" | cut -c1-64) == "$gcc_s_sha" ]] ||
    { echo "$me: $sysroot/$gcc_s is not the libgcc1 file of sha256 $gcc_s_sha" >&2; exit 1; }
cp "$sysroot/$gcc_s" "$dst.part/$gcc_s"
files+=("$gcc_s")
{ cat "$sysroot/usr/share/doc/libc6/copyright"; tar -xJOf "$orig" glibc-2.23/COPYING.LIB; } > "$dst.part/licenses/glibc.txt"
grep -qF 'Version 2.1, February 1999' "$dst.part/licenses/glibc.txt" ||
    { echo "$me: no LGPL 2.1 text in glibc-2.23/COPYING.LIB of $orig" >&2; exit 1; }
tar -tzf "$gorig" > "$dst.part/gcc.list"
if grep -qxE '[^/]+/COPYING\.RUNTIME' "$dst.part/gcc.list"; then
    tar -xzOf "$gorig" --no-wildcards-match-slash --wildcards '*/COPYING3' '*/COPYING.RUNTIME' \
        > "$dst.part/licenses/libgcc.txt"
else
    inner=$(grep -xE '[^/]+/gcc[^/]*\.tar\.xz' "$dst.part/gcc.list" || true)
    [[ -n $inner && $inner != *$'\n'* ]] ||
        { echo "$me: $gorig holds no top COPYING.RUNTIME and no one gcc*.tar.xz beside it" >&2; exit 1; }
    tar -xzOf "$gorig" "$inner" | tar -xJO --no-wildcards-match-slash --wildcards '*/COPYING3' '*/COPYING.RUNTIME' \
        > "$dst.part/licenses/libgcc.txt"
fi
rm -f "$dst.part/gcc.list"
grep -qF 'Version 3, 29 June 2007' "$dst.part/licenses/libgcc.txt" &&
    grep -qF 'GCC RUNTIME LIBRARY EXCEPTION' "$dst.part/licenses/libgcc.txt" ||
    { echo "$me: no GPL 3 and GCC runtime library exception texts in $gorig" >&2; exit 1; }
pkg_done "${files[@]}"
