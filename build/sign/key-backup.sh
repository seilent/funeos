#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "key-backup: $*" >&2
    exit 1
}
[[ $# == 1 || $# == 2 ]] || { echo "usage: key-backup.sh NAME [KEYSTORE_DIR]" >&2; exit 2; }
name=$1
root=${2:-$HOME/keystores}
store=$root/$name
. "$repo/build/sign/signhost.sh"
host=${FUNEOS_KEY_HOST:-}
if [[ -z $host ]]; then
    backup_dest
    host=$dest
fi
proton=${FUNEOS_KEY_PROTON:-}
if [[ -z $proton ]]; then
    proton=$(sign_conf proton-dir '^/[A-Za-z0-9._/-]+$') && [[ $proton != *$'\n'* ]] ||
        die "want one proton-dir line in $signconf"
fi
pd=${FUNEOS_PROTON_DRIVE:-$HOME/.local/bin/proton-drive}
rows=${FUNEOS_KEY_REPO:-$repo}/build/sign/keys.txt
[[ $name =~ ^funeos-[a-z0-9-]+$ ]] || die "name $name is not a funeOS signing key"
row=$(awk -v n="$name" '$1 == n' "$rows" 2> /dev/null) || die "no $rows"
[[ -n $row && $row != *$'\n'* ]] || die "$name has no row in $rows"
read -r _ rid purpose role <<< "$row"
[[ $role == sign || $role == next ]] || die "$name is $role in $rows; a retired key keeps the copies it has"
hsh() { ssh -- "${host%%:*}" "$1"; }
if [[ $role == next ]]; then
    [[ $host == local:* ]] || nokey_host "$host" "every next key backup to a remote host is refused" \
        "the backup host $host is a signing host: a next key is never copied to a signing host"
    local_disk "$root" "the keystore"
    [[ $host != local:* ]] || local_disk "${host#local:}" "the backup host dir"
    sk=$(sign_pems lsh "$root") || die "cannot read $root"
    [[ -z $sk ]] || die "this host holds the sign key $sk: a next key is never tarred or checked on a signing host"
    if [[ $host == local:* ]]; then
        sk=$(sign_pems lsh "${host#local:}") || die "cannot read $host"
    else
        sk=$(sign_pems hsh "${host#*:}") || die "cannot read the backup host $host"
    fi
    [[ -z $sk ]] || die "the backup host $host holds the sign key $sk: a next key is never copied to a signing host"
fi
[[ -f $store/$name.pem ]] || die "no $store/$name.pem"
read -r kid point < <(python3 "$repo/build/sign/fwstate.py" pub --key "$store/$name.pem") || die "fwstate.py pub failed for $store/$name.pem"
[[ $kid == "$rid" ]] || die "$store/$name.pem is key $kid, its row in $rows names $rid"
case $purpose in
    firmware) pub=${rows%/*}/fw-keys/$kid.pub ;;
    svc) pub=${rows%/*}/svc-keys/$kid.pub ;;
    feed) pub=${rows%/*}/feed-keys/$kid.pub ;;
    *) die "$name is a $purpose key in $rows, with no key dir" ;;
esac
[[ -f $pub && ! -L $pub && $(< "$pub") == "$point" ]] || die "the point of $store/$name.pem is not $pub"
next=0
[[ $role == next ]] && next=1
umask 077
scratch= pcheck= staged=0
cleanup() {
    [[ -z $pcheck ]] || rm -rf "${pcheck:?}"
    ((staged)) || [[ -z $scratch ]] || rm -rf "${scratch:?}"
}
trap cleanup EXIT
if ((next)); then
    ! compgen -G "$root/.backup.*/$name-key-*.tar" > /dev/null || die "a staged $name tar waits for key-pull.sh on the laptop"
    left=$(find "$root" -name "$name-key-*.tar" 2> /dev/null)
    [[ -z $left ]] || die "a $name tar is already on this host: $left"
    scratch=$(mktemp -d "$root/.backup.XXXXXX")
    out=$scratch
else
    out=$root/backup
    mkdir -p "$out"
fi
chmod 700 "$out"
tarf=$out/$name-key-$(date +%F).tar
tar -C "$root" --sort=name -cf "$tarf.new" "$name"
chmod 600 "$tarf.new"
if [[ -e $tarf ]]; then
    cmp -s "$tarf" "$tarf.new" || { rm -f "$tarf.new"; die "$tarf exists with other bytes, never overwrite a backup"; }
    rm -f "$tarf.new"
else
    mv "$tarf.new" "$tarf"
fi
base=${tarf##*/}
sum=$(sha256sum < "$tarf" | cut -c1-64)
echo "key-backup: $tarf sha256 $sum"

copy() {
    local dst=$1 h d got
    if [[ $dst == local:* ]]; then
        d=${dst#local:}
        (umask 077; mkdir -p "$d")
        chmod 700 "$d"
        if [[ -e $d/$base ]]; then
            got=$(sha256sum < "$d/$base" | cut -c1-64)
        else
            cat "$tarf" > "$d/$base.part"
            mv "$d/$base.part" "$d/$base"
            got=$(sha256sum < "$d/$base" | cut -c1-64)
        fi
    else
        h=${dst%%:*} d=${dst#*:}
        ssh "$h" "umask 077; mkdir -p '$d' && chmod 700 '$d'" || die "$dst is not usable"
        if ! ssh "$h" "test -e '$d/$base'"; then
            ssh "$h" "umask 077; cat > '$d/$base.part' && mv '$d/$base.part' '$d/$base'" < "$tarf"
        fi
        got=$(ssh "$h" "sha256sum < '$d/$base'" | cut -c1-64)
    fi
    [[ $got == "$sum" ]] || die "$dst/$base sha256 $got, want $sum"
    echo "key-backup: $dst/$base sha256 equal"
}

copies=1
copy "$host"
copies=$((copies + 1))
if [[ $proton == none ]]; then
    echo "key-backup: Proton copy NOT made (FUNEOS_KEY_PROTON=none)"
else
    "$pd" fs info "$proton/$base" > /dev/null 2>&1 || "$pd" fs upload -f skip -d merge "$tarf" "$proton" > /dev/null
    pcheck=$(mktemp -d "$root/.pcheck.XXXXXX")
    chmod 700 "$pcheck"
    "$pd" fs download "$proton/$base" "$pcheck" > /dev/null
    got=$(sha256sum < "$pcheck/$base" | cut -c1-64)
    rm -rf "${pcheck:?}"
    pcheck=
    [[ $got == "$sum" ]] || die "Proton $proton/$base holds sha256 $got, want $sum, never overwrite a backup"
    echo "key-backup: Proton $proton/$base sha256 equal"
    copies=$((copies + 1))
fi
if ((next)); then
    ((copies == 3)) || die "$name: the backup host or Proton copy is missing, nothing staged, the private key stays in $store"
    printf 'sum %s\nhost %s\nproton %s\npd %s\nrow %s\n' "$sum" "$host" "$proton" "$pd" "$row" > "$scratch/staged.ok.part"
    mv "$scratch/staged.ok.part" "$scratch/staged.ok"
    staged=1
    echo "key-backup: $name staged as $tarf (sha256 $sum); on the laptop run"
    echo "key-backup:   build/sign/key-pull.sh $name <this host>"
    echo "key-backup: it copies the tar, checks it and removes the tar and $store from this host"
    exit 0
fi
echo "key-backup: $copies of 3 copies besides the key itself; custody needs all 3"
((copies == 3))
