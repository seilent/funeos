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
        stock_root=$repo/work/stock/rootfs arch=mips ;;
    v1) net=1 board_flags=(-DFD_BOARD_V1 -DFD_NET=1) bdw=240 tokens=$here/ui/tokens-v1.txt out=${FUNEOS_PLAYER_OUT:-$here/out}/v1
        stock_root=$repo/work/tempotec-v1/rootfs arch=mips ;;
    r1) net=1 board_flags=(-DFD_BOARD_R1 -DFD_NET=1) bdw=480 tokens=$here/ui/tokens-r1.txt out=${FUNEOS_PLAYER_OUT:-$here/out}/r1
        stock_root=$repo/work/hiby-r1/rootfs arch=mips ;;
    a105) net=1 board_flags=(-DFD_BOARD_A105 -DFD_NET=1) bdw=720 tokens=$here/ui/tokens-a105.txt out=${FUNEOS_PLAYER_OUT:-$here/out}/a105
        stock_root= arch=a64 ;;
    pb) net=0 board_flags=(-DFD_BOARD_PB -DFD_NET=0) bdw=960 tokens=$here/ui/tokens-pb.txt out=${FUNEOS_PLAYER_OUT:-$here/out}/pb
        stock_root= arch=a64g ;;
    pbrec) net=0 board_flags=(-DFD_BOARD_PBREC -DFD_NET=0) bdw=540 tokens=$here/ui/tokens-pbrec.txt
        out=${FUNEOS_PLAYER_OUT:-$here/out}/pbrec stock_root= arch=a64 ;;
    *) echo "build.sh: BOARD $board, want ap80, v1, r1, a105, pb or pbrec" >&2; exit 2 ;;
esac
what=${1:-all}
lsmode=0
[[ $what == lists ]] && lsmode=2
[[ $what == lists-one ]] && lsmode=1
if ((lsmode == 2)); then
    for v in "${!FUNEOS_@}"; do
        [[ $v == FUNEOS_PLAYER_OUT || $v == FUNEOS_CACHE || $v == FUNEOS_BT_OUT ]] || unset "$v"
    done
fi
[[ $what != values ]] || { "$repo/build/lib/values.sh" "$board" "${board_flags[@]}"; exit 0; }
if ((lsmode == 0)) && [[ $what != arch ]]; then
    "$repo/build/lib/facts.sh" "$board"
    "$here/tools/boardifs.sh" "$here"
fi
((lsmode != 1)) || exec {lsfd}>&1 1>&2
export BOARD=$board
aout=$out/audio
[[ $board == ap80 ]] || aout=$aout/$board
bt_out=$here/bt/out
[[ $arch == mips ]] || bt_out=$here/bt/out-$arch
[[ $board == pb ]] && bt_out=$here/bt/out-pb
bt_out=${FUNEOS_BT_OUT:-$bt_out}
version=${FUNEOS_VERSION:-dev}
[[ $version =~ ^[A-Za-z0-9._+-]+$ ]] || { echo "build.sh: FUNEOS_VERSION $version, want [A-Za-z0-9._+-]" >&2; exit 2; }
rules=@rules art_rules=@artrules
if ((lsmode == 0)); then
    rules=$("$here/tools/rulesid.sh" "$here")
    art_rules=$("$here/tools/rulesid.sh" "$here" art)
