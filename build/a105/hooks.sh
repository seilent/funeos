hook_kernel() {
    local op=$1
    shift
    case $op in
        kv)
            awk -v k="$1" '$1 == k {print $2}' "$table"
            ;;
        dt004)
            [[ $(grep -c . "$dt004") == 1 ]] && read -r dn dp dv < "$dt004" && [[ $dn == /* && $dv =~ ^(0|[1-9][0-9]*)$ ]] ||
                die "$dt004 is not one node, property, value row"
            ;;
        inputs)
            avb=$("$repo/build/a105/avb/tools.sh")
            ;;
        check)
            local p want have opt
            [[ -d $kernel ]] || die "no kernel output $kernel"
            grep -qsx CONFIG_EXFAT_FS=y "$kernel/config" ||
                die "the card's exfat mount needs CONFIG_EXFAT_FS=y, $kernel/config does not have it"
            for opt in DEVTMPFS DEVTMPFS_MOUNT; do
                grep -qsx "CONFIG_$opt=y" "$kernel/config" ||
                    die "/dev as the kernel's devtmpfs needs CONFIG_$opt=y, $kernel/config does not have it"
            done
            want=$(conf ktree)
            have=$("$repo/build/a105/kernel/build.sh" hash) || die "build/a105/kernel/build.sh hash failed"
            [[ $have == "$want" ]] ||
                die "build/a105/kernel/ hashes to $have, the ktree line of $recipe is ${want:-missing}"
            have=
            [[ ! -f $kernel/ktree ]] || have=$(cat "$kernel/ktree")
            [[ $have == "$want" ]] ||
                die "$kernel/ktree is ${have:-missing}, the ktree line of $recipe is ${want:-missing}"
            while read -r p want; do
                case $p in dir | rev | release) continue ;; esac
                [[ -f $kernel/$p ]] || die "no $kernel/$p"
                have=$(md5sum < "$kernel/$p" | cut -c1-32)
                [[ $have == "$want" ]] || die "$kernel/$p md5 $have, build/a105/kernel/kernel.txt has $want"
            done < "$table"
            grep -qaF "Linux version $release (" "$kernel/Image" || die "$kernel/Image is not release $release"
            grep -qaF "MemAvailable:" "$kernel/Image" ||
                die "$kernel/Image has no MemAvailable in /proc/meminfo, the service manager reads it"
            ;;
        dirs)
            echo "lib/modules/$release"
            ;;
        files)
            local f
            for f in wlan.ko u_audio.ko usb_f_uac2.ko modules.dep; do
                add 644 "$kernel/lib/modules/$release/$f" "lib/modules/$release/$f" kernel
            done
            add 644 "$repo/build/a105/licenses/qcacld.txt" usr/share/doc/funeos/licenses/qcacld.txt license
            ;;
        ramdisk_rows)
            local f d
            add 755 "$repo/build/a105/recovery/init" init a105-recovery
            add 755 "$o/a64/funeos" usr/bin/funeos player
            add 755 "$o/a64/funeos-abrefill" usr/bin/funeos-abrefill player
            add 755 "$o/a64/funeos-fbmsg" usr/bin/funeos-fbmsg player
            add 755 "$o/a64/funeos-plslot" usr/bin/funeos-plslot player
            add 755 "$o/a64/funeos-flock" usr/bin/funeos-flock player
            add 755 "$o/a64/funeos-fatck" usr/bin/funeos-fatck player
            add 755 "$exf/fsck.exfat" usr/lib/funeos/fsck/fsck.exfat exfatprogs
            echo "./usr/lib/funeos/fsck d 111 exfatprogs" >> "$manifest"
            add 755 "$repo/build/rootfs/usr/libexec/funeos-datafw" usr/libexec/funeos-datafw player
            add 644 "$repo/build/rootfs/usr/libexec/funeos-bounded.sh" usr/libexec/funeos-bounded.sh player
            add 644 "$repo/build/rootfs/usr/libexec/funeos-logmask.sed" usr/libexec/funeos-logmask.sed player
            add 755 "$adbd/a64/adbd" usr/bin/adbd adbd
            add 755 "$repo/build/stage/rootfs/sbin/usb_adb_enable.sh" sbin/usb_adb_enable.sh stage
            add 755 "$repo/build/stage/rootfs/etc/init.d/S05adb" etc/init.d/S05adb stage
            add 755 "$repo/build/a105/rootfs/etc/init.d/S10_a105_early" etc/init.d/S10_a105_early a105
            add 644 "$repo/build/stage/rootfs/usr/libexec/funeos-stage.sh" usr/libexec/funeos-stage.sh stage
            add 644 "$o/seq" etc/funeos/seq player
            testkey_mark "$o" > "$dir/testkey"
            add 644 "$dir/testkey" etc/funeos/testkey player
            add 644 "$o/datatable" etc/funeos/datatable player
            for f in "${fonts[@]}"; do
                add 644 "$f" "usr/share/funeos/fonts/${f##*/}" player
            done
            add 644 "$1" etc/funeos/ab.conf a105
            add 644 "$repo/build/a105/rootfs/etc/funeos/board" etc/funeos/board a105
            add 644 "$repo/build/a105/stock.txt" etc/funeos/stock.txt a105
            add 644 "$repo/build/lib/bootscreen.bmp.gz" etc/funeos/bootscreen.bmp.gz a105
            for d in "$o/licenses" "$o/audio/a105/licenses" "$adbd/licenses" "$exf/licenses"; do
                compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
                for f in "$d"/*.txt; do
                    add 644 "$f" "usr/share/doc/funeos/licenses/${f##*/}" license
                done
            done
            ;;
        ramdisk)
            local img=$1 comp=${5:-gzip}
            stage_ramdisk "$2" "$3" "$4"
            python3 "$repo/build/lib/cpio.py" write "$2" "$3" "$epoch" "$img" "$comp" || die "${img##*/}: cpio.py write failed"
            echo "fw-a105: recovery ramdisk ${img##*/} $comp, $(stat -c %s "$img") bytes, $(wc -l < "$2") entries"
            ;;
        bootb)
            local have
            [[ -f $bootb_src ]] || die "no slot b boot image $bootb_src, set FUNEOS_A105_BOOTB"
            have=$(md5sum < "$bootb_src" | cut -c1-32)
            [[ " $bootb_md5s " == *" $have "* ]] || die "$bootb_src md5 $have, not one of $bootb_md5s"
            rm -f "$out/boot_b.img" "$outb/verified.txt"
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
print(f"fw-a105: slot b ramdisk {len(r)} bytes, room {old_end - at} bytes", flush=True)
assert new_end <= old_end, f"ramdisk {len(r)} bytes, the slot b image holds {old_end - at}"
struct.pack_into("<I", d, 16, len(r))
d[at:old_end] = r + bytes(old_end - at - len(r))
open(out, "wb").write(bytes(d))
EOF
            {
                echo "source $bootb_src $have"
                echo "gate a105-install --boot-b with the proof line: slot b ramdisk $(md5sum < "$outb/boot_b.img" | cut -c1-32) proven on <serial>"
            } > "$outb/build.txt"
            (cd "$outb" && md5sum boot_b.img > md5.txt)
            echo "fw-a105: slot-b/boot_b.img from ${bootb_src##*/} ($have) with the slot b recovery ramdisk"
            ;;
        pack)
            local da=() db=() i dn dp dv
            rm -f "$out/verified.txt"
            hook_kernel cma
            hook_kernel check
            stage_inputs
            [[ -f $out/system.img ]] || die "no $out/system.img, run build/a105/fw.sh rootfs"
            mkdir -p "$dir" "$out"
            printf 'other=funeos\nown=stock\n' > "$dir/ab-b.conf"
            hook_kernel ramdisk "$dir/ramdisk.img" "$dir/ramdisk.files" "$dir/rd" "$repo/build/a105/rootfs/etc/funeos/ab.conf"
            hook_kernel ramdisk "$dir/ramdisk-b.img" "$dir/ramdisk-b.files" "$dir/rd-b" "$dir/ab-b.conf" lzma
            hook_kernel bootb
            python3 "$avb/mkbootimg.py" --header_version 1 --kernel "$kernel/Image" --ramdisk "$dir/ramdisk.img" \
                --base "$bootbase" --kernel_offset 0x80000 --ramdisk_offset 0x3200000 --second_offset 0x3000000 \
                --tags_offset 0x100 --pagesize 2048 --os_version 9.0.0 --os_patch_level 2021-11 --cmdline "$cmdline" \
                -o "$out/boot.img"
            python3 - "$out/boot.img" "$bootbase" <<'EOF'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    f.seek(28)
    f.write(struct.pack("<I", int(sys.argv[2], 0) + 0x3000000))
