#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
board=${BOARD:-ap80}
net=0
case $board in
    ap80) net=0 board_flags=(-DFD_NET=0 -DFD_MIP_X888) bdw=360 tokens=$here/ui/tokens.txt out=${FUNEOS_PLAYER_OUT:-$here/out}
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
    dx160) net=1 board_flags=(-DFD_BOARD_DX160 -DFD_NET=1) bdw=1080 tokens=$here/ui/tokens-dx160.txt
        out=${FUNEOS_PLAYER_OUT:-$here/out}/dx160 stock_root= arch=a64 ;;
    a30) net=1 board_flags=(-DFD_BOARD_A30 -DFD_NET=1) bdw=480 tokens=$here/ui/tokens-r1.txt
        out=${FUNEOS_PLAYER_OUT:-$here/out}/a30 stock_root= arch=a32 ;;
    a40) net=1 board_flags=(-DFD_BOARD_A40 -DFD_NET=1) bdw=480 tokens=$here/ui/tokens-r1.txt
        out=${FUNEOS_PLAYER_OUT:-$here/out}/a40 stock_root= arch=a32 ;;
    a50) net=1 board_flags=(-DFD_BOARD_A50 -DFD_NET=1) bdw=480 tokens=$here/ui/tokens-r1.txt
        out=${FUNEOS_PLAYER_OUT:-$here/out}/a50 stock_root= arch=a32 ;;
    r4) net=0 board_flags=(-DFD_BOARD_R4 -DFD_NET=0) bdw=750 tokens=$here/ui/tokens-r4.txt
        out=${FUNEOS_PLAYER_OUT:-$here/out}/r4 stock_root= arch=a64 ;;
    m500) net=1 board_flags=(-DFD_BOARD_M500 -DFD_NET=1) bdw=720 tokens=$here/ui/tokens-a105.txt
        out=${FUNEOS_PLAYER_OUT:-$here/out}/m500 stock_root= arch=a64 ;;
    *) echo "build.sh: BOARD $board, want ap80, v1, r1, a105, pb, pbrec, dx160, a30, a40, a50, r4 or m500" >&2; exit 2 ;;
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
glpool=0
if ((lsmode == 0)) && [[ $what != arch ]]; then
    "$repo/build/lib/facts.sh" "$board"
    "$here/tools/boardifs.sh" "$here"
    [[ -f $out/board.facts ]] || { echo "build.sh: build/lib/facts.sh wrote no $out/board.facts" >&2; exit 1; }
    glrc=0
    glv=$("$repo/build/lib/trait.sh" "$board" kGlLoss 2>&1) || glrc=$?
    ((glrc <= 1)) || { echo "$glv" >&2; exit 1; }
    ((glrc)) || glpool=1
    ckern=$("$repo/build/lib/trait.sh" "$board" kCodecKernel)
    if [[ -n $ckern ]]; then
        cpins=$(awk -v b="name=$board" '{n = 0; p = ""; for (i = 1; i <= NF; i++) {if ($i == b) n = 1; if ($i ~ /^kpins=/) p = substr($i, 7)}}
            n {print p; exit}' "$here/board/boards.txt")
        [[ -n $cpins ]] ||
            { echo "build.sh: board $board pins kCodecKernel and has no kpins in player/board/boards.txt" >&2; exit 1; }
        [[ -f $repo/$cpins ]] || { echo "build.sh: no $cpins, the kpins of board $board" >&2; exit 1; }
        [[ $(sed -n 's/^banner //p' "$repo/$cpins") == "$ckern" ]] ||
            { echo "build.sh: kCodecKernel of board $board is not the banner line of $cpins" >&2; exit 1; }
        crows=$("$repo/build/lib/trait.sh" "$board" kCodecPorts)
        IFS=, read -r -a cports <<< "$crows"
        for cport in "${cports[@]}"; do
            csize=$(awk -v p="${cport%%:*}" '$1 == "port" && $2 == p {print $3}' "$repo/$cpins")
            [[ $csize =~ ^[0-9]+$ && $cport =~ ^[a-z0-9_]+:([0-9]+)$ ]] && ((10#${BASH_REMATCH[1]} == 10#$csize + 8)) ||
                { echo "build.sh: board $board writes ${cport#*:} bytes to codec port ${cport%%:*}," \
                    "want its $cpins size ${csize:-(no port line)} plus 8" >&2; exit 1; }
        done
    fi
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
rules=@rules art_rules=@artrules kinds=@kinds
if ((lsmode == 0)); then
    rules=$("$here/tools/rulesid.sh" "$here")
    art_rules=$("$here/tools/rulesid.sh" "$here" art)
    [[ -f $repo/build/release/kinds.txt ]] || { echo "build.sh: no build/release/kinds.txt" >&2; exit 2; }
    kinds=
    declare -A kseen=()
    mapfile -t krows < "$repo/build/release/kinds.txt"
    for kn in "${!krows[@]}"; do
        [[ ${krows[kn]} =~ ^([A-Za-z0-9_+][A-Za-z0-9._+-]{0,63})\ (image|player)$ && ${krows[kn]} != *..* ]] ||
            { echo "build.sh: build/release/kinds.txt:$((kn + 1)): want <version> image or <version> player" >&2; exit 2; }
        [[ -z ${kseen[${BASH_REMATCH[1]}]:-} ]] ||
            { echo "build.sh: build/release/kinds.txt:$((kn + 1)): ${BASH_REMATCH[1]} twice" >&2; exit 2; }
        kseen[${BASH_REMATCH[1]}]=1
        kp=false
        [[ ${BASH_REMATCH[2]} == image ]] || kp=true
        kinds+="{\"${BASH_REMATCH[1]}\",$kp},"
    done
    if [[ $board =~ ^a[345]0$ && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]]; then
        nwf=$here/sys/nwinstallers.h nwp=0
        for kr in "${krows[@]}"; do
            kv=${kr% *}
            [[ $kv != "$version" ]] || { nwp=1; break; }
            if ((nwp)); then
                kn=$(grep -cE "^    \{\"$board\", \"${kv//./\\.}\", ([1-9][0-9]*, \"[0-9a-f]{64}\"|0, \"\")\},\$" "$nwf" || true)
                [[ $kn == 1 ]] ||
                    { echo "build.sh: $nwf: $kn rows for $board $kv, want 1 with the bytes and sha256 of its recovery.img, 0 and \"\" if it had none" >&2; exit 2; }
            fi
            [[ $kv != v0.6.1.3 ]] || nwp=1
        done
        ((nwp)) || { echo "build.sh: build/release/kinds.txt has no v0.6.1.3 row before $version" >&2; exit 2; }
    fi
fi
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
[[ $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ && $seq == 0 ]] &&
    { echo "build.sh: FUNEOS_VERSION $version is a release version fwseq.sh refuses (seq 0)" >&2; exit 2; }
testkey=${FUNEOS_SIG_TESTKEY:-0} fwtest=${FUNEOS_SIG_FWTEST:-0}
[[ $testkey == 0 || $testkey == 1 ]] || { echo "build.sh: FUNEOS_SIG_TESTKEY $testkey, want 0 or 1" >&2; exit 2; }
[[ $fwtest == 0 || $fwtest == 1 ]] || { echo "build.sh: FUNEOS_SIG_FWTEST $fwtest, want 0 or 1" >&2; exit 2; }
[[ $testkey == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] &&
    { echo "build.sh: FUNEOS_SIG_TESTKEY=1 with the release version $version" >&2; exit 2; }
[[ $fwtest == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] &&
    { echo "build.sh: FUNEOS_SIG_FWTEST=1 with the release version $version" >&2; exit 2; }
[[ $fwtest == 1 && $board != a105 ]] && { echo "build.sh: FUNEOS_SIG_FWTEST=1 on board $board, want a105" >&2; exit 2; }
[[ $fwtest == 1 && $testkey == 1 ]] && { echo "build.sh: FUNEOS_SIG_FWTEST=1 with FUNEOS_SIG_TESTKEY=1, want one" >&2; exit 2; }
trust=release
[[ $fwtest == 1 ]] && trust=fwtest
[[ $testkey == 1 ]] && trust=testkey
con=${FUNEOS_CON:-0}
[[ $con == 0 || $con == 1 ]] || { echo "build.sh: FUNEOS_CON $con, want 0 or 1" >&2; exit 2; }
[[ $con == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] &&
    { echo "build.sh: FUNEOS_CON=1 with the release version $version" >&2; exit 2; }
devctl=${FUNEOS_DEVCTL:-}
if [[ -z $devctl ]]; then
    devctl=1
    [[ $con == 1 || $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] && devctl=0
fi
[[ $devctl == 0 || $devctl == 1 ]] || { echo "build.sh: FUNEOS_DEVCTL $devctl, want 0 or 1" >&2; exit 2; }
[[ $devctl == 1 && $con == 1 ]] && { echo "build.sh: FUNEOS_DEVCTL=1 with FUNEOS_CON=1" >&2; exit 2; }
sync=${FUNEOS_SYNC:-0}
[[ $sync == 0 || $sync == 1 ]] || { echo "build.sh: FUNEOS_SYNC $sync, want 0 or 1" >&2; exit 2; }
((sync == 0)) || board_flags+=(-DFD_SYNC=1)
hooks=${FUNEOS_WEB_HOOKS:-0}
[[ $hooks == 0 || $hooks == 1 ]] || { echo "build.sh: FUNEOS_WEB_HOOKS $hooks, want 0 or 1" >&2; exit 2; }
[[ $hooks == 1 && $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] &&
    { echo "build.sh: FUNEOS_WEB_HOOKS=1 with the release version $version" >&2; exit 2; }
[[ $asan == 0 || $asan == 1 ]] || { echo "build.sh: FUNEOS_ASAN $asan, want 0 or 1" >&2; exit 2; }
[[ $tsan == 0 || $tsan == 1 ]] || { echo "build.sh: FUNEOS_TSAN $tsan, want 0 or 1" >&2; exit 2; }
[[ $asan == 1 && $tsan == 1 ]] && { echo "build.sh: FUNEOS_ASAN and FUNEOS_TSAN together" >&2; exit 2; }
host=$out/host htarget=host san=()
if [[ $asan == 1 ]]; then
    host=$out/asan htarget=asan
    san=(-fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g -ffile-prefix-map="$repo"=.)
elif [[ $tsan == 1 ]]; then
    host=$out/tsan htarget=tsan
    san=(-fsanitize=thread -fno-omit-frame-pointer -g -ffile-prefix-map="$repo"=.)
fi
stb_url=https://raw.githubusercontent.com/nothings/stb/6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760/stb_truetype.h
stb_sha=ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab
stb_patch_sha=55f2b293eb453bb6703049f70c5376026d44adae8d4c2b47de57eade95e6a0e4
stb_fix_sha=aac5646b2ff0d2ae834d0ab54d51dfdf4d0131f14a09cd94ae6548131d65f9fd
stb_dir=$cache/stb-${stb_fix_sha:0:12}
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
read_rules=@readrules
((lsmode)) || read_rules=$({ cat "$here"/read/* "$here"/gfx/flow.* "$here"/lib/{art.cpp,jmemarena.c,jpegio.h}
    echo "$jpeg_ver $spng_ver $zlib_ver"; } | md5sum | cut -c1-16)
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
noto_th=NotoSansThai-v2.002
noto_th_url=https://github.com/notofonts/thai/releases/download/$noto_th/$noto_th.zip
noto_th_sha=af889cc673fc714060ce5e4e088fbad32aa4c0571a19958efeaff128a22da485
noto_th_w=(Light Regular)
noto_dv=NotoSansDevanagari-v2.007
noto_dv_url=https://github.com/notofonts/devanagari/releases/download/$noto_dv/$noto_dv.zip
noto_dv_sha=820c7da45b1e63562cb41c0a8cac5d9a4202312043a3a040ed1325857ef469b1
noto_lo=NotoSansLao-v2.003
noto_lo_url=https://github.com/notofonts/lao/releases/download/$noto_lo/$noto_lo.zip
noto_lo_sha=5a87c31b1a40ef8147c1e84437e5f0ceba2d4dbbfc0b56a65821ad29870da8c0
noto_lgc=NotoSans-v2.015
noto_lgc_url=https://github.com/notofonts/latin-greek-cyrillic/releases/download/$noto_lgc/$noto_lgc.zip
noto_lgc_sha=0c34df072a3fa7efbb7cbf34950e1f971a4447cffe365d3a359e2d4089b958f5
lgc=NotoSans-Regular
serif=NotoSerifJP-Regular
serif_rel=Serif2.003
serif_url=https://github.com/notofonts/noto-cjk/releases/download/$serif_rel/12_NotoSerifJP.zip
serif_sha=53bdd2a6e4eb63bf24f7890e018dddb94366e3555d0814c72b74fbb128f328f0
serif_cut_sha=684948188a1ebbbcac8952e5884fd9aa636e76f75d4fe47d85130dd0ca0bc90d
lgc_cut_sha=f586edd45451a30d77a199bd22b3b6bc6c03f26770683325d7e8520019f0fc50
korean_cut_sha=9fa31da6d3381ce45ec74195141599fa0b9ccca983b1d2eb9289a78b14054be9
ft_ver=4.63.0
ft_url=https://files.pythonhosted.org/packages/2c/47/c99d5268f354002ce80f8d029cd9d7d872969da1de8b93d32de4dc56d6f4/fonttools-$ft_ver-py3-none-any.whl
ft_sha=445af2eab030a16b9171ea8bdda7ebf7d96bda2df88ee182a464252f6e05e20d
declare -A noto_sha=([NotoSans-Regular.ttf]=f3961a9cde016d41a4879aecda1474d3a36d6bf54fa0e4643de029cc2248b0e8
    [NotoSans-OFL.txt]=cee9892f9f0cc8fe882c9e9537ee6a89621d86ee7ceaf70b02e2b2b1c25c061a
    [NotoSansArabic-Light.ttf]=5d3a69f96142d4e11b27f65704f75d00fc69775b78fa041378a9f907af28fe01
    [NotoSansArabic-OFL.txt]=a7a5a25eb188bf1cd96982030d53e23c33485c69b1044a562254226857ee13af
    [NotoSansDevanagari-Regular.ttf]=9c7d935139ea6a1e6ad9dbac4f6d27ece1e04bca8123c8888d00a0f9df4724cd
    [NotoSansDevanagari-OFL.txt]=a216f6f8d85c7228093e0ee5e258d9d377e6671f68acb4db1930b29583d0f331
    [NotoSansHebrew-Light.ttf]=3b0373eb776e76628e63b82e1698938f3174d7b45fc7f1a1abb761c23774f52c
    [NotoSansHebrew-OFL.txt]=9b9fe028b5ba74d231659a1bbaf0ed09b11e759d1ca6a070999e16d151616b47
    [NotoSansLao-Regular.ttf]=d3976b0ac08702c54999ff42eae295d1597fd73b44e0c57d7f4917524e18afbe
    [NotoSansLao-OFL.txt]=a42993999944845fb5af693ea678a372a053db1f0981d55e911dcfa9d330f279
    [NotoSansThai-Light.ttf]=a4d69e70e373d0b1cb8429791d8a65918683ab2d22032d7d407f3654a1705a82
    [NotoSansThai-Regular.ttf]=d4303fe9c63ebb72759ca8b6d2040c8ae81689f7d08d7b91c656154382b49313
    [NotoSansThai-OFL.txt]=2e98fd23a52d253db8612cd5942c8f2ff4111b21d2367050fdca91d8ccc374a0
    [NotoSerifJP-Regular.otf]=2c9a12dbd4f2408c4610c7ee84a108b62d7236c3775baed618c64d9cb44b2f04
    [NotoSerifJP-OFL.txt]=6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2)
gab_rev=1f3fb39d6449eefa880543f109f33ede0cd4064f
gab_url=https://raw.githubusercontent.com/naipefoundry/gabarito/$gab_rev
gab_ofl_sha=21506cc7106bbfd4aa1c40371f33f9f4296182a8e4bb46658e99af24feb4bfca
declare -A gab_sha=([Regular]=7b764d6f1c24226508f3b8b45f53c7affc7a267cdaab31b13cb908ad71d04ad1
    [Medium]=4f8a8502ad4db7ffa5d8f49e260d325cc4e2fe2932f2dfac64f37780a1b50d1e
    [SemiBold]=c612117a82e0750e6f5d28781d016e710c1bd663ec0617f5e08b0fcba3fd9685
    [Bold]=687aa53b3b730b60355c47609f01a1bdb632615f01ca83ebfc81d6b06d765e3a
    [ExtraBold]=3536119857ee33ea2b22644f3e9a16ba4b3ec2c608e4a340161dcc65bbcb561b)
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
ccby_url=https://raw.githubusercontent.com/spdx/license-list-data/d685a936bed3dbdd9b668c51f5e0f467ed5d1bd5/text/CC-BY-4.0.txt
ccby_sha=d557539df68e771cc1eedcc91d13f70fca930e508d11eedcafa4b15db49e3744
upcase_url=https://github.com/MicrosoftDocs/win32/blob/8ea4fb742b61a0fcc85672f30cf433ba087bb1a0/desktop-src/FileIO/exfat-specification.md
upcase_raw=https://raw.githubusercontent.com/MicrosoftDocs/win32/8ea4fb742b61a0fcc85672f30cf433ba087bb1a0/desktop-src/FileIO/exfat-specification.md
upcase_sha=09454c9663cbd7b33c6dfe3ad37baa1351779ad5ab73034c53fcf864ccdee825
uni_rev=ddc6b66926bfac6036144ca9902992a0d6d50af9
uni_url=https://raw.githubusercontent.com/unicode-org/icu/$uni_rev/LICENSE
uni_sha=e09827667e0bb3c808b2a463548ba814a5e6249b67353234d70c8dfc2bcc417d
mbt_dir=$cache/src/mbedtls-$mbt_ver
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
[[ -n ${FUNEOS_FALLBACK_DIR:-} || ($board != v1 && $board != r1) ]] || fall=$out/fallback

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    local part=$dst.part.$$
    curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$part" "$url" ||
        { rm -f "$part"; echo "build.sh: download failed for $url" >&2; exit 1; }
    echo "$sha  $part" | sha256sum -c --status || { rm -f "$part"; echo "build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$part" "$dst"
}

stb_fix() {
    local dst=$stb_dir/stb_truetype.h
    echo "$stb_patch_sha  $here/gfx/patches/stb_truetype.patch" | sha256sum -c --status ||
        { echo "build.sh: player/gfx/patches/stb_truetype.patch is not sha256 stb_patch_sha, pin it and stb_fix_sha" >&2; exit 1; }
    if [[ -f $dst ]] && echo "$stb_fix_sha  $dst" | sha256sum -c --status; then
        return
    fi
    local part=$dst.part.$$
    mkdir -p "$stb_dir"
    patch --fuzz=0 --batch --forward --no-backup-if-mismatch -s -r - -o "$part" "$cache/inc/stb_truetype.h" \
        < "$here/gfx/patches/stb_truetype.patch" || { rm -f "$part"; echo "build.sh: stb_truetype.patch does not apply" >&2; exit 1; }
    echo "$stb_fix_sha  $part" | sha256sum -c --status ||
        { rm -f "$part"; echo "build.sh: sha256 mismatch for the patched stb_truetype.h" >&2; exit 1; }
    mv "$part" "$dst"
}

noto_get() {
    local zip=$1 name=$2 dst=$cache/$3 sha=${noto_sha[$3]}
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    local part=$dst.part.$$
    unzip -p "$zip" "$name" > "$part" || { rm -f "$part"; echo "build.sh: no $name in $zip" >&2; exit 1; }
    echo "$sha  $part" | sha256sum -c --status ||
        { rm -f "$part"; echo "build.sh: sha256 mismatch for $name in $zip" >&2; exit 1; }
    mv "$part" "$dst"
}

serif_cut() {
    local dst=$cache/$serif-cut.otf whl=$cache/fonttools-$ft_ver-py3-none-any.whl part
    if [[ -f $dst ]] && echo "$serif_cut_sha  $dst" | sha256sum -c --status; then
        return
    fi
    fetch "$ft_url" "$whl" "$ft_sha"
    part=$dst.part.$$
    env LC_ALL=C PYTHONPATH="$whl" python3 -s -m fontTools.subset "$cache/$serif.otf" --output-file="$part" \
        --unicodes-file="$here/gfx/fontserif.txt" --layout-features=vert,vrt2,vkna,kern,palt,vpal --no-hinting \
        --no-harfbuzz-repacker ||
        { rm -f "$part"; echo "build.sh: fontTools $ft_ver could not subset $serif.otf" >&2; exit 1; }
    echo "$serif_cut_sha  $part" | sha256sum -c --status ||
        { rm -f "$part"; echo "build.sh: sha256 mismatch for the $serif.otf subset of player/gfx/fontserif.txt" >&2; exit 1; }
    mv "$part" "$dst"
}

lgc_cut() {
    local dst=$cache/$lgc-cut.ttf whl=$cache/fonttools-$ft_ver-py3-none-any.whl part
    if [[ -f $dst ]] && echo "$lgc_cut_sha  $dst" | sha256sum -c --status; then
        return
    fi
    fetch "$ft_url" "$whl" "$ft_sha"
    part=$dst.part.$$
    env LC_ALL=C PYTHONPATH="$whl" python3 -s -m fontTools.subset "$cache/$lgc.ttf" --output-file="$part" \
        --unicodes-file="$here/gfx/fontletter.txt" --layout-features=kern --no-hinting --no-harfbuzz-repacker ||
        { rm -f "$part"; echo "build.sh: fontTools $ft_ver could not subset $lgc.ttf" >&2; exit 1; }
    echo "$lgc_cut_sha  $part" | sha256sum -c --status ||
        { rm -f "$part"; echo "build.sh: sha256 mismatch for the $lgc.ttf subset of player/gfx/fontletter.txt" >&2; exit 1; }
    mv "$part" "$dst"
}

faces_check() {
    local whl=$cache/fonttools-$ft_ver-py3-none-any.whl
    fetch "$ft_url" "$whl" "$ft_sha"
    env LC_ALL=C PYTHONPATH="$whl" python3 -s "$here/tools/facebox.py" "$here/gfx/font.h" "$here/gfx/font.cpp" \
        "$tokens" "$out/fonts" "$fall" > "$out/facebox.txt"
    [[ ${font_sha:0:16}${cjk_sha:0:16}${hangul_sha:0:16}${lgc_cut_sha:0:16} == \
        3f62c51e05e3b5a1f3e035dbcb69d8289a83877e343381d0f586edd45451a30d ]] ||
        { echo "build.sh: a font pin moved, measure kHudInkTopMille and kHudInkBottomMille again" >&2; exit 1; }
}

case_check() {
    local whl=$cache/fonttools-$ft_ver-py3-none-any.whl
    fetch "$ft_url" "$whl" "$ft_sha"
    env LC_ALL=C PYTHONPATH="$whl" python3 -s "$here/tools/fontcase.py" check "$fb_dir/gen.tab/unidata/UnicodeData.txt" \
        "$out/fonts" "$fall" "$here/gfx/fontcase.h" > "$out/fontcase.txt"
}

korean_cut() {
    local src=$stock_root/usr/resource/fonts/Korean.ttf dst=$cache/Korean-cut.ttf part want
    local whl=$cache/fonttools-$ft_ver-py3-none-any.whl
    if [[ -f $dst ]] && echo "$korean_cut_sha  $dst" | sha256sum -c --status; then
        return
    fi
    want=$(awk -v b="$board" '$3 == "usr/resource/fonts/Korean.ttf" && index("," $2 ",", "," b ",") {print $1}' \
        "$repo/build/lib/stock.sha256")
    [[ -n $want ]] && echo "$want  $src" | sha256sum -c --status ||
        { echo "build.sh: $src is not the stock Korean.ttf build/lib/stock.sha256 pins for $board" >&2; exit 1; }
    fetch "$ft_url" "$whl" "$ft_sha"
    part=$dst.part.$$
    env LC_ALL=C PYTHONPATH="$whl" python3 -s -m fontTools.subset "$src" --output-file="$part.sub" \
        --unicodes-file="$here/gfx/fontkorean.txt" --layout-features='*' --no-hinting --retain-gids --name-IDs='*' \
        --name-languages='*' --notdef-outline --no-harfbuzz-repacker &&
        env LC_ALL=C PYTHONPATH="$whl" python3 -s "$here/gfx/fontname.py" "$part.sub" "$part" "funeOS Hangul" ||
        { rm -f "$part.sub" "$part"; echo "build.sh: fontTools $ft_ver could not cut Korean.ttf" >&2; exit 1; }
    rm -f "$part.sub"
    echo "$korean_cut_sha  $part" | sha256sum -c --status ||
        { rm -f "$part"; echo "build.sh: sha256 mismatch for the Korean.ttf cut of player/gfx/fontkorean.txt" >&2; exit 1; }
    mv "$part" "$dst"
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
    fetch "$upcase_raw" "$cache/exfat-specification.md" "$upcase_sha"
    exit 0
fi

lists_all() {
    local v vs=(con rel testkey hooks nodevctl)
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
    lsone nodevctl FUNEOS_LISTS_TARGET=dev FUNEOS_DEVCTL=0
    [[ $board != a105 ]] || { lsone fwtest FUNEOS_LISTS_TARGET=dev FUNEOS_SIG_FWTEST=1; vs+=(fwtest); }
    [[ $arch != a64g ]] || lsone probe FUNEOS_LISTS_TARGET=probe
    [[ $board != a30 ]] || lsone glprobe FUNEOS_LISTS_TARGET=glprobe
    {
        "$repo/build/lib/facts.sh" --lists "$board-facts" "$board"
        "$repo/build/lib/values.sh" --lists "$board-values" "$board" "${board_flags[@]}"
        cat "$lsdir/host" "$lsdir/asan" "$lsdir/tsan"
        awk 'NR == FNR {seen[$0] = 1; next} !($0 in seen) {$1 = $1 "-con"; print}' "$lsdir/host" "$lsdir/hostcon"
        cat "$lsdir/dev"
        [[ $arch != a64g ]] || cat "$lsdir/probe"
        [[ $board != a30 ]] || cat "$lsdir/glprobe"
        for v in "${vs[@]}"; do
            awk -v v="$v" 'NR == FNR {seen[$0] = 1; next} !($0 in seen) {$1 = $1 "-" v; print}' "$lsdir/dev" "$lsdir/$v"
        done
    } | lsnorm "$aout" @aout "$out" @out "$bt_out" @btout "$cache" @cache "$repo" @repo > "$lsdir/all"
    lsfold "$lsdir/all"
}

fonts_check() {
    local stock=$stock_root/usr/resource/fonts/default.otf
    [[ -n ${FUNEOS_FALLBACK_DIR:-} || -z $stock_root || -f $stock ]] ||
        { echo "build.sh: no $stock, restore the $board stock rootfs at $stock_root" >&2; exit 1; }
    [[ $what == all || $fall != "$out/fallback" || -f $fall/Korean.ttf ]] ||
        { echo "build.sh: no $fall/Korean.ttf, run BOARD=$board player/build.sh host first" >&2; exit 1; }
}

tables_check() {
    cmp -s <("$BASH" "$here/build.sh" lists) <(awk -v b="$board-" 'index($1, b) == 1' "$here/board/configs.txt") ||
        { echo "build.sh: player/board/configs.txt does not hold what build.sh lists for $board," \
            "run player/tools/configs.sh --lists (no compile, any host)" >&2; exit 1; }
    cmp -s <("$repo/build/lib/values.sh" "$board" "${board_flags[@]}") "$here/board/values-$board.txt" ||
        { echo "build.sh: player/board/values-$board.txt is not what player/tools/facts.cpp prints," \
            "run player/tools/configs.sh" >&2; exit 1; }
    cmp -s <("$BASH" "$here/tools/configs.sh" --keep) "$here/board/thumbkeep.h" ||
        { echo "build.sh: player/board/thumbkeep.h is not the thumbnail sizes of the boards.txt rows with an image," \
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
    gcc -std=gnu23 -O2 -w -DHAVE_STRNDUP=1 -I"$t" -I"$s/src" -I"$x/lib" -o "$t/wayland-scanner" "$s/src/scanner.c" \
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

formats_out() {
    mkdir -p "$out/gen"
    g++ -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers "${board_flags[@]}" -o "$out/gen/funeos-formats" \
        "$here/tools/formats.cpp" &&
        "$out/gen/funeos-formats" > "$out/formats.tmp" || { echo "build.sh: $out/formats not written" >&2; exit 1; }
    local n v bk names cards mark file
    bk=$("$repo/build/lib/trait.sh" "$board" kBackend) || { echo "build.sh: no kBackend for $out/formats" >&2; exit 1; }
    if [[ $bk == Gl ]]; then
        for n in kGlId kGlVersion kGlLibDir kGlLoader; do
            v=$("$repo/build/lib/trait.sh" "$board" "$n") && [[ -n $v ]] ||
                { echo "build.sh: no $n for the GL rows of $out/formats" >&2; exit 1; }
            printf '%s %s\n' "$n" "$v" >> "$out/formats.tmp"
        done
    fi
    v=$("$repo/build/lib/trait.sh" "$board" kPlayerKeepData) && [[ -n $v ]] ||
        { echo "build.sh: no kPlayerKeepData for $out/formats" >&2; exit 1; }
    printf '%s %s\n' kPlayerKeepData "$v" >> "$out/formats.tmp"
    mapfile -t names < <(sed -nE 's/^constexpr [^ ]+ (k[A-Za-z0-9]+).*/\1/p' "$here/core/ifaces.h")
    for n in "${names[@]}"; do
        [[ $n == kIfaces ]] || grep -q "^$n " "$out/formats.tmp" ||
            { echo "build.sh: $n in core/ifaces.h has no kIfaces row" >&2; exit 1; }
    done
    cards=$(sed -n '/^const char\* const kCardFiles\[/,/;$/p' "$here/lib/cards.cpp")
    while read -r n v mark file; do
        [[ $mark != player || $cards == *"\"$file\""* ]] ||
            { echo "build.sh: $n is marked player only for $file, which is no card file" >&2; exit 1; }
    done < "$out/formats.tmp"
    mv -f "$out/formats.tmp" "$out/formats" || { echo "build.sh: $out/formats not written" >&2; exit 1; }
}

deps() {
    mkdir -p "$cache/inc" "$cache/src"
    fetch "$stb_url" "$cache/inc/stb_truetype.h" "$stb_sha"
    stb_fix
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
    unzip -o -q -j "$cache/Selawik_Release.zip" selawkl.ttf selawk.ttf selawkb.ttf selawksl.ttf selawksb.ttf -d "$out/fonts"
    fetch "$ofl_url" "$cache/Selawik-LICENSE.txt" "$ofl_sha"
    cp "$cache/Selawik-LICENSE.txt" "$out/fonts/OFL.txt"
    fetch "$noto_ar_url" "$cache/$noto_ar.zip" "$noto_ar_sha"
    fetch "$noto_he_url" "$cache/$noto_he.zip" "$noto_he_sha"
    fetch "$noto_th_url" "$cache/$noto_th.zip" "$noto_th_sha"
    fetch "$noto_dv_url" "$cache/$noto_dv.zip" "$noto_dv_sha"
    fetch "$noto_lo_url" "$cache/$noto_lo.zip" "$noto_lo_sha"
    fetch "$noto_lgc_url" "$cache/$noto_lgc.zip" "$noto_lgc_sha"
    fetch "$serif_url" "$cache/NotoSerifJP-$serif_rel.zip" "$serif_sha"
    rm -f "${out:?}"/fonts/Noto*
    local s z w ws=()
    for s in Arabic Hebrew Thai Devanagari Lao; do
        z=$cache/$noto_ar.zip
        ws=("$noto_w")
        [[ $s == Hebrew ]] && z=$cache/$noto_he.zip
        [[ $s == Thai ]] && z=$cache/$noto_th.zip && ws=("${noto_th_w[@]}")
        [[ $s == Devanagari ]] && z=$cache/$noto_dv.zip && ws=(Regular)
        [[ $s == Lao ]] && z=$cache/$noto_lo.zip && ws=(Regular)
        for w in "${ws[@]}"; do
            noto_get "$z" "NotoSans$s/unhinted/ttf/NotoSans$s-$w.ttf" "NotoSans$s-$w.ttf"
            cp "$cache/NotoSans$s-$w.ttf" "$out/fonts/"
        done
        noto_get "$z" OFL.txt "NotoSans$s-OFL.txt"
        cp "$cache/NotoSans$s-OFL.txt" "$out/fonts/"
    done
    noto_get "$cache/$noto_lgc.zip" "NotoSans/unhinted/ttf/$lgc.ttf" "$lgc.ttf"
    noto_get "$cache/$noto_lgc.zip" OFL.txt NotoSans-OFL.txt
    lgc_cut
    cp "$cache/$lgc-cut.ttf" "$out/fonts/$lgc.ttf"
    cp "$cache/NotoSans-OFL.txt" "$out/fonts/"
    noto_get "$cache/NotoSerifJP-$serif_rel.zip" "SubsetOTF/JP/$serif.otf" "$serif.otf"
    noto_get "$cache/NotoSerifJP-$serif_rel.zip" LICENSE NotoSerifJP-OFL.txt
    serif_cut
    cp "$cache/$serif-cut.otf" "$out/fonts/$serif.otf"
    cp "$cache/NotoSerifJP-OFL.txt" "$out/fonts/"
    for s in "${!gab_sha[@]}"; do
        fetch "$gab_url/fonts/ttf/Gabarito-$s.ttf" "$cache/Gabarito-$s.ttf" "${gab_sha[$s]}"
        cp "$cache/Gabarito-$s.ttf" "$out/fonts/"
    done
    fetch "$gab_url/OFL.txt" "$cache/Gabarito-OFL.txt" "$gab_ofl_sha"
    cp "$cache/Gabarito-OFL.txt" "$out/fonts/"
    if [[ $fall == "$out/fallback" ]]; then
        for f in "$stock_root/usr/resource/fonts/Korean.ttf" "$stock_root/usr/resource/fonts/default.otf"; do
            [[ -f $f ]] || { echo "build.sh: no $f, restore the $board stock rootfs at $stock_root" >&2; exit 1; }
        done
        korean_cut
        rm -rf "${out:?}/fallback"
        mkdir -p "$out/fallback"
        cp "$stock_root/usr/resource/fonts/default.otf" "$out/fallback/"
        cp "$cache/Korean-cut.ttf" "$out/fallback/Korean.ttf"
    fi
    fetch "$uni_url" "$cache/icu-$uni_rev-LICENSE" "$uni_sha"
    shaper_src
    fetch "$musl_url" "$cache/musl-$musl_ver-COPYRIGHT" "$musl_sha"
    fetch "$bs2b_url" "$cache/libbs2b-3.1.0.tar.gz" "$bs2b_sha"
    fetch "$ccby_url" "$cache/spdx-d685a936-CC-BY-4.0.txt" "$ccby_sha"
    if [[ $fall == "$cache/fallback" ]]; then
        mkdir -p "$fall"
        fetch "$cjk_url" "$fall/default.otf" "$cjk_sha"
        fetch "$hangul_url" "$fall/Korean.ttf" "$hangul_sha"
    fi
    faces_check
    case_check
    if [[ -z $stock_root ]]; then
        rm -rf "${out:?}/fallback"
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
    echo "$devctl" > "$out/devctl"
    table_out
    formats_out
    if ((net)); then
        fetch "$mpl_url" "$cache/MPL-2.0.txt" "$mpl_sha"
        "$repo/build/lib/cacerts.sh" "$out/ca"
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
    {
        printf 'IANA Time Zone Database 2026f, the zone rules and the country and city tables in /usr/bin/funeos\n'
        printf '(https://www.iana.org/time-zones), its LICENSE file:\n\n'
        printf 'Unless specified below, all files in the tz code and data (including\n'
        printf 'this LICENSE file) are in the public domain.\n'
    } > "$out/licenses/tzdata.txt"
    local up=(/usr/bin/funeos) ups exf t i
    case $board in
        a30 | a40 | a50) up+=(/lib/modules/exfat.ko) ;;
        v1 | r1 | a105 | dx160 | m500 | r4 | ap80) up+=("the kernel") ;;
    esac
    for t in kMkfsExfat kFsckExfat; do
        exf=$("$repo/build/lib/trait.sh" "$board" "$t") || { echo "build.sh: no $t for $board" >&2; exit 1; }
        [[ -z $exf ]] || up+=("$exf")
    done
    ups=${up[0]}
    for ((i = 1; i < ${#up[@]}; i++)); do
        if ((i == ${#up[@]} - 1)); then ups+=" and ${up[i]}"; else ups+=", ${up[i]}"; fi
    done
    {
        printf 'exFAT recommended up-case table (%s, Table 25 as bytes):\n' "$ups"
        printf 'exFAT File System Specification, Copyright (c) Microsoft Corporation\n'
        printf '(%s), under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/).\n\n' "$upcase_url"
        cat "$cache/spdx-d685a936-CC-BY-4.0.txt"
    } > "$out/licenses/exfat-upcase.txt"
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
    if [[ -n $tc_url ]]; then
        fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    else
        tc_pinned
    fi
    tc_unpack
}

tc_pinned() {
    local tar=$cache/$tc_name.tar.xz keep=$repo/work/a30/$tc_name.tar.xz
    echo "$tc_sha  $tar" | sha256sum -c --status 2> /dev/null && return
    if echo "$tc_sha  $keep" | sha256sum -c --status 2> /dev/null; then
        cp "$keep" "$tar.part.$$" && mv "$tar.part.$$" "$tar"
        echo "$tc_sha  $tar" | sha256sum -c --status && return
    fi
    echo "build.sh: no $tc_name.tar.xz of sha256 $tc_sha in $cache or $repo/work/a30, copy the pinned tarball there" >&2
    exit 1
}

declare -A pred=()
while read -r k n v; do
    [[ $k != pred ]] || pred[$n]=$v
done < "$here/board/values-$board.txt"
pred[devctl]=$devctl
mapfile -t srcrows < "$here/sources.txt"
declare -A srcnames=() srcrefs=()
for sr in "${srcrows[@]}"; do
    read -r ss sf _ <<< "$sr"
    [[ -n $ss ]] || continue
    srcnames[$ss]=1
    [[ $sf != @* ]] || srcrefs[${sf#@}]=1
done
for ss in "${!srcnames[@]}"; do
    case $ss in lib | con_helper | web_srv | fx_prog | tools | svc_link | svc.* | rec_lib | rec_deny | rescue_src | rescue_lib | cold) ;;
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
web=${pred[web]}
if ((web)); then
    src_set web_srv
    web_srv=("${took[@]}")
fi
took=()
src_take fx_prog
fx_prog=("${took[@]}")
src_set tools
tools=("${took[@]}")
mapfile -t generic < "$here/generic.txt"
took=()
src_take rescue_src
rescue_src=("${took[@]}")
src_set rescue_lib
rescue_lib=("${took[@]}")
src_set cold
cold=("${took[@]}")
small=()
case $board in v1 | r1 | ap80) small=(-ffunction-sections -mplt) ;; esac
rescue_cap=1933046
rescue_own=(gfx/canvas.cpp ui/accent.cpp ui/frame.cpp ui/rows.cpp)
rescue_bin=0
case $board in v1 | r1 | m500 | ap80 | dx160 | a30 | a40 | a50) rescue_bin=1 ;; esac
case $board in a30 | a40 | a50) rescue_own=("${rescue_src[@]}" "${rescue_lib[@]}") ;; esac
case $board in m500 | dx160) rescue_own=("${rescue_src[@]}" "${rescue_lib[@]}" gfx/drm.cpp) ;; esac
rescue_sig=0
case $board in m500 | dx160 | ap80) rescue_sig=1 ;; esac
rescue_only=()
for rs in "${rescue_src[@]}"; do
    [[ " ${lib[*]} " == *" $rs "* ]] || rescue_only+=("$rs")
done
if [[ $board == a105 ]] && ((lsmode == 0)); then
    mkdir -p "$out/gen"
    awk '$2 == "part" { printf "    {\"%s\", \"%s\", %s, %s},\n", $1, $3, $4, $5 }' "$repo/build/a105/stock.txt" \
        > "$out/gen/a105-stock.inc.tmp"
    cmp -s "$out/gen/a105-stock.inc.tmp" "$out/gen/a105-stock.inc" || mv "$out/gen/a105-stock.inc.tmp" "$out/gen/a105-stock.inc"
    rm -f "$out/gen/a105-stock.inc.tmp"
fi
if ((lsmode == 0)) && [[ $what == host || $what == dev || $what == "$arch" || $what == all ]] &&
    [[ " ${lib[*]} " == *" net/scrobkey.cpp "* ]]; then
    source "$repo/build/lib/lfmkeys.sh"
    mkdir -p "$out/gen"
    lfm_write_src "$out/gen/scrobkey_data.cpp" || exit 1
fi
pixman_c=(pixman pixman-access pixman-access-accessors pixman-arm pixman-bits-image pixman-combine32 pixman-combine-float
    pixman-conical-gradient pixman-edge pixman-edge-accessors pixman-fast-path pixman-filter pixman-glyph pixman-general
    pixman-gradient-walker pixman-image pixman-implementation pixman-linear-gradient pixman-matrix pixman-mips pixman-noop
    pixman-ppc pixman-radial-gradient pixman-region16 pixman-region32 pixman-region64f pixman-riscv pixman-solid-fill
    pixman-timer pixman-trap pixman-utils pixman-x86)
pixman_flags=(-std=gnu23 -O2 -w -DPACKAGE=\"pixman\" -DHAVE_PTHREADS=1 -DTLS=__thread -DSIZEOF_LONG=8 -DHAVE_BUILTIN_CLZ=1
    -DHAVE_GCC_VECTOR_EXTENSIONS=1 -DHAVE_POSIX_MEMALIGN=1 -DHAVE_SYS_MMAN_H=1 -DHAVE_FENV_H=1 -DHAVE_UNISTD_H=1
    -DTOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR=1 -DTOOLCHAIN_SUPPORTS_ATTRIBUTE_DESTRUCTOR=1 -DASM_HAVE_FUNC_DIRECTIVE=1)
jpeg_c=(jaricom jcomapi jdapimin jdapistd jdarith jdcoefct jdcolor jddctmgr jdhuff jdinput jdmainct jdmarker jdmaster
    jdmerge jdphuff jdpostct jdsample jerror jidctflt jidctfst jidctint jidctred jmemmgr jquant1 jquant2 jsimd_none
    jutils jcapimin jcapistd jccoefct jccolor jcdctmgr jchuff jcinit jcmainct jcmarker jcmaster jcparam jcphuff
    jcprepct jcsample jfdctflt jfdctfst jfdctint)
zlib_c=(adler32 compress crc32 deflate inffast inflate inftrees trees zutil)
img_inc=(-I"$jpeg_dir" -I"$spng_dir/spng" -I"$zlib_dir" -I"$qr_dir" -I"$here/lib")
flags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$stb_dir" -I"$cache/inc" -I"$here/audio/src"
    -I"$aout/gen" "${img_inc[@]}" -DSPNG_STATIC "${board_flags[@]}")
[[ $board == a105 ]] && flags+=(-I"$out/gen")
[[ $board == pb ]] && flags+=(-I"$wl_dir")
[[ $devctl == 1 ]] && flags+=(-DFD_DEVCTL)
cflags=(-std=gnu23 -O2 -w "${img_inc[@]}" -DSPNG_STATIC -DSPNG_DISABLE_OPT)
mflags=(-I"$mbt_dir/include" -iquote "$here/net" "-DMBEDTLS_CONFIG_FILE=\"funeos_net_mbedtls.h\"" -DFD_GCM_LARGE=$gcm_large)
fbflags=(-std=gnu23 -I"$fb_dir/lib" -DHAVE_STDLIB_H=1 -DHAVE_STRING_H=1 -DHAVE_MEMORY_H=1 -DHAVE_STRINGS_H=1 -DSTDC_HEADERS=1
    -DHAVE_STRINGIZE=1 -DHAVE_MEMMOVE=1 -DHAVE_MEMSET=1 -DHAVE_STRDUP=1 -DFRIBIDI_BUILD -DFRIBIDI_LIB_STATIC
    -include "$here/gfx/rscratch.h" -Dfribidi_malloc=fd_raster_malloc -Dfribidi_free=fd_raster_free)
src_set svc_link
svc_link=("${took[@]}")
declare -A svc_src=()
for sr in "${srcrows[@]}"; do
    sr=${sr%% *}
    [[ $sr == svc.* && -z ${svc_src[${sr#svc.}]+x} ]] || continue
    src_set "$sr"
    svc_src[${sr#svc.}]=${took[*]}
done
if ((web)); then
    sflags=("${mflags[@]}")
else
    sflags=(-I"$mbt_dir/include" -iquote "$here/sig" "-DMBEDTLS_CONFIG_FILE=\"mbedtls_sig_config.h\"")
    [[ ${pred[bcb]} == 0 ]] || sflags+=(-DMBEDTLS_SHA1_C)
fi
sig_c=(asn1parse asn1write bignum bignum_core bignum_mod bignum_mod_raw constant_time ecdsa ecp ecp_curves ecp_curves_new
    platform_util sha256)
[[ ${pred[bcb]} == 0 ]] || sig_c+=(sha1)

audio() {
    local target=$1 a=$aout/$1/obj s
    if [[ -z ${audio_built:-} ]] && ((lsmode == 0)); then
        "$here/audio/build.sh" "$target" "$out/audio" > "$out/audio-$target.log" 2>&1 ||
            { tail -n 20 "$out/audio-$target.log" >&2; exit 1; }
    fi
    [[ $target == all ]] && return
    afl=$aout/$target/fa.flags
    aobjs=()
    for s in eq eqfit loud beat source chunks decoder dec_dr dec_mp3 dec_mp4 dec_adts aac_fdk aac_core dec_caf dec_ogg dec_ape ape_core dec_wv dec_dsd alac mp4 caf engine output \
        queue session state jack resample ratestage pipesink xfeed width tube stretch fxstage; do
        aobjs+=("$a/fa/$s.o")
    done
    [[ $board == a105 ]] && aobjs+=("$a/fa/jackext.o" "$a/fa/prefetch.o")
    [[ $board == pb ]] && aobjs+=("$a/fa/namedsink.o" "$a/fa/hostvolume.o")
    [[ $board == dx160 ]] && aobjs+=("$a/fa/sysmixer.o")
    [[ $board == pb && $target == "$arch" ]] && aobjs+=("$a/fa/alsalib.o")
    [[ $target == "$arch" && $board != pb ]] && aobjs+=("$a/fa/alsa.o" "$a/fa/alsamixer.o" "$a/fa/uaccap.o")
    [[ $target == "$arch" && $board == m500 ]] && aobjs+=("$a/fa/agmsink.o" "${ar_link[@]}")
    local more=("$a/@find:fdk,mad,alac,ogg,tremor,opus,opusfile,wavpack")
    ((lsmode)) || mapfile -t more < <(find "$a/fdk" "$a/mad" "$a/alac" "$a/ogg" "$a/tremor" "$a/opus" "$a/opusfile" \
        "$a/wavpack" -name '*.o' | sort)
    aobjs+=("${more[@]}")
    if [[ $board == pb ]]; then
        for s in "${aobjs[@]}"; do
            [[ $s != */tinyalsa/* && $s != */fa/alsa.o && $s != */fa/alsamixer.o && $s != */fa/uaccap.o ]] ||
                { echo "build.sh: $s in a pb link" >&2; exit 1; }
        done
    fi
    if [[ $target == "$arch" && $board != pb ]]; then
        more=("$a/@find:tinyalsa")
        ((lsmode)) || mapfile -t more < <(find "$a/tinyalsa" -name '*.o' | sort)
        aobjs+=("${more[@]}")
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
    local b=$1 f x c k new=0 pad=0 pl=0
    local -a h=()
    shift
    k=${b%/*}/obj/${b##*/}.link
    [[ ${b##*/} != funeos ]] || pl=1
    for f in "$@"; do
        case $f in
            -L*)
                for x in "${f#-L}"/lib*.a "${f#-L}"/lib*.so; do
                    [[ ! -f $x ]] || h+=("$x")
                done ;;
            -Wl,-T,*) h+=("${f#-Wl,-T,}") ;;
            */gfx_bgal.cpp.o) pad=1 ;;
            -* | *.o) ;;
            */*) h+=("$f") ;;
        esac
    done
    c=$(printf '%s\n' "$@"; ((${#h[@]} == 0)) || md5sum "${h[@]}" 2>&1)
    ((pl == 0)) || c+=$'\n'"trust trailer $trust"
    if [[ -f $b && -f $k ]] && [[ $(< "$k") == "$c" ]] && { ((pl == 0)) || trust_end "$b"; }; then
        for f in "$@"; do
            [[ $f == *.o ]] || continue
            [[ -f $f && ! $f -nt $b ]] || { new=1; break; }
        done
        ((new)) || return 0
    fi
    mkdir -p "${k%/*}"
    $ccache "$@" -o "$b.$BASHPID.tmp" &&
        { ((pad == 0)) || "$here/tools/tlspad.sh" "$cache/$tc_name/bin/$tc_host-readelf" "$b.$BASHPID.tmp" "$b"; } &&
        { ((pl == 0)) || trust_line >> "$b.$BASHPID.tmp"; } &&
        mv "$b.$BASHPID.tmp" "$b" && printf '%s\n' "$c" > "$k"
}

trust_line() {
    printf '\nfuneos-trust %s\n' "$trust"
}

trust_end() {
    cmp -s <(tail -c $((${#trust} + 15)) "$1") <(trust_line)
}

trust_tail() {
    trust_end "$1" && return 0
    echo "build.sh: $1 does not end in its trust line funeos-trust $trust" >&2
    return 1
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
        ver=$("$cxx" --version | sed -n 1p)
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
        "$here/tools/nocursor.sh" "$here" "$repo/installer" "$repo/build"
        "$here/tools/npsites.sh" "$here"
        "$here/tools/palcheck.sh" "$here"
        "$here/tools/playercmds.sh" "$here"
        "$here/tools/drawpath.sh" "$here"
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
    [[ ($board == dx160 || $board == m500) && $dir != "$host" ]] && pool object "$dir/obj/uncompr.o" "$cc" "${cflags[@]}" "$@" -c "$zlib_dir/uncompr.c"
    pool object "$dir/obj/spng.o" "$cc" "${cflags[@]}" "$@" -c "$spng_dir/spng/spng.c"
    pool object "$dir/obj/qrcodegen.o" "$cc" "${cflags[@]}" "$@" -c "$qr_dir/qrcodegen.c"
    pool object "$dir/obj/jmemarena.o" "$cc" -std=gnu23 -O2 -Wall -Wno-unused-parameter "${img_inc[@]}" "$@" -c "$here/lib/jmemarena.c"
    objs+=("$dir/obj/spng.o" "$dir/obj/qrcodegen.o" "$dir/obj/jmemarena.o")
    local nobj=() mobj0=() xobj=() pobj=() m v
    for c in "$fb_dir"/lib/*.c; do
        m=$(basename "${c%.c}")
        pool object "$dir/obj/fb_$m.o" "$cc" -O2 -w -ffunction-sections -fdata-sections "${fbflags[@]}" "$@" -c "$c"
        xobj+=("$dir/obj/fb_$m.o")
    done
    pool object "$dir/obj/harfbuzz.o" "$cxx" -std=gnu++17 -DHB_TINY -Os -fno-exceptions -fno-rtti -ffunction-sections \
        -fdata-sections "$@" -c "$hb_dir/src/harfbuzz.cc"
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
            pool object "$dir/obj/wl_$c.o" "$cc" -std=gnu23 -O2 -w "$@" -c "$wl_dir/$c-protocol.c"
            xobj+=("$dir/obj/wl_$c.o")
        done
    fi
    if ((web)); then
        for c in "$mbt_dir"/library/*.c "$here/net/mbedtls_alt.c"; do
            m=$(basename "${c%.c}")
            pool object "$dir/obj/mbt0_$m.o" "$cc" -std=gnu23 -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" \
                -I"$mbt_dir/library" -DFD_NET_TEST=0 "$@" -c "$c"
            mobj0+=("$dir/obj/mbt0_$m.o")
        done
        pool object "$dir/obj/net_randfill.cpp.o" "$cxx" "${flags[@]}" "$@" -c "$here/net/randfill.cpp"
        mobj0+=("$dir/obj/net_randfill.cpp.o")
        if ((net)); then
            pool object "$dir/obj/net0_tls.cpp.o" "$cxx" "${flags[@]}" "${mflags[@]}" -DFD_NET_TEST=0 "$@" -c "$here/net/tls.cpp"
            nobj+=("$dir/obj/net0_tls.cpp.o")
        fi
    else
        for m in "${sig_c[@]}"; do
            pool object "$dir/obj/mbs_$m.o" "$cc" -std=gnu23 -O2 -w -ffunction-sections -fdata-sections "${sflags[@]}" \
                -I"$mbt_dir/library" "$@" -c "$mbt_dir/library/$m.c"
            mobj0+=("$dir/obj/mbs_$m.o")
        done
    fi
    local skey=()
    [[ $trust == testkey ]] && skey=(-DFD_SIG_TESTKEY)
    [[ $trust == fwtest ]] && skey=(-DFD_SIG_FWTEST)
    pool object "$dir/obj/sig0_sig.cpp.o" "$cxx" "${flags[@]}" "${sflags[@]}" -I"$out/sig" -DFD_NET_TEST=0 -DFUNEOS_SEQ="$seq" "${skey[@]}" \
        "$@" -c "$here/sig/sig.cpp"
    local sobj0=("$dir/obj/sig0_sig.cpp.o")
    pool object "$dir/obj/sig1_sig.cpp.o" "$cxx" "${flags[@]}" "${sflags[@]}" -I"$out/sig" -DFD_NET_TEST=0 -DFUNEOS_SEQ="$seq" "${skey[@]}" \
        -DFD_SIG_NOMARK "$@" -c "$here/sig/sig.cpp"
    nobj+=("$dir/obj/sig1_sig.cpp.o" "${mobj0[@]}")
    local last=() slow
    for s in "${lib[@]}" "${con_helper[@]}" "${web_srv[@]}" "${fx_prog[@]}" gfx/stb.cpp app/main.cpp "${tools[@]}" "${rescue_only[@]}"; do
        local o=$dir/obj/${s//\//_}.o
        local extra=()
        slow=0
        [[ ${#small[@]} != 0 && " $* " == *" ${small[*]} "* && " ${cold[*]} " == *" $s "* ]] && slow=1
        [[ $s == gfx/stb.cpp ]] && extra=(-w)
        [[ $s == gfx/bidi.cpp ]] && extra=(-I"$fb_dir/lib")
        [[ $s == gfx/shape.cpp ]] && extra=(-I"$hb_dir/src")
        [[ $s == bt/* ]] && extra=(-Os)
        [[ $s == bt/core.cpp || $s == bt/conctl.cpp ]] && ((con)) && extra+=(-DFD_CON)
        [[ $s == con/proto.cpp ]] && extra=("${sflags[@]}" -I"$out/sig")
        [[ $s == svc/floor.cpp ]] && extra=(-I"$out/sig")
        [[ $s == app/main.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"" -DFUNEOS_SEQ=$seq)
        [[ $s == ui/app.cpp ]] && extra=("-DFUNEOS_KINDS=$kinds")
        [[ $s == app/rescue_main.cpp || $s == web/srv/main.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"")
        [[ $s == tools/gltest.cpp ]] && extra=("-DFUNEOS_VERSION=\"$version\"")
        [[ $s == net/clock.cpp && -n $build_utc ]] && extra=("-DFUNEOS_BUILD_UTC=$build_utc")
        [[ $s == lib/rules.cpp ]] && extra=("-DFUNEOS_SCAN_RULES=\"$rules\"")
        [[ $s == lib/render.cpp ]] && extra=("-DFUNEOS_RENDER_RULES=\"$render_rules\"")
        [[ $s == lib/artstore.cpp ]] && extra=("-DFUNEOS_ART_RULES=\"$art_rules\"")
        [[ $s == read/shelfread.cpp ]] && extra=("-DFUNEOS_READ_RULES=\"$read_rules\"")
        [[ $s == lib/seal.cpp || $s == link/webauth.cpp || $s == web/srv/http.cpp || $s == fx/lib.cpp ]] && extra=("${mflags[@]}")
        [[ $s == sys/avb.cpp || $s == sys/rkupdate.cpp ]] && extra=("${sflags[@]}")
        [[ $s == tools/blitbench.cpp ]] && extra=(-I"$pixman_dir/pixman")
        [[ ($s == ui/* || $s == gfx/*) && " ${rescue_lib[*]} " == *" $s "* ]] &&
            extra+=(-ffunction-sections -fdata-sections)
        [[ $s == svc/builtin.cpp && $net == 0 ]] && extra+=(-ffunction-sections -fdata-sections)
        [[ ($s == ui/app.cpp || $s == app/main.cpp) &&
            ($dir == "$host" || $hooks == 1) ]] && extra+=(-DFD_WEB_HOOKS)
        ((slow)) && extra+=(-Os)
        pool object "$o" "$cxx" "${flags[@]}" "$@" "${extra[@]}" -c "$here/$s"
        [[ " ${rescue_own[*]} " == *" $s "* && $rescue_bin == 1 ]] &&
            pool object "$dir/obj/rescue_${s//\//_}.o" "$cxx" "${flags[@]}" "$@" "${extra[@]}" -DFD_RESCUE -c "$here/$s"
        if [[ $s == ui/overlay.cpp ]]; then
            o=$dir/obj/ui1_overlay.cpp.o
            pool object "$o" "$cxx" "${flags[@]}" "$@" "${extra[@]}" -DFD_PATH_WRAP -c "$here/$s"
        fi
        [[ $s == tools/* || $s == svc/demo/* || $s == svc/canvastest/* || $s == gfx/fblogo.cpp || $s == gfx/bgal.cpp || $s == gfx/bgalsyms-a105.cpp || $s == gfx/bgalsyms-dx160.cpp || $s == gfx/bgalsyms-bionic.cpp || $s == gfx/bgalsyms-m500.cpp || $s == con/exec.cpp || $s == con/helper.cpp || $s == web/srv/* || $s == fx/lib.cpp || $s == fx/main.cpp ]] ||
            [[ " ${rescue_only[*]} " == *" $s "* ]] && continue
        ((slow)) && last+=("$o") || objs+=("$o")
    done
    if [[ " ${lib[*]} " == *" net/scrobkey.cpp "* ]]; then
        local um
        um=$(umask)
        umask 077
        CCACHE_DISABLE=1 pool object "$dir/obj/scrobkey_data.o" "$cxx" "${flags[@]}" "$@" -w \
            -c "$out/gen/scrobkey_data.cpp"
        umask "$um"
        objs+=("$dir/obj/scrobkey_data.o")
    fi
    ((con)) && pool object "$dir/obj/con_main.cpp.o" "$cxx" "${flags[@]}" -DFD_CON "$@" -c "$here/con/main.cpp"
    drain
    [[ ! -f $dir/obj/scrobkey_data.o ]] || chmod 600 "$dir/obj/scrobkey_data.o"
    local ob=$dir/obj web_objs=()
    for s in "${web_srv[@]}"; do
        web_objs+=("$ob/${s//\//_}.o")
    done
    local gobj=("$ob/tools_generic.cpp.o")
    for s in "${generic[@]}"; do
        [[ $s == gfx/stb.cpp || ($s == *.cpp && " ${lib[*]} " == *" $s "*) ]] && gobj+=("$ob/${s//\//_}.o")
    done
    local wld=()
    [[ $board == pb ]] && wld=(-lwayland-client)
    pool binary "$dir/funeos-generic" "$cxx" "$@" "${gobj[@]}" "${xobj[@]}" "$ob/spng.o" "$ob"/zlib_*.o "$ob/qrcodegen.o" \
        "${wld[@]}" -lpthread -lm
    local ld=(-Wl,--gc-sections -L"$dbus_lib" -ldbus-1 "${wld[@]}" -lpthread)
    [[ $board == pb && $dir != "$host" ]] && ld+=(-lasound)
    pool binary "$dir/funeos" "$cxx" "$@" "${objs[@]}" "${nobj[@]}" "${xobj[@]}" "${aobjs[@]}" "${last[@]}" "${ld[@]}" $link
    local robj=() rlib=() rhost=() rmap=() rmain=$ob/app_rescue_main.cpp.o
    for s in "${rescue_src[@]}"; do
        if [[ " ${rescue_own[*]} " == *" $s "* ]]; then
            o=$ob/rescue_${s//\//_}.o
        else
            o=$ob/${s//\//_}.o
        fi
        if [[ $s == app/rescue_main.cpp ]]; then
            rmain=$o
        else
            robj+=("$o")
        fi
    done
    if ((rescue_bin)); then
        for s in "${rescue_lib[@]}"; do
            [[ " ${rescue_own[*]} " == *" $s "* ]] && rlib+=("$ob/rescue_${s//\//_}.o") ||
                rlib+=("$ob/${s//\//_}.o")
        done
        [[ $board == m500 || $board == dx160 ]] && rlib+=("$ob/rescue_gfx_drm.cpp.o")
        ((rescue_sig)) && rlib+=("${sobj0[@]}" "${mobj0[@]}")
        [[ $dir == "$host" ]] && rhost=("$ob/gfx_png.cpp.o" "$ob/spng.o" "$ob"/zlib_*.o)
        [[ $dir == "$host" ]] || rmap=(-Wl,-Map,"$dir/funeos-rescue.map")
        pool binary "$dir/funeos-rescue" "$cxx" "$@" "${robj[@]}" "$rmain" "${rlib[@]}" "${xobj[@]}" \
            "${rhost[@]}" -Wl,--gc-sections -lpthread "${rmap[@]}"
    fi
    pool binary "$dir/funeos-gen" "$cxx" "$@" "$ob/tools_gen.cpp.o" "$ob/lib_util.cpp.o" "$ob/lib_section.cpp.o"
    pool binary "$dir/funeos-fwsig" "$cxx" "$@" "$ob/tools_fwsig.cpp.o" "$ob"/{sys_isoread,sys_uptread,sys_fwid,sys_fwlist,lib_util}.cpp.o \
        "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ ${pred[pkg]} == 1 ]] && pool binary "$dir/funeos-plslot" "$cxx" "$@" "$ob/tools_plslot.cpp.o" "$ob/lib_util.cpp.o" \
        "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ $dir == "$host" ]] &&
        pool binary "$dir/funeos-libdump" "$cxx" "$@" "$ob/tools_libdump.cpp.o" \
            "$ob"/lib_{index,util,artid,tags,ogg}.cpp.o
    [[ $dir == "$host" ]] && pool binary "$dir/funeos-fb2png" "$cxx" "$@" "$ob/tools_fb2png.cpp.o" "$ob/gfx_png.cpp.o"
    pool binary "$dir/funeos-btcheck" "$cxx" "$@" "$ob/tools_btcheck.cpp.o" "$ob"/bt_{bt,conctl,core,dbus,l2cap,mgmt,spawn}.cpp.o \
        "$ob"/con_{proto,trust}.cpp.o "${mobj0[@]}" "$ob/core_log.cpp.o" "${ld[@]}" -Wl,--gc-sections
    pool binary "$dir/funeos-bipcheck" "$cxx" "$@" "$ob/tools_bipcheck.cpp.o" "$ob"/bt_{bip,dbus,l2cap,sdp}.cpp.o \
        "${ld[@]}"
    pool binary "$dir/funeos-fbprobe" "$cxx" "$@" "$ob/tools_fbprobe.cpp.o"
    pool binary "$dir/funeos-fbband" "$cxx" "$@" "$ob/tools_fbband.cpp.o"
    local fhost=()
    [[ $dir == "$host" ]] && fhost=("$ob/gfx_png.cpp.o")
    pool binary "$dir/funeos-fbmsg" "$cxx" "$@" "$ob/tools_fbmsg.cpp.o" "$ob/gfx_stb.cpp.o" "$ob/gfx_rscratch.cpp.o" \
        "${fhost[@]}"
    pool binary "$dir/funeos-fblogo" "$cxx" "$@" "$ob/tools_fblogo.cpp.o" "$ob/gfx_fblogo.cpp.o" "$ob/lib_arena.cpp.o" \
        "$ob"/jpeg_*.o "$ob/jmemarena.o" -Wl,--gc-sections
    local fspawn=()
    [[ ${pred[fsck]} == 1 ]] && fspawn=("$ob/svc_spawn.cpp.o")
    pool binary "$dir/funeos-fatck" "$cxx" "$@" "$ob/tools_fatck.cpp.o" \
        "$ob"/sys_{fat,fatid,fatdir,cardlayout,cardparts}.cpp.o "$ob"/{core_clock,lib_util}.cpp.o "${fspawn[@]}"
    pool binary "$dir/funeos-fatls" "$cxx" "$@" "$ob/tools_fatls.cpp.o" "$ob"/sys_{fat,fatid,fatdir}.cpp.o \
        "$ob"/lib_util.cpp.o
    pool binary "$dir/funeos-syncfs" "$cxx" "$@" "$ob/tools_syncfs.cpp.o"
    pool binary "$dir/funeos-socid" "$cxx" "$@" "$ob/tools_socid.cpp.o"
    pool binary "$dir/funeos-ktext" "$cxx" "$@" "$ob/tools_ktext.cpp.o"
    pool binary "$dir/funeos-flock" "$cxx" "$@" "$ob/tools_flock.cpp.o"
    [[ ${pred[m500]} == 1 ]] && pool binary "$dir/funeos-m500slot" "$cxx" "$@" "$ob/tools_m500slot.cpp.o" "$ob/lib_util.cpp.o"
    [[ ${pred[m500]} == 1 ]] && pool binary "$dir/funeos-m500bt" "$cxx" "$@" "$ob/tools_m500bt.cpp.o" "$ob/lib_util.cpp.o"
    [[ ${pred[m500]} == 1 ]] && pool binary "$dir/funeos-m500vendor" "$cxx" "$@" "$ob/tools_m500vendor.cpp.o" \
        "$ob/lib_util.cpp.o" "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    local kern=()
    [[ $board == a105 ]] && kern=("$ob/gfx_kernels.cpp.o")
    pool binary "$dir/funeos-gfxbench" "$cxx" "$@" "$ob/tools_gfxbench.cpp.o" "$ob"/gfx_{backdrop,canvas,compose,glyph,mip,present,rscratch,stb,warp,xform}.cpp.o \
        "${kern[@]}" "$ob/core_curves.cpp.o" "$ob/ui_frame.cpp.o" -lpthread
    pool binary "$dir/funeos-flipprobe" "$cxx" "$@" "$ob/tools_flipprobe.cpp.o"
    pool binary "$dir/funeos-tornprobe" "$cxx" "$@" "$ob/tools_tornprobe.cpp.o"
    [[ $board == pb ]] && pool binary "$dir/funeos-ctl" "$cxx" "$@" "$ob/tools_ctl.cpp.o" "$ob/app_ctl.cpp.o"
    if [[ $devctl == 1 ]]; then
        pool binary "$dir/funeos-devctl" "$cxx" "$@" "$ob/tools_devctl.cpp.o"
    elif ((lsmode == 0)); then
        rm -f "${dir:?}/funeos-devctl"
    fi
    pool binary "$dir/funeos-render" "$cxx" "$@" "$ob/tools_render.cpp.o" "$ob"/lib_{render,arena,util}.cpp.o "$ob"/jpeg_*.o \
        "$ob/jmemarena.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-drmprobe" "$cxx" "$@" "$ob/tools_drmprobe.cpp.o" \
        "$ob"/gfx_{canvas,present,drm,glclient,gpudev,slottable}.cpp.o "$ob"/{svc_spawn,lib_util,core_log}.cpp.o \
        -lpthread
    [[ $board == a105 ]] && pool binary "$dir/funeos-abrefill" "$cxx" "$@" "$ob/tools_abrefill.cpp.o" \
        "$ob"/sys_{abdata,avb,partro}.cpp.o "$ob"/{lib_util,bt_spawn}.cpp.o "$ob"/sys_{a105update,a105upt,upttext}.cpp.o \
        "$ob"/sys_{bootscreen,bootscreen_a105,ext4}.cpp.o "$ob"/zlib_*.o \
        "$ob"/sys_{cardlayout,cardparts,fat,fatdir,fatid}.cpp.o "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections -lpthread
    local wrk=()
    [[ ${pred[rk]} == 1 ]] && wrk=("$ob/sys_rkupdate.cpp.o") || wrk=("$ob"/lib_{inflate,uptdata}.cpp.o "$ob"/sys_{bootscreen,bootscreen_a345}.cpp.o "$ob"/zlib_*.o)
    [[ ${pred[bcb]} == 1 && ${pred[ab]} == 0 ]] && pool binary "$dir/funeos-writer" "$cxx" "$@" "$ob/tools_writer.cpp.o" \
        "$ob"/sys_{abdata,avb,partro}.cpp.o "$ob"/{lib_util,bt_spawn}.cpp.o "$ob"/sys_{a105update,a105upt,upttext}.cpp.o \
        "$ob"/sys_{cardlayout,cardparts,fat,fatdir,fatid}.cpp.o "${wrk[@]}" "${sobj0[@]}" "${mobj0[@]}" \
        -Wl,--gc-sections -lpthread
    [[ ${pred[initupt]} == 1 ]] && pool binary "$dir/funeos-m500-flash" "$cxx" "$@" "$ob/tools_m500flash.cpp.o" \
        "$ob/lib_util.cpp.o" "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ $board == a105 ]] && pool binary "$dir/funeos-kernbench" "$cxx" "$@" "$ob/tools_kernbench.cpp.o" \
        "$ob"/gfx_{canvas,compose,kernels,mip,warp,xform}.cpp.o "$ob/core_curves.cpp.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-gcprobe" "$cxx" "$@" "$ob/tools_gcprobe.cpp.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-gc2d" "$cxx" "$@" "$ob/tools_gc2d.cpp.o"
    [[ $board == a105 ]] && pool binary "$dir/funeos-blitbench" "$cxx" "$@" "$ob/tools_blitbench.cpp.o" "${pobj[@]}" \
        -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-galprobe" "$cxx" "$@" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-a105,tools_glload_bgal,tools_galprobe}.cpp.o -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-glesprobe" "$cxx" "$@" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-a105,tools_glload_bgal,tools_glload,tools_glesprobe,tools_glcommon}.cpp.o \
        -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-glhelper" "$cxx" "$@" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-a105,tools_glload_bgal,tools_glload,tools_glhelper,tools_glcommon}.cpp.o \
        -lpthread -lm
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-gl" "$cxx" "$@" -Wl,-Map,"$dir/funeos-gl.map" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-a105,tools_glload_bgal,tools_glload,tools_gl,tools_glcommon}.cpp.o \
        -lpthread -lm
    [[ $board == dx160 && $dir != "$host" ]] && pool binary "$dir/funeos-gl" "$cxx" "$@" -Wl,-Map,"$dir/funeos-gl.map" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-dx160,gfx_bgalsyms-bionic,tools_glload_bgal,tools_glload,tools_gl,tools_glcommon}.cpp.o \
        "$ob/uncompr.o" "$ob"/zlib_*.o \
        -lpthread -lm
    [[ $board == m500 && $dir != "$host" ]] && pool binary "$dir/funeos-gl" "$cxx" "$@" -Wl,-Map,"$dir/funeos-gl.map" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-m500,gfx_bgalsyms-bionic,tools_glload_bgal,tools_glload,tools_gl,tools_glcommon}.cpp.o \
        "$ob/uncompr.o" "$ob"/zlib_*.o -lpthread -lm
    [[ $board == m500 && $dir != "$host" ]] && pool binary "$dir/funeos-glesprobe" "$cxx" "$@" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-m500,gfx_bgalsyms-bionic,tools_glload_bgal,tools_glload,tools_glesprobe}.cpp.o \
        "$ob/tools_glcommon.cpp.o" "$ob/uncompr.o" "$ob"/zlib_*.o -lpthread -lm
    local eheld=()
    [[ $board == dx160 ]] && eheld=("$ob/app_held.cpp.o" "$ob/lib_util.cpp.o")
    [[ $board == dx160 || $board == r4 ]] && pool binary "$dir/funeos-early" "$cxx" "$@" "$ob/tools_early.cpp.o" \
        "$ob/sys_partro.cpp.o" "${eheld[@]}" -Wl,--gc-sections
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-gltest" "$cxx" "$@" \
        "$ob/tools_gltest.cpp.o" "$ob"/{gfx_glclient,gfx_glscene,lib_inflate,svc_spawn,lib_util,core_log}.cpp.o \
        "$ob"/zlib_*.o "${sobj0[@]}" "${mobj0[@]}" -Wl,--gc-sections
    [[ $board == a105 && $dir != "$host" ]] && pool binary "$dir/funeos-glerr" "$cxx" "$@" \
        "$ob"/{gfx_bgal,gfx_bgalsyms-a105,tools_glload_bgal,tools_glload,tools_glerr,tools_glcommon}.cpp.o \
        "$ob"/gfx_{glpan,mip,warp,xform,canvas,compose,kernels,png}.cpp.o "$ob/core_curves.cpp.o" -lpthread -lm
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
        [[ $dir == "$host" ]] && pool binary "$dir/funeos-svcimage" "$cxx" "$@" "$ob/tools_svcimage.cpp.o" \
            "$ob"/svc_{builtin,manifest,ipc}.cpp.o "$ob/link_frame.cpp.o" "$ob/net_url.cpp.o" "$eqo"
        local xarch=()
        [[ $dir == "$host" ]] || xarch=("${tc_cpu[@]}")
        pool binary "$dir/funeos-svcexe" "$cc" -std=gnu23 -O2 -Wall -static "${xarch[@]}" "$here/tools/svcexe.c"
    fi
    ((web)) && pool binary "$dir/funeos-web" "$cxx" "$@" "${web_objs[@]}" "$ob"/{core_clock,lib_util}.cpp.o "${mobj0[@]}" \
        -Wl,--gc-sections -Wl,-Map,"$dir/funeos-web.map"
    ((net)) && pool binary "$dir/funeos-canvastest" "$cc" -std=gnu23 -O2 -Wall -static "${xarch[@]}" "$here/svc/canvastest/canvastest.c"
    pool binary "$dir/funeos-mipbench" "$cxx" "$@" "$ob/tools_mipbench.cpp.o" "$ob"/gfx_{backdrop,canvas,compose,glyph,mip,present,warp,xform}.cpp.o \
        "${kern[@]}" "$ob/core_curves.cpp.o" -lpthread
    pool binary "$dir/funeos-wdt" "$cxx" "$@" "$ob/tools_wdt.cpp.o"
    ((${#fx_prog[@]})) && pool binary "$dir/funeos-fx" "$cxx" "$@" "$ob"/fx_{lib,main}.cpp.o "${mobj0[@]}" -Wl,--gc-sections -lm
    ((con)) && pool binary "$dir/funeos-con" "$cxx" "$@" "$ob"/con_{proto,trust,exec,helper,main}.cpp.o "${mobj0[@]}" \
        -Wl,--gc-sections
    drain
    if ((lsmode == 0)); then
        local f tc bins=(funeos funeos-fwsig)
        [[ ${pred[pkg]} == 1 ]] && bins+=(funeos-plslot)
        [[ ${pred[initupt]} == 1 ]] && bins+=(funeos-m500-flash)
        for f in "${bins[@]}"; do
            tc=$(python3 "$here/sig/keys.py" --trust "$repo/build/sign" "$dir/$f") || return 1
            [[ $tc == "$trust" ]] || { echo "build.sh: $dir/$f is a $tc build, want $trust" >&2; return 1; }
        done
        trust_tail "$dir/funeos" || return 1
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

no_host_form() {
    local d=$1 f n bins
    [[ -f $d/funeos.map ]] ||
        { echo "build.sh: $d/funeos.map is missing, so the host form check reads no map" >&2; exit 1; }
    mapfile -t bins < <(find "$d" -maxdepth 1 -type f -name 'funeos*' ! -name '*.map' | sort)
    [[ " ${bins[*]} " == *" $d/funeos "* ]] ||
        { echo "build.sh: $d/funeos is not in the host form check's binary list" >&2; exit 1; }
    for f in "$d"/*.map; do
        [[ -f $f ]] || continue
        n=$(grep -c -F read_helper_host "$f") || [[ $? == 1 ]] ||
            { echo "build.sh: $f not read for the host form check" >&2; exit 1; }
        echo "build.sh: host form: ${f##*/} read_helper_host $n"
        ((n == 0)) ||
            { echo "build.sh: $f names read_helper_host, the read helper host form is in a device build" >&2; exit 1; }
    done
    for f in "${bins[@]}"; do
        n=$(LC_ALL=C grep -c -a -F 'funeos-read: host form' "$f") || [[ $? == 1 ]] ||
            { echo "build.sh: $f not read for the host form check" >&2; exit 1; }
        echo "build.sh: host form: ${f##*/} line $n"
        ((n == 0)) || { echo "build.sh: $f holds the read helper host form line" >&2; exit 1; }
    done
}

host_form_canary() {
    local f=$1 s n
    s=$(nm -C "$f" | grep -c -F 'fd::read_helper_host()' || true)
    n=$(LC_ALL=C grep -c -a -F 'funeos-read: host form' "$f" || true)
    echo "build.sh: host form canary: ${f##*/} symbol $s line $n"
    ((s >= 1 && n >= 1)) ||
        { echo "build.sh: $f lacks the read helper host form, so the device host form check proves nothing" >&2; exit 1; }
}

build_host() {
    audio "$htarget"
    dbus_for "$bt_out/host"
    compile g++ "$host" "" "${san[@]}" "${dbus_inc[@]}"
    [[ $board == pb ]] && ((lsmode == 0)) && no_hw nm "$host/funeos"
    [[ ${pred[reader]} == 1 ]] && ((lsmode == 0)) && host_form_canary "$host/funeos"
    if ((glpool && lsmode == 0)) && [[ $htarget == host ]]; then
        FUNEOS_FONTS="$out/fonts" FUNEOS_FALLBACK_DIR="$fall" "$host/funeos" --pool > "$host/pool.txt" ||
            { echo "build.sh: $host/funeos --pool: the gpu pool is over kGpuPoolKb or its buffer files over kGlBufKb," \
                "a pan id is over its class, the primary font's hhea is not Toast::height_max's" \
                "or a font does not open, see $host/pool.txt and stderr" >&2; exit 1; }
        cmp -s "$host/pool.txt" "$here/board/pool-$board.txt" ||
            { echo "build.sh: player/board/pool-$board.txt is not what $host/funeos --pool prints," \
                "copy $host/pool.txt there in the same commit" >&2; exit 1; }
    fi
    if [[ $board == v1 && $htarget == host ]]; then
        generic_out
        engine_out
        app_out
    fi
    echo "build.sh: $host/funeos"
}

generic_out() {
    local g=$out/generic h=$host/obj ver s o p line deps prof dir entry bin t0
    local wl=() objs=() extra=() bad=() flags=() libs=()
    local cflags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$stb_dir" -I"$cache/inc" -I"$wl_dir"
        "${img_inc[@]}" -DSPNG_STATIC)
    declare -A ok=([board/board.h]=1 [ui/tokens.h]=1 [ui/tokens-a105.h]=1 [gfx/present.h]=1 [tools/generic.cpp]=1
        [tools/generic-board.h]=1 [tools/land-board.h]=1 [tools/kbland.cpp]=1 [${g#"$here"/}/land/ui/tokens-land.h]=1)
    lconf=$board-generic
    out_dir=$g
    if ((lsmode == 0)); then
        ver=$(g++ --version | sed -n 1p)
        wl_gen
        mkdir -p "$g/obj" "$g/land/obj"
        stale "$g"
        stale "$g/land"
    fi
    for p in "${wl_proto[@]}"; do
        pool object "$g/obj/wl_$p.o" gcc -std=gnu23 -O2 -w -c "$wl_dir/$p-protocol.c"
        wl+=("$g/obj/wl_$p.o")
    done
    libs=("${wl[@]}" "$h/harfbuzz.o" "$h"/fb_*.o "$h/spng.o" "$h"/zlib_*.o "$h/qrcodegen.o" -lwayland-client -lpthread
        -lm)
    for prof in generic land; do
        t0=$SECONDS
        lconf=$board-$prof
        if [[ $prof == generic ]]; then
            dir=$g/obj entry=tools/generic.cpp bin=$g/funeos-generic objs=("${wl[@]}")
            flags=("${cflags[@]}" "-DFD_BOARD_HEADER=\"$here/tools/generic-board.h\""
                "-DFD_TOKENS_HEADER=\"tokens-a105.h\"")
        else
            dir=$g/land/obj entry=tools/kbland.cpp bin=$g/funeos-kbland objs=()
            flags=("${cflags[@]}" "-DFD_BOARD_HEADER=\"$here/tools/land-board.h\""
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
    local list=() fa=() objs=() extra=() bad=() more=() jo=("${jpeg_c[@]/#/$host/obj/jpeg_}")
    local cflags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers
        "-DFD_BOARD_HEADER=\"$here/tools/engine-board.h\"" "-DFD_TOKENS_HEADER=\"$here/tools/engine-tokens.h\"")
    declare -A ok=([tools/engine.cpp]=1 [tools/engine-board.h]=1 [tools/engine-tokens.h]=1
        [${aout#"$here"/}/gen/tube_tables.h]=1 [${h#"$here"/}/gen/ogg/ogg/config_types.h]=1
        [${h#"$here"/}/gen/drflac/dr_flac.h]=1)
    mapfile -t list < "$here/engine.txt"
    fa=("@fa:$h/fa.flags")
    lconf=$board-engine
    out_dir=$e
    if ((lsmode == 0)); then
        mapfile -t fa < "$h/fa.flags"
        ver=$(g++ --version | sed -n 1p)
        mkdir -p "$e/obj"
        stale "$e"
    fi
    for s in "${list[@]}" tools/engine.cpp; do
        ok[$s]=1
        [[ ($s == *.cpp || $s == *.c) && $s != audio/tools/tubegen.cpp ]] || continue
        extra=()
        [[ $s == audio/src/* ]] && extra=("${fa[@]}" -Wno-unused-parameter)
        [[ $s == audio/src/tube.cpp ]] && extra+=(-I"$aout/gen")
        [[ $s == lib/rules.cpp ]] && extra=("-DFUNEOS_SCAN_RULES=\"$rules\"")
        [[ $s == lib/artstore.cpp ]] && extra=("-DFUNEOS_ART_RULES=\"$art_rules\"")
        [[ $s == lib/render.cpp ]] && extra=(-I"$jpeg_dir" "-DFUNEOS_RENDER_RULES=\"$render_rules\"")
        [[ $s == lib/jmemarena.c || $s == tools/engine.cpp ]] && extra=(-I"$jpeg_dir")
        o=$e/obj/${s//\//_}.o
        if [[ $s == *.c ]]; then
            pool object "$o" gcc -std=gnu23 -O2 -Wall -Wno-unused-parameter "${extra[@]}" -c "$here/$s"
        else
            pool object "$o" g++ "${cflags[@]}" "${extra[@]}" -c "$here/$s"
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
        printf "build.sh: engine profile: %s\n" "${bad[@]}" >&2
        exit 1
    fi
    more=("$h/obj/@find:fdk,mad,alac,ogg,tremor,opus,opusfile,wavpack")
    ((lsmode)) || mapfile -t more < <(find "$h/obj/fdk" "$h/obj/mad" "$h/obj/alac" "$h/obj/ogg" "$h/obj/tremor" \
        "$h/obj/opus" "$h/obj/opusfile" "$h/obj/wavpack" -name '*.o' | sort)
    pool binary "$e/funeos-engine" g++ "${objs[@]}" "${jo[@]/%/.o}" "${more[@]}" -lpthread -lm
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
        ver=$(g++ --version | sed -n 1p)
        mkdir -p "$ob"
        stale "$a"
    fi
    for s in "${list[@]}" tools/app.cpp; do
        ok[$s]=1
        o=$ob/${s//\//_}.o
        if [[ $s == *.cpp ]]; then
            pool object "$o" g++ "${cflags[@]}" -c "$here/$s"
        elif [[ $s == *.c ]]; then
            pool object "$o" gcc -std=gnu23 -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" -I"$mbt_dir/library" \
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

elf_check() {
    local f=$1 tag=$2 bin=$cache/$tc_name/bin n v allow= bad=()
    shift 2
    mapfile -t elf_need < <("$bin/$tc_host-readelf" -d "$f" | sed -nE 's/.*\(NEEDED\).*\[(.*)\]$/\1/p')
    case $arch in
        a64g) allow=" libasound.so.2 libwayland-client.so.0 libdbus-1.so.3 libc.so.6 libm.so.6 ld-linux-aarch64.so.1 " ;;
        a32g)
            allow=" libc.so.6 libm.so.6 libdl.so.2 libpthread.so.0 librt.so.1 ld-linux-armhf.so.3 "
            v=$("$bin/$tc_host-readelf" -l "$f" | sed -nE 's/.*\[Requesting program interpreter: (.*)\]$/\1/p')
            [[ $v == /lib/ld-linux-armhf.so.3 ]] || bad+=("INTERP ${v:-none}, want /lib/ld-linux-armhf.so.3")
            while read -r v; do
                bad+=("$v")
            done < <("$bin/$tc_host-readelf" -d "$f" | sed -nE 's/.*\((RPATH|RUNPATH)\).*\[(.*)\]$/\1 \2/p') ;;
    esac
    for n in "${elf_need[@]}"; do
        [[ $allow == *" $n "* ]] || bad+=("NEEDED $n")
    done
    for n in "$@"; do
        [[ " ${elf_need[*]} " == *" $n "* ]] || bad+=("no NEEDED $n")
    done
    elf_ceil=$(awk '$1 == "glibc" {print $2}' "$repo/$sysroot_txt")
    [[ $elf_ceil =~ ^[0-9]+\.[0-9]+$ ]] || bad+=("no glibc line in $sysroot_txt")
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

glprobe() {
    [[ $board == a30 ]] || { echo "build.sh: glprobe wants BOARD=a30" >&2; exit 2; }
    local arch=a32g
    tc_vars "$arch"
    ((lsmode)) || toolchain
    sysroot_unpack
    local bin=$cache/$tc_name/bin d=$out/glprobe ma=arm-linux-gnueabihf
    local cmd=("$bin/$tc_host-g++" -std=c++17 -O2 -Wall -Wextra -fno-exceptions -fno-rtti -fno-threadsafe-statics
        "${tc_cpu[@]}" --sysroot="$sysroot" -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache
        -isystem"$sysroot/usr/include/$ma" -B"$sysroot/usr/lib/$ma/" -L"$sysroot/usr/lib/$ma" "$here/tools/a30glprobe.cpp"
        -Wl,-rpath-link,"$sysroot/lib/$ma" -static-libstdc++ -static-libgcc -ldl -lpthread)
    if ((lsmode)); then
        lsput binary "$d/funeos-glprobe" "${cmd[@]}"
        return 0
    fi
    mkdir -p "$d"
    binary "$d/funeos-glprobe" "${cmd[@]}"
    "$bin/$tc_host-strip" "$d/funeos-glprobe"
    elf_check "$d/funeos-glprobe" glprobe libc.so.6 libdl.so.2
    repro_check "$repo" "$cache" "$out" -- "$d/funeos-glprobe"
    echo "glprobe: ok, NEEDED ${elf_need[*]}, no GLIBC_ above $elf_ceil, $(stat -c %s "$d/funeos-glprobe") bytes," \
        "md5 $(md5sum < "$d/funeos-glprobe" | cut -c1-32)"
}

gl_a32g() {
    local arch=a32g s objs=()
    tc_vars a32r
    ((lsmode)) || toolchain
    sysroot_unpack
    local bin=$cache/$tc_name/bin d=$out/$arch ma=arm-linux-gnueabihf
    lconf=$board-$arch
    out_dir=$d
    local cxx=("$bin/$tc_host-g++" -std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers "${board_flags[@]}"
        "${tc_cpu[@]}" --sysroot="$sysroot" -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache
        -isystem"$sysroot/usr/include/$ma" -B"$sysroot/usr/lib/$ma/")
    ((devctl == 0)) || cxx+=(-DFD_DEVCTL)
    if ((lsmode == 0)); then
        ver=$("$bin/$tc_host-g++" --version | sed -n 1p)
        mkdir -p "$d/obj"
        stale "$d"
    fi
    for s in tools/gl.cpp tools/glload.cpp tools/glload_dl.cpp; do
        pool object "$d/obj/${s//\//_}.o" "${cxx[@]}" -c "$here/$s"
        objs+=("$d/obj/${s//\//_}.o")
    done
    drain
    pool binary "$d/funeos-gl" "${cxx[@]}" "${objs[@]}" -L"$sysroot/usr/lib/$ma" -Wl,-rpath-link,"$sysroot/lib/$ma" \
        -static-libstdc++ -static-libgcc -ldl -lpthread -lm -Wl,-Map,"$d/funeos-gl.map"
    drain
    ((lsmode == 0)) || return 0
    "$bin/$tc_host-strip" "$d/funeos-gl"
    elf_check "$d/funeos-gl" gl libc.so.6 libdl.so.2
    repro_check "$repo" "$cache" "$out" -- "$d/funeos-gl"
    echo "build.sh: $d/funeos-gl $(stat -c %s "$d/funeos-gl") bytes, NEEDED ${elf_need[*]}, no GLIBC_ above $elf_ceil"
}

gcc_a32g() {
    [[ $board == a30 || $board == a40 || $board == a50 ]] || { echo "build.sh: gcc wants BOARD=a30, a40 or a50" >&2; exit 2; }
    local arch=a32g
    tc_vars "$arch"
    toolchain
    sysroot_unpack
    "$repo/build/a30/gcc.sh" "$cache/$tc_name/arm-buildroot-linux-gnueabihf/bin" "$sysroot" "${FUNEOS_GCC_COPY:--}"
}

cold_names='CanvasT|SurfaceT|[^0-9](5Frame|5Fonts|8GlowText|6Shaper|4Sink|6Engine|5Mixer|9Resampler|7PcmRing)[^a-z]'

cold_guard() {
    local bin=$1 d=$2 s o n locked has=() bad=()
    locked=$(awk '/^\.(rt|saverstart) / {p = 1} /^\.text / {p = 0} p && $NF ~ /\.o$/ && $(NF - 1) != "0x0" {print $NF}' "$d/funeos.map")
    [[ $locked == *.o* ]] || { echo "build.sh: $d/funeos.map shows no locked part, so the cold files are not checked" >&2; exit 1; }
    for s in "${cold[@]}"; do
        [[ -f $here/$s && $s != ui/* && $s != gfx/* && $s != read/* && $s != audio/* && $s != app/main.cpp ]] ||
            { bad+=("$s is no file, or a file that draws or plays"); continue; }
        o=$d/obj/${s//\//_}.o
        [[ -f $o ]] || continue
        has+=("$o")
        n=$("$bin/$tc_host-nm" "$o") || exit 1
        n=$(grep -oE "[^ ]*($cold_names)[^ ]*" <<< "$n" | sed -n 1p) || n=
        [[ -z $n ]] || bad+=("$s has $n")
        [[ $'\n'$locked$'\n' != *$'\n'"$o"$'\n'* ]] || bad+=("$s has a part in the locked sections")
    done
    n=$(comm -12 <("$bin/$tc_host-nm" "$d/obj/app_main.cpp.o" "$d"/obj/ui_*.cpp.o | awk '$1 == "U" {print $2}' | sort -u) \
        <("$bin/$tc_host-nm" "${has[@]}" | awk '$2 == "T" {print $3}' | sort -u) | "$bin/$tc_host-c++filt" -p |
        sed 's/\[abi:[a-z0-9]*\]//' | sort -u)
    [[ $n == *fd::* ]] || { echo "build.sh: no call from app/main.cpp or ui/ into the cold files is seen, so they are not checked" >&2; exit 1; }
    while read -r s; do
        bad+=("app/main.cpp or ui/ calls $s, not in player/coldcalls.txt")
    done < <(comm -23 <(echo "$n") <(sort -u "$here/coldcalls.txt"))
    ((${#bad[@]} == 0)) && return 0
    printf 'build.sh: cold in player/sources.txt is built small, not fast: %s\n' "${bad[@]}" >&2
    echo "build.sh: a file that draws, plays, or runs at the start or on every pass leaves cold; a call that does none of it goes into player/coldcalls.txt" >&2
    exit 1
}

rescue_guards() {
    local bin=$1 d=$2 f=$2/funeos-rescue ob=$2/obj o n s text size t x fs loaded=0 loads=0 bad=() cap=
    declare -A allow=()
    for s in "${rescue_src[@]}" "${rescue_lib[@]}"; do
        if [[ " ${rescue_own[*]} " == *" $s "* ]]; then
            allow[$ob/rescue_${s//\//_}.o]=1
        else
            allow[$ob/${s//\//_}.o]=1
        fi
    done
    [[ $board == m500 || $board == dx160 ]] && allow[$ob/rescue_gfx_drm.cpp.o]=1
    ((rescue_sig)) && allow[$ob/sig0_sig.cpp.o]=1 allow[$ob/net_randfill.cpp.o]=1
    [[ $board == v1 || $board == r1 ]] && cap=$rescue_cap
    while read -r o; do
        [[ $o == "$ob"/* ]] || continue
        n=${o##*/}
        [[ -n ${allow[$o]:-} || $n == fb_*.o || $n == harfbuzz.o ||
            ($rescue_sig == 1 && ($n == mbt0_*.o || $n == mbs_*.o)) ]] ||
            bad+=("the map loads ${o#"$ob"/}")
    done < <(sed -nE 's/^LOAD (.*)$/\1/p' "$d/funeos-rescue.map")
    grep -qE '/fa/|/tinyalsa/' "$d/funeos-rescue.map" && bad+=("the map names an audio object")
    text=$(strings -a "$f")
    grep -qF /dev/watchdog <<< "$text" && bad+=("$f names /dev/watchdog")
    text=$("$bin/$tc_host-readelf" -d "$f")
    grep -q 'There is no dynamic section' <<< "$text" || bad+=("$f has a dynamic section")
    text=$("$bin/$tc_host-readelf" -l "$f")
    grep -q INTERP <<< "$text" && bad+=("$f has an INTERP header")
    if ((${#bad[@]})); then
        printf 'build.sh: rescue guard: %s\n' "${bad[@]}" >&2
        exit 1
    fi
    no_hw "$bin/$tc_host-nm" "$f"
    "$bin/$tc_host-strip" "$f"
    size=$(stat -c %s "$f")
    while read -r t x x x fs x; do
        [[ $t == LOAD ]] || continue
        loads=$((loads + 1))
        if [[ $fs =~ ^0x[0-9a-f]+$ ]]; then
            loaded=$((loaded + fs))
        else
            bad+=("$f has a LOAD header with FileSiz $fs")
        fi
    done < <("$bin/$tc_host-readelf" -lW "$f")
    ((loads)) || bad+=("$f lists no LOAD header")
    if ((${#bad[@]})); then
        printf 'build.sh: rescue guard: %s\n' "${bad[@]}" >&2
        exit 1
    fi
    [[ -z $cap ]] || ((loaded <= cap)) ||
        { echo "build.sh: $f $loaded bytes loaded ($size in the file), over the cap $cap" >&2; exit 1; }
    echo "build.sh: rescue guards pass: link set, watchdog, static, audio, $size bytes," \
        "$loaded loaded${cap:+, cap $cap}"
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
            python3 "$here/audio/tools/rtcheck.py" --pb "$here/audio/src/rt-pb.ld" "$here/audio/src/rt-pb.plt" \
                "$d/funeos.map" "$d/funeos" "$bin/$tc_host-objdump"
            local all
            mapfile -t all < <(find "$d" -maxdepth 1 -type f -name 'funeos*' ! -name '*.map' | sort)
            no_hw "$bin/$tc_host-nm" "${all[@]}"
            elf_check "$d/funeos" funeos libc.so.6
        fi
    else
        dbus_for "$bt_out/sysroot/usr"
        compile "$bin/$tc_host-g++" "$d" "-Wl,-T,$here/audio/src/rt.ld -Wl,-Map,$d/funeos.map" \
            "${tc_cpu[@]}" -static -DFD_ALSA -ffile-prefix-map="$repo"=. -ffile-prefix-map="$cache"=cache "${dbus_inc[@]}" "${small[@]}"
        ((lsmode)) || python3 "$here/audio/tools/rtcheck.py" "$aout/$arch/rt-probe.map" "$d/funeos.map"
    fi
    if ((lsmode == 0)); then
        ((${#small[@]} == 0)) || cold_guard "$bin" "$d"
        ((rescue_bin)) && rescue_guards "$bin" "$d"
        "$bin/$tc_host-strip" "$d/funeos" "$d/funeos-gen" \
            "$d/funeos-btcheck" "$d/funeos-bipcheck" "$d/funeos-fbprobe" "$d/funeos-fbband" \
            "$d/funeos-fbmsg" "$d/funeos-fblogo" "$d/funeos-fatck" "$d/funeos-fatls" "$d/funeos-gfxbench" \
            "$d/funeos-fwsig" "$d/funeos-socid" "$d/funeos-ktext" "$d/funeos-flock" "$d/funeos-syncfs" \
            "$d/funeos-flipprobe" "$d/funeos-tornprobe" "$d/funeos-wdt" "$d/funeos-render" \
            "$d/funeos-generic"
        [[ ${pred[pkg]} == 1 ]] && "$bin/$tc_host-strip" "$d/funeos-plslot"
        [[ $board == m500 ]] && "$bin/$tc_host-strip" "$d/funeos-rescue"
        [[ ${pred[bcb]} == 1 && ${pred[ab]} == 0 ]] && "$bin/$tc_host-strip" "$d/funeos-writer"
        [[ ${pred[initupt]} == 1 ]] && "$bin/$tc_host-strip" "$d/funeos-m500-flash"
        [[ ${pred[m500]} == 1 ]] && "$bin/$tc_host-strip" "$d/funeos-m500slot" "$d/funeos-m500bt" "$d/funeos-m500vendor" "$d/funeos-gl"
        [[ $board == pb ]] && "$bin/$tc_host-strip" "$d/funeos-ctl"
        [[ $devctl == 1 ]] && "$bin/$tc_host-strip" "$d/funeos-devctl"
        [[ $board == dx160 ]] && "$bin/$tc_host-strip" "$d/funeos-early" "$d/funeos-gl"
        [[ $board == r4 ]] && "$bin/$tc_host-strip" "$d/funeos-early"
        [[ $board == a105 ]] && "$bin/$tc_host-strip" "$d/funeos-drmprobe" "$d/funeos-abrefill" "$d/funeos-kernbench" \
            "$d/funeos-gcprobe" "$d/funeos-gc2d" "$d/funeos-blitbench" "$d/funeos-gl" "$d/funeos-gltest" "$d/funeos-glerr"
        ((net)) && "$bin/$tc_host-strip" "$d/funeos-svcprobe" "$d/funeos-svcexe" "$d/funeos-svcdemo" \
            "$d/funeos-canvastest"
        ((web)) && "$bin/$tc_host-strip" "$d/funeos-web"
        [[ ${pred[sonyfx]} == 1 ]] && "$bin/$tc_host-strip" "$d/funeos-fx"
        trust_line >> "$d/funeos" && trust_tail "$d/funeos" || { rm -f "${d:?}/funeos"; exit 1; }
        [[ $(python3 "$here/sig/keys.py" --trust "$repo/build/sign" "$d/funeos") == "$trust" ]] || {
            echo "build.sh: $d/funeos is not a $trust build with one trust mark after its strip, removed" >&2
            rm -f "${d:?}/funeos"
            exit 1
        }
        [[ ${pred[reader]} == 1 ]] && no_host_form "$d"
        local outs
        mapfile -t outs < <(find "$d" -maxdepth 1 -type f -name 'funeos*' ! -name '*.map' | sort)
        repro_check "$repo" "$cache" "$out" "$bt_out" -- "${outs[@]}"
        echo "build.sh: $d/funeos $(stat -c %s "$d/funeos") bytes"
    fi
    ((net)) && svc_out
    ((web)) && web_out
    [[ $board != a30 && $board != a40 && $board != a50 ]] || (gl_a32g)
    return 0
}

web_out() {
    ((lsmode == 0)) || return 0
    rm -rf "${out:?}/web"
    python3 "$here/web/build.py" --fonts "$out/fonts" --out "$out/web"
    echo "build.sh: $out/web"
}

svc_out() {
    local h=$out/svc-host ob=$out/svc-host/obj ver s f id kind list svcs=() srcs=(tools/svcimage.cpp svc/builtin.cpp) objs=()
    lconf=$board-svc
    out_dir=$h
    if ((lsmode == 0)); then
        ver=$(g++ --version | sed -n 1p)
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
    done
    srcs+=("${svc_link[@]}")
    mapfile -t srcs < <(printf '%s\n' "${srcs[@]}" | awk '!seen[$0]++')
    for s in "${srcs[@]}"; do
        pool object "$ob/${s//\//_}.o" g++ "${flags[@]}" -c "$here/$s"
    done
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
src_set rec_deny
rec_deny=("${took[@]}")
rec_names=("fd::ab_write(" "fd::bcb_write(" "fd::boot_target(")
rec_gz_max=1523754

rec_deps() {
    mkdir -p "$cache/inc" "$cache/src"
    fetch "$stb_url" "$cache/inc/stb_truetype.h" "$stb_sha"
    stb_fix
    mkdir -p "$qr_dir"
    fetch "$qr_url/qrcodegen.h" "$qr_dir/qrcodegen.h" "$qr_h_sha"
    fetch "$font_url" "$cache/Selawik_Release.zip" "$font_sha"
    mkdir -p "$out/fonts"
    unzip -o -q -j "$cache/Selawik_Release.zip" selawkl.ttf selawk.ttf selawkb.ttf selawksl.ttf selawksb.ttf -d "$out/fonts"
    fetch "$ofl_url" "$cache/Selawik-LICENSE.txt" "$ofl_sha"
    cp "$cache/Selawik-LICENSE.txt" "$out/fonts/OFL.txt"
    shaper_src
}

rec_compile() {
    local cxx=$1 dir=$2 map=$3 kind=$4
    shift 4
    local cc=${cxx%g++}gcc ver ob=$dir/obj s o c m srcs=() objs=() xobj=() extra=()
    local rflags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -ffunction-sections -fdata-sections
        -I"$stb_dir" -I"$cache/inc" "${board_flags[@]}")
    lconf=$board-${dir##*/}
    out_dir=$dir
    guard
    if ((lsmode == 0)); then
        ver=$("$cxx" --version | sed -n 1p)
        "$here/tools/generic.sh" "$here" "$out" -I"$stb_dir" -I"$cache/inc" -I"$qr_dir"
        "$here/tools/nocursor.sh" "$here" "$repo/installer" "$repo/build"
        "$here/tools/npsites.sh" "$here"
        "$here/tools/palcheck.sh" "$here"
        "$here/tools/playercmds.sh" "$here"
        "$here/tools/drawpath.sh" "$here"
        mkdir -p "$ob"
        stale "$dir"
    fi
    for c in "$fb_dir"/lib/*.c; do
        m=$(basename "${c%.c}")
        pool object "$ob/fb_$m.o" "$cc" -O2 -w -ffunction-sections -fdata-sections "${fbflags[@]}" "$@" -c "$c"
        xobj+=("$ob/fb_$m.o")
    done
    pool object "$ob/harfbuzz.o" "$cxx" -std=gnu++17 -DHB_TINY -Os -fno-exceptions -fno-rtti -ffunction-sections \
        -fdata-sections "$@" -c "$hb_dir/src/harfbuzz.cc"
    xobj+=("$ob/harfbuzz.o")
    srcs=("${rec_lib[@]}" rec/main.cpp)
    if [[ $kind == host ]]; then
        srcs+=(gfx/png.cpp)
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
    if [[ $kind == host ]]; then
        pool binary "$dir/funeos-pbrec" "$cxx" "$@" "${objs[@]}" "$ob/rec_main.cpp.o" "$ob/gfx_png.cpp.o" "${xobj[@]}" \
            -Wl,--gc-sections -lpthread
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
    text=$("$bin/$tc_host-readelf" -d "$f")
    grep -q 'There is no dynamic section' <<< "$text" || bad+=("$f has a dynamic section")
    text=$("$bin/$tc_host-readelf" -l "$f")
    grep -q INTERP <<< "$text" && bad+=("$f has an INTERP header")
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

fixtures() {
    local stamp tv
    if [[ -n ${FUNEOS_TOOLVER:-} ]]; then
        tv=$(< "$FUNEOS_TOOLVER")
    else
        tv=$("$here/shots/toolver.sh")
    fi
    stamp=$( (cat "$here/shots/fixtures.sh"; echo "$tv") | sha256sum | cut -c1-16)
    if [[ ! -f $out/fixtures/.stamp || $(cat "$out/fixtures/.stamp") != "$stamp" ]]; then
        "$here/shots/fixtures.sh" "$out/fixtures"
        echo "$stamp" > "$out/fixtures/.stamp"
    fi
    stamp=$( (cat "$here/shots/photofix.sh"; echo "$tv") | sha256sum | cut -c1-16)
    if [[ ! -f $out/fixtures/render/.stamp || $(cat "$out/fixtures/render/.stamp") != "$stamp" ]]; then
        "$here/shots/photofix.sh" "$out/fixtures/render" "$cache"
        echo "$stamp" > "$out/fixtures/render/.stamp"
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
    song=$(cd "$r" && find . -path '*/46 Leli 0/01 *.flac' -print -quit)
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
    (cd "$r" && find . -name '*.flac' | sort | sed -n 1,6p | sed 's|^\./||') > "$r/Long Road Trip Mix.m3u8"
    printf 'FILE "long.flac" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nINDEX 01 00:01:00\nTRACK 03 AUDIO\nINDEX 01 00:03:00\nTRACK 04 AUDIO\nINDEX 01 00:05:00\n' \
        > "$r/cue/long.cue"
    find "$r" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$r" "$out/demo-cue/data" "$out/demo-cue" > /dev/null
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

demo_cases() {
    rm -rf "${out:?}/demo-cases"
    mkdir -p "$out/demo-cases/root"
    local r=$out/demo-cases/root t dir no title artist album
    local tracks=(
        "Garçon-à-Kölné|01|Où ça brûle, señor, à Jönköpé|Älö Bråøn Łüsy|¡Le garçon à Kölné, où mañana!"
        "Garçon-à-Kölné|02|Kőré ıyı ÿöl tiếng|Älö Bråøn Łüsy|¡Le garçon à Kölné, où mañana!"
        "Ήρεμη-όχθη|01|Νέα ώρα|Ξανθη Ζωγραφου|Ήρεμος άνεμος της όχθης"
        "Ήρεμη-όχθη|02|Ίσως ύμνος|Ξανθη Ζωγραφου|Ήρεμος άνεμος της όχθης"
        "Жёлтая-роща|01|Ночная дрожь|Варвара Щёткина|Жёлтая роща и ежи"
        "Жёлтая-роща|02|Ещё раз|Варвара Щёткина|Жёлтая роща и ежи"
        "Peças-peûrs|01|Peûrs|Älö Bråøn Łüsy|Peças peûrs peças"
        "Silent-harbor|01|Still water|Mara Hollis|Silent harbor"
        "Щучья-ивняк|01|Щучья ивняк ёлка|Варвара Щёткина|Щучья ивняк ёлка"
        "Щётка-щётки|01|Щётка щётки ёлка|Варвара Щёткина|Щётка щётки ёлка"
        "Été|01|Neige|Québec|Été"
    )
    for t in "${tracks[@]}"; do
        IFS='|' read -r dir no title artist album <<< "$t"
        mkdir -p "$r/$dir"
        ffmpeg -hide_banner -loglevel error -y -i "$out/fixtures/lib/broken/untagged.flac" -map_metadata -1 -c copy \
            -metadata title="$title" -metadata artist="$artist" -metadata album="$album" -metadata track="${no#0}" \
            "$r/$dir/$no.flac"
    done
    find "$r" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$r" "$out/demo-cases/data" "$out/demo-cases" > /dev/null
    mkdir -p "$out/demo-cases/data/eq"
    printf 'Preamp: -6.4 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\nFilter 2: ON PK Fc 2400 Hz Gain -3.2 dB Q 1.41\n' \
        > "$out/demo-cases/data/eq/Écouteurs à Zoë.txt"
}

demo_stylebig() {
    rm -rf "${out:?}/demo-stylebig"
    mkdir -p "$out/demo-stylebig"
    "$out/host/funeos-gen" "$out/demo-stylebig/root" 619 2 3 "$out/fixtures/img/cover600.jpg" > /dev/null
    find "$out/demo-stylebig/root" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$out/demo-stylebig/root" "$out/demo-stylebig/data" "$out/demo-stylebig" > /dev/null
}

demo_style() {
    rm -rf "${out:?}/demo-style"
    cp -a "$out/demo" "$out/demo-style"
    local r=$out/demo-style/root f i=0 h
    while IFS= read -r f; do
        h=$((i * 137 % 360))
        magick -size 600x600 gradient:"hsl($h,60%,60%)-hsl($(((h + 40) % 360)),60%,30%)" -sampling-factor 4:4:4 \
            -interlace none -quality 90 "$r/$f"
        i=$((i + 1))
    done < <(cd "$r" && find . -name cover.jpg | sort)
    ffmpeg -hide_banner -loglevel error -y -i "$r/folder/a.flac" -c copy \
        -metadata genre='Progressive Electronic And Ambient Soundtrack' "$r/folder/genre.flac"
    mv "$r/folder/genre.flac" "$r/folder/a.flac"
    f=$(cd "$r" && find . -name '01 Neko Lebel.flac' -print -quit)
    [[ -n $f ]] || { echo "build.sh: demo-style track 01 Neko Lebel missing" >&2; exit 1; }
    ffmpeg -hide_banner -loglevel error -y -i "$r/$f" -f lavfi -i anullsrc=r=8000:cl=mono -i "$r/${f%/*}/cover.jpg" \
        -t 180 -map 1:a -map 2:v -map_metadata 0 -metadata title='Neko Jupel' -c:a flac -c:v copy \
        -disposition:v attached_pic "$r/descender.flac"
    mv "$r/descender.flac" "$r/$f"
    f=$(cd "$r" && find "${f%/*}" -name '03 *.flac' -print -quit)
    [[ -n $f ]] || { echo "build.sh: demo-style track 03 beside 01 Neko Lebel missing" >&2; exit 1; }
    ffmpeg -hide_banner -loglevel error -y -i "$r/$f" -f lavfi -i anullsrc=r=8000:cl=mono \
        -i "$out/fixtures/img/cover200.jpg" -t 180 -map 1:a -map 2:v -map_metadata 0 -c:a flac -c:v copy \
        -disposition:v attached_pic "$r/ownart.flac"
    mv "$r/ownart.flac" "$r/$f"
    find "$r" -exec touch -h -d @1791640260 {} +
    "$out/host/funeos" --scan "$r" "$out/demo-style/data" "$out/demo-style" > /dev/null
}

shot() {
    local bin=$1 file=$2 screen=$3
    local bat=$out/demo/battery d=$out/demo
    [[ $screen == *:low ]] && bat=$out/demo/battery-low
    [[ $screen == lyind:*:fullstatus* || $screen == pulldown:*:full ]] && bat=$out/demo/battery-full
    local bdimg=a
    [[ $screen == lyind:*:white || $screen == pulldown:*:white ]] && bdimg=white
    [[ $screen == lydim:*:white || $screen == lydim:*:hi ]] && bdimg=${screen##*:}
    [[ $screen == saver:*:dark* ]] && bdimg=dark
    [[ $screen == saver:*:light* ]] && bdimg=hi
    local bd=$out/fixtures/img/bd${bdw}
    [[ $screen == props:* ]] && d=$out/demo-props
    [[ $screen == style:* ]] && d=$out/demo-style
    [[ ($screen == lybg:* && $screen != lybg:*:tidal) || $screen == lydim:* || $screen == lyscene:lyplain* ||
        $screen == gswipe:*:nppair:@Lyrics_* ]] && d=$out/demo-lybg
    [[ $screen == lycue:* || $screen == lyslide:*:cue* ]] && d=$out/demo-cue
    [[ $screen == big:* ]] && d=$out/demo-big screen=${screen#big:}
    [[ $screen == group:* ]] && d=$out/demo-group screen=${screen#group:}
    [[ $screen == cue:* ]] && d=$out/demo-cue screen=${screen#cue:}
    [[ $screen == cases:* ]] && d=$out/demo-cases screen=${screen#cases:}
    [[ $screen == stylebig:* ]] && d=$out/demo-stylebig screen=${screen#stylebig:}
    local art=art
    [[ $screen == bd* || $screen == abl* || $screen == lydim* || $screen == lyfade* ]] && art=art-bd
    [[ $screen == lyind:*:white || $screen == pulldown:*:white ]] && art=art-white
    [[ $screen == lydim:*:none ]] && art=art-none
    [[ $screen == lybg:* && $screen != lybg:*:tidal ]] && art=art-bd
    [[ $screen == lybg:*:none ]] && art=art-none
    [[ $screen == apk:* ]] && art=art-apk
    [[ $screen == apk:*:one || $screen == apk:*:multi || $screen == apk:*:artists ]] && art=art-apk0
    if [[ $screen == reader:* ]]; then
        local rd rc=0
        rd=$(mktemp -d "$out/tmp/read.XXXXXX") || return 1
        if mkdir -p "$rd/data/dev" "$rd/root" "$rd/art" "$rd/run" && : > "$rd/data/dev/log"; then
            env FUNEOS_FONTS="$out/fonts" FUNEOS_FALLBACK_DIR="$fall" FUNEOS_LIBRARY_ROOT="$rd/root" \
                FUNEOS_DATA_DIR="$rd/data" FUNEOS_DEV_DIR="$rd/data/dev" FUNEOS_ART_DIR="$rd/art" \
                FUNEOS_RUN_DIR="$rd/run" FUNEOS_SHOT="$file" FUNEOS_SHOT_SCREEN="$screen" FUNEOS_BATTERY="$bat" \
                FUNEOS_SHOT_PICTURES="$out/fixtures/img" FUNEOS_SHOT_SVCROWS="$here/shots/svcrows" "$bin" || rc=$?
        else
            rc=1
        fi
        rm -rf "${rd:?}"
        return $rc
    fi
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
        FUNEOS_SHOT_PICTURES="$out/fixtures/img" FUNEOS_SHOT_SVCROWS="$here/shots/svcrows" "$bin" || rc=$?
    rmdir "$mt"
    return $rc
}

shot_todo() {
    . "$here/shots/shots.sh"
    todo=()
    local s j f g hit keep=()
    if [[ $what == styleshots ]]; then
        for s in "${style_list[@]}"; do
            todo+=("$out/styleshots/${s//:/-}.png|$s")
        done
    elif [[ $what == styleasks ]]; then
        for s in "${ask_list[@]}"; do
            todo+=("$out/styleasks/${s//:/-}.png|$s")
        done
    elif [[ $what == stylemotion ]]; then
        for s in "${stylemotion_list[@]}"; do
            todo+=("$out/stylemotion/${s%%=*}.png|${s#*=}")
        done
    else
        for s in "${shot_list[@]}"; do
            todo+=("$out/shots/${s//:/-}.png|$s")
        done
        for s in "${big_list[@]}"; do
            todo+=("$out/shots/${s%%=*}.png|big:${s#*=}")
        done
        for s in "${group_list[@]}"; do
            todo+=("$out/shots/${s%%=*}.png|group:${s#*=}")
        done
        for s in "${cue_list[@]}"; do
            todo+=("$out/shots/${s%%=*}.png|cue:${s#*=}")
        done
        for s in "${nav_list[@]}"; do
            todo+=("$out/shots/navbar-${s%%=*}.png|${s#*=}")
        done
    fi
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

shot_dir() {
    rm -rf "${out:?}/${1:?}" "${out:?}"/tmp/mnt.* "${out:?}"/tmp/read.*
    mkdir -p "$out/$1"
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
    local k
    for k in "${todo[@]}"; do
        [[ ${k#*|} == cases:* ]] && { demo_cases; break; }
    done
    shot_dir shots
    local pooled=() failed=0 j file screen
    for j in "${todo[@]}"; do
        IFS='|' read -r file screen <<< "$j"
        ((${#pooled[@]} < jobs)) || wait_one || failed=1
        slot shot "$out/host/funeos" "$file" "$screen"
        pooled+=("$!")
    done
    while ((${#pooled[@]})); do
        wait_one || failed=1
    done
    ((!failed)) || { echo "build.sh: a shot failed" >&2; return 1; }
    local f sums=()
    for f in "$out/shots/settings-500.png" \
        "$out/shots/settings-1200-pivot-"{output,effects,library,display,style,screens,power,connect,system}.png; do
        [[ -f $f ]] && sums+=("$(md5sum < "$f")")
    done
    (($(printf '%s\n' "${sums[@]}" | sort -u | grep -c .) == ${#sums[@]})) ||
        { echo "build.sh: two settings pivot shots are the same picture" >&2; return 1; }
}

styleshots() {
    local style_ui todo=()
    style_ui=$("$repo/build/lib/trait.sh" "$board" kStyleUi) || { echo "build.sh: no kStyleUi for $board" >&2; return 2; }
    [[ $style_ui == 1 ]] || { echo "build.sh: $what needs a board with the Style UI, $board has none" >&2; return 2; }
    shot_todo
    fixtures
    demo
    demo_style
    local k
    for k in "${todo[@]}"; do
        [[ ${k#*|} == cases:* ]] && { demo_cases; break; }
    done
    for k in "${todo[@]}"; do
        [[ ${k#*|} == stylebig:* ]] && { demo_stylebig; break; }
    done
    shot_dir "$what"
    local pooled=() failed=0 j file screen
    for j in "${todo[@]}"; do
        IFS='|' read -r file screen <<< "$j"
        ((${#pooled[@]} < jobs)) || wait_one || failed=1
        slot shot "$out/host/funeos" "$file" "$screen"
        pooled+=("$!")
    done
    while ((${#pooled[@]})); do
        wait_one || failed=1
    done
    ((!failed)) || { echo "build.sh: a style shot failed" >&2; return 1; }
}

if ((lsmode)); then
    set -f
    case ${FUNEOS_LISTS_TARGET:-} in
        host)
            if [[ $board == pbrec ]]; then
                rec_host
            else
                build_host
            fi ;;
        dev) if [[ $board == pbrec ]]; then rec_dev; else build_dev; fi ;;
        probe) lconf=$board-probe probe ;;
        glprobe) lconf=$board-glprobe glprobe ;;
        *) echo "build.sh: FUNEOS_LISTS_TARGET ${FUNEOS_LISTS_TARGET:-}, want host, dev, probe or glprobe" >&2; exit 2 ;;
    esac
    exit 0
fi
case $what in
    host | dev | "$arch" | all) tables_check ;;
esac
case $what in
    shots | shotenv | styleshots | styleasks | stylemotion | all) fonts_check ;;
esac
if [[ $board == pbrec ]]; then
    guard
    case $what in
        host) rec_deps; rec_host ;;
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
            [[ -z ${dev_pid:-} ]] || wait "$dev_pid" ;;
        dev | "$arch")
            [[ $asan == 0 && $tsan == 0 ]] || { echo "build.sh: BOARD=pbrec dev takes no FUNEOS_ASAN or FUNEOS_TSAN" >&2; exit 2; }
            rec_deps
            rec_dev ;;
        shots) rec_shots ;;
        gen) rec_deps ;;
        gen-dev) rec_deps; toolchain ;;
        *) echo "usage: BOARD=pbrec build.sh [all|host|dev|$arch|shots|lists|gen|gen-dev]" >&2; exit 2 ;;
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
        host | all) deps; build_host ;;
        *) echo "usage: FUNEOS_ASAN=1 or FUNEOS_TSAN=1 build.sh [all|host]" >&2; exit 2 ;;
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
    glprobe) glprobe ;;
    gcc) gcc_a32g ;;
    table) table_out ;;
    formats) formats_out ;;
    shots) shots ;;
    styleshots | styleasks | stylemotion) styleshots ;;
    shotlist)
        todo=()
        shot_todo
        for j in "${todo[@]}"; do
            f=${j%%|*}
            f=${f##*/}
            echo "${f%.png}"
        done ;;
    shotenv)
        "$here/shots/toolver.sh"
        (cd "$fall" && find . -type f -printf '%P\n' | sort | xargs -r -d '\n' md5sum | sed 's/^/font /') ;;
    all)
        deps
        toolchain
        arch_check dev
        audio all
        audio_built=1
        (build_dev) &
        dev_pid=$!
        (build_host)
        if ((shots_on)); then
            (shots)
        fi
        wait "$dev_pid"
        ;;
    *) echo "usage: build.sh [all|host|dev|$arch|probe|glprobe|gcc|table|formats|shots|shotlist|shotenv|styleshots|styleasks|stylemotion|source|lists|gen|gen-dev]" >&2
        exit 2 ;;
esac