fi
only=${FUNEOS_TEST_SUITE:-}
[[ $only =~ ^[a-z0-9]*$ ]] || { echo "build.sh: FUNEOS_TEST_SUITE $only, want a suite name" >&2; exit 2; }
picks=()
if [[ -n ${FUNEOS_TEST_SUITES+x} ]]; then
    [[ -z $only ]] || { echo "build.sh: FUNEOS_TEST_SUITE and FUNEOS_TEST_SUITES are both set" >&2; exit 2; }
    [[ $FUNEOS_TEST_SUITES != *$'\n'* ]] || { echo "build.sh: FUNEOS_TEST_SUITES has a newline, want names on one line" >&2; exit 2; }
    read -r -a picks <<< "$FUNEOS_TEST_SUITES"
    ((${#picks[@]})) || { echo "build.sh: FUNEOS_TEST_SUITES is empty, want suite names" >&2; exit 2; }
    for t in "${picks[@]}"; do
        [[ $t =~ ^[a-z0-9]+$ ]] || { echo "build.sh: FUNEOS_TEST_SUITES $t, want a suite name" >&2; exit 2; }
    done
    mapfile -t picks < <(printf '%s\n' "${picks[@]}" | awk '!seen[$0]++')
fi
tcases=()
if [[ -n ${FUNEOS_TEST_CASES+x} ]]; then
    [[ $FUNEOS_TEST_CASES != *$'\n'* ]] || { echo "build.sh: FUNEOS_TEST_CASES has a newline, want names on one line" >&2; exit 2; }
    read -r -a tcases <<< "$FUNEOS_TEST_CASES"
    ((${#tcases[@]})) || { echo "build.sh: FUNEOS_TEST_CASES is empty, want all or suite:case names" >&2; exit 2; }
    if [[ ${tcases[*]} != all ]]; then
        for t in "${tcases[@]}"; do
            [[ $t =~ ^[a-z0-9]+:[A-Za-z0-9_.]+$ ]] || { echo "build.sh: FUNEOS_TEST_CASES $t, want all or suite:case" >&2; exit 2; }
        done
    fi
fi
rig=${FUNEOS_TEST_A105:-none}
[[ $rig == none || $rig == gpu || $rig == cpu ]] || { echo "build.sh: FUNEOS_TEST_A105 $rig, want none, gpu or cpu" >&2; exit 2; }
[[ $rig == none || $board == a105 ]] || { echo "build.sh: FUNEOS_TEST_A105 $rig on board $board, want none" >&2; exit 2; }
shots_on=${FUNEOS_SHOTS:-1}
[[ $shots_on == 0 || $shots_on == 1 ]] || { echo "build.sh: FUNEOS_SHOTS $shots_on, want 0 or 1" >&2; exit 2; }
shot_only=()
if [[ -n ${FUNEOS_SHOT_ONLY+x} ]]; then
    [[ $FUNEOS_SHOT_ONLY != *$'\n'* ]] || { echo "build.sh: FUNEOS_SHOT_ONLY has a newline, want globs on one line" >&2; exit 2; }
    read -r -a shot_only <<< "$FUNEOS_SHOT_ONLY"
    ((${#shot_only[@]})) || { echo "build.sh: FUNEOS_SHOT_ONLY is empty, want shot name globs" >&2; exit 2; }
    for t in "${shot_only[@]}"; do
        [[ $t != *[/\(\)\|]* ]] || { echo "build.sh: FUNEOS_SHOT_ONLY $t, want a shot name glob" >&2; exit 2; }
    done
fi
asan=${FUNEOS_ASAN:-0}
tsan=${FUNEOS_TSAN:-0}
seq=$("$repo/build/sign/fwseq.sh" "$version")
testkey=${FUNEOS_SIG_TESTKEY:-0} fwtest=${FUNEOS_SIG_FWTEST:-0}
[[ $testkey == 0 || $testkey == 1 ]] || { echo "build.sh: FUNEOS_SIG_TESTKEY $testkey, want 0 or 1" >&2; exit 2; }
[[ $fwtest == 0 || $fwtest == 1 ]] || { echo "build.sh: FUNEOS_SIG_FWTEST $fwtest, want 0 or 1" >&2; exit 2; }
[[ $testkey == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] &&
    { echo "build.sh: FUNEOS_SIG_TESTKEY=1 with the release version $version" >&2; exit 2; }
[[ $fwtest == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] &&
    { echo "build.sh: FUNEOS_SIG_FWTEST=1 with the release version $version" >&2; exit 2; }
[[ $fwtest == 1 && $board != a105 ]] && { echo "build.sh: FUNEOS_SIG_FWTEST=1 on board $board, want a105" >&2; exit 2; }
[[ $fwtest == 1 && $testkey == 1 ]] && { echo "build.sh: FUNEOS_SIG_FWTEST=1 with FUNEOS_SIG_TESTKEY=1, want one" >&2; exit 2; }
trust=release
[[ $fwtest == 1 ]] && trust=fwtest
[[ $testkey == 1 ]] && trust=testkey
con=${FUNEOS_CON:-0}
[[ $con == 0 || $con == 1 ]] || { echo "build.sh: FUNEOS_CON $con, want 0 or 1" >&2; exit 2; }
[[ $con == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] &&
    { echo "build.sh: FUNEOS_CON=1 with the release version $version" >&2; exit 2; }
hooks=${FUNEOS_WEB_HOOKS:-0}
[[ $hooks == 0 || $hooks == 1 ]] || { echo "build.sh: FUNEOS_WEB_HOOKS $hooks, want 0 or 1" >&2; exit 2; }
[[ $hooks == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]] &&
    { echo "build.sh: FUNEOS_WEB_HOOKS=1 with the release version $version" >&2; exit 2; }
[[ $asan == 0 || $asan == 1 ]] || { echo "build.sh: FUNEOS_ASAN $asan, want 0 or 1" >&2; exit 2; }
[[ $tsan == 0 || $tsan == 1 ]] || { echo "build.sh: FUNEOS_TSAN $tsan, want 0 or 1" >&2; exit 2; }
[[ $asan == 1 && $tsan == 1 ]] && { echo "build.sh: FUNEOS_ASAN and FUNEOS_TSAN together" >&2; exit 2; }
unset link_only
ipcns=(unshare --user --map-current-user --ipc)
helpers=()
((net)) && helpers=("FUNEOS_SVC_DEMO=$out/host/funeos-svcdemo" "FUNEOS_SVC_TIDAL=$out/host/funeos-tidal")
[[ $board == a105 ]] && helpers+=("FUNEOS_GL_FAKE=$out/host/funeos-glfake")
host=$out/host htarget=host san=() senv=() tests_dir=$out/tmp/tests suite_def=300
if [[ $asan == 1 ]]; then
    host=$out/asan htarget=asan tests_dir=$out/tmp/asan-tests suite_def=900
    san=(-fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g -ffile-prefix-map="$repo"=.)
    senv=(FUNEOS_TEST_NO_RSS=1 "ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1}"
        "UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1:suppressions=$here/audio/tests/ubsan.supp}"
        "${helpers[@]}")
elif [[ $tsan == 1 ]]; then
    host=$out/tsan htarget=tsan tests_dir=$out/tmp/tsan-tests suite_def=2700
    san=(-fsanitize=thread -fno-omit-frame-pointer -g -ffile-prefix-map="$repo"=.)
    senv=(FUNEOS_TEST_NO_RSS=1 "TSAN_OPTIONS=${TSAN_OPTIONS:-halt_on_error=1:second_deadlock_stack=1}"
        "${helpers[@]}")
fi
suite_secs=${FUNEOS_TEST_SUITE_SECS:-$suite_def}
[[ $suite_secs =~ ^[0-9]+$ ]] && ((suite_secs > 0)) ||
    { echo "build.sh: FUNEOS_TEST_SUITE_SECS $suite_secs, want seconds above 0" >&2; exit 2; }
scene_set=
[[ $board == a105 ]] && senv+=("FUNEOS_SCENE_VERSION=$version")
[[ $board == a105 && $htarget == host ]] && scene_set=$out/funeos-scene.gls && senv+=("FUNEOS_SCENE_GL=$scene_set")
stb_url=https://raw.githubusercontent.com/nothings/stb/6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760/stb_truetype.h
stb_sha=ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab
font_url=https://github.com/microsoft/Selawik/releases/download/1.01/Selawik_Release.zip
font_sha=3f62c51e05e3b5a1e6241cf92a371f0be2ea1183aa87b30718bbd40832a8d423
ofl_url=https://raw.githubusercontent.com/microsoft/Selawik/89362e84731d1f5777fa078fd4d5ebbd339e4378/LICENSE.txt
ofl_sha=77b7c2506d4efb22e09c8ccf10159f4956eab3ef7c007fef95de136bcf45300c
. "$here/pins.sh"
jpeg_ver=2.1.5.1
jpeg_url=https://github.com/libjpeg-turbo/libjpeg-turbo/archive/refs/tags/${jpeg_ver}.tar.gz
jpeg_sha=61846251941e5791005fb7face196eec24541fce04f12570c308557529e92c75
render_rules=@renderrules
((lsmode)) || render_rules=$({ cat "$here/lib/render.cpp" "$here/lib/render.h"; echo "$jpeg_ver"; } | md5sum | cut -c1-8)
spng_ver=0.7.4
spng_url=https://github.com/randy408/libspng/archive/refs/tags/v${spng_ver}.tar.gz
spng_sha=47ec02be6c0a6323044600a9221b049f63e1953faf816903e7383d4dc4234487
zlib_ver=1.3.1
zlib_url=https://github.com/madler/zlib/releases/download/v${zlib_ver}/zlib-${zlib_ver}.tar.gz
zlib_sha=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
qr_rev=720f62bddb7226106071d4728c292cb1df519ceb
qr_url=https://raw.githubusercontent.com/nayuki/QR-Code-generator/$qr_rev/c
qr_c_sha=300eff07ee25baaa7578f20284411638154716379437391e7e689c0e6ce81403
qr_h_sha=e82df4bff37d18b5863b9e7486fe6bda1b6cda8c3b9ecebfec473907265cb589
bs2b_url=https://sourceforge.net/projects/bs2b/files/libbs2b/3.1.0/libbs2b-3.1.0.tar.gz/download
bs2b_sha=6aaafd81aae3898ee40148dd1349aab348db9bfae9767d0e66e0b07ddd4b2528
cjk_url=https://raw.githubusercontent.com/googlefonts/noto-cjk/a384263c8b32e184c824cd1a2d2b87db06e8455d/NotoSansHans-DemiLight.otf
cjk_sha=f3e035dbcb69d828d6b61f9ea42f87f361977252ec398b8afaed484b50723472
hangul_url=https://sources.debian.org/data/main/f/fonts-nanum/20140930-1/NanumGothicBold.ttf
hangul_sha=9a83877e343381d01b0b39a83be28fa4ece1309e73583663feb656a3da2a0ad2
noto_w=Light
noto_ar=NotoSansArabic-v2.013
noto_ar_url=https://github.com/notofonts/arabic/releases/download/$noto_ar/$noto_ar.zip
noto_ar_sha=1301aceaea84c501cf2e6dcfb3182e2328c8eae5725817fcb239672bda7154f1
noto_he=NotoSansHebrew-v3.001
noto_he_url=https://github.com/notofonts/hebrew/releases/download/$noto_he/$noto_he.zip
noto_he_sha=df0a71814b4e63644cf40fcc4529111b61266b7a2dafbe95068b29a7520cc3cb
declare -A noto_sha=([NotoSansArabic-Light.ttf]=5d3a69f96142d4e11b27f65704f75d00fc69775b78fa041378a9f907af28fe01
    [NotoSansArabic-OFL.txt]=a7a5a25eb188bf1cd96982030d53e23c33485c69b1044a562254226857ee13af
    [NotoSansHebrew-Light.ttf]=3b0373eb776e76628e63b82e1698938f3174d7b45fc7f1a1abb761c23774f52c
    [NotoSansHebrew-OFL.txt]=9b9fe028b5ba74d231659a1bbaf0ed09b11e759d1ca6a070999e16d151616b47)
fb_ver=1.0.16
fb_url=https://github.com/fribidi/fribidi/releases/download/v${fb_ver}/fribidi-${fb_ver}.tar.xz
fb_sha=1b1cde5b235d40479e91be2f0e88a309e3214c8ab470ec8a2744d82a5a9ea05c
hb_ver=14.3.0
hb_url=https://github.com/harfbuzz/harfbuzz/releases/download/${hb_ver}/harfbuzz-${hb_ver}.tar.xz
hb_sha=16070d77cfc4ba1f1e7327e83bf9b3f55898081cabdb94e56a33e04fc8874eae
cjk_lic_url=https://raw.githubusercontent.com/googlefonts/noto-cjk/a384263c8b32e184c824cd1a2d2b87db06e8455d/LICENSE
cjk_lic_sha=cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30
hangul_lic_url=https://sources.debian.org/data/main/f/fonts-nanum/20140930-1/debian/copyright
hangul_lic_sha=22fec9ba9c9eee012d05bfe0ea0c8f75ad5fec4a557e3506e94cacde04b4dba0
mpl_url=https://www.mozilla.org/media/MPL/2.0/index.txt
mpl_sha=3f3d9e0024b1921b067d6f7f88deb4a60cbe7a78e76c64e3f1d7fc3b779b9d04
uni_rev=ddc6b66926bfac6036144ca9902992a0d6d50af9
uni_url=https://raw.githubusercontent.com/unicode-org/icu/$uni_rev/LICENSE
uni_sha=e09827667e0bb3c808b2a463548ba814a5e6249b67353234d70c8dfc2bcc417d
mbt_dir=$cache/src/mbedtls-$mbt_ver
qjs_ver=2026-06-04
qjs_url=https://bellard.org/quickjs/quickjs-$qjs_ver.tar.xz
qjs_sha=b376e839b322978313d929fd20663b11ba58b75df5a46c126dd19ea2fa70ad2a
qjs_dir=$cache/src/quickjs-$qjs_ver
pixman_ver=0.46.4
pixman_url=https://cairographics.org/releases/pixman-${pixman_ver}.tar.gz
pixman_sha=d09c44ebc3bd5bee7021c79f922fe8fb2fb57f7320f55e97ff9914d2346a591c
pixman_dir=$cache/src/pixman-$pixman_ver
wl_ver=1.23.1
wl_url=https://gitlab.freedesktop.org/wayland/wayland/-/raw/$wl_ver
declare -A wl_sha=([COPYING]=6eefcb023622a463168a5c20add95fd24a38c7482622a9254a23b99b7c153061
    [src/scanner.c]=af2995a7a282cfcc60833d979edfdb6961af303cb86b497e9908be747b56a8a2
    [src/wayland-util.c]=0dce86b288ccc3a6cdfb996a41c39990cc31c493f2cba8d3ed7ee000d220e765
    [src/wayland-util.h]=3cfa068356f60f7bff271b920162bca93e30ae9449d09e8e2396054a66eae41b
    [src/wayland-private.h]=cb86907b40a0c23ea97155599429b47d1464aa185a8096e58b108d118f0a9f2f
    [src/wayland-version.h.in]=3d66b4a1c0cc3d04cae23b3c4d4914d8107f9e9ef797ebe9554a846d38920b73)
xdg_url=https://gitlab.freedesktop.org/wayland/wayland-protocols/-/raw/1.41/stable/xdg-shell/xdg-shell.xml
xdg_sha=f241ab95c262eb45af6507bf0178b8dcd88d5e1cc8fc6ec4a9944d9e5b15ac98
wlr_rev=1106a4a1c57562ddd438c547da4c0d6dc150d624
wlr_url=https://gitlab.freedesktop.org/wlroots/wlr-protocols/-/raw/$wlr_rev/unstable/wlr-layer-shell-unstable-v1.xml
wlr_sha=87e0b9c837aecd6977f76f3c47d73088b7159871f5d979dc1840f6cadb5e2ed8
pt_url=https://gitlab.freedesktop.org/wayland/wayland-protocols/-/raw/1.41/stable/presentation-time/presentation-time.xml
pt_sha=dffac93bcb2bb1d8c385e72b8a8c2c0d4d79a336866322f3ba886dce2b27b1e2
expat_ver=2.9.0
expat_url=https://github.com/libexpat/libexpat/releases/download/R_2_9_0/expat-$expat_ver.tar.xz
expat_sha=1e6371862cc31999b368c3b89b49994f0677e1bab5f1b2b85ae3741f5d803051
wl_dir=$cache/wl/wayland-$wl_ver-xdg-1.41-wlr-${wlr_rev:0:8}-pt-1.41-expat-$expat_ver
wl_proto=(xdg-shell wlr-layer-shell-unstable-v1 presentation-time)
gcm_large=${FUNEOS_GCM_LARGE:-1}
[[ $gcm_large == 0 || $gcm_large == 1 ]] || { echo "build.sh: FUNEOS_GCM_LARGE $gcm_large, want 0 or 1" >&2; exit 2; }
build_utc=${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2>/dev/null || true)}
[[ -z $build_utc || $build_utc =~ ^[0-9]+$ ]] || { echo "build.sh: FUNEOS_BUILD_UTC $build_utc, want seconds" >&2; exit 2; }
((lsmode == 0)) || build_utc=@utc
jpeg_dir=$cache/src/libjpeg-turbo-$jpeg_ver
spng_dir=$cache/src/libspng-$spng_ver
zlib_dir=$cache/src/zlib-$zlib_ver
qr_dir=$cache/src/qrcodegen-${qr_rev:0:8}
fb_dir=$cache/src/fribidi-$fb_ver
hb_dir=$cache/src/harfbuzz-$hb_ver
fall=${FUNEOS_FALLBACK_DIR:-$stock_root/usr/resource/fonts}
[[ -n ${FUNEOS_FALLBACK_DIR:-} || -n $stock_root ]] || fall=$cache/fallback

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    local part=$dst.part.$$
    curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$part" "$url" || { echo "build.sh: download failed for $url" >&2; exit 1; }
    echo "$sha  $part" | sha256sum -c --status || { rm -f "$part"; echo "build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$part" "$dst"
}

noto_get() {
    local zip=$1 name=$2 dst=$cache/$3 sha=${noto_sha[$3]}
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    unzip -p "$zip" "$name" > "$dst.part" || { echo "build.sh: no $name in $zip" >&2; exit 1; }
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "build.sh: sha256 mismatch for $name in $zip" >&2; exit 1; }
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
    fetch "$musl_src_url" "$cache/musl-$musl_ver.tar.gz" "$musl_src_sha"
    fetch "$cjk_lic_url" "$cache/noto-cjk-a384263c-LICENSE" "$cjk_lic_sha"
    fetch "$hangul_lic_url" "$cache/fonts-nanum-20140930-1-copyright" "$hangul_lic_sha"
    fetch "$xdg_url" "$cache/xdg-shell-1.41.xml" "$xdg_sha"
    fetch "$wlr_url" "$cache/wlr-layer-shell-${wlr_rev:0:8}.xml" "$wlr_sha"
    fetch "$pt_url" "$cache/presentation-time-1.41.xml" "$pt_sha"
    fetch "$expat_url" "$cache/expat-$expat_ver.tar.xz" "$expat_sha"
    exit 0
fi

lists_all() {
    local v vs=(con rel testkey hooks)
    lsdir=$(mktemp -d)
    trap 'rm -rf "${lsdir:?}"' EXIT
    lsone() {
        local n=$1
        shift
        env "$@" "$BASH" "$here/build.sh" lists-one > "$lsdir/$n" 2> "$lsdir/$n.err" ||
            { cat "$lsdir/$n.err" >&2; echo "build.sh: lists for $board $n failed" >&2; exit 1; }
    }
    lsone host FUNEOS_LISTS_TARGET=host
    lsone asan FUNEOS_LISTS_TARGET=host FUNEOS_ASAN=1
    lsone tsan FUNEOS_LISTS_TARGET=host FUNEOS_TSAN=1
    lsone hostcon FUNEOS_LISTS_TARGET=host FUNEOS_CON=1
    lsone dev FUNEOS_LISTS_TARGET=dev
    lsone con FUNEOS_LISTS_TARGET=dev FUNEOS_CON=1
    lsone rel FUNEOS_LISTS_TARGET=dev FUNEOS_VERSION=v0.0.1
    lsone testkey FUNEOS_LISTS_TARGET=dev FUNEOS_SIG_TESTKEY=1
    lsone hooks FUNEOS_LISTS_TARGET=dev FUNEOS_WEB_HOOKS=1
    [[ $board != a105 ]] || { lsone fwtest FUNEOS_LISTS_TARGET=dev FUNEOS_SIG_FWTEST=1; vs+=(fwtest); }
    [[ $arch != a64g ]] || lsone probe FUNEOS_LISTS_TARGET=probe
    {
        "$repo/build/lib/facts.sh" --lists "$board-facts" "$board"
        "$repo/build/lib/values.sh" --lists "$board-values" "$board" "${board_flags[@]}"
        cat "$lsdir/host" "$lsdir/asan" "$lsdir/tsan"
        awk 'NR == FNR {seen[$0] = 1; next} !($0 in seen) {$1 = $1 "-con"; print}' "$lsdir/host" "$lsdir/hostcon"
        cat "$lsdir/dev"
        [[ $arch != a64g ]] || cat "$lsdir/probe"
        for v in "${vs[@]}"; do
            awk -v v="$v" 'NR == FNR {seen[$0] = 1; next} !($0 in seen) {$1 = $1 "-" v; print}' "$lsdir/dev" "$lsdir/$v"
        done
    } | lsnorm "$aout" @aout "$out" @out "$bt_out" @btout "$cache" @cache "$repo" @repo > "$lsdir/all"
    lsfold "$lsdir/all"
}

fonts_check() {
    [[ -n ${FUNEOS_FALLBACK_DIR:-} || -z $stock_root || -f $fall/default.otf ]] ||
        { echo "build.sh: no $fall/default.otf, restore the $board stock rootfs at $stock_root" >&2; exit 1; }
}

tables_check() {
    cmp -s <("$BASH" "$here/build.sh" lists) <(awk -v b="$board-" 'index($1, b) == 1' "$here/board/configs.txt") ||
        { echo "build.sh: player/board/configs.txt does not hold what build.sh lists for $board," \
            "run player/tools/configs.sh --lists (no compile, any host)" >&2; exit 1; }
    cmp -s <("$repo/build/lib/values.sh" "$board" "${board_flags[@]}") "$here/board/values-$board.txt" ||
        { echo "build.sh: player/board/values-$board.txt is not what player/tools/facts.cpp prints," \
            "run player/tools/configs.sh" >&2; exit 1; }
    arch_check host
}

arch_table() {
    local cxx=g++ cf=() n v names=() ver='^__(GNUC|VERSION)__$|_(MINOR|PATCHLEVEL|VERSION)__$'
    if [[ $1 == dev ]]; then
        cxx=$cache/$tc_name/bin/$tc_host-g++ cf=("${tc_cpu[@]}")
        if [[ $arch == a64g ]]; then
            sysroot_unpack
            cf+=(--sysroot="$sysroot")
        fi
        echo "arch $arch"
    else
        echo "arch host"
    fi
    declare -A def=()
    while read -r n v; do
        def[$n]=$v
    done < <(printf '#include <cstdio>\n' | "$cxx" "${cf[@]}" -std=c++17 -dM -E -x c++ - | sed -n 's/^#define \([^ (]*\) \(.*\)$/\1 \2/p')
    mapfile -t names < <({
        grep -rhE --exclude-dir=out --exclude-dir='out-*' --include='*.c' --include='*.cpp' --include='*.cc' --include='*.h' \
            '^[[:space:]]*#[[:space:]]*(el)?if(n?def)?[[:space:]]' "$here" "$repo/installer" | grep -oE '\b__[A-Za-z0-9_]+' |
            grep -vE '^__has_'
        printf '%s\n' "${!def[@]}" | grep -E '^__SIZEOF_[A-Z0-9_]+__$'
    } | sort -u)
    for n in "${names[@]}"; do
        v=${def[$n]--}
        [[ $v == - || ! $n =~ $ver ]] || v=*
        echo "macro $n $v"
    done
}

arch_check() {
    local f=$here/board/arch-host.txt
    [[ $1 == host ]] || f=$here/board/arch-$arch.txt
    cmp -s <(arch_table "$1") "$f" ||
        { echo "build.sh: player/board/${f##*/} is not what the compiler defines," \
            "run player/tools/configs.sh" >&2; exit 1; }
}

if ((lsmode == 0)); then
    mkdir -p "$out/tmp"
    exec 9> "$out/.lock"
    flock -n 9 || { echo "build.sh: waiting for the other build in $out" >&2; flock 9; }
    export TMPDIR=$out/tmp
fi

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

pixman_config() {
    local v=$pixman_dir/pixman/pixman-version.h
    [[ -f $v ]] && return
    sed -e "s/@PIXMAN_VERSION_MAJOR@/${pixman_ver%%.*}/" -e "s/@PIXMAN_VERSION_MINOR@/$(cut -d. -f2 <<< "$pixman_ver")/" \
        -e "s/@PIXMAN_VERSION_MICRO@/${pixman_ver##*.}/" "$v.in" > "$v.part"
    : > "$pixman_dir/pixman/pixman-config.h"
    mv "$v.part" "$v"
}

wl_gen() {
    [[ -f $wl_dir/done ]] && return
    local s=$cache/src/wayland-$wl_ver x=$cache/src/expat-$expat_ver f t p v
    mkdir -p "$s/src" "$cache/wl"
    for f in "${!wl_sha[@]}"; do
        fetch "$wl_url/$f" "$s/$f" "${wl_sha[$f]}"
    done
    fetch "$xdg_url" "$cache/xdg-shell-1.41.xml" "$xdg_sha"
    fetch "$wlr_url" "$cache/wlr-layer-shell-${wlr_rev:0:8}.xml" "$wlr_sha"
    fetch "$pt_url" "$cache/presentation-time-1.41.xml" "$pt_sha"
    fetch "$expat_url" "$cache/expat-$expat_ver.tar.xz" "$expat_sha"
    if [[ ! -d $x ]]; then
        p=$(mktemp -d "$x.part.XXXXXX")
        tar -C "$p" --strip-components=1 -xJf "$cache/expat-$expat_ver.tar.xz" "expat-$expat_ver/COPYING" \
            "expat-$expat_ver/lib"
        mv -T "$p" "$x" 2> /dev/null || rm -rf "${p:?}"
    fi
    t=$(mktemp -d "$cache/wl/.part.XXXXXX")
    IFS=. read -r -a v <<< "$wl_ver"
    sed -e "s/@WAYLAND_VERSION_MAJOR@/${v[0]}/" -e "s/@WAYLAND_VERSION_MINOR@/${v[1]}/" \
        -e "s/@WAYLAND_VERSION_MICRO@/${v[2]}/" -e "s/@WAYLAND_VERSION@/$wl_ver/" "$s/src/wayland-version.h.in" \
        > "$t/wayland-version.h"
    printf '%s\n' '#define BYTEORDER 1234' '#define HAVE_GETRANDOM 1' '#define XML_CONTEXT_BYTES 1024' '#define XML_DTD 1' \
        '#define XML_GE 1' '#define XML_NS 1' > "$t/expat_config.h"
    gcc -O2 -w -DHAVE_STRNDUP=1 -I"$t" -I"$s/src" -I"$x/lib" -o "$t/wayland-scanner" "$s/src/scanner.c" \
        "$s/src/wayland-util.c" "$x/lib/xmlparse.c" "$x/lib/xmltok.c" "$x/lib/xmlrole.c" "$x/lib/xcs.c" \
        "$x/lib/random_getrandom.c" || { rm -rf "${t:?}"; echo "build.sh: wayland-scanner failed" >&2; exit 1; }
    cp "$cache/xdg-shell-1.41.xml" "$t/xdg-shell.xml"
    cp "$cache/presentation-time-1.41.xml" "$t/presentation-time.xml"
    sed 's/<arg name="namespace"/<arg name="layer_namespace"/' "$cache/wlr-layer-shell-${wlr_rev:0:8}.xml" \
        > "$t/wlr-layer-shell-unstable-v1.xml"
    for p in "${wl_proto[@]}"; do
        "$t/wayland-scanner" client-header "$t/$p.xml" "$t/$p-client-protocol.h" &&
            "$t/wayland-scanner" server-header "$t/$p.xml" "$t/$p-server-protocol.h" &&
            "$t/wayland-scanner" private-code "$t/$p.xml" "$t/$p-protocol.c" ||
            { rm -rf "${t:?}"; echo "build.sh: wayland-scanner $p failed" >&2; exit 1; }
    done
    : > "$t/done"
    mv -T "$t" "$wl_dir" 2> /dev/null || rm -rf "${t:?}"
}

table_out() {
    mkdir -p "$out/gen"
    g++ -std=c++17 -O2 -Wall -Wextra "${board_flags[@]}" -o "$out/gen/funeos-datatable" "$here/tools/datatable.cpp" \
        "$here/ui/datatable.cpp" "$here/ui/rescueset.cpp" "$here/ui/steps.cpp" "$here/lib/util.cpp" &&
        "$out/gen/funeos-datatable" > "$out/datatable.tmp" &&
        mv -f "$out/datatable.tmp" "$out/datatable" || { echo "build.sh: $out/datatable not written" >&2; exit 1; }
}

deps() {
    mkdir -p "$cache/inc" "$cache/src"
    fetch "$stb_url" "$cache/inc/stb_truetype.h" "$stb_sha"
    unpack "$jpeg_url" "$jpeg_sha" "$jpeg_dir"
    unpack "$spng_url" "$spng_sha" "$spng_dir"
    unpack "$zlib_url" "$zlib_sha" "$zlib_dir"
    mkdir -p "$qr_dir"
    fetch "$qr_url/qrcodegen.c" "$qr_dir/qrcodegen.c" "$qr_c_sha"
    fetch "$qr_url/qrcodegen.h" "$qr_dir/qrcodegen.h" "$qr_h_sha"
    jpeg_config
    if [[ $board == a105 ]]; then
        unpack "$pixman_url" "$pixman_sha" "$pixman_dir"
        pixman_config
    fi
    [[ $board == pb ]] && wl_gen
    fetch "$font_url" "$cache/Selawik_Release.zip" "$font_sha"
    mkdir -p "$out/fonts"
    unzip -o -q -j "$cache/Selawik_Release.zip" selawkl.ttf selawk.ttf selawkb.ttf selawksl.ttf -d "$out/fonts"
    fetch "$ofl_url" "$cache/Selawik-LICENSE.txt" "$ofl_sha"
    cp "$cache/Selawik-LICENSE.txt" "$out/fonts/OFL.txt"
    fetch "$noto_ar_url" "$cache/$noto_ar.zip" "$noto_ar_sha"
    fetch "$noto_he_url" "$cache/$noto_he.zip" "$noto_he_sha"
    rm -f "${out:?}"/fonts/NotoSans*
    local s z
    for s in Arabic Hebrew; do
        z=$cache/$noto_ar.zip
        [[ $s == Hebrew ]] && z=$cache/$noto_he.zip
        noto_get "$z" "NotoSans$s/unhinted/ttf/NotoSans$s-$noto_w.ttf" "NotoSans$s-$noto_w.ttf"
        noto_get "$z" OFL.txt "NotoSans$s-OFL.txt"
        cp "$cache/NotoSans$s-$noto_w.ttf" "$cache/NotoSans$s-OFL.txt" "$out/fonts/"
    done
    fetch "$uni_url" "$cache/icu-$uni_rev-LICENSE" "$uni_sha"
    shaper_src
    fetch "$musl_url" "$cache/musl-$musl_ver-COPYRIGHT" "$musl_sha"
    fetch "$bs2b_url" "$cache/libbs2b-3.1.0.tar.gz" "$bs2b_sha"
    if [[ $fall == "$cache/fallback" ]]; then
        mkdir -p "$fall"
        fetch "$cjk_url" "$fall/default.otf" "$cjk_sha"
        fetch "$hangul_url" "$fall/Korean.ttf" "$hangul_sha"
    fi
    if [[ -z $stock_root ]]; then
        rm -rf "$out/fallback"
        cp -a "$fall" "$out/fallback"
        fetch "$cjk_lic_url" "$cache/noto-cjk-a384263c-LICENSE" "$cjk_lic_sha"
        fetch "$hangul_lic_url" "$cache/fonts-nanum-20140930-1-copyright" "$hangul_lic_sha"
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
    python3 "$here/svc/svcmin.py" "$repo/build/sign/svc-min.txt" "$out/sig/svcmin.inc"
    echo "$seq" > "$out/seq"
    echo "$testkey" > "$out/testkey"
    echo "$trust" > "$out/trust"
    echo "$con" > "$out/con"
    table_out
    if ((net)); then
        fetch "$mpl_url" "$cache/MPL-2.0.txt" "$mpl_sha"
        "$repo/build/lib/cacerts.sh" "$out/ca"
        local tk=$here/tests/fixtures/tidal/embedded-keys.txt
        mkdir -p "$out/tidal" "$out/tests/tidal/fake" "$out/tests/tidal/none"
        python3 "$here/svc/tidal/embed.py" kTidalEmbedded "${FUNEOS_TIDAL_KEYS:-}" "$out/tidal/embedded.inc"
        python3 "$here/svc/tidal/embed.py" kTidalEmbedded "$tk" "$out/tests/tidal/fake/embedded.inc" --quiet
        python3 "$here/svc/tidal/embed.py" kTidalEmbedded "" "$out/tests/tidal/none/embedded.inc" --quiet
        python3 "$here/svc/tidal/embed.py" kTidalFake "$tk" "$out/tests/tidal/embedded-fake.inc" --quiet
        python3 "$here/svc/tidal/embed.py" kTidalNone "" "$out/tests/tidal/embedded-none.inc" --quiet
    fi
    rm -rf "$out/licenses"
    mkdir -p "$out/licenses"
    cp "$cache/musl-$musl_ver-COPYRIGHT" "$out/licenses/musl.txt"
    cp "$jpeg_dir/LICENSE.md" "$out/licenses/libjpeg-turbo.txt"
    cp "$jpeg_dir/README.ijg" "$out/licenses/libjpeg-turbo-ijg.txt"
    cp "$spng_dir/LICENSE" "$out/licenses/libspng.txt"
    cp "$zlib_dir/LICENSE" "$out/licenses/zlib.txt"
    sed -n '1,/\*\//p' "$qr_dir/qrcodegen.h" > "$out/licenses/qrcodegen.txt"
    tar -xzOf "$cache/libbs2b-3.1.0.tar.gz" libbs2b-3.1.0/COPYING > "$out/licenses/bs2b.txt"
    sed -n '/^This software is available under 2 licenses/,$p' "$cache/inc/stb_truetype.h" | sed '$d' \
        > "$out/licenses/stb_truetype.txt"
    cp "$mbt_dir/LICENSE" "$out/licenses/mbedtls.txt"
    cp "$fb_dir/COPYING" "$out/licenses/fribidi.txt"
    cat "$hb_dir/COPYING" "$hb_dir/src/ms-use/COPYING" > "$out/licenses/harfbuzz.txt"
    sed -n '1,/^SPDX-License-Identifier: Unicode-3.0$/p' "$cache/icu-$uni_rev-LICENSE" > "$out/licenses/unicode.txt"
    if ((net)); then
        cp "$cache/MPL-2.0.txt" "$out/licenses/ca-certificates.txt"
    fi
    if [[ -z $stock_root ]]; then
        cp "$cache/noto-cjk-a384263c-LICENSE" "$out/licenses/noto-cjk.txt"
        cp "$cache/fonts-nanum-20140930-1-copyright" "$out/licenses/nanum.txt"
    fi
}

shaper_src() {
    fetch "$fb_url" "$cache/fribidi-$fb_ver.tar.xz" "$fb_sha"
    if [[ ! -d $fb_dir ]]; then
        local v
        IFS=. read -r -a v <<< "$fb_ver"
        rm -rf "$fb_dir.part"
        mkdir -p "$fb_dir.part"
        tar -C "$fb_dir.part" --strip-components=1 -xJf "$cache/fribidi-$fb_ver.tar.xz"
        sed -e "s/@configure_input@/made by funeos player\/build.sh/" -e "s/@PACKAGE@/fribidi/" \
            -e "s/@PACKAGE_NAME@/GNU FriBidi/" -e "s|@PACKAGE_BUGREPORT@|https://github.com/fribidi/fribidi/issues/new|" \
            -e "s/@FRIBIDI_VERSION@/$fb_ver/" -e "s/@FRIBIDI_MAJOR_VERSION@/${v[0]}/" -e "s/@FRIBIDI_MINOR_VERSION@/${v[1]}/" \
            -e "s/@FRIBIDI_MICRO_VERSION@/${v[2]}/" -e "s/@FRIBIDI_INTERFACE_VERSION@/4/g" -e "s/@SIZEOF_INT@/4/" \
            -e "s/@FRIBIDI_MSVC_BUILD_PLACEHOLDER@/#undef FRIBIDI_BUILT_WITH_MSVC/" \
            "$fb_dir.part/lib/fribidi-config.h.in" > "$fb_dir.part/lib/fribidi-config.h"
        mv "$fb_dir.part" "$fb_dir"
    fi
    fetch "$hb_url" "$cache/harfbuzz-$hb_ver.tar.xz" "$hb_sha"
    if [[ ! -d $hb_dir ]]; then
        rm -rf "$hb_dir.part"
        mkdir -p "$hb_dir.part"
        tar -C "$hb_dir.part" --strip-components=1 -xJf "$cache/harfbuzz-$hb_ver.tar.xz" "harfbuzz-$hb_ver/COPYING" \
            "harfbuzz-$hb_ver/src"
        mv "$hb_dir.part" "$hb_dir"
    fi
}

toolchain() {
    fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    tc_unpack
}

declare -A pred=()
while read -r k n v; do
    [[ $k != pred ]] || pred[$n]=$v
done < "$here/board/values-$board.txt"
mapfile -t srcrows < "$here/sources.txt"
declare -A srcnames=() srcrefs=()
for sr in "${srcrows[@]}"; do
    read -r ss sf _ <<< "$sr"
    [[ -n $ss ]] || continue
    srcnames[$ss]=1
    [[ $sf != @* ]] || srcrefs[${sf#@}]=1
done
for ss in "${!srcnames[@]}"; do
    case $ss in lib | con_helper | web_srv | tests | tools | svc_link | svc.* | rec_lib | rec_tests | rec_deny | rescue_src | rescue_lib) ;;
        *) [[ -n ${srcrefs[$ss]:-} ]] ||
            { echo "build.sh: player/sources.txt set $ss is read by no build step and no @$ss" >&2; exit 1; } ;;
    esac
done
for ss in "${!srcrefs[@]}"; do
    [[ -n ${srcnames[$ss]:-} ]] || { echo "build.sh: player/sources.txt names @$ss, a set with no rows" >&2; exit 1; }
done
srcstack=()

src_pred() {
    local t a terms=() atoms=() ok
    IFS='|' read -r -a terms <<< "$1"
    for t in "${terms[@]}"; do
        IFS='&' read -r -a atoms <<< "$t"
        ok=1
        for a in "${atoms[@]}"; do
            [[ -n ${pred[${a#!}]:-} ]] ||
                { echo "build.sh: player/sources.txt names $a, player/board/values-$board.txt has no such pred" >&2; exit 1; }
            [[ ($a == !* && ${pred[${a#!}]} == 0) || ($a != !* && ${pred[$a]} == 1) ]] || ok=0
        done
        ((ok)) && return 0
    done
    return 1
}

src_take() {
    local r s f p
    for r in "${srcrows[@]}"; do
        read -r s f p <<< "$r"
        [[ $s == "$1" ]] || continue
        [[ -z $p ]] || src_pred "$p" || continue
        if [[ $f == @* ]]; then
            [[ " ${srcstack[*]} " != *" ${f#@} "* ]] ||
                { echo "build.sh: player/sources.txt set ${f#@} takes itself through @${f#@}" >&2; exit 1; }
            srcstack+=("$1")
            src_take "${f#@}"
            unset 'srcstack[-1]'
        else
            [[ " ${took[*]} " != *" $f "* ]] || { echo "build.sh: player/sources.txt puts $f in set $1 twice for $board" >&2; exit 1; }
            took+=("$f")
        fi
    done
}

src_set() {
    took=()
    src_take "$1"
    ((${#took[@]})) || { echo "build.sh: player/sources.txt has no file in set $1 for $board" >&2; exit 1; }
}

src_set lib
lib=("${took[@]}")
src_set con_helper
con_helper=("${took[@]}")
web_srv=()
if ((net)); then
    src_set web_srv
    web_srv=("${took[@]}")
fi
src_set tests
tests=("${took[@]}")
src_set tools
tools=("${took[@]}")
mapfile -t generic < "$here/generic.txt"
took=()
src_take rescue_src
rescue_src=("${took[@]}")
src_set rescue_lib
rescue_lib=("${took[@]}")
rescue_cap=1933046
if [[ $board == a105 ]] && ((lsmode == 0)); then
    mkdir -p "$out/gen"
    awk '$2 == "part" { printf "    {\"%s\", \"%s\", %s, %s},\n", $1, $3, $4, $5 }' "$repo/build/a105/stock.txt" \
        > "$out/gen/a105-stock.inc.tmp"
    cmp -s "$out/gen/a105-stock.inc.tmp" "$out/gen/a105-stock.inc" || mv "$out/gen/a105-stock.inc.tmp" "$out/gen/a105-stock.inc"
    rm -f "$out/gen/a105-stock.inc.tmp"
fi
pixman_c=(pixman pixman-access pixman-access-accessors pixman-arm pixman-bits-image pixman-combine32 pixman-combine-float
    pixman-conical-gradient pixman-edge pixman-edge-accessors pixman-fast-path pixman-filter pixman-glyph pixman-general
    pixman-gradient-walker pixman-image pixman-implementation pixman-linear-gradient pixman-matrix pixman-mips pixman-noop
    pixman-ppc pixman-radial-gradient pixman-region16 pixman-region32 pixman-region64f pixman-riscv pixman-solid-fill
    pixman-timer pixman-trap pixman-utils pixman-x86)
pixman_flags=(-O2 -w -DPACKAGE=\"pixman\" -DHAVE_PTHREADS=1 -DTLS=__thread -DSIZEOF_LONG=8 -DHAVE_BUILTIN_CLZ=1
    -DHAVE_GCC_VECTOR_EXTENSIONS=1 -DHAVE_POSIX_MEMALIGN=1 -DHAVE_SYS_MMAN_H=1 -DHAVE_FENV_H=1 -DHAVE_UNISTD_H=1
    -DTOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR=1 -DTOOLCHAIN_SUPPORTS_ATTRIBUTE_DESTRUCTOR=1 -DASM_HAVE_FUNC_DIRECTIVE=1)
jpeg_c=(jaricom jcomapi jdapimin jdapistd jdarith jdcoefct jdcolor jddctmgr jdhuff jdinput jdmainct jdmarker jdmaster
    jdmerge jdphuff jdpostct jdsample jerror jidctflt jidctfst jidctint jidctred jmemmgr jquant1 jquant2 jsimd_none
    jutils jcapimin jcapistd jccoefct jccolor jcdctmgr jchuff jcinit jcmainct jcmarker jcmaster jcparam jcphuff
    jcprepct jcsample jfdctflt jfdctfst jfdctint)
zlib_c=(adler32 compress crc32 deflate inffast inflate inftrees trees zutil)
img_inc=(-I"$jpeg_dir" -I"$spng_dir/spng" -I"$zlib_dir" -I"$qr_dir" -I"$here/lib")
flags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$cache/inc" -I"$here/audio/src" -I"$aout/gen" -I"$here/audio/tests" "${img_inc[@]}"
    -DSPNG_STATIC "${board_flags[@]}")
[[ $board == a105 ]] && flags+=(-I"$out/gen")
[[ $board == pb ]] && flags+=(-I"$wl_dir")
cflags=(-O2 -w "${img_inc[@]}" -DSPNG_STATIC -DSPNG_DISABLE_OPT)
mflags=(-I"$mbt_dir/include" -iquote "$here/net" "-DMBEDTLS_CONFIG_FILE=\"funeos_net_mbedtls.h\"" -DFD_GCM_LARGE=$gcm_large)
fbflags=(-I"$fb_dir/lib" -DHAVE_STDLIB_H=1 -DHAVE_STRING_H=1 -DHAVE_MEMORY_H=1 -DHAVE_STRINGS_H=1 -DSTDC_HEADERS=1
    -DHAVE_STRINGIZE=1 -DHAVE_MEMMOVE=1 -DHAVE_MEMSET=1 -DHAVE_STRDUP=1 -DFRIBIDI_BUILD -DFRIBIDI_LIB_STATIC)
src_set svc_link
svc_link=("${took[@]}")
declare -A svc_src=()
for sr in "${srcrows[@]}"; do
    sr=${sr%% *}
    [[ $sr == svc.* && -z ${svc_src[${sr#svc.}]+x} ]] || continue
    src_set "$sr"
    svc_src[${sr#svc.}]=${took[*]}
done
svc_tls=(tidal)
if ((net)); then
    sflags=("${mflags[@]}")
else
    sflags=(-I"$mbt_dir/include" -iquote "$here/sig" "-DMBEDTLS_CONFIG_FILE=\"mbedtls_sig_config.h\"")
fi
sig_c=(asn1parse asn1write bignum bignum_core bignum_mod bignum_mod_raw constant_time ecdsa ecp ecp_curves ecp_curves_new
    platform_util sha256)

audio() {
    local target=$1 a=$aout/$1/obj s
    if [[ -z ${audio_built:-} ]] && ((lsmode == 0)); then
        "$here/audio/build.sh" "$target" "$out/audio" > "$out/audio-$target.log" 2>&1 ||
            { tail -n 20 "$out/audio-$target.log" >&2; exit 1; }
    fi
    [[ $target == all ]] && return
    afl=$aout/$target/fa.flags
    aobjs=()
    for s in eq eqfit source chunks decoder dec_dr dec_mp3 dec_mp4 dec_adts aac_fdk aac_core dec_caf dec_ogg dec_ape dec_dsd alac mp4 caf engine output \
        queue session state jack resample ratestage pipesink xfeed width tube stretch; do
        aobjs+=("$a/fa/$s.o")
    done
    [[ $board == a105 ]] && aobjs+=("$a/fa/jackext.o" "$a/fa/prefetch.o")
    [[ $board == pb ]] && aobjs+=("$a/fa/namedsink.o" "$a/fa/hostvolume.o")
    [[ $board == pb && $target == "$arch" ]] && aobjs+=("$a/fa/alsalib.o")
    [[ $target == "$arch" && $board != pb ]] && aobjs+=("$a/fa/alsa.o" "$a/fa/alsamixer.o")
    local more=("$a/@find:fdk,mad,alac,ogg,tremor,opus,opusfile,demac")
    ((lsmode)) || mapfile -t more < <(find "$a/fdk" "$a/mad" "$a/alac" "$a/ogg" "$a/tremor" "$a/opus" "$a/opusfile" "$a/demac" \
        -name '*.o' | sort)
    aobjs+=("${more[@]}")
    if [[ $board == pb ]]; then
        for s in "${aobjs[@]}"; do
            [[ $s != */tinyalsa/* && $s != */fa/alsa.o && $s != */fa/alsamixer.o ]] ||
                { echo "build.sh: $s in a pb link" >&2; exit 1; }
        done
    fi
    if [[ $target == "$arch" && $board != pb ]]; then
        more=("$a/@find:tinyalsa")
        ((lsmode)) || mapfile -t more < <(find "$a/tinyalsa" -name '*.o' | sort)
        aobjs+=("${more[@]}")
    fi
    atest=("$a/tests/memsink.o")
    if [[ $target != "$arch" && $board != pb ]]; then
        atest+=("$a/fa/alsa.o" "$a/tests/fakepcm.o" "$a/tinyalsa/pcm.o")
    fi
}

. "$here/objects.sh"
tc_vars "$arch"
[[ $what != lists ]] || { lists_all; exit 0; }
if [[ $what == arch ]]; then
    [[ ${2:-host} == host ]] || toolchain
    arch_table "${2:-host}"
    exit 0
fi

binary() {
    local b=$1 f x c k new=0
    local -a h=()
    shift
    [[ -z ${link_only+x} || " ${link_only[*]} " == *" $b "* ]] || return 0
    k=${b%/*}/obj/${b##*/}.link
    for f in "$@"; do
        case $f in
            -L*)
                for x in "${f#-L}"/lib*.a "${f#-L}"/lib*.so; do
                    [[ ! -f $x ]] || h+=("$x")
                done ;;
            -Wl,-T,*) h+=("${f#-Wl,-T,}") ;;
            -* | *.o) ;;
            */*) h+=("$f") ;;
        esac
    done
    c=$(printf '%s\n' "$@"; ((${#h[@]} == 0)) || md5sum "${h[@]}" 2>&1)
    if [[ -f $b && -f $k ]] && [[ $(< "$k") == "$c" ]]; then
        for f in "$@"; do
            [[ $f == *.o ]] || continue
            [[ -f $f && ! $f -nt $b ]] || { new=1; break; }
        done
        ((new)) || return 0
    fi
    mkdir -p "${k%/*}"
    $ccache "$@" -o "$b.$BASHPID.tmp" && mv "$b.$BASHPID.tmp" "$b" && printf '%s\n' "$c" > "$k"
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
    lconf=$board-${dir##*/}
    out_dir=$dir
    guard
    local gi=() ei=() af=() f
    if ((lsmode == 0)); then
        ver=$("$cxx" --version | head -n 1)
        for f in "${flags[@]}" "$@"; do
            [[ $f == -I* ]] && gi+=("$f")
        done
        "$here/tools/generic.sh" "$here" "$out" "${gi[@]}"
        mapfile -t af < "$afl"
        for f in "${af[@]}"; do
            [[ $f == -I* ]] && ei+=("$f")
        done
        "$here/tools/generic.sh" --set engine --gen "$aout/gen/tube_tables.h" "$here" "$out" "${gi[@]}" "${ei[@]}"
        "$here/tools/generic.sh" --set app "$here" "$out" -I"$mbt_dir/include" -I"$mbt_dir/library" -I"$here/net"
        "$here/tools/generic.sh" --set apptest --gen "$aout/gen/tube_tables.h" "$here" "$out" "${gi[@]}" "${ei[@]}" \
            -I"$mbt_dir/include" -I"$mbt_dir/library" -I"$here/net" -I"$out/sig"
        "$here/tools/nocursor.sh" "$here" "$repo/installer" "$repo/build"
        "$here/tools/npsites.sh" "$here"
        "$here/tools/palcheck.sh" "$here"
        ((net)) && "$here/tools/scroblog.sh" "$here"
        mkdir -p "$dir/obj"
        stale "$dir"
    fi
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
    pool object "$dir/obj/qrcodegen.o" "$cc" "${cflags[@]}" "$@" -c "$qr_dir/qrcodegen.c"
    pool object "$dir/obj/jmemarena.o" "$cc" -O2 -Wall -Wno-unused-parameter "${img_inc[@]}" "$@" -c "$here/lib/jmemarena.c"
    objs+=("$dir/obj/spng.o" "$dir/obj/qrcodegen.o" "$dir/obj/jmemarena.o")
    local nobj=() tobj=() mobj0=() mobj1=() xobj=() pobj=() m v tinc
    for c in "$fb_dir"/lib/*.c; do
        m=$(basename "${c%.c}")
        pool object "$dir/obj/fb_$m.o" "$cc" -O2 -w -ffunction-sections -fdata-sections "${fbflags[@]}" "$@" -c "$c"
        xobj+=("$dir/obj/fb_$m.o")
    done
    pool object "$dir/obj/harfbuzz.o" "$cxx" -DHB_TINY -Os -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
        "$@" -c "$hb_dir/src/harfbuzz.cc"
    xobj+=("$dir/obj/harfbuzz.o")
    if [[ $board == a105 ]]; then
        local pf=("${pixman_flags[@]}") ps=("${pixman_c[@]/%/.c}")
        if [[ $dir != "$host" ]]; then
            pf+=(-DUSE_ARM_A64_NEON=1)
            ps+=(pixman-arm-neon.c pixman-arma64-neon-asm.S pixman-arma64-neon-asm-bilinear.S)
        fi
        for c in "${ps[@]}"; do
            pool object "$dir/obj/px_$c.o" "$cc" "${pf[@]}" -I"$pixman_dir/pixman" "$@" -c "$pixman_dir/pixman/$c"
            pobj+=("$dir/obj/px_$c.o")
        done
    fi
    if [[ $board == pb ]]; then
        for c in "${wl_proto[@]}"; do
            pool object "$dir/obj/wl_$c.o" "$cc" -O2 -w "$@" -c "$wl_dir/$c-protocol.c"
            xobj+=("$dir/obj/wl_$c.o")
        done
    fi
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
        tinc=$out/tidal
        [[ $dir == "$host" ]] && tinc=$out/tests/tidal/none
        pool object "$dir/obj/tidal0_embedded.cpp.o" "$cxx" "${flags[@]}" "${mflags[@]}" -I"$tinc" "$@" \
            -c "$here/svc/tidal/embedded.cpp"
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
    [[ $trust == testkey ]] && skey=(-DFD_SIG_TESTKEY)
    [[ $trust == fwtest ]] && skey=(-DFD_SIG_FWTEST)
    pool object "$dir/obj/sig0_sig.cpp.o" "$cxx" "${flags[@]}" "${sflags[@]}" -I"$out/sig" -DFD_NET_TEST=0 -DFUNEOS_SEQ="$seq" "${skey[@]}" \
        "$@" -c "$here/sig/sig.cpp"
    for s in sig/sig.cpp tests/sig_test.cpp; do
        pool object "$dir/obj/sig1_${s//\//_}.o" "$cxx" "${flags[@]}" "${sflags[@]}" -I"$out/sig" -DFD_NET_TEST=1 \
            -DFUNEOS_SEQ=0 -DFD_SIG_TESTKEY -DFD_TEST_FW_TRUSTED=$((testkey || fwtest)) "$@" -c "$here/$s"
    done
    local sobj0=("$dir/obj/sig0_sig.cpp.o") sobj1=("$dir/obj/sig1_sig_sig.cpp.o")
    nobj+=("${sobj0[@]}" "${mobj0[@]}")
    tobj+=("${sobj1[@]}" "$dir/obj/sig1_tests_sig_test.cpp.o" "${mobj1[@]}")
    for s in "${lib[@]}" "${con_helper[@]}" "${web_srv[@]}" gfx/stb.cpp app/main.cpp "${tests[@]}" "${tools[@]}" "${rescue_src[@]}"; do
        local o=$dir/obj/${s//\//_}.o
        local extra=()
        [[ $s == gfx/stb.cpp ]] && extra=(-w)
        [[ $s == gfx/bidi.cpp ]] && extra=(-I"$fb_dir/lib")
        [[ $s == gfx/shape.cpp ]] && extra=(-I"$hb_dir/src")
        [[ $s == bt/* ]] && extra=(-Os)
        [[ $s == bt/core.cpp || $s == bt/conctl.cpp ]] && ((con)) && extra+=(-DFD_CON)
        [[ $s == con/proto.cpp ]] && extra=("${sflags[@]}" -I"$out/sig")
        [[ $s == svc/floor.cpp ]] && extra=(-I"$out/sig")
        [[ $s == tests/svcsig_* || $s == tests/fwlist_test.cpp || $s == tests/rescue_test.cpp ]] && extra=("${sflags[@]}")
        [[ $s == app/main.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"" -DFUNEOS_SEQ=$seq)
        [[ $s == app/rescue_main.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"")
        [[ $s == tools/gltest.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"")
        [[ $s == net/clock.cpp && -n $build_utc ]] && extra=("-DFUNEOS_BUILD_UTC=$build_utc")
        [[ $s == lib/rules.cpp ]] && extra=("-DFUNEOS_SCAN_RULES=\"$rules\"")
        [[ $s == lib/render.cpp ]] && extra=("-DFUNEOS_RENDER_RULES=\"$render_rules\"")
        [[ $s == lib/artstore.cpp ]] && extra=("-DFUNEOS_ART_RULES=\"$art_rules\"")
        [[ $s == svc/tidal/* || $s == lib/seal.cpp || $s == tests/tidal*_test.cpp || $s == link/webauth.cpp ||
            $s == tests/web*_test.cpp || $s == web/srv/http.cpp ]] && extra=("${mflags[@]}")
        [[ $s == svc/tidal/main.cpp && $dir == "$host" ]] && extra+=(-DFD_TIDAL_BASE)
        [[ $s == svc/tidal/embedded.cpp ]] && extra+=(-I"$out/tests/tidal/fake")
        [[ $s == tests/tidal_test.cpp ]] && extra+=(-I"$out/tests/tidal")
        [[ $s == tools/blitbench.cpp ]] && extra=(-I"$pixman_dir/pixman")
        [[ $s == tests/aicopen_test.cpp ]] && extra=(-I"$cache/src/tinyalsa-2.0.0/include")
        [[ ($s == ui/app.cpp || $s == app/main.cpp || $s == tests/webpage_test.cpp) &&
            ($dir == "$host" || $hooks == 1) ]] && extra+=(-DFD_WEB_HOOKS)
        pool object "$o" "$cxx" "${flags[@]}" "$@" "${extra[@]}" -c "$here/$s"
        [[ $s == tools/* || $s == svc/demo/* || $s == svc/canvastest/* || $s == svc/tidal/main.cpp || $s == gfx/fblogo.cpp || $s == gfx/bgal.cpp || $s == con/exec.cpp || $s == con/helper.cpp || $s == web/srv/* ]] ||
            [[ " ${rescue_src[*]} " == *" $s "* ]] || objs+=("$o")
    done
    ((con)) && pool object "$dir/obj/con_main.cpp.o" "$cxx" "${flags[@]}" -DFD_CON "$@" -c "$here/con/main.cpp"
    ((con)) && [[ $dir == "$host" ]] &&
        pool object "$dir/obj/con_main_ts.cpp.o" "$cxx" "${flags[@]}" -DFD_CON -DFUNEOS_CON_TEST_SERVE "$@" -c "$here/con/main.cpp"
    drain
    local n=${#objs[@]} t=${#tests[@]} ob=$dir/obj web_objs=() web_tobjs=()
    for s in "${web_srv[@]}"; do
        web_objs+=("$ob/${s//\//_}.o")
        [[ $s == */main.cpp ]] || web_tobjs+=("$ob/${s//\//_}.o")
    done
    local gobj=("$ob/tools_generic.cpp.o")
    for s in "${generic[@]}"; do
        [[ $s == gfx/stb.cpp || ($s == *.cpp && " ${lib[*]} " == *" $s "*) ]] && gobj+=("$ob/${s//\//_}.o")
    done
    local wld=() wtest=()
    [[ $board == pb ]] && wld=(-lwayland-client)
    [[ $board == pb && $dir == "$host" ]] && wtest=(-lwayland-server)
    pool binary "$dir/funeos-generic" "$cxx" "$@" "${gobj[@]}" "${xobj[@]}" "$ob/spng.o" "$ob"/zlib_*.o "$ob/qrcodegen.o" \
        "${wld[@]}" -lpthread -lm
    local ld=(-Wl,--gc-sections -L"$dbus_lib" -ldbus-1 "${wld[@]}" -lpthread) dtest=()
    [[ $board == pb && $dir != "$host" ]] && ld+=(-lasound)
    ((net)) && dtest=("$ob"/svc_demo_{streams,manifest}.cpp.o "$ob/svc_canvastest_manifest.cpp.o")
    local twrap=()
    ((tsan)) && twrap=(-Wl,--wrap=longjmp -ldl)
    pool binary "$dir/funeos" "$cxx" "$@" "${objs[@]:0:n-t}" "${nobj[@]}" "${xobj[@]}" "${aobjs[@]}" "${ld[@]}" $link
    local robj=() rlib=() rhost=() rmap=()
    for s in "${rescue_src[@]}"; do
        [[ $s == app/rescue_main.cpp ]] || robj+=("$ob/${s//\//_}.o")
    done
    pool binary "$dir/funeos-test" "$cxx" "$@" "${objs[@]:0:n-t-1}" "${objs[@]:n-t}" "${tobj[@]}" "${xobj[@]}" "${dtest[@]}" \
        "$ob/con_exec.cpp.o" "$ob/con_helper.cpp.o" "${web_tobjs[@]}" "$ob/gfx_fblogo.cpp.o" "${robj[@]}" "${aobjs[@]}" \
        "${atest[@]}" "${ld[@]}" "${wtest[@]}" "${twrap[@]}"
    if [[ $board == v1 || $board == r1 ]]; then
        for s in "${rescue_lib[@]}"; do
            rlib+=("$ob/${s//\//_}.o")
        done
        [[ $dir == "$host" ]] && rhost=("$ob/gfx_png.cpp.o" "$ob/spng.o" "$ob"/zlib_*.o)
        [[ $dir == "$host" ]] || rmap=(-Wl,-Map,"$dir/funeos-rescue.map")
        pool binary "$dir/funeos-rescue" "$cxx" "$@" "${robj[@]}" "$ob/app_rescue_main.cpp.o" "${rlib[@]}" "${xobj[@]}" \
            "${rhost[@]}" -Wl,--gc-sections -lpthread "${rmap[@]}"
    fi
    pool binary "$dir/funeos-gen" "$cxx" "$@" "$ob/tools_gen.cpp.o" "$ob/lib_util.cpp.o" "$ob/lib_section.cpp.o"
    pool binary "$dir/funeos-ptbench" "$cxx" "$@" "$ob/tools_ptbench.cpp.o" "$ob/tests_ptbench.cpp.o" "${objs[@]:0:n-t-1}" \
        "${nobj[@]}" "${xobj[@]}" "${aobjs[@]}" "${atest[@]}" "${ld[@]}"
    pool binary "$dir/funeos-fwsig" "$cxx" "$@" "$ob/tools_fwsig.cpp.o" "$ob"/{sys_isoread,sys_uptread,sys_fwid,sys_fwlist,lib_util}.cpp.o \
        "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ $dir == "$host" ]] &&
        pool binary "$dir/funeos-fwsig-test" "$cxx" "$@" "$ob/tools_fwsig.cpp.o" "$ob"/{sys_isoread,sys_uptread,sys_fwid,sys_fwlist,lib_util}.cpp.o \
            "${sobj1[@]}" "${mobj1[@]}" -Wl,--gc-sections
    [[ $dir == "$host" ]] &&
        pool binary "$dir/funeos-libdump" "$cxx" "$@" "$ob/tools_libdump.cpp.o" "$ob"/lib_{index,util}.cpp.o
    [[ $dir == "$host" ]] && pool binary "$dir/funeos-fb2png" "$cxx" "$@" "$ob/tools_fb2png.cpp.o" "$ob/gfx_png.cpp.o"
    pool binary "$dir/funeos-btcheck" "$cxx" "$@" "$ob/tools_btcheck.cpp.o" "$ob"/bt_{bt,conctl,core,dbus,mgmt,spawn}.cpp.o \
        "$ob"/con_{proto,trust}.cpp.o "${mobj0[@]}" "$ob/core_log.cpp.o" "${ld[@]}" -Wl,--gc-sections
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
    local kern=()
    [[ $board == a105 ]] && kern=("$ob/gfx_kernels.cpp.o")
    pool binary "$dir/funeos-gfxbench" "$cxx" "$@" "$ob/tools_gfxbench.cpp.o" "$ob"/gfx_{backdrop,canvas,compose,glyph,mip,present,stb,warp,xform}.cpp.o \
        "${kern[@]}" "$ob/core_curves.cpp.o" "$ob/ui_frame.cpp.o" -lpthread
    pool binary "$dir/funeos-flipprobe" "$cxx" "$@" "$ob/tools_flipprobe.cpp.o"
    pool binary "$dir/funeos-tornprobe" "$cxx" "$@" "$ob/tools_tornprobe.cpp.o"
    [[ $board == pb ]] && pool binary "$dir/funeos-ctl" "$cxx" "$@" "$ob/tools_ctl.cpp.o" "$ob/app_ctl.cpp.o"
    pool binary "$dir/funeos-render" "$cxx" "$@" "$ob/tools_render.cpp.o" "$ob"/lib_{render,arena,util}.cpp.o "$ob"/jpeg_*.o \
        "$ob/jmemarena.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-drmprobe" "$cxx" "$@" "$ob/tools_drmprobe.cpp.o" \
        "$ob"/gfx_{canvas,present,drm,glclient}.cpp.o "$ob"/{svc_spawn,lib_util,core_log}.cpp.o -lpthread
    [[ $board == a105 ]] && pool binary "$dir/funeos-abrefill" "$cxx" "$@" "$ob/tools_abrefill.cpp.o" "$ob"/sys_abdata.cpp.o \
        "$ob"/lib_util.cpp.o "$ob"/sys_{a105update,a105upt}.cpp.o "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ $board == a105 ]] && pool binary "$dir/funeos-kernbench" "$cxx" "$@" "$ob/tools_kernbench.cpp.o" \
        "$ob"/gfx_{canvas,compose,kernels,mip,warp,xform}.cpp.o "$ob/core_curves.cpp.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-gcprobe" "$cxx" "$@" "$ob/tools_gcprobe.cpp.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-gc2d" "$cxx" "$@" "$ob/tools_gc2d.cpp.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-blitbench" "$cxx" "$@" "$ob/tools_blitbench.cpp.o" "${pobj[@]}" \
        -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-galprobe" "$cxx" "$@" "$ob/tools_galprobe.cpp.o" \
        "$ob/gfx_bgal.cpp.o" -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-glesprobe" "$cxx" "$@" \
        "$ob/tools_glesprobe.cpp.o" "$ob/tools_glcommon.cpp.o" "$ob/gfx_bgal.cpp.o" -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-glhelper" "$cxx" "$@" \
        "$ob/tools_glhelper.cpp.o" "$ob/tools_glcommon.cpp.o" "$ob/gfx_bgal.cpp.o" -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-gl" "$cxx" "$@" \
        "$ob/tools_gl.cpp.o" "$ob/tools_glcommon.cpp.o" "$ob/gfx_bgal.cpp.o" -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-gltest" "$cxx" "$@" \
        "$ob/tools_gltest.cpp.o" "$ob"/{gfx_glclient,gfx_glscene,svc_spawn,lib_util,core_log}.cpp.o "$ob"/zlib_*.o \
        "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-glerr" "$cxx" "$@" \
        "$ob/tools_glerr.cpp.o" "$ob/tools_glcommon.cpp.o" "$ob/gfx_bgal.cpp.o" \
        "$ob"/gfx_{glpan,mip,warp,xform,canvas,compose,kernels,png}.cpp.o "$ob/core_curves.cpp.o" -lpthread -lm
    [[ $board == a105 ]] && pool binary "$dir/funeos-glfake" "$cxx" "$@" "$ob/tools_glfake.cpp.o"
    if ((net)); then
        pool binary "$dir/funeos-svcprobe" "$cxx" "$@" "$ob/tools_svcprobe.cpp.o"
        local eqo
        for eqo in "${aobjs[@]}"; do
            [[ $eqo == */fa/eq.o ]] && break
        done
        [[ $eqo == */fa/eq.o ]] || { echo "build.sh: no fa/eq.o in the audio objects for the svc helpers" >&2; return 1; }
        pool binary "$dir/funeos-svcdemo" "$cxx" "$@" "$ob"/svc_demo_{demo,streams,manifest}.cpp.o "$ob"/svc_{ipc,manifest}.cpp.o \
            "$ob/link_frame.cpp.o" "$ob/net_url.cpp.o" "$eqo" -lpthread
        [[ $dir == "$host" ]] &&
            pool binary "$dir/funeos-svcpkg" "$cxx" "$@" "$ob/tools_svcpkg.cpp.o" "$ob"/svc_{bundle,manifest,ipc}.cpp.o \
                "$ob/link_frame.cpp.o" "$ob/net_url.cpp.o" "$eqo" "${sobj0[@]}" "${mobj0[@]}" -lpthread \
                -Wl,--gc-sections
        pool binary "$dir/funeos-tidal" "$cxx" "$@" "$ob"/svc_tidal_{main,creds,keys,port,store,auth,api,service,catalog,rows}.cpp.o \
            "$ob"/svc_tidal_{manifest,fmp4,mp4idx,adts,flacseek,stream,quality,art,report,lyrics}.cpp.o \
            "$ob"/svc_tidal_{vault,vaultio,dlindex,offline,vaultplay,download}.cpp.o \
            "$ob/tidal0_embedded.cpp.o" "$ob"/svc_{ipc,manifest}.cpp.o \
            "$ob"/{link_frame,net_url,net_clock,net_sntp,net_dns,net_http,net_net}.cpp.o \
            "$ob"/{core_jpeg,core_json,core_log,lib_util,lib_lrc,lib_seal}.cpp.o "$ob/net0_tls.cpp.o" "${mobj0[@]}" \
            "$eqo" -lpthread -Wl,--gc-sections
        [[ $dir == "$host" ]] && pool binary "$dir/funeos-svcimage" "$cxx" "$@" "$ob/tools_svcimage.cpp.o" \
            "$ob"/svc_{builtin,manifest,ipc}.cpp.o "$ob/link_frame.cpp.o" "$ob/net_url.cpp.o" "$eqo"
        local xarch=()
        [[ $dir == "$host" ]] || xarch=("${tc_cpu[@]}")
        pool binary "$dir/funeos-svcexe" "$cc" -O2 -Wall -static "${xarch[@]}" "$here/tools/svcexe.c"
        pool binary "$dir/funeos-web" "$cxx" "$@" "${web_objs[@]}" "$ob"/{core_clock,lib_util}.cpp.o "${mobj0[@]}" \
            -Wl,--gc-sections
        pool binary "$dir/funeos-canvastest" "$cc" -O2 -Wall -static "${xarch[@]}" "$here/svc/canvastest/canvastest.c"
    fi
    pool binary "$dir/funeos-mipbench" "$cxx" "$@" "$ob/tools_mipbench.cpp.o" "$ob"/gfx_{backdrop,canvas,compose,glyph,mip,present,warp,xform}.cpp.o \
        "${kern[@]}" "$ob/core_curves.cpp.o" -lpthread
    pool binary "$dir/funeos-wdt" "$cxx" "$@" "$ob/tools_wdt.cpp.o"
    ((con)) && pool binary "$dir/funeos-con" "$cxx" "$@" "$ob"/con_{proto,trust,exec,helper,main}.cpp.o "${mobj0[@]}" \
        -Wl,--gc-sections
    ((con)) && [[ $dir == "$host" ]] &&
        pool binary "$dir/funeos-con-testserve" "$cxx" "$@" "$ob"/con_{proto,trust,exec,helper}.cpp.o "$ob/con_main_ts.cpp.o" \
            "${mobj0[@]}" -Wl,--gc-sections
    drain
    if [[ -z ${link_only+x} ]] && ((lsmode == 0)); then
        local f tc
        for f in funeos funeos-fwsig; do
            tc=$(python3 "$here/sig/keys.py" --trust "$repo/build/sign" "$dir/$f") || return 1
            [[ $tc == "$trust" ]] || { echo "build.sh: $dir/$f is a $tc build, want $trust" >&2; return 1; }
        done
        [[ $testkey == 0 && $dir == "$host" ]] && python3 "$here/sig/keys.py" --absent "$repo/build/sign" "$dir/funeos-fwsig-test" 2> /dev/null &&
            { echo "build.sh: $dir/funeos-fwsig-test carries no test key" >&2; return 1; }
    fi
    return 0
}

dbus_for() {
    dbus_dir=$1 dbus_lib=$1/lib
    if ((lsmode)); then
        dbus_lib=$1/@lib
    else
        [[ -f $dbus_dir/lib64/libdbus-1.so ]] && dbus_lib=$dbus_dir/lib64
        [[ -f $dbus_lib/libdbus-1.a || -f $dbus_lib/libdbus-1.so ]] ||
            { echo "build.sh: no libdbus in $dbus_dir, run player/bt/build.sh" >&2; exit 1; }
    fi
    dbus_inc=(-I"$dbus_dir/include/dbus-1.0" -I"$dbus_lib/dbus-1.0/include")
}

no_hw() {
    local nm=$1 f
    shift
    for f in "$@"; do
        if grep -qxE 'pcm_open|pcm_params_get|mixer_open' < <("$nm" -a "$f" 2> /dev/null | awk '{print $NF}') ||
            "$here/tools/hwname.sh" "$f" > /dev/null; then
            echo "build.sh: $f has a tinyalsa symbol or a hw: name" >&2
            exit 1
        fi
    done
}

plain_helpers() {
    local host=$out/host aobjs=() atest=() link_only=("${helpers[@]#*=}") h
    audio host
    compile g++ "$host" "" "${dbus_inc[@]}"
    for h in "${link_only[@]}"; do
        [[ -f $h && -x $h ]] || { echo "build.sh: no plain helper $h for the $htarget suites" >&2; exit 1; }
    done
}

build_host() {
    audio "$htarget"
    dbus_for "$bt_out/host"
    [[ $board == v1 ]] && ((lsmode == 0)) && qjs_build
    if [[ $htarget != host ]] && ((${#helpers[@]})) && ((lsmode == 0)); then
        plain_helpers
    fi
    compile g++ "$host" "" "${san[@]}" "${dbus_inc[@]}"
    [[ $board == pb ]] && ((lsmode == 0)) && no_hw nm "$host/funeos" "$host/funeos-test"
    if [[ $board == v1 && $htarget == host ]]; then
        generic_out
        engine_out
        app_out
        apptest_out
    fi
    echo "build.sh: $host/funeos"
}

generic_out() {
    local g=$out/generic h=$host/obj ver s o p line deps prof dir entry bin t0
    local wl=() objs=() extra=() bad=() flags=() libs=()
    local cflags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$cache/inc" -I"$wl_dir" "${img_inc[@]}"
        -DSPNG_STATIC)
    declare -A ok=([board/board.h]=1 [ui/tokens.h]=1 [ui/tokens-a105.h]=1 [gfx/present.h]=1 [tools/generic.cpp]=1
        [tests/generic/board.h]=1 [tests/generic/land.h]=1 [tools/kbland.cpp]=1 [${g#"$here"/}/land/ui/tokens-land.h]=1)
    lconf=$board-generic
    out_dir=$g
    if ((lsmode == 0)); then
        ver=$(g++ --version | head -n 1)
        wl_gen
        mkdir -p "$g/obj" "$g/land/obj"
        stale "$g"
        stale "$g/land"
    fi
    for p in "${wl_proto[@]}"; do
        pool object "$g/obj/wl_$p.o" gcc -O2 -w -c "$wl_dir/$p-protocol.c"
        wl+=("$g/obj/wl_$p.o")
    done
    libs=("${wl[@]}" "$h/harfbuzz.o" "$h"/fb_*.o "$h/spng.o" "$h"/zlib_*.o "$h/qrcodegen.o" -lwayland-client -lpthread
        -lm)
    for prof in generic land; do
        t0=$SECONDS
        lconf=$board-$prof
        if [[ $prof == generic ]]; then
            dir=$g/obj entry=tools/generic.cpp bin=$g/funeos-generic objs=("${wl[@]}")
            flags=("${cflags[@]}" "-DFD_BOARD_HEADER=\"$here/tests/generic/board.h\""
                "-DFD_TOKENS_HEADER=\"tokens-a105.h\"")
        else
            dir=$g/land/obj entry=tools/kbland.cpp bin=$g/funeos-kbland objs=()
            flags=("${cflags[@]}" "-DFD_BOARD_HEADER=\"$here/tests/generic/land.h\""
                "-DFD_TOKENS_HEADER=\"$g/land/ui/tokens-land.h\"")
            ((lsmode)) || "$here/tools/tokens.sh" land "$g/land/ui" > /dev/null
        fi
        for s in "${generic[@]}" "$entry"; do
            ok[$s]=1
            [[ $s == *.cpp ]] || continue
            extra=()
            [[ $s == gfx/stb.cpp ]] && extra=(-w)
            [[ $s == gfx/bidi.cpp ]] && extra=(-I"$fb_dir/lib")
            [[ $s == gfx/shape.cpp ]] && extra=(-I"$hb_dir/src")
            o=$dir/${s//\//_}.o
            pool object "$o" g++ "${flags[@]}" "${extra[@]}" -c "$here/$s"
            objs+=("$o")
        done
        drain
        for o in "${objs[@]}"; do
            ((lsmode == 0)) || break
            line=$(sed -e ':a' -e '/\\$/{N;s/\\\n//;ba' -e '}' -e q "$o.d")
            read -r -a deps <<< "${line#*:}"
            mapfile -t deps < <(realpath -ms -- "${deps[@]}")
            for p in "${deps[@]}"; do
                [[ $p == "$here"/* && -z ${ok[${p#"$here"/}]:-} ]] && bad+=("${o##*/} includes ${p#"$here"/}")
            done
        done
        if ((${#bad[@]})); then
            printf "build.sh: $prof profile: %s\n" "${bad[@]}" >&2
            exit 1
        fi
        [[ $prof == generic ]] && objs=("${objs[@]:${#wl[@]}}")
        pool binary "$bin" g++ "${objs[@]}" "${libs[@]}"
        drain
        echo "build.sh: $bin ($prof profile $((SECONDS - t0)) s)"
    done
    ((lsmode)) || { fonts_check; FUNEOS_FALLBACK_DIR="$fall" "$g/funeos-kbland" --check; }
}

engine_out() {
    local e=$out/engine h=$aout/host ver s o p line deps t0=$SECONDS
    local list=() fa=() objs=() extra=() bad=() more=()
    local cflags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers
        "-DFD_BOARD_HEADER=\"$here/tests/engine/board.h\"" "-DFD_TOKENS_HEADER=\"$here/tests/engine/tokens.h\"")
    declare -A ok=([tools/engine.cpp]=1 [tests/engine/board.h]=1 [tests/engine/tokens.h]=1
        [${aout#"$here"/}/gen/tube_tables.h]=1 [${h#"$here"/}/gen/ogg/ogg/config_types.h]=1)
    mapfile -t list < "$here/engine.txt"
    fa=("@fa:$h/fa.flags")
    lconf=$board-engine
    out_dir=$e
    if ((lsmode == 0)); then
        mapfile -t fa < "$h/fa.flags"
        ver=$(g++ --version | head -n 1)
        mkdir -p "$e/obj"
        stale "$e"
    fi
    for s in "${list[@]}" tools/engine.cpp; do
        ok[$s]=1
        [[ $s == *.cpp && $s != audio/tools/tubegen.cpp ]] || continue
        extra=()
        [[ $s == audio/src/* ]] && extra=("${fa[@]}" -Wno-unused-parameter)
        [[ $s == audio/src/tube.cpp ]] && extra+=(-I"$aout/gen")
        [[ $s == lib/rules.cpp ]] && extra=("-DFUNEOS_SCAN_RULES=\"$rules\"")
        o=$e/obj/${s//\//_}.o
        pool object "$o" g++ "${cflags[@]}" "${extra[@]}" -c "$here/$s"
        objs+=("$o")
    done
    drain
    for o in "${objs[@]}"; do
        ((lsmode == 0)) || break
        line=$(sed -e ':a' -e '/\\$/{N;s/\\\n//;ba' -e '}' -e q "$o.d")
        read -r -a deps <<< "${line#*:}"
        mapfile -t deps < <(realpath -ms -- "${deps[@]}")
        for p in "${deps[@]}"; do
            [[ $p == "$here"/* && -z ${ok[${p#"$here"/}]:-} ]] && bad+=("${o##*/} includes ${p#"$here"/}")
        done
    done
    if ((${#bad[@]})); then
        printf "build.sh: engine profile: %s\n" "${bad[@]}" >&2
        exit 1
    fi
    more=("$h/obj/@find:fdk,mad,alac,ogg,tremor,opus,opusfile,demac")
    ((lsmode)) || mapfile -t more < <(find "$h/obj/fdk" "$h/obj/mad" "$h/obj/alac" "$h/obj/ogg" "$h/obj/tremor" \
        "$h/obj/opus" "$h/obj/opusfile" "$h/obj/demac" -name '*.o' | sort)
    pool binary "$e/funeos-engine" g++ "${objs[@]}" "${more[@]}" -lpthread -lm
    pool object "$e/obj/tubegen.o" g++ -std=c++17 -O2 -Wall -Wextra -I"$here/audio/src" -c "$here/audio/tools/tubegen.cpp"
    drain
    pool binary "$e/tubegen" g++ "$e/obj/tubegen.o" "$e/obj/audio_src_eq.cpp.o"
    drain
    ((lsmode == 0)) || return 0
    "$e/tubegen" > "$e/tube_tables.h"
    cmp -s "$e/tube_tables.h" "$aout/gen/tube_tables.h" ||
        { echo "build.sh: engine profile: tubegen output differs from $aout/gen/tube_tables.h" >&2; exit 1; }
    echo "build.sh: $e/funeos-engine (engine profile $((SECONDS - t0)) s)"
}

app_out() {
    local a=$out/app ob=$out/app/obj ver s o p c line deps t0=$SECONDS
    local list=() objs=() mbt=() bad=()
    local cflags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers "${board_flags[@]}" "${mflags[@]}")
    declare -A ok=([tools/app.cpp]=1)
    mapfile -t list < "$here/appset.txt"
    lconf=$board-app
    out_dir=$a
    if ((lsmode == 0)); then
        ver=$(g++ --version | head -n 1)
        mkdir -p "$ob"
        stale "$a"
    fi
    for s in "${list[@]}" tools/app.cpp; do
        ok[$s]=1
        o=$ob/${s//\//_}.o
        if [[ $s == *.cpp ]]; then
            pool object "$o" g++ "${cflags[@]}" -c "$here/$s"
        elif [[ $s == *.c ]]; then
            pool object "$o" gcc -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" -I"$mbt_dir/library" \
                -c "$here/$s"
        else
            continue
        fi
        objs+=("$o")
    done
    drain
    for o in "${objs[@]}"; do
        ((lsmode == 0)) || break
        line=$(sed -e ':a' -e '/\\$/{N;s/\\\n//;ba' -e '}' -e q "$o.d")
        read -r -a deps <<< "${line#*:}"
        mapfile -t deps < <(realpath -ms -- "${deps[@]}")
        for p in "${deps[@]}"; do
            [[ $p == "$here"/* && -z ${ok[${p#"$here"/}]:-} ]] && bad+=("${o##*/} includes ${p#"$here"/}")
        done
    done
    if ((${#bad[@]})); then
        printf "build.sh: app set: %s\n" "${bad[@]}" >&2
        exit 1
    fi
    for c in "$mbt_dir"/library/*.c; do
        c=${c##*/}
        mbt+=("$host/obj/mbt0_${c%.c}.o")
    done
    if ((lsmode == 0)); then
        rm -f "$ob/libmbt.a"
        ar rcsD "$ob/libmbt.a" "${mbt[@]}"
    fi
    pool binary "$a/funeos-app" g++ "${objs[@]}" "$ob/libmbt.a" -lpthread -lm
    drain
    ((lsmode == 0)) || return 0
    echo "build.sh: $a/funeos-app (app set $((SECONDS - t0)) s)"
}

apptest_out() {
    local a=$out/apptest ob=$out/apptest/obj h=$aout/host/obj ver s m o t0=$SECONDS
    local list=() objs=("$ob/tools_apptest.cpp.o") third=()
    declare -A seen=()
    lconf=$board-apptest
    out_dir=$a
    if ((lsmode == 0)); then
        ver=$(g++ --version | head -n 1)
        mkdir -p "$ob"
        stale "$a"
    fi
    pool object "$ob/tools_apptest.cpp.o" g++ "${flags[@]}" "${mflags[@]}" -DFD_NET_TEST=1 -I"$out/sig" \
        "${dbus_inc[@]}" -c "$here/tools/apptest.cpp"
    drain
    mapfile -t list < <(cat "$here/apptest.txt" "$here/appset.txt" "$here/engine.txt")
    for s in "${list[@]}"; do
        [[ -z ${seen[$s]:-} ]] || continue
        seen[$s]=1
        m=${s##*/}
        case $s in
            net/tls.cpp | tests/fakehttps.cpp) o=$host/obj/net1_${s//\//_}.o ;;
            sig/sig.cpp) o=$host/obj/sig1_sig_sig.cpp.o ;;
            net/mbedtls_alt.c) o=$host/obj/mbt1_mbedtls_alt.o ;;
            audio/src/*.cpp) o=$h/fa/${m%.cpp}.o ;;
            audio/tests/*.cpp) o=$h/tests/${m%.cpp}.o ;;
            audio/tools/*) continue ;;
            *.cpp) o=$host/obj/${s//\//_}.o ;;
            *) continue ;;
        esac
        objs+=("$o")
    done
    if ((lsmode == 0)); then
        mapfile -t third < <({ find "$host/obj" -maxdepth 1 -name 'mbt1_*.o' ! -name mbt1_mbedtls_alt.o
            find "$h/fdk" "$h/mad" "$h/alac" "$h/ogg" "$h/tremor" "$h/opus" "$h/opusfile" "$h/demac" \
                -name '*.o'; } | sort)
        rm -f "$ob/libthird.a"
        ar rcsD "$ob/libthird.a" "${third[@]}"
    fi
    pool binary "$a/funeos-apptest" g++ "${objs[@]}" "$ob/libthird.a" -lpthread -lm
    drain
    ((lsmode == 0)) || return 0
    echo "build.sh: $a/funeos-apptest (app test set $((SECONDS - t0)) s)"
}

elf_check() {
    local f=$1 tag=$2 bin=$cache/$tc_name/bin n v bad=()
    shift 2
    mapfile -t elf_need < <("$bin/$tc_host-readelf" -d "$f" | sed -nE 's/.*\(NEEDED\).*\[(.*)\]$/\1/p')
    for n in "${elf_need[@]}"; do
        case $n in
            libasound.so.2 | libwayland-client.so.0 | libdbus-1.so.3 | libc.so.6 | libm.so.6 | ld-linux-aarch64.so.1) ;;
            *) bad+=("NEEDED $n") ;;
        esac
    done
    for n in "$@"; do
        [[ " ${elf_need[*]} " == *" $n "* ]] || bad+=("no NEEDED $n")
    done
    elf_ceil=$(awk '$1 == "glibc" {print $2}' "$repo/build/pb/sysroot.txt")
    [[ $elf_ceil =~ ^[0-9]+\.[0-9]+$ ]] || bad+=("no glibc line in build/pb/sysroot.txt")
    while read -r v; do
        [[ -z $v || $(printf '%s\n%s\n' "$v" "$elf_ceil" | sort -V | tail -n 1) == "$elf_ceil" ]] ||
            bad+=("GLIBC_$v above $elf_ceil")
    done < <("$bin/$tc_host-readelf" -V "$f" | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sed 's/^GLIBC_//' | sort -uV)
    for n in "${bad[@]}"; do
        echo "$tag: $n" >&2
    done
    ((${#bad[@]} == 0)) || exit 1
}

probe() {
    [[ $arch == a64g ]] || { echo "build.sh: probe wants BOARD=pb" >&2; exit 2; }
    ((lsmode)) || toolchain
    sysroot_unpack
    local bin=$cache/$tc_name/bin d=$out/probe
    local cmd=("$bin/$tc_host-g++" -std=c++17 -O2 -Wall -Wextra "${tc_cpu[@]}" --sysroot="$sysroot"
        -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache -I"$sysroot/usr/include/dbus-1.0"
        -I"$sysroot/usr/lib64/dbus-1.0/include" "$here/tools/probe.cpp" -Wl,-rpath-link,"$sysroot/usr/lib64" -lasound
        -lwayland-client -ldbus-1 -static-libstdc++ -static-libgcc -lpthread)
    if ((lsmode)); then
        lsput binary "$d/funeos-probe" "${cmd[@]}"
        return 0
    fi
    mkdir -p "$d"
    binary "$d/funeos-probe" "${cmd[@]}"
    "$bin/$tc_host-strip" "$d/funeos-probe"
    elf_check "$d/funeos-probe" probe libasound.so.2 libwayland-client.so.0 libdbus-1.so.3 libc.so.6
    repro_check "$repo" "$cache" "$out" -- "$d/funeos-probe"
    echo "probe: ok, NEEDED ${elf_need[*]}, no GLIBC_ above $elf_ceil, $(stat -c %s "$d/funeos-probe") bytes"
}

rescue_guards() {
    local bin=$1 d=$2 f=$2/funeos-rescue ob=$2/obj o n s text size bad=()
    declare -A allow=()
    for s in "${rescue_src[@]}" "${rescue_lib[@]}"; do
        allow[$ob/${s//\//_}.o]=1
    done
    while read -r o; do
        [[ $o == "$ob"/* ]] || continue
        n=${o##*/}
        [[ -n ${allow[$o]:-} || $n == fb_*.o || $n == harfbuzz.o ]] || bad+=("the map loads ${o#"$ob"/}")
    done < <(sed -nE 's/^LOAD (.*)$/\1/p' "$d/funeos-rescue.map")
    grep -qE '/fa/|/tinyalsa/' "$d/funeos-rescue.map" && bad+=("the map names an audio object")
    text=$(strings -a "$f")
    grep -qF /dev/watchdog <<< "$text" && bad+=("$f names /dev/watchdog")
    "$bin/$tc_host-readelf" -d "$f" | grep -q 'There is no dynamic section' || bad+=("$f has a dynamic section")
    "$bin/$tc_host-readelf" -l "$f" | grep -q INTERP && bad+=("$f has an INTERP header")
    if ((${#bad[@]})); then
        printf 'build.sh: rescue guard: %s\n' "${bad[@]}" >&2
        exit 1
    fi
    no_hw "$bin/$tc_host-nm" "$f"
    "$bin/$tc_host-strip" "$f"
    size=$(stat -c %s "$f")
    [[ -z $rescue_cap ]] || ((size <= rescue_cap)) ||
        { echo "build.sh: $f $size bytes, over the cap $rescue_cap" >&2; exit 1; }
    echo "build.sh: rescue guards pass: link set, watchdog, static, audio, $size bytes${rescue_cap:+, cap $rescue_cap}"
}

build_dev() {
    if ((lsmode == 0)); then
        toolchain
        arch_check dev
    fi
    local bin=$cache/$tc_name/bin d=$out/$arch
    audio "$arch"
    if [[ $arch == a64g ]]; then
        sysroot_unpack
        dbus_for "$sysroot/usr"
        compile "$bin/$tc_host-g++" "$d" \
            "-Wl,-T,$here/audio/src/rt-pb.ld -Wl,-Map,$d/funeos.map -Wl,-z,now -lwayland-client" \
            "${tc_cpu[@]}" --sysroot="$sysroot" -Wl,-rpath-link,"$sysroot/usr/lib64" -static-libstdc++ -static-libgcc \
            -DFD_ALSA -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache "${dbus_inc[@]}"
        if ((lsmode == 0)); then
            python3 "$here/audio/tests/rtcheck.py" --pb "$here/audio/src/rt-pb.ld" "$here/audio/src/rt-pb.plt" \
                "$d/funeos.map" "$d/funeos" "$bin/$tc_host-objdump"
            local all
            mapfile -t all < <(find "$d" -maxdepth 1 -type f -name 'funeos*' ! -name '*.map' | sort)
            no_hw "$bin/$tc_host-nm" "${all[@]}"
            elf_check "$d/funeos" funeos libc.so.6
        fi
    else
        dbus_for "$bt_out/sysroot/usr"
        compile "$bin/$tc_host-g++" "$d" "-Wl,-T,$here/audio/src/rt.ld -Wl,-Map,$d/funeos.map" \
            "${tc_cpu[@]}" -static -DFD_ALSA -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache "${dbus_inc[@]}"
        ((lsmode)) || python3 "$here/audio/tests/rtcheck.py" "$aout/$arch/rt-probe.map" "$d/funeos.map"
    fi
    if ((lsmode == 0)); then
        [[ $board == v1 || $board == r1 ]] && rescue_guards "$bin" "$d"
        "$bin/$tc_host-strip" "$d/funeos" "$d/funeos-test" "$d/funeos-gen" \
            "$d/funeos-btcheck" "$d/funeos-bipcheck" "$d/funeos-fbprobe" "$d/funeos-fbband" \
            "$d/funeos-fbmsg" "$d/funeos-fblogo" "$d/funeos-fatck" "$d/funeos-fatls" "$d/funeos-gfxbench" \
            "$d/funeos-fwsig" \
            "$d/funeos-flipprobe" "$d/funeos-tornprobe" "$d/funeos-wdt" "$d/funeos-render" \
            "$d/funeos-ptbench" "$d/funeos-generic"
        [[ $board == pb ]] && "$bin/$tc_host-strip" "$d/funeos-ctl"
        [[ $board == a105 ]] && "$bin/$tc_host-strip" "$d/funeos-drmprobe" "$d/funeos-abrefill" "$d/funeos-kernbench" \
            "$d/funeos-gcprobe" "$d/funeos-gc2d" "$d/funeos-blitbench" "$d/funeos-gl" "$d/funeos-gltest" "$d/funeos-glerr"
        ((net)) && "$bin/$tc_host-strip" "$d/funeos-svcprobe" "$d/funeos-svcexe" "$d/funeos-svcdemo" \
            "$d/funeos-tidal" "$d/funeos-canvastest" "$d/funeos-web"
        local outs
        mapfile -t outs < <(find "$d" -maxdepth 1 -type f -name 'funeos*' ! -name '*.map' | sort)
        repro_check "$repo" "$cache" "$out" "$bt_out" -- "${outs[@]}"
        echo "build.sh: $d/funeos $(stat -c %s "$d/funeos") bytes"
    fi
    ((net)) && svc_out
    ((net)) && web_out
    return 0
}

web_out() {
    ((lsmode == 0)) || return 0
    rm -rf "${out:?}/web"
    mkdir -p "$out/web"
    : > "$out/web/manifest"
    echo "build.sh: $out/web, empty manifest"
}

qjs_build() {
    [[ -x $qjs_dir/qjs ]] && return 0
    local t
    mkdir -p "$cache/src"
    fetch "$qjs_url" "$cache/quickjs-$qjs_ver.tar.xz" "$qjs_sha"
    t=$(mktemp -d "$qjs_dir.part.XXXXXX")
    tar -C "$t" --strip-components=1 -xJf "$cache/quickjs-$qjs_ver.tar.xz"
    make -C "$t" -j"$jobs" qjs > "$t/make.log" 2>&1 ||
        { tail -n 20 "$t/make.log" >&2; rm -rf "${t:?}"; echo "build.sh: qjs $qjs_ver failed to build" >&2; exit 1; }
    mv -T "$t" "$qjs_dir" 2> /dev/null || rm -rf "${t:?}"
    [[ -x $qjs_dir/qjs ]] || { echo "build.sh: no $qjs_dir/qjs after the qjs $qjs_ver build" >&2; exit 1; }
    echo "build.sh: $qjs_dir/qjs"
}

svc_out() {
    local h=$out/svc-host ob=$out/svc-host/obj ver s f id kind list svcs=() srcs=(tools/svcimage.cpp svc/builtin.cpp) objs=()
    local tls=0 mbt=() extra=() c m
    lconf=$board-svc
    out_dir=$h
    if ((lsmode == 0)); then
        ver=$(g++ --version | head -n 1)
        mkdir -p "$ob"
        stale "$h"
    fi
    list=$("$repo/build/lib/svcpack.sh" list) || exit 1
    [[ -z $list ]] || mapfile -t svcs <<< "$list"
    for s in "${svcs[@]}"; do
        id=${s%% *}
        [[ -n ${svc_src[$id]:-} ]] || { echo "build.sh: build/lib/svc.txt names $id, svc_src has no sources for it" >&2; exit 1; }
        read -r -a objs <<< "${svc_src[$id]}"
        srcs+=("${objs[@]}")
        [[ " ${svc_tls[*]} " == *" $id "* ]] && tls=1
    done
    srcs+=("${svc_link[@]}")
    mapfile -t srcs < <(printf '%s\n' "${srcs[@]}" | awk '!seen[$0]++')
    for s in "${srcs[@]}"; do
        extra=()
        [[ $s == svc/tidal/* || $s == lib/seal.cpp || $s == net/tls.cpp ]] && extra=("${mflags[@]}")
        [[ $s == svc/tidal/embedded.cpp ]] && extra+=(-I"$out/tests/tidal/none")
        pool object "$ob/${s//\//_}.o" g++ "${flags[@]}" "${extra[@]}" -c "$here/$s"
    done
    if ((tls)); then
        for c in "$mbt_dir"/library/*.c "$here/net/mbedtls_alt.c"; do
            m=$(basename "${c%.c}")
            pool object "$ob/mbt_$m.o" gcc -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" -I"$mbt_dir/library" -c "$c"
            mbt+=("$ob/mbt_$m.o")
        done
    fi
    drain
    local link=()
    for s in "${svc_link[@]}"; do
        link+=("$ob/${s//\//_}.o")
    done
    pool binary "$h/funeos-svcimage" g++ "$ob/tools_svcimage.cpp.o" "$ob/svc_builtin.cpp.o" "${link[@]}"
    for s in "${svcs[@]}"; do
        id=${s%% *}
        objs=()
        for f in ${svc_src[$id]}; do
            objs+=("$ob/${f//\//_}.o")
        done
        [[ " ${svc_tls[*]} " == *" $id "* ]] && objs+=("${mbt[@]}" -Wl,--gc-sections)
        pool binary "$h/funeos-$id" g++ "${objs[@]}" "${link[@]}" -lpthread
    done
    drain
    ((lsmode == 0)) || return 0
    rm -rf "${out:?}/svc"
    for s in "${svcs[@]}"; do
        read -r id kind <<< "$s"
        [[ -f $out/$arch/funeos-$id ]] || { echo "build.sh: no $out/$arch/funeos-$id for build/lib/svc.txt" >&2; exit 1; }
        install -D -m 755 "$out/$arch/funeos-$id" "$out/svc/$id/funeos-$id"
        "$h/funeos-$id" manifest "$out/svc/$id/manifest" "$kind"
        "$h/funeos-svcimage" manifest "$out/svc/$id/manifest" > /dev/null
        echo "build.sh: $out/svc/$id $kind, $(stat -c %s "$out/svc/$id/funeos-$id") bytes"
    done
}

src_set rec_lib
rec_lib=("${took[@]}")
src_set rec_tests
rec_tests=("${took[@]}")
src_set rec_deny
rec_deny=("${took[@]}")
rec_names=("fd::ab_write(" "fd::bcb_write(" "fd::boot_target(")
rec_gz_max=1523754

rec_deps() {
    mkdir -p "$cache/inc" "$cache/src"
    fetch "$stb_url" "$cache/inc/stb_truetype.h" "$stb_sha"
    mkdir -p "$qr_dir"
    fetch "$qr_url/qrcodegen.h" "$qr_dir/qrcodegen.h" "$qr_h_sha"
    fetch "$font_url" "$cache/Selawik_Release.zip" "$font_sha"
    mkdir -p "$out/fonts"
    unzip -o -q -j "$cache/Selawik_Release.zip" selawkl.ttf selawk.ttf selawkb.ttf selawksl.ttf -d "$out/fonts"
    fetch "$ofl_url" "$cache/Selawik-LICENSE.txt" "$ofl_sha"
    cp "$cache/Selawik-LICENSE.txt" "$out/fonts/OFL.txt"
    shaper_src
}

rec_compile() {
    local cxx=$1 dir=$2 map=$3 kind=$4
    shift 4
    local cc=${cxx%g++}gcc ver ob=$dir/obj s o c m srcs=() objs=() xobj=() tobj=() extra=()
    local rflags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -ffunction-sections -fdata-sections
        -I"$cache/inc" "${board_flags[@]}")
    lconf=$board-${dir##*/}
    out_dir=$dir
    guard
    if ((lsmode == 0)); then
        ver=$("$cxx" --version | head -n 1)
        "$here/tools/generic.sh" "$here" "$out" -I"$cache/inc" -I"$qr_dir"
        "$here/tools/nocursor.sh" "$here" "$repo/installer" "$repo/build"
        "$here/tools/npsites.sh" "$here"
        "$here/tools/palcheck.sh" "$here"
        mkdir -p "$ob"
        stale "$dir"
    fi
    for c in "$fb_dir"/lib/*.c; do
        m=$(basename "${c%.c}")
        pool object "$ob/fb_$m.o" "$cc" -O2 -w -ffunction-sections -fdata-sections "${fbflags[@]}" "$@" -c "$c"
        xobj+=("$ob/fb_$m.o")
    done
    pool object "$ob/harfbuzz.o" "$cxx" -DHB_TINY -Os -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
        "$@" -c "$hb_dir/src/harfbuzz.cc"
    xobj+=("$ob/harfbuzz.o")
    srcs=("${rec_lib[@]}" rec/main.cpp)
    if [[ $kind == host ]]; then
        srcs+=(gfx/png.cpp "${rec_tests[@]}")
    else
        srcs+=("${rec_deny[@]}")
    fi
    for s in "${srcs[@]}"; do
        o=$ob/${s//\//_}.o
        extra=()
        [[ $s == gfx/stb.cpp ]] && extra=(-w)
        [[ $s == gfx/bidi.cpp ]] && extra=(-I"$fb_dir/lib")
        [[ $s == gfx/shape.cpp ]] && extra=(-I"$hb_dir/src")
        [[ $s == rec/main.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"")
        pool object "$o" "$cxx" "${rflags[@]}" "$@" "${extra[@]}" -c "$here/$s"
    done
    drain
    for s in "${rec_lib[@]}"; do
        objs+=("$ob/${s//\//_}.o")
    done
    for s in "${rec_tests[@]}"; do
        tobj+=("$ob/${s//\//_}.o")
    done
    if [[ $kind == host ]]; then
        pool binary "$dir/funeos-pbrec" "$cxx" "$@" "${objs[@]}" "$ob/rec_main.cpp.o" "$ob/gfx_png.cpp.o" "${xobj[@]}" \
            -Wl,--gc-sections -lpthread
        pool binary "$dir/funeos-test" "$cxx" "$@" "${objs[@]}" "${tobj[@]}" "${xobj[@]}" -Wl,--gc-sections -lpthread
    else
        pool binary "$dir/funeos-pbrec" "$cxx" "$@" "${objs[@]}" "$ob/rec_main.cpp.o" "${xobj[@]}" -Wl,--gc-sections \
            -lpthread $map
    fi
    drain
}

rec_host() {
    rec_compile g++ "$host" "" host "${san[@]}"
    echo "build.sh: $host/funeos-pbrec"
}

rec_guards() {
    local bin=$1 d=$2 f=$2/funeos-pbrec ob=$2/obj o s n p line syms live text bad=() deps=()
    declare -A allow=()
    for s in "${rec_lib[@]}" rec/main.cpp; do
        allow[$ob/${s//\//_}.o]=1
    done
    while read -r o; do
        [[ $o == "$ob"/* ]] || continue
        n=${o##*/}
        [[ -n ${allow[$o]:-} || $n == fb_*.o || $n == harfbuzz.o ]] || bad+=("the map loads ${o#"$ob"/}")
    done < <(sed -nE 's/^LOAD (.*)$/\1/p' "$d/funeos-pbrec.map")
    grep -qE 'sys_abdata|sys_boottarget' "$d/funeos-pbrec.map" && bad+=("the map names a sys_abdata or sys_boottarget object")
    syms=$("$bin/$tc_host-nm" -C "$f")
    live=$("$bin/$tc_host-nm" -C --defined-only "$ob/sys_abdata.cpp.o" "$ob/sys_boottarget.cpp.o")
    for n in "${rec_names[@]}"; do
        grep -qF -- "$n" <<< "$syms" && bad+=("$f has $n")
        grep -qF -- "$n" <<< "$live" || bad+=("sys/abdata.cpp and sys/boottarget.cpp no longer define $n")
    done
    for s in "${rec_lib[@]}" rec/main.cpp; do
        o=$ob/${s//\//_}.o
        line=$(sed -e ':a' -e '/\\$/{N;s/\\\n//;ba' -e '}' -e q "$o.d")
        read -r -a deps <<< "${line#*:}"
        mapfile -t deps < <(realpath -ms -- "${deps[@]}")
        for p in "${deps[@]}"; do
            [[ $p == "$here"/sys/* || $p == "$here"/app/* ]] && bad+=("$s includes ${p#"$here"/}")
        done
    done
    text=$(strings -a "$f")
    grep -qF /dev/watchdog <<< "$text" && bad+=("$f names /dev/watchdog")
    grep -qE 'ld-linux|/vendor/|/usr/lib' <<< "$text" && bad+=("$f names ld-linux, /vendor/ or /usr/lib")
    "$bin/$tc_host-readelf" -d "$f" | grep -q 'There is no dynamic section' || bad+=("$f has a dynamic section")
    "$bin/$tc_host-readelf" -l "$f" | grep -q INTERP && bad+=("$f has an INTERP header")
    if ((${#bad[@]})); then
        printf 'build.sh: pbrec guard: %s\n' "${bad[@]}" >&2
        exit 1
    fi
    no_hw "$bin/$tc_host-nm" "$f"
    echo "build.sh: pbrec guards pass: link set, writers, headers, watchdog, static, audio"
}

rec_dev() {
    if ((lsmode == 0)); then
        toolchain
        arch_check dev
    fi
    local bin=$cache/$tc_name/bin d=$out/$arch f=$out/$arch/funeos-pbrec size gz
    rec_compile "$bin/$tc_host-g++" "$d" "-Wl,-Map,$d/funeos-pbrec.map" dev "${tc_cpu[@]}" -static -DFD_ALSA \
        -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache
    ((lsmode == 0)) || return 0
    rec_guards "$bin" "$d"
    "$bin/$tc_host-strip" "$f"
    repro_check "$repo" "$cache" "$out" -- "$f"
    size=$(stat -c %s "$f")
    gz=$(gzip -9c "$f" | wc -c)
    echo "build.sh: $f $size bytes, gzip -9 $gz bytes"
    ((gz <= rec_gz_max)) || { echo "build.sh: $f gzip -9 $gz bytes, over $rec_gz_max" >&2; exit 1; }
    echo "pbrec: ok $size bytes, gzip -9 $gz bytes, sha256 $(sha256sum "$f" | cut -d' ' -f1)"
}

rec_shots() {
    local s
    [[ -x $host/funeos-pbrec ]] || { echo "build.sh: no $host/funeos-pbrec, run build.sh host" >&2; return 1; }
    rm -rf "${out:?}/shots"
    mkdir -p "$out/shots"
    for s in menu confirmwipe slotb fallback foreignwipe invalid writing failed park noslot tools install installcard \
        rootold statefail statefailinstall erase progress40 progressdots progresspaused progresswake progressend done \
        failedlong stopped norow mount mountdialog mountsure mounthead mountlong bcblong reasonlong confirmblockie; do
        env BLOCKIE_REC_FONTS="$out/fonts" "$host/funeos-pbrec" --shot "$s" "$out/shots/pbrec-$s.png" ||
            { echo "build.sh: pbrec shot $s failed" >&2; return 1; }
    done
    for s in motion-pivot motion-pivotdrag motion-dialog motion-toast motion-glow motion-dots motion-push motion-pop \
        motion-flash motion-scroll motion-fling motion-flashmount; do
        mkdir -p "$out/shots/pbrec-$s"
        env BLOCKIE_REC_FONTS="$out/fonts" "$host/funeos-pbrec" --shot "$s" "$out/shots/pbrec-$s" ||
            { echo "build.sh: pbrec shot $s failed" >&2; return 1; }
    done
}

net_fixtures() {
    "$here/tests/netfix.sh" "$@" "$out/fixtures/net" "$mbt_dir" "$here/net/funeos_net_mbedtls.h"
}

fixtures() {
    local stamp tv
    if [[ -n ${FUNEOS_TOOLVER:-} ]]; then
        tv=$(< "$FUNEOS_TOOLVER")
    else
        tv=$("$here/tests/toolver.sh")
    fi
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
    stamp=$( (cat "$here/tests/photofix.sh"; echo "$tv") | sha256sum | cut -c1-16)
    if [[ ! -f $out/fixtures/render/.stamp || $(cat "$out/fixtures/render/.stamp") != "$stamp" ]]; then
        "$here/tests/photofix.sh" "$out/fixtures/render" "$cache"
        echo "$stamp" > "$out/fixtures/render/.stamp"
    fi
    ((net)) || return 0
    stamp=$( (cat "$here/tests/netfix.sh" "$here/net/funeos_net_mbedtls.h" "$here/net/mbedtls_alt.c" "$repo/build/lib/cacerts.sh"
        echo "$tv") | sha256sum | cut -c1-16)
    if [[ ! -f $out/fixtures/net/.stamp || $(cat "$out/fixtures/net/.stamp") != "$stamp" ]]; then
        net_fixtures
        echo "$stamp" > "$out/fixtures/net/.stamp"
    fi
}

suite() {
    local t=$1 d=$tests_dir/$1 rc=0
    mkdir -p "$d"
    env "${senv[@]}" TMPDIR="$d" FUNEOS_TEST_SUITE="$t" FUNEOS_TEST_DBUS="$bt_out/host/bin/dbus-daemon" timeout -k 10 "$suite_secs" \
        "${ipcns[@]}" "$host/funeos-test" "$tokens" "$out/fonts" "$fall" "$out/fixtures" "$here/link" > "$d.log" 2>&1 || rc=$?
    echo "$rc" > "$d.rc"
}

run_tests() {
    "${ipcns[@]}" true 2> /dev/null ||
        { echo "build.sh: tests need unprivileged user and IPC namespaces (${ipcns[*]})" >&2; return 1; }
    if [[ $board != pbrec ]]; then
        fixtures
        "$here/tests/cardwrite.sh"
        "$here/tests/rulesid.sh"
    fi
    "$here/tests/generic.sh"
    "$here/tests/engine.sh"
    "$here/tests/app.sh"
    "$here/tests/apptest.sh"
    "$here/tests/nocursor.sh"
    "$here/tests/npsites.sh"
    "$here/tests/palcheck.sh"
    ((net)) && "$here/tests/scroblog.sh"
    "$here/tests/hwname.sh"
    python3 "$here/tools/cases.py" check "$here"
    local names t sum list rc n=0 f=0 bad=() want=() s
    guard
    [[ -x $host/funeos-test ]] || { echo "build.sh: no $host/funeos-test, run build.sh host" >&2; return 1; }
    list=$(env "${senv[@]}" FUNEOS_TEST_SUITE=list "$host/funeos-test") ||
        { echo "build.sh: funeos-test list failed" >&2; return 1; }
    [[ -n $list ]] || { echo "build.sh: funeos-test lists no suites" >&2; return 1; }
    mapfile -t names <<<"$list"
    if ((${#tcases[@]})) && [[ ${tcases[*]} != all ]]; then
        for t in "${tcases[@]}"; do
            s=${t%%:*}
            [[ $s == audio ]] && continue
            if [[ " ${names[*]} " != *" $s "* ]]; then
                bad+=("$t")
                continue
            fi
            [[ " ${want[*]} " == *" $s "* ]] || want+=("$s")
        done
        ((${#bad[@]} == 0)) || echo "build.sh: FUNEOS_TEST_CASES ${bad[*]}, no such suite on $board"
        bad=()
        [[ -n $only ]] || ((${#picks[@]} || ${#want[@]})) ||
            { echo "build.sh: FUNEOS_TEST_CASES names no suite of $board" >&2; return 1; }
    fi
    if [[ -n $only ]]; then
        [[ $only == list ]] && { printf '%s\n' "${names[@]}"; return 0; }
        [[ " ${names[*]} " == *" $only "* ]] || { echo "build.sh: FUNEOS_TEST_SUITE $only names no suite" >&2; return 1; }
        names=("$only")
    fi
    if ((${#picks[@]})); then
        bad=()
        for t in "${picks[@]}"; do
            [[ " ${names[*]} " == *" $t "* ]] || bad+=("$t")
        done
        ((${#bad[@]} == 0)) || { echo "build.sh: FUNEOS_TEST_SUITES ${bad[*]} names no suite" >&2; return 1; }
        names=("${picks[@]}")
    fi
    if ((${#want[@]})) && [[ -z $only ]] && ((${#picks[@]} == 0)); then
        mapfile -t names < <(for t in "${names[@]}"; do [[ " ${want[*]} " == *" $t "* ]] && echo "$t"; done)
    fi
    [[ $rig == none ]] || echo "build.sh: FUNEOS_TEST_A105 $rig"
    rm -rf "$tests_dir"
    local gls=0
    [[ -n $scene_set && " ${names[*]} " == *" scene "* ]] && gls=1
    [[ " ${tcases[*]} " == *" scene:"* && " ${tcases[*]} " != *" scene:scene_gpu_pan "* ]] && gls=0
    ((gls)) && rm -f "$scene_set"
    for t in "${names[@]}"; do
        pool suite "$t"
    done
    drain
    if ((gls)); then
        if [[ $(cat "$tests_dir/scene.rc") != 0 ]]; then
            rm -f "$scene_set" "$scene_set.tmp"
        elif [[ -f $scene_set ]]; then
            echo "build.sh: $scene_set sha256 $(sha256sum "$scene_set" | cut -d' ' -f1)"
        fi
    fi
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

record() {
    local s rc=0 n f=$out/scene-record.txt parts=()
    [[ -z $only ]] || { echo "build.sh: record runs its own suites, unset FUNEOS_TEST_SUITE" >&2; return 2; }
    picks=(scenenav scenesys scene)
    rm -f "${f:?}"
    export FUNEOS_SCENE_RECORD=1
    (run_tests) &
    wait "$!" || rc=$?
    for s in "${picks[@]}"; do
        parts+=("$tests_dir/$s/$s-$board.txt")
        [[ -f ${parts[-1]} ]] || { echo "build.sh: suite $s wrote no $s-$board.txt, no record" >&2; return 1; }
        grep -qE '^(PASS|FAIL): [0-9]+ checks, [0-9]+ failed$' "$tests_dir/$s.log" ||
            { echo "build.sh: suite $s ended with no summary line, no record" >&2; return 1; }
    done
    cat "${parts[@]}" > "$f.tmp"
    mv "$f.tmp" "$f"
    n=$(grep -c '^family ' "$f") || true
    echo "build.sh: scene record $f, $n families, rc $rc"
    return "$rc"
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
    for d in demo demo-props demo-big demo-cue demo-group demo-lybg; do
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

demo_lybg() {
    rm -rf "$out/demo-lybg"
    cp -a "$out/demo" "$out/demo-lybg"
    cp -a "$out/fixtures/lybg" "$out/demo-lybg/root/"
    find "$out/demo-lybg/root" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$out/demo-lybg/root" "$out/demo-lybg/data" "$out/demo-lybg" > /dev/null
}

demo_props() {
    rm -rf "$out/demo-props"
    cp -a "$out/demo" "$out/demo-props"
    mkdir -p "$out/demo-props/root/dsd"
    cp "$out/fixtures/hires/tagged.dsf" "$out/demo-props/root/dsd/"
    find "$out/demo-props/root" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$out/demo-props/root" "$out/demo-props/data" "$out/demo-props" > /dev/null
}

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
    [[ ($screen == lybg:* && $screen != lybg:*:tidal) || $screen == lydim:* || $screen == lyscene:lyplain* ]] &&
        d=$out/demo-lybg
    [[ $screen == lycue:* || $screen == lyslide:*:cue* ]] && d=$out/demo-cue
    [[ $screen == big:* ]] && d=$out/demo-big screen=${screen#big:}
    [[ $screen == group:* ]] && d=$out/demo-group screen=${screen#group:}
    [[ $screen == cue:* ]] && d=$out/demo-cue screen=${screen#cue:}
    d=$d$size
    local art=art
    [[ $screen == bd* || $screen == abl* || $screen == lydim* || $screen == lyfade* ]] && art=art-bd
    [[ $screen == lyind:*:white ]] && art=art-white
    [[ $screen == lydim:*:none ]] && art=art-none
    [[ $screen == lybg:* && $screen != lybg:*:tidal ]] && art=art-bd
    [[ $screen == lybg:*:none ]] && art=art-none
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
        FUNEOS_SHOT_PICTURES="$out/fixtures/img" FUNEOS_SHOT_SVCROWS="$out/fixtures/tidalrows" "$bin" || rc=$?
    rmdir "$mt"
    return $rc
}

shot_todo() {
    . "$here/tests/shots.sh"
    todo=()
    local s j f g hit keep=()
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
    local dup
    dup=$(for j in "${todo[@]}"; do f=${j%%|*}; echo "${f##*/}"; done | sort | uniq -d)
    [[ -z $dup ]] || { echo "build.sh: shots listed twice on $board: ${dup//$'\n'/ }" >&2; return 1; }
    ((${#shot_only[@]})) || return 0
    for g in "${shot_only[@]}"; do
        hit=0
        for j in "${todo[@]}"; do
            f=${j%%|*}
            f=${f##*/}
            [[ ${f%.png} == $g ]] && { hit=1; break; }
        done
        ((hit)) || { echo "build.sh: FUNEOS_SHOT_ONLY $g matches no shot on $board" >&2; return 1; }
    done
    for j in "${todo[@]}"; do
        f=${j%%|*}
        f=${f##*/}
        for g in "${shot_only[@]}"; do
            [[ ${f%.png} == $g ]] && { keep+=("$j"); break; }
        done
    done
    todo=("${keep[@]}")
}

shots() {
    local todo=()
    shot_todo
    fixtures
    demo
    demo_props
    demo_lybg
    demo_big
    demo_cue
    demo_group
    ((${#large_list[@]})) && demo_large
    if ((net)); then
        rm -rf "${out:?}/fixtures/tidalrows" "${out:?}/tmp/tidalrows"
        mkdir -p "$out/fixtures/tidalrows" "$out/tmp/tidalrows"
        env TMPDIR="$out/tmp/tidalrows" FUNEOS_TEST_SUITE=tidalrows FUNEOS_TIDAL_ROWS="$out/fixtures/tidalrows" \
            "${ipcns[@]}" "$out/host/funeos-test" "$tokens" "$out/fonts" "$fall" "$out/fixtures" "$here/link" > "$out/tmp/tidalrows.log" 2>&1 ||
            { tail -n 20 "$out/tmp/tidalrows.log" >&2; echo "build.sh: no tidal rows for the shots" >&2; return 1; }
    fi
    rm -rf "$out/shots" "${out:?}"/tmp/mnt.*
    mkdir -p "$out/shots"
    local pooled=() failed=0 j file screen size
    for j in "${todo[@]}"; do
        IFS='|' read -r file screen size <<< "$j"
        ((${#pooled[@]} < jobs)) || wait_one || failed=1
        slot shot "$out/host/funeos" "$file" "$screen" "$size"
        pooled+=("$!")
    done
    while ((${#pooled[@]})); do
        wait_one || failed=1
    done
    ((!failed)) || { echo "build.sh: a shot failed" >&2; return 1; }
    local pre f sums
    for pre in "" large-; do
        sums=()
        for f in "$out/shots/${pre}settings-500.png" "$out/shots/${pre}settings-1200-pivot-"{effects,library,display,screens,power,connect,system}.png; do
            [[ -f $f ]] && sums+=("$(md5sum < "$f")")
        done
        (($(printf '%s\n' "${sums[@]}" | sort -u | grep -c .) == ${#sums[@]})) ||
            { echo "build.sh: two ${pre}settings pivot shots are the same picture" >&2; return 1; }
    done
}

if ((lsmode)); then
    set -f
    case ${FUNEOS_LISTS_TARGET:-} in
        host)
            if [[ $board == pbrec ]]; then
                rec_host
            else
                build_host
                ((net == 0 || asan || tsan)) || net_fixtures --lists "$board-fixtures" >&"$lsfd"
            fi ;;
        dev) if [[ $board == pbrec ]]; then rec_dev; else build_dev; fi ;;
        probe) lconf=$board-probe probe ;;
        *) echo "build.sh: FUNEOS_LISTS_TARGET ${FUNEOS_LISTS_TARGET:-}, want host, dev or probe" >&2; exit 2 ;;
    esac
    exit 0
fi
case $what in
    host | dev | "$arch" | all) tables_check ;;
esac
case $what in
    test | record | shots | shotenv | all) fonts_check ;;
esac
if [[ $board == pbrec ]]; then
    guard
    case $what in
        host) rec_deps; rec_host ;;
        test) run_tests ;;
        all)
            rec_deps
            if [[ $asan == 1 || $tsan == 1 ]]; then
                (rec_host)
            else
                toolchain
                arch_check dev
                (rec_dev) &
                dev_pid=$!
                (rec_host)
            fi
            run_tests
            [[ -z ${dev_pid:-} ]] || wait "$dev_pid" ;;
        dev | "$arch")
            [[ $asan == 0 && $tsan == 0 ]] || { echo "build.sh: BOARD=pbrec dev takes no FUNEOS_ASAN or FUNEOS_TSAN" >&2; exit 2; }
            rec_deps
            rec_dev ;;
        shots) rec_shots ;;
        gen) rec_deps ;;
        gen-dev) rec_deps; toolchain ;;
        *) echo "usage: BOARD=pbrec build.sh [all|host|dev|$arch|test|shots|lists|gen|gen-dev]" >&2; exit 2 ;;
    esac
    exit 0
fi
if ((${#shot_only[@]})); then
    todo=()
    shot_todo || exit 2
fi
guard
if [[ $asan == 1 || $tsan == 1 ]]; then
    case $what in
        host) deps; build_host ;;
        test) run_tests ;;
        all) deps; fixtures; (build_host); run_tests ;;
        *) echo "usage: FUNEOS_ASAN=1 or FUNEOS_TSAN=1 build.sh [all|host|test]" >&2; exit 2 ;;
    esac
    exit 0
fi
case $what in
    host) deps; build_host ;;
    dev | "$arch") deps; build_dev ;;
    gen | gen-dev)
        deps
        if [[ $what == gen-dev ]]; then
            toolchain
            [[ $arch != a64g ]] || { sysroot_unpack; dbus_for "$sysroot/usr"; }
        fi
        "$here/audio/build.sh" "$what" "$out/audio" > "$out/audio-$what.log" 2>&1 ||
            { tail -n 20 "$out/audio-$what.log" >&2; exit 1; }
        "$here/tools/tokens.sh" land "$out/generic/land/ui" > /dev/null ;;
    probe) probe ;;
    table) table_out ;;
    test) run_tests ;;
    record) record ;;
    shots) shots ;;
    shotlist)
        todo=()
        shot_todo
        for j in "${todo[@]}"; do
            f=${j%%|*}
            f=${f##*/}
            echo "${f%.png}"
        done ;;
    shotenv)
        "$here/tests/toolver.sh"
        (cd "$fall" && find . -type f -printf '%P\n' | sort | xargs -r -d '\n' md5sum | sed 's/^/font /') ;;
    all)
        deps
        toolchain
        arch_check dev
        audio all
        audio_built=1
        fixtures
        (build_dev) &
        dev_pid=$!
        (build_host)
        (run_tests) &
        tests_pid=$!
        if ((shots_on)); then
            (shots)
        fi
        wait "$tests_pid"
        wait "$dev_pid"
        ;;
    *) echo "usage: build.sh [all|host|dev|$arch|probe|table|test|record|shots|shotlist|shotenv|source|lists|gen|gen-dev]" >&2; exit 2 ;;
esac
