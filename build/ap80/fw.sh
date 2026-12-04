#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
epoch=${SOURCE_DATE_EPOCH:-${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2> /dev/null || date +%s)}}
[[ $epoch =~ ^[0-9]+$ ]] || { echo "fw: SOURCE_DATE_EPOCH $epoch, want seconds" >&2; exit 2; }
image=funeos-fw:$(cat "$repo/build/lib/container/Containerfile" "$repo/build/lib/container/ubi-requirements.txt" "$repo/build/lib/container/sortdir.c" | sha256sum | cut -c1-12)
ovl=$work/overlay
sources=(adb:build/ap80/adb player:build/rootfs player:build/ap80/rootfs)
lists=(build/ap80/player.base build/ap80/player.delete)

variants() {
    echo stock
    printf '%s\n' "${sources[@]%%:*}" | LC_ALL=C sort -u
}

stage() {
    local s v f
    for v in "$@"; do
        printf '%s\n' "${sources[@]%%:*}" | grep -qxF "$v" || { echo "fw: no variant $v, variants: $(variants | tr '\n' ' ')" >&2; exit 1; }
        rm -rf "${ovl:?}/$v"
        mkdir -p "$ovl/$v"
        for s in "${sources[@]}"; do
            [[ ${s%%:*} == "$v" ]] || continue
            while IFS= read -r f; do
                [[ ! -e $ovl/$v/$f && ! -L $ovl/$v/$f ]] || { echo "fw: $v/$f is in more than one source of ${sources[*]}" >&2; exit 1; }
            done < <(cd "$repo/${s#*:}" && find . ! -type d)
            cp -a "$repo/${s#*:}/." "$ovl/$v/"
        done
    done
    for f in "${lists[@]}"; do
        cp "$repo/$f" "$ovl/"
    done
}

usage() {
    cat >&2 <<EOF
usage: fw.sh image
       fw.sh unpack STOCK.upt
       fw.sh pack VARIANT
       fw.sh verify VARIANT
       fw.sh all
Work tree: \$FUNEOS_WORK (default work/ in the repo). Variants: $(variants | tr '\n' ' ')
EOF
    exit 2
}

