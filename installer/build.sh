#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_INSTALLER_OUT:-$here/out}
tmp=${TMPDIR:-/tmp}/funeos-installer.$$
passed=0 failed=0 inner=0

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
  deps     fetch libusb and Mbed TLS into \$FUNEOS_CACHE (default ~/.cache/funeos), build the Alpine image
  linux    static x86_64 funeos-install in the Alpine container (podman)
  win64    funeos-install.exe with $mingw-g++
  test     host unit tests on the fake unit
  asan     the same under ASan and UBSan
  wintest  the host unit tests for Windows
  release  the release archives
Output: \$FUNEOS_INSTALLER_OUT (default installer/out). The last line is "installer: N passed, M failed".
EOF
}

pin() { sed -n "s/^$1=//p" "$repo/player/build.sh" | head -n 1; }

mbt_ver=$(pin mbt_ver)
mbt_url=$(pin mbt_url)
mbt_url=${mbt_url//'${mbt_ver}'/$mbt_ver}
mbt_sha=$(pin mbt_sha)
mbt_dir=$cache/src/mbedtls-$mbt_ver
read -r usb_ver usb_url usb_sha < <(awk '$1 == "libusb" {print $2, $3, $4}' "$here/deps.txt")
usb_dir=$cache/src/libusb-$usb_ver
tool_ver=${FUNEOS_INSTALL_VERSION:-$(git -C "$repo" describe --tags --always --dirty 2> /dev/null || echo dev)}
[[ $tool_ver =~ ^[A-Za-z0-9._+-]+$ ]] || tool_ver=dev

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    curl -sSfL --retry 4 --retry-all-errors -o "$dst.part.$$" "$url" ||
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
    tar -C "$dir.part.$$" --strip-components=1 -xjf "$tar"
    mv "$dir.part.$$" "$dir" 2> /dev/null || rm -rf "${dir:?}.part.$$"
}

