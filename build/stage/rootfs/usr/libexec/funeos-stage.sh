if [ -f "$r/usr/libexec/funeos-bounded.sh" ]; then
    . "$r/usr/libexec/funeos-bounded.sh"
fi

e2d=$r/tmp/funeos
e2cap=3600
e2only=
lit=

say() {
    echo "$tag: $*" 2> /dev/null >> "$r/dev/kmsg"
}

emmc() {
    local d n=
    for d in "$r"/sys/block/mmcblk*; do
        case ${d##*/} in
            *boot* | *rpmb*) continue ;;
        esac
        [ "$(cat "$d/device/type" 2> /dev/null)" = MMC ] || continue
        [ -z "$n" ] || return 1
        n=${d##*/}
    done
    [ -n "$n" ] && echo "$n"
}

parts() {
    local u
    for u in "$r"/sys/class/block/"$1"p*/uevent; do
        [ -f "$u" ] && grep -qx "PARTNAME=$2" "$u" && sed -n 's/^DEVNAME=//p' "$u"
    done
}

ext4() {
    [ "$(dd if="$1" bs=1 skip=1080 count=2 2> /dev/null | od -An -tx1 | tr -d ' \n')" = 53ef ]
}

le32() {
    set -- $(dd if="$1" bs=1 skip="$2" count=4 2> /dev/null | od -An -tx1)
    [ $# = 4 ] && echo $((0x$4$3$2$1))
}

ours() {
    local k
    [ "$(dd if="$1" bs=8 count=1 2> /dev/null)" = 'ANDROID!' ] && k=$(le32 "$1" 8) || return 1
    k=$((2048 + (k + 2047) / 2048 * 2048))
    case $(dd if="$1" bs=1 skip=$k count=24 2> /dev/null | od -An -tx1 | tr -d ' \n') in
        1f8b0808????????????66756e656f732d6d656e752d3100) return 0 ;;
    esac
    return 1
}

blank() {
    [ "$(dd if="$1" bs=65536 count=16 2> /dev/null | wc -c)" = 1048576 ] &&
        [ -z "$(dd if="$1" bs=65536 count=16 2> /dev/null | tr -d '\0' | head -c 1)" ]
}

fsck_feed() {
    return 0
}

fsck_limit() {
    say "e2fsck /dev/$1 still running after 120 s, killed"
    kill -9 "$2"
}

fsck() {
    local f i=0 rc a b st x
    "$r/sbin/e2fsck" -p "$r/dev/$1" < /dev/null > /dev/null 2>&1 &
    f=$!
    while kill -0 $f 2> /dev/null && [ $i -lt $((${2:?} / 2)) ]; do
        fsck_feed $i
        sleep 2
        i=$((i + 1))
    done
    if kill -0 $f 2> /dev/null; then
        fsck_limit "$1" $f
        i=0
        while read -r a b st x 2> /dev/null < "$r/proc/$f/stat" && [ "$st" != Z ]; do
            if [ $i -ge 50 ]; then
                say "e2fsck /dev/$1 still in state $st 10 s after its limit, not waited for"
                return 1
            fi
            sleep 0.2
            i=$((i + 1))
        done
    fi
    wait $f
    rc=$?
    [ $rc -lt 4 ] && return 0
    say "e2fsck /dev/$1 exit $rc"
    return 1
}

e2_show() {
    [ -z "$lit" ] || echo "${lit#* }" 2> /dev/null > "$r/sys/class/${lit% *}/brightness"
    bounded_run 5 say /dev/null : "$r/usr/bin/funeos-fbmsg" "$r/usr/share/funeos/fonts/selawk.ttf" "$1" \
        "keep the player on"
}

e2_work() {
    local a b c d e f g h i j k l m p= io= u= s= x
    while read -r a b x c d e f g h i j; do
        [ "$a:$b" != "$e2no" ] || io="$c $e $g $i"
    done < /proc/diskstats
    read -r p 2> /dev/null < "$e2d/e2.pid"
    read -r a b c d e f g h i j k l m u s x 2> /dev/null < "/proc/${p:-0}/stat"
    e2now="$io, $u $s"
    [ -n "$u" ]
}

e2_stop() {
    local p=
    e2cut=$1
    sent=$i
    still=0
    read -r p 2> /dev/null < "$e2d/e2.pid"
    say "e2fsck $2, $1 sent"
    [ -z "$p" ] || kill "-$1" "$p"
}

e2_look() {
    if e2_work && [ "$e2now" = "$was" ]; then
        still=$((still + 1))
    else
        still=0
        was=$e2now
    fi
    case $e2cut in
        KILL)
            [ $((i - sent)) -ge 50 ] || return 0
            say "e2fsck still there 10 s after its kill, not waited for"
            return 1
            ;;
        TERM)
            if [ $still -ge 12 ]; then
                e2_stop KILL "at a standstill for 120 s after its TERM"
            elif [ $((i - sent)) -ge 3000 ]; then
                e2_stop KILL "still running 600 s after its TERM"
            fi
            ;;
        *)
            if [ $still -ge 12 ]; then
                e2_stop TERM "at a standstill for 120 s"
            elif [ $i -ge $((e2cap * 5)) ]; then
                e2_stop TERM "still running after $e2cap s"
            fi
            ;;
    esac
    return 0
}