EOF
            hook_kernel dt004
            rm -rf "$dir/dtb-004"
            mkdir -p "$dir/dtb-004"
            for i in 0 1 2 3 4 5; do
                da+=("$kernel/dtb/sony-imx8mm-icx1293-$i.dtb" "--id=$i")
                db+=("$dir/dtb-004/sony-imx8mm-icx1293-$i.dtb" "--id=$i")
                cp "$kernel/dtb/sony-imx8mm-icx1293-$i.dtb" "$dir/dtb-004/"
            done
            python3 "$avb/mkdtboimg.py" create "$out/dtbo.img" --page_size=2048 "${da[@]}" > /dev/null
            "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
            "${pm[@]}" run --rm --network none -v "$dir/dtb-004:/w" "$image" sh -c \
                'for f in /w/*.dtb; do fdtput -t u "$f" "$1" "$2" "$3" || exit 1; done' sh "$dn" "$dp" "$dv" ||
                die "fdtput $dn $dp $dv failed"
            python3 "$avb/mkdtboimg.py" create "$out/dtbo-004.img" --page_size=2048 "${db[@]}" > /dev/null
            python3 "$avb/avbtool.py" make_vbmeta_image --flags 3 --rollback_index 0 --padding_size 4096 \
                --output "$out/vbmeta.img"
            head -c "$vbmeta_max" /dev/zero > "$out/vbmeta-zero.img"
            (( $(stat -c %s "$out/boot.img") <= boot_max )) || die "boot.img above $boot_max bytes"
            (( $(stat -c %s "$out/dtbo.img") <= dtbo_max )) || die "dtbo.img above $dtbo_max bytes"
            (( $(stat -c %s "$out/dtbo-004.img") <= dtbo_max )) || die "dtbo-004.img above $dtbo_max bytes"
            {
                echo "kernel $(hook_kernel kv rev) $kernel"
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
            ;;
        rdcheck)
            local mk sq lz=()
            mk=$(testkey_mark "$o")
            sq=$(cat "$o/seq")
            [[ ${4:-gzip} == lzma ]] && lz=(lzma)
            python3 "$repo/build/lib/cpio.py" check "$2" "$1" "$epoch" "${lz[@]}" || die "${1##*/}: recovery ramdisk check failed"
            python3 - "${1##*/}" "$2" "$3" "$adbd/licenses" "$mk" "$sq" "$repo/kernel/COPYING" \
                "$repo/build/a105/stock.txt" <<'EOF' || die "${1##*/}: recovery ramdisk check failed"
