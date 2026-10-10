#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
work=${FUNEOS_WORK:-$HOME/funeos-work}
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
Work tree: \$FUNEOS_WORK (default ~/funeos-work). Variants: $(variants | tr '\n' ' ')
EOF
    exit 2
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
        run pack /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    verify)
        [[ -n ${2:-} ]] || usage
        run verify /work/stock "$2" "/work/out/funeos-$2.upt"
        ;;
    all)
        for v in $(variants); do
            run pack /work/stock "$v" "/work/out/funeos-$v.upt"
            run verify /work/stock "$v" "/work/out/funeos-$v.upt"
        done
        ;;
    *)
        usage
        ;;
esac
