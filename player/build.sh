#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
board=${BOARD:-ap80}
net=0
case $board in
    ap80) net=0 board_flags=(-DFD_NET=0) bdw=360 tokens=$here/ui/tokens.txt out=${FUNEOS_PLAYER_OUT:-$here/out}
        stock_root=$repo/work/stock/rootfs ;;
    v1) net=1 board_flags=(-DFD_BOARD_V1 -DFD_NET=1) bdw=240 tokens=$here/ui/tokens-v1.txt out=${FUNEOS_PLAYER_OUT:-$here/out}/v1
        stock_root=$repo/work/tempotec-v1/rootfs ;;
    r1) net=1 board_flags=(-DFD_BOARD_R1 -DFD_NET=1) bdw=480 tokens=$here/ui/tokens-r1.txt out=${FUNEOS_PLAYER_OUT:-$here/out}/r1
        stock_root=$repo/work/hiby-r1/rootfs ;;
    *) echo "build.sh: BOARD $board, want ap80, v1 or r1" >&2; exit 2 ;;
esac
export BOARD=$board
aout=$out/audio
[[ $board == v1 ]] && aout=$aout/v1
[[ $board == r1 ]] && aout=$aout/r1
what=${1:-all}
version=${FUNEOS_VERSION:-dev}
[[ $version =~ ^[A-Za-z0-9._+-]+$ ]] || { echo "build.sh: FUNEOS_VERSION $version, want [A-Za-z0-9._+-]" >&2; exit 2; }
rules=$("$here/tools/rulesid.sh" "$here")
suite_secs=${FUNEOS_TEST_SUITE_SECS:-300}
[[ $suite_secs =~ ^[0-9]+$ ]] && ((suite_secs > 0)) ||
    { echo "build.sh: FUNEOS_TEST_SUITE_SECS $suite_secs, want seconds above 0" >&2; exit 2; }
only=${FUNEOS_TEST_SUITE:-}
[[ $only =~ ^[a-z0-9]*$ ]] || { echo "build.sh: FUNEOS_TEST_SUITE $only, want a suite name" >&2; exit 2; }
asan=${FUNEOS_ASAN:-0}
testkey=${FUNEOS_SIG_TESTKEY:-0}
[[ $testkey == 0 || $testkey == 1 ]] || { echo "build.sh: FUNEOS_SIG_TESTKEY $testkey, want 0 or 1" >&2; exit 2; }
seq=$("$repo/build/sign/fwseq.sh" "$version")
[[ $testkey == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] &&
    { echo "build.sh: FUNEOS_SIG_TESTKEY=1 with the release version $version" >&2; exit 2; }
[[ $asan == 0 || $asan == 1 ]] || { echo "build.sh: FUNEOS_ASAN $asan, want 0 or 1" >&2; exit 2; }
host=$out/host htarget=host san=() senv=() tests_dir=$out/tmp/tests
if [[ $asan == 1 ]]; then
    host=$out/asan htarget=asan tests_dir=$out/tmp/asan-tests
    san=(-fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g -ffile-prefix-map="$repo"=.)
    senv=(FUNEOS_TEST_NO_RSS=1 "ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1}"
        "UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1:suppressions=$here/audio/tests/ubsan.supp}"
        "FUNEOS_SVC_DEMO=$out/host/funeos-svcdemo")
fi
tc_name=mips32el--musl--stable-2026.08-1
tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/${tc_name}.tar.xz
tc_sha=e8517d51ba86699d5efaac62fc50fd9267dbdbc8b2cd3eb5b658db3582286778
stb_url=https://raw.githubusercontent.com/nothings/stb/6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760/stb_truetype.h
stb_sha=ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab
font_url=https://github.com/microsoft/Selawik/releases/download/1.01/Selawik_Release.zip
font_sha=3f62c51e05e3b5a1e6241cf92a371f0be2ea1183aa87b30718bbd40832a8d423
ofl_url=https://raw.githubusercontent.com/microsoft/Selawik/89362e84731d1f5777fa078fd4d5ebbd339e4378/LICENSE.txt
ofl_sha=77b7c2506d4efb22e09c8ccf10159f4956eab3ef7c007fef95de136bcf45300c
musl_url="https://git.musl-libc.org/cgit/musl/plain/COPYRIGHT?h=v1.2.6"
musl_sha=b870108ec5e7790e9f9919064f1b9421d62d5f9b0e6c230c6adf7ea2da62e97b
musl_src_url=https://musl.libc.org/releases/musl-1.2.6.tar.gz
musl_src_sha=d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a
jpeg_ver=2.1.5.1
jpeg_url=https://github.com/libjpeg-turbo/libjpeg-turbo/archive/refs/tags/${jpeg_ver}.tar.gz
jpeg_sha=61846251941e5791005fb7face196eec24541fce04f12570c308557529e92c75
render_rules=$({ cat "$here/lib/render.cpp" "$here/lib/render.h"; echo "$jpeg_ver"; } | md5sum | cut -c1-8)
spng_ver=0.7.4
spng_url=https://github.com/randy408/libspng/archive/refs/tags/v${spng_ver}.tar.gz
spng_sha=47ec02be6c0a6323044600a9221b049f63e1953faf816903e7383d4dc4234487
zlib_ver=1.3.1
zlib_url=https://github.com/madler/zlib/releases/download/v${zlib_ver}/zlib-${zlib_ver}.tar.gz
zlib_sha=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
bs2b_url=https://sourceforge.net/projects/bs2b/files/libbs2b/3.1.0/libbs2b-3.1.0.tar.gz/download
bs2b_sha=6aaafd81aae3898ee40148dd1349aab348db9bfae9767d0e66e0b07ddd4b2528
cjk_url=https://raw.githubusercontent.com/googlefonts/noto-cjk/a384263c8b32e184c824cd1a2d2b87db06e8455d/NotoSansHans-DemiLight.otf
cjk_sha=f3e035dbcb69d828d6b61f9ea42f87f361977252ec398b8afaed484b50723472
hangul_url=https://sources.debian.org/data/main/f/fonts-nanum/20140930-1/NanumGothicBold.ttf
hangul_sha=9a83877e343381d01b0b39a83be28fa4ece1309e73583663feb656a3da2a0ad2
mbt_ver=3.6.7
mbt_url=https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-${mbt_ver}/mbedtls-${mbt_ver}.tar.bz2
mbt_sha=a7e8bcbec0e6f761b4af24f25677626b35f762f68eef79c08677a363212d11f6
mpl_url=https://www.mozilla.org/media/MPL/2.0/index.txt
mpl_sha=3f3d9e0024b1921b067d6f7f88deb4a60cbe7a78e76c64e3f1d7fc3b779b9d04
mbt_dir=$cache/src/mbedtls-$mbt_ver
gcm_large=${FUNEOS_GCM_LARGE:-1}
[[ $gcm_large == 0 || $gcm_large == 1 ]] || { echo "build.sh: FUNEOS_GCM_LARGE $gcm_large, want 0 or 1" >&2; exit 2; }
build_utc=${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2>/dev/null || true)}
[[ -z $build_utc || $build_utc =~ ^[0-9]+$ ]] || { echo "build.sh: FUNEOS_BUILD_UTC $build_utc, want seconds" >&2; exit 2; }
jpeg_dir=$cache/src/libjpeg-turbo-$jpeg_ver
spng_dir=$cache/src/libspng-$spng_ver
zlib_dir=$cache/src/zlib-$zlib_ver
fall=${FUNEOS_FALLBACK_DIR:-$stock_root/usr/resource/fonts}
[[ -n ${FUNEOS_FALLBACK_DIR:-} || -f $fall/default.otf ]] || fall=$cache/fallback

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    curl -sSfL --retry 4 --retry-all-errors -o "$dst.part" "$url" ||
        curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url" || { echo "build.sh: download failed for $url" >&2; exit 1; }
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

unpack() {
    local url=$1 sha=$2 dir=$3 name
    name=$(basename "$dir").tar.gz
    fetch "$url" "$cache/$name" "$sha"
    if [[ ! -d $dir ]]; then
        rm -rf "$dir.part"
        mkdir -p "$dir.part"
        tar -C "$dir.part" --strip-components=1 -xzf "$cache/$name"
        mv "$dir.part" "$dir"
    fi
}

if [[ $what == source ]]; then
    mkdir -p "$cache"
    fetch "$musl_src_url" "$cache/musl-1.2.6.tar.gz" "$musl_src_sha"
    exit 0
fi
mkdir -p "$out/tmp"
exec 9> "$out/.lock"
flock -n 9 || { echo "build.sh: waiting for the other build in $out" >&2; flock 9; }
export TMPDIR=$out/tmp

jpeg_config() {
    sed -e "s/@JPEG_LIB_VERSION@/62/" -e "s/@VERSION@/$jpeg_ver/" -e "s/@LIBJPEG_TURBO_VERSION_NUMBER@/2001005/" \
        -e "s/@BITS_IN_JSAMPLE@/8/" -e "s/#cmakedefine D_ARITH_CODING_SUPPORTED 1/#define D_ARITH_CODING_SUPPORTED 1/" \
        -e "/#cmakedefine/d" "$jpeg_dir/jconfig.h.in" > "$jpeg_dir/jconfig.h"
    sed -e "s/@BUILD@/funeos/" -e "s/@INLINE@/__inline__ __attribute__((always_inline))/" \
        -e "s/@THREAD_LOCAL@/__thread/" -e "s/@CMAKE_PROJECT_NAME@/libjpeg-turbo/" -e "s/@VERSION@/$jpeg_ver/" \
        -e "s/@SIZE_T@/__SIZEOF_SIZE_T__/" -e "s/#cmakedefine HAVE_BUILTIN_CTZL/#define HAVE_BUILTIN_CTZL/" \
        -e "/#cmakedefine/d" "$jpeg_dir/jconfigint.h.in" > "$jpeg_dir/jconfigint.h"
    sed -e "s/@COPYRIGHT_YEAR@/2023/" "$jpeg_dir/jversion.h.in" > "$jpeg_dir/jversion.h"
}

