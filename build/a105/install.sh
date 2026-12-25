#!/usr/bin/env bash
set -euo pipefail
umask 022

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
images=${FUNEOS_A105_IMAGES:-$work/out/a105}
bimg=$images/slot-b/boot_b.img
upt=${FUNEOS_A105_UPT:-$(dirname "$images")/a105.upt}
stock_table=${FUNEOS_A105_STOCK_TABLE:-$repo/build/a105/stock.txt}
backup=${FUNEOS_A105_BACKUP:-$work/nw-a105/backup}
fb_bin=${FUNEOS_FASTBOOT:-fastboot}
adb_bin=${FUNEOS_ADB:-adb}
wait_s=${FUNEOS_A105_WAIT:-180}
card_s=${FUNEOS_A105_CARD_WAIT:-270}
gl_s=${FUNEOS_A105_GL_SETTLE:-3}
card_run="/tmp/funeos/funeos.fatck /tmp/funeos/funeos.fatfix /tmp/funeos/funeos.mkfs /tmp/funeos/funeos.sdrel"
card_dev='for b in /sys/block/mmcblk*; do case $(readlink $b) in */30b50000.mmc/*) echo dev; break ;; esac; done'
card_ready="grep -q ' /mnt/sd_0 [^ ]* rw,' /proc/mounts && ! ls $card_run 2> /dev/null | grep -q . && echo card"
card_state="grep -q ' /mnt/sd_0 [^ ]* rw,' /proc/mounts && echo rw; grep -q ' /mnt/sd_0 [^ ]* ro,' /proc/mounts && echo ro; for f in $card_run; do [ -e \$f ] && echo \${f##*.}; done"
card_left=
poll=${FUNEOS_A105_POLL:-1}
flash_s=${FUNEOS_A105_FLASH_TIMEOUT:-900}
run_s=${FUNEOS_A105_RUN_TIMEOUT:-30}
superkey=${FUNEOS_A105_SUPERKEY:-$HOME/keystores/nw-a105-apatch/superkey}
keep=${FUNEOS_A105_KEEP:-$work/nw-a105/keep}
stock_build=4.06.00
head_bytes=4194304
bootb_bytes=50331648
slot_a=(vbmeta_a dtbo_a m4_os_a vendor_a boot_a system_a)
own_a=(vbmeta_a dtbo_a boot_a system_a)
declare -A part_bytes=([vbmeta_a]=1048576 [dtbo_a]=4194304 [boot_a]=50331648 [system_a]=3145728000)
dry=0
dry_at=
mode=install
serial=
gpt=
phase=
allow=()
again=0
bootb_proof=
bootb_back=
bootb_src=
dev=0
keep_dev=0
misc_zero=
img_seq=
upt_signed=1
img_mark=
misc_find="for u in /sys/class/block/mmcblk2p*/uevent; do grep -qx PARTNAME=misc \$u && d=\${u%/uevent}; done"
declare -A isum

usage() {
    cat >&2 <<EOF
usage: build/a105/install.sh -s <serial> [--dry-run[=<state>]] [--boot-b <proof> [--dev]] [--keep-dev-boot-b]   install funeOS to slot a
       build/a105/install.sh -s <serial> [--dry-run[=<state>]] --way-back [--boot-b-back <img>]   set slot b (stock) active
       build/a105/install.sh -s <serial> [--dry-run[=<state>]] --unsplit <gpt>                    one userdata again from the saved primary
       build/a105/install.sh -s <serial> [--dry-run[=<state>]] --restore [--boot-b-back <img>]    slot a from the backup
       build/a105/install.sh -s <serial> [--dry-run[=<state>]] --push-upt                         a105.upt to the card and /data again
       build/a105/install.sh -s <serial> --unlock                      print the unlock steps
<serial> is the stock serial (fastboot devices) or the funeOS one (fune_a105_<last 4>, adb devices; funeos_a105_<last 4>
on older images).
--dry-run takes the unit as in the first state its mode starts from, --dry-run=<state> as in that one (stock, funeos or
fastboot; install starts from stock or funeos).
--dev takes a seq 0 (dev) boot_b.img for --boot-b. --keep-dev-boot-b installs a release image with a dev boot_b on
the unit (its update engine accepts test signed updates). A seq 0 class release a105.upt has no a105.upt.sig and is
copied to neither the card nor /data.
EOF
    exit 2
}

say() {
    echo "a105-install: $*"
}

die() {
    echo "a105-install: $*" >&2
    [[ $phase != pinned ]] || echo "a105-install: nothing flashed; usbDebug is on and volume and headsetVolume 0 from the pin" >&2
    exit 1
}

show() {
    echo "  $*"
}

stop() {
    echo "a105-install: $*" >&2
    case $phase in
        gpt)
            cat >&2 <<EOF
a105-install: stay in fastboot, never reboot to an OS: SPL, u-boot and fastboot read the backup GPT, Android and
a105-install: funeOS may find no partition. Check $fb_bin -s $serial devices, then run --unsplit again.
EOF
            ;;
        zerohead) echo "a105-install: the unit stays in fastboot, the userdata head is zeroed, the table unchanged" >&2 ;;
        zeroed)
            cat >&2 <<EOF
a105-install: the unit stays in fastboot. vbmeta_a holds zeros until the last write, so slot a is unbootable and a
a105-install: reboot ($fb_bin -s $serial reboot) lands in stock on slot b. Then run this again.
EOF
            ;;
        bootb)
            cat >&2 <<EOF
a105-install: the unit stays in fastboot and boot_b may be torn. Before any reboot, write the original back:
  $fb_bin -s $serial flash boot_b $bootb_src
EOF
            ;;
        bootb-written)
            cat >&2 <<EOF
a105-install: the unit stays in fastboot. boot_b holds the new image, not read back yet. The original boot_b is
a105-install: $bootb_src. Read $fb_bin -s $serial getvar current-slot before a reboot.
EOF
            ;;
        written)
            cat >&2 <<EOF
a105-install: Slot a is written. Find the unit ($fb_bin devices, $adb_bin devices); in fastboot read
a105-install: $fb_bin -s $serial getvar current-slot before a reboot. Then run this again.
EOF
            ;;
        pinned) echo "a105-install: nothing flashed; usbDebug is on and volume and headsetVolume 0 from the pin" >&2 ;;
        *) echo "a105-install: nothing written" >&2 ;;
    esac
    exit 1
}

seen() {
    timeout "$run_s" "$1" devices 2> /dev/null | awk -F '\t' -v s="$2" -v t="$3" '
        $1 != s {next}
        t == "fastboot" {r = $2; sub(/^ +/, "", r); sub(/ +$/, "", r); if (r == "fastboot" || r == "Android Fastboot") f = 1; next}
        $2 == t {f = 1}
        END {exit !f}'
}

where() {
    if seen "$fb_bin" "$serial" fastboot; then
        echo fastboot
    elif seen "$adb_bin" "$serial" device; then
        echo stock
    elif seen "$adb_bin" "$fnew" device || seen "$adb_bin" "$fold" device; then
        echo funeos
    else
        echo none
    fi
}

await() {
    local end=$((SECONDS + wait_s))
    show "wait for $1, up to $wait_s s"
    ((dry)) && return 0
    until [[ $(where) == "$1" ]]; do
        ((SECONDS < end)) || return 1
        sleep "$poll"
    done
    [[ $1 != funeos ]] || fune_seen
}

fune_seen() {
    ((dry)) && return 0
    if seen "$adb_bin" "$fnew" device; then
        fserial=$fnew
    elif seen "$adb_bin" "$fold" device; then
        fserial=$fold
    fi
}

var() {
    local out
    out=$(timeout "$run_s" "$fb_bin" -s "$serial" getvar "$1" 2>&1) || return 1
    printf '%s\n' "$out" | tr -d '\r' | awk -v k="$1: " 'index($0, k) == 1 {print substr($0, length(k) + 1); exit}'
}

