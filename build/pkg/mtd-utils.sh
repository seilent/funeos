#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

ver=2.3.1
url=https://infraroot.at/pub/mtd/mtd-utils-$ver.tar.bz2
sha=03d9dc58ad10ea3549d9528f6b17a44d8944e18e96c0f31474f9f977078b83dc
tar=$cache/mtd-utils-$ver.tar.bz2
tools=(flash_erase nandwrite nanddump ubiattach ubimkvol ubidetach)
export SOURCE_DATE_EPOCH=1776038400

if ! pkg_start mtd-utils "$sha"; then
    echo "$dst"
    exit 0
fi
pkg_fetch "$url" "$tar" "$sha"
pkg_unpack "$tar"
cd "$src"
./configure --host="$tc_host" CC="$cc" AR="$bin/$tc_host-ar" RANLIB="$bin/$tc_host-ranlib" CFLAGS="$cflags" \
    LDFLAGS="-static -Wl,--gc-sections" --prefix=/usr --without-jffs --without-ubifs --without-lsmtd --without-tests \
    --without-zlib --without-xattr --without-lzo --without-zstd --without-selinux --without-crypto > build.log 2>&1 ||
    { tail -n 30 build.log >&2; echo "$me: configure failed, $src/build.log" >&2; exit 1; }
make -j"$jobs" "${tools[@]}" >> build.log 2>&1 || { tail -n 30 build.log >&2; echo "$me: build failed, $src/build.log" >&2; exit 1; }
rm -rf "${dst:?}.part"
mkdir -p "$dst.part/licenses"
cp "${tools[@]}" "$dst.part/"
cp COPYING "$dst.part/licenses/mtd-utils.txt"
cd "$dst.part"
"$bin/$tc_host-strip" "${tools[@]}"
pkg_elf "${tools[@]}"
for t in "${tools[@]}"; do
    grep -qx "$ver" <(strings "$t") || { echo "$me: no version string $ver in $t" >&2; exit 1; }
done
pkg_done "${tools[@]}"