deps() {
    mkdir -p "$cache/inc" "$cache/src"
    fetch "$stb_url" "$cache/inc/stb_truetype.h" "$stb_sha"
    unpack "$jpeg_url" "$jpeg_sha" "$jpeg_dir"
    unpack "$spng_url" "$spng_sha" "$spng_dir"
    unpack "$zlib_url" "$zlib_sha" "$zlib_dir"
    jpeg_config
    fetch "$font_url" "$cache/Selawik_Release.zip" "$font_sha"
    mkdir -p "$out/fonts"
    unzip -o -q -j "$cache/Selawik_Release.zip" selawkl.ttf selawk.ttf selawkb.ttf -d "$out/fonts"
    fetch "$ofl_url" "$cache/Selawik-LICENSE.txt" "$ofl_sha"
    cp "$cache/Selawik-LICENSE.txt" "$out/fonts/OFL.txt"
    fetch "$musl_url" "$cache/musl-1.2.6-COPYRIGHT" "$musl_sha"
    fetch "$bs2b_url" "$cache/libbs2b-3.1.0.tar.gz" "$bs2b_sha"
    if [[ $fall == "$cache/fallback" ]]; then
        mkdir -p "$fall"
        fetch "$cjk_url" "$fall/default.otf" "$cjk_sha"
        fetch "$hangul_url" "$fall/Korean.ttf" "$hangul_sha"
    fi
    fetch "$mbt_url" "$cache/mbedtls-$mbt_ver.tar.bz2" "$mbt_sha"
    if [[ ! -d $mbt_dir ]]; then
        rm -rf "$mbt_dir.part"
        mkdir -p "$mbt_dir.part"
        tar -C "$mbt_dir.part" --strip-components=1 -xjf "$cache/mbedtls-$mbt_ver.tar.bz2"
        mv "$mbt_dir.part" "$mbt_dir"
    fi
    mkdir -p "$out/sig"
    python3 "$here/sig/keys.py" "$repo/build/sign" "$out/sig/keys.inc"
    echo "$seq" > "$out/seq"
    if ((net)); then
        mkdir -p "$out/svc"
        python3 "$here/svc/svcmin.py" "$repo/build/sign/svc-min.txt" "$out/svc/svcmin.inc"
        fetch "$mpl_url" "$cache/MPL-2.0.txt" "$mpl_sha"
        "$repo/build/lib/cacerts.sh" "$out/ca"
    fi
    rm -rf "$out/licenses"
    mkdir -p "$out/licenses"
    cp "$cache/musl-1.2.6-COPYRIGHT" "$out/licenses/musl.txt"
    cp "$jpeg_dir/LICENSE.md" "$out/licenses/libjpeg-turbo.txt"
    cp "$jpeg_dir/README.ijg" "$out/licenses/libjpeg-turbo-ijg.txt"
    cp "$spng_dir/LICENSE" "$out/licenses/libspng.txt"
    cp "$zlib_dir/LICENSE" "$out/licenses/zlib.txt"
    tar -xzOf "$cache/libbs2b-3.1.0.tar.gz" libbs2b-3.1.0/COPYING > "$out/licenses/bs2b.txt"
    sed -n '/^This software is available under 2 licenses/,$p' "$cache/inc/stb_truetype.h" | sed '$d' \
        > "$out/licenses/stb_truetype.txt"
    cp "$mbt_dir/LICENSE" "$out/licenses/mbedtls.txt"
    if ((net)); then
        cp "$cache/MPL-2.0.txt" "$out/licenses/ca-certificates.txt"
    fi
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

lib=(net/wpactl.cpp net/wifi.cpp bt/bip.cpp bt/bt.cpp bt/btart.cpp bt/core.cpp bt/dbus.cpp bt/l2cap.cpp bt/link.cpp bt/mgmt.cpp bt/sdp.cpp bt/spawn.cpp core/curves.cpp core/input.cpp
    link/artget.cpp link/frame.cpp link/image.cpp link/lyrics.cpp link/server.cpp link/update.cpp link/session.cpp link/phonelist.cpp
    core/clock.cpp core/log.cpp core/markers.cpp
    core/gesture.cpp core/scroll.cpp gfx/backdrop.cpp gfx/canvas.cpp gfx/compose.cpp gfx/font.cpp gfx/glyph.cpp gfx/png.cpp gfx/present.cpp
    gfx/mip.cpp gfx/warp.cpp lib/arena.cpp lib/remote.cpp lib/art.cpp lib/artstore.cpp lib/render.cpp lib/cards.cpp lib/cue.cpp lib/index.cpp lib/library.cpp lib/lrc.cpp lib/lrcstore.cpp
    lib/bootlogo.cpp lib/m3u.cpp lib/persist.cpp lib/playlists.cpp lib/playlog.cpp lib/cardlog.cpp lib/ogg.cpp lib/rules.cpp lib/scan.cpp lib/search.cpp lib/section.cpp lib/tags.cpp lib/util.cpp
    sys/backlight.cpp sys/battery.cpp sys/carddir.cpp sys/fat.cpp sys/fatdir.cpp sys/led.cpp sys/memgate.cpp sys/rtc.cpp sys/sd.cpp sys/sleep.cpp
    sys/sleeprun.cpp sys/sys.cpp sys/charge.cpp sys/mtp.cpp sys/uac.cpp lib/folders.cpp app/readers.cpp app/powerdown.cpp
    link/library.cpp ui/linklib.cpp
    sys/uaclink.cpp sys/uevent.cpp sys/update.cpp sys/usb.cpp ui/accent.cpp ui/app.cpp ui/btpage.cpp ui/btstate.cpp
    ui/detail.cpp ui/eqpane.cpp ui/eqpage.cpp ui/eqstore.cpp ui/favorites.cpp ui/hub.cpp ui/hud.cpp ui/list.cpp ui/lyroff.cpp ui/marks.cpp ui/nowplaying.cpp
    ui/keyboard.cpp ui/navbar.cpp ui/overlay.cpp ui/pages.cpp ui/pairpage.cpp ui/player.cpp ui/playing.cpp ui/pledit.cpp ui/pulldown.cpp ui/prefs.cpp ui/quickplay.cpp ui/rows.cpp
    ui/saver.cpp ui/settings.cpp ui/size.cpp ui/streampage.cpp ui/tiles.cpp ui/usbdacpage.cpp ui/wifipage.cpp
    ui/linkset.cpp ui/rowdesc.cpp ui/backup.cpp ui/bootlogo.cpp ui/busydots.cpp)
tests=(tests/test.cpp tests/bt_test.cpp tests/lib_test.cpp tests/player_test.cpp tests/screens_test.cpp
    tests/sys_test.cpp tests/sysui_test.cpp tests/settings_test.cpp tests/pages_test.cpp tests/eq_test.cpp
    tests/btui_test.cpp tests/bip_test.cpp tests/lrc_test.cpp tests/cue_test.cpp tests/link_test.cpp tests/art_test.cpp
    tests/linkset_test.cpp tests/linklib_test.cpp tests/kbd_test.cpp tests/wifi_test.cpp tests/sleep_test.cpp
    tests/dsp_test.cpp tests/led_test.cpp tests/charge_test.cpp tests/search_test.cpp tests/fat_test.cpp
    tests/usbdac_test.cpp tests/cards_test.cpp tests/scansum_test.cpp tests/gesture_test.cpp tests/navbar_test.cpp tests/jack_test.cpp tests/playlog_test.cpp
    tests/cardlog_test.cpp tests/powerdown_test.cpp tests/compose16_test.cpp tests/warp16_test.cpp tests/thumb16_test.cpp
    tests/present16_test.cpp tests/mip16_test.cpp tests/bootlogo_test.cpp tests/aicopen_test.cpp tests/touchcap_test.cpp
    tests/wdt_test.cpp tests/render_test.cpp tests/artsrc_test.cpp tests/fblogo_test.cpp)
tools=(tools/fwsig.cpp tools/gen.cpp tools/libdump.cpp tools/btcheck.cpp tools/bipcheck.cpp tools/fbprobe.cpp tools/fbband.cpp tools/fbmsg.cpp tools/fatck.cpp tools/fatls.cpp tools/syncfs.cpp tools/gfxbench.cpp
    tools/mipbench.cpp tools/flipprobe.cpp tools/fb2png.cpp tools/tornprobe.cpp tools/wdt.cpp tools/render.cpp tools/fblogo.cpp
    gfx/fblogo.cpp)
jpeg_c=(jaricom jcomapi jdapimin jdapistd jdarith jdcoefct jdcolor jddctmgr jdhuff jdinput jdmainct jdmarker jdmaster
    jdmerge jdphuff jdpostct jdsample jerror jidctflt jidctfst jidctint jidctred jmemmgr jquant1 jquant2 jsimd_none
    jutils jcapimin jcapistd jccoefct jccolor jcdctmgr jchuff jcinit jcmainct jcmarker jcmaster jcparam jcphuff
    jcprepct jcsample jfdctflt jfdctfst jfdctint)
zlib_c=(adler32 compress crc32 deflate inffast inflate inftrees trees zutil)
img_inc=(-I"$jpeg_dir" -I"$spng_dir/spng" -I"$zlib_dir" -I"$here/lib")
flags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$cache/inc" -I"$here/audio/src" -I"$aout/gen" -I"$here/audio/tests" "${img_inc[@]}"
    -DSPNG_STATIC "${board_flags[@]}")
cflags=(-O2 -w "${img_inc[@]}" -DSPNG_STATIC -DSPNG_DISABLE_OPT)
net_src=(net/clock.cpp net/sntp.cpp net/url.cpp net/dns.cpp net/http.cpp net/net.cpp core/json.cpp)
mflags=(-I"$mbt_dir/include" -iquote "$here/net" "-DMBEDTLS_CONFIG_FILE=\"funeos_net_mbedtls.h\"" -DFD_GCM_LARGE=$gcm_large)
((net)) && lib+=("${net_src[@]}" svc/ipc.cpp svc/manifest.cpp svc/broker.cpp svc/store.cpp svc/manager.cpp svc/remote.cpp
    svc/events.cpp svc/tracks.cpp svc/sinks.cpp) &&
    tests+=(tests/svc_test.cpp tests/svc_fuzz.cpp tests/svcman_test.cpp tests/svcremote_test.cpp tests/svcsink_fuzz.cpp) &&
    tools+=(tools/svcprobe.cpp svc/demo/demo.cpp svc/demo/streams.cpp)
((net)) && lib+=(svc/bundle.cpp svc/floor.cpp svc/index.cpp svc/install.cpp) &&
    tests+=(tests/svcsig_test.cpp tests/svcsig_fuzz.cpp) && tools+=(tools/svcsig.cpp)
if ((net)); then
    sflags=("${mflags[@]}")
else
    sflags=(-I"$mbt_dir/include" -iquote "$here/sig" "-DMBEDTLS_CONFIG_FILE=\"mbedtls_sig_config.h\"")
fi
sig_c=(asn1parse asn1write bignum bignum_core bignum_mod bignum_mod_raw constant_time ecdsa ecp ecp_curves ecp_curves_new
    platform_util sha256)

audio() {
    local target=$1 a=$aout/$1/obj s
    if [[ -z ${audio_built:-} ]]; then
        "$here/audio/build.sh" "$target" "$out/audio" > "$out/audio-$target.log" 2>&1 ||
            { tail -n 20 "$out/audio-$target.log" >&2; exit 1; }
    fi
    [[ $target == all ]] && return
    aobjs=()
    for s in eq eqfit source decoder dec_dr dec_mp3 dec_mp4 dec_caf dec_ogg dec_ape dec_dsd alac mp4 caf engine output queue session state \
        jack resample ratestage pipesink xfeed width tube; do
        aobjs+=("$a/fa/$s.o")
    done
    [[ $target == mips ]] && aobjs+=("$a/fa/alsa.o" "$a/fa/alsamixer.o")
    local more
    mapfile -t more < <(find "$a/fdk" "$a/mad" "$a/alac" "$a/ogg" "$a/tremor" "$a/opus" "$a/opusfile" "$a/demac" -name '*.o' |
        sort)
    aobjs+=("${more[@]}")
    if [[ $target == mips ]]; then
        mapfile -t more < <(find "$a/tinyalsa" -name '*.o' | sort)
        aobjs+=("${more[@]}")
    fi
    atest=("$a/tests/memsink.o")
}

