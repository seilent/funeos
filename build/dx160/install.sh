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
serial=
bk=
run_s=60
loader_s=90
boot_s=240
long_s=3600
rec_bytes=42774528
rec_sha1=0607e1d3a878251f793a6765819f84de410b570c
boot_md5=f0515c4f8f7fe07a105897683a5b060a
empty_md5=d41d8cd98f00b204e9800998ecf8427e
c_rockusb=10
c_funeos=11
c_card=12
c_written=13
c_unknown=14
cuts=(parameter boot recovery backup system cache misc)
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
pnames=()
declare -A plba=([parameter]=0) pcnt=([parameter]=8192)

usage() {
    cat >&2 <<EOF
usage: build/dx160/install.sh parts
       build/dx160/install.sh -s <serial> reads|card|loader|android|back
       build/dx160/install.sh -s <serial> proof backup|cache
       build/dx160/install.sh dry parts|reads|card|loader|android|back|proof backup|proof cache
<serial> is the unit's Android serial (adb devices).
parts cuts the parameter block (LBA 0 to 8191), boot, recovery, backup, system, cache and misc from
\$FUNEOS_DX160_BACKUP/dx160-emmc.img (the eMMC from LBA 0, only read) into \$FUNEOS_DX160_PARTS (default
\$FUNEOS_WORK/dx160/parts), once, with md5.txt, dumpe2fs -h of the cache and system cuts and the stock recovery
ramdisk's rc, prop and fstab files in recovery-rd/.
reads: boot, system and misc md5 against the cuts, the recovery SHA1, partition uevents, mmcblk types, card mounts,
NLS symbols, power supplies and loop devices, on Android with adb root, into <run dir>/reads.txt.
card: the card image into \$FUNEOS_DX160_CARD (dir 700) as dx160-card-<date>.img, md5 equal to the unit's.
loader: rockusb from Android, recovery or funeOS adb, the parameter block read equal to the cut.
android: rd 1 from rockusb, then Android up.
proof: a partition read in loader mode and written back as read, then Android up.
back: backup, cache (cache-live.img from proof cache, else the cut), misc when it differs, then boot, then Android up.
dry prints the rkdeveloptool rl and wl of a verb with LBA and count from the parameter cut.
The unit verbs run the executable \$FUNEOS_DX160_HELD under timeout 60 before each change of the unit's state and stop
unless it exits 0; without it they refuse. Run dir: \$FUNEOS_DX160_RUN (default \$FUNEOS_WORK/dx160/runs/<verb>-<time>).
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
    dd if="$dump" of="$f" bs=4194304 iflag=skip_bytes,count_bytes skip=$((plba[$1] * 512)) count=$((pcnt[$1] * 512)) status=none &&
        [[ $(stat -c %s "$f") == $((pcnt[$1] * 512)) ]] || die "the cut of $1 from $dump failed"
    return 0
}

cut_check() {
    local f=$parts/$1.img want
    want=$(listed "$parts/md5.txt" "$1.img")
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

rk_loc() {
    local l
    l=$(timeout "$run_s" "$rk" ld 2> /dev/null) || true
    [[ $(grep -c 'DevNo=' <<< "$l") == 1 && $l == *Loader* && $l =~ LocationID=([0-9A-Fa-f]+) ]] || return 1
    echo "${BASH_REMATCH[1]}"
    return 0
}

same_loader() {
    local l
    l=$(rk_loc) || l=
    [[ -n $loc && $l == "$loc" ]] && return 0
    say "rockusb reads LocationID ${l:-none}, this run's is ${loc:-unset}"
    return 1
}

where() {
    local d s t
    d=$(timeout "$run_s" "$adb_bin" devices < /dev/null 2> /dev/null) || d=
    while IFS=$'\t' read -r s t; do
        if [[ $s == "$serial" ]]; then
            case $t in
                device) echo android ;;
                recovery) echo recovery ;;
                *) echo "adb-$t" ;;
            esac
            return 0
        fi
        if [[ $s == fune_dx160_* && $t == device ]]; then
            echo funeos
            return 0
        fi
    done <<< "$d"
    if rk_loc > /dev/null; then
        echo loader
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
            android | recovery | funeos | loader)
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

