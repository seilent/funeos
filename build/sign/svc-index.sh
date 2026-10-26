#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
(cd "$here" && sha256sum --quiet --strict -c sign.pins) ||
    { echo "svc-index: the signer is not the one pinned in build/sign/sign.pins" >&2; exit 1; }
. "$here/sigraw.sh"
test=0
[[ ${1:-} == --test ]] && { test=1; shift; }
[[ $# == 3 ]] || { echo "usage: svc-index.sh [--test] JSON URL OUT" >&2; exit 2; }
tool=${FUNEOS_SVCSIG:-$here/../../player/out/v1/host/funeos-svcsig}
check=$tool
((test)) && check=$tool-test
[[ -x $tool && -x $check ]] || { echo "svc-index: no $check, run BOARD=v1 player/build.sh host" >&2; exit 1; }
w=$(mktemp -d "${TMPDIR:-/tmp}/svc-index.XXXXXX")
trap 'rm -rf "${w:?}"' EXIT
pem=$(sig_pem "$test" funeos-svc-index-test-1 "$HOME/keystores/funeos-svc-index/funeos-svc-index.pem" "$w")
dir=$here/svc-index-keys
((test)) && dir=$dir/test
id=$(sig_key "$pem" "$dir")
"$tool" index-body "$1" "$id" "$2" > "$w/body"
echo "svc-index: signing with key $id, statement sha256 $(sha256sum < "$w/body" | cut -c1-64), json sha256 $(sha256sum < "$1" | cut -c1-64)"
sig_raw "$pem" funeos-svc-index-v1 "$w/body" "$w/sig"
"$tool" index-pack "$w/body" "$w/sig" "$w/out"
"$check" index-check "$1" "$w/out" "$2"
mv "$w/out" "$3"