. "$here/objects.sh"

binary() {
    local b=$1
    shift
    "$@" -o "$b.$BASHPID.tmp" && mv "$b.$BASHPID.tmp" "$b"
}

stale() {
    local f p
    for f in "$1"/*.tmp* "$1"/obj/*.tmp*; do
        [[ -e $f ]] || continue
        p=${f%.tmp*}
        p=${p##*.}
        [[ $p =~ ^[0-9]+$ ]] && ! kill -0 "$p" 2>/dev/null && rm -f "$f"
    done
    return 0
}

freeze() {
    local p
    for p in $(pgrep -P "$1" || true); do
        kill -STOP "$p" 2>/dev/null || continue
        frozen+=("$p")
        freeze "$p"
    done
}

reap() {
    local rc=$?
    trap - EXIT
    trap '' INT TERM
    frozen=()
    freeze "$BASHPID"
    if ((${#frozen[@]})); then
        kill -TERM "${frozen[@]}" 2>/dev/null || true
        kill -CONT "${frozen[@]}" 2>/dev/null || true
    fi
    wait || true
    [[ -n ${out_dir:-} ]] && stale "$out_dir"
    exit "$rc"
}

guard() {
    trap reap EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
}

compile() {
    local cxx=$1 dir=$2 link=$3
    shift 3
    local cc=${cxx%g++}gcc ver
    ver=$("$cxx" --version | head -n 1)
    out_dir=$dir
    guard
    mkdir -p "$dir/obj"
    stale "$dir"
    local objs=()
    local c s
    for c in "${jpeg_c[@]}"; do
        pool object "$dir/obj/jpeg_$c.o" "$cc" "${cflags[@]}" "$@" -c "$jpeg_dir/$c.c"
        objs+=("$dir/obj/jpeg_$c.o")
    done
    for c in "${zlib_c[@]}"; do
        pool object "$dir/obj/zlib_$c.o" "$cc" "${cflags[@]}" "$@" -c "$zlib_dir/$c.c"
        objs+=("$dir/obj/zlib_$c.o")
    done
    pool object "$dir/obj/spng.o" "$cc" "${cflags[@]}" "$@" -c "$spng_dir/spng/spng.c"
    pool object "$dir/obj/jmemarena.o" "$cc" -O2 -Wall -Wno-unused-parameter "${img_inc[@]}" "$@" -c "$here/lib/jmemarena.c"
    objs+=("$dir/obj/spng.o" "$dir/obj/jmemarena.o")
    local nobj=() tobj=() mobj0=() mobj1=() m v
    if ((net)); then
        for c in "$mbt_dir"/library/*.c "$here/net/mbedtls_alt.c"; do
            m=$(basename "${c%.c}")
            for v in 0 1; do
                pool object "$dir/obj/mbt${v}_$m.o" "$cc" -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" \
                    -I"$mbt_dir/library" -DFD_NET_TEST=$v "$@" -c "$c"
            done
            mobj0+=("$dir/obj/mbt0_$m.o")
            mobj1+=("$dir/obj/mbt1_$m.o")
        done
        pool object "$dir/obj/net0_tls.cpp.o" "$cxx" "${flags[@]}" "${mflags[@]}" -DFD_NET_TEST=0 "$@" -c "$here/net/tls.cpp"
        nobj+=("$dir/obj/net0_tls.cpp.o")
        for s in net/tls.cpp tests/fakehttps.cpp tests/net_test.cpp; do
            pool object "$dir/obj/net1_${s//\//_}.o" "$cxx" "${flags[@]}" "${mflags[@]}" -DFD_NET_TEST=1 "$@" -c "$here/$s"
            tobj+=("$dir/obj/net1_${s//\//_}.o")
        done
    else
        for m in "${sig_c[@]}"; do
            pool object "$dir/obj/mbs_$m.o" "$cc" -O2 -w -ffunction-sections -fdata-sections "${sflags[@]}" \
                -I"$mbt_dir/library" "$@" -c "$mbt_dir/library/$m.c"
            mobj0+=("$dir/obj/mbs_$m.o")
        done
        mobj1=("${mobj0[@]}")
    fi
    local skey=()
    [[ $testkey == 1 ]] && skey=(-DFD_SIG_TESTKEY)
    pool object "$dir/obj/sig0_sig.cpp.o" "$cxx" "${flags[@]}" "${sflags[@]}" -I"$out/sig" -DFD_NET_TEST=0 -DFUNEOS_SEQ="$seq" "${skey[@]}" \
        "$@" -c "$here/sig/sig.cpp"
    for s in sig/sig.cpp tests/sig_test.cpp; do
        pool object "$dir/obj/sig1_${s//\//_}.o" "$cxx" "${flags[@]}" "${sflags[@]}" -I"$out/sig" -DFD_NET_TEST=1 \
            -DFUNEOS_SEQ=0 -DFD_SIG_TESTKEY "$@" -c "$here/$s"
    done
    local sobj0=("$dir/obj/sig0_sig.cpp.o") sobj1=("$dir/obj/sig1_sig_sig.cpp.o")
    nobj+=("${sobj0[@]}" "${mobj0[@]}")
    tobj+=("${sobj1[@]}" "$dir/obj/sig1_tests_sig_test.cpp.o" "${mobj1[@]}")
    for s in "${lib[@]}" gfx/stb.cpp app/main.cpp "${tests[@]}" "${tools[@]}"; do
        local o=$dir/obj/${s//\//_}.o
        local extra=()
        [[ $s == gfx/stb.cpp ]] && extra=(-w)
        [[ $s == bt/* ]] && extra=(-Os)
        [[ $s == app/main.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"")
        [[ $s == net/clock.cpp && -n $build_utc ]] && extra=("-DFUNEOS_BUILD_UTC=$build_utc")
        [[ $s == lib/rules.cpp ]] && extra=("-DFUNEOS_SCAN_RULES=\"$rules\"")
        [[ $s == lib/render.cpp ]] && extra=("-DFUNEOS_RENDER_RULES=\"$render_rules\"")
        [[ $s == svc/floor.cpp ]] && extra=(-I"$out/svc")
        [[ $s == tests/svcsig_* ]] && extra=("${sflags[@]}")
        [[ $s == tests/aicopen_test.cpp ]] && extra=(-I"$cache/src/tinyalsa-2.0.0/include")
        pool object "$o" "$cxx" "${flags[@]}" "$@" "${extra[@]}" -c "$here/$s"
        [[ $s == tools/* || $s == svc/demo/* || $s == gfx/fblogo.cpp ]] || objs+=("$o")
    done
    drain
    local n=${#objs[@]} t=${#tests[@]} ob=$dir/obj
    local ld=(-Wl,--gc-sections -L"$dbus_dir/lib" -ldbus-1 -lpthread) dtest=()
    ((net)) && dtest=("$ob/svc_demo_streams.cpp.o")
    pool binary "$dir/funeos" "$cxx" "$@" "${objs[@]:0:n-t}" "${nobj[@]}" "${aobjs[@]}" "${ld[@]}" $link
    pool binary "$dir/funeos-test" "$cxx" "$@" "${objs[@]:0:n-t-1}" "${objs[@]:n-t}" "${tobj[@]}" "${dtest[@]}" \
        "$ob/gfx_fblogo.cpp.o" "${aobjs[@]}" "${atest[@]}" "${ld[@]}"
    pool binary "$dir/funeos-gen" "$cxx" "$@" "$ob/tools_gen.cpp.o"
    pool binary "$dir/funeos-fwsig" "$cxx" "$@" "$ob/tools_fwsig.cpp.o" "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ $dir == "$host" ]] &&
        pool binary "$dir/funeos-fwsig-test" "$cxx" "$@" "$ob/tools_fwsig.cpp.o" "${sobj1[@]}" "${mobj1[@]}" -Wl,--gc-sections
    [[ $dir == "$host" ]] &&
        pool binary "$dir/funeos-libdump" "$cxx" "$@" "$ob/tools_libdump.cpp.o" "$ob"/lib_{index,util}.cpp.o
    [[ $dir == "$host" ]] && pool binary "$dir/funeos-fb2png" "$cxx" "$@" "$ob/tools_fb2png.cpp.o" "$ob/gfx_png.cpp.o"
    pool binary "$dir/funeos-btcheck" "$cxx" "$@" "$ob/tools_btcheck.cpp.o" "$ob"/bt_{bt,core,dbus,mgmt,spawn}.cpp.o \
        "$ob/core_log.cpp.o" "${ld[@]}"
    pool binary "$dir/funeos-bipcheck" "$cxx" "$@" "$ob/tools_bipcheck.cpp.o" "$ob"/bt_{bip,dbus,l2cap,sdp}.cpp.o \
        "${ld[@]}"
    pool binary "$dir/funeos-fbprobe" "$cxx" "$@" "$ob/tools_fbprobe.cpp.o"
    pool binary "$dir/funeos-fbband" "$cxx" "$@" "$ob/tools_fbband.cpp.o"
    pool binary "$dir/funeos-fbmsg" "$cxx" "$@" "$ob/tools_fbmsg.cpp.o" "$ob/gfx_stb.cpp.o"
    pool binary "$dir/funeos-fblogo" "$cxx" "$@" "$ob/tools_fblogo.cpp.o" "$ob/gfx_fblogo.cpp.o" "$ob/lib_arena.cpp.o" \
        "$ob"/jpeg_*.o "$ob/jmemarena.o" -Wl,--gc-sections
    pool binary "$dir/funeos-fatck" "$cxx" "$@" "$ob/tools_fatck.cpp.o" "$ob"/sys_fat.cpp.o "$ob"/lib_util.cpp.o
    pool binary "$dir/funeos-fatls" "$cxx" "$@" "$ob/tools_fatls.cpp.o" "$ob"/sys_{fat,fatdir}.cpp.o "$ob"/lib_util.cpp.o
    pool binary "$dir/funeos-syncfs" "$cxx" "$@" "$ob/tools_syncfs.cpp.o"
    pool binary "$dir/funeos-gfxbench" "$cxx" "$@" "$ob/tools_gfxbench.cpp.o" "$ob"/gfx_{backdrop,canvas,compose,mip,present,warp}.cpp.o \
        "$ob/core_curves.cpp.o" -lpthread
    pool binary "$dir/funeos-flipprobe" "$cxx" "$@" "$ob/tools_flipprobe.cpp.o"
    pool binary "$dir/funeos-tornprobe" "$cxx" "$@" "$ob/tools_tornprobe.cpp.o"
    pool binary "$dir/funeos-render" "$cxx" "$@" "$ob/tools_render.cpp.o" "$ob"/lib_{render,arena,util}.cpp.o "$ob"/jpeg_*.o \
        "$ob/jmemarena.o"
    if ((net)); then
        pool binary "$dir/funeos-svcprobe" "$cxx" "$@" "$ob/tools_svcprobe.cpp.o"
        local eqo svo=()
        for eqo in "${aobjs[@]}"; do
            [[ $eqo == */fa/eq.o ]] && break
        done
        [[ $eqo == */fa/eq.o ]] || { echo "build.sh: no fa/eq.o in the audio objects for funeos-svcsig" >&2; return 1; }
        pool binary "$dir/funeos-svcdemo" "$cxx" "$@" "$ob"/svc_demo_{demo,streams}.cpp.o "$ob"/svc_{ipc,manifest}.cpp.o \
            "$ob/link_frame.cpp.o" "$ob/net_url.cpp.o" "$eqo" -lpthread
        svo=("$ob"/svc_{bundle,floor,index,manifest,ipc}.cpp.o "$ob"/{link_frame,net_url,core_json,lib_util}.cpp.o "$eqo")
        pool binary "$dir/funeos-svcsig" "$cxx" "$@" "$ob/tools_svcsig.cpp.o" "${svo[@]}" "${sobj0[@]}" "${mobj0[@]}" \
            -Wl,--gc-sections
        [[ $dir == "$host" ]] && pool binary "$dir/funeos-svcsig-test" "$cxx" "$@" "$ob/tools_svcsig.cpp.o" "${svo[@]}" \
            "${sobj1[@]}" "${mobj1[@]}" -Wl,--gc-sections
        local xarch=()
        [[ $dir == "$host" ]] || xarch=(-march=mips32r2)
        pool binary "$dir/funeos-svcexe" "$cc" -O2 -Wall -static "${xarch[@]}" "$here/tools/svcexe.c"
    fi
    pool binary "$dir/funeos-mipbench" "$cxx" "$@" "$ob/tools_mipbench.cpp.o" "$ob"/gfx_{backdrop,canvas,compose,mip,present,warp}.cpp.o \
        "$ob/core_curves.cpp.o" -lpthread
    pool binary "$dir/funeos-wdt" "$cxx" "$@" "$ob/tools_wdt.cpp.o"
    drain
    if [[ $testkey == 0 ]]; then
        python3 "$here/sig/keys.py" --absent "$repo/build/sign" "$dir/funeos" "$dir/funeos-fwsig"
        [[ $dir == "$host" ]] && python3 "$here/sig/keys.py" --absent "$repo/build/sign" "$dir/funeos-fwsig-test" 2> /dev/null &&
            { echo "build.sh: $dir/funeos-fwsig-test carries no test key" >&2; return 1; }
        if ((net)); then
            python3 "$here/sig/keys.py" --absent "$repo/build/sign" "$dir/funeos-svcsig"
            [[ $dir == "$host" ]] &&
                python3 "$here/sig/keys.py" --absent "$repo/build/sign" "$dir/funeos-svcsig-test" 2> /dev/null &&
                { echo "build.sh: $dir/funeos-svcsig-test carries no test key" >&2; return 1; }
        fi
    fi
    return 0
}

