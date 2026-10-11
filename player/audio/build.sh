#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
what=${1:-all}
out=${2:-$here/out}

tc_name=mips32el--musl--stable-2026.08-1
tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/${tc_name}.tar.xz
tc_sha=e8517d51ba86699d5efaac62fc50fd9267dbdbc8b2cd3eb5b658db3582286778

dr_rev=dfe8377631000664666519fdb83da193fd8037f4
headers=(
    "dr_flac.h https://raw.githubusercontent.com/mackron/dr_libs/$dr_rev/dr_flac.h 111144e778f55738db6851cb226015c419e00d04b916a09506d4856d9cff945c"
    "dr_wav.h https://raw.githubusercontent.com/mackron/dr_libs/$dr_rev/dr_wav.h 03e70c1a2d9787cd7ed3e966c075bea7bac6373f759db9cd7ca9ccdfc4ec4493"
)
tarballs=(
    "tinyalsa-2.0.0 https://github.com/tinyalsa/tinyalsa/archive/refs/tags/v2.0.0.tar.gz 573ae0b2d3480851c1d2a12503ead2beea27f92d44ed47b74b553ba947994ef1"
    "libmad-0.15.1b https://deb.debian.org/debian/pool/main/libm/libmad/libmad_0.15.1b.orig.tar.gz bbfac3ed6bfbc2823d3775ebb931087371e142bb0e9bb1bee51a76a6e0078690"
    "fdk-aac-2.0.3 https://github.com/mstorsjo/fdk-aac/archive/refs/tags/v2.0.3.tar.gz e25671cd96b10bad896aa42ab91a695a9e573395262baed4e4a2ff178d6a3a78"
    "alac-c38887c5c5e64a4b31108733bd79ca9b2496d987 https://github.com/macosforge/alac/archive/c38887c5c5e64a4b31108733bd79ca9b2496d987.tar.gz 98635ece42fb1c3fceb75eaa4b5164d866e09f0195b3e7ec4085f1123c5e272f"
)

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    curl -sSfL -o "$dst.part" "$url"
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

unpack() {
    local name=$1 tarball=$2
    [[ -d $cache/src/$name ]] && return
    rm -rf "$cache/src/$name.part"
    mkdir -p "$cache/src/$name.part"
    tar -C "$cache/src/$name.part" -xf "$tarball"
    mv "$cache/src/$name.part/$name" "$cache/src/$name"
    rmdir "$cache/src/$name.part"
}

mkdir -p "$cache/inc" "$cache/src" "$out"
for d in "${headers[@]}"; do
    read -r name url sha <<<"$d"
    fetch "$url" "$cache/inc/$name" "$sha"
done
for d in "${tarballs[@]}"; do
    read -r name url sha <<<"$d"
    fetch "$url" "$cache/src/$name.tar.gz" "$sha"
    unpack "$name" "$cache/src/$name.tar.gz"
done

tinyalsa=$cache/src/tinyalsa-2.0.0
mad=$cache/src/libmad-0.15.1b
fdk=$cache/src/fdk-aac-2.0.3
alac=$cache/src/alac-c38887c5c5e64a4b31108733bd79ca9b2496d987/codec

fdk_libs=(libAACdec libArithCoding libDRCdec libFDK libMpegTPDec libPCMutils libSACdec libSBRdec libSYS)
fdk_inc=()
for l in "${fdk_libs[@]}"; do
    fdk_inc+=("-I$fdk/$l/include")
done

jobs=$(nproc 2>/dev/null || echo 4)