want() {
    local got
    if ((dry)); then
        show "$fb_bin -s $serial getvar $1    want $2"
        return 0
    fi
    got=$(var "$1") || got=
    got=${got#_}
    [[ $got == "$2" ]] || die "getvar $1 reads ${got:-nothing}, want $2"
}

info() {
    local got
    if ((dry)); then
        show "$fb_bin -s $serial getvar $1"
        return 0
    fi
    got=$(var "$1") || got=
    say "$1: ${got:-no answer}"
}

size() {
    local got
    got=$(var "partition-size:$1") || return 1
    [[ $got =~ ^(0x[0-9a-fA-F]+|[0-9]+)$ ]] || return 1
    echo $((got))
}

want_size() {
    local got
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:$1    want $2"
        return 0
    fi
    got=$(size "$1") || die "getvar partition-size:$1 gives no size"
    [[ $got == "$2" ]] || die "partition-size:$1 reads $got, want $2"
}

ash() {
    timeout "$run_s" "$adb_bin" -s "$1" shell "$2" | tr -d '\r'
}

stock_serial() {
    local c s
    c=$(ash "$1" 'cat /proc/cmdline') || c=
    s=$(sed -n 's/.*androidboot\.serialno=\([0-9A-Za-z]*\).*/\1/p' <<< "$c")
    [[ $s =~ ^[0-9a-zA-Z]{8,}$ && ${s: -4} == "${1: -4}" ]] || return 1
    echo "$s"
}

slot_of() {
    local w s= ws
    read -ra ws <<< "$1"
    for w in "${ws[@]}"; do
        [[ $w == androidboot.slot_suffix=* ]] || continue
        [[ ${w#*=} == _[ab] && (-z $s || ${w#*=} == "$s") ]] || return 1
        s=${w#*=}
    done
    [[ -n $s ]] || return 1
    echo "$s"
}

adb_want() {
    local got
    if ((dry)); then
        show "$adb_bin -s $1 shell $2    want $3"
        return 0
    fi
    got=$(ash "$1" "$2") || got=
    [[ $got == "$3" ]] || die "$2 reads ${got:-nothing}, want $3"
}

run() {
    local t=$1 rc=0
    shift
    show "$*"
    ((dry)) && return 0
    timeout "$t" "$@" || rc=$?
    ((rc != 124)) || stop "$* timed out after $t s"
    return "$rc"
}

md5() {
    md5sum < "$1" | cut -c1-32
}

listed() {
    awk -v f="$2" '$2 == f || $2 == "*" f {print $1}' "$1"
}

flash() {
    local p=$1 f=$2 sum=$3 next=${4:-} rc=0
    case " ${allow[*]} " in
        *" $p "*) ;;
        *) die "flash $p refused, $mode writes only ${allow[*]}" ;;
    esac
    [[ $p != userdata || $f == "${zero_head:-}" ]] || die "flash userdata refused, only the $head_bytes byte zero head"
    [[ $p != misc || ($f == "$misc_zero" && $(stat -c %s "$f") == 512 && -z $(tr -d '\0' < "$f" | head -c 1)) ]] ||
        die "flash misc refused, only the 512 zero bytes of sector 0"
    [[ -f $f ]] || die "no $f"
    show "$fb_bin -s $serial flash $p $f"
    ((dry)) && return 0
    [[ $(md5 "$f") == "$sum" ]] || stop "$f changed since the check, want md5 $sum"
    timeout "$flash_s" "$fb_bin" -s "$serial" flash "$p" "$f" || rc=$?
    ((rc != 124)) || stop "flash $p timed out after $flash_s s"
    ((rc == 0)) || stop "flash $p failed, rc $rc"
    [[ -z $next ]] || phase=$next
    [[ $(where) == fastboot ]] || stop "the unit left fastboot after flash $p"
}

bootb_name() {
    awk -v s="$1" -v m="${2:-}" '$2 == "bootb" && $3 == s && (m == "" || $1 == m) {print $4; f = 1; exit} END {exit !f}' "$stock_table"
}

load_key() {
    local mode
    [[ -f $superkey ]] || die "no $superkey: $1 on stock needs the APatch superkey"
    mode=$(stat -c %a "$superkey")
    (((8#$mode & 8#077) == 0)) || die "$superkey is mode $mode, other users can read it: chmod 600 it"
    key=$(< "$superkey")
    [[ $key =~ ^[A-Za-z0-9]+$ ]] || die "$superkey holds characters other than letters and digits"
}

pull_bootb() {
    local find="for u in /sys/class/block/mmcblk2p*/uevent; do grep -qx PARTNAME=boot_b \$u && d=\${u%/uevent}; done; dd if=PFX\${d##*/} bs=1048576 2> /dev/null"
    if [[ $1 == funeos ]]; then
        local td=/tmp/a105-install.XXXXXX want got
        local rf=$td/boot_b.img
        show "$adb_bin -s $fserial shell umask 077; mktemp -d $td"
        show "$adb_bin -s $fserial shell <dd of the boot_b partition to $rf> && md5sum $rf"
        show "$adb_bin -s $fserial pull $rf $2"
        show "$adb_bin -s $fserial shell rm -rf $td"
        ((dry)) && return 0
        td=$(ash "$fserial" "umask 077; mktemp -d $td") || td=
        [[ $td =~ ^/tmp/a105-install\.[A-Za-z0-9]{6}$ ]] || die "mktemp -d on the unit gave ${td:-nothing}, want a /tmp/a105-install. dir"
        rf=$td/boot_b.img
        want=$(timeout "$flash_s" "$adb_bin" -s "$fserial" shell "umask 077; ${find/PFX//dev/} > $rf && md5sum $rf" | tr -d '\r' |
            awk -v f="$rf" '$2 == f {print $1}') || want=
        [[ $want =~ ^[0-9a-f]{32}$ ]] || { ash "$fserial" "rm -rf ${td:?}" > /dev/null; die "reading boot_b on the unit failed"; }
        rm -f "$2"
        timeout "$flash_s" "$adb_bin" -s "$fserial" pull "$rf" "$2" > /dev/null 2>&1 || true
        ash "$fserial" "rm -rf ${td:?}" > /dev/null || true
        [[ -f $2 ]] || die "pulling boot_b over adb failed"
        got=$(md5 "$2")
        [[ $got == "$want" ]] || die "boot_b pulled over adb reads md5 $got, the unit read $want"
    else
        show "$adb_bin -s $serial exec-out /data/local/tmp/kpatch <superkey> su -c <dd of the boot_b partition>"
        ((dry)) && return 0
        local key
        load_key "reading boot_b"
        timeout "$flash_s" "$adb_bin" -s "$serial" exec-out \
            "/data/local/tmp/kpatch $key su -c '${find/PFX//dev/block/}'" > "$2" || die "reading boot_b over adb failed"
    fi
    [[ $(stat -c %s "$2") == "$bootb_bytes" ]] || die "boot_b read over adb is $(stat -c %s "$2") bytes, want $bootb_bytes"
}

bootb_pair() {
    python3 - "$1" "$2" <<'EOF'
import struct, sys
unit, new = open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read()
ksz, page = struct.unpack_from("<I", unit, 8)[0], struct.unpack_from("<I", unit, 36)[0]
if unit[:8] != b"ANDROID!" or new[:8] != b"ANDROID!" or len(new) != len(unit):
    sys.exit("boot_b.img and the unit's boot_b are not boot images of one size")
if unit[:16] + unit[20:page] != new[:16] + new[20:page]:
    sys.exit("boot_b.img header differs from the unit's boot_b outside ramdisk_size")
if unit[page:page + ksz] != new[page:page + ksz]:
    sys.exit("boot_b.img kernel differs from the unit's boot_b")
EOF
}

keep_copy() {
    local part=$2.part
    mkdir -p "$keep"
    if [[ -f $2 ]]; then
        [[ $(md5 "$2") == "$1" ]] || die "$2 does not hold md5 $1, move it away and run this again"
        return 0
    fi
    cp "$tmp/bootb-unit.img" "$part"
    [[ $(md5 "$part") == "$1" ]] || { rm -f "$part"; die "the copy of boot_b in $keep does not read md5 $1"; }
    mv "$part" "$2"
}

keep_original() {
    bootb_src=$keep/boot_b-$serial-$1.img
    keep_copy "$1" "$bootb_src"
}

same_kernel() {
    python3 - "$1" "$2" <<'EOF'
import struct, sys
unit, new = open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read()
def kernel(d):
    if d[:8] != b"ANDROID!":
        return None
    ksz, page = struct.unpack_from("<I", d, 8)[0], struct.unpack_from("<I", d, 36)[0]
    if page not in (2048, 4096, 8192, 16384) or ksz == 0 or page + ksz > len(d):
        return None
    return d[page:page + ksz]
k = kernel(unit)
if k is not None and k != kernel(new):
    sys.exit("the unit's boot_b is a boot image with another kernel than boot_b.img")
EOF
}

kept_original() {
    local f sum
    for f in "$keep/boot_b-$serial-"*.img; do
        [[ -f $f ]] || continue
        sum=$(md5 "$f")
        [[ $f == "$keep/boot_b-$serial-$sum.img" ]] || continue
        bootb_name "$sum" "$1" > /dev/null || continue
        bootb_pair "$f" "$bimg" 2> /dev/null || continue
        bootb_src=$f
        return 0
    done
    return 1
}

bootb_back_check() {
    local name
    [[ -f $bootb_back ]] || die "no $bootb_back"
    [[ $(stat -c %s "$bootb_back") == "$bootb_bytes" ]] || die "$bootb_back is not $bootb_bytes bytes"
    bsum=$(md5 "$bootb_back")
    name=$(bootb_name "$bsum") || die "$bootb_back md5 $bsum is not a boot_b source in $stock_table"
    bootb_src=$bootb_back
    say "boot_b back: $bootb_back ($name)"
}

activate() {
    run "$run_s" "$fb_bin" -s "$serial" "--set-active=$1" || stop "--set-active=$1 failed"
    want current-slot "$1"
    want "slot-retry-count:$1" 7
    want "slot-successful:$1" no
    want "slot-unbootable:$1" no
}

start_os() {
    run "$run_s" "$fb_bin" -s "$serial" reboot || die "fastboot reboot failed"
    await "$1" || die "no $1 adb in $wait_s s after the reboot. $2"
}

leave() {
    local end=$((SECONDS + wait_s))
    run "$run_s" "$fb_bin" -s "$serial" reboot || die "fastboot reboot failed"
    show "wait for the unit to leave fastboot, up to $wait_s s"
    if ((!dry)); then
        while [[ $(where) == fastboot ]]; do
            ((SECONDS < end)) || die "the unit is still in fastboot $wait_s s after the reboot"
            sleep "$poll"
        done
    fi
    cat <<EOF
a105-install: stock formats userdata on its first boot after a split or an unsplit and may stop at a recovery wipe
a105-install: prompt: confirm it on the unit. adb is off after that format: Settings > About, tap Build number 7 times,
a105-install: then Developer options > USB debugging on.
EOF
}

enter() {
    local at=$1 key
    case $at in
        stock)
            if [[ ${2:-} == clear && -f $superkey ]]; then
                show "$adb_bin -s $serial shell /data/local/tmp/kpatch <superkey> su -c <dd of zeros to misc sector 0, then reboot bootloader>"
                if ((!dry)); then
                    load_key "clearing misc"
                    if ash "$serial" "/data/local/tmp/kpatch $key su -c '$misc_find; dd if=/dev/zero of=/dev/block/\${d##*/} bs=512 count=1 conv=notrunc 2> /dev/null && sync && echo cleared && { (sleep 1; reboot bootloader) > /dev/null 2>&1 & }'" |
                        grep -qx cleared; then
                        say "misc sector 0 cleared, reboot to fastboot"
                    else
                        say "warning: kpatch su did not clear misc sector 0, the fastboot flash of misc zeroes it"
                        timeout $((2 * run_s)) "$adb_bin" -s "$serial" reboot bootloader || true
                    fi
                fi
            else
                [[ ${2:-} != clear ]] || say "warning: no $superkey, misc sector 0 is zeroed by the fastboot flash of misc only"
                show "$adb_bin -s $serial reboot bootloader"
                ((dry)) || timeout $((2 * run_s)) "$adb_bin" -s "$serial" reboot bootloader || true
            fi
            ;;
        funeos)
            show "$adb_bin -s $fserial shell funeos-abrefill bootloader && reboot"
            ((dry)) || timeout $((2 * run_s)) "$adb_bin" -s "$fserial" shell 'funeos-abrefill bootloader && reboot' || true
            ;;
    esac
    [[ $at == fastboot ]] || await fastboot || stop "the unit did not reach fastboot in $wait_s s"
}

locate() {
    local at ok=" $* " list="$*" a
    if ((dry)); then
        at=${dry_at:-$1}
        [[ $ok == *" $at "* ]] || die "a dry run of ${mode//_/ } starts from ${list// / or }, not $at"
        say "dry run: the unit is taken as in $at, nothing is sent to it" >&2
        echo "$at"
        return
    fi
    at=$(where)
    [[ $at != none ]] || die "no unit $serial on fastboot, nor $serial or $fserial on adb"
    [[ $at != funeos ]] || fune_seen
    if [[ $ok != *" $at "* ]]; then
        a=
        [[ $at == fastboot ]] && a=", reboot it ($fb_bin -s $serial reboot) and run this again"
        die "the unit is in $at, ${mode//_/ } starts from ${list// / or }$a"
    fi
    echo "$at"
}

image_parts() {
    python3 - "$images/vbmeta.img" "$images/system.img" "$images/dtbo.img" <<'EOF'
import struct, sys
t = open(sys.argv[3], "rb").read()
magic, total, hsize, esize, count, eoff, page, ver = struct.unpack_from(">8I", t, 0)
if magic != 0xd7b7ab1e or count != 6 or page != 2048 or ver != 0 or total > len(t):
    sys.exit(f"dtbo.img: not a dt_table of 6 entries (magic {magic:#x}, {count} entries, page {page}, version {ver})")
for i in range(count):
    size, off, eid, rev = struct.unpack_from(">4I", t, eoff + i * esize)
    if eid != i or off + size > total or t[off:off + 4] != b"\xd0\x0d\xfe\xed":
        sys.exit(f"dtbo.img: entry {i} id {eid}, {size} bytes at {off}")
v = open(sys.argv[1], "rb").read(256)
if v[:4] != b"AVB0":
    sys.exit("vbmeta.img: no AVB0 magic")
flags = struct.unpack_from(">I", v, 120)[0]
if flags not in (0, 3):
    sys.exit(f"vbmeta.img: flags {flags}, want 3 (bring up) or 0 (signed)")
s = open(sys.argv[2], "rb").read(96)
if s[:4] != b"hsqs" or struct.unpack_from("<H", s, 20)[0] != 1:
    sys.exit("system.img: not squashfs gzip")
print(flags)
EOF
}

rd_seq() {
    python3 - "$1" "${2:-etc/funeos/seq}" <<'EOF'
import gzip, lzma, struct, sys
d = open(sys.argv[1], "rb").read()
if d[:8] != b"ANDROID!":
    sys.exit("not a boot image")
ksz, rsz, page = struct.unpack_from("<I", d, 8)[0], struct.unpack_from("<I", d, 16)[0], struct.unpack_from("<I", d, 36)[0]
at = page + -(-ksz // page) * page
r = d[at:at + rsz]
try:
    blob = gzip.decompress(r) if r[:2] == b"\x1f\x8b" else lzma.decompress(r, lzma.FORMAT_ALONE)
except (OSError, lzma.LZMAError):
    print("none")
    sys.exit(0)
at = 0
while blob[at:at + 6] == b"070701":
    v = [int(blob[at + 6 + 8 * i:at + 14 + 8 * i], 16) for i in range(13)]
    at += 110
    name = blob[at:at + v[11] - 1].decode(errors="replace")
    at += v[11] + (-(110 + v[11]) % 4)
    data = blob[at:at + v[6]]
    at += v[6] + (-v[6] % 4)
    if name == "TRAILER!!!":
        break
    if name == sys.argv[2]:
        t = data.decode(errors="replace").strip()
        print(t if t.isdigit() else "none")
        sys.exit(0)
print("none")
EOF
}

check_upt() {
    [[ -f $upt ]] || die "no $upt, run build/a105/fw.sh all"
    img_seq=$(python3 - "$upt" "$images" <<'EOF'
import hashlib, os, struct, sys, zlib
upt, images = sys.argv[1:3]
d = open(upt, "rb").read(4096)
if len(d) != 4096 or d[:8] != b"FNA105U1":
    sys.exit(f"{upt}: not an a105 container")
ver, count, seq = struct.unpack_from("<IIQ", d, 8)
if ver != 2 or count != 5 or struct.unpack_from("<I", d, 4092)[0] != zlib.crc32(d[:4092]):
    sys.exit(f"{upt}: version {ver}, {count} entries or a bad header crc")
with open(upt, "rb") as f:
    for i, n in enumerate(["system", "dtbo", "dtbo-004", "vbmeta", "boot"]):
        e, off, size, sha = struct.unpack_from("<16sQQ32s", d, 24 + 64 * i)
        img = open(os.path.join(images, n + ".img"), "rb").read()
        f.seek(off)
        if e.rstrip(b"\0").decode() != n or size != len(img) or hashlib.sha256(img).digest() != sha or f.read(size) != img:
            sys.exit(f"{upt}: entry {n} is not {n}.img")
print(seq)
EOF
) || die "$upt refused, nothing flashed"
    img_mark=$(rd_seq "$images/boot.img" etc/funeos/testkey) || img_mark=none
    [[ $img_seq != 0 || $img_mark == 0 || $img_mark == 1 ]] ||
        die "boot.img testkey marker $img_mark: a seq 0 image reads 0 (class release) or 1 (testkey, fwtest)"
    if [[ $img_seq == 0 && $img_mark == 0 ]]; then
        [[ ! -e $upt.sig ]] || die "$upt.sig beside a class release seq 0 container"
        upt_signed=0
    else
        [[ -f $upt.sig ]] || die "no $upt.sig"
    fi
    say "$upt seq $img_seq, entries equal to system.img, dtbo.img, dtbo-004.img, vbmeta.img, boot.img"
}

check_images() {
    local f
    for f in boot.img dtbo.img dtbo-004.img system.img vbmeta.img; do
        [[ -f $images/$f ]] || die "no $images/$f, run build/a105/fw.sh all"
    done
    [[ -f $images/verified.txt ]] || die "no $images/verified.txt, run build/a105/fw.sh verify"
    for f in boot.img dtbo.img system.img vbmeta.img; do
        [[ -n $(listed "$images/verified.txt" "$f") ]] || die "$images/verified.txt has no $f"
    done
    (cd "$images" && md5sum -c --quiet verified.txt) || die "$images/verified.txt does not match the images"
    for f in boot.img dtbo.img system.img vbmeta.img; do
        isum[$f]=$(listed "$images/verified.txt" "$f")
    done
    python3 - "$images/boot.img" <<'EOF' || die "$images/boot.img refused"
import struct, sys
d = open(sys.argv[1], "rb").read(4096)
f = struct.unpack_from("<8s10I16s512s32s1024s", d, 0)
magic, ksz, kaddr, rsz, raddr, ssz, saddr, tags, page, hv = f[:10]
if magic != b"ANDROID!":
    sys.exit("boot.img: no ANDROID! magic")
if hv != 1 or page != 2048:
    sys.exit(f"boot.img: header v{hv} page {page}, want v1 page 2048")
for name, got, want in (("kernel_addr", kaddr, 0x40480000), ("ramdisk_addr", raddr, 0x43600000),
                        ("second_addr", saddr, 0x43400000), ("tags_addr", tags, 0x40400100), ("second_size", ssz, 0)):
    if got != want:
        sys.exit(f"boot.img: {name} {got:#x}, want {want:#x}")
words = (f[12].rstrip(b"\0") + f[14].rstrip(b"\0")).decode().split()
for w in ("gpt_disk=mmcblk2", "rootfstype=squashfs", "init=/init"):
    if w not in words:
        sys.exit(f"boot.img: cmdline has no {w}")
if "gpt" in words:
    sys.exit("boot.img: cmdline has a bare gpt")
print(f"a105-install: boot.img v1, kernel {ksz} bytes, second_addr {saddr:#x}, cmdline {' '.join(words)}")
EOF
    vbflags=$(image_parts) || die "vbmeta.img, system.img or dtbo.img refused"
    say "vbmeta.img flags $vbflags, system.img squashfs gzip, dtbo.img 6 entries id 0 to 5"
    [[ -f $images/build.txt ]] && sed -n 's/^\(kernel\|bringup\) /a105-install: \1 /p' "$images/build.txt"
    return 0
}

check_stock() {
    [[ -f $stock_table ]] || die "no $stock_table"
    awk -v m="$1" '$1 == m {f = 1} END {exit !f}' "$stock_table" || die "model id $1 has no row in $stock_table"
}

fits() {
    local p=$1 f=$2 n
    n=$(stat -c %s "$f")
    ((n <= part_bytes[$p])) || die "$f is $n bytes, $p holds ${part_bytes[$p]}"
}

misc_before() {
    local key
    if [[ $1 == funeos ]]; then
        show "$adb_bin -s $fserial shell funeos-abrefill show"
        ((dry)) && return 0
        ash "$fserial" 'funeos-abrefill show' | sed 's/^/a105-install: misc before: /' || true
    else
        [[ -f $superkey ]] || { say "warning: no $superkey, misc sector 0 not read"; return 0; }
        show "$adb_bin -s $serial shell /data/local/tmp/kpatch <superkey> su -c <od of misc sector 0>"
        ((dry)) && return 0
        load_key "reading misc"
        ash "$serial" "/data/local/tmp/kpatch $key su -c '$misc_find; dd if=/dev/block/\${d##*/} bs=512 count=1 2> /dev/null | od -An -tx1 | head -n 4'" |
            sed 's/^/a105-install: misc before: /' || true
    fi
}

release_bootb() {
    local seq
    [[ $img_seq != 0 ]] || return 0
    if [[ -n $bootb_proof ]]; then
        return 0
    fi
    if ((keep_dev)); then
        say "warning: --keep-dev-boot-b: a release image with the unit's boot_b as it is; a dev slot b engine accepts test signed updates"
        return 0
    fi
    pull_bootb "$1" "$tmp/bootb-seq.img"
    ((dry)) && return 0
    seq=$(rd_seq "$tmp/bootb-seq.img") || seq=none
    [[ $seq =~ ^[0-9]+$ && $seq != 0 ]] ||
        die "a release image (seq $img_seq) with boot_b's ramdisk at seq $seq: pass --boot-b <proof> with a release boot_b.img, or --keep-dev-boot-b"
    say "boot_b ramdisk seq $seq"
}

card_mounted() {
    local end=$((SECONDS + card_s)) st w
    card_left=
    [[ $(ash "$fserial" "$card_dev") == dev ]] || { card_left="no card on 30b50000.mmc"; return 1; }
    until [[ $(ash "$fserial" "$card_ready") == card ]]; do
        if ((SECONDS >= end)); then
            st=$(ash "$fserial" "$card_state" | tr '\n' ' ') || st=
            for w in $st; do
                case $w in
                    ro) card_left+=", a read only mount" ;;
                    fatck) card_left+=", the FAT check running" ;;
                    fatfix) card_left+=", a repair running" ;;
                    mkfs) card_left+=", a format running" ;;
                    sdrel) card_left+=", a card release running" ;;
                esac
            done
            [[ " $st " == *" rw "* || " $st " == *" ro "* ]] || card_left+=", no mount on /mnt/sd_0"
            card_left="not ready after $card_s s: ${card_left#, }"
            return 1
        fi
        sleep "$poll"
    done
}

