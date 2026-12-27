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

journal() {
    local l
    [ -f "$r/usr/libexec/funeos-datafw" ] || return 0
    { sh "$r/usr/libexec/funeos-datafw" journal mark || echo "journal exit $?"; } < /dev/null 2>&1 | while IFS= read -r l; do
        say "$l"
    done
}
