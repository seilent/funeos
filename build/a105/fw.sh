#!/usr/bin/env bash
set -euo pipefail
umask 022

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
bringup=${FUNEOS_A105_BRINGUP:-0}
[[ $bringup == 0 || $bringup == 1 ]] || { echo "fw-a105: FUNEOS_A105_BRINGUP $bringup, want 0 or 1" >&2; exit 2; }
sfx=
[[ $bringup == 1 ]] && sfx=-bringup
dir=${FUNEOS_A105_SCRATCH:-$work/a105-fw$sfx}
out=$work/out/a105$sfx
table=$repo/kernel/boards/a105/kernel.txt
kernel=${FUNEOS_A105_KERNEL:-$repo/$(awk '$1 == "dir" {print $2}' "$table")}
stock=${FUNEOS_A105_STOCK:-$repo/work/nw-a105/ota/img000}
bootb_src=${FUNEOS_A105_BOOTB:-$repo/work/nw-a105/root/ap/apatch-boot-r2.img}
bootb_md5s=$(awk '$2 == "bootb" {printf "%s ", $3}' "$repo/build/a105/stock.txt")
outb=$out/slot-b
image=funeos-fw:$(cat "$repo/build/lib/container/Containerfile" "$repo/build/lib/container/ubi-requirements.txt" | sha256sum | cut -c1-12)
pm=(podman)
[[ -z ${FUNEOS_PODMAN_ROOT:-} ]] || pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
epoch=${SOURCE_DATE_EPOCH:-${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2> /dev/null || date +%s)}}
[[ $epoch =~ ^[0-9]+$ ]] || { echo "fw-a105: SOURCE_DATE_EPOCH $epoch, want seconds" >&2; exit 2; }
boot_max=50331648
dtbo_max=4194304
vbmeta_max=1048576
system_max=3145728000
base=0x40400000
cmdline_stock="init=/init androidboot.console=ttymxc1 androidboot.hardware=icx1293 cma=800M@0x400M-0xb7fM androidboot.primary_display=imx-drm firmware_class.path=/vendor/firmware transparent_hugepage=never androidboot.displaymode=720p buildvariant=user"
cmdline="$cmdline_stock rootfstype=squashfs gpt_disk=mmcblk2 imx2_wdt.timeout=60 galcore.recovery=1"
shared=(usr/bin/funeos.sh usr/libexec/funeos-bounded.sh etc/init.d/S92_03_start_music_player
    usr/libexec/funeos-bt/funeos-bt etc/funeos-bt/main.conf.in etc/funeos-bt/system.conf
    etc/funeos-bt/system.d/bluetooth.conf etc/funeos-bt/system.d/org.bluealsa.conf)
vfw=$repo/kernel/boards/a105/vendor-fw.txt
dt004=$repo/build/a105/dtbo-004.txt
fromx1600=(usr/libexec/funeos-wifi/funeos-wifi usr/libexec/funeos-wifi/udhcpc.script)
tools=(funeos funeos-abrefill funeos-fbmsg funeos-fatck funeos-syncfs funeos-fwsig funeos-wdt funeos-drmprobe funeos-gl)
dirs=(bin sbin usr usr/bin usr/sbin usr/share etc etc/init.d etc/funeos dev proc sys tmp data vendor mnt mnt/sd_0 root
    run var lib lib/firmware lib/modules)
rd_dirs=(bin sbin usr usr/bin usr/sbin usr/share etc etc/funeos dev proc sys)

die() {
    echo "fw-a105: $*" >&2
    exit 1
}

usage() {
    cat >&2 <<EOF
usage: build/a105/fw.sh rootfs
       build/a105/fw.sh pack
       build/a105/fw.sh upt
       build/a105/fw.sh verify
       build/a105/fw.sh all
Kernel: \$FUNEOS_A105_KERNEL (default the dir in kernel/boards/a105/kernel.txt), every file checked against that
table, its config with CONFIG_EXFAT_FS=y. Scratch: \$FUNEOS_A105_SCRATCH (default \$FUNEOS_WORK/a105-fw). Output:
\$FUNEOS_WORK/out/a105/.
\$FUNEOS_A105_BRINGUP=1 adds /etc/funeos/norefill (no A/B refill on any path) and builds into a105-fw-bringup and
out/a105-bringup. Stock 4.06
images for the verify comparisons: \$FUNEOS_A105_STOCK (default work/nw-a105/ota/img000). slot-b/boot_b.img is
the unit's slot b boot image with the recovery ramdisk in place of its own, kept out of md5.txt (its own
slot-b/md5.txt): \$FUNEOS_A105_BOOTB (default work/nw-a105/root/ap/apatch-boot-r2.img, the APatch r2 image; any
image of a bootb row in build/a105/stock.txt). upt writes \$FUNEOS_WORK/out/a105.upt (a105-bringup.upt
for a bring up build), container v2, from the packed system, dtbo, dtbo-004, vbmeta and boot images; a seq 0 build
signs it with the test key into a105.upt.sig, a release build is signed by fw-sign.sh. pack also writes dtbo-004.img
for icx1293_004: the six DTBs with the u32 property of build/a105/dtbo-004.txt (node path, name, value) added by
fdtput.
EOF
    exit 2
}

kv() {
    awk -v k="$1" '$1 == k {print $2}' "$table"
}

