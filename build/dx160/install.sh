#!/usr/bin/env bash
set -euo pipefail
umask 077

repo=$(cd "$(dirname "$0")/../.." && pwd)
adb_bin=${FUNEOS_ADB:-adb}
rk=${FUNEOS_RKDEV:-rkdeveloptool}
e2dump=${FUNEOS_DUMPE2FS:-dumpe2fs}
backup=${FUNEOS_DX160_BACKUP:-}
dump=${backup:+$backup/dx160-emmc.img}
cardhome=${FUNEOS_DX160_CARD:-}
heldx=${FUNEOS_DX160_HELD:-}
run=${FUNEOS_DX160_RUN:-}
images=${FUNEOS_DX160_IMAGES:-}
bootok=${FUNEOS_DX160_BOOT_MD5:-}
dataok=${FUNEOS_DX160_DATA:-}
upt=${FUNEOS_DX160_UPT:-}
upath=${FUNEOS_DX160_USB:-}
serial=
bk=
run_s=60
loader_s=90
boot_s=240
fune_s=180
long_s=3600
rec_bytes=42774528
rec_sha1=0607e1d3a878251f793a6765819f84de410b570c
boot_md5=f0515c4f8f7fe07a105897683a5b060a
resource_md5=2e64322781ded38bdce7d619083363dc
empty_md5=d41d8cd98f00b204e9800998ecf8427e
emmc_sectors=61071360
usb_sys=/sys/bus/usb/devices
rk_vid=2207
rk_pid=330a
c_rockusb=10
c_funeos=11
c_card=12
c_written=13
c_unknown=14
cuts=(parameter boot recovery backup system cache misc resource)
dry=0
verb=
undo=
rooted=0
vol=
cardpart=
stopped=
wrote=
loc=
took=0
cbytes=
cvid=
cvu=
dmd5=
pushed=0
rebooted=0
bstart=
urows=
pnames=()
declare -A plba=([parameter]=0) pcnt=([parameter]=8192)

usage() {
    cat >&2 <<EOF
usage: build/dx160/install.sh parts
       build/dx160/install.sh -s <serial> reads|card|loader|android|back|system|commit|data|boot-back
       build/dx160/install.sh -s <serial> proof backup|cache
       build/dx160/install.sh -s <serial> oneshot boot.img
       build/dx160/install.sh -s <serial> dev [boot] [system] [data] [resource]
       build/dx160/install.sh dry <verb> [<args>]
<serial> is the unit's Android serial (adb devices). The unit verbs need \$FUNEOS_DX160_USB, the unit's usb path as
adb devices -l shows it after usb: (BUS-PORT or BUS-PORT.PORT, such as 5-3.1.4), and refuse without it or with
another form. funeOS adb is the one adb devices -l line at that path, a fune_dx160_ device, addressed as usb:<path>,
never by its serial, which two units can share. The recovery menu's adb is the same line with a funemenu_dx160_ device.
Android and recovery adb count only at that path, and rockusb only
while $usb_sys/<path> reads idVendor $rk_vid and idProduct $rk_pid and rkdeveloptool ld lists one Loader.
parts cuts the parameter block (LBA 0 to 8191), boot, recovery, backup, system, cache, misc and resource from
\$FUNEOS_DX160_BACKUP/dx160-emmc.img (the eMMC from LBA 0, only read) into \$FUNEOS_DX160_PARTS (default
\$FUNEOS_WORK/dx160-stock/dx160/parts), once, with md5.txt, dumpe2fs -h of the cache and system cuts and the stock
recovery ramdisk's rc, prop and fstab files in recovery-rd/. userdata, the parameter block's grow entry, ends at the
eMMC's $emmc_sectors sectors. back cuts userdata, and back and dev resource cut resource into a parts dir made without
it, from the same dump when they need it, each md5 added to md5.txt.
reads: boot, system and misc md5 against the cuts, the recovery SHA1, partition uevents, mmcblk types, card mounts,
NLS symbols, power supplies and loop devices, on Android with adb root, into <run dir>/reads.txt.
card: the card image into \$FUNEOS_DX160_CARD (dir 700) as dx160-card-<date>.img, md5 equal to the unit's.
loader: rockusb from Android, recovery, funeOS or recovery menu adb, the parameter block read equal to the cut.
android: rd 1 from rockusb, then Android up.
proof: a partition read in loader mode and written back as read, then Android up.
back: backup, cache (cache-live.img from proof cache, else the cut), misc when it differs, userdata (the dump's) when
install.txt holds a funeOS data write since the last back, resource (the cut), then boot, then Android up. After back
no verb installs funeOS again until a new install path lands.
system: from Android, system.img to backup in loader mode, then Android up with its boot and system as the cuts. It
writes no /data: funeOS's /data is userdata, Android's own /data until commit.
oneshot: on Android, boot.img of \$FUNEOS_DX160_IMAGES dd'd to recovery and booted once by adb reboot recovery, after
backup read equal to the backup cut (zeros) over the length of system.img; then rockusb more than 8 s after the
reboot, and Android up with the funeos-early up, system and loader lines in the previous boot's pstore. It records the
boot.img and system.img md5s in parts/install.txt. oneshot data refuses: Android holds userdata as its /data.
commit: only in the rockusb session dev reached from a oneshot boot, for the boot.img it booted, once: boot.img to
boot, the recovery cut to recovery, then funeOS adb from boot and mapkeep.sh --promote image.
dev: from funeOS through rcK to rockusb; with no image it stops there for commit, else after commit it writes the
named images (data, then system, then resource, then boot), after data the whole misc as zeros when a byte of it is
not zero, each read back, then funeOS adb; a failure in this run's rockusb with nothing, userdata or misc written runs
rd 1 back to funeOS. With images but data it also starts from the recovery menu. data is dev data: a fresh data.img to
userdata, once the unit's userdata partition reads as the parameter cut and the eMMC give. boot needs
\$FUNEOS_DX160_BOOT_MD5 equal to boot.img's md5, data needs \$FUNEOS_DX160_DATA equal to the running boot's
/proc/sys/kernel/random/boot_id. A system write keeps /data and with it the launcher's crash count for the same build;
another build or a data write clears it.
resource is the unit's own resource with logo.bmp and logo_kernel.bmp the BMP of the logo row of
build/dx160/kernel.txt (build/dx160/logo.bmp.gz by build/dx160/rsce.py logo, tried on the resource cut before the
loader step). Before any write, dev boot reads the unit's boot, equal to the last boot install.txt records, and keeps
it as parts/boot-prev.img (600). A unit the installer or a card update wrote reads the boot of that release instead:
\$FUNEOS_DX160_UPT names its dx160.upt, whose funeos rows of its own seq give the boot's length and sha256, and
install.txt gets an installer line with the boot's md5. dev resource reads the unit's resource, equal to the last
resource install.txt records or, with none, the cut, and keeps it as parts/resource-prev.img (600); back removes both,
commit boot-prev.img.
boot-back: from rockusb (or funeOS, recovery menu or recovery adb, through the loader), after commit: misc from its cut
when it differs, then each image kept, parts/resource-prev.img to resource and parts/boot-prev.img to boot, then funeOS
adb; it ends class $c_funeos, or $c_rockusb when the boot misses to rockusb again. Started on funeOS and stopped before
any write, it boots funeOS again.
system, oneshot and back run only after proof backup and proof cache passed.
dry prints the rkdeveloptool rl and wl of a verb with LBA and count from the parameter cut, and dev resource's rsce.py
patch. dry usb prints the funeOS adb target taken from a fixed adb devices -l text with one serial at several paths:
for a path with one line, a prefix path, a line in another state, two lines at one path, no line, the recovery menu, the
usb: form and no path; then the rockusb pin.
The unit verbs run the executable \$FUNEOS_DX160_HELD under timeout 60 before each change of the unit's state and stop
unless it exits 0; without it they refuse. Run dir: \$FUNEOS_DX160_RUN (default \$FUNEOS_WORK/dx160-runs/<verb>-<time>).
Images: \$FUNEOS_DX160_IMAGES (default \$FUNEOS_WORK/out/dx160), each against verified.txt, which build/dx160/fw.sh
verify writes last.
No parts, card or run dir under the backup dir. A unit verb ends with the line "dx160-install: end class <n>: <state>"
and exits <n>: 0 Android up with its end steps done, $c_rockusb rockusb, $c_funeos funeOS adb, $c_card the card volume left
unmounted, $c_written Android up after a write whose check failed, $c_unknown any other state.
Tools: \$FUNEOS_ADB (default adb), \$FUNEOS_RKDEV (default rkdeveloptool), \$FUNEOS_DUMPE2FS (default dumpe2fs).
EOF
    exit 2
}

say() {
    echo "dx160-install: $*"
}

die() {
    echo "dx160-install: $*" >&2
    exit 1
}

show() {
    echo "  $*"
}

md5() {
    md5sum < "$1" | cut -c1-32
}

listed() {
    awk -v f="$2" '$2 == f || $2 == "*" f {print $1}' "$1"
}

outside() {
    local p
    [[ -n $bk ]] || return 0
    p=$(realpath -m -- "$1")
    [[ $p != "$bk" && $p != "$bk"/* ]] || die "$2 $1 is under the backup dir $bk"
    return 0
}

mtd_table() {
    python3 - "$1" <<'EOF'
import re, struct, sys
path = sys.argv[1]
d = open(path, "rb").read(8192 * 512)
if len(d) != 8192 * 512 or d[:4] != b"PARM":
    sys.exit(f"{path}: no PARM block in the first 8192 sectors")
n = struct.unpack_from("<I", d, 4)[0]
m = re.search(rb"mtdparts=[^:\s]+:(\S+)", d[8:8 + n]) if n <= len(d) - 8 else None
if not m:
    sys.exit(f"{path}: no mtdparts in the parameter block")
end, seen, grow = 8192, set(), False
for e in m.group(1).decode().split(","):
    p = re.fullmatch(r"(-|0x[0-9a-fA-F]+)@(0x[0-9a-fA-F]+)\(([a-z_]+)(?::[a-z]+)?\)", e)
    if not p:
        sys.exit(f"{path}: mtdparts entry {e!r}")
    name, lba = p.group(3), int(p.group(2), 16)
    size = None if p.group(1) == "-" else int(p.group(1), 16)
    if name == "parameter":
        if (lba, size) != (0, 8192):
            sys.exit(f"{path}: parameter {e!r}, want 0x2000@0x0")
        continue
    if grow or lba < end or name in seen:
        sys.exit(f"{path}: {name} at {lba:#x} overlaps, repeats or follows a grow entry")
    seen.add(name)
    print(name, lba, "-" if size is None else size)
    grow = size is None
    end = lba + (size or 0)
EOF
}

mtd_load() {
    local t n l c
    t=$(mtd_table "$1") || die "the parameter block of $1 refused"
    pnames=(parameter)
    while read -r n l c; do
        pnames+=("$n")
        plba[$n]=$l
        pcnt[$n]=$c
    done <<< "$t"
    [[ ${pcnt[userdata]:-} == - ]] && ((plba[userdata] < emmc_sectors - 8192)) ||
        die "the parameter block of $1 has no userdata grow entry before the eMMC's end"
    pcnt[userdata]=$((emmc_sectors - 8192 - plba[userdata]))
    for n in "${cuts[@]}"; do
        [[ ${pcnt[$n]:-} =~ ^[0-9]+$ ]] || die "the parameter block of $1 has no $n with a size"
    done
    return 0
}

table() {
    local want
    [[ -f $parts/md5.txt ]] || die "no $parts/md5.txt, run parts"
    want=$(listed "$parts/md5.txt" parameter.img)
    [[ -n $want && -f $parts/parameter.img && $(md5 "$parts/parameter.img") == "$want" ]] ||
        die "$parts/parameter.img is not md5 ${want:-listed} in $parts/md5.txt"
    mtd_load "$parts/parameter.img"
    return 0
}

cut_part() {
    local f=$parts/$1.img
    dd if="$dump" of="$f" bs=4194304 iflag=skip_bytes,count_bytes skip=$((plba[$1] * 512)) count=$((pcnt[$1] * 512)) conv=sparse status=none &&
        [[ $(stat -c %s "$f") == $((pcnt[$1] * 512)) ]] || die "the cut of $1 from $dump failed"
    return 0
}

dump_check() {
    local n
    [[ -n $dump && -f $dump ]] || die "no FUNEOS_DX160_BACKUP/dx160-emmc.img"
    n=$(stat -c %s "$dump")
    [[ $n == $(((emmc_sectors - 8192) * 512)) ]] || die "$dump is $n bytes, the eMMC from LBA 0 is $(((emmc_sectors - 8192) * 512))"
    return 0
}

room() {
    local avail
    avail=$(df -B1 --output=avail "$1") || die "df of $1 failed"
    avail=${avail##*$'\n'}
    avail=${avail// /}
    [[ $avail =~ ^[0-9]+$ ]] && ((avail >= $2)) || die "$1 has ${avail:-unread} bytes free, $3 wants $2"
    return 0
}

cut_check() {
    local f=$parts/$1.img want
    want=$(listed "$parts/md5.txt" "$1.img")
    if [[ -z $want && ($1 == userdata || $1 == resource) ]]; then
        dump_check
        [[ $(head -c 4194304 "$dump" | md5sum | cut -c1-32) == "$(listed "$parts/md5.txt" parameter.img)" ]] ||
            die "$dump starts with another parameter block than $parts/parameter.img, $1 not cut from it"
        room "$parts" $((pcnt[$1] * 512)) "the $1 cut"
        show "$1.img: ${pcnt[$1]} sectors from LBA ${plba[$1]} of $dump"
        cut_part "$1"
        want=$(md5 "$f")
        [[ $1 != resource || $want == "$resource_md5" ]] ||
            die "the resource cut reads md5 $want, the unit's resource is $resource_md5"
        echo "$want  $1.img" >> "$parts/md5.txt"
        say "$1 cut from $dump, md5 $want, in $parts/md5.txt"
        return 0
    fi
    [[ -n $want ]] || die "$parts/md5.txt has no $1.img"
    [[ -f $f && $(md5 "$f") == "$want" ]] && return 0
    [[ -n $dump && -f $dump ]] || die "$f is missing or not md5 $want, and no FUNEOS_DX160_BACKUP dump to cut it again from"
    say "$f is missing or not md5 $want, cut again from $dump"
    cut_part "$1"
    [[ $(md5 "$f") == "$want" ]] || die "$1 cut again from $dump reads md5 $(md5 "$f"), want $want"
    return 0
}

e2_id() {
    local u b
    u=$(sed -n 's/^Filesystem UUID:[[:space:]]*//p' "$1")
    b=$(sed -n 's/^Block count:[[:space:]]*//p' "$1")
    [[ $u =~ ^[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}$ && $b =~ ^[0-9]+$ ]] || return 1
    echo "$u $b"
    return 0
}

rd_read() {
    python3 - "$1" "$2" <<'EOF'
import gzip, os, struct, sys
img, out = sys.argv[1:3]
d = open(img, "rb").read()
if d[:8] != b"ANDROID!":
    sys.exit(f"{img}: no ANDROID! magic")
ksz, rsz, page = struct.unpack_from("<I", d, 8)[0], struct.unpack_from("<I", d, 16)[0], struct.unpack_from("<I", d, 36)[0]
at = page + -(-ksz // page) * page
blob = gzip.decompress(d[at:at + rsz])
names = []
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
    names.append(f"{v[1]:06o} {v[6]:8d} {name}")
    keep = "/" not in name and (name.endswith(".rc") or name in ("default.prop", "prop.default") or name.startswith("fstab.")) or name == "etc/recovery.fstab"
    if keep and v[1] & 0o170000 == 0o100000:
        open(os.path.join(out, os.path.basename(name)), "wb").write(data)
open(os.path.join(out, "list.txt"), "w").write("\n".join(names) + "\n")
EOF
}

ash() {
    local out
    out=$(timeout "${3:-$run_s}" "$adb_bin" -s "$1" shell "$2" < /dev/null) || return "$?"
    printf '%s\n' "${out//$'\r'/}"
    return 0
}

held() {
    timeout 60 "$heldx" < /dev/null > /dev/null 2>&1 && return 0
    say "$heldx reads the unit as not held"
    return 1
}

rk_at() {
    local v p d=$usb_sys/$upath
    [[ -n $upath ]] || return 1
    v=$(cat "$d/idVendor" 2> /dev/null) || return 1
    p=$(cat "$d/idProduct" 2> /dev/null) || return 1
    [[ $v == "$rk_vid" && $p == "$rk_pid" ]] || return 1
    return 0
}

rk_loc() {
    local l m
    rk_at || return 1
    l=$(timeout "$run_s" "$rk" ld 2> /dev/null) || true
    [[ $(grep -c 'DevNo=' <<< "$l") == 1 && $l == *Loader* && $l =~ LocationID=([0-9A-Fa-f]+) ]] || return 1
    m=${BASH_REMATCH[1]}
    rk_at || return 1
    echo "$m"
    return 0
}

same_loader() {
    local l
    l=$(rk_loc) || l=
    [[ -n $loc && $l == "$loc" ]] && return 0
    say "rockusb at usb:$upath reads LocationID ${l:-none}, this run's is ${loc:-unset}"
    return 1
}

where() {
    local d l s t e=0
    d=$(timeout "$run_s" "$adb_bin" devices -l < /dev/null 2> /dev/null) || d=
    while IFS= read -r l; do
        read -r s t _ <<< "$l"
        [[ $s == "$serial" ]] || continue
        if [[ " $l " != *" usb:$upath "* ]]; then
            e=1
            continue
        fi
        case $t in
            device) echo android ;;
            recovery) echo recovery ;;
            no) echo adb-no-permissions ;;
            *) echo "adb-$t" ;;
        esac
        return 0
    done <<< "$d"
    if fune_pick "$d" > /dev/null; then
        echo funeos
    elif fune_pick "$d" funemenu > /dev/null; then
        echo menu
    elif rk_loc > /dev/null; then
        echo loader
    elif ((e)); then
        echo adb-elsewhere
    else
        echo none
    fi
    return 0
}

