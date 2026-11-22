#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_INSTALLER_OUT:-$here/out}
tmp=${TMPDIR:-/tmp}/funeos-installer.$$
passed=0 failed=0 inner=0 lsmode=0
[[ ${1:-} == lists ]] && lsmode=2 inner=1
[[ ${1:-} == lists-one ]] && lsmode=1 inner=1
((lsmode != 1)) || exec {lsfd}>&1 1>&2

finish() {
    local rc=$?
    rm -rf "${tmp:?}"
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
  deps     fetch libusb, libwdi and Mbed TLS into \$FUNEOS_CACHE (default ~/.cache/funeos), build the Alpine image
  linux    static x86_64 funeos-install in the Alpine container (podman)
  win64    funeos-install.exe with $mingw-g++ (wizard, CLI and drivers), then wintest
  linux-release, win64-release  the same as linux and win64 as release builds (no FD_SIG_FWTEST), out/<target>
  test     host unit tests on the fake unit, then the trust suite built as a release build (out/reltest)
  asan     the same under ASan and UBSan
  wintest  the host unit tests for Windows, out/wintest/installer-test.exe (built, not run)
  release  the release archives, versioned only by FUNEOS_INSTALL_VERSION or .funeos-release
  version  print the version a build stamps and exit, "version release" the release's
  lists    the compile and link lines of every target, as player/board/configs.txt holds them
  gen      the sources and the generated headers of every target, no compile
Output: \$FUNEOS_INSTALLER_OUT (default installer/out). The last line is "installer: N passed, M failed".
EOF
}

pin() { sed -n "s/^$1=//p" "$repo/player/pins.sh" | head -n 1; }

