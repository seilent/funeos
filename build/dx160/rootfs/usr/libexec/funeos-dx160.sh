. "$r/usr/libexec/funeos-stage.sh"

lit="backlight/backlight 50"

menu_there() {
    set -- $(parts "$(emmc)" recovery)
    [ $# = 1 ] && ours "$r/dev/$1"
}

miss_word() {
    if menu_there; then
        echo recovery
    else
        echo loader
    fi
}

system_open() {
    local m=$1 d n v u s
    why=
    sys=
    if ! d=$(emmc); then
        why="no single eMMC"
        return 1
    fi
    set -- $(parts "$d" backup)
    if [ $# != 1 ]; then
        why="$# backup partitions on $d"
        return 1
    fi
    sys=$r/dev/$1
    say "system $1"
    if ! ext4 "$sys"; then
        why="$sys is not ext4"
        return 1
    fi
    if ! n=$(le32 "$sys" 1028) || ! v=$(le32 "$sys" 1048); then
        why="$sys superblock unread"
        return 1
    fi
    u=$(dd if="$sys" bs=1 skip=1128 count=16 2> /dev/null | od -An -tx1 | tr -d ' \n')
    s=$(dd if="$sys" bs=$((1024 << v)) skip="$n" count=1 2> /dev/null | head -n 1)
    set -- $s
    if [ "${1:-}" != funeos-system ] || [ "$(echo "${2:-}" | tr -d -)" != "$u" ] || [ "${3:-}" != "$n" ]; then
        why="$sys has no stamp for its ext4 of $n blocks"
    elif ! "$r/usr/bin/funeos-early" setro "$sys"; then
        why="$sys not set read only"
    elif ! mount -t ext4 -o ro,noload "$sys" "$m"; then
        why="$sys not mounted"
    elif [ "$(cat "$m/etc/funeos/board" 2> /dev/null)" != dx160 ]; then
        why="$sys holds no dx160 system"
    elif [ ! -x "$m/sbin/init" ]; then
        why="$sys has no /sbin/init"
    fi
    [ -z "$why" ]
}

data_mark() {
    mark=
    why=
    unread=
    if ! ext4 "$r/dev/$1"; then
        why="/dev/$1 is not ext4"
        return 1
    fi
    if "$r/usr/bin/funeos-early" setro "$r/dev/$1"; then
        if bounded_run 30 say /dev/null : "$r/bin/mount" -t ext4 -o ro,noload "$r/dev/$1" "$2"; then
            read -r mark 2> /dev/null < "$2/.funeos-data"
            data_seen
            "$r/bin/umount" "$2" || why="/dev/$1 not unmounted after the mark read"
        else
            why="/dev/$1 not mounted read only"
            kill -0 "$bounded_pid" 2> /dev/null || unread=1
        fi
    else
        why="/dev/$1 not set read only"
    fi
    if ! "$r/usr/bin/funeos-early" setrw "$r/dev/$1"; then
        why=${why:-"/dev/$1 not set read write"}
        unread=
    fi
    [ -z "$why" ]
}

data_marked() {
    mark=
    read -r mark 2> /dev/null < "$1/.funeos-data"
    [ "$mark" = dx160 ] || mark_again "$1" dx160 funeos funeos.old funeos.new
}

data_open() {
    why=
    dev=$r/dev/$1
    if [ "$mark" != dx160 ] && { [ -n "$mark" ] || [ -z "$3" ]; }; then
        why="/dev/$1 data mark ${mark:-not found}"
    elif ! e2_mend "$2" "/dev/$1"; then
        why="/dev/$1 $e2why"
    elif ! data_marked "$2"; then
        why="/dev/$1 data mark ${mark:-not found}"
        "$r/bin/umount" "$2" || say "$2 not unmounted"
    fi
    [ -z "$why" ]
}
