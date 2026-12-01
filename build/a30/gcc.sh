#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

(($# == 3)) || { echo "usage: gcc.sh BINUTILS_DIR SYSROOT COPY_DIR|-" >&2; exit 2; }
bu=$1 sysroot=$2 keep=$3
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
. "$repo/player/jobs.sh"
epoch=1703156807
tools=(as ld ld.bfd ar nm ranlib strip objcopy objdump readelf)
name=$(awk '$1 == "name" {print $2}' "$here/gcc.txt")
target=$(awk '$1 == "target" {print $2}' "$here/gcc.txt")
version=$(awk '$1 == "version" {print $2}' "$here/gcc.txt")
mapfile -t srcs < <(awk '$1 == "src" {print $2, $3, $4}' "$here/gcc.txt")
prefix=/opt/$name
out=$cache/$name.tar.xz

say() { echo "gcc.sh: $*" >&2; }

fail() {
    tail -n 60 "$w/$1" >&2
    cp "$w/$1" "$cache/$name.$1" && say "$cache/$name.$1 holds the whole log"
    say "$2"
    exit 1
}
[[ -n $name && -n $target && -n $version && ${#srcs[@]} == 4 ]] ||
    { say "$here/gcc.txt wants a name, target and version line and 4 src lines"; exit 2; }
[[ $keep == - || $keep == /* ]] || { say "COPY_DIR $keep, want an absolute dir or -"; exit 2; }
for t in "${tools[@]}"; do
    [[ -x $bu/$t ]] || { say "no $bu/$t"; exit 2; }
done
[[ -f $sysroot/usr/lib/$target/crt1.o && -f $sysroot/usr/include/$target/gnu/stubs.h ]] ||
    { say "$sysroot is not a $target sysroot"; exit 2; }

src=$cache/src/a32g-gcc
mkdir -p "$src"
for s in "${srcs[@]}"; do
    read -r f url sha <<< "$s"
    if ! echo "$sha  $src/$f" | sha256sum -c --status 2> /dev/null; then
        curl -sSfL --retry 4 --retry-all-errors --connect-timeout 30 --max-time 1800 -o "$src/$f.part.$$" "$url" ||
            { rm -f "$src/$f.part.$$"; say "download failed for $url"; exit 1; }
        echo "$sha  $src/$f.part.$$" | sha256sum -c --status ||
            { rm -f "$src/$f.part.$$"; say "sha256 mismatch for $url"; exit 1; }
        mv "$src/$f.part.$$" "$src/$f"
    fi
done

w=$(mktemp -d "${TMPDIR:-/tmp}/a32g-gcc.XXXXXX")
trap 'rm -rf "${w:?}"' EXIT
for s in "${srcs[@]}"; do
    read -r f _ <<< "$s"
    tar -C "$w" -xJf "$src/$f"
    p=${f%.tar.xz}
    [[ $p == gcc-* ]] || mv "$w/$p" "$w/gcc-$version/${p%%-*}"
done
mkdir "$w/build"
flags="-O2 -g0 -ffile-prefix-map=$w=/gcc"
export SOURCE_DATE_EPOCH=$epoch
(
    cd "$w/build"
    CXX="g++ -std=gnu++17" CFLAGS="$flags -std=gnu17" CXXFLAGS=$flags CFLAGS_FOR_TARGET=$flags \
        CXXFLAGS_FOR_TARGET=$flags \
        "../gcc-$version/configure" \
        --build=x86_64-pc-linux-gnu --host=x86_64-pc-linux-gnu --target="$target" --prefix="$prefix" \
        --with-sysroot --with-build-sysroot="$sysroot" --enable-multiarch --with-build-time-tools="$bu" \
        --enable-static --enable-shared --enable-__cxa_atexit --with-gnu-ld --with-gnu-as --disable-libssp \
        --disable-multilib --enable-plugins --enable-lto --without-zstd --disable-decimal-float --disable-libquadmath \
        --disable-libquadmath-support --enable-tls --enable-threads --without-isl --without-cloog \
        --with-abi=aapcs-linux --with-cpu=cortex-a9 --with-fpu=vfpv3-d16 --with-float=hard --with-mode=arm \
        --enable-languages=c,c++ --enable-libgomp --disable-libsanitizer --disable-nls \
        --with-pkgversion="funeos a32g glibc 2.23" > "$w/configure.log" 2>&1 || fail configure.log "configure failed"
    make -j"$jobs" > "$w/make.log" 2>&1 || fail make.log "make failed"
    make install-strip DESTDIR="$w/root" > "$w/install.log" 2>&1 || fail install.log "install failed"
)
r=$w/root$prefix
mkdir -p "$r/$target/bin"
for t in "${tools[@]}"; do
    cp "$bu/$t" "$r/$target/bin/$t"
    cp "$bu/$t" "$r/bin/$target-$t"
done
v=$("$r/bin/$target-gcc" -dumpversion)
[[ $v == "$version" ]] || { say "built gcc says $v, want $version"; exit 1; }
mv "$r" "$w/$name"
tar -C "$w" --sort=name --owner=0 --group=0 --numeric-owner --mtime=@$epoch -cf - "$name" | xz -T1 -6 > "$out.part.$$"
sum=$(sha256sum < "$out.part.$$" | cut -c1-64)
mv "$out.part.$$" "$out"
if [[ $keep != - ]]; then
    mkdir -p "$keep"
    cp "$out" "$keep/${out##*/}.part.$$"
    echo "$sum  $keep/${out##*/}.part.$$" | sha256sum -c --status || { say "copy to $keep differs"; exit 1; }
    mv "$keep/${out##*/}.part.$$" "$keep/${out##*/}"
    echo "$sum  ${out##*/}" > "$keep/${out##*/}.sha256"
fi
echo "gcc.sh: $out sha256 $sum, $(stat -c %s "$out") bytes"
echo "gcc.sh: a rebuild does not reproduce the tarball byte equal; the one tc_vars pins is the artifact"