found() {
    local end=$((SECONDS + run_s)) at
    while :; do
        at=$(where)
        case $at in
            android | recovery | funeos | menu | loader)
                echo "$at"
                return 0
                ;;
        esac
        if ((SECONDS >= end)); then
            echo "$at"
            return 1
        fi
        sleep 2
    done
}

images_check() {
    local f want
    [[ -f $images/verified.txt ]] || die "no $images/verified.txt, run build/dx160/fw.sh verify"
    for f in "$@"; do
        want=$(listed "$images/verified.txt" "$f")
        [[ -n $want && -f $images/$f && $(md5 "$images/$f") == "$want" ]] ||
            die "$images/$f is not md5 ${want:-listed} in $images/verified.txt"
    done
    return 0
}

ud_written() {
    awk '$1 == "back" {d = 0} $1 == "userdata" || $1 == "installer" {d = 1} $1 == "dev" || $1 == "data" {for (i = 2; i <= NF - 3; i++) if ($i == "data") d = 1}
        END {exit !d}' "$parts/install.txt" 2> /dev/null
}

ud_check() {
    local got want=$((plba[userdata] + 8192))" ${pcnt[userdata]}"
    got=$("$1" "$2" 'for u in /sys/class/block/mmcblk1p*/uevent; do grep -qx PARTNAME=userdata "$u" && echo "$(cat "${u%/uevent}/start") $(cat "${u%/uevent}/size")"; done; true') ||
        die "the userdata partition did not read over adb"
    [[ $got == "$want" ]] ||
        die "the unit's userdata partition reads ${got:-none} (start and size in sectors), the parameter cut and the eMMC give $want"
    say "userdata partition start and size $want sectors, as the parameter cut and the eMMC give"
    return 0
}

proved() {
    grep -q '^backup pass ' "$parts/proof.txt" 2> /dev/null && grep -q '^cache pass ' "$parts/proof.txt" ||
        die "$verb runs only after proof backup and proof cache passed ($parts/proof.txt)"
    return 0
}

record() {
    echo "$* $(date '+%F %T') ${run##*/}" >> "$parts/install.txt"
}

boot_last() {
    awk '$1 == "back" {m = ""}
        $1 == "commit" || $1 == "dev" || $1 == "boot-back" || $1 == "installer" {
            for (i = 2; i < NF; i++)
                if ($i == "boot.img" || $i == "boot-prev.img") m = $(i + 1)
        }
        END {print m}' "$parts/install.txt" 2> /dev/null
}

resource_last() {
    awk '$1 == "back" {m = ""}
        $1 == "dev" || $1 == "boot-back" || $1 == "resource" {
            for (i = 2; i < NF; i++)
                if ($i == "resource.img" || $i == "resource-prev.img") m = $(i + 1)
        }
        END {print m}' "$parts/install.txt" 2> /dev/null
}