fune_serial() {
    local d s t
    d=$(timeout "$run_s" "$adb_bin" devices < /dev/null 2> /dev/null) || return 1
    while IFS=$'\t' read -r s t; do
        if [[ $s == fune_dx160_* && $t == device ]]; then
            echo "$s"
            return 0
        fi
    done <<< "$d"
    return 1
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

root() {
    rooted=1
    held && timeout "$run_s" "$adb_bin" -s "$serial" root < /dev/null > /dev/null && sleep 3 &&
        timeout "$run_s" "$adb_bin" -s "$serial" wait-for-device < /dev/null && [[ $(ash "$serial" 'id -u') == 0 ]] && return 0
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
    echo $((60 + $1 / 4096))
}

rk_rl() {
    local l=${plba[$1]} c=${3:-${pcnt[$1]}}
    show "$rk rl $l $c $2    $1"
    ((dry)) && return 0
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
    held && same_loader && wrote+=" $1" && rk_wl "$1" "$2" && rk_rl "$1" "$b" $((n / 512)) ||
        die "the write of $1 failed, or the unit is not held or not this run's rockusb"
    got=$(md5 "$b")
    [[ $got == "$3" ]] || die "$1 reads back md5 $got after the write, want $3"
    rm -f "${b:?}"
    say "$1 written and read back equal, md5 $3"
    return 0
}

hand() {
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
            f=$(fune_serial) || die "funeOS adb is gone"
            show "$adb_bin -s $f shell echo loader > /tmp/funeos-rebootcmd && reboot    under /tmp/funeos-devlock"
            held && took=1 && got=$(ash "$f" "umask 077; mkdir /tmp/funeos-devlock 2> /dev/null || { echo held; exit 0; }; echo dx160-$verb > /tmp/funeos-devlock/owner && echo loader > /tmp/funeos-rebootcmd && echo sent && reboot || { rm -f /tmp/funeos-rebootcmd; rm -rf /tmp/funeos-devlock; echo failed; }") ||
                got=
            [[ $got == sent ]] || die "the funeOS reboot to the loader: ${got:-no answer}"
            await_loader "$loader_s" || die "no rockusb within $loader_s s of the funeOS reboot"
            ;;
    esac
    loc=$(rk_loc) || die "rockusb is gone"
    l=$(timeout "$run_s" "$rk" ld 2>&1) || true
    say "rockusb: ${l//$'\n'/ }"
    rk_rl parameter "$run/parameter-rl.img" && [[ $(md5 "$run/parameter-rl.img") == "$(listed "$parts/md5.txt" parameter.img)" ]] ||
        die "the parameter block read in loader mode differs from $parts/parameter.img, no write"
    say "parameter block equal to the cut, LocationID $loc"
    return 0
}

rd_android() {
    show "$rk rd 1"
    held && { [[ -z $loc ]] || same_loader; } && timeout "$run_s" "$rk" rd 1 >> "$run/rk.out" 2>&1 && await_android && return 0
    return 1
}

to_android() {
    rd_android || die "Android not up within $boot_s s of rd 1"
    say "Android up"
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
    rm -f "${run:?}/misc-rl.img" "${run:?}/backup-back.img" "${run:?}/cache-back.img" "${run:?}/misc-back.img" "${run:?}/boot-back.img"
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
        recovery) c=$c_unknown t="recovery adb" ;;
        none) c=$c_unknown t="no adb, no rockusb: loader mode by hand (power off, hold Play, plug USB)" ;;
        *) c=$c_unknown t="$at" ;;
    esac
    say "end class $c: $t; $verb rc $rc${wrote:+, written:$wrote}"
    exit "$c"
}