import gzip, os, struct, sys
img, manifest, conf, adbd_lic = sys.argv[1:5]
mark_want, seq, copying, table = sys.argv[5], int(sys.argv[6] or "-1"), sys.argv[7], sys.argv[8]
want = {}
for line in open(manifest):
    p, t, m, frm, *src = line.rstrip("\n").split(" ", 4)
    want[p[2:]] = (t, int(m, 8), src[0] if src else "")
def data(p):
    return open(want[p][2], "rb").read()
elf = sum(1 for t, m, src in want.values() if t == "f" and open(src, "rb").read(4) == b"\x7fELF")
assert want.get("usr/bin/funeos", ("",))[0] == "f" and want.get("usr/bin/funeos-abrefill", ("",))[0] == "f" and want.get("usr/bin/funeos-fbmsg", ("",))[0] == "f" and elf >= 5, "no /usr/bin/funeos, funeos-abrefill, funeos-fbmsg, busybox or adbd"
assert all(want.get(p, ("",))[0] == "f" for p in ("usr/bin/funeos-flock", "usr/libexec/funeos-datafw", "usr/libexec/funeos-bounded.sh", "usr/libexec/funeos-logmask.sed")), "no funeos-flock, funeos-datafw, funeos-bounded.sh or funeos-logmask.sed, which COPY LOGS runs"
assert all(want.get(p, ("",))[0] == "f" for p in ("usr/bin/funeos-fatck", "usr/lib/funeos/fsck/fsck.exfat")), "no funeos-fatck or fsck.exfat, which check the card before COPY LOGS"
assert want.get("etc/funeos/board", ("",))[0] == "f" and data("etc/funeos/board") == b"a105\n", "no etc/funeos/board reading a105, which COPY LOGS's logs verb needs"
assert want.get("etc/funeos/seq", ("",))[0] == "f" and data("etc/funeos/seq").strip().isdigit(), "no etc/funeos/seq"
assert want.get("etc/funeos/datatable", ("",))[0] == "f", "no etc/funeos/datatable"
assert want.get("usr/bin/adbd", ("",))[0] == "f" and want.get("etc/init.d/S05adb", ("",))[0] == "f", "no adbd or S05adb"
assert want.get("sbin/usb_adb_enable.sh", ("",))[0] == "f", "no usb_adb_enable.sh"
assert want.get("etc/init.d/S10_a105_early", ("",))[0] == "f" and want.get("vendor", ("",))[0] == "d", "no S10_a105_early or /vendor"
assert want.get("usr/libexec/funeos-stage.sh", ("",))[0] == "f", "no usr/libexec/funeos-stage.sh, which S10_a105_early sources"
assert want.get("etc/funeos/testkey", ("",))[0] == "f" and data("etc/funeos/testkey") in (b"0\n", b"1\n"), "no etc/funeos/testkey"
assert data("etc/funeos/testkey") == (mark_want + "\n").encode(), f"ramdisk marker {data('etc/funeos/testkey').strip().decode()}, the player out wants {mark_want or 'nothing'}"
assert seq >= 0 and (seq == 0 or mark_want == "0"), f"ramdisk marker {mark_want} on a release pack (seq {seq})"
assert b"\nadb_up < /dev/null" in data("init"), "init does not start adb through adb_up"
assert b'\n"$r/etc/init.d/S10_a105_early" firmware < /dev/null' in data("init"), "init does not answer the firmware requests through S10_a105_early"
lic = [f for f in sorted(os.listdir(adbd_lic)) if f.endswith(".txt")]
assert lic and all(want.get("usr/share/doc/funeos/licenses/" + f, ("",))[0] == "f" for f in lic), "no adbd license texts"
assert want.get("usr/share/doc/funeos/licenses/linux.txt", ("",))[0] == "f" and data("usr/share/doc/funeos/licenses/linux.txt") == open(copying, "rb").read(), "usr/share/doc/funeos/licenses/linux.txt is not kernel/COPYING"
assert data("etc/funeos/ab.conf").decode().split() == conf.split(","), f"ab.conf is not {conf}"
assert want.get("etc/funeos/stock.txt", ("",))[0] == "f" and data("etc/funeos/stock.txt") == open(table, "rb").read(), "etc/funeos/stock.txt is not build/a105/stock.txt"
art = data("etc/funeos/bootscreen.bmp.gz")
bmp = gzip.decompress(art)
assert len(art) <= 32768 and len(bmp) == 2764854 and bmp[:2] == b"BM" and struct.unpack_from("<I", bmp, 10)[0] == 54 and struct.unpack_from("<iiHHI", bmp, 18) == (720, 1280, 1, 24, 0), f"etc/funeos/bootscreen.bmp.gz, {len(art)} bytes, is not a plain 720x1280 24 bit BMP of at most 32768 bytes packed"
for p in ("bin/mount", "bin/umount", "sbin/reboot", "sbin/poweroff", "bin/mkdir", "bin/rm", "bin/sync", "bin/sleep",
          "usr/bin/tail", "bin/grep", "bin/ln", "bin/ls", "usr/bin/head", "bin/rmdir", "usr/bin/setsid", "bin/pidof",
          "usr/bin/killall", "bin/cat", "bin/dd", "bin/sed", "usr/bin/md5sum", "usr/bin/wc", "usr/bin/tr", "bin/cp",
          "bin/mv", "bin/date", "bin/nice", "bin/dmesg", "bin/df", "bin/chmod", "usr/bin/awk", "usr/bin/xargs",
          "usr/bin/cut", "usr/bin/find", "bin/touch"):
    assert want.get(p, ("",))[0] == "l" and want[p][2].endswith("bin/busybox"), f"/{p} is not busybox"
