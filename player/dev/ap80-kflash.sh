#!/bin/sh

r=${FUNEOS_ROOT:-}
img=${1:-}
want=${2:-}
stock=6cf63b7a214012aca2b127adc066e899
max=4194304
dump=$r/data/funeos/dev/k310.dump
card=$r/mnt/sd_0
upt=$card/ap80.upt
state=$r/data/funeos/state.json
prefs=$r/data/funeos/settings.ini
stopped=0
was=0
t0=$(cut -d ' ' -f 1 "$r/proc/uptime" 2> /dev/null)

say() {
    echo "ap80-kflash: $*"
    echo "ap80-kflash: $*" 2> /dev/null >> "$r/dev/kmsg"
}

refuse() {
    say "refused: $*"
    [ "$stopped" = 1 ] || exit 1
    if running; then
        stopped=0
        say "refused: funeOS still stopping, $state not written: zero it before funeOS next starts"
        exit 1
    fi
    volume0 || { say "refused: funeOS left stopped"; exit 1; }
    stopped=0
    if [ "$was" = 1 ]; then
        say "restarting funeOS"
        "$r/usr/bin/funeos.sh" restart > /dev/null 2>&1 || say "refused: funeos.sh restart failed, funeOS left stopped"
    else
        say "refused: funeOS was found stopped and stays stopped"
    fi
    exit 1
}

poweron() {
    for pk in powerOnVolume powerOnScale; do
        pl=$(tr -d '\000' 2> /dev/null < "$prefs" | grep "$pk" | grep -v "^$pk=0\$" | sed -n 1p)
        [ -z "$pl" ] || { pw="settings.ini has the line '$pl', not $pk=0: the player would start at a fixed volume"; return 1; }
    done
}

one() {
    [ "$(echo $1 | wc -w)" = 1 ] && [ "$(grep -c "\"$2\"\$" "$mtd")" = 1 ]
}

mtd_row() {
    sed -n "s/^\(mtd[0-9]*\): $2 00020000 \"$1\"$/\1/p" "$mtd"
}

sum_head() {
    head -c "$2" "$1" | md5sum | cut -d ' ' -f 1
}

block18() {
    dd if="$1" bs=131072 skip=18 count=1 2> /dev/null | md5sum | cut -d ' ' -f 1
}

ndump() {
    "$r/usr/sbin/nanddump" -l 2048 -f /dev/null "$1" 2>&1
}

running() {
    for p in /proc/[0-9]*; do
        [ "${p#/proc/}" != $$ ] || continue
        set -- $(tr '\0' ' ' 2> /dev/null < "$p/cmdline")
        for a in "$@"; do
            case $a in
                "$r/usr/bin/funeos.sh" | "$r/usr/bin/funeos" | "$r/data/funeos/dev/funeos" | "$r/data/funeos/player/funeos") return 0 ;;
            esac
        done
    done
    return 1
}

s36() {
    for p in /proc/[0-9]*; do
        set -- $(tr '\0' ' ' 2> /dev/null < "$p/cmdline")
        [ "$2" = "$r/etc/init.d/S36_funeos_logo" ] && [ "$3" = write ] && return 0
    done
    return 1
}

