#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_INSTALLER_OUT:-$here/out}
passed=0 failed=0 inner=0 lsmode=0
[[ ${1:-} == lists ]] && lsmode=2 inner=1
[[ ${1:-} == lists-one ]] && lsmode=1 inner=1
((lsmode != 1)) || exec {lsfd}>&1 1>&2

finish() {
    local rc=$?
    ((inner)) && return
    ((rc == 0 || failed > 0)) || failed=1
    echo "installer: $passed passed, $failed failed"
    exit $((failed > 0 ? 1 : 0))
}
trap finish EXIT

pm=(podman)
[[ -z ${FUNEOS_PODMAN_ROOT:-} ]] || pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
image=funeos-installer:$(sha256sum "$here/container/Containerfile" | cut -c1-12)
mingw=x86_64-w64-mingw32

usage() {
    cat >&2 <<EOF
usage: installer/build.sh TARGET...
  deps     fetch libusb, libwdi, Mbed TLS, zlib and the MediaTek DA into \$FUNEOS_CACHE (default ~/.cache/funeos),
           build the Alpine image
  linux    static x86_64 funeos-install in the Alpine container (podman)
  win64    funeos-install.exe with $mingw-g++ (wizard, CLI and drivers)
  linux-release, win64-release  the same as linux and win64 as release builds (no FD_SIG_FWTEST), out/<target>,
           versioned by installer/VERSION
  sign     out/win64-signed/funeos-install.exe: win64-release's exe signed with the funeos-install-win key in
           \$FUNEOS_WIN_KEYS (default ~/keystores/funeos-install-win) and an RFC 3161 time stamp, then verified
  release  linux-release, win64-release and sign, then out/release: both programs, the exe unsigned too, their sums;
           from a clean git tree, or with the commit in FUNEOS_SOURCE_COMMIT outside one
  version  print the version a build stamps and exit, "version release" the release's
  lists    the compile and link lines of every target, as player/board/configs.txt holds them
  gen      the sources and the generated headers of every target, no compile
Output: \$FUNEOS_INSTALLER_OUT (default installer/out). The last line is "installer: N passed, M failed".
EOF
}

pin() { sed -n "/^$1=/{s///p;q;}" "$repo/player/pins.sh"; }