print(f"fw-a105: {img} recovery ramdisk, ab.conf {conf}, /init the recovery script with its adb_up and S10_a105_early firmware lines, funeos, funeos-abrefill, funeos-fbmsg, adbd, S05adb, S10_a105_early with usr/libexec/funeos-stage.sh and /vendor, marker {mark_want}, the adbd and linux license texts, etc/funeos/stock.txt as build/a105/stock.txt, the start screen picture, etc/funeos/board a105, the busybox applet links")
EOF
            ;;
        bootbcheck)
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
            ;;
        verify)
            local p n a m i dn dp dv faces f rd
            hook_kernel cma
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
            hook_kernel rdcheck "$out/boot.img" "$dir/ramdisk.files" other=stock
            hook_kernel rdcheck "$outb/boot_b.img" "$dir/ramdisk-b.files" other=funeos,own=stock lzma
            hook_kernel bootbcheck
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
            hook_kernel dt004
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
            faces=$(face_files ramdisk) || exit 1
            for f in $faces; do
                for rd in "$dir/ramdisk.files" "$dir/ramdisk-b.files"; do
                    grep -q "^\./usr/share/funeos/fonts/$f f " "$rd" || die "usr/share/funeos/fonts/$f, a font file Fonts::open needs, is not in ${rd##*/}"
                done
            done
            echo "fw-a105: usr/share/funeos/fonts in both recovery ramdisks holds the player's faces $faces"
            ;;
        cma)
            local w= x kb have words=()
            read -r -a words <<< "$cmdline"
            for x in "${words[@]}"; do
                [[ $x != cma=* ]] || w+=${w:+ }$x
            done
            [[ $w =~ ^cma=([0-9]+)([KMG])(@[^[:space:]]*)?$ ]] ||
                die "the cmdline holds '${w:-no cma= word}', want one cma=<size>K, M or G word"
            kb=$((10#${BASH_REMATCH[1]}))
            case ${BASH_REMATCH[2]} in
                M) kb=$((kb * 1024)) ;;
                G) kb=$((kb * 1048576)) ;;
            esac
            have=$("$repo/build/lib/trait.sh" "$b" kCmaKb) || die "no kCmaKb in the $b board facts"
            [[ $kb == "$have" ]] || die "the cmdline's $w is $kb kB of CMA, player/board/$b.h kCmaKb is $have"
            echo "fw-$b: the cmdline's $w is the $have kB of kCmaKb"
            ;;
        name)
            echo "$(hook_kernel kv rev) $release"
            ;;
        imglist)
            echo "$out/boot.img $outb/boot_b.img $out/dtbo.img $out/dtbo-004.img $out/vbmeta.img $out/vbmeta-zero.img"
            echo "$out/md5.txt $out/build.txt"
            ;;
        *)
            die "hook_kernel: no step $op"
            ;;
    esac
}