seq0_clear() {
    local dir got left gone=
    left=
    for dir in /mnt/sd_0 /data/funeos/update; do
        if [[ $dir == /mnt/sd_0 ]]; then
            show "$adb_bin -s $fserial shell $card_ready    up to $card_s s while a card is on 30b50000.mmc"
            if ((!dry)) && ! card_mounted; then
                say "warning: the card on /mnt/sd_0: $card_left; a seq 0 a105.upt an earlier install left there not looked for"
                continue
            fi
        fi
        show "$adb_bin -s $fserial shell dd if=$dir/a105.upt bs=24 count=1 | od -An -tx1    the header of a105.upt when there is one"
        ((dry)) && continue
        got=$(ash "$fserial" "if [ -e $dir/a105.upt ]; then printf 'head '; dd if=$dir/a105.upt bs=24 count=1 2> /dev/null | od -An -tx1 | tr -d ' \n'; echo; else echo absent; fi") || got=
        if [[ $got == absent ]]; then
            continue
        elif [[ $got != "head "?* ]]; then
            say "warning: the header of $dir/a105.upt did not read; a seq 0 a105.upt an earlier install left there not looked for"
        elif [[ ${got:5:16} == 464e413130355531 && ${got:37} == 0000000000000000 ]]; then
            left+=" $dir"
        fi
    done
    ((dry)) || [[ -n $left ]] || return 0
    show "$adb_bin -s $fserial shell funeos-abrefill show    a removal wants record none, no update or install in flight"
    if ((dry)); then
        show "$adb_bin -s $fserial shell rm -f <dir>/a105.upt <dir>/a105.upt.sig && sync    in each dir whose a105.upt header reads seq 0"
        return 0
    fi
    got=$(ash "$fserial" 'funeos-abrefill show; true' | grep '^record ') || got=
    if [[ $got != "record none" ]]; then
        say "sector 0 reads ${got:-no record line}, the seq 0 a105.upt left in$left"
        return 0
    fi
    for dir in $left; do
        show "$adb_bin -s $fserial shell rm -f $dir/a105.upt $dir/a105.upt.sig && sync"
        got=$(ash "$fserial" "rm -f $dir/a105.upt $dir/a105.upt.sig && sync && [ ! -e $dir/a105.upt ] && [ ! -e $dir/a105.upt.sig ] && echo gone") || got=
        if [[ $got != gone ]]; then
            [[ -z $gone ]] || say "removed the seq 0 a105.upt and a105.upt.sig an earlier install left:$gone"
            die "$dir/a105.upt seq 0 from an earlier install: after rm, it or its .sig is still there"
        fi
        gone+=" $dir/a105.upt $dir/a105.upt.sig"
    done
    say "removed the seq 0 a105.upt and a105.upt.sig an earlier install left:$gone"
}

