#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "key-pull: $*" >&2
    exit 1
}
[[ $# == 2 || $# == 3 ]] || { echo "usage: key-pull.sh NAME HOST [REMOTE_KEYSTORE]" >&2; exit 2; }
name=$1 host=$2 rks=${3:-keystores}
dst=${FUNEOS_KEY_LOCAL:-$HOME/keystores/backup}
rows=${FUNEOS_KEY_REPO:-$repo}/build/sign/keys.txt
lpd=${FUNEOS_PROTON_DRIVE:-$HOME/.local/bin/proton-drive}
. "$repo/build/sign/signhost.sh"
nokey_host "$host" "every pull is refused" "$host is a signing host: a next key is never staged, pulled or checked there"
[[ -x $lpd ]] || die "no proton-drive at $lpd: the Proton check of a next key runs on this host, never on the signing host"
local_disk "$dst" "the local backup dir"
[[ $name =~ ^funeos-[a-z0-9-]+$ ]] || die "name $name is not a funeOS next key"
row=$(awk -v n="$name" '$1 == n' "$rows" 2> /dev/null) || die "no $rows"
[[ -n $row && $row != *$'\n'* && ${row##* } == next ]] || die "name $name is not a funeOS next key in $rows: ${row:-no row}"
pat=
for n in $(awk '$4 == "next" || ($4 == "retired" && $1 ~ /-next$/) {print $1}' "$rows"); do
    [[ $n =~ ^funeos-[a-z0-9-]+$ ]] || die "name $n in $rows"
    pat+="-name '$n.pem' -o -name '$n-key-*.tar' -o "
done
[[ $rks =~ ^[A-Za-z0-9._/-]+$ ]] || die "keystore path $rks"
rsh() {
    if [[ $host == local ]]; then
        bash -c "$1"
    else
        ssh "$host" "$1"
    fi
}
sk=$(sign_pems lsh "$dst") || die "cannot read $dst"
[[ -z $sk ]] || die "the local backup dir $dst sits beside the sign key $sk: a next key is never pulled onto a signing host"
sk=$(sign_pems rsh "$rks") || die "cannot read the keystore on $host"
[[ -z $sk ]] || die "$host holds the sign key $sk: a next key is never staged, pulled or checked on a signing host"
tars=$(rsh "ls -d $rks/.backup.*/$name-key-*.tar 2> /dev/null" || true)
[[ -n $tars && $tars != *$'\n'* ]] || die "want one staged $name tar under $host:$rks, found: ${tars:-none}"
[[ $tars =~ ^[A-Za-z0-9._/-]+$ ]] || die "staged path $tars"
base=${tars##*/}
want=$(rsh "sha256sum < $tars" | cut -c1-64)
[[ $want =~ ^[0-9a-f]{64}$ ]] || die "no sha256 for $host:$tars"
okf=$(rsh "cat ${tars%/*}/staged.ok" 2> /dev/null) || die "no staged.ok beside $tars: that backup did not finish, run key-backup.sh again"
field() { sed -n "s/^$1 //p" <<< "$okf"; }
osum=$(field sum) ohost=$(field host) oprot=$(field proton) orow=$(field row)
safe='^[A-Za-z0-9._/:@-]+$'
[[ $osum == "$want" ]] || die "staged.ok names sha256 $osum, the tar is $want"
[[ $orow == "$row" ]] || die "the host staged $name as ${orow:-no row}, $rows has $row"
[[ $ohost =~ $safe && $oprot =~ $safe && $oprot != none ]] || die "bad staged.ok: $okf"
[[ $ohost == local:* ]] || nokey_host "$ohost" "every pull is refused" \
    "the backup host $ohost is a signing host: a next key is never copied to a signing host"
ohsh() {
    if [[ $ohost == local:* ]]; then
        rsh "$1"
    else
        rsh "ssh -- ${ohost%%:*} $(printf '%q' "$1")"
    fi
}
sk=$(sign_pems ohsh "${ohost#*:}") || die "cannot read the backup host $ohost"
[[ -z $sk ]] || die "the backup host $ohost holds the sign key $sk: a next key is never copied to a signing host"
if [[ $ohost == local:* ]]; then
    hsum=$(rsh "sha256sum < ${ohost#local:}/$base" | cut -c1-64)
else
    hsum=$(rsh "ssh ${ohost%%:*} 'sha256sum < ${ohost#*:}/$base'" | cut -c1-64)
fi
[[ $hsum == "$want" ]] || die "the backup host copy $ohost/$base reads sha256 ${hsum:-none}, want $want"
umask 077
mkdir -p "$dst"
chmod 700 "$dst"
pc=
trap '[[ -z $pc ]] || rm -rf "${pc:?}"' EXIT
pc=$(mktemp -d "$dst/.pcheck.XXXXXX")
psum=$("$lpd" fs download "$oprot/$base" "$pc" > /dev/null && sha256sum < "$pc/$base" | cut -c1-64) || psum=
rm -rf "${pc:?}"
pc=
[[ $psum == "$want" ]] || die "the Proton copy $oprot/$base reads sha256 ${psum:-none} here, want $want"
echo "key-pull: the backup host and Proton copies read back sha256 $want"
[[ ! -e $dst/$base ]] || die "$dst/$base exists, never overwrite a backup"
if [[ $host == local ]]; then
    cp "$tars" "$dst/$base.part"
else
    scp -q "$host:$tars" "$dst/$base.part"
fi
got=$(sha256sum < "$dst/$base.part" | cut -c1-64)
[[ $got == "$want" ]] || { rm -f "$dst/$base.part"; die "copy sha256 $got, want $want"; }
mv "$dst/$base.part" "$dst/$base"
chmod 600 "$dst/$base"
echo "key-pull: $dst/$base sha256 $got"
rsh "test \"\$(sha256sum < $tars | cut -c1-64)\" = $want && rm -f $tars ${tars%/*}/staged.ok $rks/$name/$name.pem && rmdir $rks/$name ${tars%/*}" ||
    die "$host did not remove the staged tar and $rks/$name"
left=$(rsh "find $rks $pat-name '.backup.*' -o -name '.pcheck.*' 2> /dev/null" || true)
[[ -z $left ]] || die "left on $host: $left"
echo "key-pull: $name is gone from $host, kept on the backup host, Proton and $dst"