dt004_row() {
    [[ $(grep -c . "$dt004") == 1 ]] && read -r dn dp dv < "$dt004" && [[ $dn == /* && $dv =~ ^(0|[1-9][0-9]*)$ ]] ||
        die "$dt004 is not one node, property, value row"
}

release=$(kv release)
upt=$work/out/a105$sfx.upt

kernel_check() {
    local p want have
    [[ -d $kernel ]] || die "no kernel output $kernel"
    grep -qsx CONFIG_EXFAT_FS=y "$kernel/config" ||
        die "the card's exfat mount needs CONFIG_EXFAT_FS=y, $kernel/config does not have it"
    while read -r p want; do
        case $p in dir | rev | release) continue ;; esac
        [[ -f $kernel/$p ]] || die "no $kernel/$p"
        have=$(md5sum < "$kernel/$p" | cut -c1-32)
        [[ $have == "$want" ]] || die "$kernel/$p md5 $have, kernel/boards/a105/kernel.txt has $want"
    done < "$table"
    grep -qaF "Linux version $release (" "$kernel/Image" || die "$kernel/Image is not release $release"
}

inputs() {
    o=${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105
    adbd=${FUNEOS_ADBD_OUT:-$repo/build/pkg/adbd/out}
    mtp=${FUNEOS_MTP_OUT:-$repo/player/mtp/out}
    bb=$(BOARD=a105 FUNEOS_WORK=$repo/work "$repo/build/pkg/busybox.sh" a64)
    bb=${bb%/bin}
    e2fs=$("$repo/build/pkg/e2fsprogs.sh" a64)
    wpa=$(FUNEOS_PKG_ARCH=a64 "$repo/build/pkg/wpa_supplicant.sh")
    bt=${FUNEOS_BT_OUT:-$repo/player/bt/out-a64}
    for f in bluetoothd bluealsad btattach btmgmt dbus-daemon; do
        [[ -f $bt/bin/$f ]] || die "no $bt/bin/$f, run BOARD=a105 player/bt/build.sh"
    done
    BOARD=a105 FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
    avb=$("$repo/build/a105/avb/tools.sh")
    fonts=("$o/fonts/selawkl.ttf" "$o/fonts/selawk.ttf" "$o/fonts/selawkb.ttf" "$o/fonts/selawksl.ttf"
        "$o/fonts/OFL.txt")
    fall=("$o/fallback/default.otf" "$o/fallback/Korean.ttf")
    local f
    for f in "${tools[@]/#/$o/a64/}" "$o/seq" "${fonts[@]}" "${fall[@]}" "$o/ca/ca.der" "$o/ca/ca.idx"; do
        [[ -f $f ]] || die "no $f, run BOARD=a105 player/build.sh a64"
    done
    BOARD=a105 FUNEOS_BT_OUT=${FUNEOS_BT_OUT:-$repo/player/bt/out-a64} "$repo/player/bt/build.sh" check || exit 1
    [[ -f $adbd/a64/adbd ]] || die "no $adbd/a64/adbd, run build/pkg/adbd/build.sh"
    [[ -f $mtp/a64/umtprd ]] || die "no $mtp/a64/umtprd, run BOARD=a105 player/mtp/build.sh a64"
    [[ -f $bb/busybox.links ]] || die "no $bb/busybox.links, run BOARD=a105 build/pkg/busybox.sh a64"
    id=$(sed -n 's/^constexpr int kMtpId = \([0-9]*\);$/\1/p' "$repo/player/board/a105.h")
    gl=$(sed -n 's/^constexpr int kGlId = \([0-9]*\);$/\1/p' "$repo/player/board/a105.h")
    [[ -n $id ]] || die "no kMtpId in player/board/a105.h"
    [[ -n $gl ]] || die "no kGlId in player/board/a105.h"
}

fall_check() {
    local f want have
    for f in default.otf:cjk_sha Korean.ttf:hangul_sha; do
        want=$(sed -n "s/^${f#*:}=//p" "$repo/player/build.sh")
        have=$(sha256sum < "$1/${f%%:*}" | cut -c1-64)
        [[ -n $want && $have == "$want" ]] || die "$1/${f%%:*} sha256 $have, player/build.sh pins ${f#*:}=${want:-nothing}"
    done
}

add() {
    local mode=$1 src=$2 p=$3 from=$4
    [[ ! -e $stage/$p && ! -L $stage/$p ]] || die "$p is in more than one source"
    install -D -m "$mode" "$src" "$stage/$p"
    echo "./$p f $mode $from $src" >> "$manifest"
}

link() {
    local p=$1 target=$2
    [[ ! -e $stage/$p && ! -L $stage/$p ]] || die "$p is in more than one source"
    mkdir -p "$(dirname "$stage/$p")"
    ln -s "$target" "$stage/$p"
    echo "./$p l 777 link $target" >> "$manifest"
}

text() {
    local mode=$1 p=$2 g=$dir/gen/$2
    mkdir -p "$(dirname "$g")"
    cat > "$g"
    add "$mode" "$g" "$p" build
}

cmd_rootfs() {
    local p d f a m
    kernel_check
    inputs
    fall_check "$o/fallback"
    stage=$dir/stage
    manifest=$dir/a105.files
    rm -rf "$stage" "$dir/gen"
    mkdir -p "$stage"
    : > "$manifest"
    for d in "${dirs[@]}" "lib/modules/$release"; do
        m=755
        [[ $d == tmp ]] && m=1777
        install -d -m "$m" "$stage/$d"
        echo "./$d d $m build" >> "$manifest"
    done
    add 755 "$bb/bin/busybox" bin/busybox busybox
    while read -r a; do
        p=${a#/}
        [[ $p != bin/busybox && $p != sbin/mke2fs ]] || continue
        link "$p" "$(echo "$p" | sed 's|[^/]*/|../|g; s|[^/]*$||')bin/busybox"
    done < "$bb/busybox.links"
    link init bin/busybox
    link var/run ../run
    link var/lib /run/lib
    link etc/resolv.conf /run/resolv.conf
    for f in "${tools[@]}"; do
        add 755 "$o/a64/$f" "usr/bin/$f" player
    done
    if [[ -f $o/con && $(cat "$o/con") == 1 ]]; then
        [[ -f $o/a64/funeos-con ]] || die "FUNEOS_CON=1 build with no $o/a64/funeos-con"
        grep -qaF FUNECON_FD_CON_HELPER "$o/a64/funeos-con" || die "funeos-con carries no FD_CON tag"
        ! grep -qaF -- --test-serve "$o/a64/funeos-con" || die "funeos-con carries the --test-serve seam"
        grep -qaF FUNECON_FD_CON_PLAYER "$o/a64/funeos" || die "FUNEOS_CON=1 player carries no FD_CON tag"
        add 755 "$o/a64/funeos-con" usr/bin/funeos-con player
    fi
    helpers=$("$repo/build/lib/svcpack.sh" files a105 "$o") || die "svcpack.sh files a105 failed"
    while read -r m p f; do
        [[ -n $m ]] || continue
        add "$m" "$f" "$p" svcpack
    done <<< "$helpers"
    add 755 "$adbd/a64/adbd" usr/bin/adbd adbd
    add 755 "$e2fs/e2fsck" sbin/e2fsck e2fsprogs
    add 755 "$e2fs/mke2fs" sbin/mke2fs e2fsprogs
    add 644 "$e2fs/NOTICE" usr/share/doc/funeos/licenses/e2fsprogs.txt e2fsprogs
    add 755 "$mtp/a64/umtprd" usr/bin/umtprd mtp
    add 755 "$wpa/wpa_supplicant" usr/sbin/wpa_supplicant pkg
    for f in bluetoothd bluealsad; do
        add 755 "$bt/bin/$f" "usr/libexec/funeos-bt/$f" bt
    done
    for f in btattach btmgmt dbus-daemon; do
        add 755 "$bt/bin/$f" "usr/bin/$f" bt
    done
    while read -r p a m; do
        link "$p" "/vendor/$a"
    done < "$vfw"
    for f in "${fonts[@]}"; do
        add 644 "$f" "usr/share/funeos/fonts/${f##*/}" player
    done
    for f in "${fall[@]}"; do
        add 644 "$f" "usr/resource/fonts/${f##*/}" player
    done
    add 644 "$o/seq" etc/funeos/seq player
    add 644 "$o/ca/ca.der" usr/share/funeos/ca.der player
    add 644 "$o/ca/ca.idx" usr/share/funeos/ca.idx player
    add 644 "$repo/LICENSE" usr/share/doc/funeos/LICENSE repo
    add 644 "$repo/THIRD_PARTY.md" usr/share/doc/funeos/THIRD_PARTY.md repo
    add 644 "$bb/LICENSE" usr/share/doc/funeos/licenses/busybox.txt busybox
    for d in "$o/licenses" "$o/audio/a105/licenses" "$adbd/licenses" "$mtp/licenses" "$wpa/licenses" "$bt/licenses"; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        for f in "$d"/*.txt; do
            p=usr/share/doc/funeos/licenses/${f##*/}
            if [[ -e $stage/$p ]]; then
                cmp -s "$f" "$stage/$p" || die "$p differs between two license sources"
                continue
            fi
            add 644 "$f" "$p" license
        done
    done
    for p in "${shared[@]}"; do
        add "$( [[ -x $repo/build/rootfs/$p ]] && echo 755 || echo 644)" "$repo/build/rootfs/$p" "$p" player
    done
    for p in "${fromx1600[@]}"; do
        add "$( [[ -x $repo/build/x1600/rootfs/$p ]] && echo 755 || echo 644)" "$repo/build/x1600/rootfs/$p" "$p" x1600
    done
    while IFS= read -r p; do
        add "$( [[ -x $repo/build/a105/rootfs/$p ]] && echo 755 || echo 644)" "$repo/build/a105/rootfs/$p" "$p" a105
    done < <(cd "$repo/build/a105/rootfs" && find . -type f | sed 's|^\./||' | LC_ALL=C sort)
    add 644 "$repo/build/a105/stock.txt" etc/funeos/stock.txt a105
    for f in wlan.ko modules.dep; do
        add 644 "$kernel/lib/modules/$release/$f" "lib/modules/$release/$f" kernel
    done
    printf 'root:x:0:0:root:/root:/bin/sh\nmtp:x:%s:%s:mtp:/:/bin/false\ngl:x:%s:%s:gl:/:/bin/false\n' "$id" "$id" "$gl" "$gl" |
        text 644 etc/passwd
    printf 'root:x:0:\nmtp:x:%s:\ngl:x:%s:\n' "$id" "$gl" | text 644 etc/group
    printf 'root:*:0:0:99999:7:::\nmtp:*:0:0:99999:7:::\ngl:*:0:0:99999:7:::\n' | text 600 etc/shadow
    "$repo/build/lib/vfatopts.sh" a105 | text 644 etc/funeos/vfat.opts
    "$repo/build/lib/vfatopts.sh" a105 group | text 644 etc/funeos/card.opts
    [[ $bringup == 0 ]] || echo bringup | text 644 etc/funeos/norefill
    (cd "$stage" && find . -mindepth 1 -type d | LC_ALL=C sort) | while IFS= read -r d; do
        awk -v p="$d" '$1 == p {f = 1} END {exit !f}' "$manifest" || echo "$d d 755 build" >> "$manifest"
    done
    find "$stage" -exec touch -h -d "@$epoch" {} +
    rm -f "$dir/system.new"
    "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
    "${pm[@]}" run --rm --network none -v "$dir:/w" "$image" mksquashfs /w/stage /w/system.new -comp gzip -b 131072 \
        -noappend -no-xattrs -all-root -quiet -no-progress -all-time "$epoch" -mkfs-time "$epoch" > /dev/null
    truncate -s %4096 "$dir/system.new"
    (( $(stat -c %s "$dir/system.new") <= system_max )) || die "system.img $(stat -c %s "$dir/system.new") bytes, the system partition holds $system_max"
    mkdir -p "$out"
    mv "$dir/system.new" "$out/system.img"
    echo "fw-a105: $out/system.img $(stat -c %s "$out/system.img") bytes, $(wc -l < "$manifest") entries"
}

cmd_ramdisk() {
    local img=$1 manifest=$2 stage=$3 conf=$4 p d a f
    rm -rf "$stage"
    mkdir -p "$stage"
    : > "$manifest"
    for d in "${rd_dirs[@]}"; do
        install -d -m 755 "$stage/$d"
        echo "./$d d 755 build" >> "$manifest"
    done
    install -d -m 1777 "$stage/tmp"
    echo "./tmp d 1777 build" >> "$manifest"
    echo "./dev/console c 600 node 5:1" >> "$manifest"
    add 755 "$repo/build/a105/recovery/init" init a105-recovery
    add 755 "$bb/bin/busybox" bin/busybox busybox
    while read -r a; do
        p=${a#/}
        [[ $p != bin/busybox ]] || continue
        link "$p" "$(echo "$p" | sed 's|[^/]*/|../|g; s|[^/]*$||')bin/busybox"
    done < "$bb/busybox.links"
    add 755 "$o/a64/funeos" usr/bin/funeos player
    add 755 "$o/a64/funeos-abrefill" usr/bin/funeos-abrefill player
    add 755 "$adbd/a64/adbd" usr/bin/adbd adbd
    add 755 "$repo/build/a105/rootfs/sbin/usb_adb_enable.sh" sbin/usb_adb_enable.sh a105
    add 755 "$repo/build/a105/rootfs/etc/init.d/S05adb" etc/init.d/S05adb a105
    add 644 "$o/seq" etc/funeos/seq player
    for f in "${fonts[@]}"; do
        add 644 "$f" "usr/share/funeos/fonts/${f##*/}" player
    done
    add 644 "$conf" etc/funeos/ab.conf a105
    add 644 "$repo/build/a105/rootfs/etc/funeos/board" etc/funeos/board a105
    add 644 "$repo/LICENSE" usr/share/doc/funeos/LICENSE repo
    add 644 "$repo/THIRD_PARTY.md" usr/share/doc/funeos/THIRD_PARTY.md repo
    add 644 "$bb/LICENSE" usr/share/doc/funeos/licenses/busybox.txt busybox
    for d in "$o/licenses" "$o/audio/a105/licenses" "$adbd/licenses"; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        for f in "$d"/*.txt; do
            add 644 "$f" "usr/share/doc/funeos/licenses/${f##*/}" license
        done
    done
    (cd "$stage" && find . -mindepth 1 -type d | LC_ALL=C sort) | while IFS= read -r d; do
        awk -v p="$d" '$1 == p {f = 1} END {exit !f}' "$manifest" || echo "$d d 755 build" >> "$manifest"
    done
    python3 - "$stage" "$manifest" "$epoch" "$img" <<'EOF'
import gzip, os, sys
stage, manifest, epoch, out = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
kinds = {"d": 0o040000, "f": 0o100000, "l": 0o120000, "c": 0o020000}
rows = sorted(line.rstrip("\n").split(" ", 4) for line in open(manifest))
blob = bytearray()
def entry(ino, name, mode, nlink, data, rmaj=0, rmin=0):
    n = name.encode() + b"\0"
    h = b"070701" + b"".join(b"%08X" % v for v in (ino, mode, 0, 0, nlink, epoch, len(data), 0, 0, rmaj, rmin, len(n), 0))
    blob.extend(h + n + b"\0" * (-(len(h) + len(n)) % 4) + data + b"\0" * (-len(data) % 4))
for ino, (p, t, m, frm, *src) in enumerate(rows, 1):
    name, full = p[2:], os.path.join(stage, p[2:])
    if t == "f":
        data = open(full, "rb").read()
    elif t == "l":
        data = os.readlink(full).encode()
    else:
        data = b""
    major, minor = map(int, src[0].split(":")) if t == "c" else (0, 0)
    entry(ino, name, kinds[t] | (0o777 if t == "l" else int(m, 8)), 2 if t == "d" else 1, data, major, minor)
entry(0, "TRAILER!!!", 0, 1, b"")
blob.extend(b"\0" * (-len(blob) % 512))
with open(out, "wb") as f:
    f.write(gzip.compress(bytes(blob), 9, mtime=0))
EOF
    echo "fw-a105: recovery ramdisk ${img##*/} $(stat -c %s "$img") bytes, $(wc -l < "$manifest") entries"
}

cmd_bootb() {
    local have
    [[ -f $bootb_src ]] || die "no slot b boot image $bootb_src, set FUNEOS_A105_BOOTB"
    have=$(md5sum < "$bootb_src" | cut -c1-32)
    [[ " $bootb_md5s " == *" $have "* ]] || die "$bootb_src md5 $have, not one of $bootb_md5s"
    rm -f "$out/boot_b.img"
    mkdir -p "$outb"
    python3 - "$bootb_src" "$dir/ramdisk-b.img" "$outb/boot_b.img" <<'EOF'
import struct, sys
src, rd, out = sys.argv[1:4]
d = bytearray(open(src, "rb").read())
r = open(rd, "rb").read()
ksz, rsz, page = struct.unpack_from("<I", d, 8)[0], struct.unpack_from("<I", d, 16)[0], struct.unpack_from("<I", d, 36)[0]
at = page + -(-ksz // page) * page
old_end = at + -(-rsz // page) * page
new_end = at + -(-len(r) // page) * page
assert new_end <= old_end, f"ramdisk {len(r)} bytes, the slot b image holds {old_end - at}"
struct.pack_into("<I", d, 16, len(r))
d[at:old_end] = r + bytes(old_end - at - len(r))
open(out, "wb").write(bytes(d))
EOF
    {
        echo "source $bootb_src $have"
        echo "gate a105-install --boot-b with the proof line: slot b ramdisk $(md5sum < "$outb/boot_b.img" | cut -c1-32) proven on <serial> (a105-install 601cdb9b)"
    } > "$outb/build.txt"
    (cd "$outb" && md5sum boot_b.img > md5.txt)
    echo "fw-a105: slot-b/boot_b.img from ${bootb_src##*/} ($have) with the slot b recovery ramdisk"
}

cmd_pack() {
    local a=() b=() i dn dp dv
    kernel_check
    inputs
    [[ -f $out/system.img ]] || die "no $out/system.img, run build/a105/fw.sh rootfs"
    mkdir -p "$dir" "$out"
    printf 'other=funeos\nown=stock\n' > "$dir/ab-b.conf"
    cmd_ramdisk "$dir/ramdisk.img" "$dir/ramdisk.files" "$dir/rd" "$repo/build/a105/rootfs/etc/funeos/ab.conf"
    cmd_ramdisk "$dir/ramdisk-b.img" "$dir/ramdisk-b.files" "$dir/rd-b" "$dir/ab-b.conf"
    cmd_bootb
    python3 "$avb/mkbootimg.py" --header_version 1 --kernel "$kernel/Image" --ramdisk "$dir/ramdisk.img" \
        --base "$base" --kernel_offset 0x80000 --ramdisk_offset 0x3200000 --second_offset 0x3000000 \
        --tags_offset 0x100 --pagesize 2048 --os_version 9.0.0 --os_patch_level 2021-11 --cmdline "$cmdline" \
        -o "$out/boot.img"
    python3 - "$out/boot.img" "$base" <<'EOF'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    f.seek(28)
    f.write(struct.pack("<I", int(sys.argv[2], 0) + 0x3000000))
EOF
    dt004_row
    rm -rf "$dir/dtb-004"
    mkdir -p "$dir/dtb-004"
    for i in 0 1 2 3 4 5; do
        a+=("$kernel/dtb/sony-imx8mm-icx1293-$i.dtb" "--id=$i")
        b+=("$dir/dtb-004/sony-imx8mm-icx1293-$i.dtb" "--id=$i")
        cp "$kernel/dtb/sony-imx8mm-icx1293-$i.dtb" "$dir/dtb-004/"
    done
    python3 "$avb/mkdtboimg.py" create "$out/dtbo.img" --page_size=2048 "${a[@]}" > /dev/null
    "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
    "${pm[@]}" run --rm --network none -v "$dir/dtb-004:/w" "$image" sh -c \
        'for f in /w/*.dtb; do fdtput -t u "$f" "$1" "$2" "$3" || exit 1; done' sh "$dn" "$dp" "$dv" ||
        die "fdtput $dn $dp $dv failed"
    python3 "$avb/mkdtboimg.py" create "$out/dtbo-004.img" --page_size=2048 "${b[@]}" > /dev/null
    python3 "$avb/avbtool.py" make_vbmeta_image --flags 3 --rollback_index 0 --padding_size 4096 \
        --output "$out/vbmeta.img"
    head -c "$vbmeta_max" /dev/zero > "$out/vbmeta-zero.img"
    (( $(stat -c %s "$out/boot.img") <= boot_max )) || die "boot.img above $boot_max bytes"
    (( $(stat -c %s "$out/dtbo.img") <= dtbo_max )) || die "dtbo.img above $dtbo_max bytes"
    (( $(stat -c %s "$out/dtbo-004.img") <= dtbo_max )) || die "dtbo-004.img above $dtbo_max bytes"
    {
        echo "kernel $(kv rev) $kernel"
        echo "release $release"
        echo "cmdline $cmdline"
        echo "vbmeta flags 3"
        echo "bringup $bringup"
        echo "boot_b slot-b/boot_b.img, not in md5.txt, flashed only through the slot-b/build.txt gate"
        echo "dtbo-004 dtbo-004.img md5 $(md5sum < "$out/dtbo-004.img" | cut -c1-32) icx1293_004 $dn $dp $dv"
    } > "$out/build.txt"
    (cd "$out" && md5sum boot.img dtbo.img dtbo-004.img system.img vbmeta.img vbmeta-zero.img > md5.txt)
    echo "fw-a105: packed $out:"
    sed 's/^/fw-a105:   /' "$out/md5.txt"
}

nls() {
    local w o v n=0
    for w in $(cat "$@" | tr , ' '); do
        case $w in
            codepage=*) o=NLS_CODEPAGE_${w#*=} ;;
            iocharset=*) v=${w#*=}; o=NLS_$(echo "$v" | tr 'a-z-' 'A-Z_') ;;
            *) continue ;;
        esac
        grep -qx "CONFIG_$o=y" "$kernel/config" || die "$w needs CONFIG_$o=y, $kernel/config does not have it"
        n=$((n + 1))
    done
    echo "fw-a105: card mount options: $n codepage and iocharset words, each built into the kernel"
}

ext4_features() {
    local f=$1/ext4.img w n=0
    local ok=(has_journal ext_attr resize_inode dir_index filetype extent 64bit flex_bg ea_inode mmp inline_data encrypt
        metadata_csum_seed large_dir sparse_super large_file uninit_bg dir_nlink extra_isize huge_file bigalloc
        metadata_csum quota project)
    rm -f "$f"
    truncate -s 64M "$f"
    MKE2FS_CONFIG=$2 mke2fs -q -F -t ext4 "$f" > /dev/null || die "mke2fs with the image's mke2fs.conf failed"
    for w in $(dumpe2fs -h "$f" 2> /dev/null | sed -n 's/^Filesystem features: *//p'); do
        [[ " ${ok[*]} " == *" $w "* ]] || die "mke2fs.conf gives ext4 feature $w, which the 4.14 ext4 does not mount read write"
        n=$((n + 1))
    done
    rm -f "$f"
    (( n > 0 )) || die "no ext4 features read from dumpe2fs"
    echo "fw-a105: mke2fs.conf: $n ext4 features, each one 4.14 mounts read write (no orphan_file)"
}

rd_check() {
    python3 - "$1" "$2" "$epoch" "$3" "$adbd/licenses" <<'EOF' || die "${1##*/}: recovery ramdisk check failed"
import gzip, os, struct, sys
img, manifest, epoch, conf, adbd_lic = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4], sys.argv[5]
d = open(img, "rb").read()
ksz, rsz, page = struct.unpack_from("<I", d, 8)[0], struct.unpack_from("<I", d, 16)[0], struct.unpack_from("<I", d, 36)[0]
at = page + -(-ksz // page) * page
blob = gzip.decompress(d[at:at + rsz])
got, at = {}, 0
while True:
    assert blob[at:at + 6] == b"070701", f"newc magic at {at}"
    v = [int(blob[at + 6 + 8 * i:at + 14 + 8 * i], 16) for i in range(13)]
    at += 110
    name = blob[at:at + v[11] - 1].decode()
    at += v[11] + (-(110 + v[11]) % 4)
    data = blob[at:at + v[6]]
    at += v[6] + (-v[6] % 4)
    if name == "TRAILER!!!":
        break
    assert name not in got, f"{name} twice"
    assert v[0] not in {g[0][0] for g in got.values()}, f"{name}: inode {v[0]} twice"
    assert v[4] == (2 if v[1] >> 12 == 4 else 1), f"{name}: nlink {v[4]}"
    got[name] = (v, data)
assert not blob[at:].strip(b"\0"), "bytes after the trailer"
kinds = {"d": 0o040000, "f": 0o100000, "l": 0o120000, "c": 0o020000}
want = {}
for line in open(manifest):
    p, t, m, frm, *src = line.rstrip("\n").split(" ", 4)
    want[p[2:]] = (t, int(m, 8), src[0] if src else "")
assert set(got) == set(want), f"entries differ: {sorted(set(got) ^ set(want))[:10]}"
elf = 0
for name, (t, m, src) in want.items():
    v, data = got[name]
    mode = v[1]
    assert mode >> 12 == kinds[t] >> 12 and mode & 0o7777 == m, f"{name}: mode {mode:o}, built {t} {m:o}"
    assert v[2] == 0 and v[3] == 0 and v[5] == epoch, f"{name}: owner {v[2]}:{v[3]} or mtime {v[5]}"
    assert not mode & 0o6000, f"{name}: setuid or setgid"
    if t == "f":
        assert data == open(src, "rb").read(), f"{name}: content differs from {src}"
        if data[:4] == b"\x7fELF":
            mach, = struct.unpack_from("<H", data, 18)
            phoff, = struct.unpack_from("<Q", data, 32)
            phsz, phn = struct.unpack_from("<HH", data, 54)
            interp = any(struct.unpack_from("<I", data, phoff + i * phsz)[0] == 3 for i in range(phn))
            assert data[4] == 2 and mach == 183 and not interp, f"{name}: not a static aarch64 ELF"
            elf += 1
    elif t == "l":
        assert data.decode() == src, f"{name}: link to {data.decode()}, built {src}"
    elif t == "c":
        assert (v[9], v[10]) == tuple(map(int, src.split(":"))), f"{name}: device {v[9]}:{v[10]}"
init = want.get("init")
assert init and init[0] == "f" and init[1] == 0o755 and got["init"][1].startswith(b"#!/bin/sh\n"), "no /init script"
assert want.get("bin/sh") == ("l", 0o777, "../bin/busybox"), "/bin/sh is not busybox"
assert want.get("dev/console") == ("c", 0o600, "5:1"), "no /dev/console"
assert want.get("usr/bin/funeos", ("",))[0] == "f" and want.get("usr/bin/funeos-abrefill", ("",))[0] == "f" and elf >= 4, "no /usr/bin/funeos, funeos-abrefill, busybox or adbd"
assert want.get("etc/funeos/seq", ("",))[0] == "f" and got["etc/funeos/seq"][1].strip().isdigit(), "no etc/funeos/seq"
assert want.get("usr/bin/adbd", ("",))[0] == "f" and want.get("etc/init.d/S05adb", ("",))[0] == "f", "no adbd or S05adb"
assert want.get("sbin/usb_adb_enable.sh", ("",))[0] == "f", "no usb_adb_enable.sh"
lic = [f for f in sorted(os.listdir(adbd_lic)) if f.endswith(".txt")]
assert lic and all(want.get("usr/share/doc/funeos/licenses/" + f, ("",))[0] == "f" for f in lic), "no adbd license texts"
assert got["etc/funeos/ab.conf"][1].decode().split() == conf.split(","), f"ab.conf is not {conf}"
for p in ("bin/mount", "bin/umount", "sbin/reboot", "sbin/poweroff", "bin/mkdir", "bin/rm", "bin/sync", "bin/sleep",
          "usr/bin/tail", "bin/grep", "bin/ln", "bin/ls", "usr/bin/head", "bin/rmdir", "usr/bin/setsid", "bin/pidof",
          "usr/bin/killall", "bin/cat", "bin/dd", "bin/sed"):
    assert want.get(p, ("",))[0] == "l" and want[p][2].endswith("bin/busybox"), f"/{p} is not busybox"
print(f"fw-a105: {img.rsplit('/', 1)[-1]} recovery ramdisk gzip newc, ab.conf {conf}, {len(got)} entries as built (owner 0:0, mtime {epoch}, no setuid or setgid), {elf} static aarch64 ELF, /init the recovery script, {rsz} bytes, {len(blob)} unpacked")
EOF
}

bootb_check() {
    python3 - "$bootb_src" "$outb/boot_b.img" "$dir/ramdisk-b.img" <<'EOF' || die "boot_b.img check failed"
import struct, sys
src, img, rd = sys.argv[1:4]
a = open(src, "rb").read()
b = open(img, "rb").read()
r = open(rd, "rb").read()
fa = struct.unpack_from("<8s10I16s512s32s1024sIQI", a, 0)
fb = struct.unpack_from("<8s10I16s512s32s1024sIQI", b, 0)
page, hsz = fa[8], fa[17]
assert len(b) == len(a) == 50331648, f"{len(b)} bytes"
assert b[:16] == a[:16] and b[20:hsz] == a[20:hsz], "header differs from the source beyond ramdisk_size"
assert fb[3] == len(r), "ramdisk_size is not the slot b ramdisk"
assert fb[0] == b"ANDROID!" and fb[9] == 1 and page == 2048 and fb[6] == 0x43400000 and fb[5] == 0, "magic, version, page, second_addr or a second image"
at = page + -(-fa[1] // page) * page
assert b[hsz:at] == a[hsz:at], "kernel bytes differ from the source"
old_end = at + -(-fa[3] // page) * page
assert b[at:at + len(r)] == r and not b[at + len(r):old_end].strip(bytes(1)), "ramdisk bytes"
assert b[old_end:] == a[old_end:], "bytes after the source sections (the AVB footer) differ"
cmd = fb[12].rstrip(bytes(1)).decode()
assert cmd == fa[12].rstrip(bytes(1)).decode() and "skip_initramfs" not in cmd.split(), "cmdline"
tail = a[-64:]
if tail[:4] == b"AVBf":
    size, = struct.unpack_from(">Q", tail, 12)
    assert at + -(-len(r) // page) * page <= size, "the slot b image is longer than the size the AVB footer hashes"
print(f"fw-a105: boot_b.img header, kernel, cmdline and the bytes after the sections equal to the source; second_addr 0x43400000, no second image; ramdisk {len(r)} bytes in place of {fa[3]}")
EOF
}

release_keys() {
    local m s bins
    for m in "$dir/a105.files" "$dir/ramdisk.files" "$dir/ramdisk-b.files"; do
        [[ -f $m ]] || die "no $m, run build/a105/fw.sh all"
        s=$(awk '$1 == "./etc/funeos/seq" && $2 == "f" {print $5}' "$m")
        [[ -n $s && -f $s ]] || die "${m##*/}: no etc/funeos/seq"
        [[ $(cat "$s") == 0 ]] && continue
        compgen -G "$repo/build/sign/fw-keys/*.pub" > /dev/null || die "release seq $(cat "$s") with no build/sign/fw-keys key"
        ! grep -qE '^\./usr/bin/funeos-con f ' "$m" || die "${m##*/}: release seq $(cat "$s") packs usr/bin/funeos-con"
        mapfile -t bins < <(awk '$1 ~ /^\.\/usr\/bin\/funeos/ && $2 == "f" {print $5}' "$m")
        ((${#bins[@]})) || die "${m##*/}: no usr/bin/funeos binaries"
        python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "${bins[@]}" ||
            die "${m##*/}: release seq $(cat "$s") with a test key in a binary"
        ! grep -q -a -F /dev/updstop "${bins[@]}" || die "${m##*/}: release seq $(cat "$s") with the update debug stops in a binary"
    done
}

test_keys() {
    local m s bins
    for m in "$dir/a105.files" "$dir/ramdisk.files" "$dir/ramdisk-b.files"; do
        [[ -f $m ]] || die "no $m, run build/a105/fw.sh all"
        s=$(awk '$1 == "./etc/funeos/seq" && $2 == "f" {print $5}' "$m")
        [[ -n $s && -f $s && $(cat "$s") == 0 ]] || continue
        mapfile -t bins < <(awk '$1 ~ /^\.\/usr\/bin\/funeos(-fwsig|-abrefill)?$/ && $2 == "f" {print $5}' "$m")
        ((${#bins[@]})) || die "${m##*/}: no funeos, funeos-fwsig or funeos-abrefill"
        python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "${bins[@]}" ||
            die "${m##*/}: seq 0 with a binary that does not trust the test key, its own a105.upt would be refused"
    done
}

self_check() {
    local f=$o/host/funeos-fwsig rc=0
    [[ $(cat "$o/seq") == 0 ]] || return 0
    [[ -x $f ]] || die "no $f, run BOARD=a105 player/build.sh host"
    python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "$f" ||
        die "$f does not trust the test key, it is not built like the device binaries"
    "$f" "$upt" "$upt.sig" 0 > /dev/null || rc=$?
    ((rc == 0)) || die "$f refuses ${upt##*/} with rc $rc, the unit would refuse it too"
    echo "fw-a105: ${upt##*/} accepted by the host funeos-fwsig built with the device flags"
}

cmd_upt() {
    local p seq ver sha md5 note
    for p in system boot dtbo dtbo-004 vbmeta; do
        [[ -f $out/$p.img ]] || die "no $out/$p.img, run build/a105/fw.sh pack"
    done
    release_keys
    test_keys
    seq=$(cat "$o/seq")
    python3 - "$upt.tmp" "$seq" "$release" "$out/system.img" "$out/dtbo.img" "$out/dtbo-004.img" "$out/vbmeta.img" \
        "$out/boot.img" <<'EOF' || die "container not written"
import hashlib, struct, sys, zlib
dst, seq, release, *imgs = sys.argv[1:]
names = ["system", "dtbo", "dtbo-004", "vbmeta", "boot"]
head = bytearray(4096)
head[0:8] = b"FNA105U1"
struct.pack_into("<IIQ", head, 8, 2, len(names), int(seq))
r = release.encode()
assert 0 < len(r) <= 64, f"release {release}"
at = 24 + 64 * len(names)
head[at:at + len(r)] = r
at, body = 4096, []
for i, (n, p) in enumerate(zip(names, imgs)):
    d = open(p, "rb").read()
    struct.pack_into("<16sQQ32s", head, 24 + 64 * i, n.encode(), at, len(d), hashlib.sha256(d).digest())
    body.append(d + bytes(-len(d) % 4096))
    at += len(body[-1])
assert at <= 256 << 20, f"{at} bytes, above 256 MiB"
struct.pack_into("<I", head, 4092, zlib.crc32(bytes(head[:4092])))
with open(dst, "wb") as f:
    f.write(head)
    for b in body:
        f.write(b)
EOF
    mv "$upt.tmp" "$upt"
    rm -f "$upt.sig"
    note=
    if [[ $seq == 0 ]]; then
        note=", test signed"
        ver=
        [[ -f $repo/.funeos-release ]] && ver=$(awk '$1 == "version" {print $2}' "$repo/.funeos-release")
        python3 "$repo/build/sign/fwstate.py" test-key --seed funeos-fw-test-1 --out "$dir/fw-test.pem"
        python3 "$repo/build/sign/fwstate.py" sign --key "$dir/fw-test.pem" --board a105 --version "${ver:-dev}" --seq 0 \
            --image "$upt" --out "$upt.sig" > /dev/null
        self_check
    fi
    sha=$(sha256sum < "$upt" | cut -c1-64)
    md5=$(md5sum < "$upt" | cut -c1-32)
    sed -i '/^upt /d' "$out/build.txt"
    echo "upt ${upt##*/} sha256 $sha md5 $md5" >> "$out/build.txt"
    echo "fw-a105: $upt $(stat -c %s "$upt") bytes, seq $seq, sha256 $sha$note"
}

upt_check() {
    python3 - "$upt" "$out/build.txt" "$(cat "$o/seq")" "$release" "$out" <<'EOF' || die "${upt##*/} check failed"
import hashlib, os, struct, sys, zlib
upt, build, seq, release, out = sys.argv[1:6]
seq = int(seq)
name = os.path.basename(upt)
d = open(upt, "rb").read()
h = d[:4096]
assert len(h) == 4096 and h[:8] == b"FNA105U1", "magic"
ver, count, s = struct.unpack_from("<IIQ", h, 8)
assert ver == 2 and count == 5, f"version {ver}, entry count {count}"
assert struct.unpack_from("<I", h, 4092)[0] == zlib.crc32(h[:4092]), "header crc"
assert s == seq, f"seq {s}, the build has {seq}"
assert h[344:408].rstrip(b"\0").decode() == release, f"release {h[344:408]}"
assert not h[408:4092].strip(b"\0"), "reserved header bytes set"
at = 4096
for i, n in enumerate(["system", "dtbo", "dtbo-004", "vbmeta", "boot"]):
    e, off, size, sha = struct.unpack_from("<16sQQ32s", h, 24 + 64 * i)
    assert e.rstrip(b"\0").decode() == n, f"entry {i} is {e}, want {n}"
    img = open(os.path.join(out, n + ".img"), "rb").read()
    assert off == at and size == len(img) and d[off:off + size] == img and sha == hashlib.sha256(img).digest(), \
        f"entry {n} differs from {n}.img"
    at += -(-size // 4096) * 4096
assert len(d) == at, f"{len(d)} bytes, the entries end at {at}"
sha, md5 = hashlib.sha256(d).hexdigest(), hashlib.md5(d).hexdigest()
lines = [l.split() for l in open(build)]
assert ["upt", name, "sha256", sha, "md5", md5] in lines, f"build.txt has no {name} line for these bytes"
sig = ""
if os.path.exists(upt + ".sig"):
    b = open(upt + ".sig", "rb").read()
    assert b[:8] == b"FNFWSIG1", "statement magic"
    at = 16
    board = b[at + 1:at + 1 + b[at]].decode()
    at += 1 + b[at]
    version = b[at + 1:at + 1 + b[at]].decode()
    at += 1 + b[at]
    sseq, ssize = struct.unpack_from("<IQ", b, at)
    assert board == "a105" and sseq == seq and ssize == len(d) and b[at + 12:at + 44] == bytes.fromhex(sha), \
        f"{name}.sig is for board {board} seq {sseq} size {ssize}, not these bytes"
    sig = f", {name}.sig key {b[8:16].hex()} version {version}"
assert seq != 0 or sig, f"seq 0 with no {name}.sig"
print(f"fw-a105: {name} container v2, seq {seq}, release {release}, system dtbo dtbo-004 vbmeta boot equal to the packed images, {len(d)} bytes, sha256 {sha}{sig}")
EOF
}

cmd_verify() {
    local t=$dir/verify bad p type mode from src got want n a m i dn dp dv faces f rd
    kernel_check
    inputs
    release_keys
    [[ -f $outb/boot_b.img && -f $outb/md5.txt ]] || die "no $outb/boot_b.img, run build/a105/fw.sh all"
    (cd "$outb" && md5sum -c --quiet md5.txt) || die "slot-b/md5.txt does not match slot-b/boot_b.img"
    [[ $(awk '{print $2}' "$out/md5.txt") != *boot_b* ]] || die "md5.txt lists boot_b.img"
    for p in boot.img dtbo.img dtbo-004.img system.img vbmeta.img vbmeta-zero.img; do
        [[ -f $out/$p ]] || die "no $out/$p, run build/a105/fw.sh all"
    done
    rm -rf "$t"
    mkdir -p "$t"
    python3 - "$out/boot.img" "$kernel/Image" "$cmdline" "$boot_max" "$stock/boot.img" <<'EOF' || die "boot.img check failed"
import os, struct, sys
img, kern, cmdline, cap, stock = sys.argv[1:6]
d = open(img, "rb").read()
k = open(kern, "rb").read()
f = struct.unpack_from("<8s10I16s512s32s1024sIQI", d, 0)
magic, ksz, kaddr, rsz, raddr, ssz, saddr, tags, page, hv, osv = f[:11]
cmd = f[12].rstrip(b"\0").decode() + f[14].rstrip(b"\0").decode()
assert magic == b"ANDROID!", "magic"
assert hv == 1 and page == 2048, f"header v{hv} page {page}"
assert (kaddr, raddr, saddr, tags, ssz) == (0x40480000, 0x43600000, 0x43400000, 0x40400100, 0), "load addresses or a second image"
assert d[page:page + ksz] == k, "kernel differs from the kernel output Image"
assert cmd == cmdline, f"cmdline {cmd!r}"
words = cmd.split()
assert "gpt_disk=mmcblk2" in words and "gpt" not in words and "rootfstype=squashfs" in words, "cmdline words"
assert "imx2_wdt.timeout=60" in words, "watchdog timeout"
assert "galcore.recovery=1" in words, "gpu stall recovery"
assert len(d) <= int(cap), f"{len(d)} bytes"
note = ""
if os.path.exists(stock):
    s = open(stock, "rb").read(4096)
    g = struct.unpack_from("<8s10I16s512s", s, 0)
    assert (g[2], g[4], g[5], g[6], g[7], g[8], g[9], g[10]) == (kaddr, raddr, ssz, saddr, tags, page, hv, osv), "header fields differ from stock"
    scmd = g[12].rstrip(b"\0").decode()
    assert cmd == scmd + " rootfstype=squashfs gpt_disk=mmcblk2 imx2_wdt.timeout=60 galcore.recovery=1", "cmdline is not the stock one plus our words"
    note = ", header fields as stock (second_addr 0x43400000, the dtb load address, no second image), cmdline the stock one plus rootfstype=squashfs gpt_disk=mmcblk2 imx2_wdt.timeout=60 galcore.recovery=1"
print(f"fw-a105: boot.img v1, kernel equal to the output Image, ramdisk {rsz} bytes, {len(d)} of {cap} bytes{note}")
EOF
    rd_check "$out/boot.img" "$dir/ramdisk.files" other=stock
    rd_check "$outb/boot_b.img" "$dir/ramdisk-b.files" other=funeos,own=stock
    bootb_check
    python3 - "$out/dtbo.img" "$kernel/dtb" "$dtbo_max" "$stock/dtbo.img" <<'EOF' || die "dtbo.img check failed"
import os, struct, sys
img, dtb, cap, stock = sys.argv[1:5]
d = open(img, "rb").read()
magic, total, hsize, esize, count, eoff, page, ver = struct.unpack_from(">8I", d, 0)
assert magic == 0xd7b7ab1e and count == 6 and page == 2048 and ver == 0, "dt_table header"
for i in range(count):
    size, off, eid, rev = struct.unpack_from(">4I", d, eoff + i * esize)
    want = open(os.path.join(dtb, f"sony-imx8mm-icx1293-{i}.dtb"), "rb").read()
    assert eid == i and rev == 0 and d[off:off + size] == want, f"entry {i}"
assert len(d) <= int(cap), f"{len(d)} bytes"
note = ""
if os.path.exists(stock):
    s = open(stock, "rb").read(total)
    note = ", table equal to the stock dtbo.img table" if s == d[:total] else ", table differs from stock (a DT change)"
print(f"fw-a105: dtbo.img 6 entries id 0 to 5, each the output DTB, {len(d)} of {cap} bytes{note}")
EOF
    for p in fdtget fdtput dtc; do
        command -v "$p" > /dev/null || die "no $p on this host (dtc)"
    done
    dt004_row
    python3 - "$out/dtbo.img" "$out/dtbo-004.img" "$t" "$dtbo_max" <<'EOF' || die "dtbo-004.img check failed"
import os, struct, sys
base, img, t, cap = sys.argv[1:5]
for path, sub in ((base, "dtb"), (img, "dtb-004")):
    name = os.path.basename(path)
    d = open(path, "rb").read()
    magic, total, hsize, esize, count, eoff, page, ver = struct.unpack_from(">8I", d, 0)
    assert magic == 0xd7b7ab1e and count == 6 and page == 2048 and ver == 0, f"{name} dt_table header"
    assert len(d) <= int(cap), f"{name} {len(d)} bytes"
    os.mkdir(os.path.join(t, sub))
    for i in range(count):
        size, off, eid, rev = struct.unpack_from(">4I", d, eoff + i * esize)
        assert eid == i and rev == 0, f"{name} entry {i} id {eid} rev {rev}"
        open(os.path.join(t, sub, f"{i}.dtb"), "wb").write(d[off:off + size])
EOF
    for i in 0 1 2 3 4 5; do
        [[ $(fdtget -t u "$t/dtb-004/$i.dtb" "$dn" "$dp") == "$dv" ]] ||
            die "dtbo-004.img entry $i has no $dp $dv on $dn"
        fdtget -p "$t/dtb/$i.dtb" "$dn" > "$t/props" || die "dtbo.img entry $i has no $dn"
        ! grep -qxF "$dp" "$t/props" || die "dtbo.img entry $i has $dp on $dn"
        cp "$t/dtb-004/$i.dtb" "$t/del.dtb"
        fdtput -d "$t/del.dtb" "$dn" "$dp" &&
            cmp -s <(dtc -I dtb -O dts "$t/del.dtb" 2> /dev/null) <(dtc -I dtb -O dts "$t/dtb/$i.dtb" 2> /dev/null) ||
            die "dtbo-004.img entry $i differs from dtbo.img entry $i in more than $dp"
    done
    m=$(md5sum < "$out/dtbo-004.img" | cut -c1-32)
    grep -qxF "$m  dtbo-004.img" "$out/md5.txt" || die "md5.txt does not list dtbo-004.img as $m"
    grep -qxF "dtbo-004 dtbo-004.img md5 $m icx1293_004 $dn $dp $dv" "$out/build.txt" ||
        die "build.txt has no dtbo-004 line for these bytes"
    echo "fw-a105: dtbo-004.img 6 entries id 0 to 5, $dp $dv on $dn in each, none on that node in dtbo.img," \
        "md5 $m in md5.txt and build.txt"
    python3 "$avb/avbtool.py" info_image --image "$out/vbmeta.img" > "$t/vbmeta.txt"
    if ! { grep -qx 'Minimum libavb version:   1.0' "$t/vbmeta.txt" &&
        grep -qx 'Flags:                    3' "$t/vbmeta.txt" && grep -qx 'Algorithm:                NONE' "$t/vbmeta.txt" &&
        grep -qx 'Rollback Index:           0' "$t/vbmeta.txt" &&
        [[ $(sed -n '/^Descriptors:/,$p' "$t/vbmeta.txt") == $'Descriptors:\n    (none)' ]]; }; then
        die "vbmeta.img is not flags 3 with no descriptors"
    fi
    (( $(stat -c %s "$out/vbmeta.img") <= vbmeta_max )) || die "vbmeta.img above $vbmeta_max bytes"
    [[ $(stat -c %s "$out/vbmeta-zero.img") == "$vbmeta_max" && -z $(tr -d '\0' < "$out/vbmeta-zero.img" | head -c 1) ]] ||
        die "vbmeta-zero.img is not $vbmeta_max zero bytes"
    echo "fw-a105: vbmeta.img libavb 1.0, flags 3, algorithm NONE, rollback 0, no descriptors; vbmeta-zero.img $vbmeta_max zero bytes"
    sb() { od -An -tu4 -j"$2" -N4 "$1" | tr -d ' '; }
    [[ $(head -c 4 "$out/system.img") == hsqs ]] || die "system.img is not squashfs"
    [[ $(od -An -tu2 -j20 -N2 "$out/system.img" | tr -d ' ') == 1 && $(sb "$out/system.img" 12) == 131072 ]] ||
        die "system.img compression is not gzip with 128 KiB blocks"
    (( $(stat -c %s "$out/system.img") <= system_max )) || die "system.img above $system_max bytes"
    echo "fw-a105: system.img squashfs gzip 128 KiB, $(stat -c %s "$out/system.img") of $system_max bytes"
    unsquashfs -q -n -d "$t/rn" "$out/system.img" > /dev/null || die "unsquashfs failed"
    unsquashfs -lln "$out/system.img" | awk '$NF ~ /^squashfs-root/ || $6 ~ /^squashfs-root/' > "$t/list"
    bad=$(
        python3 - "$t/list" "$dir/a105.files" "$t/rn" <<'EOF'
import hashlib, os, stat, sys
listing, manifest, root = sys.argv[1:4]
want = {}
for line in open(manifest):
    p, t, m, frm, *src = line.rstrip("\n").split(" ", 4)
    want[p] = (t, int(m, 8), src[0] if src else "")
seen = set()
for line in open(listing):
    c = line.split()
    perm, owner = c[0], c[1]
    name = next(x for x in c if x.startswith("squashfs-root"))
    p = "." + name[len("squashfs-root"):]
    if p == ".":
        continue
    seen.add(p)
    t = {"d": "d", "-": "f", "l": "l"}.get(perm[0], perm[0])
    if p not in want:
        print(f"{p}: in the image, not built")
        continue
    wt, wm, src = want[p]
    full = os.path.join(root, p[2:])
    mode = stat.S_IMODE(os.lstat(full).st_mode)
    if owner != "0/0":
        print(f"{p}: owner {owner}")
    if "s" in perm[1:].lower() or mode & 0o6000:
        print(f"{p}: setuid or setgid")
    if t != wt:
        print(f"{p}: type {t}, built {wt}")
    elif t == "f" and (mode != wm or hashlib.sha256(open(full, "rb").read()).digest() != hashlib.sha256(open(src, "rb").read()).digest()):
        print(f"{p}: mode {mode:o} or content differs from {src}")
    elif t == "d" and mode != wm:
        print(f"{p}: mode {mode:o}, built {wm:o}")
    elif t == "l" and os.readlink(full) != src:
        print(f"{p}: link to {os.readlink(full)}, built {src}")
for p in sorted(set(want) - seen):
    print(f"{p}: built, not in the image")
EOF
    )
    [[ -z $bad ]] || { echo "$bad" | head -20 >&2; die "image differs from what build/a105/fw.sh rootfs built"; }
    echo "fw-a105: system.img holds exactly the $(wc -l < "$dir/a105.files") built entries, owner 0:0, modes and contents as built, no setuid or setgid"
    fall_check "$t/rn/usr/resource/fonts"
    echo "fw-a105: usr/resource/fonts default.otf and Korean.ttf, sha256 as the player/build.sh pins"
    faces=$(sed -n 's/^const char\* kFaceFiles\[Fonts::kPrimFaces\] = {\(.*\)};$/\1/p' "$repo/player/gfx/font.cpp" | tr -d '",')
    [[ -n $faces ]] || die "no kFaceFiles list in player/gfx/font.cpp"
    for f in $faces; do
        [[ -s $t/rn/usr/share/funeos/fonts/$f ]] || die "usr/share/funeos/fonts/$f, a face Fonts::open needs, is not in system.img"
        for rd in "$dir/ramdisk.files" "$dir/ramdisk-b.files"; do
            grep -q "^\./usr/share/funeos/fonts/$f f " "$rd" || die "usr/share/funeos/fonts/$f, a face Fonts::open needs, is not in ${rd##*/}"
        done
    done
    echo "fw-a105: usr/share/funeos/fonts in system.img and both recovery ramdisks holds the player's faces $faces"
    awk -F: '$2 !~ /^[*!]/ {f = 1} END {exit f}' "$t/rn/etc/shadow" || die "/etc/shadow leaves a password unlocked"
    awk -F: '$2 != "x" {f = 1} END {exit f}' "$t/rn/etc/passwd" || die "/etc/passwd holds a password field other than x"
    grep -q '^-rwxr-xr-x 0/0 .* squashfs-root/usr/bin/funeos-gl$' "$t/list" || die "usr/bin/funeos-gl is not 0:0 755"
    grep -qx "gl:x:$gl:$gl:gl:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "gl:x:$gl:" "$t/rn/etc/group" &&
        grep -qx 'gl:\*:0:0:99999:7:::' "$t/rn/etc/shadow" || die "no gl $gl user, group and locked shadow line"
    echo "fw-a105: usr/bin/funeos-gl 0:0 755, user and group gl $gl, its password locked"
    [[ $(grep -c . "$t/rn/etc/funeos/ab.conf") == 1 && $(cat "$t/rn/etc/funeos/ab.conf") == other=stock ]] ||
        die "etc/funeos/ab.conf is not the one line other=stock"
    [[ $(cat "$t/rn/etc/funeos/board") == a105 ]] || die "etc/funeos/board is not a105"
    for p in "$t/rn"/etc/init.d/S* "$t/rn/etc/init.d/rcS" "$t/rn/etc/init.d/rcK"; do
        [[ $(grep -v '^$' "$p" | tail -n 1) == "exit 0" ]] || die "${p#"$t/rn/"} does not end in exit 0"
    done
    [[ $(cat "$t/rn/etc/funeos/vfat.opts") == "$("$repo/build/lib/vfatopts.sh" a105)" &&
        $(cat "$t/rn/etc/funeos/card.opts") == "$("$repo/build/lib/vfatopts.sh" a105 group)" ]] ||
        die "vfat.opts or card.opts differs from player/board/a105.h"
    echo "fw-a105: passwords locked, ab.conf other=stock, board a105, init scripts end in exit 0, card options as the board"
    grep -qx 'mount -t tmpfs -o mode=755,nodev,nosuid tmpfs /run' "$t/rn/etc/init.d/rcS" || die "rcS mounts no tmpfs on /run"
    grep -qx 'mkdir /run/lib' "$t/rn/etc/init.d/rcS" || die "rcS makes no /run/lib"
    [[ -d $t/rn/var && ! -L $t/rn/var && $(readlink "$t/rn/var/run") == ../run && $(readlink "$t/rn/var/lib") == /run/lib &&
        $(readlink "$t/rn/etc/resolv.conf") == /run/resolv.conf ]] ||
        die "var/run is not a link to ../run, var/lib not to /run/lib or etc/resolv.conf not to /run/resolv.conf"
    [[ -d $t/rn/lib/firmware && ! -L $t/rn/lib/firmware ]] || die "lib/firmware is not a directory"
    echo "fw-a105: rcS mounts tmpfs on /run and makes /run/lib, var/run links to ../run, var/lib to /run/lib," \
        "etc/resolv.conf to /run/resolv.conf, lib/firmware a directory"
    while read -r p a m; do
        [[ $(readlink "$t/rn/$p") == "/vendor/$a" ]] || die "$p is not a link to /vendor/$a"
        if [[ -f $stock/vendor.img ]] && command -v debugfs > /dev/null; then
            [[ $(debugfs -R "cat /$a" "$stock/vendor.img" 2> /dev/null | md5sum | cut -d' ' -f1) == "$m" ]] ||
                die "/vendor/$a in $stock/vendor.img is not md5 $m"
        fi
    done < "$vfw"
    if [[ -f $stock/vendor.img ]] && command -v debugfs > /dev/null; then
        echo "fw-a105: $(wc -l < "$vfw") firmware links as kernel/boards/a105/vendor-fw.txt, targets md5 checked in the stock vendor.img"
    else
        echo "fw-a105: $(wc -l < "$vfw") firmware links as kernel/boards/a105/vendor-fw.txt, no stock vendor.img here, targets not checked"
    fi
    "$repo/build/lib/buscheck.sh" "$t/rn/etc/funeos-bt" || die "the system bus policy lets another uid in"
    python3 - "$t/rn" usr/bin/funeos usr/libexec/funeos-bt/bluetoothd usr/libexec/funeos-bt/bluealsad <<'EOF' || die "a system bus client dials another socket than the bus listens on"
import os
import re
import sys

root = sys.argv[1]


def real(p, n=0):
    parts = p.strip("/").split("/")
    for i in range(len(parts)):
        q = os.path.join(root, *parts[:i + 1])
        if n < 16 and os.path.islink(q):
            t = os.readlink(q)
            head = t if t.startswith("/") else os.path.join("/", *parts[:i], t)
            return real(os.path.normpath(os.path.join(head, *parts[i + 1:])), n + 1)
    return "/" + "/".join(parts)


with open(os.path.join(root, "etc/funeos-bt/system.conf")) as f:
    listen = re.findall(r"<listen>unix:path=([^<]+)</listen>", f.read())
if len(listen) != 1:
    sys.exit(f"etc/funeos-bt/system.conf listens on {listen}, want one unix path")
want = real(listen[0])
bad = []
for p in sys.argv[2:]:
    with open(os.path.join(root, p), "rb") as f:
        dials = sorted({m.decode() for m in re.findall(rb"unix:path=(/[\x21-\x7e]*?/system_bus_socket)", f.read())})
    if not dials:
        bad.append(f"{p}: no system bus address")
    bad += [f"{p}: dials {d}, which is {real(d)}" for d in dials if real(d) != want]
if bad:
    sys.exit(f"system.conf listens on {listen[0]}, which is {want}; " + "; ".join(bad))
print(f"fw-a105: {', '.join(sys.argv[2:])} dial the socket system.conf listens on, {want}")
EOF
    if [[ $bringup == 1 ]]; then
        [[ -f $t/rn/etc/funeos/norefill ]] || die "bring up image without /etc/funeos/norefill"
        echo "fw-a105: bring up: /etc/funeos/norefill present, no healthy or shutdown A/B refill, every boot costs an SPL try"
    else
        [[ ! -e $t/rn/etc/funeos/norefill ]] || die "/etc/funeos/norefill in a normal image"
        echo "fw-a105: no /etc/funeos/norefill (normal image)"
    fi
    nls "$t/rn/etc/funeos/vfat.opts" "$t/rn/etc/funeos/card.opts"
    ext4_features "$t" "$t/rn/etc/mke2fs.conf"
    python3 "$repo/build/lib/rootset.py" "$t/rn" - a105 - "$dir/a105.files"
    FUNEOS_SVC_OWNER=$(stat -c %u "$t/rn") FUNEOS_SVC_GROUP=$(stat -c %g "$t/rn") \
        "$repo/build/lib/svcpack.sh" verify a105 "$o" "$t/rn"
    python3 "$repo/build/a105/modcheck.py" "$t/rn/lib/modules/$release/wlan.ko" "$kernel/Module.symvers" "$release"
    "$repo/build/lib/adbdcheck.sh" "$t/rn/usr/bin/adbd"
    [[ $(cat "$t/rn/lib/modules/$release/modules.dep") == wlan.ko: ]] || die "modules.dep is not wlan.ko alone"
    (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images"
    test_keys
    upt_check
    self_check
    echo "fw-a105: verify ok, kernel $(kv rev) $release"
    sed 's/^/fw-a105:   /' "$out/md5.txt"
    sed 's|  |  slot-b/|; s/^/fw-a105:   /' "$outb/md5.txt"
}

case ${1:-} in
    rootfs) cmd_rootfs ;;
    pack) cmd_pack ;;
    upt)
        inputs
        cmd_upt
        ;;
    verify) cmd_verify ;;
    all)
        cmd_rootfs
        cmd_pack
        cmd_upt
        cmd_verify
        "$repo/player/dev/mapkeep.sh" --class rest "${FUNEOS_PLAYER_OUT:-$repo/player/out}/a105/a64" || true
        ;;
    *) usage ;;
esac
