export LC_ALL=C
pkg_lib=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/pkg.sh
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
me=${0##*/}
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
arch=${FUNEOS_PKG_ARCH:-mips}
case $arch in
    mips) pkgout=${FUNEOS_PKG_OUT:-$repo/build/pkg/out} ;;
    a64) pkgout=${FUNEOS_PKG_OUT:-$repo/build/pkg/out-a64} ;;
    a32) pkgout=${FUNEOS_PKG_OUT:-$repo/build/pkg/out-a32} ;;
    *) echo "$me: FUNEOS_PKG_ARCH $arch, want mips, a64 or a32" >&2; exit 2 ;;
esac
. "$repo/player/objects.sh"
tc_vars "$arch"
bin=$cache/$tc_name/bin
cc=$bin/$tc_host-gcc
cflags="-O2 ${tc_cpu[*]} -ffunction-sections -fdata-sections -ffile-prefix-map=$pkgout=. -ffile-prefix-map=$cache=cache"

pkg_fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    mkdir -p "$(dirname "$dst")"
    curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url" || { echo "$me: download failed for $url" >&2; exit 1; }
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "$me: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

pkg_start() {
    pkg_name=$1
    dst=$pkgout/$1
    src=$pkgout/src/$1
    shift
    stamp=$( (printf '%s\n' "$@"; echo "$tc_sha ${tc_cpu[*]}"; cat "$0" "$pkg_lib") | sha256sum | cut -c1-16)
    [[ $(cat "$dst/.stamp" 2> /dev/null) == "$stamp" ]] && return 1
    mkdir -p "$pkgout/src"
    exec 9> "$dst.lock"
    flock 9
    [[ $(cat "$dst/.stamp" 2> /dev/null) == "$stamp" ]] && return 1
    pkg_fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    tc_unpack
    return 0
}

pkg_unpack() {
    rm -rf "${src:?}"
    mkdir -p "$src"
    tar -C "$src" --strip-components=1 -xf "$1"
}

pkg_elf() {
    local f h
    for f; do
        h=$("$bin/$tc_host-readelf" -h "$f")
        if [[ $arch == a64 ]]; then
            grep -q 'Machine: *AArch64' <<<"$h" || { echo "$me: $f is not an AArch64 ELF" >&2; exit 1; }
        elif [[ $arch == a32 ]]; then
            grep -q 'Class: *ELF32' <<<"$h" && grep -q 'Machine: *ARM' <<<"$h" ||
                { echo "$me: $f is not an ELF32 ARM" >&2; exit 1; }
            h=$("$bin/$tc_host-readelf" -A "$f")
            grep -q 'Tag_ABI_VFP_args: VFP registers' <<<"$h" || { echo "$me: $f is not hard float" >&2; exit 1; }
        else
            grep -q 'Machine: *MIPS R3000' <<<"$h" && grep -q 'Flags:.*, o32' <<<"$h" && ! grep -q nan2008 <<<"$h" ||
                { echo "$me: $f is not an o32 legacy NaN MIPS ELF" >&2; exit 1; }
            h=$("$bin/$tc_host-readelf" -A "$f")
            grep -q 'FP ABI: *Hard float' <<<"$h" || { echo "$me: $f is not hard float" >&2; exit 1; }
        fi
        h=$("$bin/$tc_host-readelf" -lW "$f")
        ! grep -qE '^ *(INTERP|DYNAMIC) ' <<<"$h" || { echo "$me: $f is not static" >&2; exit 1; }
        [[ ! -u $f && ! -g $f ]] || { echo "$me: $f is setuid or setgid" >&2; exit 1; }
    done
    repro_check "$pkgout" "$cache" "$repo" -- "$@"
}

pkg_done() {
    local f
    echo "$stamp" > "$dst.part/.stamp"
    rm -rf "${dst:?}"
    mv "$dst.part" "$dst"
    for f in "$@"; do
        echo "$me: $dst/$f $(wc -c < "$dst/$f") bytes $(md5sum < "$dst/$f" | cut -c1-32)" >&2
    done
    echo "$dst"
}
