#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
(cd "$here" && sha256sum --quiet --strict -c sign.pins) ||
    { echo "svc-sign: the signer is not the one pinned in build/sign/sign.pins" >&2; exit 1; }
. "$here/sigraw.sh"
test=0
[[ ${1:-} == --test ]] && { test=1; shift; }
[[ $# == 3 ]] || { echo "usage: svc-sign.sh [--test] MANIFEST BINARY OUT" >&2; exit 2; }
tool=${FUNEOS_SVCSIG:-$here/../../player/out/v1/host/funeos-svcsig}
check=$tool
((test)) && check=$tool-test
[[ -x $tool && -x $check ]] || { echo "svc-sign: no $check, run BOARD=v1 player/build.sh host" >&2; exit 1; }
w=$(mktemp -d "${TMPDIR:-/tmp}/svc-sign.XXXXXX")
trap 'rm -rf "${w:?}"' EXIT
pem=$(sig_pem "$test" funeos-svc-test-1 "$HOME/keystores/funeos-svc/funeos-svc.pem" "$w")
dir=$here/svc-keys
((test)) && dir=$dir/test
id=$(sig_key "$pem" "$dir")
"$tool" body "$1" "$2" "$id" > "$w/body"
echo "svc-sign: signing with key $id, statement sha256 $(sha256sum < "$w/body" | cut -c1-64), binary sha256 $(sha256sum < "$2" | cut -c1-64)"
sig_raw "$pem" funeos-svc-v1 "$w/body" "$w/sig"
"$tool" pack "$w/body" "$w/sig" "$1" "$2" "$w/out"
"$check" check "$w/out"
mv "$w/out" "$3"