hook_pack() {
    local op=$1
    shift
    case $op in
        keys)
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
            ;;
        test)
            class_guard "$dir/a105.files" "$dir/ramdisk.files" "$dir/ramdisk-b.files"
            ;;
        self)
            local f=$o/host/funeos-fwsig rc=0 tc
            [[ $(cat "$o/seq") == 0 ]] || return 0
            [[ -x $f ]] || die "no $f, run BOARD=a105 player/build.sh host"
            tc=$(trust_class "$o") || exit 1
            if [[ $tc == release ]]; then
                [[ ! -e $upt.sig ]] || die "$upt.sig beside a class release seq 0 container"
                python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$f" ||
                    die "$f carries a test key, it is not built like the device binaries"
                "$f" "$upt" "$upt.sig" 0 > /dev/null || rc=$?
                ((rc == 1)) || die "$f gives ${upt##*/} with no .sig rc $rc, want 1 (unsigned), as a class release unit reads it"
                echo "fw-a105: ${upt##*/} seq 0 class release, unsigned, read unsigned by the host funeos-fwsig of class release, as on the unit"
                return 0
            fi
            python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "$f" ||
                die "$f does not trust the test key, it is not built like the device binaries"
            "$f" "$upt" "$upt.sig" 0 > /dev/null || rc=$?
            ((rc == 0)) || die "$f refuses ${upt##*/} with rc $rc, the unit would refuse it too"
            echo "fw-a105: ${upt##*/} accepted by the host funeos-fwsig built with the device flags"
            ;;
        upt)
            local p seq ver sha md5 note tc c
            rm -f "$out/verified.txt"
            for p in system boot dtbo dtbo-004 vbmeta; do
                [[ -f $out/$p.img ]] || die "no $out/$p.img, run build/a105/fw.sh pack"
            done
            hook_pack keys
            hook_pack test
            c=$(awk '$1 == "./etc/funeos/changes" && $2 == "f" {print $5}' "$dir/a105.files")
            [[ -n $c && -f $c ]] || die "a105.files: no etc/funeos/changes"
            seq=$(cat "$o/seq")
            python3 - "$upt.tmp" "$seq" "$release" "$c" "$out/system.img" "$out/dtbo.img" "$out/dtbo-004.img" \
                "$out/vbmeta.img" "$out/boot.img" <<'EOF' || die "container not written"