cmd_parts() {
    local n sum
    [[ -n $dump && -f $dump ]] || die "no FUNEOS_DX160_BACKUP/dx160-emmc.img"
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

cmd_card() {
    local got n bytes avail vid vst vu p before after name img sum
    [[ -n $cardhome ]] || die "no FUNEOS_DX160_CARD"
    undo=card_undo
    [[ $(where) == android ]] && android_up || die "card starts from Android up"
    got=$(ash "$serial" 'readlink /sys/block/mmcblk0; cat /sys/block/mmcblk0/size') || die "no mmcblk0 on the unit"
    [[ ${got%%$'\n'*} == *ff0c0000.dwmmc* ]] || die "mmcblk0 is not on ff0c0000.dwmmc: ${got%%$'\n'*}"
    n=${got##*$'\n'}
    [[ $n =~ ^[0-9]+$ ]] || die "mmcblk0 size reads $n"
    bytes=$((n * 512))
    if [[ -d $cardhome ]]; then
        [[ $(stat -c %a "$cardhome") == 700 ]] || die "$cardhome is mode $(stat -c %a "$cardhome"), want 700"
    else
        mkdir -m 700 "$cardhome"
    fi
    avail=$(df -B1 --output=avail "$cardhome") || die "df of $cardhome failed"
    avail=${avail##*$'\n'}
    avail=${avail// /}
    [[ $avail =~ ^[0-9]+$ ]] || die "df of $cardhome reads $avail"
    ((avail >= bytes + bytes / 10)) || die "$cardhome has $avail bytes free, the $bytes byte card wants $((bytes + bytes / 10))"
    root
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
    read -r vid vst vu <<< "$got"
    [[ $vid =~ ^public:[0-9]+,[0-9]+$ ]] || die "no card volume: ${got:-nothing}"
    case $vst in
        mounted)
            show "$adb_bin -s $serial shell sm unmount $vid"
            held && vol=$vid && ash "$serial" "sm unmount $vid" > /dev/null && vol_wait unmounted || die "sm unmount $vid failed"
            ;;
        unmounted) say "the card volume $vid is unmounted already" ;;
        *) die "the card volume $vid reads $vst" ;;
    esac
    got=$(ash "$serial" 'cat /proc/mounts') && [[ $got != *mmcblk0* && $got != *"$vid"* && $got != *"/mnt/media_rw/$vu "* ]] ||
        die "the card is still mounted after sm unmount"
    after=$(resumed)
    [[ $vst != mounted ]] ||
        stopped+="${stopped:+; }the processes vold ended at the unmount (resumed ${before:-none} before, ${after:-none} after)"
    name=dx160-card-$(date +%Y%m%d-%H%M).img
    img=$cardhome/$name
    [[ ! -e $img && ! -e $img.part ]] || die "$img exists"
    cardpart=$img.part
    show "$adb_bin -s $serial exec-out dd if=/dev/block/mmcblk0 bs=1048576 > $cardpart"
    timeout "$long_s" "$adb_bin" -s "$serial" exec-out 'dd if=/dev/block/mmcblk0 bs=1048576 2> /dev/null' < /dev/null > "$cardpart" ||
        die "the card read over adb failed"
    n=$(stat -c %s "$cardpart")
    [[ $n == "$bytes" ]] || die "the card read gave $n bytes, want $bytes"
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
In force: $name, md5 $sum, $bytes bytes, card volume $vid $vu, read $(date '+%F %T').
EOF
    say "card image $img, md5 $sum, $bytes bytes, in force"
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
    local n got want lf ls
    local -A sum
    table
    undo=back_undo
    grep -q '^backup pass ' "$parts/proof.txt" 2> /dev/null && grep -q '^cache pass ' "$parts/proof.txt" ||
        die "back runs only after proof backup and proof cache passed ($parts/proof.txt)"
    for n in backup misc boot; do
        cut_check "$n"
        sum[$n]=$(listed "$parts/md5.txt" "$n.img")
    done
    if [[ -f $parts/cache-live.img ]]; then
        lf=$parts/cache-live.img
        ls=$(listed "$parts/live-md5.txt" cache-live.img)
        [[ -n $ls && $(md5 "$lf") == "$ls" ]] || die "$lf is not md5 ${ls:-listed} in $parts/live-md5.txt"
    else
        cut_check cache
        lf=$parts/cache.img
        ls=$(listed "$parts/md5.txt" cache.img)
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
    put boot "$parts/boot.img" "${sum[boot]}"
    to_android
    root
    for n in boot system; do
        want=$(listed "$parts/md5.txt" "$n.img")
        got=$(pmd5 "$n" $((pcnt[$n] * 512))) || got=
        [[ $got == "$want" ]] || die "$n on Android reads md5 ${got:-nothing}, the cut $want"
    done
    unroot || die "adb unroot failed"
    say "boot and system on Android equal to the cuts"
}

cmd_dry() {
    local v=${1:-} p=${2:-} n
    case $v in
        proof) [[ $p == backup || $p == cache ]] || usage ;;
        parts | reads | card | loader | android | back) [[ -z $p ]] || usage ;;
        *) usage ;;
    esac
    dry=1
    run='<run dir>'
    if [[ $v == parts ]]; then
        [[ -n $dump && -f $dump ]] || die "no FUNEOS_DX160_BACKUP/dx160-emmc.img"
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
            put boot "$parts/boot.img"
            show "$rk rd 1"
            ;;
    esac
}

run_verb() {
    local at
    shift
    case $verb in
        reads | card | loader | android | back) (($# == 0)) || usage ;;
        proof) (($# == 1)) && [[ $1 == backup || $1 == cache ]] || usage ;;
    esac
    [[ -n $serial ]] || usage
    [[ -n $heldx && -x $heldx ]] || die "no FUNEOS_DX160_HELD executable, run before each change of the unit's state"
    if [[ -n $run ]]; then
        outside "$run" "the run dir"
        [[ -d $run ]] || die "no run dir $run"
    else
        run=$work/dx160/runs/$verb-$(date +%Y%m%d-%H%M%S)
        outside "$run" "the run dir"
        mkdir -p "$work/dx160/runs"
        mkdir "$run"
    fi
    say "$verb${1:+ $1} start $(date '+%F %T'), unit $serial, run dir $run, $0 md5 $(md5 "$0")"
    at=$(found) || hand "$at"
    say "unit: $at"
    "cmd_$verb" "$@"
    say "$verb${1:+ $1} done"
}

main() {
    while (($#)); do
        case $1 in
            -s) serial=${2:-}; shift 2 || usage ;;
            *) break ;;
        esac
    done
    (($#)) || usage
    case $1 in
        reads | card | loader | android | proof | back)
            verb=$1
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
        parts=$work/dx160/parts
    fi
    if [[ -n $backup ]]; then
        bk=$(realpath -e -- "$backup") || die "no backup dir $backup"
    fi
    outside "$parts" "the parts dir"
    [[ -z $cardhome ]] || outside "$cardhome" "the card dir"
    case $1 in
        parts) (($# == 1)) || usage; cmd_parts ;;
        dry) shift; cmd_dry "$@" ;;
        *) run_verb "$@" ;;
    esac
}

[[ ${BASH_SOURCE[0]} != "$0" ]] || main "$@"