settle() {
    local end=$((SECONDS + wait_s)) m= dir p f sum got
    ((upt_signed)) || say "a105.upt seq 0 class release is unsigned, not copied to the card or /data"
    show "$adb_bin -s $fserial shell cat /tmp/funeos/funeos.mode    wait for normal, up to $wait_s s"
    if ((!dry)); then
        until [[ $m == normal ]]; do
            m=$(ash "$fserial" 'cat /tmp/funeos/funeos.mode 2> /dev/null') || m=
            [[ $m == normal ]] && break
            if ((SECONDS >= end)); then
                [[ $mode == push_upt ]] && die "funeos.mode reads ${m:-nothing}, want normal; no a105.upt copied"
                if ((upt_signed)); then
                    say "warning: funeos.mode reads ${m:-nothing} $wait_s s after the boot, no a105.upt copied; when funeOS is set up run: $0 -s $fserial --push-upt"
                else
                    say "warning: funeos.mode reads ${m:-nothing} $wait_s s after the boot; a seq 0 a105.upt an earlier install left on the card or in /data not looked for"
                    say "no /data reflash copy on the unit for this image; its way back is $0 -s $fserial (an install from this host)"
                fi
                return 0
            fi
            sleep "$poll"
        done
    fi
    if ((upt_signed == 0)); then
        seq0_clear
        [[ $mode != install ]] || gl_up
        say "no /data reflash copy on the unit for this image; its way back is $0 -s $fserial (an install from this host)"
        return 0
    fi
    for dir in /mnt/sd_0 /data/funeos/update; do
        if [[ $dir == /mnt/sd_0 ]]; then
            show "$adb_bin -s $fserial shell $card_ready    up to $card_s s while a card is on 30b50000.mmc"
            if ((!dry)) && ! card_mounted; then
                say "warning: the card on /mnt/sd_0: $card_left; a105.upt not copied to the card, when it is ready run: $0 -s $fserial --push-upt"
                continue
            fi
        else
            show "$adb_bin -s $fserial shell umask 077; mkdir -p $dir && chmod 700 $dir && find $dir -maxdepth 0 -type d -perm 700"
            if ((!dry)); then
                got=$(ash "$fserial" "umask 077; mkdir -p $dir && chmod 700 $dir && find $dir -maxdepth 0 -type d -perm 700") || got=
                if [[ $got != "$dir" ]]; then
                    got=$(ash "$fserial" "ls -ld $dir") || got=
                    got=${got%% *}
                    die "$dir reads mode ${got:-nothing} after mkdir and chmod 700, want drwx------"
                fi
            fi
        fi
        for p in a105.upt a105.upt.sig; do
            f=$upt
            [[ $p == a105.upt ]] || f=$upt.sig
            run "$flash_s" "$adb_bin" -s "$fserial" push "$f" "$dir/$p.part" || die "push $p to $dir failed"
            if [[ $dir != /mnt/sd_0 ]]; then
                show "$adb_bin -s $fserial shell chmod 600 $dir/$p.part && find $dir/$p.part -maxdepth 0 -type f -perm 600"
                if ((!dry)); then
                    got=$(ash "$fserial" "chmod 600 $dir/$p.part && find $dir/$p.part -maxdepth 0 -type f -perm 600") || got=
                    if [[ $got != "$dir/$p.part" ]]; then
                        got=$(ash "$fserial" "ls -ld $dir/$p.part") || got=
                        got=${got%% *}
                        die "$dir/$p.part reads mode ${got:-nothing} after chmod 600, want -rw-------"
                    fi
                fi
            fi
            show "$adb_bin -s $fserial shell sha256sum $dir/$p.part"
            if ((!dry)); then
                sum=$(sha256sum < "$f" | cut -c1-64)
                got=$(ash "$fserial" "sha256sum $dir/$p.part") || got=
                [[ ${got%% *} == "$sum" ]] || die "$dir/$p.part reads ${got%% *}, want $sum"
            fi
            show "$adb_bin -s $fserial shell mv $dir/$p.part $dir/$p && sync"
            ((dry)) || [[ $(ash "$fserial" "mv $dir/$p.part $dir/$p && sync && echo moved") == moved ]] || die "rename of $dir/$p.part failed"
        done
        say "a105.upt and a105.upt.sig in $dir, sha256 read back"
    done
    [[ $mode != install ]] || gl_up
}

