#!/usr/bin/env bash
set -euo pipefail

die() {
    echo "key-pull: $*" >&2
    exit 1
}
[[ $# == 2 || $# == 3 ]] || { echo "usage: key-pull.sh NAME HOST [REMOTE_KEYSTORE]" >&2; exit 2; }
name=$1 host=$2 rks=${3:-keystores}
dst=${FUNEOS_KEY_LOCAL:-$HOME/keystores/backup}
[[ $name =~ ^funeos-(firmware|svc|svc-index)-next$ ]] || die "name $name is not a funeOS next key"
[[ $rks =~ ^[A-Za-z0-9._/-]+$ ]] || die "keystore path $rks"
rsh() {
    if [[ $host == local ]]; then
        bash -c "$1"
    else
        ssh "$host" "$1"
    fi
}
tars=$(rsh "ls -d $rks/.backup.*/$name-key-*.tar 2> /dev/null" || true)
[[ -n $tars && $tars != *$'\n'* ]] || die "want one staged $name tar under $host:$rks, found: ${tars:-none}"
[[ $tars =~ ^[A-Za-z0-9._/-]+$ ]] || die "staged path $tars"
base=${tars##*/}
want=$(rsh "sha256sum < $tars" | cut -c1-64)
[[ $want =~ ^[0-9a-f]{64}$ ]] || die "no sha256 for $host:$tars"
okf=$(rsh "cat ${tars%/*}/staged.ok" 2> /dev/null) || die "no staged.ok beside $tars: that backup did not finish, run key-backup.sh again"
field() { sed -n "s/^$1 //p" <<< "$okf"; }
osum=$(field sum) ohost=$(field host) oprot=$(field proton) opd=$(field pd)
safe='^[A-Za-z0-9._/:@-]+$'
[[ $osum == "$want" ]] || die "staged.ok names sha256 $osum, the tar is $want"
[[ $ohost =~ $safe && $oprot =~ $safe && $opd =~ $safe && $oprot != none ]] || die "bad staged.ok: $okf"
if [[ $ohost == local:* ]]; then
    hsum=$(rsh "sha256sum < ${ohost#local:}/$base" | cut -c1-64)
else
    hsum=$(rsh "ssh ${ohost%%:*} 'sha256sum < ${ohost#*:}/$base'" | cut -c1-64)
fi
[[ $hsum == "$want" ]] || die "the backup host copy $ohost/$base reads sha256 ${hsum:-none}, want $want"
psum=$(rsh "p=\$(mktemp -d $rks/.pcheck.XXXXXX) && chmod 700 \$p && $opd fs download $oprot/$base \$p > /dev/null && sha256sum < \$p/$base; rm -rf \$p" | cut -c1-64)
[[ $psum == "$want" ]] || die "the Proton copy $oprot/$base reads sha256 ${psum:-none}, want $want"
echo "key-pull: the backup host and Proton copies read back sha256 $want"
umask 077
mkdir -p "$dst"
chmod 700 "$dst"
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
left=$(rsh "find $rks -name '*-next.pem' -o -name '*-next-key-*.tar' -o -name '.backup.*' -o -name '.pcheck.*' 2> /dev/null" || true)
[[ -z $left ]] || die "left on $host: $left"
echo "key-pull: $name is gone from $host, kept on the backup host, Proton and $dst"
