#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
key=${FUNEOS_SIGN_KEY:-$HOME/keystores/funeos-svc/funeos-svc.pem}
ledger=${FUNEOS_SIGN_LEDGER:-$(dirname "$key")/signed-svc.txt}
pkg=${FUNEOS_SVCPKG:-$repo/player/out/v1/host/funeos-svcpkg}
die() {
    echo "svc-sign: $*" >&2
    exit 1
}
(($# >= 3)) || { echo "usage: svc-sign.sh MANIFEST PAYLOAD OUT [ICON...]" >&2; exit 2; }
man=$1 pay=$2 out=$3
shift 3
[[ -x $pkg ]] || die "no $pkg, run BOARD=v1 player/build.sh host"
[[ -r $key ]] || die "no key $key"
[[ -f $man && -f $pay ]] || die "no manifest $man or payload $pay"
[[ ! -e $out ]] || die "$out exists, never overwrite a package"
[[ -d $(dirname "$out") ]] || die "no directory for $out"
read -r kid point < <(python3 "$repo/build/sign/fwstate.py" pub --key "$key") || die "fwstate.py pub failed for $key"
[[ $kid =~ ^[0-9a-f]{16}$ ]] || die "no key id for $key"
[[ -f $repo/build/sign/svc-keys/$kid.pub && $(cat "$repo/build/sign/svc-keys/$kid.pub") == "$point" ]] ||
    die "the key $kid is not in $repo/build/sign/svc-keys"
w=$(mktemp -d "$(dirname "$out")/.svc-sign.XXXXXX")
trap 'rm -rf "${w:?}"' EXIT
signed() { [[ -f $ledger ]] && awk -v i="$1" -v v="$2" '$1 == i && $2 == v {f = 1} END {exit !f}' "$ledger"; }
read -r tag id version < <("$pkg" body "$man" "$pay" "$kid" "$w/body" "$@") || die "funeos-svcpkg body failed"
[[ $tag == app && -n ${id:-} && -n ${version:-} ]] || die "no app line from funeos-svcpkg body"
! signed "$id" "$version" || die "$id $version is already signed in $ledger"
python3 "$repo/build/sign/fwstate.py" raw --key "$key" --body "$w/body" --out "$w/sig"
"$pkg" write "$w/body" "$w/sig" "$man" "$pay" "$w/out" "$@" || die "funeos-svcpkg write failed"
"$pkg" check "$w/out" > "$w/check" || die "the package does not check: $(tail -n 1 "$w/check")"
sha=$(sha256sum < "$w/out" | cut -c1-64)
exec 9>> "$ledger.lock"
flock 9
! signed "$id" "$version" || die "$id $version is already signed in $ledger"
if ! mv -n "$w/out" "$out" || [[ -e $w/out ]]; then
    die "$out not written: it appeared while signing or the move failed"
fi
echo "$id $version $kid $sha" >> "$ledger"
echo "svc-sign: $out $id $version key $kid sha256 $sha"
