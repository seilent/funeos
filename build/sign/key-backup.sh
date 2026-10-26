#!/usr/bin/env bash
set -euo pipefail

die() {
    echo "key-backup: $*" >&2
    exit 1
}
[[ $# == 1 || $# == 2 ]] || { echo "usage: key-backup.sh NAME [KEYSTORE_DIR]" >&2; exit 2; }
name=$1
root=${2:-$HOME/keystores}
store=$root/$name
host=${FUNEOS_KEY_HOST:-keys-backup:/srv/keys-backup}
proton=${FUNEOS_KEY_PROTON:-/my-files/Keys/Signing}
pd=${FUNEOS_PROTON_DRIVE:-$HOME/.local/bin/proton-drive}
[[ $name =~ ^funeos-(firmware|svc|svc-index)(-next)?$ ]] || die "name $name is not a funeOS signing key"
[[ -f $store/$name.pem ]] || die "no $store/$name.pem"
next=0
[[ $name == *-next ]] && next=1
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
    printf 'sum %s\nhost %s\nproton %s\npd %s\n' "$sum" "$host" "$proton" "$pd" > "$scratch/staged.ok.part"
    mv "$scratch/staged.ok.part" "$scratch/staged.ok"
    staged=1
    echo "key-backup: $name staged as $tarf (sha256 $sum); on the laptop run"
    echo "key-backup:   build/sign/key-pull.sh $name <this host>"
    echo "key-backup: it copies the tar, checks it and removes the tar and $store from this host"
    exit 0
fi
echo "key-backup: $copies of 3 copies besides the key itself; custody needs all 3"
((copies == 3))