iso_files() {
    dd if="$1" bs=2048 skip=16 count=1 2> /dev/null | od -An -v -tu1 | awk '
        {for (i = 1; i <= NF; i++) b[n++] = $i}
        END {
            if (b[1] != 67 || b[2] != 68 || b[3] != 48 || b[4] != 48 || b[5] != 49) exit 1
            o = 156
            print b[o+2] + b[o+3]*256 + b[o+4]*65536 + b[o+5]*16777216, b[o+10] + b[o+11]*256 + b[o+12]*65536 + b[o+13]*16777216
        }' > "$tmp/root" || return 1
    set -- $(cat "$tmp/root")
    dd if="$upt" bs=2048 skip="$1" count=$((($2 + 2047) / 2048)) 2> /dev/null | od -An -v -tu1 | awk '
        {for (i = 1; i <= NF; i++) b[n++] = $i}
        END {
            o = 0
            while (o < n) {
                l = b[o]
                if (l == 0) { o = (int(o / 2048) + 1) * 2048; continue }
                nl = b[o+32]
                if (nl > 1 && b[o+25] % 4 < 2) {
                    name = ""
                    for (j = 0; j < nl; j++) name = name sprintf("%c", b[o+33+j])
                    sub(/;1$/, "", name)
                    print toupper(name), b[o+2] + b[o+3]*256 + b[o+4]*65536 + b[o+5]*16777216, \
                        b[o+10] + b[o+11]*256 + b[o+12]*65536 + b[o+13]*16777216
                }
                o += l
            }
        }' > "$tmp/files"
}

iso_get() {
    set -- $(grep "^$1 " "$tmp/files")
    [ $# = 3 ] || return 1
    dd if="$upt" bs=2048 skip="$2" count=$((($3 + 2047) / 2048)) 2> /dev/null | head -c "$3"
}

update_md5() {
    sed -n "/name=$1\$/,/}/s/^[[:space:]]*md5=\([0-9a-f]*\)[[:space:]]*$/\1/p" "$tmp/update.txt"
}

card_check() {
    grep -q " $card " "$r/proc/mounts" || { say "card not mounted at $card"; return 1; }
    [ -f "$upt" ] || { say "no $upt"; return 1; }
    iso_files "$upt" || { say "$upt is not an ISO 9660 image"; return 1; }
    iso_get UPDATE.TXT > "$tmp/update.txt" || { say "no UPDATE.TXT in $upt"; return 1; }
    kmd5=$(update_md5 kernel)
    rmd5=$(update_md5 rootfs)
    [ "$kmd5" = $stock ] || { say "UPDATE.TXT kernel md5 '$kmd5' is not the 3.10 kernel"; return 1; }
    [ "$(iso_get UIMAGE.BIN | md5sum | cut -d ' ' -f 1)" = "$kmd5" ] || { say "UIMAGE.BIN md5 differs from UPDATE.TXT"; return 1; }
    [ -n "$rmd5" ] && [ "$(iso_get SYSTEM.UBI | md5sum | cut -d ' ' -f 1)" = "$rmd5" ] ||
        { say "SYSTEM.UBI md5 differs from UPDATE.TXT"; return 1; }
    ksize=$(grep '^UIMAGE.BIN ' "$tmp/files" | cut -d ' ' -f 3)
    return 0
}

protect() {
    [ -n "$wp" ] || return 0
    echo 1 > "$wp"
    [ "$(cat "$wp")" = protected ] || { say "$wp does not read protected"; wpbad=1; }
    wp=
}

unprotect() {
    echo 0 > "$wp"
}

decodes() {
    [ "$(sed -n '$=' "$1")" = 1 ] &&
        sed -n 1p "$1" | grep -q -E '^[{]"index":[0-9]+,"position":[0-9]+(,"rate":[0-9]+)?,"shuffle":(true|false),"repeat":"[a-z]+","status":"[a-z]+","queueRev":[0-9]+(,.*)?[}]$'
}

volume0() {
    if [ -f "$state" ] && decodes "$state"; then
        sed -i -e 's/"volume":[0-9]*/"volume":0/' -e 's/"headsetVolume":[0-9]*/"headsetVolume":0/' "$state"
        grep -q '"volume":' "$state" || sed -i 's/}$/,"volume":0}/' "$state"
        grep -q '"headsetVolume":' "$state" || sed -i 's/}$/,"headsetVolume":0}/' "$state"
    else
        echo '{"index":0,"position":0,"shuffle":false,"repeat":"off","status":"paused","queueRev":0,"volume":0,"headsetVolume":0}' > "$state"
    fi
    decodes "$state" && grep -q '"volume":0[,}]' "$state" && grep -q '"headsetVolume":0[,}]' "$state" && return 0
    say "$state does not read back as decodable with volume and headsetVolume 0"
    return 1
}

finish() {
    protect
    if [ "$stopped" = 1 ]; then
        if running; then
            say "failed: funeOS still stopping at the end, $state not written: zero it before funeOS next starts"
            vbad=1
        else
            volume0 || vbad=1
        fi
    fi
    sync
    rm -rf "${tmp:?}"
    if [ "$wpbad" = 1 ]; then
        say "failed: write protect did not come back"
        exit 1
    fi
    [ "$vbad" != 1 ] || exit 1
}

restore() {
    say "failed: $1, restoring the 3.10 kernel"
    [ -n "$wp" ] || wp=$wpf
    unprotect
    e=$("$r/usr/sbin/flash_erase" "$dev" 0 0 2>&1)
    rc=$?
    if [ $rc = 0 ] && ! echo "$e" | grep -qiE 'bad|error|fail'; then
        "$r/usr/sbin/nandwrite" -p "$dev" "$dump" > "$tmp/restore.out" 2>&1
    fi
    if [ "$(sum_head "$dev" "$ksize")" = "$kmd5" ]; then
        protect
        say "failed: $1; the 3.10 kernel is back in $n, reads $kmd5"
        exit 1
    fi
    say "failed: $1; restore of $n did not read back, recovery reset"
    protect
    sync
    e=$("$r/bin/mount" -o remount,ro "$card" 2>&1) ||
        { say "failed: $card not remounted read only, $e, no recovery reset"; exit 1; }
    o=$(grep " $card " "$r/proc/mounts" | tail -n 1 | cut -d ' ' -f 4)
    case ,$o, in
        *,ro,*) ;;
        *) say "failed: $card mounted '$o', not read only, no recovery reset"; exit 1 ;;
    esac
    echo recovery > "$r/proc/jz/reset/reset"
    say "failed: recovery reset not taken, $n not restored, $card read only, funeOS stopped, hold previous at power on for recovery"
    exit 1
}