import hashlib, struct, sys, zlib
dst, seq, release, changes, *imgs = sys.argv[1:]
names = ["system", "dtbo", "dtbo-004", "vbmeta", "boot"]
head = bytearray(4096)
head[0:8] = b"FNA105U1"
struct.pack_into("<IIQ", head, 8, 2, len(names), int(seq))
r = release.encode()
assert 0 < len(r) <= 64, f"release {release}"
at = 24 + 64 * len(names)
head[at:at + len(r)] = r
c = open(changes, "rb").read()
assert len(c) <= 3672, f"{changes} {len(c)} bytes, the change block holds 3672"
if c:
    head[408:416] = b"FNA105C1"
    struct.pack_into("<I", head, 416, len(c))
    head[420:420 + len(c)] = c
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
                tc=$(trust_class "$o") || exit 1
                note=", unsigned"
                if [[ $tc != release ]]; then
                    note=", test signed"
                    p=$(awk '$1 == "./etc/funeos/version" && $2 == "f" {print $5}' "$dir/a105.files")
                    [[ -n $p && -f $p ]] || die "a105.files: no etc/funeos/version"
                    ver=$(cat "$p")
                    [[ ! ${ver%%-*} =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ||
                        $("$repo/build/sign/fwseq.sh" "${ver%%-*}") != 0 ]] || ver=
                    python3 "$repo/build/sign/fwstate.py" test-key --seed funeos-fw-test-1 --out "$dir/fw-test.pem"
                    python3 "$repo/build/sign/fwstate.py" sign --key "$dir/fw-test.pem" --board a105 --version "${ver:-dev}" \
                        --seq 0 --image "$upt" --out "$upt.sig" > /dev/null
                fi
                hook_pack self
            fi
            sha=$(sha256sum < "$upt" | cut -c1-64)
            md5=$(md5sum < "$upt" | cut -c1-32)
            sed -i '/^upt /d' "$out/build.txt"
            echo "upt ${upt##*/} sha256 $sha md5 $md5" >> "$out/build.txt"
            echo "fw-a105: $upt $(stat -c %s "$upt") bytes, seq $seq, sha256 $sha$note"
            ;;
        check)
            local tc c
            tc=$(trust_class "$o") || exit 1
            c=$(awk '$1 == "./etc/funeos/changes" && $2 == "f" {print $5}' "$dir/a105.files")
            [[ -n $c && -f $c ]] || die "a105.files: no etc/funeos/changes"
            python3 - "$upt" "$out/build.txt" "$(cat "$o/seq")" "$release" "$out" "$tc" \
                "$c" <<'EOF' || die "${upt##*/} check failed"
import hashlib, os, struct, sys, zlib
upt, build, seq, release, out, cls, changes = sys.argv[1:8]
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
text = b""
if h[408:4092].strip(b"\0"):
    n = struct.unpack_from("<I", h, 416)[0]
    assert h[408:416] == b"FNA105C1", f"change block magic {h[408:416]}"
    assert 1 <= n <= 3672, f"change block length {n}, want 1 to 3672"
    assert not h[420 + n:4092].strip(b"\0"), "change block bytes after the text"
    text = h[420:420 + n]
assert text == open(changes, "rb").read(), f"change block text is not {changes}"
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
    assert seq != 0 or cls != "release", f"{name}.sig beside a class release seq 0 container"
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
assert seq != 0 or sig or cls == "release", f"seq 0 class {cls} with no {name}.sig"
if seq == 0 and cls == "release":
    sig = ", unsigned, class release"
