#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_MTP_OUT:-$here/out}
what=${1:-all}
arch=mips
[[ ${BOARD:-} == a105 || ${BOARD:-} == pb || ${BOARD:-} == dx160 || ${BOARD:-} == r4 || ${BOARD:-} == m500 ]] && arch=a64
[[ ${BOARD:-} == a30 || ${BOARD:-} == a40 || ${BOARD:-} == a50 ]] && arch=a32
if [[ -n ${BOARD:-} && -f $here/../dev/boards.sh ]]; then
    . "$here/../dev/boards.sh"
    board_facts "$BOARD" || exit 2
    recipe=$here/../../$board_image/image.conf
    if [[ $board_image != - && -f $recipe && $(awk '$1 == "base" {print $2; exit}' "$recipe") == stage ]]; then
        pkgs=$(awk -v m="packages@$BOARD" '$1 == "packages" || $1 == m {w = $1; $1 = ""
            if (w == m) {o = o substr($0, 2) " "; f = 1} else d = d substr($0, 2) " "}
            END {printf "%s", (f ? o : d)}' "$recipe")
        if [[ $what != src && " $pkgs " != *" mtp "* ]]; then
            echo "mtp/build.sh: $board_image/image.conf ships no mtp package for $BOARD, nothing built"
            exit 0
        fi
    fi
fi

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
    curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url"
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
    local stamp pf=(-p1 -s -F0 -N --batch --no-backup-if-mismatch)
    stamp=$( (echo "$umtp_sha"; echo "patch ${pf[*]}"; cat "$here"/patches/*.patch) | md5sum | cut -c1-32)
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
        patch -d "$out/src.part" "${pf[@]}" < "$p" || { echo "mtp/build.sh: $p does not apply" >&2; exit 1; }
    done
    echo "$stamp" > "$out/src.part/.stamp"
    mv "$out/src.part" "$src"
    mkdir -p "$out/licenses"
    cp "$src/LICENSE" "$out/licenses/umtprd.txt"
}

. "$here/../objects.sh"
tc_vars "$arch"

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
    ver="$("$cc" --version | sed -n 1p) $flags $SOURCE_DATE_EPOCH"
    mkdir -p "$out/$target"
    for s in "$src"/src/*.c "$src"/src/mtp_operations/*.c; do
        o=$obj/$(basename "${s%.c}").o
        objs+=("$o")
        pool compile "$o" "$cc" "${fl[@]}" -std=gnu23 -I"$src/inc" -Wall -c "$s"
    done
    drain
    "$cc" "${fl[@]}" -o "$out/$target/umtprd" "${objs[@]}" "${lf[@]}" -lpthread -lrt
    [[ $target != "$arch" ]] || "$strip" "$out/$target/umtprd"
    echo "mtp/build.sh: $out/$target/umtprd $(wc -c < "$out/$target/umtprd") bytes"
}

conf_keys() {
    local conf=$here/../../build/pb/umtprd.conf k rest bad=0
    [[ -f $conf ]] || return 0
    while read -r k rest; do
        [[ -n $k ]] || continue
        grep -qF "{\"$k\"," "$src/src/mtp_cfg.c" || { echo "mtp/build.sh: $conf names $k, no umtprd keyword" >&2; bad=1; }
    done < "$conf"
    return "$bad"
}

srcpack() {
    prepare
    local name=$umtp-funeos-src stage=$out/pack
    rm -rf "${stage:?}"
    mkdir -p "$stage/$name/patches"
    cp "$tarball" "$stage/$name/"
    cp "$here"/patches/*.patch "$stage/$name/patches/"
    cp "$here/build.sh" "$here/../objects.sh" "$here/../jobs.sh" "$stage/$name/"
    sed -i 's|\. "\$here/\.\./objects\.sh"|. "$here/objects.sh"|' "$stage/$name/build.sh"
    tar -C "$stage" --owner=0 --group=0 --numeric-owner --sort=name --mtime=@0 -cf - "$name" | gzip -n > "$out/$name.tar.gz"
    rm -rf "${stage:?}"
    echo "mtp/build.sh: $out/$name.tar.gz"
}

case $what in
    host | all | "$arch" | src) ;;
    *) echo "mtp/build.sh: $what, want host, $arch, src or all" >&2; exit 2 ;;
esac

if [[ $what == src ]]; then
    srcpack
    exit 0
fi
prepare
if [[ $what == "$arch" || $what == all ]]; then
    fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    tc_unpack
    bin=$cache/$tc_name/bin
    build "$arch" "$bin/$tc_host-gcc" "$bin/$tc_host-strip" \
        "${tc_cpu[*]} -O2 -ffunction-sections -fdata-sections" "-static -Wl,--gc-sections"
fi
if [[ $what == host || $what == all ]]; then
    build host gcc strip "-O2" ""
    conf_keys
fi
