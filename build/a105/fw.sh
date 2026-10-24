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
cmdline="$cmdline_stock rootfstype=squashfs gpt_disk=mmcblk2 imx2_wdt.timeout=60"
shared=(usr/bin/funeos.sh usr/libexec/funeos-bounded.sh etc/init.d/S92_03_start_music_player)
tools=(funeos funeos-abrefill funeos-fbmsg funeos-fatck funeos-syncfs funeos-fwsig funeos-wdt funeos-drmprobe)
dirs=(bin sbin usr usr/bin usr/sbin usr/share etc etc/init.d etc/funeos dev proc sys tmp data vendor mnt mnt/sd_0 root
    run lib lib/modules)

die() {
    echo "fw-a105: $*" >&2
    exit 1
}

usage() {
    cat >&2 <<EOF
usage: build/a105/fw.sh rootfs
       build/a105/fw.sh pack
       build/a105/fw.sh verify
       build/a105/fw.sh all
Kernel: \$FUNEOS_A105_KERNEL (default the dir in kernel/boards/a105/kernel.txt), every file checked against that
table. Scratch: \$FUNEOS_A105_SCRATCH (default \$FUNEOS_WORK/a105-fw). Output: \$FUNEOS_WORK/out/a105/.
\$FUNEOS_A105_BRINGUP=1 adds /etc/funeos/norefill (no A/B refill on any path) and builds into a105-fw-bringup and
out/a105-bringup. Stock 4.06
images for the verify comparisons: \$FUNEOS_A105_STOCK (default work/nw-a105/ota/img000).
EOF
    exit 2
}

kv() {
    awk -v k="$1" '$1 == k {print $2}' "$table"
}

release=$(kv release)

kernel_check() {
    local p want have
    [[ -d $kernel ]] || die "no kernel output $kernel"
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
    avb=$("$repo/build/a105/avb/tools.sh")
    fonts=("$o/fonts/selawkl.ttf" "$o/fonts/selawk.ttf" "$o/fonts/selawkb.ttf" "$o/fonts/OFL.txt")
    local f
    for f in "${tools[@]/#/$o/a64/}" "$o/seq" "${fonts[@]}"; do
        [[ -f $f ]] || die "no $f, run BOARD=a105 player/build.sh a64"
    done
    BOARD=a105 FUNEOS_BT_OUT=${FUNEOS_BT_OUT:-$repo/player/bt/out-a64} "$repo/player/bt/build.sh" check || exit 1
    [[ -f $adbd/a64/adbd ]] || die "no $adbd/a64/adbd, run build/pkg/adbd/build.sh"
    [[ -f $mtp/a64/umtprd ]] || die "no $mtp/a64/umtprd, run BOARD=a105 player/mtp/build.sh a64"
    [[ -f $bb/busybox.links ]] || die "no $bb/busybox.links, run BOARD=a105 build/pkg/busybox.sh a64"
    id=$(sed -n 's/^constexpr int kMtpId = \([0-9]*\);$/\1/p' "$repo/player/board/a105.h")
    [[ -n $id ]] || die "no kMtpId in player/board/a105.h"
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
    link lib/firmware /vendor/firmware
    for f in "${tools[@]}"; do
        add 755 "$o/a64/$f" "usr/bin/$f" player
    done
    add 755 "$adbd/a64/adbd" usr/bin/adbd adbd
    add 755 "$e2fs/e2fsck" sbin/e2fsck e2fsprogs
    add 755 "$e2fs/mke2fs" sbin/mke2fs e2fsprogs
    add 644 "$e2fs/NOTICE" usr/share/doc/funeos/licenses/e2fsprogs.txt e2fsprogs
    add 755 "$mtp/a64/umtprd" usr/bin/umtprd mtp
    for f in "${fonts[@]}"; do
        add 644 "$f" "usr/share/funeos/fonts/${f##*/}" player
    done
    add 644 "$o/seq" etc/funeos/seq player
    add 644 "$repo/LICENSE" usr/share/doc/funeos/LICENSE repo
    add 644 "$repo/THIRD_PARTY.md" usr/share/doc/funeos/THIRD_PARTY.md repo
    add 644 "$bb/LICENSE" usr/share/doc/funeos/licenses/busybox.txt busybox
    for d in "$o/licenses" "$o/audio/a105/licenses" "$adbd/licenses" "$mtp/licenses"; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        for f in "$d"/*.txt; do
            add 644 "$f" "usr/share/doc/funeos/licenses/${f##*/}" license
        done
    done
    for p in "${shared[@]}"; do
        add "$( [[ -x $repo/build/rootfs/$p ]] && echo 755 || echo 644)" "$repo/build/rootfs/$p" "$p" player
    done
    while IFS= read -r p; do
        add "$( [[ -x $repo/build/a105/rootfs/$p ]] && echo 755 || echo 644)" "$repo/build/a105/rootfs/$p" "$p" a105
    done < <(cd "$repo/build/a105/rootfs" && find . -type f | sed 's|^\./||' | LC_ALL=C sort)
    for f in wlan.ko modules.dep; do
        add 644 "$kernel/lib/modules/$release/$f" "lib/modules/$release/$f" kernel
    done
    printf 'root:x:0:0:root:/root:/bin/sh\nmtp:x:%s:%s:mtp:/:/bin/false\n' "$id" "$id" | text 644 etc/passwd
    printf 'root:x:0:\nmtp:x:%s:\n' "$id" | text 644 etc/group
    printf 'root:*:0:0:99999:7:::\nmtp:*:0:0:99999:7:::\n' | text 600 etc/shadow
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
    (( $(stat -c %s "$dir/system.new") <= system_max )) || die "system.img $(stat -c %s "$dir/system.new") bytes, system_a holds $system_max"
    mkdir -p "$out"
    mv "$dir/system.new" "$out/system.img"
    echo "fw-a105: $out/system.img $(stat -c %s "$out/system.img") bytes, $(wc -l < "$manifest") entries"
}

