#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_PLAYER_OUT:-$here/out}
what=${1:-all}

tc_name=mips32el--musl--stable-2026.08-1
tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/${tc_name}.tar.xz
tc_sha=e8517d51ba86699d5efaac62fc50fd9267dbdbc8b2cd3eb5b658db3582286778
stb_url=https://raw.githubusercontent.com/nothings/stb/6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760/stb_truetype.h
stb_sha=ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab
font_url=https://github.com/microsoft/Selawik/releases/download/1.01/Selawik_Release.zip
font_sha=3f62c51e05e3b5a1e6241cf92a371f0be2ea1183aa87b30718bbd40832a8d423

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    curl -sSfL -o "$dst.part" "$url"
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

deps() {
    mkdir -p "$cache/inc"
    fetch "$stb_url" "$cache/inc/stb_truetype.h" "$stb_sha"
    fetch "$font_url" "$cache/Selawik_Release.zip" "$font_sha"
    mkdir -p "$out/fonts"
    unzip -o -q -j "$cache/Selawik_Release.zip" selawkl.ttf selawk.ttf selawkb.ttf -d "$out/fonts"
}

toolchain() {
    fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    if [[ ! -d $cache/$tc_name ]]; then
        rm -rf "$cache/$tc_name.part"
        mkdir "$cache/$tc_name.part"
        tar -C "$cache/$tc_name.part" -xJf "$cache/$tc_name.tar.xz"
        mv "$cache/$tc_name.part/$tc_name" "$cache/$tc_name"
        rmdir "$cache/$tc_name.part"
    fi
}

lib=(core/curves.cpp core/input.cpp core/markers.cpp core/scroll.cpp gfx/canvas.cpp gfx/font.cpp gfx/png.cpp gfx/present.cpp
    gfx/warp.cpp lib/index.cpp lib/library.cpp lib/persist.cpp lib/scan.cpp lib/section.cpp lib/tags.cpp lib/util.cpp ui/app.cpp)
tests=(tests/test.cpp tests/lib_test.cpp)
flags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$cache/inc")

compile() {
    local cxx=$1 dir=$2
    shift 2
    mkdir -p "$dir/obj"
    local objs=()
    for s in "${lib[@]}" gfx/stb.cpp app/main.cpp "${tests[@]}"; do
        local o=$dir/obj/${s//\//_}.o
        local extra=()
        [[ $s == gfx/stb.cpp ]] && extra=(-w)
        "$cxx" "${flags[@]}" "$@" "${extra[@]}" -c "$here/$s" -o "$o"
        objs+=("$o")
    done
    local n=${#objs[@]} t=${#tests[@]}
    "$cxx" "$@" -o "$dir/funeos" "${objs[@]:0:n-t}" -lpthread
    "$cxx" "$@" -o "$dir/funeos-test" "${objs[@]:0:n-t-1}" "${objs[@]:n-t}" -lpthread
}

build_host() {
    compile g++ "$out/host"
    echo "build.sh: $out/host/funeos"
}

build_mips() {
    toolchain
    local bin=$cache/$tc_name/bin
    compile "$bin/mipsel-linux-g++" "$out/mips" -march=mips32r2 -static
    "$bin/mipsel-linux-strip" "$out/mips/funeos" "$out/mips/funeos-test"
    echo "build.sh: $out/mips/funeos $(stat -c %s "$out/mips/funeos") bytes"
}

fall=${FUNEOS_FALLBACK_DIR:-$repo/work/stock/rootfs/usr/resource/fonts}

fixtures() {
    local stamp
    stamp=$(sha256sum "$here/tests/fixtures.sh" | cut -c1-16)
    if [[ ! -f $out/fixtures/.stamp || $(cat "$out/fixtures/.stamp") != "$stamp" ]]; then
        "$here/tests/fixtures.sh" "$out/fixtures"
        echo "$stamp" > "$out/fixtures/.stamp"
    fi
}

run_tests() {
    fixtures
    "$out/host/funeos-test" "$repo/docs/DESIGN.md" "$out/fonts" "$fall" "$out/fixtures"
    if [[ -x $out/mips/funeos-test ]] && command -v qemu-mipsel-static > /dev/null; then
        qemu-mipsel-static "$out/mips/funeos-test" "$repo/docs/DESIGN.md" "$out/fonts" "$fall" "$out/fixtures"
    fi
}

shots() {
    mkdir -p "$out/shots"
    for s in home hub t2:100 t2:300 t2:450 t2:600 t4:100 t4:200 t4:400; do
        FUNEOS_FONTS=$out/fonts FUNEOS_FALLBACK_DIR=$fall FUNEOS_SHOT=$out/shots/${s/:/-}.png \
            FUNEOS_SHOT_SCREEN=$s "$out/host/funeos"
    done
}

case $what in
    host) deps; build_host ;;
    mips) deps; build_mips ;;
    test) run_tests ;;
    shots) shots ;;
    all) deps; build_host; build_mips; run_tests; shots ;;
    *) echo "usage: build.sh [all|host|mips|test|shots]" >&2; exit 2 ;;
esac