bt_out=${FUNEOS_BT_OUT:-$here/bt/out}

dbus_for() {
    dbus_dir=$1
    [[ -f $dbus_dir/lib/libdbus-1.a ]] ||
        { echo "build.sh: no libdbus in $dbus_dir, run player/bt/build.sh" >&2; exit 1; }
    dbus_inc=(-I"$dbus_dir/include/dbus-1.0" -I"$dbus_dir/lib/dbus-1.0/include")
}

build_host() {
    audio "$htarget"
    dbus_for "$bt_out/host"
    compile g++ "$host" "" "${san[@]}" "${dbus_inc[@]}"
    echo "build.sh: $host/funeos"
}

build_mips() {
    toolchain
    local bin=$cache/$tc_name/bin
    audio mips
    dbus_for "$bt_out/sysroot/usr"
    compile "$bin/mipsel-linux-g++" "$out/mips" "-Wl,-T,$here/audio/src/rt.ld -Wl,-Map,$out/mips/funeos.map" \
        -march=mips32r2 -static -DFD_ALSA -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache "${dbus_inc[@]}"
    python3 "$here/audio/tests/rtcheck.py" "$aout/mips/rt-probe.map" "$out/mips/funeos.map"
    "$bin/mipsel-linux-strip" "$out/mips/funeos" "$out/mips/funeos-test" "$out/mips/funeos-gen" \
        "$out/mips/funeos-btcheck" "$out/mips/funeos-bipcheck" "$out/mips/funeos-fbprobe" "$out/mips/funeos-fbband" \
        "$out/mips/funeos-fbmsg" "$out/mips/funeos-fblogo" "$out/mips/funeos-fatck" "$out/mips/funeos-fatls" "$out/mips/funeos-gfxbench" \
        "$out/mips/funeos-fwsig" \
        "$out/mips/funeos-flipprobe" "$out/mips/funeos-tornprobe" "$out/mips/funeos-wdt" "$out/mips/funeos-render"
    ((net)) && "$bin/mipsel-linux-strip" "$out/mips/funeos-svcprobe" "$out/mips/funeos-svcsig" "$out/mips/funeos-svcexe" \
        "$out/mips/funeos-svcdemo"
    local outs
    mapfile -t outs < <(find "$out/mips" -maxdepth 1 -type f -name 'funeos*' ! -name '*.map' | sort)
    repro_check "$repo" "$cache" "$out" "$bt_out" -- "${outs[@]}"
    echo "build.sh: $out/mips/funeos $(stat -c %s "$out/mips/funeos") bytes"
}

fixtures() {
    local stamp tv
    tv=$("$here/tests/toolver.sh")
    stamp=$( (cat "$here/tests/fixtures.sh"; echo "$tv") | sha256sum | cut -c1-16)
    if [[ ! -f $out/fixtures/.stamp || $(cat "$out/fixtures/.stamp") != "$stamp" ]]; then
        "$here/tests/fixtures.sh" "$out/fixtures"
        echo "$stamp" > "$out/fixtures/.stamp"
    fi
    stamp=$( (cat "$here/tests/fatfix.sh" "$here/tests/fatfix.py"; echo "$tv") | sha256sum | cut -c1-16)
    if [[ ! -f $out/fixtures/fat/.stamp || $(cat "$out/fixtures/fat/.stamp") != "$stamp" ]]; then
        "$here/tests/fatfix.sh" "$out/fixtures/fat"
        echo "$stamp" > "$out/fixtures/fat/.stamp"
    fi
    stamp=$(sha256sum "$here/tests/photofix.sh" | cut -c1-16)
    if [[ ! -f $out/fixtures/render/.stamp || $(cat "$out/fixtures/render/.stamp") != "$stamp" ]]; then
        "$here/tests/photofix.sh" "$out/fixtures/render" "$cache"
        echo "$stamp" > "$out/fixtures/render/.stamp"
    fi
    ((net)) || return 0
    stamp=$( (cat "$here/tests/netfix.sh" "$here/net/funeos_net_mbedtls.h" "$here/net/mbedtls_alt.c" "$repo/build/lib/cacerts.sh"
        echo "$tv") | sha256sum | cut -c1-16)
    if [[ ! -f $out/fixtures/net/.stamp || $(cat "$out/fixtures/net/.stamp") != "$stamp" ]]; then
        "$here/tests/netfix.sh" "$out/fixtures/net" "$mbt_dir" "$here/net/funeos_net_mbedtls.h"
        echo "$stamp" > "$out/fixtures/net/.stamp"
    fi
}

suite() {
    local t=$1 d=$tests_dir/$1 rc=0
    mkdir -p "$d"
    env "${senv[@]}" TMPDIR="$d" FUNEOS_TEST_SUITE="$t" FUNEOS_TEST_DBUS="$bt_out/host/bin/dbus-daemon" timeout -k 10 "$suite_secs" \
        "$host/funeos-test" "$tokens" "$out/fonts" "$fall" "$out/fixtures" "$here/link" > "$d.log" 2>&1 || rc=$?
    echo "$rc" > "$d.rc"
}

