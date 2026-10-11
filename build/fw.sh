#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
image=funeos-fw

variants() {
    echo stock
    find "$repo/overlay" -mindepth 1 -maxdepth 1 -type d -printf '%f\n' | LC_ALL=C sort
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
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out} dst=$repo/overlay/player
    local fonts=("$o/fonts/selawkl.ttf" "$o/fonts/selawk.ttf" "$o/fonts/selawkb.ttf")
    [[ -f $o/mips/funeos && -f ${fonts[0]} && -f ${fonts[1]} && -f ${fonts[2]} ]] \
        || { echo "fw: no player build in $o, run player/build.sh mips" >&2; exit 1; }
    install -D -m 775 "$o/mips/funeos" "$dst/usr/bin/funeos"
    install -D -m 664 -t "$dst/usr/share/funeos/fonts" "${fonts[@]}"
    local bt=${FUNEOS_BT_OUT:-$repo/player/bt/out}/bin
    [[ -f $bt/bluetoothd && -f $bt/bluealsad ]] || { echo "fw: no Bluetooth build in $bt, run player/bt/build.sh" >&2; exit 1; }
    install -D -m 775 -t "$dst/usr/libexec/funeos-bt" "$bt/bluetoothd" "$bt/bluealsad"
}

run() {
    podman run --rm -v "$repo:/src:ro" -v "$work:/work" "$image" bash /src/build/fw-in.sh "$@"
}

mkdir -p "$work/out"
case ${1:-} in
    image)
        podman build -q -t "$image" "$repo/build" > /dev/null
        echo "fw: image $image"
        ;;
    unpack)
        [[ -f ${2:-} ]] || usage
        [[ $(realpath "$2") == "$(realpath -m "$work/stock.upt")" ]] || cp "$2" "$work/stock.upt"
        run unpack /work/stock.upt /work/stock
        ;;
    pack)
        [[ -n ${2:-} ]] || usage
        [[ $2 != player ]] || player_files
        run pack /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    verify)
        [[ -n ${2:-} ]] || usage
        run verify /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    all)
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
