#!/bin/sh

umask 077
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH
self=$(dirname "$0")
case $self in
    /*) ;;
    *) self=$(cd "$self" 2>/dev/null && pwd) ;;
esac
mw=$self/mtd0w
unit=$self/unit.txt
rec5e=$self/5e.txt
rundir=$self
marker=funeos-mtd0-writer

d=/data/funeos
holdf=$d/dev/holdreboot
bootrec=/tmp/funeos/funeos-boot
[ -e "$bootrec" ] || [ "$(find /tmp/funeos-boot -maxdepth 0 -type f -user 0 2> /dev/null)" != /tmp/funeos-boot ] ||
    bootrec=/tmp/funeos-boot
cmdline=/proc/cmdline
cmdparts=/sys/module/ingenic_sfc_nand/parameters/cmdline_parts
boardf=/etc/funeos/board
launcher=/usr/bin/funeos.sh
pstore=/tmp/funeos/funeos-pstore-state
[ -e "$pstore" ] || [ "$(find /tmp/funeos-pstore-state -maxdepth 0 -type f -user 0 2> /dev/null)" != \
    /tmp/funeos-pstore-state ] || pstore=/tmp/funeos-pstore-state
bootidf=/proc/sys/kernel/random/boot_id
gcfg=/sys/kernel/config/usb_gadget
mtdsys=/sys/class/mtd

say() {
    echo "mtd0.sh ($marker): $*"
    echo "mtd0.sh: $*" 2> /dev/null >> /dev/kmsg
}

refuse() {
    say "refused: $*"
    if [ "$verb" = retry ] && [ "${torn:-0}" = 1 ]; then
        say "the status 3 of this boot_id stays: still 3, a hold"
        exit 3
    fi
    exit 1
}

urec() {
    [ "$(grep -c "^$1 " "$unit")" = 1 ] && sed -n "s/^$1 //p" "$unit"
}

rr() {
    [ "$(grep -c "^$1 " "$rec5e")" = 1 ] && sed -n "s/^$1 //p" "$rec5e"
}

hold_ok() {
    holdwhy=
    if [ ! -e "$holdf" ] && [ ! -L "$holdf" ]; then
        holdwhy="no dev/holdreboot"
        return 1
    fi
    if [ "$(find "$d" "$d/dev" -maxdepth 0 -type d -user "$(id -u)" ! -perm /022 2> /dev/null)" != "$d
$d/dev" ]; then
        holdwhy="$d or $d/dev not a dir of uid $(id -u) without group or other write"
        return 1
    fi
    if [ ! -f "$holdf" ] || [ -L "$holdf" ] ||
        [ "$(find "$holdf" -maxdepth 0 -type f -user "$(id -u)" 2> /dev/null)" != "$holdf" ]; then
        holdwhy="not a regular file owned by uid $(id -u)"
        return 1
    fi
    holdid=
    holdboot=
    read -r holdid 2> /dev/null < "$holdf"
    read -r holdboot 2> /dev/null < "$bootidf"
    [ -n "$holdboot" ] || { holdwhy="boot id unread"; return 1; }
    [ "$holdid" = "$holdboot" ] || { holdwhy="first line not this boot's id"; return 1; }
    return 0
}

kernel_table() {
    for md in "$mtdsys"/mtd[0-9]*; do
        nm=$(cat "$md/name" 2> /dev/null)
        case $nm in
            uboot | kernel | rootfs | kernel2 | rootfs2 | ota | userdata) ;;
            *) continue ;;
        esac
        off=$(cat "$md/offset" 2> /dev/null)
        sz=$(cat "$md/size" 2> /dev/null)
        fl=$(cat "$md/flags" 2> /dev/null)
        printf 'part %s 0x%x 0x%x 0x%x\n' "$nm" "$off" "$sz" "${fl:-0}"
    done
}

tablefp() {
    fp=
    set -f
    for e in $(while read -r tk tn to tz _; do
        [ "$tk" = part ] || continue
        printf '%d\t%s:0x%x:0x%x\n' "$((to))" "$tn" "$((to))" "$((tz))"
    done < "$unit" | sort -n | cut -f2-); do
        fp=${fp:+$fp;}$e
    done
    set +f
    printf '%s' "$fp" | sha256sum | cut -c1-16
}

verb=${1:-}
case $verb in
    check) was=${2:-} ;;
    write) img=${2:-} md5=${3:-} was=${4:-} ;;
    repair | retry) img=${2:-} md5=${3:-} was= ;;
    *) echo "usage: mtd0.sh check <was> | write <image> <md5> <was> | repair|retry <image> <md5>" >&2; exit 2 ;;
esac

bid=$(head -1 "$bootidf" 2> /dev/null)
sf=$(cat "$rundir/mtd0w.status" 2> /dev/null)
st=$(printf '%s\n' "$sf" | sed -n 's/^status //p')
sb=$(printf '%s\n' "$sf" | sed -n 's/^boot_id //p')
torn=0
[ -n "$bid" ] && [ "$st" = 3 ] && [ "$sb" = "$bid" ] && torn=1
[ -n "$rundir" ] && [ "$(find "$rundir" -maxdepth 0 -type d -user 0 -perm 700 2> /dev/null)" = "$rundir" ] ||
    refuse "run dir '$rundir' of $0 is not a 700 dir of uid 0"
[ -x "$mw" ] || refuse "no mtd0w at $mw"
[ -f "$unit" ] || refuse "no unit record at $unit"

u_board=$(urec board)
u_serial=$(urec serial)
u_socid=$(urec socid)
u_nandid=$(urec nandid)
u_frozen=$(urec frozen)

[ -d /tmp/funeos-devlock ] || refuse "no device lock /tmp/funeos-devlock"

[ "$u_board" = r1 ] || [ "$u_board" = v1 ] || refuse "unit record board '$u_board' is not r1 or v1"
[ "$(cat "$boardf" 2> /dev/null)" = "$u_board" ] || refuse "/etc/funeos/board is not $u_board"
grep -q holdreboot "$launcher" 2> /dev/null || refuse "running launcher $launcher has no holdreboot hold"

ser=
nser=0
for s in "$gcfg"/*/strings/0x409/serialnumber; do
    [ -f "$s" ] || continue
    nser=$((nser + 1))
    ser=$(cat "$s" 2> /dev/null)