committed() {
    [[ $(awk '$1 == "commit" || $1 == "back" {l = $1} END {print l}' "$parts/install.txt" 2> /dev/null) == commit ]]
}

usb_form() {
    if [[ -z $upath ]]; then
        echo "no FUNEOS_DX160_USB, the unit's usb path (BUS-PORT or BUS-PORT.PORT, such as 5-3.1.4)"
    elif [[ ! $upath =~ ^[0-9]+-[0-9]+(\.[0-9]+)*$ ]]; then
        echo "FUNEOS_DX160_USB '$upath' is no usb path: BUS-PORT or BUS-PORT.PORT without usb:, such as 5-3.1.4"
    fi
    return 0
}

fune_pick() {
    local l s t n=0 f=
    [[ -n $upath ]] || return 1
    while IFS= read -r l; do
        [[ " $l " == *" usb:$upath "* ]] || continue
        n=$((n + 1))
        read -r s t _ <<< "$l"
        if [[ $s == "${2:-fune}"_dx160_* && $t == device ]]; then
            f=$s
        fi
    done <<< "$1"
    [[ $n == 1 && -n $f ]] || return 1
    echo "usb:$upath"
    return 0
}

fune_serial() {
    local d
    d=$(timeout "$run_s" "$adb_bin" devices -l < /dev/null 2> /dev/null) || return 1
    fune_pick "$d" || return 1
    return 0
}

android_up() {
    [[ $(ash "$serial" 'getprop sys.boot_completed' 2> /dev/null) == 1 ]] && return 0
    return 1
}

await_loader() {
    local end=$((SECONDS + $1))
    until rk_loc > /dev/null; do
        ((SECONDS < end)) || return 1
        sleep 2
    done
    return 0
}

await_funeos() {
    local end=$((SECONDS + fune_s))
    until fune_serial > /dev/null; do
        ((SECONDS < end)) || return 1
        sleep 3
    done
    return 0
}

fsh() {
    ash "$1" "umask 077; mkdir /tmp/funeos-devlock 2> /dev/null || { echo devlock held; exit 75; }; echo dx160-$verb > /tmp/funeos-devlock/owner; $2; r=\$?; rm -rf /tmp/funeos-devlock; exit \$r"
}

await_android() {
    local end=$((SECONDS + boot_s))
    until [[ $(where) == android ]] && android_up; do
        ((SECONDS < end)) || return 1
        sleep 3
    done
    return 0
}

adb_back() {
    timeout 60 "$adb_bin" -s "$serial" wait-for-device < /dev/null > /dev/null 2>&1 || true
    return 0
}

root_try() {
    rooted=1
    held && timeout "$run_s" "$adb_bin" -s "$serial" root < /dev/null > /dev/null && sleep 3 &&
        timeout "$run_s" "$adb_bin" -s "$serial" wait-for-device < /dev/null && [[ $(ash "$serial" 'id -u') == 0 ]] && return 0
    return 1
}

root() {
    root_try && return 0
    die "adb root on $serial failed"
}

unroot() {
    held && timeout "$run_s" "$adb_bin" -s "$serial" unroot < /dev/null > /dev/null && sleep 3 &&
        timeout "$run_s" "$adb_bin" -s "$serial" wait-for-device < /dev/null && [[ $(ash "$serial" 'id -u') == 2000 ]] || return 1
    rooted=0
    return 0
}

pmd5() {
    local got rd="head -c $2 /dev/block/by-name/$1"
    (($2 % 1048576)) || rd="dd if=/dev/block/by-name/$1 bs=1048576 count=$(($2 / 1048576)) 2> /dev/null"
    got=$(ash "$serial" "set -o pipefail; $rd | md5sum" "$long_s") || return 1
    got=${got%% *}
    [[ $got =~ ^[0-9a-f]{32}$ && $got != "$empty_md5" ]] || return 1
    echo "$got"
    return 0
}

rk_t() {
    echo $((60 + $1 / 16384))
}

rk_rl() {
    local l=${plba[$1]} c=${3:-${pcnt[$1]}}
    show "$rk rl $l $c $2    $1"
    ((dry)) && return 0
    same_loader || return 1
    timeout "$(rk_t "$c")" "$rk" rl "$l" "$c" "$2" >> "$run/rk.out" 2>&1 && [[ $(stat -c %s "$2") == $((c * 512)) ]] && return 0
    return 1
}

rk_wl() {
    local l=${plba[$1]} c=${pcnt[$1]} n=0
    if [[ -f $2 ]]; then
        n=$(stat -c %s "$2")
        ((n <= c * 512 && n % 512 == 0)) || die "$2 is $n bytes: $1 takes whole sectors up to $((c * 512)) bytes"
    fi
    show "$rk wl $l $2    $1, $c sectors"
    ((dry)) && return 0
    [[ -f $2 ]] || die "no $2"
    timeout "$(rk_t $((n / 512)))" "$rk" wl "$l" "$2" >> "$run/rk.out" 2>&1 && return 0
    return 1
}

put() {
    local b=$run/$1-back.img n got
    if ((dry)); then
        rk_wl "$1" "$2"
        rk_rl "$1" "$b"
        return 0
    fi
    n=$(stat -c %s "$2")
    [[ $(md5 "$2") == "$3" ]] || die "$2 changed since the check, want md5 $3"
    room "$run" $((n + n / 10)) "the read back of $1"
    held && same_loader && wrote+=" $1" && { [[ $1 != userdata ]] || record userdata "${2##*/}" "$3"; } &&
        rk_wl "$1" "$2" && rk_rl "$1" "$b" $((n / 512)) ||
        die "the write of $1 failed, or the unit is not held or not this run's rockusb"
    got=$(md5 "$b")
    [[ $got == "$3" ]] || die "$1 reads back md5 $got after the write, want $3"
    rm -f "${b:?}"
    say "$1 written and read back equal, md5 $3"
    return 0
}

hand() {
    [[ $1 != adb-elsewhere ]] || die "$serial shows on adb only at another usb path than usb:$upath"
    die "the unit reads $1 after $run_s s, no adb and no rockusb: loader mode by hand (power off, hold Play, plug USB)"
}

to_loader() {
    local at f got l
    at=$(found) || hand "$at"
    say "unit: $at"
    case $at in
        android | recovery)
            show "$adb_bin -s $serial reboot loader"
            held && took=1 && timeout "$run_s" "$adb_bin" -s "$serial" reboot loader < /dev/null > /dev/null || die "adb reboot loader failed"
            await_loader "$loader_s" || die "no rockusb within $loader_s s of adb reboot loader"
            ;;
        funeos)
            f=$(fune_serial) || die "funeOS adb at usb:$upath is gone"
            show "$adb_bin -s $f shell echo loader > /tmp/funeos/funeos.rebootcmd && reboot    under /tmp/funeos-devlock"
            held && took=1 && got=$(ash "$f" "umask 077; [ \"\$(find /tmp/funeos -maxdepth 0 -type d -user 0 ! -perm /022 2> /dev/null)\" = /tmp/funeos ] || { echo 'no root 755 run dir /tmp/funeos, no loader word written'; exit 0; }; mkdir /tmp/funeos-devlock 2> /dev/null || { echo held; exit 0; }; echo dx160-$verb > /tmp/funeos-devlock/owner && echo loader > /tmp/funeos/funeos.rebootcmd && echo sent && reboot || { rm -f /tmp/funeos/funeos.rebootcmd; rm -rf /tmp/funeos-devlock; echo failed; }") ||
                got=
            [[ $got == sent ]] || die "the funeOS reboot to the loader: ${got:-no answer}"
            await_loader "$loader_s" || die "no rockusb within $loader_s s of the funeOS reboot"
            ;;
        menu)
            f=usb:$upath
            show "$adb_bin -s $f shell /usr/bin/funeos-early loader    in the recovery menu, under /tmp/funeos-devlock"
            held && took=1 && got=$(ash "$f" "mkdir /tmp/funeos-devlock 2> /dev/null || { echo held; exit 0; }; echo dx160-$verb > /tmp/funeos-devlock/owner; setsid sh -c 'sleep 1; /usr/bin/funeos-early loader; rm -rf /tmp/funeos-devlock' < /dev/null > /dev/null 2>&1 & echo sent") ||
                got=
            [[ $got == sent ]] || die "the recovery menu's restart to the loader: ${got:-no answer}"
            await_loader "$loader_s" || die "no rockusb within $loader_s s of the recovery menu's restart"
            ;;
    esac
    loc=$(rk_loc) || die "rockusb at usb:$upath is gone"
    l=$(timeout "$run_s" "$rk" ld 2>&1) || true
    say "rockusb: ${l//$'\n'/ }"
    rk_rl parameter "$run/parameter-rl.img" && [[ $(md5 "$run/parameter-rl.img") == "$(listed "$parts/md5.txt" parameter.img)" ]] ||
        die "the parameter block read in loader mode differs from $parts/parameter.img, no write"
    say "parameter block equal to the cut, LocationID $loc"
    return 0
}

rd_android() {
    show "$rk rd 1"
    held || return 2
    if [[ -z $loc ]]; then
        rk_loc > /dev/null || { say "no single rockusb at usb:$upath, no rd 1"; return 2; }
    else
        same_loader || return 2
    fi
    timeout "$run_s" "$rk" rd 1 >> "$run/rk.out" 2>&1 && await_android && return 0
    return 1
}

to_android() {
    local r=0
    rd_android || r=$?
    ((r != 2)) || die "no rd 1 sent: the unit is not held or not this run's rockusb at usb:$upath"
    ((r == 0)) || die "Android not up within $boot_s s of rd 1"
    say "Android up"
    return 0
}

pstore_read() {
    ash "$serial" 'cat /sys/fs/pstore/console-ramoops-0' "$long_s" > "$run/pstore.txt" || die "console-ramoops-0 not read"
    grep -E 'funeos-(early|s10|rck):|funeos\.sh\[' "$run/pstore.txt" | tail -n 40 | sed 's/^/  /' ||
        say "no funeos-early, funeos-s10 or launcher line in the previous boot's console-ramoops-0"
    return 0
}

backs_room() {
    local f n big=0
    for f in "$@"; do
        n=$(stat -c %s "$f")
        ((n <= big)) || big=$n
    done
    room "$run" $((big + big / 10)) "the largest read back of $verb"
}