mbt_ver=$(pin mbt_ver)
mbt_url=$(pin mbt_url)
mbt_url=${mbt_url//'${mbt_ver}'/$mbt_ver}
mbt_sha=$(pin mbt_sha)
mbt_dir=$cache/src/mbedtls-$mbt_ver
zlib_ver=$(pin zlib_ver)
zlib_url=$(pin zlib_url)
zlib_url=${zlib_url//'${zlib_ver}'/$zlib_ver}
zlib_sha=$(pin zlib_sha)
zlib_dir=$cache/src/zlib-$zlib_ver
read -r usb_ver usb_url usb_sha < <(awk '$1 == "libusb" {print $2, $3, $4}' "$here/deps.txt")
usb_dir=$cache/src/libusb-$usb_ver
read -r wdi_ver wdi_url wdi_sha < <(awk '$1 == "libwdi" {print $2, $3, $4}' "$here/deps.txt")
wdi_dir=$cache/src/libwdi-$wdi_ver
read -r mtk_da_ver mtk_da_url mtk_da_sha < <(awk '$1 == "mtk-da" {print $2, $3, $4}' "$here/deps.txt")
mtk_da_file=$cache/mtk-da-$mtk_da_ver.bin
known_dlls=(advapi32 combase comdlg32 gdi32 imm32 kernel32 msvcrt ole32 oleaut32 psapi rpcrt4 sechost setupapi shell32
    shlwapi user32 ws2_32)
winsrc=() play=()
tool_ver=${FUNEOS_INSTALL_VERSION:-}
file_ver=$(< "$here/VERSION")
[[ $file_ver =~ ^(0|[1-9][0-9]{0,3})(\.(0|[1-9][0-9]{0,2})){2}$ ]] ||
    { echo "installer: VERSION holds '$file_ver', not a version N.N.N" >&2; exit 1; }
release_ver=${FUNEOS_INSTALL_VERSION:-$file_ver}
no_ver=$((lsmode != 0))
if ((no_ver == 0 && $# > 0)); then
    no_ver=1
    for t in "$@"; do
        [[ $t == gen ]] || no_ver=0
    done
fi
if [[ -z $tool_ver ]] && ((no_ver == 0)); then
    tool_ver=$file_ver-dev
    ! dev_ver=$(git -C "$repo" describe --always --dirty --exclude '*' 2> /dev/null) || tool_ver+=-$dev_ver
fi
((lsmode == 0)) || tool_ver=@version

env_ver() {
    [[ -z ${FUNEOS_INSTALL_VERSION:-} || $FUNEOS_INSTALL_VERSION =~ ^[A-Za-z0-9._+-]+$ ]] || {
        echo "installer: FUNEOS_INSTALL_VERSION is not a version, got '$FUNEOS_INSTALL_VERSION'" >&2
        return 1
    }
}

if [[ ${1:-} == version ]]; then
    inner=1
    env_ver || exit 1
    [[ ${2:-} != release ]] || tool_ver=$release_ver
    echo "$tool_ver"
    exit 0
fi

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part.$$" "$url" ||
        { echo "installer: download failed for $url" >&2; return 1; }
    echo "$sha  $dst.part.$$" | sha256sum -c --status || { echo "installer: sha256 mismatch for $url" >&2; return 1; }
    mv "$dst.part.$$" "$dst"
}

unpack() {
    local tar=$1 dir=$2
    [[ -d $dir ]] && return
    rm -rf "${dir:?}.part.$$"
    mkdir -p "$dir.part.$$"
    tar -C "$dir.part.$$" --strip-components=1 -xf "$tar"
    mv "$dir.part.$$" "$dir" 2> /dev/null || rm -rf "${dir:?}.part.$$"
}

sources() {
    [[ $mbt_ver =~ ^[0-9]+(\.[0-9]+)+$ && $mbt_sha =~ ^[0-9a-f]{64}$ && $mbt_url == https://* ]] ||
        { echo "installer: no Mbed TLS pin in player/pins.sh" >&2; return 1; }
    [[ $zlib_ver =~ ^[0-9]+(\.[0-9]+)+$ && $zlib_sha =~ ^[0-9a-f]{64}$ && $zlib_url == https://* ]] ||
        { echo "installer: no zlib pin in player/pins.sh" >&2; return 1; }
    [[ $usb_ver =~ ^[0-9]+(\.[0-9]+)+$ && $usb_sha =~ ^[0-9a-f]{64}$ && $usb_url == https://* ]] ||
        { echo "installer: no libusb row in installer/deps.txt" >&2; return 1; }
    [[ $wdi_ver =~ ^[0-9]+(\.[0-9]+)+$ && $wdi_sha =~ ^[0-9a-f]{64}$ && $wdi_url == https://* ]] ||
        { echo "installer: no libwdi row in installer/deps.txt" >&2; return 1; }
    [[ $mtk_da_ver =~ ^[0-9a-f]{40}$ && $mtk_da_sha =~ ^[0-9a-f]{64}$ && $mtk_da_url == https://* ]] ||
        { echo "installer: no mtk-da row in installer/deps.txt" >&2; return 1; }
    mkdir -p "$cache/src"
    fetch "$mbt_url" "$cache/mbedtls-$mbt_ver.tar.bz2" "$mbt_sha"
    unpack "$cache/mbedtls-$mbt_ver.tar.bz2" "$mbt_dir"
    fetch "$zlib_url" "$cache/zlib-$zlib_ver.tar.gz" "$zlib_sha"
    unpack "$cache/zlib-$zlib_ver.tar.gz" "$zlib_dir"
    fetch "$usb_url" "$cache/libusb-$usb_ver.tar.bz2" "$usb_sha"
    unpack "$cache/libusb-$usb_ver.tar.bz2" "$usb_dir"
    fetch "$wdi_url" "$cache/libwdi-$wdi_ver.tar.gz" "$wdi_sha"
    unpack "$cache/libwdi-$wdi_ver.tar.gz" "$wdi_dir"
    fetch "$mtk_da_url" "$mtk_da_file" "$mtk_da_sha"
}

container() {
    "${pm[@]}" image exists "$image" ||
        "${pm[@]}" build -q -t "$image" -f "$here/container/Containerfile" "$here/container" > /dev/null
}

da_inc() {
    local out=$1
    python3 - "$mtk_da_file" "$out.$$" <<'PY' || { rm -f "$out.$$"; return 1; }
import struct, sys, hashlib
src, out = sys.argv[1], sys.argv[2]
want = {1: (61260, "aa97f0c332e6dbd3afe93ad2deb226dc2693579746008b8cc600e1ce26236117", 0x200000, 0x100),
        2: (201900, "ecb1c4a155f874b0f919761cce024ce12eb32894581311289aa502cce6ca7099", 0x80000000, 0x100)}
b = open(src, "rb").read()
base, esz, entry = 0x6c, 0xdc, None
for i in range(50):
    o = base + i * esz
    magic, hw, _, hwver, swver = struct.unpack_from("<5H", b, o)
    if magic == 0xdada and hw == 0x8590:
        entry = o
        break
if entry is None:
    sys.exit("installer: no MT8590 entry in " + src)
if i != 47 or hwver != 0xca00 or swver != 0:
    sys.exit("installer: the MT8590 entry in %s is entry %d, hw version 0x%x, sw version 0x%x, want 47, 0xca00, 0"
             % (src, i, hwver, swver))
def emit(name, data):
    rows = ["    " + ",".join("0x%02x" % c for c in data[i:i + 16]) + "," for i in range(0, len(data), 16)]
    return "const unsigned char %s[] = {\n%s\n};\n" % (name, "\n".join(rows))
text, meta = "", []
for idx in (1, 2):
    buf, ln, addr, soff, sig = struct.unpack_from("<5I", b, entry + 20 + idx * 20)
    data = b[buf:buf + ln]
    wln, wsha, waddr, wsig = want[idx]
    if ln != wln or hashlib.sha256(data).hexdigest() != wsha or addr != waddr or sig != wsig:
        sys.exit("installer: DA stage %d does not match the pinned record" % idx)
    text += emit("kDaStage%d" % idx, data)
    meta.append((idx, addr, sig))
for idx, addr, sig in meta:
    text += "const unsigned int kDaStage%dAddr = 0x%xu;\n" % (idx, addr)
text += "const unsigned int kDaStage1Sig = 0x%xu;\n" % meta[0][2]
open(out, "w").write(text)
PY
    if cmp -s "$out.$$" "$out" 2> /dev/null; then
        rm -f "$out.$$"
    else
        mv "$out.$$" "$out"
    fi
}

dx160_inc() {
    local out=$1 k n s z more bad= dup= uuid po=${1%/*}/po fws=" "
    FUNEOS_PLAYER_OUT=$po "$repo/build/lib/facts.sh" dx160 > /dev/null &&
        uuid=$(FUNEOS_PLAYER_OUT=$po "$repo/build/lib/trait.sh" dx160 kDataUuid) ||
        { echo "installer: no kDataUuid in the dx160 board facts (build/lib/trait.sh dx160 kDataUuid)" >&2; return 1; }
    [[ $uuid =~ ^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$ ]] ||
        { echo "installer: the dx160 kDataUuid '$uuid' is no lowercase random UUID" >&2; return 1; }
    while read -r k n s z more; do
        case $k in
            layout)
                if [[ ! $n =~ ^[a-z_]+$ || ! $s =~ ^0x[0-9a-f]{1,8}$ || -n $more ]] ||
                    [[ $z != - && ! $z =~ ^0x[0-9a-f]{1,8}$ ]]; then
                    bad="$k $n $s $z $more"
                    break
                fi
                if [[ $z == - ]]; then
                    printf 'FD_DX160_LAYOUT("%s", %s, 0, true)\n' "$n" "$s"
                else
                    printf 'FD_DX160_LAYOUT("%s", %s, %s, false)\n' "$n" "$s" "$z"
                fi
                ;;
            ibasso)
                if [[ ! $n =~ ^[0-9]+(\.[0-9]+)+$ || $s != image || ! $z =~ ^[1-9][0-9]{0,9}$ ]] ||
                    ((z > 33554432)) || [[ ! $more =~ ^[0-9a-f]{64}$ ]]; then
                    bad="$k $n $s $z $more"
                    break
                fi
                if [[ $fws == *" $n "* ]]; then
                    dup=$n
                    break
                fi
                fws+="$n "
                printf 'FD_DX160_IBASSO("%s", %s, "%s")\n' "$n" "$z" "$more"
                ;;
            '') ;;
            *)
                bad="$k $n $s $z $more"
                break
                ;;
        esac
    done < "$repo/build/dx160/installer.txt" > "$out.$$"
    if [[ -n $bad ]]; then
        rm -f "$out.$$"
        echo "installer: build/dx160/installer.txt row '$bad' is no layout <name> <start> <size or -> row" \
            "and no ibasso <fw> image <length> <sha256> row" >&2
        return 1
    fi
    if [[ -n $dup || $fws == " " ]]; then
        rm -f "$out.$$"
        echo "installer: build/dx160/installer.txt has" \
            "${dup:+two ibasso rows for firmware $dup}${dup:-no ibasso row}" >&2
        return 1
    fi
    printf 'FD_DX160_DATA_UUID("%s")\n' "$uuid" >> "$out.$$"
    if cmp -s "$out.$$" "$out"; then
        rm -f "$out.$$"
    else
        mv "$out.$$" "$out"
    fi
}

boards_inc() {
    local out=$1 all=$2 names b n=0 bad=
    . "$repo/player/dev/boards.sh"
    names=$(board_names) || return 1
    for b in $names; do
        board_facts "$b" || { bad="row $b does not read"; break; }
        [[ $b =~ ^[a-z0-9]+$ ]] || { bad="board name '$b' is not lowercase letters and digits"; break; }
        ((all)) || [[ $board_image != - && $board_legs != halted ]] || continue
        printf 'FD_BUILD_BOARD("%s")\n' "$b"
        n=$((n + 1))
    done > "$out.$$"
    [[ -n $bad ]] || ((n > 0)) || bad="no board has an image and legs other than halted"
    if [[ -n $bad ]]; then
        rm -f "$out.$$"
        echo "installer: player/board/boards.txt: $bad" >&2
        return 1
    fi
    if cmp -s "$out.$$" "$out"; then
        rm -f "$out.$$"
    else
        mv "$out.$$" "$out"
    fi
}

logmask_inc() {
    local out=$1 src=$repo/build/rootfs/usr/libexec/funeos-logmask.sed l n=0 bad=
    while IFS= read -r l || [[ -n $l ]]; do
        n=$((n + 1))
        if [[ $l != s/* || $l == *')mask"'* || $l == *[[:cntrl:]]* ]]; then
            bad="line $n is no s/PATTERN/REPLACEMENT/FLAGS rule the installer reads"
            break
        fi
        printf 'FD_LOGMASK(%d, R"mask(%s)mask")\n' "$n" "$l"
    done < "$src" > "$out.$$"
    [[ -n $bad ]] || ((n > 0)) || bad="it holds no rule"
    if [[ -n $bad ]]; then
        rm -f "$out.$$"
        echo "installer: build/rootfs/usr/libexec/funeos-logmask.sed: $bad" >&2
        return 1
    fi
    if cmp -s "$out.$$" "$out"; then
        rm -f "$out.$$"
    else
        mv "$out.$$" "$out"
    fi
}

gen() {
    local dir=$1 all=1
    mkdir -p "$dir/gen"
    [[ ${dir##*/} != *-release ]] || all=0
    boards_inc "$dir/gen/boards.inc" "$all"
    python3 "$repo/player/sig/keys.py" "$repo/build/sign" "$dir/gen/keys.inc"
    python3 "$repo/player/sig/keys.py" --feed "$repo/build/sign" "$dir/gen/feedkeys.inc"
    { printf 'R"stock('; cat "$repo/build/a105/stock.txt"; printf ')stock"\n'; } > "$dir/gen/stock.inc.$$"
    if cmp -s "$dir/gen/stock.inc.$$" "$dir/gen/stock.inc"; then
        rm -f "$dir/gen/stock.inc.$$"
    else
        mv "$dir/gen/stock.inc.$$" "$dir/gen/stock.inc"
    fi
    python3 -I "$repo/build/a30/table.py" "$repo/build/a30" a30 a40 a50 > /dev/null ||
        { echo "installer: build/a30/installer.txt does not check (build/a30/table.py)" >&2; exit 1; }
    { printf 'R"a30('; cat "$repo/build/a30/installer.txt"; printf ')a30"\n'; } > "$dir/gen/a30.inc.$$"
    if cmp -s "$dir/gen/a30.inc.$$" "$dir/gen/a30.inc"; then
        rm -f "$dir/gen/a30.inc.$$"
    else
        mv "$dir/gen/a30.inc.$$" "$dir/gen/a30.inc"
    fi
    dx160_inc "$dir/gen/dx160.inc"
    da_inc "$dir/gen/da.inc"
    logmask_inc "$dir/gen/logmask.inc"
}

libusb() {
    local dir=$1 host=$2 cc=$3
    local stamp="$usb_ver $usb_sha $("$cc" --version | sed -n 1p) $*"
    [[ -f $dir/libusb/lib/libusb-1.0.a && $(cat "$dir/libusb/stamp" 2> /dev/null) == "$stamp" ]] && return
    rm -rf "${dir:?}/libusb" "${dir:?}/libusb-build"
    mkdir -p "$dir/libusb-build"
    (cd "$dir/libusb-build" && CC=$cc "$usb_dir/configure" -q ${host:+--host=$host} --prefix="$dir/libusb" \
        --enable-static --disable-shared "${@:4}" > configure.log 2>&1 ||
        { tail -n 40 configure.log >&2; exit 1; })
    make -C "$dir/libusb-build" -s -j"$jobs" install > "$dir/libusb-build/make.log" 2>&1 ||
        { tail -n 40 "$dir/libusb-build/make.log" >&2; return 1; }
    echo "$stamp" > "$dir/libusb/stamp"
    rm -rf "${dir:?}/libusb-build"
}

libwdi() {
    local dir=$1/libwdi src=$1/libwdi/src/libwdi c
    local config=('#define OPT_M64 1' '#define WDF_VER 1011' '#define _GNU_SOURCE 1')
    local flags=(-std=gnu99 -Os -w -m64 -D_WIN64 -DWINVER=0x0601 -D_WIN32_WINNT=0x0601 -D_WIN32_IE=0x0700 -DCOBJMACROS
        -ffile-prefix-map="$dir/src"=libwdi -I"$src")
    local stamp="$wdi_ver $wdi_sha $(sha256sum < "$here/patches/libwdi-winusb-inbox.patch" | cut -c1-64)"
    stamp+=" ${config[*]} ${flags[*]}"
    stamp+=" $("$mingw-gcc" --version | sed -n 1p) $(gcc --version | sed -n 1p)"
    [[ -f $dir/libwdi.a && $(cat "$dir/stamp" 2> /dev/null) == "$stamp" ]] && return
    rm -rf "${dir:?}"
    mkdir -p "$src" "$dir/include"
    cp -R "$wdi_dir/libwdi/." "$src/"
    patch -s -d "$dir/src" -p1 < "$here/patches/libwdi-winusb-inbox.patch"
    printf '%s\n' "${config[@]}" > "$src/config.h"
    "$mingw-gcc" "${flags[@]}" -static -s -o "$src/installer_x64.exe" "$src/installer.c" -lsetupapi -lnewdev -lole32
    imports_check "$src/installer_x64.exe" newdev
    gcc -std=gnu23 -w -I"$src" -o "$src/embedder" "$src/embedder.c"
    (cd "$src" && ./embedder embedded.h > embedder.log)
    for c in logging tokenizer vid_data pki libwdi_dlg libwdi; do
        "$mingw-gcc" "${flags[@]}" -ffunction-sections -fdata-sections -c -o "$src/$c.o" "$src/$c.c"
    done
    "$mingw-ar" rcs "$dir/libwdi.a" "$src"/logging.o "$src"/tokenizer.o "$src"/vid_data.o "$src"/pki.o \
        "$src"/libwdi_dlg.o "$src"/libwdi.o
    cp "$src/libwdi.h" "$dir/include/"
    echo "installer: libwdi $wdi_ver installer_x64.exe $(stat -c %s "$src/installer_x64.exe") bytes, libwdi.a" \
        "$(stat -c %s "$dir/libwdi.a") bytes, imports of installer_x64.exe" \
        "$("$mingw-objdump" -p "$src/installer_x64.exe" | sed -n 's/^\tDLL Name: //p' | tr '\n' ' ')"
    echo "$stamp" > "$dir/stamp"
}

imports_check() {
    local bin=$1 bad=() all=() d n
    shift
    while read -r d; do
        all+=("$d")
        n=${d,,}
        n=${n%.dll}
        [[ " ${known_dlls[*]} $* " == *" $n "* || $n == api-ms-win-crt-* ]] || bad+=("$d")
    done < <("$mingw-objdump" -p "$bin" | sed -n 's/^\tDLL Name: //p')
    [[ " ${all[*],,} " == *" kernel32.dll "* ]] ||
        { echo "installer: $bin import list reads '${all[*]}', no KERNEL32.dll" >&2; return 1; }
    ((${#bad[@]} == 0)) ||
        { echo "installer: $bin imports ${bad[*]}: not a KnownDLL, a UCRT set or one of: $*" >&2; return 1; }
}

core=(clock os log fastboot mtk rkusb rsce adb adbkey release record stock slots journal lock awake unit gpt gates
    ops evidence backup fetch flow update a30 dx160 m500 restore report scrub)

trust=(-DFD_SIG_FWTEST)
kind=

objects() {
    local dir=$1 cxx=$2 cc=$3
    shift 3
    local mflags=(-I"$mbt_dir/include" -iquote "$here/core" "-DMBEDTLS_CONFIG_FILE=\"installer_mbedtls.h\"")
    local flags=(-std=c++17 -Os -Wall -Wextra -Wno-missing-field-initializers -ffunction-sections -fdata-sections
        -ffile-prefix-map="$repo"=. -I"$dir/gen" -I"$zlib_dir" -DFUNEOS_SEQ=0 "${trust[@]}" "${mflags[@]}" "$@")
    local c s o
    if ((lsmode == 0)); then
        ver="$("$cxx" --version | sed -n 1p) $("$cc" --version | sed -n 1p)"
        mkdir -p "$dir/obj"
    fi
    objs=() fobjs=()
    for c in "$mbt_dir"/library/*.c; do
        o=$dir/obj/mbt_$(basename "$c" .c).o
        pool object "$o" "$cc" -std=gnu23 -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" -I"$mbt_dir/library" "$@" \
            -c "$c"
        objs+=("$o")
    done
    for c in adler32 crc32 inffast inflate inftrees zutil; do
        pool object "$dir/obj/zlib_$c.o" "$cc" -std=gnu23 -O2 -w -ffunction-sections -fdata-sections "$@" -c "$zlib_dir/$c.c"
        objs+=("$dir/obj/zlib_$c.o")
    done
    for s in "${core[@]}"; do
        pool object "$dir/obj/core_$s.o" "$cxx" "${flags[@]}" -c "$here/core/$s.cpp"
        objs+=("$dir/obj/core_$s.o")
    done
    pool object "$dir/obj/sig.o" "$cxx" "${flags[@]}" -O2 -c "$repo/player/sig/sig.cpp"
    objs+=("$dir/obj/sig.o")
    for c in "${play[@]}"; do
        pool object "$dir/obj/${c##*/}.o" "$cxx" "${flags[@]}" -O2 -c "$repo/player/$c.cpp"
        objs+=("$dir/obj/${c##*/}.o")
    done
    pool object "$dir/obj/core_usbdev.o" "$cxx" "${flags[@]}" -I"$dir/libusb/include/libusb-1.0" -c "$here/core/usbdev.cpp"
    pool object "$dir/obj/cli_main.o" "$cxx" "${flags[@]}" "-DFUNEOS_INSTALL_VERSION=\"$tool_ver\"" \
        -c "$here/cli/main.cpp"
    pool object "$dir/obj/core_run.o" "$cxx" "${flags[@]}" -c "$here/core/run.cpp"
    objs+=("$dir/obj/core_usbdev.o" "$dir/obj/core_run.o")
    fobjs+=("$dir/obj/cli_main.o")
    for c in "${winsrc[@]}"; do
        pool object "$dir/obj/win_$c.o" "$cxx" "${flags[@]}" -c "$here/win/$c.cpp"
        fobjs+=("$dir/obj/win_$c.o")
    done
    drain
}

linkto() {
    local o=$1
    shift
    if ((lsmode)); then
        lsput binary "$o" "$@"
    else
        "$@" -o "$o.$$"
        mv "$o.$$" "$o"
    fi
}

linux_in() {
    local dir=${1:-/out} play=(core/json lib/feedlist lib/inflate lib/uptdata net/http net/url sys/cardlayout sys/ext4 sys/fatid)
    ((lsmode)) || libusb "$dir" "" gcc --disable-udev
    objects "$dir" g++ gcc
    linkto "$dir/funeos-install" g++ -static -s "${fobjs[@]}" "${objs[@]}" "$dir/libusb/lib/libusb-1.0.a" -pthread \
        -Wl,--gc-sections -Wl,-z,pack-relative-relocs
}

linux_build() {
    local dir=$out/linux$kind cj=$((jobs < 6 ? jobs : 6))
    sources
    container
    gen "$dir"
    mkdir -p "$dir/tmp"
    "${pm[@]}" run --rm --network none --memory=14g --cpus=6 -v "$repo:/src:ro" -v "$cache:/cache:ro" -v "$dir:/out" \
        -e FUNEOS_CACHE=/cache -e TMPDIR=/out/tmp -e OMP_NUM_THREADS="$cj" -e FUNEOS_INSTALLER_INNER=1 \
        -e FUNEOS_INSTALL_VERSION="$tool_ver" -e FUNEOS_INSTALLER_KIND="$kind" "$image" \
        bash /src/installer/build.sh linux-in
    rm -rf "${dir:?}/tmp"
    local bin=$dir/funeos-install size needed
    size=$(stat -c %s "$bin")
    needed=$(readelf -d "$bin" 2> /dev/null | grep -c NEEDED || true)
    echo "installer: linux $bin $size bytes, $needed NEEDED, $(file -b "$bin")"
    ((needed == 0)) || { echo "installer: $bin has NEEDED entries" >&2; return 1; }
    ((size < 4304 * 1024)) || {
        echo "installer: $bin is $size bytes, want under 4304 KiB (4402104 bytes with the a345 recovery restore," \
            "5192 of margin)" >&2
        return 1
    }
    trust_check "$bin"
}

trust_check() {
    local want=fwtest feed=present got
    [[ $kind != -release ]] || want=release feed=absent
    got=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$1") || return 1
    [[ $got == "$want" ]] || { echo "installer: $1 is a $got build, want $want" >&2; return 1; }
    echo "installer: $1 funeos-trust $want"
    got=$(python3 "$repo/player/sig/keys.py" --feed-test "$repo/build/sign" "$1") || return 1
    [[ $got == "$feed" ]] || { echo "installer: $1 feed test key $got, want $feed" >&2; return 1; }
    echo "installer: $1 feed test key $feed"
}

win_flags() {
    winflags=(-D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -D__USE_MINGW_ANSI_STDIO=1 -I"$1/libwdi/include")
}

gen_all() {
    local d
    sources
    for d in linux win64 linux-release win64-release; do
        gen "$out/$d"
    done
}

win_libs=(-lcomctl32 -lsetupapi -lole32 -luuid -lshell32 -lntdll)

win64_build() {
    local dir=$out/win64$kind winflags winsrc=(route drivers wizard)
    local play=(core/json lib/feedlist lib/inflate lib/uptdata net/http sys/cardlayout sys/ext4 sys/fatid)
    if ((lsmode == 0)); then
        sources
        gen "$dir"
        libusb "$dir" "$mingw" "$mingw-gcc"
        libwdi "$dir"
    fi
    win_flags "$dir"
    objects "$dir" "$mingw-g++" "$mingw-gcc" "${winflags[@]}"
    if ((lsmode == 0)); then
        (cd "$here/win" && "$mingw-windres" -O coff -o "$dir/obj/pages.o.$$" pages.rc)
        mv "$dir/obj/pages.o.$$" "$dir/obj/pages.o"
    fi
    linkto "$dir/funeos-install.exe" "$mingw-g++" -static -static-libgcc -static-libstdc++ -municode -mwindows -s \
        "${fobjs[@]}" "$dir/obj/pages.o" "${objs[@]}" "$dir/libusb/lib/libusb-1.0.a" "$dir/libwdi/libwdi.a" \
        "${win_libs[@]}" -Wl,--gc-sections
    ((lsmode == 0)) || return 0
    local bin=$dir/funeos-install.exe
    echo "installer: win64 $bin $(stat -c %s "$bin") bytes, $(file -b "$bin")"
    echo "installer: win64 imports $("$mingw-objdump" -p "$bin" | sed -n 's/^\tDLL Name: //p' | tr '\n' ' ')"
    imports_check "$bin" comctl32 ntdll
    trust_check "$bin"
}

step() {
    local name=$1 rc=0
    shift
    set +e
    (
        set -e
        trap wait EXIT
        "$@"
    )
    rc=$?
    set -e
    if ((rc)); then
        failed=$((failed + 1))
        echo "installer: $name failed, rc $rc"
    else
        passed=$((passed + 1))
    fi
    return 0
}

release_linux() {
    local trust=() kind=-release tool_ver=$release_ver
    linux_build
}

release_win64() {
    local trust=() kind=-release tool_ver=$release_ver
    win64_build
}

sign_win64() {
    local src=$out/win64-release/funeos-install.exe dir=$out/win64-signed kind=-release crt=$here/win/funeos-install-win.crt
    local keys=${FUNEOS_WIN_KEYS:-$HOME/keystores/funeos-install-win} tool=${FUNEOS_OSSLSIGNCODE:-osslsigncode}
    local tsa=http://timestamp.digicert.com tsaca=${FUNEOS_TSA_CA:-/etc/ssl/certs/ca-certificates.crt} leaf got
    rm -f "$dir/funeos-install.exe" "$dir/funeos-install.exe.part"
    [[ -f $src ]] || { echo "installer: sign needs $src, build win64-release first" >&2; return 1; }
    command -v "$tool" > /dev/null || { echo "installer: sign needs $tool" >&2; return 1; }
    command -v openssl > /dev/null || { echo "installer: sign needs openssl" >&2; return 1; }
    [[ -f $keys/key.pem && -f $keys/cert.pem ]] || { echo "installer: sign needs key.pem and cert.pem in $keys" >&2; return 1; }
    leaf=$(openssl x509 -in "$crt" -outform DER | sha256sum | cut -c1-64) ||
        { echo "installer: $crt does not read as a certificate" >&2; return 1; }
    got=$(openssl x509 -in "$keys/cert.pem" -outform DER | sha256sum | cut -c1-64) ||
        { echo "installer: $keys/cert.pem does not read as a certificate" >&2; return 1; }
    [[ $got == "$leaf" ]] || { echo "installer: $keys/cert.pem is not the certificate in $crt" >&2; return 1; }
    trust_check "$src" || return 1
    mkdir -p "$dir" || return 1
    "$tool" sign -certs "$keys/cert.pem" -key "$keys/key.pem" -h sha256 -n "funeOS installer" -i https://funeos.com \
        -ts "$tsa" -in "$src" -out "$dir/funeos-install.exe.part" > "$dir/sign.log" 2>&1 ||
        { cat "$dir/sign.log" >&2; rm -f "$dir/funeos-install.exe.part"; echo "installer: sign failed at $tsa" >&2; return 1; }
    "$tool" verify -CAfile "$crt" -TSA-CAfile "$tsaca" -require-leaf-hash "sha256:$leaf" \
        -in "$dir/funeos-install.exe.part" > "$dir/verify.log" 2>&1 &&
        grep -qx 'Timestamp Server Signature verification: ok' "$dir/verify.log" ||
        { cat "$dir/verify.log" >&2; rm -f "$dir/funeos-install.exe.part"
            echo "installer: the signed exe does not verify with $crt and a time stamp" >&2; return 1; }
    mv "$dir/funeos-install.exe.part" "$dir/funeos-install.exe" || return 1
    echo "installer: sign $dir/funeos-install.exe $(stat -c %s "$dir/funeos-install.exe") bytes, funeos-install-win," \
        "time stamp $tsa"
}

release_head() {
    local head=
    [[ $(git -C "$repo" rev-parse --show-toplevel 2> /dev/null) -ef $repo ]] &&
        head=$(git -C "$repo" describe --always --abbrev=40 --dirty --exclude '*')
    head=${head:-${FUNEOS_SOURCE_COMMIT:-}}
    [[ $head =~ ^[0-9a-f]{40}$ ]] ||
        { echo "installer: release wants a clean git tree or FUNEOS_SOURCE_COMMIT, got '$head'" >&2; return 1; }
    echo "$head"
}

release_dir() {
    local dir=$out/release head=$1 now
    now=$(release_head)
    [[ $now == "$head" ]] || { echo "installer: the tree went from $head to $now" >&2; return 1; }
    install -D -m 755 "$out/linux-release/funeos-install" "$dir/funeos-install"
    install -m 644 "$out/win64-release/funeos-install.exe" "$dir/funeos-install-unsigned.exe"
    install -m 644 "$out/win64-signed/funeos-install.exe" "$dir/funeos-install.exe"
    echo "$release_ver $head" > "$dir/version.txt"
    (cd "$dir" && sha256sum funeos-install funeos-install.exe funeos-install-unsigned.exe | tee sha256.txt)
}

if [[ ${1:-} == linux-in ]]; then
    inner=1
    [[ ${FUNEOS_INSTALLER_INNER:-} == 1 ]] || { echo "installer: linux-in runs inside the build container" >&2; exit 2; }
    cache=${FUNEOS_CACHE:?}
    mbt_dir=$cache/src/mbedtls-$mbt_ver
    zlib_dir=$cache/src/zlib-$zlib_ver
    usb_dir=$cache/src/libusb-$usb_ver
    [[ ${FUNEOS_INSTALLER_KIND:-} != -release ]] || trust=()
    . "$repo/player/objects.sh"
    linux_in
    exit 0
fi

lists_all() {
    local t
    lsdir=$(mktemp -d)
    trap 'rm -rf "${lsdir:?}"' EXIT
    for t in linux win64 linux-release win64-release; do
        env FUNEOS_LISTS_TARGET="$t" "$BASH" "$here/build.sh" lists-one > "$lsdir/$t" 2> "$lsdir/$t.err" ||
            { cat "$lsdir/$t.err" >&2; echo "installer: lists for $t failed" >&2; exit 1; }
    done
    (cd "$lsdir" && cat linux win64 linux-release win64-release) | lsnorm "$out" @iout "$cache" @cache "$repo" @repo > "$lsdir/all"
    lsfold "$lsdir/all"
}

if ((lsmode)); then
    . "$repo/player/objects.sh"
    ((lsmode == 1)) || { lists_all; exit 0; }
    set -f
    lconf=installer-${FUNEOS_LISTS_TARGET:-}
    case ${FUNEOS_LISTS_TARGET:-} in
        linux) linux_in "$out/linux" ;;
        win64) win64_build ;;
        linux-release) trust=() && kind=-release && linux_in "$out/linux-release" ;;
        win64-release) trust=() && kind=-release && win64_build ;;
        *) echo "installer: FUNEOS_LISTS_TARGET ${FUNEOS_LISTS_TARGET:-}, want linux, win64, linux-release or win64-release" >&2; exit 2 ;;
    esac
    exit 0
fi
(($#)) || { usage; failed=1; exit 2; }
env_ver || { failed=1; exit 1; }
mkdir -p "$out"
. "$repo/player/objects.sh"
cmp -s <("$BASH" "$here/build.sh" lists) <(awk 'index($1, "installer-") == 1' "$repo/player/board/configs.txt") ||
    { echo "installer: player/board/configs.txt does not hold what installer/build.sh lists," \
        "run player/tools/configs.sh --lists (no compile, any host)" >&2; failed=1; exit 1; }
for t in "$@"; do
    case $t in
        deps)
            step deps sources
            step image container
            ;;
        linux) step linux linux_build ;;
        win64) step win64 win64_build ;;
        linux-release) step linux-release release_linux ;;
        win64-release) step win64-release release_win64 ;;
        sign) step sign sign_win64 ;;
        gen) step gen gen_all ;;
        release)
            rm -rf "${out:?}/release"
            if ! head=$(release_head); then
                failed=$((failed + 1))
                continue
            fi
            step linux-release release_linux
            step win64-release release_win64
            step sign sign_win64
            if ((failed)); then
                echo "installer: release not put together, $failed failed"
            else
                step release release_dir "$head"
            fi
            ;;
        *) usage; failed=$((failed + 1)) ;;
    esac
done