done
[ "$nser" = 1 ] || refuse "not exactly one usb gadget ($nser)"
[ "$ser" = "$u_serial" ] || refuse "gadget serial '$ser' is not the record serial $u_serial"

socid=$(awk '$2 == "socid" { v = $3 } END { print v }' "$bootrec" 2> /dev/null)
[ "$socid" = "$u_socid" ] || refuse "last $bootrec socid '$socid' is not $u_socid"

nc=$(awk '$2 == "nandid" { n++ } END { print n + 0 }' "$bootrec" 2> /dev/null)
nv=$(awk '$2 == "nandid" { v = $3 " " $4 } END { print v }' "$bootrec" 2> /dev/null)
[ "$nc" = 1 ] || refuse "not exactly one $bootrec nandid row ($nc)"
[ "$nv" = "$u_nandid" ] || refuse "$bootrec nandid '$nv' is not $u_nandid"
awk '$2 == "mtdpart" && ($3 == "short" || $3 == "unread") { bad = 1 } END { exit bad + 0 }' "$bootrec" 2> /dev/null ||
    refuse "a $bootrec mtdpart short or unread row"

[ "$(cat "$mtdsys/mtd0/name" 2> /dev/null)" = uboot ] || refuse "mtd0 is not uboot"
[ "$(cat "$mtdsys/mtd0/size" 2> /dev/null)" = 524288 ] || refuse "mtd0 size is not 0x80000"
[ "$(cat "$mtdsys/mtd0/erasesize" 2> /dev/null)" = 131072 ] || refuse "mtd0 erasesize is not 131072"
[ "$(cat "$mtdsys/mtd0/writesize" 2> /dev/null)" = 2048 ] || refuse "mtd0 writesize is not 2048"

