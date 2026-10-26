#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "key-make: $*" >&2
    exit 1
}
[[ $# == 1 || $# == 2 ]] || { echo "usage: key-make.sh NAME [KEYSTORE_DIR]" >&2; exit 2; }
name=$1
case $name in
    funeos-firmware | funeos-firmware-next) table=fw-keys ;;
    funeos-svc | funeos-svc-next) table=svc-keys ;;
    funeos-svc-index | funeos-svc-index-next) table=svc-index-keys ;;
    *) die "name $name, want funeos-firmware, funeos-svc or funeos-svc-index, each also with -next" ;;
esac
store=${2:-$HOME/keystores}/$name
pubdir=${FUNEOS_KEY_REPO:-$repo}/build/sign/$table
[[ ! -e $store ]] || die "$store exists, never overwrite a key"
umask 077
mkdir -p "$store"
chmod 700 "$store"
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$store/$name.pem"
chmod 600 "$store/$name.pem"
read -r kid point < <(python3 "$repo/build/sign/fwstate.py" pub --key "$store/$name.pem")
[[ $kid =~ ^[0-9a-f]{16}$ ]] || die "no key id"
mkdir -p "$pubdir"
[[ ! -e $pubdir/$kid.pub ]] || die "$pubdir/$kid.pub exists"
umask 022
echo "$point" > "$pubdir/$kid.pub"
python3 "$repo/player/sig/keys.py" "${FUNEOS_KEY_REPO:-$repo}/build/sign" "$store/keys.inc.check" ||
    { rm -f "$pubdir/$kid.pub"; die "keys.py refuses the new table"; }
rm -f "$store/keys.inc.check"
check=$(python3 "$repo/build/sign/fwstate.py" pub --key "$store/$name.pem")
[[ $check == "$kid $(cat "$pubdir/$kid.pub")" ]] || die "the public point does not match the private key"
echo "key-make: $name id $kid, private $store/$name.pem sha256 $(sha256sum < "$store/$name.pem" | cut -c1-64), public $pubdir/$kid.pub"
