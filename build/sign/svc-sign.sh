#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
key=${FUNEOS_SIGN_KEY:-$HOME/keystores/funeos-svc/funeos-svc.pem}
die() {
    echo "svc-sign: $*" >&2
    exit 1
}
. "$repo/build/sign/signer.sh"
signer_paths signed-svc.txt
(($# >= 6)) || { echo "usage: svc-sign.sh TAG MIRROR_A MIRROR_B MANIFEST PAYLOAD OUT [ICON...]" >&2; exit 2; }
tag=$1 a=$(cd "$2" && pwd) b=$(cd "$3" && pwd) out=$6
appmode=0
if [[ ! $tag =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]]; then
    [[ $tag =~ ^[a-z0-9]{1,12}-[0-9]+\.[0-9]+\.[0-9]+$ ]] ||
        die "$tag is not an exact vX.Y.Z, vX.Y.Z.N or app-X.Y.Z tag"
    appmode=1
elif [[ $("$repo/build/sign/fwseq.sh" "$tag") == 0 ]]; then
    die "$tag gives no seq"
fi
mirrors
tree=$a
if ((appmode)); then
    tree=${FUNEOS_SIGN_TREE:-}
    [[ -n $tree && -d $tree ]] || die "an app tag needs FUNEOS_SIGN_TREE, the funeOS mirror at the pin's tag"
    tree=$(cd "$tree" && pwd)
    for m in "$a" "$b"; do
        [[ -f $m/funeos.pin && ! -L $m/funeos.pin ]] || die "no $m/funeos.pin, want a regular file"
    done
    cmp -s "$a/funeos.pin" "$b/funeos.pin" || die "the mirrors' funeos.pin differ"
    read -r ptag prev extra < "$a/funeos.pin" || true
    [[ $ptag =~ ^[A-Za-z0-9._-]+$ && $prev =~ ^[0-9a-f]{40}$ && -z ${extra:-} ]] || die "$a/funeos.pin is not a tag and a SHA"
    fgit=${FUNEOS_SIGN_FUNEOS_GIT:-$repo}
    frev=$(git -C "$fgit" rev-parse --verify -q "$ptag^{commit}") || die "no tag $ptag in $fgit (the pin of $a/funeos.pin)"
    [[ $frev == "$prev" ]] || die "the pin $ptag is $prev, the tag $ptag in $fgit is $frev"
    [[ $(field "$tree" version) == "$ptag" && $(field "$tree" rev) == "$prev" ]] ||
        die "$tree is not the funeOS mirror of the pin $ptag $prev (.funeos-release)"
fi
parts=("$4" "$5")
icons=()
for f in "${@:7}"; do
    parts+=("$f")
    icons+=("$a/$f")
done
for f in "${parts[@]}"; do
    [[ $f != /* && /$f/ != */../* ]] || die "$f is not a path inside the mirrors"
    [[ -f $a/$f && ! -L $a/$f && -f $b/$f && ! -L $b/$f ]] || die "no $f in both mirrors"
    [[ $(sha256sum < "$a/$f") == "$(sha256sum < "$b/$f")" ]] || die "the mirrors' $f differ"
done
man=$a/$4 pay=$a/$5
pkg=${FUNEOS_SVCPKG:-$tree/player/out/v1/host/funeos-svcpkg}
[[ -x $pkg ]] || die "no $pkg, run BOARD=v1 player/build.sh host"
[[ -r $key ]] || die "no key $key"
[[ ! -e $out ]] || die "$out exists, never overwrite a package"
[[ -d $(dirname "$out") ]] || die "no directory for $out"
if ((appmode)); then
    keytables "$fgit" "$frev" "$ptag" "$tree"
else
    keytables
fi
read -r kid point < <(python3 "$repo/build/sign/fwstate.py" pub --key "$key") || die "fwstate.py pub failed for $key"
[[ $kid =~ ^[0-9a-f]{16}$ ]] || die "no key id for $key"
[[ -f $tree/build/sign/svc-keys/$kid.pub && $(cat "$tree/build/sign/svc-keys/$kid.pub") == "$point" ]] ||
    die "the key $kid is not in $tree/build/sign/svc-keys"
key_row svc
ledger_open "5 6"
hdir=$(dirname "$out")/.svc-sign-held
held=$hdir/${out##*/}
(umask 077 && mkdir -p "$hdir") && chmod 700 "$hdir" || die "cannot make $hdir (700)"
w=$(mktemp -d "$(dirname "$out")/.svc-sign.XXXXXX")
trap 'rm -rf "${w:?}"' EXIT
read -r what id version bw boards < <("$pkg" body "$man" "$pay" "$kid" "$w/body" "${icons[@]}") || die "funeos-svcpkg body failed"
[[ $what == app && $id =~ ^[a-z0-9]{1,12}$ && $version =~ ^[0-9]+$ && $bw == boards && $boards =~ ^[0-9]+(,[0-9]+)*$ ]] ||
    die "no app line from funeos-svcpkg body"
boards=$(tr ',' '\n' <<< "$boards" | sort -n | paste -sd,)
[[ $appmode == 0 || ${tag%%-*} == "$id" ]] || die "the tag $tag is not of the app $id"
line=
[[ ! -f $ledger ]] || line=$(awk -v i="$id" -v v="$version" -v b="$boards" '$1 == i && $2 == v && (NF == 5 || $6 == b)' "$ledger" | tail -n 1)
if [[ -n $line ]]; then
    [[ -f $held && $(sha256sum < "$held" | cut -c1-64) == "$(awk '{print $4}' <<< "$line")" ]] ||
        die "$id $version on boards $boards is already signed in $ledger"
    "$pkg" check "$held" > "$w/check" || die "the held package $held does not check: $(tail -n 1 "$w/check")"
    mv -n "$held" "$out" && [[ ! -e $held ]] || die "$out not written from $held"
    echo "svc-sign: $out $id $version from $held, its line in $ledger and its backup host copy"
    exit 0
fi
over=
[[ ! -f $ledger ]] || over=$(awk -v i="$id" -v v="$version" -v b="$boards" 'BEGIN {n = split(b, w, ","); for (k = 1; k <= n; k++) s[w[k]] = 1}
    $1 == i && $2 == v {m = split($6, x, ","); for (k = 1; k <= m; k++) if (x[k] in s) {print $6; exit}}' "$ledger")
[[ -z $over ]] || die "$id $version on boards $boards shares a board with its signing for boards $over in $ledger"
[[ ! -f $ledger ]] || ledger_newest 3 5
[[ ! -e $held ]] || die "$held is left from a signing that $ledger does not hold; read it, then remove it"
python3 "$repo/build/sign/fwstate.py" raw --key "$key" --body "$w/body" --out "$w/sig"
"$pkg" write "$w/body" "$w/sig" "$man" "$pay" "$w/out" "${icons[@]}" || die "funeos-svcpkg write failed"
"$pkg" check "$w/out" > "$w/check" || die "the package does not check: $(tail -n 1 "$w/check")"
sha=$(sha256sum < "$w/out" | cut -c1-64)
rc=0
ledger_add "$id $version $kid $sha $kt $boards" || rc=$?
((rc != 1 && rc != 3)) || die "$(ledger_why "$rc")"
mv "$w/out" "$held"
((rc == 0)) || die "$(ledger_why "$rc"): $(ledger_again), it finishes from the package held in $held"
if ! mv -n "$held" "$out" || [[ -e $held ]]; then
    die "$out not written: it appeared while signing or the move failed; the package is held in $held, move $out away and run the same command again"
fi
echo "svc-sign: $out $id $version key $kid sha256 $sha"