upt_boots() {
    [[ -f $upt ]] || die "no $upt, FUNEOS_DX160_UPT names the dx160.upt of the release on the unit"
    python3 -I "$repo/build/dx160/upt.py" info "$upt" > "$run/upt.txt" || die "$upt does not read as a dx160.upt"
    urows=$(awk '$1 == "seq" {s = $2} $1 == "heads" && $2 == "funeos" && $3 == s {print $6, $7}' "$run/upt.txt")
    [[ -n $urows ]] || die "$upt holds no funeos row of its own seq"
}

boot_keep() {
    local want got from p=$parts/boot-prev.img
    want=$(boot_last)
    [[ $want =~ ^[0-9a-f]{32}$ ]] || want=
    [[ -n $want || -n $urows ]] ||
        die "install.txt names no md5 for the unit's last boot write: boot not kept, nothing written"
    room "$parts" $((pcnt[boot] * 512)) "the read of boot"
    rk_rl boot "$p.part" || die "the loader read of boot failed, nothing written"
    got=$(python3 - "$p.part" "$want" "$urows" <<'EOF'
import hashlib, struct, sys
path, want, rows = sys.argv[1:4]
d = open(path, "rb").read()
ks, rs, ss, page = (struct.unpack_from("<I", d, o)[0] for o in (8, 16, 24, 36))
pg = lambda x: -(-x // page) * page if page else 0
n = page + pg(ks) + pg(rs) + pg(ss) if d[:8] == b"ANDROID!" and page else len(d)
head = hashlib.md5(d[:n]).hexdigest()
how = "install"
if want != head:
    fits = [int(r.split()[0]) for r in rows.splitlines()
            if int(r.split()[0]) <= len(d) and hashlib.sha256(d[:int(r.split()[0])]).hexdigest() == r.split()[1]]
    if not fits:
        print(f"md5 {head} over its {n} image bytes")
        sys.exit(1)
    n, how = fits[0], "installer"
    head = hashlib.md5(d[:n]).hexdigest()
with open(path, "r+b") as f:
    f.truncate(n)
print(how, head, n)
EOF
    ) || die "boot reads ${got:-unread}, install.txt's last boot write is ${want:-not named}${urows:+, and $upt has no such boot}: boot not kept, nothing written"
    read -r from want got <<< "$got"
    chmod 600 "$p.part"
    mv -f "$p.part" "$p"
    echo "$want  boot-prev.img" > "$parts/prev-md5.txt"
    if [[ $from == installer ]]; then
        record installer boot.img "$want"
        from="the boot of $upt"
    else
        from="install.txt's last boot write"
    fi
    say "boot read equal to $from, md5 $want over its $got image bytes, kept as $p"
    return 0
}

resource_keep() {
    local want got from="install.txt's last resource write" p=$parts/resource-prev.img
    want=$(resource_last)
    if [[ -z $want ]]; then
        want=$(listed "$parts/md5.txt" resource.img)
        from="the resource cut"
    fi
    [[ $want =~ ^[0-9a-f]{32}$ ]] || die "no md5 for the unit's resource from $from: resource not kept, nothing written"
    room "$parts" $((pcnt[resource] * 512)) "the read of resource"
    rk_rl resource "$p.part" || die "the loader read of resource failed, nothing written"
    got=$(md5 "$p.part")
    [[ $got == "$want" ]] || die "resource reads md5 $got, $from is $want: resource not kept, nothing written"
    chmod 600 "$p.part"
    mv -f "$p.part" "$p"
    echo "$want  resource-prev.img" > "$parts/resource-prev-md5.txt"
    say "resource read equal to $from, md5 $want, kept as $p"
    return 0
}

rd_funeos() {
    local at
    show "$rk rd 1"
    held && same_loader && timeout "$run_s" "$rk" rd 1 >> "$run/rk.out" 2>&1 || die "rd 1 failed"
    if await_funeos; then
        say "funeOS adb $(fune_serial) up"
        return 0
    fi
    at=$(where)
    [[ $at != loader ]] ||
        die "rockusb within $fune_s s of rd 1: a miss, held in rockusb (its line is in pstore at the next boot that gets past it)"
    die "no funeOS adb within $fune_s s of rd 1, the unit reads $at"
}

promote() {
    local f got rc=0
    f=$(fune_serial) || die "funeOS adb at usb:$upath is gone"
    got=$(fsh "$f" 'md5sum /usr/bin/funeos') || got=
    got=${got%% *}
    [[ $got =~ ^[0-9a-f]{32}$ ]] || die "md5sum /usr/bin/funeos on $f reads ${got:-nothing}"
    show "$repo/player/dev/mapkeep.sh --promote image $got"
    "$repo/player/dev/mapkeep.sh" --promote image "$got" || rc=$?
    ((rc == 0 || rc == 3)) || die "mapkeep.sh --promote image $got rc $rc"
    return 0
}

rec_sha() {
    local got
    got=$(ash "$serial" "head -c $rec_bytes /dev/block/by-name/recovery | sha1sum" "$long_s") || got=
    echo "${got%% *}"
    return 0
}

rec_restored() {
    local end=$((SECONDS + 180))
    until [[ $(rec_sha) == "$rec_sha1" ]]; do
        ((SECONDS < end)) || return 1
        sleep 10
    done
    return 0
}

push() {
    local avail got n
    n=$(stat -c %s "$1")
    avail=$(ash "$serial" 'df -k /data') || avail=
    avail=$(awk 'NR == 2 {print $4}' <<< "$avail")
    [[ $avail =~ ^[0-9]+$ ]] && ((avail * 1024 >= n + n / 10)) ||
        die "/data on the unit has ${avail:-unread} KiB free, ${1##*/} wants $((n + n / 10)) bytes"
    show "$adb_bin -s $serial push $1 /data/local/tmp/funeos-boot/${1##*/}"
    held && pushed=1 && ash "$serial" 'mkdir -p /data/local/tmp/funeos-boot && chmod 700 /data/local/tmp/funeos-boot' > /dev/null &&
        timeout "$long_s" "$adb_bin" -s "$serial" push "$1" "/data/local/tmp/funeos-boot/${1##*/}" < /dev/null > /dev/null ||
        die "adb push of ${1##*/} failed"
    got=$(ash "$serial" "md5sum /data/local/tmp/funeos-boot/${1##*/}" "$long_s") || got=
    [[ ${got%% *} == "$2" ]] || die "${1##*/} pushed reads md5 ${got%% *}, want $2"
    return 0
}

dd_part() {
    local got
    show "$adb_bin -s $serial shell dd if=/data/local/tmp/funeos-boot/$2 of=/dev/block/by-name/$1 bs=1048576"
    held && wrote+=" $1" &&
        ash "$serial" "dd if=/data/local/tmp/funeos-boot/$2 of=/dev/block/by-name/$1 bs=1048576 2> /dev/null && sync" "$long_s" > /dev/null ||
        die "the dd of $2 to $1 failed"
    got=$(pmd5 "$1" "$3") || got=
    [[ $got == "$4" ]] || die "$1 reads back md5 ${got:-nothing} after the dd, want $4"
    say "$1 written from $2 and read back equal, md5 $4"
    return 0
}

rec_back() {
    local want
    cut_check recovery
    want=$(listed "$parts/md5.txt" recovery.img)
    push "$parts/recovery.img" "$want"
    dd_part recovery recovery.img $((pcnt[recovery] * 512)) "$want"
    [[ $(rec_sha) == "$rec_sha1" ]] || die "recovery SHA1 is not stock after the write of its cut"
    return 0
}

fresh_data() {
    show "$repo/build/dx160/fw.sh data $run"
    ((dry)) && return 0
    "$repo/build/dx160/fw.sh" data "$run" > "$run/data.log" 2>&1 ||
        { tail -n 5 "$run/data.log" >&2; die "build/dx160/fw.sh data failed, $run/data.log"; }
    [[ $(stat -c %s "$run/data.img") == $((pcnt[userdata] * 512)) ]] || die "data.img is not the size of userdata"
    dmd5=$(md5 "$run/data.img")
    say "data.img fresh, md5 $dmd5"
    return 0
}

logo_patch() {
    show "python3 $repo/build/dx160/rsce.py logo $1 $2 $repo/build/dx160/logo.bmp.gz $repo/build/dx160/kernel.txt"
    ((dry)) && return 0
    room "$run" "$(stat -c %s "$1")" "the patched resource"
    python3 "$repo/build/dx160/rsce.py" logo "$1" "$2" "$repo/build/dx160/logo.bmp.gz" "$repo/build/dx160/kernel.txt" ||
        { rm -f "${2:?}"; die "rsce.py logo refuses $1, nothing written"; }
    return 0
}

pstore_loader() {
    ash "$serial" 'cat /sys/fs/pstore/console-ramoops-0' "$long_s" > "$run/pstore.txt" || return 1
    grep -q "Restarting system with command 'loader'" "$run/pstore.txt" && return 0
    return 1
}

rec() {
    local out rc=0
    out=$(ash "$serial" "$3" "$long_s" 2>&1) || rc=$?
    printf '== %s\n%s\n' "$2" "$out" >> "$1"
    ((rc == 0)) || echo "(rc $rc)" >> "$1"
    return 0
}

resumed() {
    local out
    out=$(ash "$serial" 'dumpsys activity activities | grep -m1 mResumedActivity') || out=
    sed -n 's/.* u0 \([^ ]*\) .*/\1/p' <<< "$out"
    return 0
}

playing() {
    local out
    out=$(ash "$serial" 'dumpsys media_session') || return 1
    awk '/package=/ {p = $0; sub(/.*package=/, "", p)} /state=PlaybackState \{state=3,/ {print p; exit}' <<< "$out"
    return 0
}

vol_wait() {
    local end=$((SECONDS + 30)) got
    while :; do
        got=$(ash "$serial" 'sm list-volumes public') || got=
        [[ " $got " == *" $vol $1 "* ]] && return 0
        ((SECONDS < end)) || return 1
        sleep 1
    done
}

android_undo() {
    local at
    at=$(where)
    if [[ $at == loader && -z $wrote ]] && ((took)); then
        rd_android || return 1
        at=android
    fi
    if [[ $at != android ]]; then
        adb_back
        at=$(where)
    fi
    [[ $at == android ]] || return 1
    ((rooted)) || return 0
    unroot || { say "adb unroot failed"; return 1; }
    return 0
}

oneshot_undo() {
    local at r=0
    at=$(where)
    case $at in
        funeos) return 0 ;;
        loader) rd_android || return 1 ;;
    esac
    [[ $(where) == android ]] || adb_back
    [[ $(where) == android ]] || return 1
    if ((pushed && rooted)); then
        held && ash "$serial" 'rm -rf /data/local/tmp/funeos-boot' > /dev/null || say "/data/local/tmp/funeos-boot left on the unit"
    fi
    if ((!rebooted)) && [[ -n $wrote ]]; then
        show "$adb_bin -s $serial reboot"
        held && timeout "$run_s" "$adb_bin" -s "$serial" reboot < /dev/null > /dev/null && sleep 5 && await_android || return 1
        rooted=0
        say "Android rebooted"
        [[ $wrote == *recovery* ]] || return 0
        if ! root_try; then
            say "adb root failed, recovery not read"
            r=1
        elif rec_restored; then
            say "recovery stock again (flash_recovery)"
        else
            say "recovery not read stock within 180 s of Android's boot"
            r=1
        fi
        ((rooted == 0)) || unroot || { say "adb unroot failed"; r=1; }
        return "$r"
    fi
    ((rooted)) || return 0
    unroot || { say "adb unroot failed"; return 1; }
    return 0
}