gl_up() {
    local end=$((SECONDS + wait_s)) h h0= at=0 f
    show "$adb_bin -s $fserial shell pidof funeos-gl    one helper on two reads $gl_s s apart, no gl init failed or gl off line in funeos.log, up to $wait_s s"
    ((dry)) && return 0
    while :; do
        f=$(ash "$fserial" "grep -E 'funeos: gl (init failed|off)' /tmp/funeos/funeos.log 2> /dev/null | head -n 1") || f=
        [[ -z $f ]] || die "funeOS runs without its GPU helper: $f"
        h=$(ash "$fserial" 'pidof funeos-gl') || h=
        if [[ -n $h && $h == "$h0" ]] && ((SECONDS - at >= gl_s)); then
            say "funeos-gl helper $h up, no gl init failed or gl off line in funeos.log"
            return 0
        fi
        [[ -z $h || $h == "$h0" ]] || h0=$h at=$SECONDS
        ((SECONDS < end)) || die "no funeos-gl helper on two reads $gl_s s apart in $wait_s s after funeos.mode normal"
        sleep "$poll"
    done
}

pin() {
    local td=/tmp/a105-install.XXXXXX m w= end
    show "$adb_bin -s $fserial shell sh $td/pin.sh $td    funeOS stopped, settings.ini kept as settings.ini.pin, its last usbDebug line on, read back, state.json volume and headsetVolume 0 read back, funeOS restarted"
    ((dry)) && return 0
    m=$(ash "$fserial" 'cat /tmp/funeos/funeos.mode 2> /dev/null') || m=
    [[ $m == normal ]] || die "funeos.mode reads ${m:-nothing}, the usbDebug pin wants normal; $1"
    cat > "$tmp/pin.sh" <<'EOF'
umask 077
case $1 in
    /tmp/a105-install.*/* | /tmp/a105-install.) exit 1 ;;
    /tmp/a105-install.*) ;;
    *) exit 1 ;;
esac
[ -d "$1" ] || exit 1
d=/data/funeos
f=$d/settings.ini
b=$d/settings.ini.pin
o=$1/pin
l=/tmp/funeos-devlock
res=
stopped=0
mine() {
    [ "$(find "$1" -maxdepth 0 -type "$2" -user "$(id -u)" ! -perm /022 2> /dev/null)" = "$1" ]
}
word() {
    mine $d d && mine $f f || return 0
    sed -n 's/^[[:space:]]*usbDebug[[:space:]]*=[[:space:]]*//p' $f 2> /dev/null | tail -n 1 | tr -d '\r' | sed 's/[[:space:]]*$//'
}
put() {
    echo "$1" > $o.tmp && mv -f $o.tmp $o
}
sok() {
    [ -f $1 ] && [ ! -L $1 ] || return 1
    for k in index position queueRev shuffle repeat status; do
        [ "$(grep -o "\"$k\":" $1 | wc -l)" = 1 ] || return 1
    done
    for k in volume headsetVolume; do
        [ "$(grep -o "\"$k\":" $1 | wc -l)" -le 1 ] || return 1
    done
    for k in index position queueRev; do
        grep -q "\"$k\":[[:space:]]*[0-9]" $1 || return 1
    done
    for k in shuffle repeat status; do
        grep -qE "\"$k\":(\"[^\"]*\"|[^,}\"]*[,}])" $1 || return 1
    done
    return 0
}
zok() {
    sok $1 && grep -q '"volume":0[,}]' $1 && grep -q '"headsetVolume":0[,}]' $1
}
vol0() {
    s=$d/state.json
    t=$d/state.json.tmp
    rm -f $t
    if sok $s; then
        a=
        grep -q '"volume":' $s || a=',"volume":0'
        grep -q '"headsetVolume":' $s || a="$a,\"headsetVolume\":0"
        sed -e 's/"volume":[^,}]*/"volume":0/' -e 's/"headsetVolume":[^,}]*/"headsetVolume":0/' \
            -e "\$s/}[[:space:]]*\$/$a}/" $s > $t
    else
        echo '{"index":0,"position":0,"shuffle":false,"repeat":"off","status":"paused","queueRev":0,"volume":0,"headsetVolume":0}' > $t
    fi && chmod 644 $t && zok $t && sync && mv -f $t $s && sync || { rm -f $t; return 1; }
    zok $s
}
quit() {
    if [ $stopped = 1 ]; then
        if ! vol0; then
            r=${res:-the pin script ended early}
            [ "$r" != on ] || r="usbDebug reads on"
            put "$r; state.json does not read back volume and headsetVolume 0, so funeOS stays stopped and $l stays"
            return 0
        fi
        (umask 022 && /usr/bin/funeos.sh restart < /dev/null > /dev/null 2>&1)
    fi
    put "${res:-the pin script ended early}"
    rm -rf $l
    return 0
}
rm -f $o
if ! mkdir $l 2> /dev/null; then
    put "the unit lock $l is held by $(cat $l/owner 2> /dev/null)"
    exit 0
