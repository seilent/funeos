lsh() { bash -c "$1"; }
sign_pems() {
    local n names
    names=$(awk '$4 == "sign" {print $1}' "$rows" | tr '\n' ' ') || die "no $rows"
    for n in $names; do
        [[ $n =~ ^funeos-[a-z0-9-]+$ ]] || die "name $n in $rows"
    done
    [[ $2 =~ ^[A-Za-z0-9._/-]+$ ]] || die "keystore path $2"
    "$1" "for n in $names; do for k in '$2'/\$n/\$n.pem '$2'/../\$n/\$n.pem \"\$HOME/keystores/\$n/\$n.pem\"; do [ ! -e \"\$k\" ] || echo \"\$k\"; done; done" < /dev/null
}
local_disk() {
    local d fs
    d=$(realpath -m "$1")
    [[ $d/ != /mnt/backup-disk/* ]] || die "$2 $1 is on the signing host's disk: a next key is never put there"
    while [[ -n $d && ! -e $d ]]; do
        d=${d%/*}
    done
    fs=$(stat -f -c %T "${d:-/}") || die "cannot read the file system of $1"
    case $fs in
        cifs | smb2 | nfs | fuse*) die "$2 $1 is on a $fs mount: a next key is never put on another host's disk" ;;
    esac
}