run_tests() {
    fixtures
    "$here/tests/cardwrite.sh"
    "$here/tests/rulesid.sh"
    local names t sum list rc n=0 f=0 bad=()
    guard
    [[ -x $host/funeos-test ]] || { echo "build.sh: no $host/funeos-test, run build.sh host" >&2; return 1; }
    list=$(env "${senv[@]}" FUNEOS_TEST_SUITE=list "$host/funeos-test") ||
        { echo "build.sh: funeos-test list failed" >&2; return 1; }
    [[ -n $list ]] || { echo "build.sh: funeos-test lists no suites" >&2; return 1; }
    mapfile -t names <<<"$list"
    if [[ -n $only ]]; then
        [[ $only == list ]] && { printf '%s\n' "${names[@]}"; return 0; }
        [[ " ${names[*]} " == *" $only "* ]] || { echo "build.sh: FUNEOS_TEST_SUITE $only names no suite" >&2; return 1; }
        names=("$only")
    fi
    rm -rf "$tests_dir"
    for t in "${names[@]}"; do
        pool suite "$t"
    done
    drain
    for t in "${names[@]}"; do
        grep -vE '^(PASS|FAIL): [0-9]+ checks' "$tests_dir/$t.log" || true
        sum=$(grep -E '^(PASS|FAIL): [0-9]+ checks, [0-9]+ failed$' "$tests_dir/$t.log" | tail -n 1) || true
        if [[ -z $sum || $(cat "$tests_dir/$t.rc") != 0 ]]; then
            bad+=("$t")
        fi
        [[ $sum =~ ([0-9]+)\ checks,\ ([0-9]+)\ failed ]] && n=$((n + BASH_REMATCH[1])) f=$((f + BASH_REMATCH[2]))
    done
    for t in "${bad[@]}"; do
        rc=$(cat "$tests_dir/$t.rc")
        if ((rc == 124)); then
            echo "build.sh: suite $t hung, killed after $suite_secs s (FUNEOS_TEST_SUITE_SECS), log $tests_dir/$t.log" >&2
        else
            echo "build.sh: suite $t failed, exit $rc, log $tests_dir/$t.log" >&2
        fi
        grep -E '^FAIL' "$tests_dir/$t.log" >&2 || tail -n 20 "$tests_dir/$t.log" >&2
    done
    if ((${#bad[@]} == 0 && f == 0 && n > 0)); then
        echo "PASS: $n checks, $f failed"
    else
        echo "FAIL: $n checks, $f failed"
        return 1
    fi
}

demo() {
    rm -rf "$out/demo"
    mkdir -p "$out/demo"
    "$out/host/funeos-gen" "$out/demo/root" 40 4 8 "$out/fixtures/img/cover600.jpg" > /dev/null
    cp -a "$out/fixtures/lib/." "$out/demo/root/"
    local r=$out/demo/root
    (cd "$r" && find . -name '*.flac' | sort | sed -n 1,12p | sed 's|^\./||') > "$r/Road Trip.m3u8"
    { printf '#EXTM3U\n'; (cd "$r" && find . -name '*.mp3' | sort | sed -n 1,3p | sed "s|^\./|$r/|"); printf 'gone/track.flac\n'; } \
        > "$r/A Playlist Name Long Enough To Clip At The Edge.m3u"
    (cd "$r" && find . -name '*.mp3' | sort | sed -n 4,6p | sed 's|^\./||') > "$r/旅の歌.m3u8"
    mkdir -p "$r/Playlists" "$r/EQ"
    { printf '#EXTM3U\n'; (cd "$r" && find . -name '*.flac' | sort | sed -n 20,24p | sed 's|^\./|../|'); } \
        > "$r/Playlists/favorites.m3u8"
    local song
    song=$(cd "$r" && find . -path '*/46 Leli 0/01 *.flac' | head -n 1)
    [[ -n $song ]] || { echo "build.sh: demo lyrics track missing" >&2; exit 1; }
    printf '[ti:demo]\n[00:00.00]Frost on the glade\n[00:05.00]Every wave sings once more\n[00:10.00]A lyric line long enough to run past the right edge\n' \
        > "$r/${song%.*}.lrc"
    mkdir -p "$r/flac/live/Encore_Sessions_Recorded_Live_In_Osaka/Bonus"
    mv "$r/flac/duo.flac" "$r/flac/live/Encore_Sessions_Recorded_Live_In_Osaka/Bonus/"
    find "$out/demo/root" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$out/demo/root" "$out/demo/data" "$out/demo" > /dev/null
    mkdir -p "$out/demo/data/eq"
    printf 'Preamp: -6.4 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\nFilter 2: ON PK Fc 2400 Hz Gain -3.2 dB Q 1.41\nFilter 3: ON HSC Fc 10000 Hz Gain 2.0 dB Q 0.70\n' \
        > "$out/demo/data/eq/Demo Headphone.txt"
    echo 72 > "$out/demo/battery"
    echo 8 > "$out/demo/battery-low"
    echo 100 > "$out/demo/battery-full"
}

demo_cue() {
    rm -rf "$out/demo-cue"
    cp -a "$out/demo" "$out/demo-cue"
    local r=$out/demo-cue/root
    mkdir -p "$r/cue"
    cp "$out/fixtures/cue/long.flac" "$r/cue/"
    printf 'FILE "long.flac" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nINDEX 01 00:01:00\nTRACK 03 AUDIO\nINDEX 01 00:03:00\nTRACK 04 AUDIO\nINDEX 01 00:05:00\n' \
        > "$r/cue/long.cue"
    find "$r" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$r" "$out/demo-cue/data" "$out/demo-cue" > /dev/null
}

demo_large() {
    local d
    for d in demo demo-props demo-big demo-cue demo-group; do
        rm -rf "$out/$d-large"
        cp -a "$out/$d" "$out/$d-large"
        echo size=large > "$out/$d-large/data/settings.ini"
    done
}

demo_big() {
    rm -rf "$out/demo-big"
    mkdir -p "$out/demo-big"
    "$out/host/funeos-gen" "$out/demo-big/root" 1 1 11120 > /dev/null
    find "$out/demo-big/root" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$out/demo-big/root" "$out/demo-big/data" "$out/demo-big" > /dev/null
}

demo_group() {
    rm -rf "$out/demo-group"
    mkdir -p "$out/demo-group"
    cp -a "$out/fixtures/group" "$out/demo-group/root"
    find "$out/demo-group/root" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$out/demo-group/root" "$out/demo-group/data" "$out/demo-group" > /dev/null
}

demo_props() {
    rm -rf "$out/demo-props"
    cp -a "$out/demo" "$out/demo-props"
    mkdir -p "$out/demo-props/root/dsd"
    cp "$out/fixtures/hires/tagged.dsf" "$out/demo-props/root/dsd/"
    find "$out/demo-props/root" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$out/demo-props/root" "$out/demo-props/data" "$out/demo-props" > /dev/null
}

shot_list=(home home:full home:full:off qp:150 qp:1000 qp:1000:empty qp:1000:long qp:1000:many:20 qpx:200 qpx:1000 qpbar:16 qpbar:200 qpbar:1000 hub hub:albums
    hub:songs hub:songs:9 hub:songs:9:play hub:albums:5 hub:genres hub:genres:2 hub:playlists hub:playlists:1 hub:folders hub:folders:3
    hub:artists:play hub:albums:play hub:genres:play hub:playlists:play hub:folders:play
    folders:500:flac folders:500:flac:2 folders:500:flac:2:play folders:500:flac+live folders:500:flac+live+Encore_Sessions_Recorded_Live_In_Osaka+Bonus
    t5:300:folders sheet:500:folders scan:0 scan:1
    scan:12873:albums t5:100 t5:250 t5:450 t5:700 t5:1500
    t5:300:songs t5artist:150 t5artist:500 artist:150 artist:450 artist:2500 artist:2500:1:4 artist:2500:1:5:songs artist:2500:1:5:songs:play
    artist:2500:@An_Artist_Name_Long_Enough_To_Clip_At_The_Right_Edge artistx:150 added:500 artistx:500 album:2500
    album:2500:2:7 album:2500:2:2:play album:2500:@テスト盤 album:2500:@Chunks album:6000:@Venvensa_Soven:0:play:0
    album:6000:@Venvensa_Soven:0:play:31 album:6000:@Venvensa_Soven:0:play:63 album:6000:@Venvensa_Soven:0:play:67
    album:6000:@Venvensa_Soven:0:play:89 album:6000:@Venvensa_Soven:0:play:115 album:6000:@Venvensa_Soven:0:play:215
    album:6000:@Venvensa_Soven:4:play:200
    album:6000:@0_Long_Album_Title_Clipped_At_The_Tile_Width:0:play albumx:500 fling:songs:150
    fling:songs:900 t2:100 t2:300 t2:450 t2:600 t4:100 t4:200 t4:400 t12:150 t12:500 sheet:500:artist
    sheet:500:album sheet:500:albums sheet:500:qp sheet:500:qplong sheet:500:songs sheet:500:genres
    sheet:500:playlists hold:300 hold:600 t13:120 t13:400
    t13x:80 t14:150:albums t14:500:albums t14:500:songs t14x:120:albums np np:1000:4 np:7000 nptitle:1000 npswap:100
    npswap:250 fav:500 fav:500:tap fav:500:off fav:500:card np:1000:1:low queue:150 queue:1500 queue:2500:7 queuex:150 queuex:500 queuesheet:500:3
    queuesheet:500:0 queuesheet:500:1 t8:150:4 t9:250:4 t9:700:4 vol:300 vol:3000 vol:300:home usbdialog:150
    usbdialog:500 storage:500 storage:500:leave storage:500:poweroff storage:500:working storage:500:working:card
    mount:500:wait mount:500:repair mount:500:scannew mount:500:checkcard mount:500:scannew+vol mount:500:scannew:99999
    rescan:500 rescan:500:1 rescan:500:99999 rescan:500+vol rescan:500:end rescan:500:fail rescan:500:nocard settings:500:scanning
    mount:64:bootknown mount:500:bootknown mount:600:bootapply mount:64:bootnew
    poweroff:500 poweroff:500:update poweroff:500:battery poweroff:500:wait poweroff:500:abandon
    note:500:0 note:500:1 note:500:2 note:500:3
    note:500:4 note:500:7 lowbatt:500 powerusb:500 toast:150 toast:2000 eqmissing:1000 settings:500 settings:500:8 settings:500:bottom
    settings:120:edit settings:500:edit settings:500:edit:2 settings:500:accent settings:500:editkey:volume
    settings:500:editkey:usbmode settings:500:editkey:saver settings:500:editkey:screenoff
    settings:500:editkey:idle settings:500:editkey:sleep settings:500:editkey:lockknob settings:500:editkey:offkeys
    settings:500:editkey:remote settings:500:editkey:playthrough settings:500:editkey:playthrough:1
    settings:500:editkey:playthrough:2 settings:500:editkey:maxvolume settings:500:editkey:poweron:1
    settings:500:editkey:balance settings:500:editkey:balance:7 settings:500:editkey:balance:20
    settings:500:editkey:filter:1 settings:500:editkey:filter:2 settings:500:editkey:filter:3
    settings:500:editkey:filter:4 settings:500:editkey:filter:5 settings:500:editkey:filter:6
    settings:500:editkey:filter:7 settings:500:editkey:replaygain settings:500:editkey:replaygain:1
    settings:500:editkey:replaygain:2 settings:500:editkey:crossfade settings:500:editkey:crossfade:2
    settings:500:editkey:crossfade:4 settings:500:editkey:crossfeed settings:500:editkey:crossfeed:1
    settings:500:editkey:crossfeed:2 settings:500:editkey:crossfeed:3 settings:500:editkey:tube settings:500:editkey:tube:1
    settings:500:editkey:tube:2 settings:500:editkey:tube:3 settings:500:editkey:width settings:500:editkey:width:1
    settings:500:editkey:resume settings:500:editkey:resume:1
    settings:500:editkey:autonp settings:500:editkey:autonp:1 settings:500:editkey:clock:1 settings:500:editkey:percent:1
    settings:500:editkey:quickplay:1 settings:500:editkey:artistphoto:1 settings:500:editkey:brightness
    settings:500:editkey:brightness:2
    settings:500:editkey:phoneapp settings:500:editkey:sleep45 settings:500:editkey:sleep999
    settings:1200:scrobble settings:500:editkey:scrobble settings:500:editkey:scrobble:1
    clock:1000 clock:1000:12h clock:1000:percent clock:1000:12h:percent clock:1000:off:percent clock:1000:old
    clock:1000:album clock:1000:vol clock:1000:percent:vol clock:1000:album:vol clock:1000:album:percent:vol
    settings:500:editkey:statvol:1 clock:500:saver clock:500:saver:12h clock:500:saver:old settings:500:sleep settings:500:idle
    settings:500:format settings:500:format:confirm settings:500:format:unread settings:500:format:screen
    settings:500:format:done settings:500:format:fail settings:500:check settings:500:check:confirm
    settings:500:check:checking note:500:8 note:500:9 note:500:10 note:500:11
    settings:500:offkeys settings:110:folders settings:500:export settings:500:importsheet settings:500:importconfirm
    settings:500:imported
    home:full:slide:50 home:full:slideup:50
    settings:500:folders settings:500:about settings:500:clock settings:500:type:sheet settings:500:type:year
    settings:500:type:minute settings:500:type:day settings:500:type:hour12 settings:500:about:full
    settings:500:about:checking settings:500:about:long settings:500:clock:edit settings:500:clock:tapstep settings:500:type:return
    settings:500:update settings:500:updated settings:500:updated:0 settings:500:updated:2 settings:500:updated:3
    settings:500:updatefail:0 settings:500:updatefail:1 settings:500:updatefail:2 settings:500:updatefail:3
    settings:1200:pivot:1 settings:1200:pivot:2 settings:1200:pivot:3 settings:1200:pivot:4 settings:1200:pivot:5 settings:500:focus:eareq eq:500:correction eq:500:headroom eq:500:peak eq:500:peakzero eq:500:peakedit
    bteq:500:stage bteq:500:headphones:correction
    settings:150:pivot:1 settings:450:pivot:1 settings:500:autobt playlists:500 playlists:500:1 playlists:500:2 playlists:500:none playlists:500:3 playlists:500:sheet
    playlists:500:play artist:2500:1:play
    history:500 history:500:3 history:500:3:play history:500:empty history:500:empty:new history:150:t5 history:500:new history:500:new:play history:500:sheet
    hub:500:empty:artists hub:500:empty:albums hub:500:empty:songs hub:500:empty:genres hub:500:empty:folders queue:500:empty
    plview:500:empty eq:500
    eq:500:custom eq:500:pick eq:500:modepick eq:500:band eq:500:type eq:500:typestep eq:500:edit eq:500:file eq:150:t5 eq:500:graphic eq:500:gband
    eq:500:gtop eq:500:gpreset eq:500:bands eq:500:addband eq:500:fullbands eq:500:save eq:500:saved eq:500:delete
    eq:500:gsave eq:500:gnamed eq:500:rename eq:500:renamed eq:500:taken eq:500:import eq:500:importing eq:500:imported
    eq:500:gimport eq:500:export
    eqkbd:500:sheet eqkbd:500:preamp eqkbd:500:freq
    eqkbd:500:freqtyped eqkbd:500:gain eqkbd:500:q eqkbd:500:refused eqkbd:500:offgrid eqkbd:500:graphic eqkbd:500:wide
    saver:200 saver:500 saver:200:dim saver:500:dim
    saver:500:toast saver:500:dialog saver:500:phone saver:500:phone:long saver:500:phone:art bt:500:phone bt:500:phone:active bt:500:phone:active:ccw bt:500:phone:long:active
    bt:500:phone:last bt:500:phone:none bt:500:phone:headphones bt:500:phone:off bt:500:phone:switch bt:500:pairing:none
    bt:500:pairing:open bt:500:pairing:off bt:400:pairing:pulse bt:500:pairing:none:companion
    bt:500:pairing:open:companion bt:400:pairing:pulse:companion bt:500:headphones:headphones
    bt:500:headphones:headphones:active bt:500:headphones:headphones:open bt:500:headphones:headphones:many
    bt:500:headphones:headphones:empty bt:500:headphones:headphones:row bt:500:headphones:headphones:open:found
    bt:500:headphones:headphones:open:foundmany bt:500:headphones:headphones:open:found:long
    bt:500:headphones:headphones:open:found:pairing bt:500:headphones:headphones:open:found:failed
    bt:500:headphones:headphones:open:empty bt:500:headphones:off bt:150:headphones:t5 bt:500:headphones:headphones:idle
    bt:450:pairing:t5 bt:500:phone:start bt:500:phone:start:long btsheet:500 btnp:1000 btnp:1000:nodur btnp:1000:art btnp:1000:artother
    btnp:1000:long btnp:1000:paused:shuffle:one btnp:1000:paused:nostream:art btvar:150:in btvar:450:in btvar:200:out
    btvar:600:out bttoast:150
    bttoast:2000 btwrong:1000 btguard:500 btguard:500:headphones bteq:500 bteq:500:custom bteq:500:file bteq:500:band
    bteq:500:edit bteq:500:goff bteq:500:graphic bteq:150:t5 bteq:500:headphones bteq:500:headphones:edit
    bteq:500:headphones:band bteq:500:headphones:graphic bteq:500:saved bteq:500:delete bteq:500:rename bteq:500:type
    bthome:500 bthome:500:open bthome:500:headphones:open:idle bthome:500:off bthome:500:long btvol:300
    bt:500:settings bt:500:settings:edit bt:500:settings:pending:aptx bt:500:settings:headphones bt:500:settings:headphones:edit
    bt:500:settings:bluetooth:off bt:500:settings:bluetooth:edit
    bt:500:settings:headphones:ldac seek:500 seek:500:200
    btpair:500:idle btpair:500:open btpair:500:code btpair:500:paired btpair:500:connected btpair:500:off
    btpair:500:refused btpair:500:ask
    bt:500:phone:last:tap bt:500:phone:two bt:500:phone:two:active bt:500:phone:two:other bt:500:phone:two:row
    bt:500:phone:phones:active bt:500:phone:two:waits bt:500:phone:two:pickagain bt:500:phone:two:rowsheet bt:500:pairing:two:open:code
    bt:500:pairing:two:open:nocode bt:500:pairing:two:open:refused pledit:500:pick pledit:500:many pledit:500:new pledit:500:sheet pledit:500:delete plview:500 plview:500:play
    plview:500:sheet plview:500:fav plview:500:fav:play songdel:500 songdel:500:sheet songdel:500:long props:500:flac props:500:mp3 props:500:dsd
    props:500:flac+live+Encore_Sessions_Recorded_Live_In_Osaka+Bonus props:500:flac:np props:500:mp3:np props:500:dsd:np
    props:500:flac+live+Encore_Sessions_Recorded_Live_In_Osaka+Bonus:np props:500:flac+live+Encore_Sessions_Recorded_Live_In_Osaka+Bonus:end bd:0 bd:0:1:off bdt7:100 bdt7:200
    bdt8:150 bdt10:600 bdt10:1400 abl:500:sheet abl:500:one abl:500:long abl:500:bt abl:500:ok abl:500:wrong
    abl:500:stale abl:500:notfound abl:500:refused abl:500:busy abl:500:timeout abl:500:closed apk:500:photo
    apk:500:photoold apk:500:pickonly apk:500:bt apk:500:shown apk:500:posted apk:500:refused apk:500:busy
    apk:500:timeout apk:500:closed apk:500:one apk:500:multi apk:500:artists apk:500:asking)

kb_list=(kb:500:empty kb:500:text kb:500:long kb:500:pass kb:500:passhidden kb:500:passshort kb:500:shift kb:500:lock
    kb:500:symbols kb:500:sympetal kb:500:kana kb:500:kanapetal kb:500:petal:7:tap kb:500:petal:7:left kb:500:petal:7:up kb:500:petal:7:right
    kb:500:petal:7:down kb:500:petal:1:up kb:500:petal:3:left kb:500:petal:9:right kb:500:knob kb:500:knobpetal
    kb:500:discard kb:500:paircode kb:500:usb kb:500:refused kb:500:row kb:500:devecho kb:500:petal:7:left:lime
    kb:500:petal:7:left:yellow kb:500:lock:lime)
shot_list+=(settings:500:priority:bluetooth settings:500:priority:headphones settings:500:editkey:priority
    settings:500:editkey:priority:3)
[[ $board != v1 ]] && shot_list+=(settings:500:priority:newest settings:500:editkey:priority:1 btwired:1000 btwired:2500
    bt:500:headphones:headphones:idle:jackin bt:500:headphones:headphones:jackin)
[[ $board != ap80 ]] && shot_list+=(settings:500:bootlogo:row settings:500:editkey:bootlogo
    settings:500:bootlogo:pictures settings:500:bootlogo:nopictures settings:500:bootlogo:land
    settings:500:bootlogo:port settings:500:bootlogo:confirm settings:500:bootlogo:reset)
shot_list+=("${kb_list[@]}")
search_list=(search:500:tile search:500:kb search:500:kblong search:500:kana search:500:artists search:500:albums
    search:500:songs search:500:empty search:500:long search:500:longalbums search:500:longq search:500:sheet search:500:sheetend
    search:500:play search:500:playalbums)
shot_list+=("${search_list[@]}")
card_list=(nocard:500:artists nocard:500:albums nocard:500:songs nocard:500:genres nocard:500:playlists
    nocard:500:folders cardbad:500:artists cardbad:500:albums cardbad:500:songs nocard:500:qp nocard:500:queue
    nocard:500:plpage nocard:500:history cardbad:500:history)
shot_list+=("${card_list[@]}")

wifi_list=(wifi:500:row wifi:500:starting wifi:500:scanning wifi:500:none wifi:500:list wifi:500:connecting wifi:500:wrong
    wifi:500:notconn wifi:500:noaddr wifi:500:disconnected wifi:500:other wifi:500:saved wifi:500:info wifi:500:sheet
    wifi:500:forget wifi:500:unavailable wifi:500:failed wifi:500:kb wifi:500:security wifi:1000:np wifi:500:txt
    wifi:500:txtone wifi:500:txtbad wifi:500:txtfail)
[[ $board == ap80 ]] && shot_list+=(settings:500:editkey:codec)
[[ $board == v1 ]] && shot_list+=(settings:500:editkey:led settings:500:editkey:dsdoutput settings:500:editkey:dre settings:500:editkey:dre:1 settings:500:editkey:gain
    settings:500:editkey:gain:1 settings:500:editkey:size
    settings:500:editkey:size:1 nav:500:home nav:500:hub nav:500:grid nav:500:quickplay nav:500:letter nav:500:jump
    nav:500:settings nav:500:settingsedit nav:500:sheet nav:500:dialog nav:500:eqedit nav:500:power nav:500:storage
    nav:500:volhold hub:songs:1100 settings:1200:pivot:4:sleepflag settings:500:editkey:whenidle
    settings:500:editkey:whenidle:2 settings:1200:pivot:4:chargeon settings:500:editkey:chargelimit
    nav:500:power:sleepflag settings:500:editkey:usbmode:1 settings:500:editkey:usbmodemtp
    note:500:13 "${wifi_list[@]}")
[[ $board == r1 ]] && shot_list+=(settings:500:editkey:led settings:500:editkey:dsdoutput settings:500:editkey:size
    settings:500:editkey:size:1 "${wifi_list[@]}")

rate_list=(settings:500:rate:44100:pcm settings:500:rate:352800:dop settings:500:rate:705600:dop settings:500:rate:384000:pcm
    settings:500:rate:768000:pcm settings:500:rate:705600:dop:unf settings:500:rate:44100:pcm:unf)
row_list=(settings:500:row:btnp settings:500:row:eq settings:500:row:sleep999 settings:500:row:sleep9)
shot_list+=("${row_list[@]}")
[[ $board == ap80 ]] && shot_list+=(settings:500:rate:352800:pcm)
[[ $board == v1 ]] && shot_list+=("${rate_list[@]}" settings:150:rate:705600:dop:swap settings:450:rate:705600:dop:swap)
[[ $board == v1 || $board == r1 ]] && shot_list+=(jump:500:top jump:500:mid jump:500:end jump:500:exit folders:500::jump)
[[ $board == v1 || $board == r1 ]] && shot_list+=(toast:500:press)
[[ $board == v1 || $board == r1 ]] && shot_list+=(vol:300:max30 clock:1000:vol:max30 settings:500:editkey:maxvolume:max30
    settings:500:editkey:poweron:1:max30)
[[ $board == v1 ]] && shot_list+=(suspendbt:0 suspendbt:0:phone)
[[ $board == r1 ]] && shot_list+=("${rate_list[@]}")

lymode_list=(lymode:1000:short lymode:1000:long lymode:1000:cjk lymode:1000:accent lymode:1000:before lymode:1000:none
    lymode:1000:idtag lymode:1000:pending lymode:1000:plain settings:500:editkey:saverlyrics:1
    settings:500:editkey:saverdrift:1)
lydim_list=(lydim:1000:short lydim:1000:plain lydim:1000:t10 lydim:40:enter lydim:40:leave lydim:1000:short:off
    lydim:1000:short:none lydim:1000:short:white lydim:1000:short:hi lydim:1000:long:hi)
lyfade_list=(lyfade:150:back:100 lyfade:500:key:380)
lycue_list=(lycue:1000:start lycue:1000:middle lycue:1000:end lycue:1000:empty lycue:1000:saver)
lyslide_list=(lyslide:50:short lyslide:50:long4 lyslide:50:fromlong lyslide:50:first lyslide:50:cjk lyslide:50:cue
    lyslide:50:oneto2 lyslide:50:line01 lyslide:50:twoto2 lyslide:50:first2 lyslide:50:partfit
    lyslide:400:short)
lyoff_list=(lyoff:1000:sheet lyoff:1000:edit lyoff:1000:minus lyoff:1000:plus lyoff:500:kbd lyoff:500:refused
    lyoff:1000:typed)
shot_list+=("${lymode_list[@]}" "${lydim_list[@]}" "${lyfade_list[@]}" lysaver:1000:short lysaver:1000:long lysaver:1000:cjk
    "${lycue_list[@]}" "${lyslide_list[@]}" "${lyoff_list[@]}")
lyind_list=(lyind:1000:short lyind:1000:longtitle lyind:1000:longnext lyind:1000:nonext lyind:1000:pending
    lyind:1000:plain lyind:1000:none lyind:1000:idle lyind:1000:mode lyind:1000:bt lyind:1000:white
    lyind:1000:fullstatus lyind:1000:fullstatus:nopct lyind:1000:fullstatus:vol
    lyind:1000:fullstatus:vol:nopct)
shot_list+=("${lyind_list[@]}")
ringpress_list=()
for r in home np0 np1 np2 npbt0 lymode1 backnp backalbum artist0 artist2 pairbt pairapp; do
    for ph in rest down held tap up; do ringpress_list+=("ringpress:0:$r:$ph"); done
done
shot_list+=("${ringpress_list[@]}")
rowpress_list=()
rowpress_items=(hubsongs hubsongsend hubalbums hubletter artistsongs artistart album queue playlists history favorites btphone
    bthead btarc btpulse home quickplay jump)
[[ $board == v1 || $board == r1 ]] && rowpress_items+=(wifi)
for r in "${rowpress_items[@]}"; do
    for ph in down held tap up; do rowpress_list+=("rowpress:0:$r:$ph"); done
done
shot_list+=("${rowpress_list[@]}")
pd_items=(bt sleep dim bright prev play next track)
[[ $board == v1 ]] && pd_items+=(wifi gain)
[[ $board == r1 ]] && pd_items+=(wifi)
pd_list=(pulldown:100 pulldown:500 pulldown:500:home pulldown:500:bt pulldown:500:sleep)
[[ $board == v1 || $board == r1 ]] && pd_list+=(pulldown:500:wifi)
for r in "${pd_items[@]}"; do pd_list+=("pulldown:500:press:$r"); done
shot_list+=("${pd_list[@]}")
usbdac_list=(usbdac:500:host:none usbdac:500:host:connected usbdac:500:host:active usbdac:500:host:active:384000
    usbdac:500:host:dop usbdac:500:host:failed usbdac:500:host:guard usbdac:500:pull:guard usbdac:500:eq usbdac:500:eq:edit)
[[ $board == v1 || $board == r1 ]] && usbdac_list+=(usbdac:500:settings usbdac:500:settings:gain
    usbdac:500:settings:feedback)
[[ $board == v1 ]] && usbdac_list+=(usbdac:500:settings:output usbdac:500:settings:output:bt
    usbdac:500:settings:output:np usbdac:500:settings:output:sheet usbdac:500:settings:output:sheet2)
shot_list+=("${usbdac_list[@]}")
stream_list=(stream:1000:rest stream:600:end stream:1500:page stream:150:press stream:0:fling stream:16:fling
    stream:33:fling stream:50:fling stream:66:fling stream:100:fling stream:200:fling stream:600:fling stream:0:flingback
    stream:33:flingback stream:100:flingback stream:600:flingback stream:33:toastfling stream:500:saver)
[[ $board == v1 ]] && shot_list+=("${stream_list[@]}")
rowpress_large=()
[[ $board == v1 ]] && for r in hubsongs hubsongsend artistsongs album queue playlists history favorites btphone bthead btarc btpulse \
    wifi; do
    for ph in down held tap up; do rowpress_large+=("rowpress:0:$r:$ph"); done
done

large_list=()
[[ $board == v1 ]] && large_list=(home qp:1000 hub hub:albums hub:songs hub:songs:9 hub:songs:1100 hub:genres hub:genres:2
    hub:playlists hub:playlists:1 hub:folders hub:folders:3 folders:500:flac folders:500::jump
    hub:artists:play hub:albums:play hub:genres:play hub:playlists:play hub:folders:play playlists:500:play
    artist:2500:1:play history:500:new:play
    folders:500:flac+live+Encore_Sessions_Recorded_Live_In_Osaka+Bonus sheet:500:folders t5:450 artist:450
    artist:2500:1:5:songs artist:2500:@An_Artist_Name_Long_Enough_To_Clip_At_The_Right_Edge album:2500 album:2500:2:7
    album:6000:@Venvensa_Soven:0:play:0 album:6000:@Venvensa_Soven:0:play:115 album:6000:@Venvensa_Soven:4:play:200
    album:6000:@0_Long_Album_Title_Clipped_At_The_Tile_Width:0:play np np:1000:4 fav:500 queue:1500 queue:2500:7
    queuesheet:500:3 sheet:500:artist sheet:500:album sheet:500:songs sheet:500:playlists sheet:500:qplong t13:400
    usbdialog:500 storage:500 storage:500:leave storage:500:poweroff storage:500:working storage:500:working:card
    mount:500:wait mount:500:repair mount:500:scannew mount:500:checkcard mount:500:scannew+vol mount:500:scannew:99999
    rescan:500 rescan:500:1 rescan:500:99999 rescan:500+vol rescan:500:end rescan:500:fail rescan:500:nocard settings:500:scanning
    poweroff:500 poweroff:500:update poweroff:500:battery poweroff:500:wait poweroff:500:abandon
    toast:2000 vol:3000 settings:500 settings:500:8
    settings:500:bottom settings:500:edit settings:1200:pivot:1 settings:500:focus:eareq eq:500:correction eq:500:headroom eq:500:peak eq:500:peakzero eq:500:peakedit bteq:500:stage bteq:500:headphones:correction settings:1200:pivot:2 settings:1200:pivot:3 settings:1200:pivot:4
    settings:1200:pivot:5 settings:1200:pivot:4:sleepflag settings:500:editkey:whenidle settings:500:editkey:whenidle:2
    settings:1200:pivot:4:chargeon settings:500:editkey:chargelimit
    settings:500:editkey:usbmode settings:500:editkey:usbmode:1 settings:500:editkey:usbmodemtp note:500:13
    settings:500:autobt settings:1200:scrobble settings:500:editkey:scrobble settings:500:editkey:scrobble:1
    settings:500:editkey:size settings:500:editkey:gain settings:500:editkey:led settings:500:editkey:dsdoutput settings:500:editkey:crossfeed:3 settings:500:editkey:tube:3 settings:500:editkey:width:1 settings:500:editkey:filter:1 settings:500:focus:playthrough settings:500:focus:statvol settings:500:editkey:brightness settings:500:editkey:brightness:2
    settings:500:editkey:artistphoto:1 settings:500:format:confirm settings:500:check:confirm settings:500:check:checking bd:0 bd:0:1:off clock:1000:vol clock:1000:percent:vol
    clock:1000:album:vol clock:1000:album:percent:vol
    abl:500:sheet abl:500:one abl:500:long abl:500:ok apk:500:photo apk:500:one apk:500:multi apk:500:artists
    apk:500:shown apk:500:refused apk:500:asking
    settings:500:accent settings:500:about settings:500:folders settings:500:clock settings:500:type:sheet settings:500:type:year
    settings:500:export settings:500:importsheet settings:500:importconfirm settings:500:imported
    settings:500:type:minute settings:500:type:day settings:500:type:hour12 settings:500:about:full
    settings:500:about:checking settings:500:about:long settings:500:clock:edit settings:500:clock:tapstep settings:500:type:return
    settings:500:update settings:500:updatefail:0 settings:500:updatefail:1 settings:500:updatefail:2 playlists:500
    playlists:500:sheet scan:0 history:500 history:500:empty history:500:empty:new hub:500:empty:artists hub:500:empty:albums
    hub:500:empty:songs hub:500:empty:genres hub:500:empty:folders queue:500:empty plview:500:empty
    history:500:sheet eq:500 eq:500:pick eq:500:modepick eq:500:band eq:500:type eq:500:typestep eq:500:edit eq:500:graphic eq:500:bands eq:500:addband eq:500:fullbands eq:500:save
    eq:500:saved eq:500:delete eq:500:gsave eq:500:gnamed eq:500:rename eq:500:renamed eq:500:taken eq:500:import
    eq:500:importing eq:500:imported eq:500:gimport eq:500:export
    eqkbd:500:sheet eqkbd:500:preamp eqkbd:500:freq eqkbd:500:freqtyped eqkbd:500:gain eqkbd:500:q
    eqkbd:500:refused eqkbd:500:offgrid eqkbd:500:graphic eqkbd:500:wide saver:500 bt:500:phone:active bt:500:phone:long:active
    bt:500:pairing:none bt:500:pairing:open bt:400:pairing:pulse bt:500:pairing:none:companion
    bt:500:pairing:open:companion bt:400:pairing:pulse:companion bt:500:headphones:headphones:many bt:500:headphones:headphones:open:foundmany bteq:500 bteq:500:band
    bt:500:headphones:headphones bt:500:headphones:headphones:idle bt:500:headphones:headphones:active
    bt:500:headphones:headphones:open bt:500:headphones:headphones:open:found bt:500:headphones:headphones:open:found:failed
    bt:500:headphones:headphones:open:found:long suspendbt:0
    bteq:500:edit bteq:500:graphic bteq:500:headphones bteq:500:saved bteq:500:delete bteq:500:rename bteq:500:type bt:500:settings bt:500:settings:pending:aptx bt:500:settings:headphones:ldac bt:500:settings:edit bt:500:phone:two:active bt:500:phone:phones:active bt:500:pairing:two:open:code bt:500:pairing:two:open:nocode btpair:500:ask bttoast:2000 btguard:500 pledit:500:many pledit:500:delete songdel:500:sheet songdel:500:long plview:500
    plview:500:sheet props:500:flac props:500:flac+live+Encore_Sessions_Recorded_Live_In_Osaka+Bonus props:500:flac+live+Encore_Sessions_Recorded_Live_In_Osaka+Bonus:end nav:500:hub
    nav:500:sheet nav:500:settings nav:500:dialog kb:500:text kb:500:petal:7:left kb:500:discard kb:500:kana kb:500:kanapetal "${wifi_list[@]}")

[[ $board == v1 ]] && large_list+=("${search_list[@]}" "${lymode_list[@]}" "${lyind_list[@]}" "${lydim_list[@]}" "${lycue_list[@]}" "${lyslide_list[@]}"
    "${lyoff_list[@]}"
    "${card_list[@]}"
    "${ringpress_list[@]}" "${rowpress_large[@]}" "${pd_list[@]}" "${usbdac_list[@]}" "${rate_list[@]}" "${row_list[@]}"
    settings:150:rate:44100:pcm:swap settings:450:rate:44100:pcm:swap "${stream_list[@]}"
    settings:500:editkey:maxvolume:max30 settings:500:editkey:poweron:1:max30)
[[ $board == r1 ]] && large_list=(btguard:500)

big_list=(big-songs-9995=hub:songs:@#9997 big-songs-11110=hub:songs:@#11109 big-songs-4440=hub:songs:@#4439
    big-songs-end-play=hub:songs:@end:play big-album=album:2500:1:@end big-artist-songs=artist:2500:1:@end:songs
    big-queue=queue:1500:@end big-folder=folders:500:Sosa_Rabel_0+Auta_Raau_0:@end)
large_big_list=()
[[ $board == v1 ]] && large_big_list=(big-songs-9995=hub:songs:@#9998 big-songs-11110=hub:songs:@#11110
    big-songs-4440=hub:songs:@#4441 "${big_list[@]:3}")

group_list=(group-hub=hub:albums group-hub-mixed=hub:albums:36 group-album-mixed=album:2500:@Mixed_Bag
    group-album-parts=album:2500:@Anthology group-artist-parts=artist:2500:@Quebec:4 group-artist-parts2=artist:2500:@Quebec:5
    group-album-discart=album:2500:@Art_Discs group-album-discart2=album:2500:@Art_Discs:3
    group-album-tagdisc=album:2500:@Tagged_Discs group-album-tagdisc2=album:2500:@Tagged_Discs:3)
large_group_list=()
[[ $board == v1 ]] && large_group_list=("${group_list[@]}")
cue_list=(cue-albums-play=hub:albums:play)
large_cue_list=()
[[ $board == v1 ]] && large_cue_list=("${cue_list[@]}")
nav_list=(home=home:navon qp=qp:1000:navon hub=hub:navon hub-songs=hub:songs:9:navon hub-end=hub:songs:@end:navon
    hub-albums=hub:albums:navon album=album:2500:navon album-end=album:2500:2:@end:navon artist=artist:2500:navon
    settings=settings:500:navon settings-end=settings:500:bottom:navon display-off=navbar:500:display
    display-on=navbar:500:display:navon sheet-order=settings:500:editkey:navorder:navon
    sheet-button=settings:500:editkey:navbutton:navon sheet=sheet:500:album:navon power=navbar:500:power:navon
    search-kb=search:500:kb:navon search=search:500:songs:navon press=navbar:150:press:navon right=hub:navon:navright
    playing=hub:songs:9:play:navon glyph-np=hub:songs:9:play:navon:navnp glyph-bt=hub:navon:navbt glyph-next=hub:navon:navnext
    glyph-shuffle=hub:navon:navshuffle glyph-search=hub:navon:navsearch glyph-settings=hub:navon:navsettings
    np=np:navon np-shown=navbar:1000:reveal:navon np-lyrics=navbar:1000:lyrics:navon
    np-playing=navbar:1000:playing:navon np-queue=navbar:1000:queue:navon saver=saver:500:navon
    home-settings=navbar:500:settings home-settings-on=navbar:500:settings:navon home-live-on=navbar:500:liveon
    home-trip=navbar:500:trip)
[[ $board != ap80 ]] && nav_list+=(bt=bt:500:phone:navon np-bt=navbar:1000:bt:navon)
[[ $board == v1 ]] && nav_list+=(usbdac=usbdac:500:eq:navon)
large_nav_list=()
[[ $board == v1 ]] && large_nav_list=("${nav_list[@]}")
if [[ $board != ap80 ]]; then
    for ms in $(seq 0 40 880); do
        nav_list+=("t2-$ms=t2:$ms:navon" "t4-$ms=t4:$ms:navon" "home-$ms=navbar:$ms:home:navon")
    done
    for ms in $(seq 0 40 400); do
        nav_list+=("qp-$ms=qp:$ms:navon" "reveal-$ms=navbar:$ms:reveal:navon" "queue-$ms=navbar:$ms:queue:navon")
    done
    for ms in $(seq 3720 40 4120); do
        nav_list+=("hold-$ms=navbar:$ms:reveal:navon")
    done
fi

shot() {
    local bin=$1 file=$2 screen=$3 size=${4:-}
    local bat=$out/demo/battery d=$out/demo
    [[ $screen == *:low ]] && bat=$out/demo/battery-low
    [[ $screen == lyind:*:fullstatus* ]] && bat=$out/demo/battery-full
    local bdimg=a
    [[ $screen == lyind:*:white ]] && bdimg=white
    [[ $screen == lydim:*:white || $screen == lydim:*:hi ]] && bdimg=${screen##*:}
    local bd=$out/fixtures/img/bd${bdw}
    [[ $screen == props:* ]] && d=$out/demo-props
    [[ $screen == lycue:* || $screen == lyslide:*:cue* ]] && d=$out/demo-cue
    [[ $screen == big:* ]] && d=$out/demo-big screen=${screen#big:}
    [[ $screen == group:* ]] && d=$out/demo-group screen=${screen#group:}
    [[ $screen == cue:* ]] && d=$out/demo-cue screen=${screen#cue:}
    d=$d$size
    local art=art
    [[ $screen == bd* || $screen == abl* || $screen == lydim* || $screen == lyfade* ]] && art=art-bd
    [[ $screen == lyind:*:white ]] && art=art-white
    [[ $screen == lydim:*:none ]] && art=art-none
    [[ $screen == apk:* ]] && art=art-apk
    [[ $screen == apk:*:one || $screen == apk:*:multi || $screen == apk:*:artists ]] && art=art-apk0
    local mt rc=0
    mt=$(mktemp -d "$out/tmp/mnt.XXXXXX")
    unshare -rm sh -c 'mount -t tmpfs none "$1" || exit 1
        for e in /mnt/*; do
            case ${e##*/} in fd | up | wk) continue ;; esac
            [ -d "$e" ] || continue
            mkdir "$1/${e##*/}" && mount --rbind "$e" "$1/${e##*/}" || exit 1
        done
        mount --move "$1" /mnt && mkdir /mnt/fd /mnt/up /mnt/wk &&
        mount -t overlay overlay -o "lowerdir=$2,upperdir=/mnt/up,workdir=/mnt/wk" /mnt/fd && shift 2 && exec env "$@"' \
        shot "$mt" "$d" FUNEOS_FONTS="$out/fonts" FUNEOS_FALLBACK_DIR="$fall" FUNEOS_LIBRARY_ROOT=/mnt/fd/root \
        FUNEOS_DATA_DIR=/mnt/fd/data FUNEOS_ART_DIR="/mnt/fd/$art" FUNEOS_SHOT="$file" FUNEOS_SHOT_SCREEN="$screen" \
        FUNEOS_BATTERY="$bat" FUNEOS_SHOT_PHONE_ART="$out/fixtures/img/cover200.jpg" \
        FUNEOS_SHOT_BACKDROP="${bd}${bdimg}.jpg" FUNEOS_SHOT_BACKDROP2="${bd}b.jpg" \
        FUNEOS_SHOT_PICTURES="$out/fixtures/img" "$bin" || rc=$?
    rmdir "$mt"
    return $rc
}

shots() {
    fixtures
    demo
    demo_props
    demo_big
    demo_cue
    demo_group
    ((${#large_list[@]})) && demo_large
    rm -rf "$out/shots" "${out:?}"/tmp/mnt.*
    mkdir -p "$out/shots"
    local todo=() s
    for s in "${shot_list[@]}"; do
        todo+=("$out/shots/${s//:/-}.png|$s|")
    done
    for s in "${big_list[@]}"; do
        todo+=("$out/shots/${s%%=*}.png|big:${s#*=}|")
    done
    for s in "${large_list[@]}"; do
        todo+=("$out/shots/large-${s//:/-}.png|$s|-large")
    done
    for s in "${large_big_list[@]}"; do
        todo+=("$out/shots/large-${s%%=*}.png|big:${s#*=}|-large")
    done
    for s in "${group_list[@]}"; do
        todo+=("$out/shots/${s%%=*}.png|group:${s#*=}|")
    done
    for s in "${large_group_list[@]}"; do
        todo+=("$out/shots/large-${s%%=*}.png|group:${s#*=}|-large")
    done
    for s in "${cue_list[@]}"; do
        todo+=("$out/shots/${s%%=*}.png|cue:${s#*=}|")
    done
    for s in "${large_cue_list[@]}"; do
        todo+=("$out/shots/large-${s%%=*}.png|cue:${s#*=}|-large")
    done
    for s in "${nav_list[@]}"; do
        todo+=("$out/shots/navbar-${s%%=*}.png|${s#*=}|")
    done
    for s in "${large_nav_list[@]}"; do
        todo+=("$out/shots/large-navbar-${s%%=*}.png|${s#*=}|-large")
    done
    local running=0 failed=0 j file screen size
    for j in "${todo[@]}"; do
        IFS='|' read -r file screen size <<< "$j"
        slot shot "$out/host/funeos" "$file" "$screen" "$size"
        if ((++running >= jobs)); then
            wait -n || failed=1
            ((running--))
        fi
    done
    while ((running > 0)); do
        wait -n || failed=1
        ((running--))
    done
    ((!failed)) || { echo "build.sh: a shot failed" >&2; return 1; }
}

guard
if [[ $asan == 1 ]]; then
    case $what in
        host) deps; build_host ;;
        test) run_tests ;;
        all) deps; fixtures; (build_host); run_tests ;;
        *) echo "usage: FUNEOS_ASAN=1 build.sh [all|host|test]" >&2; exit 2 ;;
    esac
    exit 0
fi
case $what in
    host) deps; build_host ;;
    mips) deps; build_mips ;;
    test) run_tests ;;
    shots) shots ;;
    shotenv)
        "$here/tests/toolver.sh"
        (cd "$fall" && find . -type f -printf '%P\n' | sort | xargs -r -d '\n' md5sum | sed 's/^/font /') ;;
    all)
        deps
        toolchain
        audio all
        audio_built=1
        fixtures
        (build_mips) &
        mips_pid=$!
        (build_host)
        (run_tests) &
        tests_pid=$!
        (shots)
        wait "$tests_pid"
        wait "$mips_pid"
        ;;
    *) echo "usage: build.sh [all|host|mips|test|shots|shotenv|source]" >&2; exit 2 ;;
esac