fi
trap quit EXIT
echo a105-install > $l/owner
if [ -e $b ] || [ -L $b ]; then
    res="settings.ini.pin is there from an earlier pin; put it back as settings.ini by hand, then run this again"
    exit 0
fi
if ! mine $d d || { [ -f $f ] && ! mine $f f; }; then
    res="settings.ini or $d is not root owned or is group or other writable: the launcher would not read it"
    exit 0
fi
(umask 022 && /usr/bin/funeos.sh stop < /dev/null > /dev/null 2>&1)
stopped=1
if [ -n "$(pidof funeos)" ]; then
    res="funeos still runs after the stop"
    exit 0
fi
had=0
if [ -e $f ]; then
    if ! [ -f $f ] || ! cat $f > /dev/null 2>&1; then
        res="settings.ini unreadable"
        exit 0
    fi
    if ! (cp -p $f $b && chmod 600 $b); then
        res="settings.ini not backed up"
        exit 0
    fi
    had=1
fi
if [ $had = 0 ]; then
    printf '%s\n' usbDebug=on setupDone=off > $f.tmp && chmod 644 $f.tmp && sync && mv -f $f.tmp $f && sync
elif grep -q '^cmd_usbdebug()' /usr/libexec/funeos-datafw 2> /dev/null; then
    (umask 022 && /usr/libexec/funeos-datafw usbdebug on < /dev/null > /dev/null 2>&1)
else
    cp -p $f $f.tmp && awk '!/^[[:space:]]*usbDebug[[:space:]]*=/' $b > $f.tmp && echo usbDebug=on >> $f.tmp && sync &&
        mv -f $f.tmp $f && sync
fi
rm -f $f.tmp
w=$(word)
if [ "$w" = on ]; then
    rm -f $b
    res=on
    exit 0
fi
if [ $had = 0 ]; then
    rm -f $f
    res="usbDebug reads ${w:-nothing} after the write, the new settings.ini removed"
elif mv -f $b $f && chmod 644 $f && sync; then
    res="usbDebug reads ${w:-nothing} after the write, settings.ini put back"
else
    res="usbDebug reads ${w:-nothing} after the write, settings.ini not put back, settings.ini.pin kept"
fi
EOF
    td=$(ash "$fserial" "umask 077; mktemp -d $td") || td=
    [[ $td =~ ^/tmp/a105-install\.[A-Za-z0-9]{6}$ ]] || die "mktemp -d on the unit gave ${td:-nothing}, want a /tmp/a105-install. dir; $1"
    timeout "$run_s" "$adb_bin" -s "$fserial" push "$tmp/pin.sh" "$td/pin.sh" > /dev/null 2>&1 ||
        { ash "$fserial" "rm -rf ${td:?}" > /dev/null || true; die "push of $td/pin.sh failed; $1"; }
    timeout "$run_s" "$adb_bin" -s "$fserial" shell "cd / && sh -c 'nohup setsid sh $td/pin.sh $td > /dev/null 2>&1 < /dev/null &'; sleep 1" > /dev/null 2>&1 || true
    end=$((SECONDS + wait_s))
    until [[ -n $w ]]; do
        ((SECONDS < end)) || {
            ash "$fserial" "rm -f ${td:?}/pin ${td:?}/pin.tmp ${td:?}/pin.sh" > /dev/null || true
            die "no usbDebug pin result from $td/pin in $wait_s s, $td kept as root's own 0700 dir while the pin may still run; $1"
        }
        sleep "$poll"
        w=$(ash "$fserial" "cat $td/pin 2> /dev/null") || w=
    done
    ash "$fserial" "rm -rf ${td:?}" > /dev/null || true
    [[ $w == on ]] || die "usbDebug pin: $w; $1"
    phase=pinned
    say "usbDebug=on in /data/funeos/settings.ini, read back on the unit"
}

cmd_push_upt() {
    check_images
    check_upt
    ((upt_signed)) || die "$upt seq 0 class release is unsigned, nothing to copy"
    locate funeos > /dev/null
    pin "no a105.upt copied"
    settle
}