me=$$
for p in /proc/[0-9]*; do
    pid=${p#/proc/}
    [ "$pid" != "$me" ] || continue
    set -f
    for a in $(tr '\0' ' ' 2> /dev/null < "$p/cmdline"); do
        case $a in
            */flash_erase | flash_erase | */nandwrite | nandwrite | */bootmode.sh | bootmode.sh)
                refuse "$a is running (pid $pid)" ;;
            */ota_bin/*) refuse "the stock updater $a is running (pid $pid)" ;;
        esac
    done
    set +f
    case $(readlink "$p/cwd" 2> /dev/null) in
        /etc/ota_bin | /etc/ota_bin/*) refuse "the stock updater runs in /etc/ota_bin (pid $pid)" ;;
    esac
    for fd in "$p"/fd/*; do
        case $(readlink "$fd" 2> /dev/null) in
            /dev/mtd0 | /dev/mtdblock0) refuse "mtd0 open by pid $pid" ;;
        esac
    done
done

if [ "$verb" = check ]; then
    [ -n "$was" ] || refuse "check needs <was>"
    exec "$mw" "$rundir" check "" "" "$was"
fi

[ -n "$img" ] && [ -n "$md5" ] || refuse "need <image> and <md5>"
[ -f "$img" ] || refuse "no image $img"
isz=$(wc -c < "$img" 2> /dev/null)
[ "$isz" = 22872 ] || refuse "image is $isz bytes, not 0x5958"
[ "$(md5sum < "$img" | cut -d ' ' -f 1)" = "$md5" ] || refuse "image md5 is not $md5"
! grep -q -a funeos.spl=repair "$img" || refuse "image carries funeos.spl=repair"

hold_ok || refuse "dev/holdreboot does not pass: $holdwhy"
for rf in "$d/dreboot" "$d/taintreboot"; do
    [ -f "$rf" ] || continue
    rfb=$(awk 'NR == 1 { print $2 }' "$rf" 2> /dev/null)
    rfh=$(awk 'NR == 1 { print $3 }' "$rf" 2> /dev/null)
    [ "$rfb" = "$bid" ] || continue
    [ "$rfh" = held ] || refuse "$rf names this boot with no held field"
done
m5=$(dd if=/dev/mtd5 bs=256 count=1 2> /dev/null | od -An -v -tx1 | tr -d ' \n')
m5exp=$(printf 'ota:kernel%246s' '' | od -An -v -tx1 | tr -d ' \n')
[ "$m5" = "$m5exp" ] || refuse "mtd5 boot select is not ota:kernel to 256 bytes"

online=0
for ps in /sys/class/power_supply/usb/online /sys/class/power_supply/ac/online; do
    [ -f "$ps" ] && [ "$(cat "$ps" 2> /dev/null)" = 1 ] && online=1
done
[ "$online" = 1 ] || refuse "no cable"
cap=$(cat /sys/class/power_supply/battery/capacity 2> /dev/null)
case $cap in
    '' | *[!0-9]*) refuse "battery capacity unread" ;;
esac
[ "$cap" -ge 50 ] || refuse "battery capacity $cap under 50"
if [ "$u_board" = v1 ]; then
    grep -q -x "wdt started" "$pstore" 2> /dev/null || refuse "V1 petter state is not 'wdt started'"
    wp=$(cat /tmp/funeos/funeos-wdt.pid 2> /dev/null)
    case $wp in
        '' | *[!0-9]*) refuse "V1 petter pid file /tmp/funeos/funeos-wdt.pid unread" ;;
    esac
    [ "$(cat "/proc/$wp/comm" 2> /dev/null)" = funeos-wdt ] || refuse "V1 petter pid $wp is not a live funeos-wdt"
fi

case $u_frozen in
    '') refuse "unit record frozen row missing, empty or repeated (frozen none before the freeze)" ;;
    none) ;;
    *)
        fok=0
        set -f
        for m in $u_frozen; do
            case $m in
                *[!0-9a-f]*) refuse "frozen token '$m' is not 32 lowercase hex" ;;
            esac
            [ "${#m}" = 32 ] || refuse "frozen token '$m' is not 32 lowercase hex"
            [ "$m" = "$md5" ] && fok=1
        done
        set +f
        [ "$fok" = 1 ] || refuse "frozen: $md5 is not a block 0 the unit ran"
        ;;
esac

rec_raw=$(sed -n 's/^raw /part /p' "$unit")
rec_part=$(grep '^part ' "$unit")
[ -n "$rec_raw" ] || refuse "unit record has no raw table lines"
[ -n "$rec_part" ] || refuse "unit record has no part table lines"
it=$("$mw" "$rundir" table "$img") || refuse "cannot parse the image table"
[ "$it" = "$rec_raw" ] || refuse "image table does not equal the unit record raw table"
kt=$(kernel_table)
[ "$kt" = "$rec_part" ] || refuse "kernel registered table does not equal the unit record part table"
if [ "$verb" = write ]; then
    [ "$torn" = 0 ] || refuse "a status 3 of this boot_id: only retry may follow it"
    [ -n "$was" ] || refuse "write needs <was>"
    [ -f "$cmdparts" ] || refuse "no cmdline_parts (kernel without the patch)"
    ! grep -q funeos.spl=repair "$cmdline" || refuse "funeos.spl=repair in /proc/cmdline"
    ft=$("$mw" "$rundir" table /dev/mtd0) || refuse "cannot parse the flash table"
    [ "$ft" = "$rec_raw" ] || refuse "block 0 table does not equal the unit record raw table"
elif [ "$verb" = repair ]; then
    [ "$(cat "$cmdparts" 2> /dev/null)" = 1 ] || refuse "cmdline_parts is not 1"
    grep -q funeos.spl=repair "$cmdline" || refuse "no funeos.spl=repair in /proc/cmdline"
else
    si=$(printf '%s\n' "$sf" | sed -n 's/^image //p')
    [ "$torn" = 1 ] || refuse "retry needs a status 3 from this boot_id"
    [ "$si" = "$md5" ] || refuse "retry image $md5 is not the failed status image '$si'"
    [ ! -e "$rundir/mtd0.sh.retried.$bid" ] && [ ! -e "$rundir/mtd0w.retried.$bid" ] ||
        refuse "retry already done this boot"
fi

[ -f "$rec5e" ] || refuse "no 5e record at $rec5e"
[ "$(rr serial)" = "$u_serial" ] || refuse "5e record serial is not $u_serial"
xlen=$(rr ximage_len)
xmd5=$(rr ximage_md5)
m1sz=$(cat "$mtdsys/mtd1/size" 2> /dev/null)
case $xlen in
    '' | *[!0-9]*) refuse "5e record ximage_len unread" ;;
esac
case $m1sz in
    '' | *[!0-9]*) refuse "mtd1 size unread" ;;
esac
[ "$xlen" -gt 0 ] && [ "$xlen" -le "$m1sz" ] ||
    refuse "5e record ximage_len $xlen is not in 1 to the mtd1 size $m1sz"
[ "$(dd if=/dev/mtd1 bs=65536 2> /dev/null | head -c "$xlen" | md5sum | cut -d ' ' -f 1)" = "$xmd5" ] ||
    refuse "mtd1 xImage md5 does not match the 5e record"
fp=$(tablefp)
[ -n "$fp" ] && [ "$fp" = "$(rr repair_tablefp)" ] ||
    refuse "5e record repair_tablefp is not the unit record table's $fp"
kf=/usr/data/mnt/sd_0/$u_board.upt.k
[ -f "$kf" ] && [ ! -L "$kf" ] || refuse "no card record $kf"
kl=$(cat "$kf" 2> /dev/null)
[ -n "$kl" ] && [ "$kl" = "$(rr upt_k)" ] || refuse "card $u_board.upt.k is not the 5e record upt_k"

nonce=$(cat /proc/sys/kernel/random/uuid 2> /dev/null)
[ -n "$nonce" ] || refuse "no nonce from /proc/sys/kernel/random/uuid"
if [ "$verb" = retry ]; then
    (set -C; : > "$rundir/mtd0.sh.retried.$bid") 2> /dev/null || refuse "retry already done this boot"
fi
"$mw" "$rundir" "$verb" "$img" "$md5" "$was" "$unit" "$nonce" < /dev/null > /dev/null 2>&1 &
i=0
while :; do
    src=mtd0w.status
    cur=$(cat "$rundir/$src" 2> /dev/null)
    [ "$(printf '%s\n' "$cur" | sed -n 's/^nonce //p')" = "$nonce" ] && break
    src=mtd0w.refused
    cur=$(cat "$rundir/$src" 2> /dev/null)
    [ "$(printf '%s\n' "$cur" | sed -n 's/^nonce //p')" = "$nonce" ] && break
    i=$((i + 1))
    [ "$i" -lt 600 ] || { say "mtd0w wrote no status with nonce $nonce in 600 s: a hold"; exit 4; }
    sleep 1
done
out=$(printf '%s\n' "$cur" | sed -n 's/^status //p')
b0=$(printf '%s\n' "$cur" | sed -n 's/^block0 //p')
note=$(printf '%s\n' "$cur" | sed -n 's/^note //p')
say "mtd0w $verb status $out, block0 $b0, $note ($src)"
[ "$src" = mtd0w.status ] || [ "$out" != 3 ] || say "the status 3 of this boot_id stays: still 3, a hold"
case $out in
    '' | *[!0-9]*) say "mtd0w status unread: a hold"; exit 4 ;;
esac
exit "$out"