system_undo() {
    rm -f "${run:?}/backup-back.img"
    if [[ $(where) == loader ]] && ((took)); then
        rd_android || return 1
    fi
    android_undo || return 1
    return 0
}

dev_undo() {
    rm -f "${run:?}/data.img" "${run:?}/backup-back.img" "${run:?}/userdata-back.img" "${run:?}/boot-back.img" "${run:?}/recovery-back.img" \
        "${run:?}/resource.img" "${run:?}/resource-back.img" "${parts:?}/boot-prev.img.part" "${parts:?}/resource-prev.img.part" \
        "${run:?}/misc-rl.img" "${run:?}/misc-zero.img" "${run:?}/misc-back.img"
    [[ -n $loc ]] && ((!rebooted)) && [[ -z $wrote || $wrote == " userdata" || $wrote == " misc" || $wrote == " userdata misc" ]] &&
        [[ $(where) == loader ]] || return 0
    show "$rk rd 1"
    held && same_loader && timeout "$run_s" "$rk" rd 1 >> "$run/rk.out" 2>&1 && await_funeos || return 1
    say "funeOS adb $(fune_serial) up after rd 1"
    return 0
}

bootback_undo() {
    rm -f "${run:?}/boot-back.img" "${run:?}/resource-back.img" "${run:?}/misc-rl.img" "${run:?}/misc-back.img"
    [[ $bstart == funeos && -n $loc && -z $wrote ]] && [[ $(where) == loader ]] || return 0
    show "$rk rd 1"
    held && same_loader && timeout "$run_s" "$rk" rd 1 >> "$run/rk.out" 2>&1 && await_funeos || return 1
    say "funeOS adb $(fune_serial) up after rd 1"
    return 0
}

card_undo() {
    local r=0 at
    [[ -z $cardpart ]] || rm -f "${cardpart:?}"
    at=$(where)
    if [[ $at != android ]]; then
        adb_back
        at=$(where)
    fi
    [[ $at == android ]] || return 1
    if [[ -n $vol ]]; then
        if held && ash "$serial" "sm mount $vol" > /dev/null && vol_wait mounted; then
            say "card volume $vol mounted again"
            vol=
        else
            say "sm mount $vol failed"
            r=1
        fi
    fi
    if ((rooted)); then
        unroot || { say "adb unroot failed"; r=1; }
    fi
    [[ -z $stopped ]] || say "stopped: $stopped"
    return "$r"
}

proof_undo() {
    rm -f "${run:?}/backup-back.img" "${run:?}/cache-back.img" "${parts:?}/cache-live.img.part"
    android_undo || return 1
    return 0
}

back_undo() {
    rm -f "${run:?}/misc-rl.img" "${run:?}/backup-back.img" "${run:?}/cache-back.img" "${run:?}/misc-back.img" "${run:?}/userdata-back.img" \
        "${run:?}/resource-back.img" "${run:?}/boot-back.img"
    android_undo || return 1
    return 0
}

finish() {
    local rc=$? at u=0 c t
    trap - EXIT
    if [[ -n $undo ]]; then
        "$undo" || u=1
    fi
    at=$(where)
    case $at in
        android)
            if [[ -n $vol ]]; then
                c=$c_card t="Android adb, the card volume $vol unmounted"
            elif ! android_up; then
                c=$c_unknown t="Android adb, boot not completed"
            elif ((rc != 0)) && [[ -n $wrote ]]; then
                c=$c_written t="Android up after a write whose check failed"
            elif ((u)); then
                c=$c_unknown t="Android up, its end steps failed"
            else
                c=0 t="Android up"
            fi
            ;;
        loader) c=$c_rockusb t="rockusb" ;;
        funeos) c=$c_funeos t="funeOS adb" ;;
        menu) c=$c_unknown t="the recovery menu's adb" ;;
        recovery) c=$c_unknown t="recovery adb" ;;
        none) c=$c_unknown t="no adb, no rockusb: loader mode by hand (power off, hold Play, plug USB)" ;;
        *) c=$c_unknown t="$at" ;;
    esac
    say "end class $c: $t; $verb rc $rc${wrote:+, written:$wrote}"
    exit "$c"
}

cmd_parts() {
    local n sum
    dump_check
    [[ ! -e $parts ]] || die "$parts exists, parts writes it once"
    mtd_load "$dump"
    mkdir -p "$(dirname "$parts")"
    mkdir "$parts"
    for n in "${cuts[@]}"; do
        show "$n.img: ${pcnt[$n]} sectors from LBA ${plba[$n]}"
        cut_part "$n"
    done
    sum=$(md5 "$parts/boot.img")
    [[ $sum == "$boot_md5" ]] || die "the boot cut reads md5 $sum, the unit's boot is $boot_md5"
    sum=$(md5 "$parts/resource.img")
    [[ $sum == "$resource_md5" ]] || die "the resource cut reads md5 $sum, the unit's resource is $resource_md5"
    for n in cache system; do
        "$e2dump" -h "$parts/$n.img" > "$parts/$n.dumpe2fs" 2>&1 || die "dumpe2fs -h of the $n cut failed"
    done
    e2_id "$parts/cache.dumpe2fs" > /dev/null || die "no UUID and block count in $parts/cache.dumpe2fs"
    mkdir "$parts/recovery-rd"
    rd_read "$parts/recovery.img" "$parts/recovery-rd" || die "the recovery ramdisk did not read"
    grep -H -n -E 'adbd|sys\.usb|ro\.adb|debuggable|ro\.secure|/cache|/misc' "$parts/recovery-rd/"* || true
    (cd "$parts" && md5sum "${cuts[@]/%/.img}" > md5.txt)
    say "parts in $parts: md5.txt, cache.dumpe2fs, system.dumpe2fs, recovery-rd/"
}

cmd_reads() {
    local n got want bad='' f=$run/reads.txt
    table
    undo=android_undo
    [[ $(where) == android ]] && android_up || die "reads starts from Android up"
    root
    for n in boot system misc; do
        want=$(listed "$parts/md5.txt" "$n.img")
        got=$(pmd5 "$n" $((pcnt[$n] * 512))) || got=
        if [[ -n $want && $got == "$want" ]]; then
            say "$n md5 $got, equal to the cut"
        else
            say "$n md5 ${got:-unread}, the cut ${want:-unlisted}"
            bad+=" $n"
        fi
    done
    got=$(ash "$serial" "head -c $rec_bytes /dev/block/by-name/recovery | sha1sum" "$long_s") || got=
    got=${got%% *}
    if [[ $got == "$rec_sha1" ]]; then
        say "recovery SHA1 stock"
    else
        say "recovery SHA1 ${got:-unread}, stock is $rec_sha1"
        bad+=" recovery"
    fi
    rec "$f" 'mmcblk1p uevents' 'for u in /sys/class/block/mmcblk1p*/uevent; do echo "-- $u"; cat "$u"; done'
    rec "$f" 'mmcblk device/type' 'for d in /sys/block/mmcblk*; do echo "$d $(cat "$d/device/type" 2>&1)"; done'
    rec "$f" 'card mounts' 'grep -E "mmcblk0|vold|media_rw" /proc/mounts'
    rec "$f" 'kallsyms nls' 'grep -i nls /proc/kallsyms'
    rec "$f" 'power supplies' 'for u in /sys/class/power_supply/*/uevent; do echo "-- $u"; cat "$u"; done'
    rec "$f" 'loop devices' 'ls -l /dev/block/loop*'
    unroot || die "adb unroot failed"
    say "reads in $f"
    [[ -z $bad ]] || die "differs from the cut or stock:$bad"
}

card_size() {
    local got n
    got=$(ash "$serial" 'readlink /sys/block/mmcblk0; cat /sys/block/mmcblk0/size') || die "no mmcblk0 on the unit"
    [[ ${got%%$'\n'*} == *ff0c0000.dwmmc* ]] || die "mmcblk0 is not on ff0c0000.dwmmc: ${got%%$'\n'*}"
    n=${got##*$'\n'}
    [[ $n =~ ^[0-9]+$ ]] || die "mmcblk0 size reads $n"
    cbytes=$((n * 512))
    return 0
}

card_room() {
    local avail
    if [[ -d $cardhome ]]; then
        [[ $(stat -c %a "$cardhome") == 700 ]] || die "$cardhome is mode $(stat -c %a "$cardhome"), want 700"
    else
        mkdir -m 700 "$cardhome"
    fi
    avail=$(df -B1 --output=avail "$cardhome") || die "df of $cardhome failed"
    avail=${avail##*$'\n'}
    avail=${avail// /}
    [[ $avail =~ ^[0-9]+$ ]] || die "df of $cardhome reads $avail"
    ((avail >= cbytes + cbytes / 10)) ||
        die "$cardhome has $avail bytes free, the $cbytes byte card wants $((cbytes + cbytes / 10))"
    return 0
}

card_off() {
    local got vst p before after
    before=$(resumed)
    p=$(playing) || die "dumpsys media_session failed"
    if [[ -n $p ]]; then
        show "$adb_bin -s $serial shell input keyevent 127    $p plays"
        held && ash "$serial" 'input keyevent 127' > /dev/null || die "the pause key failed"
        for _ in {1..10}; do
            got=$(playing) || got=unread
            [[ -z $got ]] && break
            sleep 1
        done
        [[ -z $got ]] || die "$p still plays after the pause key"
        stopped="the playback of $p, paused by key"
    fi
    got=$(ash "$serial" 'sm list-volumes public') || die "sm list-volumes failed"
    [[ $got != *$'\n'* ]] || die "more than one public volume: ${got//$'\n'/; }"
    read -r cvid vst cvu <<< "$got"
    [[ $cvid =~ ^public:[0-9]+,[0-9]+$ ]] || die "no card volume: ${got:-nothing}"
    case $vst in
        mounted)
            show "$adb_bin -s $serial shell sm unmount $cvid"
            held && vol=$cvid && ash "$serial" "sm unmount $cvid" > /dev/null && vol_wait unmounted || die "sm unmount $cvid failed"
            ;;
        unmounted) say "the card volume $cvid is unmounted already" ;;
        *) die "the card volume $cvid reads $vst" ;;
    esac
    got=$(ash "$serial" 'cat /proc/mounts') && [[ $got != *mmcblk0* && $got != *"$cvid"* && $got != *"/mnt/media_rw/$cvu "* ]] ||
        die "the card is still mounted after sm unmount"
    after=$(resumed)
    [[ $vst != mounted ]] ||
        stopped+="${stopped:+; }the processes vold ended at the unmount (resumed ${before:-none} before, ${after:-none} after)"
    return 0
}

