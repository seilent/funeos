#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

ver=3.12.0
url=https://github.com/thom311/libnl/releases/download/libnl${ver//./_}/libnl-$ver.tar.gz
sha=fc51ca7196f1a3f5fdf6ffd3864b50f4f9c02333be28be4eeca057e103c0dd18
tar=$cache/libnl-$ver.tar.gz
export SOURCE_DATE_EPOCH=1764806400

if ! pkg_start libnl "$sha"; then
    echo "$dst"
    exit 0
fi
pkg_fetch "$url" "$tar" "$sha"
pkg_unpack "$tar"
cd "$src"
./configure --host="$tc_host" CC="$cc" AR="$bin/$tc_host-ar" AR_FLAGS=crD RANLIB="$bin/$tc_host-ranlib -D" CFLAGS="$cflags" \
    --prefix=/usr --disable-shared --enable-static --enable-cli=no --disable-debug > build.log 2>&1 ||
    { tail -n 30 build.log >&2; echo "$me: configure failed, $src/build.log" >&2; exit 1; }
make -j"$jobs" lib/libnl-3.la lib/libnl-genl-3.la >> build.log 2>&1 ||
    { tail -n 30 build.log >&2; echo "$me: build failed, $src/build.log" >&2; exit 1; }
rm -rf "${dst:?}.part"
mkdir -p "$dst.part/lib" "$dst.part/include/netlink" "$dst.part/licenses"
cp lib/.libs/libnl-3.a lib/.libs/libnl-genl-3.a "$dst.part/lib/"
cp -r include/netlink/. "$dst.part/include/netlink/"
find "$dst.part/include" -type f ! -name '*.h' -delete
cp COPYING "$dst.part/licenses/libnl.txt"
pkg_done lib/libnl-3.a lib/libnl-genl-3.a
