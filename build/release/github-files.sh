#!/usr/bin/env bash
set -euo pipefail
umask 022
export LC_ALL=C
shopt -s nullglob

repo=$(cd "$(dirname "$0")/../.." && pwd)
st=(python3 "$repo/build/sign/fwstate.py")
die() {
    echo "github-files: $*" >&2
    exit 1
}
[[ $# == 3 && $1 =~ ^v[0-9]+(\.[0-9]+){1,3}$ ]] || { echo "usage: github-files.sh VERSION PUB_DIR OUT_DIR" >&2; exit 2; }
version=$1
pub=$2
out=$3
[[ -d $pub ]] || die "no dir $pub"
mkdir -p "$out"
[[ -z $(ls -A "$out") ]] || die "$out is not empty"
tmp=$(mktemp -d "$out/.tmp.XXXXXX")
trap 'rm -rf "${tmp:?}"' EXIT
files=("$pub"/*.upt "$pub"/*.upg)
((${#files[@]})) || die "no image in $pub"
for f in "${files[@]}"; do
    name=${f##*/}
    board=${name%.*}
    [[ $board != a30-a40-a50 ]] || board=a345
    [[ -f $f.sig ]] || die "no $f.sig"
    if [[ $(tail -c 8 "$f" | tr -c 'A-Z0-9' '.') == FNFWEND1 ]]; then
        cp "$f" "$tmp/file"
    else
        "${st[@]}" embed --image "$f" --statement "$f.sig" --out "$tmp/file" > /dev/null
        "${st[@]}" strip --image "$tmp/file" --out "$tmp/body" > /dev/null
        cmp "$tmp/body" "$f" || die "$name without its signature is not $f"
    fi
    "${st[@]}" strip --image "$tmp/file" --out "$tmp/body" > /dev/null
    python3 "$repo/build/release/fwlist.py" s1 --image "$tmp/file" --out "$tmp/s1"
    line=$("${st[@]}" check --image "$tmp/body" --statement "$tmp/s1" --board "$board")
    [[ $line == *" version $version seq "* ]] || die "$name is not of $version: $line"
    mv "$tmp/file" "$out/$name"
    echo "$(sha256sum < "$out/$name" | cut -c1-64)  $name"
    rm -f "$tmp/body" "$tmp/s1"
done
echo "github-files: ${#files[@]} images of $version in $out, each with its signature inside"
