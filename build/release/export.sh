#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
exclude=$repo/build/release/export.exclude

usage() {
    cat >&2 <<EOF2
usage: export.sh TAG DEST
       export.sh --check DEST
TAG is exported with git archive, minus the paths in build/release/export.exclude, into DEST (new or empty).
--check fails on a reference to an excluded path, then runs player/build.sh all in DEST
(FUNEOS_BT_OUT and FUNEOS_FALLBACK_DIR are passed through; without FUNEOS_BT_OUT it runs player/bt/build.sh first).
EOF2
    exit 2
}

paths() { grep -v '^[[:space:]]*$' "$exclude"; }

refs() {
    local dest=$1 p hits=0
    for p in $(paths); do
        if [[ -e $dest/$p ]]; then
            echo "export: $p is in the tree" >&2
            hits=1
        fi
        if grep -rnI --exclude-dir=out -e "$p/" "$dest" | grep -v '://' >&2; then
            hits=1
        fi
    done
    return $hits
}

export_tag() {
    local tag=$1 dest=$2 args=(--anchored)
    git -C "$repo" rev-parse --verify -q "$tag^{commit}" > /dev/null || { echo "export: no commit $tag" >&2; exit 1; }
    if [[ -e $dest ]] && [[ -n $(ls -A "$dest") ]]; then
        echo "export: $dest is not empty" >&2
        exit 1
    fi
    mkdir -p "$dest"
    while read -r p; do
        args+=("--exclude=./$p")
    done < <(paths)
    git -C "$repo" archive --prefix=./ "$tag" | tar -x -C "$dest" "${args[@]}"
    refs "$dest" || { echo "export: excluded paths still referenced" >&2; exit 1; }
    echo "export: $tag in $dest"
}

check() {
    local dest
    dest=$(cd "$1" && pwd)
    refs "$dest" || { echo "export: excluded paths still referenced" >&2; exit 1; }
    if [[ -z ${FUNEOS_BT_OUT:-} ]]; then
        "$dest/player/bt/build.sh"
    fi
    "$dest/player/build.sh" all
    echo "export: $dest builds"
}

[[ $# -eq 2 ]] || usage
if [[ $1 == --check ]]; then
    check "$2"
else
    export_tag "$1" "$2"
fi