[ -n "$img" ] && [ -n "$want" ] || refuse "usage: ap80-kflash.sh UIMAGE MD5"
[ -d "$r/tmp/funeos-devlock" ] || refuse "no device lock /tmp/funeos-devlock"
[ "$(cat "$r/sys/class/power_supply/usb/online" 2> /dev/null)" = 1 ] ||
    [ "$(cat "$r/sys/class/power_supply/ac/online" 2> /dev/null)" = 1 ] || refuse "no cable"
poweron || refuse "$pw"

tmp=$r/tmp/ap80-kflash.$$
mkdir -p "$tmp" || refuse "no $tmp"
wp=
wpbad=0
vbad=0
trap finish EXIT
trap 'exit 1' TERM INT HUP
trap : PIPE

! running || was=1
say "stopping funeOS"
stopped=1
"$r/usr/bin/funeos.sh" stop > /dev/null 2>&1
i=0
while running; do
    i=$((i + 1))
    [ $i -lt 60 ] || refuse "funeOS or its launcher still runs after 30 s"
    usleep 500000 2> /dev/null || sleep 1
done
poweron || { say "refused: $pw, found after the stop; funeOS left stopped"; exit 1; }
volume0 || refuse "no volume 0 in $state"
! s36 || refuse "S36_funeos_logo write still runs"

mtd=$tmp/mtd
cp "$r/proc/mtd" "$mtd"
n=$(mtd_row kernel 00600000)
one "$n" kernel || refuse "not exactly one kernel row in /proc/mtd"
dev=$r/dev/$n
u=$(mtd_row uboot 00080000)
v=$(mtd_row recovery 00700000)
l=$(mtd_row logo 00280000)
one "$u" uboot && one "$v" recovery && one "$l" logo || refuse "no single uboot, recovery and logo rows in /proc/mtd"