cmd_install() {
    local at model p c s usum name proof tries funeos=0 bootb_done=0 bseq
    [[ -z $bootb_proof || -f $bootb_proof ]] || die "no $bootb_proof"
    check_images
    check_upt
    misc_zero=$tmp/misc-zero.img
    head -c 512 /dev/zero > "$misc_zero"
    if [[ -n $bootb_proof ]]; then
        [[ -f $bimg ]] || die "no $bimg"
        [[ -f $images/slot-b/verified.txt ]] || die "no $images/slot-b/verified.txt, run build/a105/fw.sh verify"
        isum[boot_b.img]=$(listed "$images/slot-b/verified.txt" boot_b.img)
        [[ -n ${isum[boot_b.img]} ]] || die "$images/slot-b/verified.txt has no boot_b.img"
        (cd "$images/slot-b" && md5sum -c --quiet verified.txt) ||
            die "$images/slot-b/verified.txt does not match $bimg"
        [[ -z $(listed "$images/verified.txt" boot_b.img) ]] ||
            die "$images/verified.txt lists boot_b.img, boot_b comes from slot-b only"
        [[ $(stat -c %s "$bimg") == "$bootb_bytes" ]] || die "$bimg is not $bootb_bytes bytes"
        proof="slot b ramdisk ${isum[boot_b.img]} proven on $serial"
        grep -qx "$proof" "$bootb_proof" || die "$bootb_proof has no line '$proof', boot_b stays as it is"
        bseq=$(rd_seq "$bimg") || bseq=none
        [[ $bseq =~ ^[0-9]+$ ]] || die "$bimg has no etc/funeos/seq in its ramdisk"
        [[ $bseq != 0 ]] || ((dev)) || die "$bimg is a dev boot_b (ramdisk seq 0): add --dev to write it"
        [[ $img_seq == 0 || $bseq != 0 ]] || die "a release image (seq $img_seq) with a dev boot_b.img (seq 0)"
    fi
    zero=$tmp/vbmeta-zero.img
    head -c "${part_bytes[vbmeta_a]}" /dev/zero > "$zero"
    for p in boot_a:boot.img dtbo_a:dtbo.img system_a:system.img vbmeta_a:vbmeta.img; do
        fits "${p%%:*}" "$images/${p#*:}"
    done
    at=$(locate stock funeos)
    [[ $at != funeos ]] || fune_seen
    if ((dry)); then
        model=icx1293_000
        if [[ $at == funeos ]]; then
            show "$adb_bin -s $fserial shell sed -n s/^ro.product.vendor.name=//p /vendor/build.prop    want $model"
        else
            adb_want "$serial" "getprop ro.product.vendor.name" "$model"
        fi
    elif [[ $at == funeos ]]; then
        model=$(ash "$fserial" 'sed -n "s/^ro.product.vendor.name=//p" /vendor/build.prop') || model=
    else
        model=$(ash "$serial" 'getprop ro.product.vendor.name') || model=
    fi
    [[ -n $model ]] || die "no model id read over adb"
    check_stock "$model"
    [[ $model != icx1293_004 ]] || die "model id $model takes dtbo-004.img, this tool flashes dtbo.img only"
    if [[ $at == stock ]]; then
        adb_want "$serial" "getprop ro.boot.slot_suffix" _b
        adb_want "$serial" "getprop ro.build.display.id" "$stock_build"
    elif ((!dry)); then
        c=$(ash "$fserial" 'cat /proc/cmdline') || c=
        s=$(slot_of "$c") || s=
        [[ $s == _a ]] || die "androidboot.slot_suffix in /proc/cmdline reads ${s:-nothing}, want _a"
    fi
    ((dry)) && say "from funeOS: $adb_bin -s $fserial shell cat /proc/cmdline    want androidboot.slot_suffix=_a"
    [[ $at != stock || $img_mark == 1 ]] ||
        die "boot.img testkey marker $img_mark: it boots with adb off unless settings.ini reads usbDebug=on, which only an install from funeOS can write"
    if [[ -n $bootb_proof ]]; then
        pull_bootb "$at" "$tmp/bootb-unit.img"
        if ((dry)); then
            say "the unit's boot_b must read one of the bootb md5s of $model in $stock_table"
        else
            usum=$(md5 "$tmp/bootb-unit.img")
            if [[ $usum == "${isum[boot_b.img]}" ]]; then
                kept_original "$model" || die "boot_b already holds boot_b.img, and $keep has no original boot_b of $serial to write back later"
                bootb_done=1
                say "boot_b already holds boot_b.img, no boot_b flash; the original is $bootb_src"
            elif name=$(bootb_name "$usum" "$model"); then
                bootb_pair "$tmp/bootb-unit.img" "$bimg" || die "boot_b.img is not built from the unit's boot_b ($name)"
                keep_original "$usum"
                say "the unit's boot_b is $name, kept as $bootb_src"
            elif kept_original "$model"; then
                same_kernel "$tmp/bootb-unit.img" "$bimg" ||
                    die "boot_b md5 $usum is a boot image with another kernel than boot_b.img, boot_b stays as it is"
                keep_copy "$usum" "$keep/boot_b-$serial-$usum.replaced.img"
                say "the unit's boot_b reads md5 $usum, not a known image, kept as $keep/boot_b-$serial-$usum.replaced.img; boot_b.img replaces it, the original is $bootb_src"
            else
                die "the unit's boot_b md5 $usum is not a boot_b source of $model and $keep has no original of $serial, boot_b stays as it is"
            fi
        fi
    fi
    release_bootb "$at"
    ((dry)) && [[ $at != funeos ]] && say "from funeOS: $adb_bin -s $fserial shell sh /tmp/a105-install.XXXXXX/pin.sh /tmp/a105-install.XXXXXX    usbDebug=on, read back"
    [[ $at != funeos ]] || pin "nothing flashed"
    misc_before "$at"
    ((dry)) && [[ $at != funeos ]] && say "from funeOS: $adb_bin -s $fserial shell 'funeos-abrefill bootloader && reboot'"
    enter "$at" clear
    want unlocked yes
    info product
    info current-slot
    info erase-block-size
    info slot-successful:a
    info slot-retry-count:a
    info slot-unbootable:a
    want slot-successful:b yes
    want slot-unbootable:b no
    for p in "${own_a[@]}"; do
        want_size "$p" "${part_bytes[$p]}"
    done
    [[ -z $bootb_proof ]] || want_size boot_b "$bootb_bytes"
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:funeos    no answer wants vbmeta flags 3, this is $vbflags"
    elif size funeos > /dev/null; then
        funeos=1
        say "funeos partition present: /data stays, no setup"
    else
        say "no funeos partition: the first boot runs setup"
    fi
    ((funeos || dry || vbflags == 3)) || die "no funeos partition: the first install takes the bring up vbmeta (flags 3), this one is flags $vbflags"
    allow=("${own_a[@]}")
    phase=zeroed
    flash vbmeta_a "$zero" "$(md5 "$zero")"
    flash dtbo_a "$images/dtbo.img" "${isum[dtbo.img]}"
    flash boot_a "$images/boot.img" "${isum[boot.img]}"
    flash system_a "$images/system.img" "${isum[system.img]}"
    flash vbmeta_a "$images/vbmeta.img" "${isum[vbmeta.img]}" written
    allow+=(misc)
    flash misc "$misc_zero" "$(md5 "$misc_zero")"
    activate a
    want slot-successful:b yes
    start_os funeos "Each failed boot of slot a costs a try, stock boots after 7."
    if ((dry)); then
        show "$adb_bin -s $fserial shell cat /proc/cmdline    want androidboot.slot_suffix=_a gpt_disk=mmcblk2 rootfstype=squashfs"
    else
        c=$(ash "$fserial" 'cat /proc/cmdline') || c=
        s=$(slot_of "$c") || s=
        [[ $s == _a ]] || die "androidboot.slot_suffix in /proc/cmdline reads ${s:-nothing}, want _a"
        for p in gpt_disk=mmcblk2 rootfstype=squashfs; do
            [[ " $c " == *" $p "* ]] || die "/proc/cmdline has no $p"
        done
        say "funeOS up on slot a as $fserial, mode $(ash "$fserial" 'cat /tmp/funeos/funeos.mode 2> /dev/null' || true)"
    fi
    [[ -n $bootb_proof ]] || { settle; return 0; }
    if ((!bootb_done)); then
        say "slot a booted, boot_b next"
        enter funeos
        want current-slot a
        if ((dry)); then
            show "$fb_bin -s $serial getvar slot-retry-count:a    want at least 3"
        else
            tries=$(var slot-retry-count:a) || tries=
            [[ $tries =~ ^[0-9]+$ ]] || stop "getvar slot-retry-count:a reads ${tries:-nothing}"
            ((tries >= 3)) || stop "slot a has $tries tries left, want at least 3 before the boot_b flash"
            say "slot a has $tries tries left"
        fi
        want_size boot_b "$bootb_bytes"
        allow=(boot_b)
        phase=bootb
        flash boot_b "$bimg" "${isum[boot_b.img]}" bootb-written
        start_os funeos "boot_b was written and not read back. The original boot_b is $bootb_src."
    fi
    pull_bootb funeos "$tmp/bootb-new.img"
    if ((!dry)); then
        usum=$(md5 "$tmp/bootb-new.img")
        [[ $usum == "${isum[boot_b.img]}" ]] ||
            die "boot_b reads md5 $usum, want ${isum[boot_b.img]}. Write the original back: --way-back --boot-b-back $bootb_src"
        say "boot_b reads back as boot_b.img (${isum[boot_b.img]}), the original is kept as $bootb_src"
    fi
    settle
}

cmd_way_back() {
    local at split=1
    [[ -z $bootb_back ]] || bootb_back_check
    at=$(locate fastboot funeos)
    [[ $at != funeos ]] || fune_seen
    enter "$at"
    want unlocked yes
    info current-slot
    want slot-unbootable:b no
    if [[ -n $bootb_back ]]; then
        want_size boot_b "$bootb_bytes"
        allow=(boot_b)
        phase=bootb
        flash boot_b "$bootb_back" "$bsum" bootb-written
    fi
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:funeos    a size: stock formats its userdata, no adb wait"
    elif ! size funeos > /dev/null; then
        split=0
    fi
    activate b
    if ((split)); then
        leave
        ((dry)) || say "the unit left fastboot for stock on slot b, the funeos partition untouched"
    else
        start_os stock "Stock may stop at a recovery wipe prompt: confirm it on the unit."
        ((dry)) || say "stock up on slot b as $serial"
    fi
}

gpt_entries() {
    python3 - "$1" "$2" <<'EOF'
import struct, sys, zlib
path, table = sys.argv[1], [l.split() for l in open(sys.argv[2])]
d = open(path, "rb").read()
if len(d) != 34 * 512:
    sys.exit(f"{path}: {len(d)} bytes, want {34 * 512}")
if d[510:512] != b"\x55\xaa" or d[450] != 0xEE:
    sys.exit(f"{path}: no protective MBR")
h = d[512:1024]
sig, rev, hsize, hcrc = struct.unpack_from("<8sIII", h, 0)
my, alt, first, last = struct.unpack_from("<QQQQ", h, 24)
elba, n, esize, ecrc = struct.unpack_from("<QIII", h, 72)
if sig != b"EFI PART" or hsize != 92:
    sys.exit(f"{path}: no GPT header at LBA 1")
if zlib.crc32(h[:16] + b"\0\0\0\0" + h[20:hsize]) != hcrc:
    sys.exit(f"{path}: header CRC")
if my != 1 or elba != 2 or n != 128 or esize != 128:
    sys.exit(f"{path}: my_lba {my}, entries at {elba}, {n} of {esize} bytes")
e = d[1024:1024 + n * esize]
if zlib.crc32(e) != ecrc:
    sys.exit(f"{path}: entry CRC")
for i in range(n):
    t, u, lo, hi = struct.unpack_from("<16s16sQQ", e, i * esize)
    name = e[i * esize + 56:i * esize + 128].decode("utf-16-le").rstrip("\0")
    if i >= len(table):
        if t != b"\0" * 16:
            sys.exit(f"{path}: entry {i + 1} is used, the original table has {len(table)}")
        continue
    want, start, count = table[i][0], int(table[i][1]), int(table[i][2])
    if name != want:
        sys.exit(f"{path}: entry {i + 1} is {name!r}, want {want}")
    if lo != start:
        sys.exit(f"{path}: entry {i + 1} {name} starts at {lo}, want {start}")
    if hi < lo or lo < first or hi > last:
        sys.exit(f"{path}: entry {i + 1} {name} range {lo} to {hi}")
    if name != "userdata" and hi - lo + 1 != count:
        sys.exit(f"{path}: entry {i + 1} {name} is {hi - lo + 1} sectors, want {count}")
    print(name, (hi - lo + 1) * 512, hi)
EOF
}