mbt_ver=$(pin mbt_ver)
mbt_url=$(pin mbt_url)
mbt_url=${mbt_url//'${mbt_ver}'/$mbt_ver}
mbt_sha=$(pin mbt_sha)
mbt_dir=$cache/src/mbedtls-$mbt_ver
read -r usb_ver usb_url usb_sha < <(awk '$1 == "libusb" {print $2, $3, $4}' "$here/deps.txt")
usb_dir=$cache/src/libusb-$usb_ver
read -r wdi_ver wdi_url wdi_sha < <(awk '$1 == "libwdi" {print $2, $3, $4}' "$here/deps.txt")
wdi_dir=$cache/src/libwdi-$wdi_ver
known_dlls=(advapi32 combase comdlg32 gdi32 imm32 kernel32 msvcrt ole32 oleaut32 psapi rpcrt4 sechost setupapi shell32
    shlwapi user32 ws2_32)
winsrc=()
tool_ver=${FUNEOS_INSTALL_VERSION:-}
desc_err=
desc_failed=0
no_ver=$((lsmode != 0))
if ((no_ver == 0 && $# > 0)); then
    no_ver=1
    for t in "$@"; do
        [[ $t == gen ]] || no_ver=0
    done
fi
if [[ -z $tool_ver ]] && ((no_ver == 0)); then
    desc_file=$(mktemp) || { echo "installer: mktemp failed" >&2; exit 1; }
    if tool_ver=$(git -C "$repo" describe --tags --always --dirty 2> "$desc_file"); then
        [[ $tool_ver =~ ^[A-Za-z0-9._+-]+$ ]] ||
            { echo "installer: git describe gives '$tool_ver', not a version" >&2; rm -f "${desc_file:?}"; exit 1; }
    else
        desc_failed=1
        desc_err=$(head -n 1 "$desc_file")
        tool_ver=dev
    fi
    rm -f "${desc_file:?}"
fi
((lsmode == 0)) || tool_ver=@version

release_ver() {
    local v=${FUNEOS_INSTALL_VERSION:-}
    [[ -n $v || ! -f $repo/.funeos-release ]] || v=$(awk '$1 == "version" {print $2}' "$repo/.funeos-release")
    [[ $v =~ ^[A-Za-z0-9._+-]+$ ]] || {
        echo "installer: release needs a version from FUNEOS_INSTALL_VERSION or $repo/.funeos-release, got '$v'" >&2
        return 1
    }
    tool_ver=$v
}

env_ver() {
    [[ -z ${FUNEOS_INSTALL_VERSION:-} || $FUNEOS_INSTALL_VERSION =~ ^[A-Za-z0-9._+-]+$ ]] || {
        echo "installer: FUNEOS_INSTALL_VERSION is not a version, got '$FUNEOS_INSTALL_VERSION'" >&2
        return 1
    }
}

if [[ ${1:-} == version ]]; then
    inner=1
    [[ ${2:-} != release ]] || release_ver || exit 1
    env_ver || exit 1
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
    [[ $usb_ver =~ ^[0-9]+(\.[0-9]+)+$ && $usb_sha =~ ^[0-9a-f]{64}$ && $usb_url == https://* ]] ||
        { echo "installer: no libusb row in installer/deps.txt" >&2; return 1; }
    [[ $wdi_ver =~ ^[0-9]+(\.[0-9]+)+$ && $wdi_sha =~ ^[0-9a-f]{64}$ && $wdi_url == https://* ]] ||
        { echo "installer: no libwdi row in installer/deps.txt" >&2; return 1; }
    mkdir -p "$cache/src"
    fetch "$mbt_url" "$cache/mbedtls-$mbt_ver.tar.bz2" "$mbt_sha"
    unpack "$cache/mbedtls-$mbt_ver.tar.bz2" "$mbt_dir"
    fetch "$usb_url" "$cache/libusb-$usb_ver.tar.bz2" "$usb_sha"
    unpack "$cache/libusb-$usb_ver.tar.bz2" "$usb_dir"
    fetch "$wdi_url" "$cache/libwdi-$wdi_ver.tar.gz" "$wdi_sha"
    unpack "$cache/libwdi-$wdi_ver.tar.gz" "$wdi_dir"
}

container() {
    "${pm[@]}" image exists "$image" ||
        "${pm[@]}" build -q -t "$image" -f "$here/container/Containerfile" "$here/container" > /dev/null
}

gen() {
    local dir=$1
    mkdir -p "$dir/gen"
    python3 "$repo/player/sig/keys.py" "$repo/build/sign" "$dir/gen/keys.inc"
    { printf 'R"stock('; cat "$repo/build/a105/stock.txt"; printf ')stock"\n'; } > "$dir/gen/stock.inc.$$"
    if cmp -s "$dir/gen/stock.inc.$$" "$dir/gen/stock.inc"; then
        rm -f "$dir/gen/stock.inc.$$"
    else
        mv "$dir/gen/stock.inc.$$" "$dir/gen/stock.inc"
    fi
}

libusb() {
    local dir=$1 host=$2 cc=$3
    local stamp="$usb_ver $usb_sha $("$cc" --version | head -n 1) $*"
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
    stamp+=" $("$mingw-gcc" --version | head -n 1) $(gcc --version | head -n 1)"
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

core=(clock os log fastboot adb adbkey release record stock slots journal lock awake unit gpt gates ops evidence backup
    flow restore report)

trust=(-DFD_SIG_FWTEST)
suites=()
kind=

objects() {
    local dir=$1 cxx=$2 cc=$3 usb=$4
    shift 4
    local mflags=(-I"$mbt_dir/include" -iquote "$here/core" "-DMBEDTLS_CONFIG_FILE=\"installer_mbedtls.h\"")
    local flags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -ffunction-sections -fdata-sections
        -ffile-prefix-map="$repo"=. -I"$dir/gen" -DFUNEOS_SEQ=0 "${trust[@]}" "${mflags[@]}" "$@")
    local c s o
    if ((lsmode == 0)); then
        ver="$("$cxx" --version | head -n 1) $("$cc" --version | head -n 1)"
        mkdir -p "$dir/obj"
    fi
    objs=() fobjs=() tobjs=()
    for c in "$mbt_dir"/library/*.c; do
        o=$dir/obj/mbt_$(basename "$c" .c).o
        pool object "$o" "$cc" -std=gnu23 -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" -I"$mbt_dir/library" "$@" \
            -c "$c"
        objs+=("$o")
    done
    for s in "${core[@]}"; do
        pool object "$dir/obj/core_$s.o" "$cxx" "${flags[@]}" -c "$here/core/$s.cpp"
        objs+=("$dir/obj/core_$s.o")
    done
    pool object "$dir/obj/sig.o" "$cxx" "${flags[@]}" -c "$repo/player/sig/sig.cpp"
    objs+=("$dir/obj/sig.o")
    if [[ $usb == usb ]]; then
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
    else
        for c in fakeunit fakeshell; do
            pool object "$dir/obj/fake_$c.o" "$cxx" "${flags[@]}" -c "$here/fake/$c.cpp"
            tobjs+=("$dir/obj/fake_$c.o")
        done
        for c in "$here"/tests/*.cpp; do
            o=$dir/obj/test_$(basename "$c" .cpp).o
            pool object "$o" "$cxx" "${flags[@]}" -c "$c"
            tobjs+=("$o")
        done
        for c in route drivers; do
            pool object "$dir/obj/win_$c.o" "$cxx" "${flags[@]}" -c "$here/win/$c.cpp"
            tobjs+=("$dir/obj/win_$c.o")
        done
    fi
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

tests_build() {
    local dir=$1
    shift
    if ((lsmode == 0)); then
        sources
        gen "$dir"
    fi
    objects "$dir" g++ gcc host "$@"
    linkto "$dir/installer-test" g++ "$@" "${tobjs[@]}" "${objs[@]}" -Wl,--gc-sections
}

linux_in() {
    local dir=${1:-/out}
    ((lsmode)) || libusb "$dir" "" gcc --disable-udev
    objects "$dir" g++ gcc usb
    linkto "$dir/funeos-install" g++ -static -s "${fobjs[@]}" "${objs[@]}" "$dir/libusb/lib/libusb-1.0.a" -pthread \
        -Wl,--gc-sections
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
    ((size < 2 * 1024 * 1024)) || { echo "installer: $bin is $size bytes, want under 2 MiB" >&2; return 1; }
    trust_check "$bin"
}

trust_check() {
    local want=fwtest got
    [[ $kind != -release ]] || want=release
    got=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$1") || return 1
    [[ $got == "$want" ]] || { echo "installer: $1 is a $got build, want $want" >&2; return 1; }
    echo "installer: $1 funeos-trust $want"
}

win_flags() {
    winflags=(-D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -D__USE_MINGW_ANSI_STDIO=1 -I"$1/libwdi/include")
}

gen_all() {
    local d
    sources
    for d in host asan reltest linux win64 linux-release win64-release; do
        gen "$out/$d"
    done
}

win_libs=(-lcomctl32 -lsetupapi -lole32 -luuid -lshell32 -lntdll)

win64_build() {
    local dir=$out/win64$kind winflags winsrc=(route drivers wizard)
    if ((lsmode == 0)); then
        sources
        gen "$dir"
        libusb "$dir" "$mingw" "$mingw-gcc"
        libwdi "$dir"
    fi
    win_flags "$dir"
    objects "$dir" "$mingw-g++" "$mingw-gcc" usb "${winflags[@]}"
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

wintest_build() {
    local dir=$out/win64 to=$out/wintest winflags
    if ((lsmode == 0)); then
        sources
        gen "$dir"
        libwdi "$dir"
    fi
    win_flags "$dir"
    objects "$dir" "$mingw-g++" "$mingw-gcc" host "${winflags[@]}"
    ((lsmode)) || mkdir -p "$to"
    linkto "$to/installer-test.exe" "$mingw-g++" -static -static-libgcc -static-libstdc++ -s "${tobjs[@]}" "${objs[@]}" \
        "$dir/libwdi/libwdi.a" "${win_libs[@]}" -Wl,--gc-sections
    ((lsmode == 0)) || return 0
    echo "installer: wintest $to/installer-test.exe $(stat -c %s "$to/installer-test.exe") bytes," \
        "$(file -b "$to/installer-test.exe")"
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

run_tests() {
    local name=$1 rc=0 line n m
    shift
    local dir=$out/$name
    set +e
    (
        set -e
        trap wait EXIT
        tests_build "$dir" "$@"
    )
    rc=$?
    set -e
    if ((rc)); then
        failed=$((failed + 1))
        echo "installer: $name build failed, rc $rc"
        return 0
    fi
    local scratch=$tmp/$name log=$dir/test.log
    mkdir -p "$scratch"
    env ASAN_OPTIONS=detect_leaks=1:halt_on_error=1:abort_on_error=0 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
        "$dir/installer-test" "$repo" "$here/tests/fixtures" "$scratch" "${suites[@]}" > "$log" 2>&1 || rc=$?
    sed "s/^/$name: /;s/^$name: FAIL /FAIL $name /" "$log"
    line=$(grep -E '^installer-test: [0-9]+ checks, [0-9]+ failed$' "$log" | tail -n 1 || true)
    if [[ -z $line ]]; then
        failed=$((failed + 1))
        echo "installer: $name tests gave no summary, rc $rc"
        return 0
    fi
    n=$(sed -E 's/^installer-test: ([0-9]+) checks.*/\1/' <<< "$line")
    m=$(sed -E 's/.* ([0-9]+) failed$/\1/' <<< "$line")
    passed=$((passed + n - m))
    failed=$((failed + m))
    if ((rc && !m)); then
        failed=$((failed + 1))
        echo "installer: $name tests exited $rc"
    fi
    rm -rf "${scratch:?}"
}

release_tests() {
    local trust=() suites=(trust)
    run_tests reltest
}

release_linux() {
    local trust=() kind=-release
    linux_build
}

release_win64() {
    local trust=() kind=-release
    win64_build
}

if [[ ${1:-} == linux-in ]]; then
    inner=1
    [[ ${FUNEOS_INSTALLER_INNER:-} == 1 ]] || { echo "installer: linux-in runs inside the build container" >&2; exit 2; }
    cache=${FUNEOS_CACHE:?}
    mbt_dir=$cache/src/mbedtls-$mbt_ver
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
    for t in host asan reltest linux win64 wintest linux-release win64-release; do
        env FUNEOS_LISTS_TARGET="$t" "$BASH" "$here/build.sh" lists-one > "$lsdir/$t" 2> "$lsdir/$t.err" ||
            { cat "$lsdir/$t.err" >&2; echo "installer: lists for $t failed" >&2; exit 1; }
    done
    (cd "$lsdir" && cat host asan reltest linux win64 wintest linux-release win64-release) | lsnorm "$out" @iout "$cache" @cache "$repo" @repo > "$lsdir/all"
    lsfold "$lsdir/all"
}

if ((lsmode)); then
    . "$repo/player/objects.sh"
    ((lsmode == 1)) || { lists_all; exit 0; }
    set -f
    lconf=installer-${FUNEOS_LISTS_TARGET:-}
    case ${FUNEOS_LISTS_TARGET:-} in
        host) tests_build "$out/host" ;;
        asan) tests_build "$out/asan" -fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g ;;
        reltest) trust=() && tests_build "$out/reltest" ;;
        linux) linux_in "$out/linux" ;;
        win64) win64_build ;;
        wintest) wintest_build ;;
        linux-release) trust=() && kind=-release && linux_in "$out/linux-release" ;;
        win64-release) trust=() && kind=-release && win64_build ;;
        *) echo "installer: FUNEOS_LISTS_TARGET ${FUNEOS_LISTS_TARGET:-}, want host, asan, reltest, linux, win64, wintest, linux-release or win64-release" >&2; exit 2 ;;
    esac
    exit 0
fi
(($#)) || { usage; failed=1; exit 2; }
for t in "$@"; do
    [[ $t != release ]] || release_ver || { failed=1; exit 1; }
    [[ $t != linux-release && $t != win64-release ]] || ((desc_failed == 0)) ||
        { echo "installer: $t needs a version: git describe failed (${desc_err:-no message})" >&2; failed=1; exit 1; }
done
env_ver || { failed=1; exit 1; }
mkdir -p "$out" "$tmp"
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
        win64)
            step win64 win64_build
            step wintest wintest_build
            ;;
        test)
            step version "$here/tests/version.sh"
            run_tests host
            release_tests
            ;;
        asan) run_tests asan -fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g ;;
        wintest) step wintest wintest_build ;;
        linux-release) step linux-release release_linux ;;
        win64-release) step win64-release release_win64 ;;
        gen) step gen gen_all ;;
        release) echo "installer: release is not built yet (Step 7)"; failed=$((failed + 1)) ;;
        *) usage; failed=$((failed + 1)) ;;
    esac
done
