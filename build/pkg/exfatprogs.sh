#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

ver=1.3.2
url=https://github.com/exfatprogs/exfatprogs/releases/download/$ver/exfatprogs-$ver.tar.xz
sha=67ddb50543636292df8fde58117eefd54210d6cd7bf1eea5e91d2c4dccbc425e
tar=$cache/exfatprogs-$ver.tar.xz
patch=$repo/build/pkg/exfatprogs-fat-zero.patch
fix=$repo/build/pkg/exfatprogs-fsck-fix.patch
fdp=$repo/build/pkg/exfatprogs-fsck-fd.patch
nmp=$repo/build/pkg/exfatprogs-fsck-nomem.patch
nap=$repo/build/pkg/exfatprogs-fsck-names.patch
onp=$repo/build/pkg/exfatprogs-fsck-one.patch
export SOURCE_DATE_EPOCH=1773100800

if ! pkg_start exfatprogs "$sha" "$(sha256sum < "$patch")" "$(sha256sum < "$fix")" "$(sha256sum < "$fdp")" \
    "$(sha256sum < "$nmp")" "$(sha256sum < "$nap")" "$(sha256sum < "$onp")"; then
    echo "$dst"
    exit 0
fi
pkg_fetch "$url" "$tar" "$sha"
pkg_unpack "$tar"
cd "$src"
patch -p1 -s --no-backup-if-mismatch < "$patch" || { echo "$me: $patch does not apply" >&2; exit 1; }
patch -p1 -s --no-backup-if-mismatch < "$fix" || { echo "$me: $fix does not apply" >&2; exit 1; }
patch -p1 -s --no-backup-if-mismatch < "$fdp" || { echo "$me: $fdp does not apply" >&2; exit 1; }
patch -p1 -s --no-backup-if-mismatch < "$nmp" || { echo "$me: $nmp does not apply" >&2; exit 1; }
patch -p1 -s --no-backup-if-mismatch < "$nap" || { echo "$me: $nap does not apply" >&2; exit 1; }
patch -p1 -s --no-backup-if-mismatch < "$onp" || { echo "$me: $onp does not apply" >&2; exit 1; }
./configure --host="$tc_host" CC="$cc" AR="$bin/$tc_host-ar" RANLIB="$bin/$tc_host-ranlib" CFLAGS="$cflags" \
    LDFLAGS="-static -Wl,--gc-sections" --prefix=/usr > build.log 2>&1 ||
    { tail -n 30 build.log >&2; echo "$me: configure failed, $src/build.log" >&2; exit 1; }
make -j"$jobs" -C lib libexfat.a >> build.log 2>&1 &&
    make -j"$jobs" -C mkfs mkfs.exfat LDFLAGS="-all-static -Wl,--gc-sections" >> build.log 2>&1 &&
    make -j"$jobs" -C fsck fsck.exfat LDFLAGS="-all-static -Wl,--gc-sections" >> build.log 2>&1 ||
    { tail -n 30 build.log >&2; echo "$me: build failed, $src/build.log" >&2; exit 1; }
rm -rf "${dst:?}.part"
mkdir -p "$dst.part/licenses"
cp mkfs/mkfs.exfat fsck/fsck.exfat "$dst.part/"
cp COPYING "$dst.part/licenses/exfatprogs.txt"
cd "$dst.part"
"$bin/$tc_host-strip" mkfs.exfat fsck.exfat
pkg_elf mkfs.exfat fsck.exfat
grep -qx "$ver" <(strings mkfs.exfat) || { echo "$me: no version string $ver in mkfs.exfat" >&2; exit 1; }
grep -qx "$ver" <(strings fsck.exfat) || { echo "$me: no version string $ver in fsck.exfat" >&2; exit 1; }
grep -qx repair-fix <(strings fsck.exfat) || { echo "$me: fsck.exfat has no --repair-fix, $fix not in it" >&2; exit 1; }
grep -qx /proc/self/fd/ <(strings fsck.exfat) || { echo "$me: fsck.exfat has no fd device, $fdp not in it" >&2; exit 1; }
grep -qxF '%s: not enough memory, not checked' <(strings fsck.exfat) ||
    { echo "$me: fsck.exfat has no not enough memory exit, $nmp not in it" >&2; exit 1; }
pkg_done mkfs.exfat fsck.exfat