s=$(ndump "$dev")
bad=$(echo "$s" | sed -n 's/^Number of bad blocks: \([0-9]*\)$/\1/p')
[ -n "$bad" ] || refuse "no bad block count for $n"
[ "$bad" = 0 ] || refuse "$bad bad blocks in $n"

card_check || refuse "card check"

[ -f "$img" ] || refuse "no image $img"
len=$(wc -c < "$img")
[ "$len" -gt 64 ] && [ "$len" -le $max ] || refuse "image is $len bytes, want 65 to $max"
[ "$(md5sum < "$img" | cut -d ' ' -f 1)" = "$want" ] || refuse "image md5 is not $want"
[ "$(dd if="$img" bs=4 count=1 2> /dev/null | od -An -tx1 | tr -d ' \n')" = 27051956 ] || refuse "image has no uImage magic"

dd if="$dev" of="$dump" bs=131072 count=32 2> /dev/null
[ "$(wc -c < "$dump")" = $max ] || refuse "dump of $n is not 4 MiB"
[ "$(sum_head "$dump" "$ksize")" = "$kmd5" ] || refuse "$n does not hold the card's 3.10 kernel"
mu=$(md5sum < "$r/dev/$u" | cut -d ' ' -f 1)
mr=$(md5sum < "$r/dev/$v" | cut -d ' ' -f 1)
mac=$(sed -n 's/.* bt_mac=\([^ ]*\).*/\1/p' "$r/proc/cmdline")
[ -n "$mac" ] && [ "$(dd if="$r/dev/$l" bs=131072 skip=18 count=1 2> /dev/null | head -c 12)" = "$mac" ] ||
    refuse "block 18 of $l does not hold bt_mac"
ml=$(block18 "$r/dev/$l")
say "uboot $mu, recovery $mr, logo block 18 $ml, $n holds $kmd5"

set -- "$r"/sys/bus/platform/devices/jz-sfc*/sfc_write_protect
[ $# = 1 ] && [ -f "$1" ] || refuse "no single jz-sfc sfc_write_protect"
[ "$(cat "$1")" = protected ] || refuse "sfc_write_protect does not read protected"
wpf=$1

term=0
trap 'term=1' TERM INT
trap '' HUP
wp=$1
w0=$(cut -d ' ' -f 1 "$r/proc/uptime" 2> /dev/null)
say "writing $len bytes to $n"
unprotect
e=$("$r/usr/sbin/flash_erase" "$dev" 0 0 2>&1)
rc=$?
[ $term = 0 ] || restore "TERM during the erase"
[ $rc = 0 ] && ! echo "$e" | grep -qiE 'bad|error|fail' || restore "erase of $n"
"$r/usr/sbin/nandwrite" -p "$dev" "$img" > "$tmp/write.out" 2>&1
rc=$?
[ $term = 0 ] || restore "TERM during the write"
[ $rc = 0 ] && ! grep -qiE 'bad|error|fail' "$tmp/write.out" || restore "write of $n"
[ "$(sum_head "$dev" "$len")" = "$want" ] || restore "readback of $n"
protect
[ $term = 0 ] || restore "TERM after the write"
[ "$(md5sum < "$r/dev/$u" | cut -d ' ' -f 1)" = "$mu" ] || restore "uboot changed"
[ "$(md5sum < "$r/dev/$v" | cut -d ' ' -f 1)" = "$mr" ] || restore "recovery changed"
[ "$(block18 "$r/dev/$l")" = "$ml" ] || restore "logo block 18 changed"
w1=$(cut -d ' ' -f 1 "$r/proc/uptime" 2> /dev/null)
trap 'exit 1' TERM INT HUP
[ "$wpbad" = 0 ] || exit 1
volume0 || { say "failed: $n holds $want, but $state does not read back volume 0, funeOS left stopped"; exit 1; }
say "ok: $n holds $want ($len bytes), write window $w0 to $w1 s, started at $t0 s; reboot to boot it"
exit 0
