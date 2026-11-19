#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "key-make: $*" >&2
    exit 1
}
[[ $# == 1 || $# == 2 ]] || { echo "usage: key-make.sh NAME [KEYSTORE_DIR]" >&2; exit 2; }
name=$1
[[ $name =~ ^funeos-(firmware|svc)-([1-9][0-9]*)$ ]] ||
    die "name $name, want funeos-firmware-<generation> or funeos-svc-<generation>"
purpose=${BASH_REMATCH[1]} gen=${BASH_REMATCH[2]}
table=fw-keys
[[ $purpose == firmware ]] || table=svc-keys
store=${2:-$HOME/keystores}/$name
pubdir=${FUNEOS_KEY_REPO:-$repo}/build/sign/$table
rows=${FUNEOS_KEY_REPO:-$repo}/build/sign/keys.txt
[[ ! -e $store ]] || die "$store exists, never overwrite a key"
[[ -f $rows && ! -L $rows ]] || die "no $rows"
. "$repo/build/sign/signhost.sh"
sk=$(sign_pems lsh "${store%/*}") || die "cannot read ${store%/*}"
[[ -z $sk ]] || die "this host holds the sign key $sk: a next key is never made on a signing host"
! awk -v n="$name" '$1 == n {f = 1} END {exit !f}' "$rows" || die "$name has a row in $rows, a name is never reused"
next=$(($(awk -v p="$purpose" '$3 == p' "$rows" | wc -l) + 1))
((gen == next)) || die "name $name, the next $purpose key is funeos-$purpose-$next"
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
was=$(cat "$rows")
echo "$point" > "$pubdir/$kid.pub"
echo "$name $kid $purpose next" >> "$rows"
undo() {
    rm -f "$pubdir/$kid.pub"
    printf '%s\n' "$was" > "$rows"
}
python3 "$repo/player/sig/keys.py" "${FUNEOS_KEY_REPO:-$repo}/build/sign" "$store/keys.inc.check" ||
    { undo; die "keys.py refuses the new table"; }
rm -f "$store/keys.inc.check"
check=$(python3 "$repo/build/sign/fwstate.py" pub --key "$store/$name.pem")
[[ $check == "$kid $(cat "$pubdir/$kid.pub")" ]] || { undo; die "the public point does not match the private key"; }
echo "key-make: $name id $kid, private $store/$name.pem sha256 $(sha256sum < "$store/$name.pem" | cut -c1-64), public $pubdir/$kid.pub, row $purpose next in $rows"