e2() {
    local at=$1 line=$2 i=0 sent=0 still=0 was= p x
    shift 2
    e2cut=
    e2no=$(ls -lL "$dev" | sed 's/^[^ ]*  *[^ ]*  *[^ ]*  *[^ ]*  *\([0-9]*\), *\([0-9]*\) .*/\1:\2/')
    rm -f "$e2d/e2.rc" "$e2d/e2.pid"
    {
        "$r/sbin/e2fsck" "$@" "$dev" < /dev/null 2>&1 &
        echo $! > "$e2d/e2.pid"
        wait $!
        echo $? > "$e2d/e2.rc"
    } | tail -n 40 > "$e2d/e2.log" &
    p=$!
    while kill -0 $p 2> /dev/null; do
        [ $((i % 10)) != 0 ] || fsck_feed $i
        if [ $((i % 50)) = 0 ] && ! e2_look; then
            e2rc=255
            return
        fi
        [ $i != "$at" ] || e2_show "$line"
        sleep 0.2
        i=$((i + 1))
    done
    wait $p
    x=
    read -r x 2> /dev/null < "$e2d/e2.rc"
    e2rc=${x:-255}
    [ "$e2rc" -ge 8 ] || e2cut=
    [ "$e2rc" = 0 ] || say "e2fsck $* exit $e2rc after $((i / 5)) s: $(tail -n 3 "$e2d/e2.log" | tr '\n' ' ')"
}

data_mount() {
    fsck_feed mount
    bounded_run 30 say /dev/null : "$r/bin/mount" -t ext4 -o rw,noatime,nodev,nosuid "$dev" "$1"
}

e2_mend() {
    local b
    e2done=
    e2why="check failed"
    e2 20 "checking storage" -p
    [ "$e2rc" = 0 ] || e2done=1
    if [ "$e2rc" -lt 4 ]; then
        data_mount "$1" && return 0
        e2why="mount failed"
        if kill -0 "$bounded_pid" 2> /dev/null; then
            say "the mount of $2 still runs after 30 s, no repair beside it"
            return 1
        fi
    fi
    [ -z "$e2only" ] || return 1
    if [ -z "$e2cut" ]; then
        say "$2 $e2why, a full repair next"
        e2done=1
        for b in "" "-b 32768 -B 4096"; do
            e2 0 "repairing storage" -fy $b
            [ -z "$e2cut" ] && [ "$e2rc" -lt 16 ] && [ $((e2rc & 8)) != 0 ] || break
        done
    fi
    if [ -n "$e2cut" ] || [ "$e2rc" -ge 16 ] || ! data_mount "$1"; then
        say "$2 not mounted after the repair, e2fsck exit $e2rc"
        return 1
    fi
    [ "$e2rc" -lt 4 ] && say "$2 repaired" || say "$2 mounts, errors left"
    return 0
}

mark_again() {
    local d=$1 m=$2 k=$1/.funeos-data x f=
    shift 2
    [ -n "$m" ] && [ ! -L "$k" ] && [ ! -s "$k" ] || return 1
    [ -n "$e2done" ] || [ -n "$(ls -A "$d/lost+found" 2> /dev/null)" ] || return 1
    for x in "$@"; do
        [ ! -d "$d/$x" ] || [ -L "$d/$x" ] || f=$x
    done
    [ -n "$f" ] || return 1
    fsck_feed mark
    if (umask 022 && echo "$m" > "$k.tmp") && bounded_run 30 say /dev/null : "$r/bin/sync" && mv -f "$k.tmp" "$k" &&
        bounded_run 30 say /dev/null : "$r/bin/sync"; then
        say "no mark after a repair but $f, .funeos-data written again"
        return 0
    fi
    rm -f "$k.tmp"
    say "no mark after a repair but $f, .funeos-data not written"
    return 1
}

journal() {
    local l
    [ -f "$r/usr/libexec/funeos-datafw" ] || return 0
    { sh "$r/usr/libexec/funeos-datafw" journal mark || echo "journal exit $?"; } < /dev/null 2>&1 | while IFS= read -r l; do
        say "$l"
    done
}
