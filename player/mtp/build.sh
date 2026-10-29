#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_MTP_OUT:-$here/out}
what=${1:-all}

tc_name=mips32el--musl--stable-2026.08-1
tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/${tc_name}.tar.xz
tc_sha=e8517d51ba86699d5efaac62fc50fd9267dbdbc8b2cd3eb5b658db3582286778

umtp=umtprd-1.8.1
umtp_url=https://github.com/viveris/uMTP-Responder/archive/refs/tags/$umtp.tar.gz
umtp_sha=6f57f61a1993059bcdd5f598d8c2a3888991497ef42ba3594947f00bd7746b1f
export SOURCE_DATE_EPOCH=1761696000

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    mkdir -p "$(dirname "$dst")"
    curl -sSfL --retry 4 --retry-all-errors -o "$dst.part" "$url" || curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url"
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "mtp/build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

prepare() {
    tarball=$cache/$umtp.tar.gz
    if [[ -f $here/$umtp.tar.gz ]]; then
        tarball=$here/$umtp.tar.gz
        echo "$umtp_sha  $tarball" | sha256sum -c --status || { echo "mtp/build.sh: sha256 mismatch for $tarball" >&2; exit 1; }
    else
        fetch "$umtp_url" "$tarball" "$umtp_sha"
    fi
    local stamp
    stamp=$( (echo "$umtp_sha"; cat "$here"/patches/*.patch) | md5sum | cut -c1-32)
    src=$out/src
    if [[ -f $src/.stamp && $(cat "$src/.stamp") == "$stamp" ]]; then
        mkdir -p "$out/licenses"
        cp "$src/LICENSE" "$out/licenses/umtprd.txt"
        return
    fi
    rm -rf "${out:?}/src" "${out:?}/src.part"
    mkdir -p "$out/src.part"
    tar -C "$out/src.part" --strip-components=1 -xzf "$tarball"
    local p
    for p in "$here"/patches/*.patch; do
        patch -d "$out/src.part" -p1 -s --no-backup-if-mismatch < "$p" || { echo "mtp/build.sh: $p does not apply" >&2; exit 1; }
    done
    echo "$stamp" > "$out/src.part/.stamp"
    mv "$out/src.part" "$src"
    mkdir -p "$out/licenses"
    cp "$src/LICENSE" "$out/licenses/umtprd.txt"
}

. "$here/../objects.sh"

compile() {
    local o=$1
    shift
    mkdir -p "$(dirname "$o")"
    object "$o" "$@"
}

build() {
    local target=$1 cc=$2 strip=$3 flags=$4 ldflags=$5
    local obj=$out/obj/$target ver s o objs=()
    read -r -a fl <<<"$flags"
    read -r -a lf <<<"$ldflags"
    ver="$("$cc" --version | head -n 1) $flags $SOURCE_DATE_EPOCH"
    mkdir -p "$out/$target"
    for s in "$src"/src/*.c "$src"/src/mtp_operations/*.c; do
        o=$obj/$(basename "${s%.c}").o
        objs+=("$o")
        pool compile "$o" "$cc" "${fl[@]}" -I"$src/inc" -Wall -c "$s"
    done
    drain
    "$cc" "${fl[@]}" -o "$out/$target/umtprd" "${objs[@]}" "${lf[@]}" -lpthread -lrt
    if [[ $target == mips ]]; then
        "$strip" "$out/$target/umtprd"
    else
        "$cc" "${fl[@]}" -std=gnu11 -Wall -Wextra -I"$src/inc" -o "$out/$target/name_test" "$here/tests/name_test.c" \
            "$src/src/funeos_name.c" "$src/src/usbstring.c" "${lf[@]}"
        "$cc" "${fl[@]}" -std=gnu11 -Wall -Wextra -o "$out/$target/op_test" "$here/tests/op_test.c" "${lf[@]}"
        "$cc" -O2 -std=gnu11 -Wall -Wextra -shared -fPIC -o "$out/$target/fault_io.so" "$here/tests/fault_io.c" -ldl
    fi
    echo "mtp/build.sh: $out/$target/umtprd $(wc -c < "$out/$target/umtprd") bytes"
}

run_tests() {
    local target=$1 tmp=${TMPDIR:-/tmp}
    "$out/$target/name_test"
    "$out/$target/op_test" "$out/$target/umtprd" "$tmp" "$out/$target/fault_io.so"
}

srcpack() {
    prepare
    local name=$umtp-funeos-src stage=$out/pack
    rm -rf "${stage:?}"
    mkdir -p "$stage/$name/patches" "$stage/$name/tests"
    cp "$tarball" "$stage/$name/"
    cp "$here"/patches/*.patch "$stage/$name/patches/"
    cp "$here"/tests/*.c "$stage/$name/tests/"
    cp "$here/build.sh" "$here/../objects.sh" "$here/../jobs.sh" "$stage/$name/"
    sed -i 's|\. "\$here/\.\./objects\.sh"|. "$here/objects.sh"|' "$stage/$name/build.sh"
    tar -C "$stage" --owner=0 --group=0 --numeric-owner --sort=name --mtime=@0 -cf - "$name" | gzip -n > "$out/$name.tar.gz"
    rm -rf "${stage:?}"
    echo "mtp/build.sh: $out/$name.tar.gz"
}

case $what in
    host | all | test | asan | mips | src) ;;
    *) echo "mtp/build.sh: $what, want host, mips, asan, test, src or all" >&2; exit 2 ;;
esac

if [[ $what == src ]]; then
    srcpack
    exit 0
fi
prepare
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
    build mips "$bin/mipsel-linux-gcc" "$bin/mipsel-linux-strip" \
        "-march=mips32r2 -O2 -ffunction-sections -fdata-sections" "-static -Wl,--gc-sections"
fi
if [[ $what == host || $what == all ]]; then
    build host gcc strip "-O2" ""
    run_tests host
fi
if [[ $what == test ]]; then
    run_tests host
fi
if [[ $what == asan ]]; then
    build asan gcc strip "-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" ""
    run_tests asan
fi
