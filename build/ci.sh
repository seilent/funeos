#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
image=funeos-ci:$(sha256sum < "$here/ci/Containerfile" | cut -c1-12)
die() { echo "ci.sh: $*" >&2; exit 1; }

engine=${FUNEOS_CI_ENGINE:-}
if [[ -z $engine ]]; then
    engine=docker
    command -v podman > /dev/null && engine=podman
fi
has_image() { "$engine" image inspect "$image" > /dev/null 2>&1; }

case ${1:-} in
    "") die "usage: ci.sh image | tag | save FILE | load FILE | COMMAND..." ;;
    tag) echo "$image"; exit 0 ;;
    image)
        has_image || "$engine" build -t "$image" -f "$here/ci/Containerfile" "$here/ci"
        exit 0
        ;;
    save) "$engine" save -o "${2:?}" "$image"; exit 0 ;;
    load) "$engine" load -i "${2:?}"; exit 0 ;;
esac
has_image || die "no image $image, run ci.sh image"

cpus=$(nproc)
((cpus > 8)) && cpus=8
mem=$(($(awk '/^MemTotal:/ { print int($2 / 1024) }' /proc/meminfo) - 1024))
((mem > 14336)) && mem=14336
mkdir -p "$cache"
if [[ $engine == podman ]]; then
    user=(--userns=keep-id)
else
    etc=${TMPDIR:-/tmp}/funeos-ci-etc-$(id -u)
    mkdir -p "$etc"
    { "$engine" run --rm "$image" cat /etc/passwd; echo "ci:x:$(id -u):$(id -g)::/tmp/home:/bin/bash"; } > "$etc/passwd"
    { "$engine" run --rm "$image" cat /etc/group; echo "ci:x:$(id -g):"; } > "$etc/group"
    user=(--user "$(id -u):$(id -g)" -v "$etc/passwd:/etc/passwd:ro" -v "$etc/group:/etc/group:ro")
fi
envs=(-e OMP_NUM_THREADS="$cpus" -e HOME=/tmp/home -e FUNEOS_CACHE="$cache")
for v in BOARD FUNEOS_VERSION FUNEOS_FALLBACK_DIR FUNEOS_TEST_SUITE FUNEOS_TEST_SUITE_SECS FUNEOS_PLAYER_OUT \
    FUNEOS_BT_OUT; do
    [[ -n ${!v:-} ]] && envs+=(-e "$v=${!v}")
done
exec "$engine" run --rm --init --security-opt seccomp=unconfined --security-opt apparmor=unconfined \
    --cpus="$cpus" --memory="${mem}m" "${user[@]}" "${envs[@]}" --tmpfs /tmp/home:exec,mode=1777 \
    -v "$repo:$repo" -v "$cache:$cache" -w "$repo" "$image" "$@"