print(f"fw-a105: {name} container v2, seq {seq}, release {release}, system dtbo dtbo-004 vbmeta boot equal to the packed images, {len(d)} bytes, sha256 {sha}{sig}")
EOF
            ;;
        verify)
            (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images"
            strict_check "$kernel/Image" "the kernel Image"
            hook_pack test
            hook_pack check
            hook_pack self
            ;;
        summary)
            (cd "$out" && md5sum -c --quiet md5.txt && cp md5.txt verified.txt.tmp &&
                mv -f verified.txt.tmp verified.txt) || die "verified.txt not written"
            (cd "$outb" && md5sum -c --quiet md5.txt && cp md5.txt verified.txt.tmp &&
                mv -f verified.txt.tmp verified.txt) || die "slot-b/verified.txt not written"
            echo "fw-a105: verified.txt and slot-b/verified.txt, the images install.sh takes:"
            sed 's/^/fw-a105:   /' "$out/verified.txt"
            sed 's|  |  slot-b/|; s/^/fw-a105:   /' "$outb/verified.txt"
            ;;
        imglist)
            echo "$upt"
            ;;
        *)
            die "hook_pack: no step $op"
            ;;
    esac
}

hook_verify_extra() {
    local p a m
    grep -q '^-rwxr-xr-x 0/0 .* squashfs-root/usr/bin/funeos-gl$' "$t/list" || die "usr/bin/funeos-gl is not 0:0 755"
    grep -qx "gl:x:$gl:$gl:gl:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "gl:x:$gl:" "$t/rn/etc/group" &&
        grep -qx 'gl:\*:0:0:99999:7:::' "$t/rn/etc/shadow" || die "no gl $gl user, group and locked shadow line"
    echo "fw-a105: usr/bin/funeos-gl 0:0 755, user and group gl $gl, its password locked"
    grep -q '^-rwxr-xr-x 0/0 .* squashfs-root/usr/libexec/funeos-web/funeos-web$' "$t/list" ||
        die "usr/libexec/funeos-web/funeos-web is not 0:0 755"
    grep -qx "web:x:$web:$web:web:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "web:x:$web:" "$t/rn/etc/group" &&
        grep -qx 'web:\*:0:0:99999:7:::' "$t/rn/etc/shadow" || die "no web $web user, group and locked shadow line"
    echo "fw-a105: usr/libexec/funeos-web/funeos-web 0:0 755, user and group web $web, its password locked"
    grep -qx "dhcp:x:$dhcp:$dhcp:dhcp:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "dhcp:x:$dhcp:" "$t/rn/etc/group" &&
        grep -qx 'dhcp:\*:0:0:99999:7:::' "$t/rn/etc/shadow" || die "no dhcp $dhcp user, group and locked shadow line"
    echo "fw-a105: user and group dhcp $dhcp, its password locked"
    fx_verify squashfs-root
    [[ $(grep -c . "$t/rn/etc/funeos/ab.conf") == 1 && $(cat "$t/rn/etc/funeos/ab.conf") == other=stock ]] ||
        die "etc/funeos/ab.conf is not the one line other=stock"
    echo "fw-a105: ab.conf other=stock"
    grep -qx 'mount -t tmpfs -o mode=755,nodev,nosuid tmpfs /run' "$t/rn/etc/init.d/rcS" || die "rcS mounts no tmpfs on /run"
    grep -qx 'mkdir /run/lib' "$t/rn/etc/init.d/rcS" || die "rcS makes no /run/lib"
    [[ -d $t/rn/var && ! -L $t/rn/var && $(readlink "$t/rn/var/run") == ../run && $(readlink "$t/rn/var/lib") == /run/lib &&
        $(readlink "$t/rn/etc/resolv.conf") == /run/resolv.conf ]] ||
        die "var/run is not a link to ../run, var/lib not to /run/lib or etc/resolv.conf not to /run/resolv.conf"
    [[ -d $t/rn/lib/firmware && ! -L $t/rn/lib/firmware ]] || die "lib/firmware is not a directory"
    echo "fw-a105: rcS mounts tmpfs on /run and makes /run/lib, var/run links to ../run, var/lib to /run/lib," \
        "etc/resolv.conf to /run/resolv.conf, lib/firmware a directory"
    [[ -f $stock/vendor.img ]] || die "no $stock/vendor.img to check the firmware link targets in"
    command -v debugfs > /dev/null || die "no debugfs to check the firmware link targets with"
    while read -r p a m; do
        [[ $(readlink "$t/rn/$p") == "/vendor/$a" ]] || die "$p is not a link to /vendor/$a"
        [[ $(debugfs -R "cat /$a" "$stock/vendor.img" 2> /dev/null | md5sum | cut -d' ' -f1) == "$m" ]] ||
            die "/vendor/$a in $stock/vendor.img is not md5 $m"
    done < "$vfw"
    a=$("$repo/build/lib/trait.sh" "$b" kFxLib)
    m=$("$repo/build/lib/trait.sh" "$b" kFxSha)
    [[ $a == /vendor/* && $(debugfs -R "cat ${a#/vendor}" "$stock/vendor.img" 2> /dev/null | sha256sum | cut -d' ' -f1) == "$m" ]] ||
        die "$a in $stock/vendor.img is not sha256 kFxSha $m"
    debugfs -R "cat ${a#/vendor}" "$stock/vendor.img" 2> /dev/null > "$t/fxlib" || die "$a was not read from $stock/vendor.img"
    fx_build "$t/fxlib"
    rm -f "$t/fxlib"
    a=$("$repo/build/lib/trait.sh" "$b" kFxTables)
    p=$("$repo/build/lib/trait.sh" "$b" kFxVinyl)
    while read -r a m; do
        [[ $a == /vendor/* && $(debugfs -R "cat ${a#/vendor}" "$stock/vendor.img" 2> /dev/null | sha256sum | cut -d' ' -f1) == "$m" ]] ||
            die "$a in $stock/vendor.img is not sha256 $m"
    done << EOF
$a.bin dfc87d4b071c8b6a295690daefc2df889e827c393ae0411d54bcd14d5d3956f4
$a.dcfg ab7841e844f83d9a7dc5dc63c757b8d3d4a43940a20bf061e39a4b3d73cce4f7
$p 3817b64c64c71c7e356b4fcdf9f988a1875ddcb898cd2f7e2704b3b10fe851c6
EOF
    echo "fw-a105: kFxLib, kFxTables and kFxVinyl sha256 and kFxBuild checked in the stock vendor.img"
    echo "fw-a105: $(wc -l < "$vfw") firmware links as kernel/boards/a105/vendor-fw.txt, targets md5 checked in the stock vendor.img"
    local w o v n=0 f=$t/ext4.img ok=(has_journal ext_attr resize_inode dir_index filetype extent 64bit flex_bg ea_inode mmp
        inline_data encrypt metadata_csum_seed large_dir sparse_super large_file uninit_bg dir_nlink extra_isize huge_file
        bigalloc metadata_csum quota project)
    for w in $(cat "$t/rn/etc/funeos/vfat.opts" "$t/rn/etc/funeos/card.opts" | tr , ' '); do
        case $w in
            codepage=*) o=NLS_CODEPAGE_${w#*=} ;;
            iocharset=*) v=${w#*=}; o=NLS_$(echo "$v" | tr 'a-z-' 'A-Z_') ;;
            *) continue ;;
        esac
        grep -qx "CONFIG_$o=y" "$kernel/config" || die "$w needs CONFIG_$o=y, $kernel/config does not have it"
        n=$((n + 1))
    done
    echo "fw-a105: card mount options: $n codepage and iocharset words, each built into the kernel"
    n=0
    rm -f "$f"
    truncate -s 64M "$f"
    MKE2FS_CONFIG=$t/rn/etc/mke2fs.conf mke2fs -q -F -t ext4 "$f" > /dev/null || die "mke2fs with the image's mke2fs.conf failed"
    for w in $(dumpe2fs -h "$f" 2> /dev/null | sed -n 's/^Filesystem features: *//p'); do
        [[ " ${ok[*]} " == *" $w "* ]] || die "mke2fs.conf gives ext4 feature $w, which the 4.14 ext4 does not mount read write"
        n=$((n + 1))
    done
    rm -f "$f"
    (( n > 0 )) || die "no ext4 features read from dumpe2fs"
    echo "fw-a105: mke2fs.conf: $n ext4 features, each one 4.14 mounts read write (no orphan_file)"
    for w in wlan u_audio usb_f_uac2; do
        python3 "$repo/build/a105/modcheck.py" "$t/rn/lib/modules/$release/$w.ko" "$kernel/Module.symvers" "$release"
    done
    [[ $(cat "$t/rn/lib/modules/$release/modules.dep") == $'u_audio.ko:\nusb_f_uac2.ko: u_audio.ko\nwlan.ko:' ]] ||
        die "modules.dep is not u_audio.ko, usb_f_uac2.ko on it and wlan.ko"
}