card_take() {
    local n name img sum got
    name=dx160-card-$(date +%Y%m%d-%H%M).img
    img=$cardhome/$name
    [[ ! -e $img && ! -e $img.part ]] || die "$img exists"
    cardpart=$img.part
    show "$adb_bin -s $serial exec-out dd if=/dev/block/mmcblk0 bs=1048576 > $cardpart"
    timeout "$long_s" "$adb_bin" -s "$serial" exec-out 'dd if=/dev/block/mmcblk0 bs=1048576 2> /dev/null' < /dev/null > "$cardpart" ||
        die "the card read over adb failed"
    n=$(stat -c %s "$cardpart")
    [[ $n == "$cbytes" ]] || die "the card read gave $n bytes, want $cbytes"
    sum=$(md5 "$cardpart")
    got=$(ash "$serial" 'md5sum /dev/block/mmcblk0' "$long_s") || got=
    got=${got%% *}
    [[ $got == "$sum" ]] || die "the card image reads md5 $sum, the unit ${got:-nothing}"
    mv "$cardpart" "$img"
    cardpart=
    echo "$sum  $name" >> "$cardhome/md5.txt"
    cat > "$cardhome/README.txt" <<EOF
DX160 card images: /dev/block/mmcblk0 (the card on ff0c0000.dwmmc) read on Android with its volume unmounted by
build/dx160/install.sh card over adb exec-out, each md5 equal to the unit's md5sum of the device. md5.txt lists every
image. Dir 700, files 600, never removed by a cleanup or a keep's end.
In force: $name, md5 $sum, $cbytes bytes, card volume $cvid $cvu, read $(date '+%F %T').
EOF
    say "card image $img, md5 $sum, $cbytes bytes, in force"
    return 0
}

cmd_card() {
    [[ -n $cardhome ]] || die "no FUNEOS_DX160_CARD"
    undo=card_undo
    [[ $(where) == android ]] && android_up || die "card starts from Android up"
    card_size
    card_room
    root
    card_off
    card_take
}

cmd_loader() {
    table
    to_loader
}

cmd_android() {
    [[ $(where) == loader ]] || die "android takes a unit in rockusb"
    to_android
}

cmd_proof() {
    local p=$1 n want amd5 eq got cid u live
    table
    undo=proof_undo
    n=$((pcnt[$p] * 512))
    want=$(listed "$parts/md5.txt" "$p.img")
    [[ -n $want ]] || die "$parts/md5.txt has no $p.img"
    if [[ $p == cache ]]; then
        ! grep -q '^system ' "$parts/install.txt" 2> /dev/null ||
            die "proof cache runs only before system: cache-live.img is Android's cache from before the install ($parts/install.txt)"
        cid=$(e2_id "$parts/cache.dumpe2fs") || die "no UUID and block count in $parts/cache.dumpe2fs"
    else
        [[ ! -e $parts/backup-rl1.img ]] || die "$parts/backup-rl1.img is there from an earlier proof, move it away first"
    fi
    [[ $(where) == android ]] && android_up || die "proof starts from Android up"
    root
    amd5=$(pmd5 "$p" "$n") || die "the md5 of $p over adb failed"
    eq=differs
    [[ $amd5 != "$want" ]] || eq=equal
    say "$p on Android md5 $amd5, the cut $want: $eq"
    if [[ $p == cache ]]; then
        got=$(ash "$serial" 'dd if=/dev/block/by-name/cache bs=1 skip=1128 count=16 2> /dev/null | od -An -tx1') || got=
        got=${got//[[:space:]]/}
        u=${cid%% *}
        [[ $got == "${u//-/}" ]] || die "cache's ext4 UUID on Android reads ${got:-nothing}, the cut's $u: not Android's own cache, no loader read"
    fi
    to_loader
    if [[ $p == backup ]]; then
        live=$parts/backup-rl1.img
        rk_rl backup "$live" || die "the loader read of backup failed"
        got=$(md5 "$live")
        [[ $got == "$amd5" ]] || die "backup read in loader mode md5 $got, on Android $amd5, no write"
    else
        live=$parts/cache-live.img
        rk_rl cache "$live.part" || die "the loader read of cache failed"
        got=
        "$e2dump" -h "$live.part" > "$run/cache-live.dumpe2fs" 2>&1 && got=$(e2_id "$run/cache-live.dumpe2fs") || got=
        [[ $got == "$cid" ]] || die "cache read in loader mode has UUID and block count ${got:-unread}, the cut $cid, no write"
        mv "$live.part" "$live"
        got=$(md5 "$live")
        echo "$got  cache-live.img" > "$parts/live-md5.txt"
        say "cache-live.img md5 $got, UUID and block count $cid"
    fi
    put "$p" "$live" "$got"
    to_android
    root
    pstore_loader || die "no Restarting system with command 'loader' in the previous boot's console-ramoops-0"
    if [[ $p == backup ]]; then
        got=$(pmd5 backup "$n") || got=
        [[ $got == "$amd5" ]] || die "backup on Android reads md5 ${got:-nothing} after the proof, $amd5 before"
    fi
    unroot || die "adb unroot failed"
    [[ $p != backup ]] || rm -f "${parts:?}/backup-rl1.img"
    echo "$p pass $(date '+%F %T') ${run##*/} android $amd5 cut $eq" >> "$parts/proof.txt"
    say "proof $p passed"
}

cmd_back() {
    local n got want lf ls f ud=0
    local -A sum
    table
    undo=back_undo
    proved
    for n in backup misc resource boot; do
        cut_check "$n"
        sum[$n]=$(listed "$parts/md5.txt" "$n.img")
    done
    if ud_written; then
        ud=1
        cut_check userdata
        sum[userdata]=$(listed "$parts/md5.txt" userdata.img)
    fi
    if [[ -f $parts/cache-live.img ]]; then
        lf=$parts/cache-live.img
        ls=$(listed "$parts/live-md5.txt" cache-live.img)
        [[ -n $ls && $(md5 "$lf") == "$ls" ]] || die "$lf is not md5 ${ls:-listed} in $parts/live-md5.txt"
    else
        cut_check cache
        lf=$parts/cache.img
        ls=$(listed "$parts/md5.txt" cache.img)
    fi
    if ((ud)); then
        backs_room "$parts/backup.img" "$lf" "$parts/misc.img" "$parts/resource.img" "$parts/boot.img" "$parts/userdata.img"
        case $(where) in
            funeos)
                f=$(fune_serial) || die "funeOS adb at usb:$upath is gone"
                ud_check fsh "$f"
                ;;
            android) ud_check ash "$serial" ;;
            *) say "not on funeOS or Android adb: the userdata partition check skipped, the dump's size and parameter block stand for it" ;;
        esac
    else
        backs_room "$parts/backup.img" "$lf" "$parts/misc.img" "$parts/resource.img" "$parts/boot.img"
    fi
    to_loader
    put backup "$parts/backup.img" "${sum[backup]}"
    put cache "$lf" "$ls"
    rk_rl misc "$run/misc-rl.img" || die "the loader read of misc failed"
    got=$(md5 "$run/misc-rl.img")
    rm -f "${run:?}/misc-rl.img"
    if [[ $got == "${sum[misc]}" ]]; then
        say "misc equal to its cut, not written"
    else
        say "misc reads md5 $got, its cut ${sum[misc]}"
        put misc "$parts/misc.img" "${sum[misc]}"
    fi
    if ((ud)); then
        put userdata "$parts/userdata.img" "${sum[userdata]}"
    else
        say "userdata not written: install.txt holds no funeOS data write since the last back"
    fi
    put resource "$parts/resource.img" "${sum[resource]}"
    put boot "$parts/boot.img" "${sum[boot]}"
    record back
    rm -f "${parts:?}/boot-prev.img" "${parts:?}/prev-md5.txt" "${parts:?}/resource-prev.img" \
        "${parts:?}/resource-prev-md5.txt"
    to_android
    root
    for n in boot system resource; do
        want=$(listed "$parts/md5.txt" "$n.img")
        got=$(pmd5 "$n" $((pcnt[$n] * 512))) || got=
        [[ $got == "$want" ]] || die "$n on Android reads md5 ${got:-nothing}, the cut $want"
    done
    unroot || die "adb unroot failed"
    say "boot, system and resource on Android equal to the cuts"
}

cmd_system() {
    local n want got
    table
    undo=system_undo
    proved
    images_check system.img
    n=$(stat -c %s "$images/system.img")
    ((n <= pcnt[backup] * 512 && n % 512 == 0)) || die "system.img is $n bytes, backup takes whole sectors up to $((pcnt[backup] * 512))"
    [[ $(where) == android ]] && android_up || die "system starts from Android up"
    to_loader
    put backup "$images/system.img" "$(listed "$images/verified.txt" system.img)"
    record system system.img "$(listed "$images/verified.txt" system.img)"
    say "no /data written: funeOS's /data is userdata, Android's own /data until commit; dev data or data writes it then"
    to_android
    root
    for n in boot system; do
        want=$(listed "$parts/md5.txt" "$n.img")
        got=$(pmd5 "$n" $((pcnt[$n] * 512))) || got=
        [[ $got == "$want" ]] || die "$n on Android reads md5 ${got:-nothing}, the cut $want"
    done
    unroot || die "adb unroot failed"
    say "Android up, boot and system equal to the cuts"
}