cmd_unsplit() {
    local at name bytes end have a m last gsum match=
    [[ -f $gpt ]] || die "no $gpt"
    cp "$gpt" "$tmp/gpt.img"
    gsum=$(md5 "$tmp/gpt.img")
    grep -q '^[^ ]* part ' "$stock_table" || die "no part rows in $stock_table"
    while read -r m; do
        awk -v m="$m" '$1 == m && $2 == "part" {print $3, $4, $5}' "$stock_table" > "$tmp/layout"
        if gpt_entries "$tmp/gpt.img" "$tmp/layout" > "$tmp/entries" 2> "$tmp/why"; then
            match=$m
            break
        fi
    done < <(awk '$2 == "part" {print $1}' "$stock_table" | sort -u)
    [[ -n $match ]] || die "$(cat "$tmp/why"), $gpt refused"
    say "$gpt: the 28 entry $match layout, md5 $gsum"
    zero_head=$tmp/userdata-head.img
    head -c "$head_bytes" /dev/zero > "$zero_head"
    at=$(locate fastboot stock funeos)
    [[ $at != funeos ]] || fune_seen
    enter "$at"
    want unlocked yes
    info current-slot
    end=$(awk '$1 == "userdata" {print $3}' "$tmp/entries")
    bytes=$(awk '$1 == "userdata" {print $2}' "$tmp/entries")
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:all    want at least $(((end + 35) * 512)) (userdata ends at $end)"
    else
        have=$(size all) || die "getvar partition-size:all gives no size"
        last=$((have / 512 - 34))
        ((end <= last)) || die "$gpt userdata ends at $end, the disk's last usable sector is $last"
    fi
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:funeos    want a size"
    elif ! size funeos > /dev/null; then
        want_size userdata "$bytes"
        again=1
        say "no funeos partition, userdata at the size of $gpt: this writes the same table again, the userdata head is kept"
    fi
    while read -r name have _; do
        [[ $name == userdata ]] && continue
        want_size "$name" "$have"
    done < "$tmp/entries"
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:userdata    want at most $bytes"
    else
        have=$(size userdata) || die "getvar partition-size:userdata gives no size"
        ((have <= bytes)) || die "userdata $have bytes is above the original userdata $bytes"
    fi
    ((again)) || say "this erases the funeos partition (funeOS data) and the Android userdata"
    if ((!dry)); then
        read -r -p "a105-install: type erase to go on: " a || a=
        [[ $a == erase ]] || die "not confirmed, nothing written"
    fi
    allow=(userdata gpt)
    if ((!again)); then
        phase=zerohead
        flash userdata "$zero_head" "$(md5 "$zero_head")"
    fi
    phase=gpt
    flash gpt "$tmp/gpt.img" "$gsum"
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:funeos    want no answer"
        want_size userdata "$bytes"
    else
        ! size funeos > /dev/null || stop "funeos still listed after flash gpt"
        have=$(size userdata) || stop "getvar partition-size:userdata gives no size after flash gpt"
        [[ $have == "$bytes" ]] || stop "partition-size:userdata reads $have after flash gpt, want $bytes"
    fi
    activate b
    leave
    ((dry)) || say "the unit left fastboot for stock on slot b with one userdata"
}

cmd_restore() {
    local at p f want dev
    for f in host-md5.txt device-md5.txt; do
        [[ -f $backup/$f ]] || die "no $backup/$f"
    done
    declare -A sum
    for p in "${slot_a[@]}"; do
        f=$backup/$p.img
        [[ -f $f ]] || die "no $f"
        want=$(listed "$backup/host-md5.txt" "./$p.img")
        dev=$(awk -v f="$p" '$2 == f {print $1}' "$backup/device-md5.txt")
        [[ -n $want && $want == "$dev" ]] || die "$p: host-md5.txt ${want:-none}, device-md5.txt ${dev:-none}"
        [[ $(md5 "$f") == "$want" ]] || die "$f md5 $(md5 "$f"), want $want"
        sum[$p]=$want
    done
    say "backup $backup: ${slot_a[*]} md5 as read on the unit"
    [[ -z $bootb_back ]] || bootb_back_check
    zero=$tmp/vbmeta-zero.img
    head -c "$(stat -c %s "$backup/vbmeta_a.img")" /dev/zero > "$zero"
    at=$(locate fastboot stock)
    enter "$at"
    want unlocked yes
    want current-slot b
    want slot-unbootable:b no
    if ((dry)); then
        show "$fb_bin -s $serial getvar partition-size:funeos    want no answer, else run the way back or --unsplit first"
    elif size funeos > /dev/null; then
        die "a funeos partition exists, run the way back or --unsplit first"
    fi
    for p in "${slot_a[@]}"; do
        want_size "$p" "$(stat -c %s "$backup/$p.img")"
    done
    [[ -z $bootb_back ]] || want_size boot_b "$bootb_bytes"
    allow=("${slot_a[@]}")
    phase=zeroed
    flash vbmeta_a "$zero" "$(md5 "$zero")"
    for p in dtbo_a m4_os_a vendor_a boot_a system_a; do
        flash "$p" "$backup/$p.img" "${sum[$p]}"
    done
    flash vbmeta_a "$backup/vbmeta_a.img" "${sum[vbmeta_a]}" written
    if [[ -n $bootb_back ]]; then
        allow+=(boot_b)
        phase=bootb
        flash boot_b "$bootb_back" "$bsum" bootb-written
        activate b
    fi
    start_os stock "Slot b stays active."
    ((dry)) || say "slot a holds the backup, stock up on slot b"
}

cmd_unlock() {
    cat <<EOF
Unlock. It wipes the Android userdata and all of misc, run each step by hand:
1. On the unit: Settings > About, tap Build number 7 times. Developer options: OEM unlocking on, USB debugging on.
2. $adb_bin -s $serial shell getprop sys.oem_unlock_allowed     reads 1
3. $adb_bin -s $serial reboot bootloader
4. $fb_bin -s $serial getvar unlocked                         reads no
5. $fb_bin -s $serial oem unlock                              about 80 s, no confirm on the unit
6. $fb_bin -s $serial getvar unlocked                         reads yes
7. $fb_bin -s $serial --set-active=b, then $fb_bin -s $serial reboot
8. Stock may stop in recovery asking for a wipe: confirm it. Turn USB debugging on again.
Never run fastboot flashing lock while a slot holds a funeOS vbmeta. An unlock or relock wipes userdata and all of
misc (A/B data back to slot a first), never the funeos partition.
EOF
}

main() {
    while (($#)); do
        case $1 in
            -s) serial=${2:-}; shift 2 || usage ;;
            --dry-run) dry=1; shift ;;
            --dry-run=*)
                dry=1 dry_at=${1#--dry-run=}
                [[ $dry_at == stock || $dry_at == funeos || $dry_at == fastboot ]] ||
                    die "--dry-run=$dry_at: the state is stock, funeos or fastboot"
                shift
                ;;
            --way-back) mode=way_back; shift ;;
            --unsplit) mode=unsplit; gpt=${2:-}; shift 2 || usage ;;
            --restore) mode=restore; shift ;;
            --unlock) mode=unlock; shift ;;
            --boot-b) bootb_proof=${2:-}; shift 2 || usage ;;
            --boot-b-back) bootb_back=${2:-}; shift 2 || usage ;;
            --dev) dev=1; shift ;;
            --keep-dev-boot-b) keep_dev=1; shift ;;
            --push-upt) mode=push_upt; shift ;;
            *) usage ;;
        esac
    done
    if [[ $serial =~ ^(fune|funeos)_a105_[0-9A-Za-z]{4}$ ]]; then
        fserial=$serial
        serial=
    else
        [[ $serial =~ ^[0-9a-zA-Z]{8,}$ ]] || usage
        fserial=fune_a105_${serial: -4}
    fi
    fnew=fune_a105_${fserial: -4} fold=funeos_a105_${fserial: -4}
    [[ $mode != unsplit || -n $gpt ]] || usage
    [[ -z $bootb_proof || $mode == install ]] || usage
    ((!dev)) || [[ -n $bootb_proof ]] || usage
    ((!keep_dev)) || [[ $mode == install ]] || usage
    [[ -z $bootb_back || $mode == way_back || $mode == restore ]] || usage
    if [[ -z $serial ]] && ((dry)); then
        die "a dry run takes the stock serial from $fb_bin devices, not $fserial"
    fi
    if [[ -z $serial && $mode == unlock ]]; then
        die "--unlock takes the stock serial from $fb_bin devices, not $fserial"
    fi
    if [[ $mode == unlock ]]; then
        cmd_unlock
        return
    fi
    ((dry)) || command -v "$fb_bin" > /dev/null || die "no $fb_bin"
    ((dry)) || command -v "$adb_bin" > /dev/null || die "no $adb_bin"
    if [[ -z $serial ]]; then
        fune_seen
        serial=$(stock_serial "$fserial") ||
            die "no androidboot.serialno ending in ${fserial: -4} from $fserial over adb, pass the stock serial from $fb_bin devices"
        say "$fserial is $serial"
    fi
    tmp=$(mktemp -d)
    trap 'rm -rf "${tmp:?}"' EXIT
    "cmd_$mode"
    if ((dry)); then
        say "${mode//_/ } dry run done"
    else
        say "${mode//_/ } done"
    fi
}

[[ ${BASH_SOURCE[0]} != "$0" ]] || main "$@"