player_files() {
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out} dst=$ovl/player
    local fonts=("$o/fonts/selawkl.ttf" "$o/fonts/selawk.ttf" "$o/fonts/selawkb.ttf" "$o/fonts/selawksl.ttf"
        "$o/fonts/OFL.txt")
    [[ -f $o/mips/funeos && -f $o/mips/funeos-fatck && -f $o/mips/funeos-syncfs && -f $o/mips/funeos-fwsig &&
        -f $o/mips/funeos-wdt && -f $o/seq &&
        -f ${fonts[0]} && -f ${fonts[1]} && -f ${fonts[2]} && -f ${fonts[3]} && -f ${fonts[4]} ]] || { echo "fw: no player build in $o, run player/build.sh mips" >&2; exit 1; }
    if [[ $(cat "$o/seq") != 0 ]]; then
        compgen -G "$repo/build/sign/fw-keys/*.pub" > /dev/null || { echo "fw: release version with no build/sign/fw-keys key" >&2; exit 1; }
        python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$o/mips/funeos" "$o/mips/funeos-fwsig" ||
            { echo "fw: release version with a test key in funeos or funeos-fwsig" >&2; exit 1; }
        [[ -f $o/con && $(cat "$o/con") == 1 ]] && { echo "fw: release version built with FUNEOS_CON=1" >&2; exit 1; }
        [[ -e $o/mips/funeos-con ]] && { echo "fw: release version with funeos-con in the player out" >&2; exit 1; }
    fi
    install -D -m 775 "$o/mips/funeos" "$dst/usr/bin/funeos"
    install -D -m 775 "$o/mips/funeos-fatck" "$dst/usr/bin/funeos-fatck"
    install -D -m 775 "$o/mips/funeos-syncfs" "$dst/usr/bin/funeos-syncfs"
    install -D -m 775 "$o/mips/funeos-fwsig" "$dst/usr/bin/funeos-fwsig"
    install -D -m 775 "$o/mips/funeos-wdt" "$dst/usr/bin/funeos-wdt"
    install -D -m 664 -t "$dst/usr/share/funeos/fonts" "${fonts[@]}"
    install -D -m 664 -t "$dst/usr/share/doc/funeos" "$repo/LICENSE" "$repo/THIRD_PARTY.md"
    mkdir -p "$dst/etc/funeos"
    "$repo/build/lib/vfatopts.sh" ap80 > "$dst/etc/funeos/vfat.opts"
    chmod 664 "$dst/etc/funeos/vfat.opts"
    install -m 664 "$o/seq" "$dst/etc/funeos/seq"
    md5sum < "$o/mips/funeos" | cut -c1-32 > "$dst/etc/funeos/build"
    chmod 664 "$dst/etc/funeos/build"
    local tag s
    tag=$(strings -n 8 "$o/mips/funeos" | sed -n 's/^FUNEOS_VERSION //p' | LC_ALL=C sort -u)
    s=$(cat "$o/seq")
    [[ $s != 0 ]] || s=$("$repo/build/sign/fwseq.sh" "${tag%%-*}")
    python3 "$repo/build/sign/fwstate.py" imgchanges --changes "$repo/build/release/changes.txt" --seq "$s" \
        --out "$dst/etc/funeos/changes" > /dev/null ||
        { echo "fw: no changes cut for $tag (seq $s) from build/release/changes.txt" >&2; exit 1; }
    chmod 664 "$dst/etc/funeos/changes"
    local bt=${FUNEOS_BT_OUT:-$repo/player/bt/out}
    [[ -f $bt/bin/bluetoothd && -f $bt/bin/bluealsad ]] ||
        { echo "fw: no Bluetooth build in $bt/bin, run player/bt/build.sh" >&2; exit 1; }
    FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
    install -D -m 775 -t "$dst/usr/libexec/funeos-bt" "$bt/bin/bluetoothd" "$bt/bin/bluealsad"
    local lic=("$o/licenses" "$o/audio/licenses" "$bt/licenses") d
    rm -rf "$dst/usr/share/doc/funeos/licenses"
    for d in "${lic[@]}"; do
        compgen -G "$d/*.txt" > /dev/null || { echo "fw: no license texts in $d" >&2; exit 1; }
        install -D -m 664 -t "$dst/usr/share/doc/funeos/licenses" "$d"/*.txt
    done
}

kmount=()
if [[ -n ${FUNEOS_AP80_KERNEL:-} ]]; then
    k=$(realpath "$FUNEOS_AP80_KERNEL")
    [[ -f $k/xImage && -f $k/report.txt ]] || { echo "fw: no xImage and report.txt in $k, run kernel/build.sh ap80" >&2; exit 1; }
    [[ $(md5sum < "$k/xImage" | cut -c1-32) == "$(sed -n 's/^xImage [0-9]* \([0-9a-f]*\)$/\1/p' "$k/report.txt")" ]] ||
        { echo "fw: $k/xImage is not the one in its report.txt" >&2; exit 1; }
    kmount=(-v "$k:/ap80-kernel:ro" -e FUNEOS_AP80_KERNEL=/ap80-kernel)
fi

run() {
    podman run --rm --network none -e SOURCE_DATE_EPOCH="$epoch" -v "$repo:/src:ro" -v "$work:/work" "${kmount[@]}" "$image" \
        bash /src/build/ap80/fw-in.sh "$@"
}

mkdir -p "$work/out"
case ${1:-} in
    image)
        podman build -q -t "$image" "$repo/build/lib/container" > /dev/null
        echo "fw: image $image"
        ;;
    unpack)
        [[ -f ${2:-} ]] || usage
        [[ $(realpath "$2") == "$(realpath -m "$work/stock.upt")" ]] || cp "$2" "$work/stock.upt"
        run unpack /work/stock.upt /work/stock
        ;;
    pack)
        [[ -n ${2:-} ]] || usage
        [[ $2 == stock ]] || stage "$2"
        [[ $2 != player ]] || player_files
        run pack /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    verify)
        [[ -n ${2:-} ]] || usage
        run verify /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    all)
        python3 "$repo/build/ap80/fbioctl.py" "$repo/kernel/patches/ap80-fb.patch" "$repo/player/board/ap80.h" || exit 1
        stage $(variants | grep -vx stock)
        player_files
        for v in $(variants); do
            run pack /work/stock "$v" "/work/out/funeos-$v.upt"
            run verify /work/stock "$v" "/work/out/funeos-$v.upt"
        done
        ;;
    *)
        usage
        ;;
esac