cmd_oneshot() {
    local f=$1 want n got t0 t bm sm sn ok=1
    [[ ${2:-} != data ]] ||
        die "oneshot data refused: funeOS's /data is userdata, which Android holds as its own /data and cannot release; after commit dev data or data writes it in loader mode"
    table
    undo=oneshot_undo
    [[ $f == boot.img ]] || die "oneshot takes boot.img only"
    proved
    images_check boot.img system.img
    bm=$(listed "$images/verified.txt" boot.img)
    sm=$(listed "$images/verified.txt" system.img)
    n=$(stat -c %s "$images/$f")
    sn=$(stat -c %s "$images/system.img")
    ((n <= pcnt[recovery] * 512)) || die "$f is $n bytes, recovery holds $((pcnt[recovery] * 512))"
    cut_check backup
    [[ $(where) == android ]] && android_up || die "oneshot starts from Android up"
    root
    got=$(pmd5 backup "$sn") || die "the md5 of backup over adb failed"
    want=$(head -c "$sn" "$parts/backup.img" | md5sum | cut -c1-32)
    [[ $got == "$want" ]] || die "backup reads md5 $got over $sn bytes, the backup cut's $want: not the zeros a oneshot needs"
    say "backup md5 $got over $sn bytes, as a oneshot needs"
    if [[ $(rec_sha) != "$rec_sha1" ]]; then
        say "recovery is not stock, its cut written back first"
        rec_back
    fi
    push "$images/$f" "$bm"
    dd_part recovery "$f" "$n" "$bm"
    record oneshot "$bm" "$sm"
    show "$adb_bin -s $serial shell rm -rf /data/local/tmp/funeos-boot"
    held && ash "$serial" 'rm -rf /data/local/tmp/funeos-boot' > /dev/null || die "/data/local/tmp/funeos-boot not removed"
    pushed=0
    show "$adb_bin -s $serial reboot recovery"
    held && timeout "$run_s" "$adb_bin" -s "$serial" reboot recovery < /dev/null > /dev/null || die "adb reboot recovery failed"
    t0=$SECONDS
    rooted=0 rebooted=1
    await_loader "$loader_s" || die "no rockusb within $loader_s s of the reboot to recovery"
    t=$((SECONDS - t0))
    say "rockusb $t s after the reboot to recovery"
    loc=$(rk_loc) || die "rockusb at usb:$upath is gone"
    to_android
    root
    pstore_read
    grep -q 'funeos-early: up$' "$run/pstore.txt" && grep -q 'funeos-early: system mmcblk1p' "$run/pstore.txt" &&
        grep -q 'funeos-early: .*, loader$' "$run/pstore.txt" && ((t > 8)) || ok=0
    want=$(listed "$parts/md5.txt" system.img)
    got=$(pmd5 system $((pcnt[system] * 512))) || got=
    [[ $got == "$want" ]] || die "system on Android reads md5 ${got:-nothing}, the cut $want"
    rec_restored || die "recovery SHA1 is not stock 180 s into Android, flash_recovery did not put it back"
    unroot || die "adb unroot failed"
    ((ok)) || die "no funeos-early up, system and loader lines in the previous boot's pstore, or rockusb $t s after the reboot, not past U-Boot's 8 s fall"
    say "Android up, the early stage's up, system and loader lines in pstore, system equal to the cut, recovery stock"
}

cmd_commit() {
    local l w obm rest bm rcm
    table
    ! committed || die "commit runs once: $parts/install.txt holds a commit no back followed"
    images_check boot.img
    cut_check recovery
    [[ -f $parts/devloader.txt ]] ||
        die "commit runs only in the rockusb session install.sh dev reached from a oneshot boot ($parts/devloader.txt)"
    read -r l w obm rest < "$parts/devloader.txt"
    rm -f "$parts/devloader.txt"
    bm=$(listed "$images/verified.txt" boot.img)
    [[ $w == oneshot && $obm == "$bm" ]] || die "boot.img is md5 $bm, the oneshot that booted wrote ${obm:-nothing}"
    [[ $(where) == loader ]] || die "commit takes the unit in rockusb"
    to_loader
    [[ $l == "$loc" ]] || die "rockusb reads LocationID $loc, dev reached it at $l"
    rcm=$(listed "$parts/md5.txt" recovery.img)
    put boot "$images/boot.img" "$bm"
    put recovery "$parts/recovery.img" "$rcm"
    record commit boot.img "$bm"
    rm -f "${parts:?}/boot-prev.img" "${parts:?}/prev-md5.txt"
    rd_funeos
    promote
    say "funeOS runs from boot, recovery is stock"
}