sources() {
    [[ $mbt_ver =~ ^[0-9]+(\.[0-9]+)+$ && $mbt_sha =~ ^[0-9a-f]{64}$ && $mbt_url == https://* ]] ||
        { echo "installer: no Mbed TLS pin in player/build.sh" >&2; return 1; }
    [[ $usb_ver =~ ^[0-9]+(\.[0-9]+)+$ && $usb_sha =~ ^[0-9a-f]{64}$ && $usb_url == https://* ]] ||
        { echo "installer: no libusb row in installer/deps.txt" >&2; return 1; }
    mkdir -p "$cache/src"
    fetch "$mbt_url" "$cache/mbedtls-$mbt_ver.tar.bz2" "$mbt_sha"
    unpack "$cache/mbedtls-$mbt_ver.tar.bz2" "$mbt_dir"
    fetch "$usb_url" "$cache/libusb-$usb_ver.tar.bz2" "$usb_sha"
    unpack "$cache/libusb-$usb_ver.tar.bz2" "$usb_dir"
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

core=(clock os log fastboot adb adbkey release stock slots journal lock awake unit gpt gates ops evidence backup flow restore report)

objects() {
    local dir=$1 cxx=$2 cc=$3 usb=$4
    shift 4
    local mflags=(-I"$mbt_dir/include" -iquote "$here/core" "-DMBEDTLS_CONFIG_FILE=\"installer_mbedtls.h\"")
    local flags=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -ffunction-sections -fdata-sections
        -ffile-prefix-map="$repo"=. -I"$dir/gen" -DFUNEOS_SEQ=0 -DFD_SIG_FWTEST "${mflags[@]}" "$@")
    local c s o
    ver="$("$cxx" --version | head -n 1) $("$cc" --version | head -n 1)"
    mkdir -p "$dir/obj"
    objs=() fobjs=() tobjs=()
    for c in "$mbt_dir"/library/*.c; do
        o=$dir/obj/mbt_$(basename "$c" .c).o
        pool object "$o" "$cc" -O2 -w -ffunction-sections -fdata-sections "${mflags[@]}" -I"$mbt_dir/library" "$@" -c "$c"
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
        objs+=("$dir/obj/core_usbdev.o")
        fobjs+=("$dir/obj/cli_main.o")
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
    fi
    drain
}

tests_build() {
    local dir=$1
    shift
    sources
    gen "$dir"
    objects "$dir" g++ gcc host "$@"
    g++ "$@" -o "$dir/installer-test.$$" "${tobjs[@]}" "${objs[@]}" -Wl,--gc-sections
    mv "$dir/installer-test.$$" "$dir/installer-test"
}

linux_in() {
    local dir=/out
    libusb "$dir" "" gcc --disable-udev
    objects "$dir" g++ gcc usb
    g++ -static -s -o "$dir/funeos-install.$$" "${fobjs[@]}" "${objs[@]}" "$dir/libusb/lib/libusb-1.0.a" -pthread \
        -Wl,--gc-sections
    mv "$dir/funeos-install.$$" "$dir/funeos-install"
}

linux_build() {
    local dir=$out/linux cj=$((jobs < 6 ? jobs : 6))
    sources
    container
    gen "$dir"
    mkdir -p "$dir/tmp"
    "${pm[@]}" run --rm --network none --memory=14g --cpus=6 -v "$repo:/src:ro" -v "$cache:/cache:ro" -v "$dir:/out" \
        -e FUNEOS_CACHE=/cache -e TMPDIR=/out/tmp -e OMP_NUM_THREADS="$cj" -e FUNEOS_INSTALLER_INNER=1 \
        -e FUNEOS_INSTALL_VERSION="$tool_ver" "$image" \
        bash /src/installer/build.sh linux-in
    rm -rf "${dir:?}/tmp"
    local bin=$dir/funeos-install size needed
    size=$(stat -c %s "$bin")
    needed=$(readelf -d "$bin" 2> /dev/null | grep -c NEEDED || true)
    echo "installer: linux $bin $size bytes, $needed NEEDED, $(file -b "$bin")"
    ((needed == 0)) || { echo "installer: $bin has NEEDED entries" >&2; return 1; }
    ((size < 2 * 1024 * 1024)) || { echo "installer: $bin is $size bytes, want under 2 MiB" >&2; return 1; }
}

win64_build() {
    local dir=$out/win64
    sources
    gen "$dir"
    libusb "$dir" "$mingw" "$mingw-gcc"
    objects "$dir" "$mingw-g++" "$mingw-gcc" usb -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -D__USE_MINGW_ANSI_STDIO=1
    "$mingw-g++" -static -static-libgcc -static-libstdc++ -municode -s -o "$dir/funeos-install.exe.$$" \
        "${fobjs[@]}" "${objs[@]}" "$dir/libusb/lib/libusb-1.0.a" -Wl,--gc-sections
    mv "$dir/funeos-install.exe.$$" "$dir/funeos-install.exe"
    local bin=$dir/funeos-install.exe
    echo "installer: win64 $bin $(stat -c %s "$bin") bytes, $(file -b "$bin")"
    echo "installer: win64 imports $("$mingw-objdump" -p "$bin" | sed -n 's/^\tDLL Name: //p' | tr '\n' ' ')"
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
        "$dir/installer-test" "$repo" "$here/tests/fixtures" "$scratch" > "$log" 2>&1 || rc=$?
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

if [[ ${1:-} == linux-in ]]; then
    inner=1
    [[ ${FUNEOS_INSTALLER_INNER:-} == 1 ]] || { echo "installer: linux-in runs inside the build container" >&2; exit 2; }
    cache=${FUNEOS_CACHE:?}
    mbt_dir=$cache/src/mbedtls-$mbt_ver
    usb_dir=$cache/src/libusb-$usb_ver
    . "$repo/player/objects.sh"
    linux_in
    exit 0
fi

(($#)) || { usage; failed=1; exit 2; }
mkdir -p "$out" "$tmp"
. "$repo/player/objects.sh"
for t in "$@"; do
    case $t in
        deps)
            step deps sources
            step image container
            ;;
        linux) step linux linux_build ;;
        win64) step win64 win64_build ;;
        test) run_tests host ;;
        asan) run_tests asan -fsanitize=address,undefined -fno-sanitize=vptr -fno-omit-frame-pointer -g ;;
        wintest) echo "installer: wintest is not built yet (Step 5)"; failed=$((failed + 1)) ;;
        release) echo "installer: release is not built yet (Step 7)"; failed=$((failed + 1)) ;;
        *) usage; failed=$((failed + 1)) ;;
    esac
done
