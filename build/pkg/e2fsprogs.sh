#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
ver=1.47.1
url=https://mirrors.edge.kernel.org/pub/linux/kernel/people/tytso/e2fsprogs/v$ver/e2fsprogs-$ver.tar.xz
sha=5a33dc047fd47284bca4bb10c13cfe7896377ae3d01cb81a05d406025d99e0d1
tar=$cache/e2fsprogs-$ver.tar.xz
export SOURCE_DATE_EPOCH=1716163200

target=${1:-a64}
case $target in
    a64)
        dst=$cache/e2fsprogs-a105-a64-$ver
        src=$cache/src/e2fsprogs-a105-a64-$ver
        bins=(e2fsck/e2fsck misc/mke2fs) mk=(mke2fs) cv=(ac_cv_func_pwrite=no ac_cv_func_pwrite64=no)
        ;;
    a32)
        dst=$cache/e2fsprogs-a30-a32-$ver
        src=$cache/src/e2fsprogs-a30-a32-$ver
        bins=(e2fsck/e2fsck misc/mke2fs misc/tune2fs) mk=(mke2fs tune2fs) cv=()
        ;;
    host)
        dst=$cache/e2fsprogs-host-$ver
        src=$cache/src/e2fsprogs-host-$ver
        bins=(misc/mke2fs misc/dumpe2fs debugfs/debugfs e2fsck/e2fsck)
        ;;
    *) echo "e2fsprogs.sh: target $target, want a64, a32 or host" >&2; exit 2 ;;
esac
. "$repo/player/objects.sh"
if [[ $target != host ]]; then
    tc_vars "$target"
    bin=$cache/$tc_name/bin
    strip=$bin/$tc_host-strip
    stamp=$( (echo "$sha"; echo "${tc_cpu[*]}"; cat "$0") | sha256sum | cut -c1-16)
else
    strip="strip"
    stamp=$( (echo "$sha"; echo host; cat "$0") | sha256sum | cut -c1-16)
fi
if [[ -x $dst/${bins[0]##*/} && $(cat "$dst/.stamp" 2> /dev/null) == "$stamp" ]]; then
    echo "$dst"
    exit 0
fi
mkdir -p "$cache/src"
if ! { [[ -f $tar ]] && echo "$sha  $tar" | sha256sum -c --status; }; then
    curl -sSfL --retry 4 --retry-all-errors -o "$tar.part" "$url"
    echo "$sha  $tar.part" | sha256sum -c --status || { echo "e2fsprogs.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$tar.part" "$tar"
fi
if [[ $target != host && ! -x $bin/$tc_host-gcc ]]; then
    curl -sSfL -o "$cache/$tc_name.tar.xz.part" "$tc_url"
    echo "$tc_sha  $cache/$tc_name.tar.xz.part" | sha256sum -c --status || { echo "e2fsprogs.sh: sha256 mismatch for $tc_url" >&2; exit 1; }
    mv "$cache/$tc_name.tar.xz.part" "$cache/$tc_name.tar.xz"
    tc_unpack
fi
rm -rf "$src"
mkdir -p "$src"
tar -C "$src" --strip-components=1 -xJf "$tar"
cd "$src"
if [[ $target != host ]]; then
    ./configure --host="$tc_host" CC="$bin/$tc_host-gcc" AR="$bin/$tc_host-ar" RANLIB="$bin/$tc_host-ranlib" \
        STRIP="$bin/$tc_host-strip" CFLAGS="-O2 ${tc_cpu[*]} -ffile-prefix-map=$src=." LDFLAGS=-static \
        CPPFLAGS=-D_LARGEFILE64_SOURCE ac_cv_func_lseek64=yes "${cv[@]}" \
        --disable-nls --disable-elf-shlibs --disable-bsd-shlibs --disable-fuse2fs --disable-uuidd --disable-fsck \
        --disable-e2initrd-helper --disable-tdb --disable-debugfs --disable-imager --disable-resizer \
        --disable-defrag --without-libarchive --without-pthread > build.log 2>&1 ||
        { tail -n 30 build.log >&2; echo "e2fsprogs.sh: configure failed, $src/build.log" >&2; exit 1; }
    make -j"$jobs" libs >> build.log 2>&1 && make -j"$jobs" -C e2fsck e2fsck >> build.log 2>&1 &&
        make -j"$jobs" -C misc "${mk[@]}" >> build.log 2>&1 ||
        { tail -n 30 build.log >&2; echo "e2fsprogs.sh: build failed, $src/build.log" >&2; exit 1; }
else
    ./configure CFLAGS="-O2 -ffile-prefix-map=$src=." \
        --disable-nls --disable-elf-shlibs --disable-bsd-shlibs --disable-fuse2fs --disable-uuidd --disable-fsck \
        --disable-e2initrd-helper --disable-tdb --disable-imager --disable-resizer \
        --disable-defrag --without-libarchive --without-pthread > build.log 2>&1 ||
        { tail -n 30 build.log >&2; echo "e2fsprogs.sh: configure failed, $src/build.log" >&2; exit 1; }
    make -j"$jobs" libs >> build.log 2>&1 && make -j"$jobs" -C misc mke2fs dumpe2fs >> build.log 2>&1 &&
        make -j"$jobs" -C debugfs debugfs >> build.log 2>&1 && make -j"$jobs" -C e2fsck e2fsck >> build.log 2>&1 ||
        { tail -n 30 build.log >&2; echo "e2fsprogs.sh: build failed, $src/build.log" >&2; exit 1; }
fi
rm -rf "$dst.part"
mkdir -p "$dst.part"
cp "${bins[@]}" NOTICE "$dst.part/"
(cd "$dst.part" && "$strip" "${bins[@]##*/}")
echo "$stamp" > "$dst.part/.stamp"
rm -rf "$dst"
mv "$dst.part" "$dst"
echo "e2fsprogs.sh: $dst $(for f in "${bins[@]##*/}"; do echo "$f $(wc -c < "$dst/$f")"; done | paste -sd' ') bytes" >&2
echo "$dst"