cmd_dev() {
    local o="" f bid rmd5 zm at w=() b=()
    table
    at=$(where)
    [[ $at == funeos || $at == menu ]] || die "dev starts from funeOS or recovery menu adb"
    [[ $at == funeos ]] || (($#)) || die "dev with no image starts from funeOS adb"
    [[ $at == funeos || " $* " != *" data "* ]] || die "dev data starts from funeOS adb, the recovery menu holds /data"
    if (($#)); then
        undo=dev_undo
        committed || die "dev with images runs only after commit ($parts/install.txt)"
        [[ " $* " != *" system "* ]] || images_check system.img
        if [[ " $* " == *" boot "* ]]; then
            images_check boot.img
            [[ $bootok == "$(listed "$images/verified.txt" boot.img)" ]] ||
                die "dev boot writes boot.img only when FUNEOS_DX160_BOOT_MD5 names its md5 $(listed "$images/verified.txt" boot.img)"
            [[ -z $upt ]] || upt_boots
        fi
        if [[ " $* " == *" data "* ]]; then
            f=$(fune_serial) || die "funeOS adb at usb:$upath is gone"
            bid=$(fsh "$f" 'cat /proc/sys/kernel/random/boot_id') || bid=
            [[ $bid =~ ^[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}$ && $dataok == "$bid" ]] ||
                die "$verb writes a fresh /data only when FUNEOS_DX160_DATA names this boot's id ${bid:-unread} (/proc/sys/kernel/random/boot_id)"
            fresh_data
            ud_check fsh "$f"
            b+=("$run/data.img")
        fi
        if [[ " $* " == *" resource "* ]]; then
            cut_check resource
            logo_patch "$parts/resource.img" "$run/resource.img"
            b+=("$run/resource.img")
        fi
        [[ " $* " != *" system "* ]] || b+=("$images/system.img")
        [[ " $* " != *" boot "* ]] || b+=("$images/boot.img")
        backs_room "${b[@]}"
        head -c $((pcnt[misc] * 512)) /dev/zero > "$run/misc-zero.img" || die "the zeros for misc not written to $run/misc-zero.img"
        zm=$(md5 "$run/misc-zero.img")
    else
        o=$(awk '$1 == "oneshot" {l = $0; x = 0} $1 == "commit" || $1 == "back" || $1 == "system" {x = 1} END {if (!x) print l}' \
            "$parts/install.txt" 2> /dev/null)
        [[ -n $o ]] || die "dev with no image runs only from a oneshot boot that no commit or back followed ($parts/install.txt)"
    fi
    to_loader
    if (($# == 0)); then
        echo "$loc $o" > "$parts/devloader.txt"
        say "rockusb from funeOS through rcK, LocationID $loc: commit may run next"
        return 0
    fi
    [[ " $* " != *" boot "* ]] || boot_keep
    if [[ " $* " == *" resource "* ]]; then
        resource_keep
        logo_patch "$parts/resource-prev.img" "$run/resource.img"
        rmd5=$(md5 "$run/resource.img")
    fi
    if [[ " $* " == *" data "* ]]; then
        put userdata "$run/data.img" "$dmd5"
        rm -f "${run:?}/data.img"
        w+=(data.img "$dmd5")
        say "data.img written fresh: the launcher's crash count starts at 0"
    fi
    rk_rl misc "$run/misc-rl.img" || die "the loader read of misc failed"
    if cmp -s "$run/misc-rl.img" "$run/misc-zero.img"; then
        rm -f "${run:?}/misc-rl.img"
        say "misc all zero, not written"
    else
        say "misc reads md5 $(md5 "$run/misc-rl.img"), not all zero"
        rm -f "${run:?}/misc-rl.img"
        put misc "$run/misc-zero.img" "$zm"
    fi
    rm -f "${run:?}/misc-zero.img"
    if [[ " $* " == *" system "* ]]; then
        put backup "$images/system.img" "$(listed "$images/verified.txt" system.img)"
        w+=(system.img "$(listed "$images/verified.txt" system.img)")
        [[ " $* " == *" data "* ]] ||
            say "system written with /data kept: the launcher keeps its crash count for the same build, another build or a data write clears it"
    fi
    if [[ " $* " == *" resource "* ]]; then
        put resource "$run/resource.img" "$rmd5"
        record resource resource.img "$rmd5"
        rm -f "${run:?}/resource.img"
        w+=(resource.img "$rmd5")
        say "resource written with the logo in logo.bmp and logo_kernel.bmp"
    fi
    if [[ " $* " == *" boot "* ]]; then
        put boot "$images/boot.img" "$(listed "$images/verified.txt" boot.img)"
        w+=(boot.img "$(listed "$images/verified.txt" boot.img)")
    fi
    record dev "$@" "${w[@]}"
    rebooted=1
    rd_funeos
    [[ " $* " != *" system "* ]] || promote
    return 0
}

cmd_boot_back() {
    local bw= rw= mm got w=()
    table
    undo=bootback_undo
    committed || die "boot-back runs only after a commit that no back followed ($parts/install.txt)"
    if [[ -e $parts/boot-prev.img ]]; then
        bw=$(listed "$parts/prev-md5.txt" boot-prev.img 2> /dev/null) || bw=
        [[ -n $bw && $(md5 "$parts/boot-prev.img") == "$bw" ]] ||
            die "$parts/boot-prev.img is not md5 ${bw:-listed} in $parts/prev-md5.txt"
    fi
    if [[ -e $parts/resource-prev.img ]]; then
        rw=$(listed "$parts/resource-prev-md5.txt" resource-prev.img 2> /dev/null) || rw=
        [[ -n $rw && $(md5 "$parts/resource-prev.img") == "$rw" ]] ||
            die "$parts/resource-prev.img is not md5 ${rw:-listed} in $parts/resource-prev-md5.txt"
    fi
    [[ -n $bw || -n $rw ]] || die "no $parts/boot-prev.img or $parts/resource-prev.img: dev boot and dev resource keep them"
    cut_check misc
    mm=$(listed "$parts/md5.txt" misc.img)
    bstart=$(where)
    to_loader
    rk_rl misc "$run/misc-rl.img" || die "the loader read of misc failed"
    got=$(md5 "$run/misc-rl.img")
    rm -f "${run:?}/misc-rl.img"
    if [[ $got == "$mm" ]]; then
        say "misc equal to its cut, not written"
    else
        say "misc reads md5 $got, its cut $mm"
        put misc "$parts/misc.img" "$mm"
    fi
    if [[ -n $rw ]]; then
        put resource "$parts/resource-prev.img" "$rw"
        record resource resource-prev.img "$rw"
        w+=(resource-prev.img "$rw")
    fi
    if [[ -n $bw ]]; then
        put boot "$parts/boot-prev.img" "$bw"
        w+=(boot-prev.img "$bw")
    fi
    record boot-back "${w[@]}"
    rd_funeos
    say "written back from ${w[0]}${w[2]:+ and ${w[2]}}, funeOS adb up"
}

cmd_data() {
    cmd_dev data
}

cmd_dry() {
    local v=${1:-} p=${2:-} n a l
    case $v in
        proof) [[ $p == backup || $p == cache ]] || usage ;;
        oneshot) (($# == 2)) && [[ $p == boot.img ]] || usage ;;
        dev)
            for a in "${@:2}"; do
                case $a in boot | system | data | resource) ;; *) usage ;; esac
            done
            ;;
        parts | reads | card | loader | android | back | system | commit | data | boot-back | usb) [[ -z $p ]] || usage ;;
        *) usage ;;
    esac
    if [[ $v == usb ]]; then
        a=$(printf '%s\n' 'List of devices attached' \
            'fune_dx160_dev         device usb:5-3.1.4 transport_id:7' \
            'fune_dx160_dev         device usb:1-3.4 transport_id:9' \
            'fune_dx160_dev         unauthorized usb:2-1 transport_id:3' \
            'fune_dx160_dev         device usb:3-2 transport_id:4' \
            'fune_dx160_dev         device usb:3-2 transport_id:5' \
            'funemenu_dx160_dev     device usb:4-1 transport_id:6')
        say "adb devices -l, units with one serial:"
        while IFS= read -r n; do
            show "$n"
        done <<< "$a"
        for p in 5-3.1.4 1-3.4 5-3.1 2-1 3-2 5-3.1.2 4-1 usb:5-3.1.4 ''; do
            l="FUNEOS_DX160_USB=$p"
            [[ -n $p ]] || l="FUNEOS_DX160_USB unset"
            n=$(upath=$p && usb_form)
            if [[ -n $n ]]; then
                say "$l: $n"
            elif n=$(upath=$p && fune_pick "$a"); then
                say "$l: $adb_bin -s $n"
            elif n=$(upath=$p && fune_pick "$a" funemenu); then
                say "$l: $adb_bin -s $n, the recovery menu"
            else
                say "$l: not exactly one line at usb:$p, a fune_dx160_ or funemenu_dx160_ device, refused"
            fi
        done
        say "rockusb at usb:5-3.1.4: $usb_sys/5-3.1.4/idVendor $rk_vid and idProduct $rk_pid, one DevNo Loader line in $rk ld"
        return 0
    fi
    dry=1
    run='<run dir>'
    if [[ $v == parts ]]; then
        dump_check
        mtd_load "$dump"
    else
        table
    fi
    say "mtdparts of the parameter block, size@LBA in sectors:"
    for n in "${pnames[@]}"; do
        if [[ ${pcnt[$n]} == - ]]; then
            show "$n -@$(printf '0x%x' "${plba[$n]}")"
        else
            show "$n $(printf '0x%x@0x%x' "${pcnt[$n]}" "${plba[$n]}")"
        fi
    done
    case $v in
        parts)
            for n in "${cuts[@]}"; do
                show "$n.img: ${pcnt[$n]} sectors from LBA ${plba[$n]} of $dump"
            done
            say "userdata.img: ${pcnt[userdata]} sectors from LBA ${plba[userdata]}, cut when back needs it"
            ;;
        reads | card) say "$v runs on Android adb only, no rl or wl" ;;
        loader) rk_rl parameter "$run/parameter-rl.img" ;;
        android) show "$rk rd 1" ;;
        proof)
            rk_rl parameter "$run/parameter-rl.img"
            if [[ $p == backup ]]; then
                rk_rl backup "$parts/backup-rl1.img"
                put backup "$parts/backup-rl1.img"
            else
                rk_rl cache "$parts/cache-live.img.part"
                put cache "$parts/cache-live.img"
            fi
            show "$rk rd 1"
            ;;
        back)
            rk_rl parameter "$run/parameter-rl.img"
            put backup "$parts/backup.img"
            if [[ -f $parts/cache-live.img ]]; then
                put cache "$parts/cache-live.img"
            else
                put cache "$parts/cache.img"
            fi
            rk_rl misc "$run/misc-rl.img"
            say "when misc differs from its cut:"
            put misc "$parts/misc.img"
            say "when install.txt holds a funeOS data write since the last back:"
            put userdata "$parts/userdata.img"
            say "then:"
            put resource "$parts/resource.img"
            put boot "$parts/boot.img"
            show "$rk rd 1"
            ;;
        system)
            rk_rl parameter "$run/parameter-rl.img"
            put backup "$images/system.img"
            show "$rk rd 1"
            ;;
        oneshot) say "oneshot writes recovery over Android adb with dd, no rl or wl" ;;
        commit)
            rk_rl parameter "$run/parameter-rl.img"
            put boot "$images/boot.img"
            put recovery "$parts/recovery.img"
            show "$rk rd 1"
            ;;
        boot-back)
            rk_rl parameter "$run/parameter-rl.img"
            rk_rl misc "$run/misc-rl.img"
            say "when misc differs from its cut:"
            put misc "$parts/misc.img"
            say "when resource-prev.img is kept:"
            put resource "$parts/resource-prev.img"
            say "when boot-prev.img is kept:"
            put boot "$parts/boot-prev.img"
            show "$rk rd 1"
            ;;
        dev | data)
            [[ $v == dev ]] || set -- dev data
            [[ " ${*:2} " != *" data "* ]] || fresh_data
            [[ " ${*:2} " != *" resource "* ]] || logo_patch "$parts/resource.img" "$run/resource.img"
            rk_rl parameter "$run/parameter-rl.img"
            [[ " ${*:2} " != *" boot "* ]] || rk_rl boot "$parts/boot-prev.img.part"
            if [[ " ${*:2} " == *" resource "* ]]; then
                rk_rl resource "$parts/resource-prev.img.part"
                logo_patch "$parts/resource-prev.img" "$run/resource.img"
            fi
            [[ " ${*:2} " != *" data "* ]] || put userdata "$run/data.img"
            if (($# > 1)); then
                rk_rl misc "$run/misc-rl.img"
                say "when a byte of misc is not zero:"
                put misc "$run/misc-zero.img"
            fi
            [[ " ${*:2} " != *" system "* ]] || put backup "$images/system.img"
            [[ " ${*:2} " != *" resource "* ]] || put resource "$run/resource.img"
            [[ " ${*:2} " != *" boot "* ]] || put boot "$images/boot.img"
            (($# == 1)) || show "$rk rd 1"
            ;;
    esac
}

run_verb() {
    local at
    shift
    case $verb in
        reads | card | loader | android | back | system | commit | data | boot-back) (($# == 0)) || usage ;;
        proof) (($# == 1)) && [[ $1 == backup || $1 == cache ]] || usage ;;
        oneshot) (($# == 1 || $# == 2)) && [[ $1 == boot.img && ${2:-data} == data ]] || usage ;;
        dev)
            for at in "$@"; do
                case $at in boot | system | data | resource) ;; *) usage ;; esac
            done
            ;;
    esac
    [[ -n $serial ]] || usage
    [[ -n $heldx && -x $heldx ]] || die "no FUNEOS_DX160_HELD executable, run before each change of the unit's state"
    if [[ -n $run ]]; then
        outside "$run" "the run dir"
        [[ -d $run ]] || die "no run dir $run"
    else
        run=$work/dx160-runs/$verb-$(date +%Y%m%d-%H%M%S)
        outside "$run" "the run dir"
        mkdir -p "$work/dx160-runs"
        mkdir "$run"
    fi
    say "$verb${1:+ $*} start $(date '+%F %T'), unit $serial at usb:$upath, run dir $run, $0 md5 $(md5 "$0")"
    [[ $verb == commit ]] || rm -f "$parts/devloader.txt"
    at=$(found) || hand "$at"
    say "unit: $at"
    "cmd_${verb//-/_}" "$@"
    say "$verb${1:+ $*} done"
}

main() {
    local b
    while (($#)); do
        case $1 in
            -s) serial=${2:-}; shift 2 || usage ;;
            *) break ;;
        esac
    done
    (($#)) || usage
    case $1 in
        reads | card | loader | android | proof | back | system | oneshot | commit | data | dev | boot-back)
            verb=$1
            b=$(usb_form)
            [[ -z $b ]] || die "$b"
            trap finish EXIT
            ;;
        parts | dry) ;;
        *) usage ;;
    esac
    [[ -z $serial || $serial =~ ^[0-9A-Za-z]{8,}$ ]] || usage
    work=$(realpath -e -- "${FUNEOS_WORK:-$repo/work}") || die "no ${FUNEOS_WORK:-$repo/work}"
    if [[ -n ${FUNEOS_DX160_PARTS:-} ]]; then
        parts=$(realpath -e -- "$(dirname -- "$FUNEOS_DX160_PARTS")") || die "no $(dirname -- "$FUNEOS_DX160_PARTS")"
        parts+=/$(basename -- "$FUNEOS_DX160_PARTS")
    else
        parts=$work/dx160-stock/dx160/parts
    fi
    if [[ -n $backup ]]; then
        bk=$(realpath -e -- "$backup") || die "no backup dir $backup"
    fi
    images=${images:-$work/out/dx160}
    outside "$parts" "the parts dir"
    [[ -z $cardhome ]] || outside "$cardhome" "the card dir"
    case $1 in
        parts) (($# == 1)) || usage; cmd_parts ;;
        dry) shift; cmd_dry "$@" ;;
        *) run_verb "$@" ;;
    esac
}

[[ ${BASH_SOURCE[0]} != "$0" ]] || main "$@"