cpio_empty() {
    python3 - "$1" <<'EOF'
import gzip, sys
name = b"TRAILER!!!\0"
h = b"070701" + b"".join(b"%08X" % v for v in (0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(name), 0)) + name
h += b"\0" * (-len(h) % 4)
h += b"\0" * (-len(h) % 512)
with open(sys.argv[1], "wb") as f:
    f.write(gzip.compress(h, 9, mtime=0))
EOF
}

cmd_pack() {
    local a=() i
    kernel_check
    inputs
    [[ -f $out/system.img ]] || die "no $out/system.img, run build/a105/fw.sh rootfs"
    mkdir -p "$dir" "$out"
    cpio_empty "$dir/ramdisk.img"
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
    for i in 0 1 2 3 4 5; do
        a+=("$kernel/dtb/sony-imx8mm-icx1293-$i.dtb" "--id=$i")
    done
    python3 "$avb/mkdtboimg.py" create "$out/dtbo.img" --page_size=2048 "${a[@]}" > /dev/null
    python3 "$avb/avbtool.py" make_vbmeta_image --flags 3 --rollback_index 0 --padding_size 4096 \
        --output "$out/vbmeta.img"
    head -c "$vbmeta_max" /dev/zero > "$out/vbmeta-zero.img"
    (( $(stat -c %s "$out/boot.img") <= boot_max )) || die "boot.img above $boot_max bytes"
    (( $(stat -c %s "$out/dtbo.img") <= dtbo_max )) || die "dtbo.img above $dtbo_max bytes"
    {
        echo "kernel $(kv rev) $kernel"
        echo "release $release"
        echo "cmdline $cmdline"
        echo "vbmeta flags 3"
        echo "bringup $bringup"
    } > "$out/build.txt"
    (cd "$out" && md5sum boot.img dtbo.img system.img vbmeta.img vbmeta-zero.img > md5.txt)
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

cmd_verify() {
    local t=$dir/verify bad p mode from src want n
    kernel_check
    inputs
    for p in boot.img dtbo.img system.img vbmeta.img vbmeta-zero.img; do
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
assert len(d) <= int(cap), f"{len(d)} bytes"
note = ""
if os.path.exists(stock):
    s = open(stock, "rb").read(4096)
    g = struct.unpack_from("<8s10I16s512s", s, 0)
    assert (g[2], g[4], g[5], g[6], g[7], g[8], g[9], g[10]) == (kaddr, raddr, ssz, saddr, tags, page, hv, osv), "header fields differ from stock"
    scmd = g[12].rstrip(b"\0").decode()
    assert cmd == scmd + " rootfstype=squashfs gpt_disk=mmcblk2 imx2_wdt.timeout=60", "cmdline is not the stock one plus our words"
    note = ", header fields as stock (second_addr 0x43400000, the dtb load address, no second image), cmdline the stock one plus rootfstype=squashfs gpt_disk=mmcblk2 imx2_wdt.timeout=60"
print(f"fw-a105: boot.img v1, kernel equal to the output Image, ramdisk {rsz} bytes, {len(d)} of {cap} bytes{note}")
EOF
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
    awk -F: '$2 !~ /^[*!]/ {f = 1} END {exit f}' "$t/rn/etc/shadow" || die "/etc/shadow leaves a password unlocked"
    awk -F: '$2 != "x" {f = 1} END {exit f}' "$t/rn/etc/passwd" || die "/etc/passwd holds a password field other than x"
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
    python3 "$repo/build/a105/modcheck.py" "$t/rn/lib/modules/$release/wlan.ko" "$kernel/Module.symvers" "$release"
    "$repo/build/lib/adbdcheck.sh" "$t/rn/usr/bin/adbd"
    [[ $(cat "$t/rn/lib/modules/$release/modules.dep") == wlan.ko: ]] || die "modules.dep is not wlan.ko alone"
    (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images"
    echo "fw-a105: verify ok, kernel $(kv rev) $release"
    sed 's/^/fw-a105:   /' "$out/md5.txt"
}

case ${1:-} in
    rootfs) cmd_rootfs ;;
    pack) cmd_pack ;;
    verify) cmd_verify ;;
    all)
        cmd_rootfs
        cmd_pack
        cmd_verify
        ;;
    *) usage ;;
esac
