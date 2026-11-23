signconf=$HOME/.config/funeos/sign.conf
conf_ok() {
    local f m
    [[ $HOME == /* ]] || die "HOME $HOME is not an absolute path: $signconf is not read"
    [[ ! -L $signconf ]] || die "$signconf is a symlink"
    [[ -f $signconf ]] || die "no $signconf"
    for f in "$signconf" "${signconf%/*}"; do
        [[ -O $f ]] || die "$f is not owned by this user"
        m=$(stat -L -c %a "$f") || die "cannot read the mode of $f"
        (((8#$m & 8#022) == 0)) || die "$f is group or world writable"
    done
}
sign_conf() {
    local v x me=${0##*/}
    conf_ok
    v=$(awk -v k="$1" -v me="${me%.sh}" -v f="$signconf" '
        function bad(why) {printf "%s: %s line %d %s\n", me, f, NR, why > "/dev/stderr"; exit 3}
        /\r/ {bad("holds a CR")}
        /^[ \t]*(#|$)/ {next}
        $1 !~ /^(nokey-host|nokey-dir|backup-host|backup-dir|proton-dir)$/ {bad("is no known key: " $1)}
        $1 == k {if (NF != 2) bad("is not one key and one value"); print $2}' "$signconf") || return 1
    [[ -n $v ]] || return 1
    while IFS= read -r x; do
        [[ $x =~ $2 ]] || return 1
    done <<< "$v"
    printf '%s\n' "$v"
}
backup_dest() {
    local h d
    h=$(sign_conf backup-host '^[A-Za-z0-9][A-Za-z0-9._@-]*$') && [[ $h != *$'\n'* && $h != local ]] ||
        die "want one backup-host line in $signconf"
    d=$(sign_conf backup-dir '^/[A-Za-z0-9._/-]+$') && [[ $d != *$'\n'* ]] || die "want one backup-dir line in $signconf"
    dest=$h:$d
}
ssh_name() { ssh -G -- "$1" < /dev/null 2> /dev/null | awk '$1 == "hostname" {print $2; exit}'; }
nokey_host() {
    local h=${1#ssh://} a nokey r ra
    h=${h##*@}
    h=${h%%[:/]*}
    [[ $h =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] || die "$1: want [ssh://][user@]host[:port]"
    nokey=$(sign_conf nokey-host '^[A-Za-z0-9][A-Za-z0-9._-]*$') || die "no nokey-host line in $signconf: $2"
    r=$(ssh_name "$h") && [[ -n $r ]] || die "$1: ssh -G names no hostname for $h"
    for a in $nokey; do
        ra=$(ssh_name "$a") && [[ -n $ra ]] || die "nokey-host $a of $signconf: ssh -G names no hostname"
        [[ ${h,,} != "${a,,}" && ${r,,} != "${ra,,}" ]] || die "$3"
    done
}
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
    local d fs x dirs
    dirs=$(sign_conf nokey-dir '^/[A-Za-z0-9._/-]*$') || die "no nokey-dir line in $signconf: every put is refused"
    d=$(realpath -m "$1")
    for x in $dirs; do
        x=$(realpath -m "$x")
        [[ $d/ != "${x%/}"/* ]] || die "$2 $1 is under $x, a signing host's disk: a next key is never put there"
    done
    while [[ -n $d && ! -e $d ]]; do
        d=${d%/*}
    done
    fs=$(stat -f -c %T "${d:-/}") || die "cannot read the file system of $1"
    case $fs in
        cifs | smb2 | nfs | fuse*) die "$2 $1 is on a $fs mount: a next key is never put on another host's disk" ;;
    esac
}