compile() {
    local cc=$1 src=$2 obj=$3 own=$4
    shift 4
    if [[ $obj -nt $src ]]; then
        local stale=0 h
        if [[ $own == 1 ]]; then
            for h in "$here"/src/*.h "$here"/tests/*.h; do
                [[ $h -nt $obj ]] && stale=1
            done
        fi
        ((stale)) || return 0
    fi
    mkdir -p "$(dirname "$obj")"
    "$cc" "$@" -c "$src" -o "$obj.tmp" && mv "$obj.tmp" "$obj"
}

build() {
    local target=$1 cc=$2 cxx=$3 strip=$4 arch_flags=$5 sizeof_long=$6
    local obj=$out/$target/obj
    local base=(-O2 -Wall -ffunction-sections -fdata-sections $arch_flags)
    local list=()
    local s
    mkdir -p "$obj"

    for s in "$fdk"/{libAACdec,libArithCoding,libDRCdec,libFDK,libMpegTPDec,libPCMutils,libSACdec,libSBRdec,libSYS}/src/*.cpp; do
        list+=("$cxx|$s|$obj/fdk/${s#$fdk/}.o|-w ${fdk_inc[*]}")
    done
    for s in bit fixed frame huffman layer12 layer3 stream synth timer version; do
        list+=("$cc|$mad/$s.c|$obj/mad/$s.o|-w -include stdlib.h -DFPM_64BIT -DOPT_ACCURACY -DSIZEOF_INT=4 -DSIZEOF_LONG=$sizeof_long -DSIZEOF_LONG_LONG=8 -I$mad")
    done
    for s in ALACDecoder.cpp ALACBitUtilities.c ag_dec.c dp_dec.c matrix_dec.c EndianPortable.c; do
        local c=$cc
        [[ $s == *.cpp ]] && c=$cxx
        list+=("$c|$alac/$s|$obj/alac/$s.o|-w -DTARGET_RT_LITTLE_ENDIAN=1 -I$alac")
    done
    local inc="-I$here/src -I$cache/inc -I$mad -I$alac ${fdk_inc[*]}"
    for s in eq source decoder dec_dr dec_mp3 dec_mp4 alac mp4 engine output queue session state jack; do
        list+=("$cxx|$here/src/$s.cpp|$obj/fa/$s.o|-std=c++17 -Wextra -Wno-unused-parameter -DFPM_64BIT -DSIZEOF_INT=4 -DSIZEOF_LONG=$sizeof_long -DSIZEOF_LONG_LONG=8 $inc")
    done
    list+=("$cxx|$here/tests/audio_tests.cpp|$obj/tests/audio_tests.o|-std=c++17 -Wextra -Wno-unused-parameter $inc -I$here/tests")
    list+=("$cxx|$here/tests/memsink.cpp|$obj/tests/memsink.o|-std=c++17 -Wextra -Wno-unused-parameter $inc")

    if [[ $target == mips ]]; then
        local gen=$out/$target/gen
        mkdir -p "$gen/inc/sound"
        local sysroot
        sysroot=$("$cc" -print-sysroot)
        sed 's/^#define __snd_timespec\t\t\ttimespec$/struct __snd_timespec { __s32 tv_sec; __s32 tv_nsec; };/' \
            "$sysroot/usr/include/sound/asound.h" > "$gen/inc/sound/asound.h.tmp"
        grep -q 'struct __snd_timespec { __s32' "$gen/inc/sound/asound.h.tmp" || { echo "build.sh: asound.h patch failed" >&2; exit 1; }
        mv "$gen/inc/sound/asound.h.tmp" "$gen/inc/sound/asound.h"
        sed -e 's/\*tstamp = pcm->mmap_status->tstamp;/tstamp->tv_sec = pcm->mmap_status->tstamp.tv_sec; tstamp->tv_nsec = pcm->mmap_status->tstamp.tv_nsec;/' \
            "$tinyalsa/src/pcm.c" > "$gen/pcm.c.tmp"
        [[ $(grep -c 'tstamp->tv_sec = pcm->mmap_status' "$gen/pcm.c.tmp") == 2 ]] || { echo "build.sh: pcm.c patch failed" >&2; exit 1; }
        cmp -s "$gen/pcm.c.tmp" "$gen/pcm.c" 2>/dev/null && rm "$gen/pcm.c.tmp" || mv "$gen/pcm.c.tmp" "$gen/pcm.c"
        local tinc="-I$gen/inc -I$tinyalsa/include -I$tinyalsa/src"
        list+=("$cc|$gen/pcm.c|$obj/tinyalsa/pcm.o|-w $tinc")
        for s in pcm_hw mixer mixer_hw limits snd_card_plugin; do
            list+=("$cc|$tinyalsa/src/$s.c|$obj/tinyalsa/$s.o|-w $tinc")
        done
        for s in alsa play; do
            list+=("$cxx|$here/src/$s.cpp|$obj/fa/$s.o|-std=c++17 -Wextra -Wno-unused-parameter $inc -I$tinyalsa/include")
        done
    fi

    local pids=() item c src o flags own
    for item in "${list[@]}"; do
        IFS='|' read -r c src o flags <<<"$item"
        read -r -a fl <<<"$flags"
        own=0
        [[ $o == "$obj"/fa/* || $o == "$obj"/tests/* ]] && own=1
        compile "$c" "$src" "$o" "$own" "${base[@]}" "${fl[@]}" &
        pids+=($!)
        if ((${#pids[@]} >= jobs)); then
            wait "${pids[0]}"
            pids=("${pids[@]:1}")
        fi
    done
    for p in "${pids[@]}"; do
        wait "$p"
    done

    local libobjs fa_objs
    mapfile -t libobjs < <(find "$obj/fdk" "$obj/mad" "$obj/alac" -name '*.o' | sort)
    fa_objs=()
    for s in eq source decoder dec_dr dec_mp3 dec_mp4 alac mp4 engine output queue session state jack; do
        fa_objs+=("$obj/fa/$s.o")
    done
    local ldflags=(-Wl,--gc-sections -lpthread)
    [[ $target == mips ]] && ldflags=(-static "${ldflags[@]}")
    "$cxx" $arch_flags -o "$out/$target/audio-tests" "$obj/tests/audio_tests.o" "$obj/tests/memsink.o" \
        "${fa_objs[@]}" "${libobjs[@]}" "${ldflags[@]}"
    if [[ $target == mips ]]; then
        local tobjs
        mapfile -t tobjs < <(find "$obj/tinyalsa" -name '*.o' | sort)
        "$cxx" $arch_flags -o "$out/$target/funeos-play" "$obj/fa/play.o" "$obj/fa/alsa.o" \
            "${fa_objs[@]}" "${libobjs[@]}" "${tobjs[@]}" "${ldflags[@]}"
        "$strip" "$out/$target/funeos-play" "$out/$target/audio-tests"
        cp "$here/tests/device.sh" "$out/$target/"
        cp "$here/../../device/player.sh" "$out/$target/"
    fi
    echo "build.sh: $out/$target"
}

if [[ $what == mips || $what == all ]]; then
    fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    if [[ ! -d $cache/$tc_name ]]; then
        rm -rf "$cache/$tc_name.part"
        mkdir "$cache/$tc_name.part"
        tar -C "$cache/$tc_name.part" -xJf "$cache/$tc_name.tar.xz"
        mv "$cache/$tc_name.part/$tc_name" "$cache/$tc_name"
        rmdir "$cache/$tc_name.part"
    fi
    bin=$cache/$tc_name/bin
    build mips "$bin/mipsel-linux-gcc" "$bin/mipsel-linux-g++" "$bin/mipsel-linux-strip" "-march=mips32r2" 4
fi
if [[ $what == host || $what == all ]]; then
    build host gcc g++ strip "" 8
fi
