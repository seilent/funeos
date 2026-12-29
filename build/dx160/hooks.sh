hook_kernel() {
    local op=$1
    shift
    case $op in
        kv)
            awk -v k="$1" '$1 == k {print $2}' "$table"
            ;;
        fws)
            awk '$1 == "fw" && $3 == "from" {print $2}' "$table"
            ;;
        fv)
            awk -v f="$1" -v k="$2" '$1 == "fw" && $2 == f && $3 == k {print $4, $5}' "$table"
            ;;
        link)
            local w x
            read -r w x <<< "$(hook_kernel fv "$1" from)"
            case $w in
                parts) echo "$parts/boot.img" ;;
                ota) echo "$ota/boot.img" ;;
                *) die "build/dx160/kernel.txt gives firmware $1 no from row of parts or ota" ;;
            esac
            ;;
        src)
            local l
            l=$(hook_kernel link "$1") || exit 1
            realpath -e "$l" 2> /dev/null || die "no $l, the stock boot of firmware $1:" \
                "point FUNEOS_DX160_PARTS at a dir with the dev unit's boot.img cut (build/dx160/install.sh parts" \
                "writes it into $work/dx160-stock/dx160/parts) or FUNEOS_DX160_OTA at the dir of the OTA's boot.img," \
                "each with its boot.img.sha256 beside it"
            ;;
        stock)
            local f p r v=${vendor%/}
            for f in $(hook_kernel fws); do
                p=$(hook_kernel link "$f") || exit 1
                r=$(realpath -e "$p") || die "no $p, the stock boot of firmware $f"
                [[ -f $p.sha256 ]] || die "no $p.sha256, the sum of $p"
                (cd "${p%/*}" && sha256sum -c --quiet --strict "${p##*/}.sha256") > /dev/null ||
                    die "$p ($r) is not its $p.sha256"
            done
            r=$(realpath -e "$v") || die "no $v, the vendor tree"
            [[ -f $v.list && -f $v.list.sha256 ]] || die "no $v.list or $v.list.sha256, the sums of $v"
            (cd "${v%/*}" && sha256sum -c --quiet --strict "${v##*/}.list.sha256") > /dev/null ||
                die "$v.list is not the one $v.list.sha256 sums"
            cmp -s "$v.list" <(cd "$r" && find . -type f -printf "%y %m %s %P\n" -o -printf "%y %m - %P\n" |
                LC_ALL=C sort -k4) ||
                die "$r is not the tree $v.list lists"
            echo "fw-dx160: the stock boots and $v ($r) match their sums"
            ;;
        inputs)
            if package bt; then
                [[ -f $bt/bin/hciattach ]] || die "no $bt/bin/hciattach, run BOARD=$b player/bt/build.sh"
            fi
            ;;
        check)
            local f s n want size have
            [[ -n $(hook_kernel fws) && -z $(hook_kernel fws | sort | uniq -d) &&
                $(awk '$1 == "fw" && $3 == "from" && $4 == "parts"' "$table" | wc -l) == 1 ]] ||
                die "build/dx160/kernel.txt names no firmware, one twice, or not one from parts"
            for f in $(hook_kernel fws); do
                [[ $f =~ ^[0-9]+(\.[0-9]+)+$ &&
                    $(awk -v f="$f" '$1 == "fw" && $2 == f {print $3}' "$table" | sort | tr '\n' ' ') == "boot dtb from kernel second " ]] ||
                    die "build/dx160/kernel.txt firmware $f, want a dotted number with one from, boot, kernel, second and dtb row"
                s=$(hook_kernel src "$f") || exit 1
                [[ -f $s ]] || die "no $s, the stock boot of firmware $f: run build/dx160/install.sh parts or set FUNEOS_DX160_PARTS" \
                    "for the dev unit's cut, FUNEOS_DX160_OTA for the dir of the OTA's boot.img"
                read -r want size <<< "$(hook_kernel fv "$f" boot)"
                have=$(md5sum < "$s" | cut -c1-32)
                [[ $have == "$want" && $(stat -c %s "$s") == "$size" ]] ||
                    die "$s is md5 $have, $(stat -c %s "$s") bytes; build/dx160/kernel.txt has firmware $f boot $want, $size bytes"
                hook_kernel cut "$s" "$dir/fw/$f/cut"
                for n in kernel second; do
                    read -r want size <<< "$(hook_kernel fv "$f" "$n")"
                    have=$(md5sum < "$dir/fw/$f/cut/$n" | cut -c1-32)
                    [[ $have == "$want" && $(stat -c %s "$dir/fw/$f/cut/$n") == "$size" ]] ||
                        die "the $n cut of $s is md5 $have, $(stat -c %s "$dir/fw/$f/cut/$n") bytes; build/dx160/kernel.txt has" \
                            "firmware $f $n $want, $size bytes"
                done
            done
            ;;
        cut)
            mkdir -p "$2"
            python3 - "$1" "$2" <<'EOF' || die "no kernel and second cut from $1"
import struct, sys
d = open(sys.argv[1], "rb").read()
ks, rs, ss, page = (struct.unpack_from("<I", d, o)[0] for o in (8, 16, 24, 36))
assert d[:8] == b"ANDROID!" and page == 2048, "no Android boot image with 2048 byte pages"
at = page + -(-ks // page) * page + -(-rs // page) * page
open(sys.argv[2] + "/kernel", "wb").write(d[page:page + ks])
open(sys.argv[2] + "/second", "wb").write(d[at:at + ss])
EOF
            ;;
        entry)
            mkdir -p "$2"
            python3 - "$1" "$2" <<'EOF' || die "no rk-kernel.dtb pulled from $1"
import struct, sys
d = open(sys.argv[1], "rb").read()
magic, ver, cver, hb, toff, eb, n = struct.unpack_from("<4sHHBBBxI", d, 0)
assert magic == b"RSCE" and (ver, cver, hb, toff, eb) == (0, 0, 1, 1, 1), "no RSCE version 0 header with one block entries"
es = []
for i in range(n):
    e = (toff + i * eb) * 512
    tag, name, h, hs, blk, size = struct.unpack_from("<4s220s32sIII", d, e)
    assert tag == b"ENTR", f"entry {i} tag {tag}"
    es.append((name.split(b"\0")[0], e, h, hs, blk * 512, size))
k = [x for x in es if x[0] == b"rk-kernel.dtb"]
assert len(k) == 1, f"{len(k)} rk-kernel.dtb entries"
name, e, h, hs, at, size = k[0]
end = min([x[4] for x in es if x[4] > at] + [len(d)])
assert hs == 0 and h == bytes(32), f"rk-kernel.dtb entry hash_size {hs}, want no hash"
assert at + size <= end and d[at + size:end] == bytes(end - at - size), "rk-kernel.dtb is not followed by zeros to the next file"
open(sys.argv[2] + "/stock.dtb", "wb").write(d[at:at + size])
open(sys.argv[2] + "/entry", "w").write(f"{e} {at} {end}\n")
EOF
            ;;
        patch)
            local c=$1 d=$2 e at end
            command -v dtc > /dev/null || die "no dtc on this host, the rk-kernel.dtb patch of the second needs it"
            hook_kernel entry "$c" "$d"
            dtc -q -I dtb -O dts -o "$d/stock.dts" "$d/stock.dtb" || die "dtc did not read the rk-kernel.dtb of $c"
            python3 - "$d/stock.dts" "$d/new.dts" <<'EOF' || die "the bt-wake-host-pull edits do not apply to the rk-kernel.dtb of $c"
import sys
s = open(sys.argv[1]).read()
a = "\t\t\tuart0-rts-gpio {\n\t\t\t\trockchip,pins = <0x02 0x1b 0x00 0x92>;\n\t\t\t\tlinux,phandle = <0xa3>;\n\t\t\t\tphandle = <0xa3>;\n\t\t\t};\n"
p = "\n\t\t\tbt-wake-host-pull {\n\t\t\t\trockchip,pins = <0x03 0x07 0x00 0x95>;\n\t\t\t\tlinux,phandle = <0xa5>;\n\t\t\t\tphandle = <0xa5>;\n\t\t\t};\n"
c = ("\twireless-bluetooth {\n\t\tcompatible = \"bluetooth-platdata\";\n\t\tclocks = <0x97 0x01>;\n\t\tclock-names = \"ext_clock\";\n"
     "\t\tuart_rts_gpios = <0x84 0x1b 0x01>;\n\t\tpinctrl-names = \"default\", \"rts_gpio\";\n\t\tpinctrl-0 = <0xa2>;\n\t\tpinctrl-1 = <0xa3>;\n")
for x, what in ((a, "the uart0-rts-gpio group"), (c, "the wireless-bluetooth node through pinctrl-0 = <0xa2>; and pinctrl-1 = <0xa3>;")):
    assert s.count(x) == 1, f"{s.count(x)} matches of {what}, want 1"
assert "phandle = <0xa5>;" not in s, "phandle 0xa5 is in use"
assert "bt-wake-host-pull" not in s, "a bt-wake-host-pull node is in the cut"
s = s.replace(a, a + p).replace(c, c.replace("<0xa2>", "<0xa2 0xa5>").replace("<0xa3>", "<0xa3 0xa5>"))
open(sys.argv[2], "w").write(s)
EOF
            dtc -q -I dts -O dtb -o "$d/new.dtb" "$d/new.dts" || die "dtc did not compile the patched rk-kernel.dtb of $c"
            read -r e at end < "$d/entry"
            python3 - "$c" "$d/new.dtb" "$d/second" "$e" "$at" "$end" <<'EOF' || die "no second written with the patched rk-kernel.dtb of $c"
import struct, sys
cut, new, out = sys.argv[1:4]
e, at, end = (int(x) for x in sys.argv[4:7])
d = bytearray(open(cut, "rb").read())
b = open(new, "rb").read()
assert len(b) <= end - at, f"the patched rk-kernel.dtb is {len(b)} bytes, its entry holds {end - at}"
d[at:end] = b + bytes(end - at - len(b))
struct.pack_into("<I", d, e + 264, len(b))
open(out, "wb").write(d)
EOF
            ;;
        second)
            local d=$dir/fw/$1/dtb want size have
            hook_kernel patch "$dir/fw/$1/cut/second" "$d"
            read -r want size <<< "$(hook_kernel fv "$1" dtb)"
            have=$(sha256sum < "$d/new.dtb" | cut -c1-64)
            [[ $have == "$want" && $(stat -c %s "$d/new.dtb") == "$size" ]] ||
                die "the patched rk-kernel.dtb of firmware $1 is sha256 $have, $(stat -c %s "$d/new.dtb") bytes;" \
                    "build/dx160/kernel.txt has $want, $size bytes"
            python3 "$repo/build/dx160/rsce.py" logo "$d/second" "$d/second.logo" "$repo/build/dx160/logo.bmp.gz" "$table" \
                > /dev/null || die "no fune logo in the second of firmware $1"
            ;;
        image)
            local s n cap=$4
            s=$(hook_kernel src "$1") || exit 1
            hook_kernel second "$1"
            python3 - "$s" "$dir/fw/$1/cut/kernel" "$3" "$dir/fw/$1/dtb/second.logo" "$2" <<'EOF' || die "no ${2##*/} written"
import struct, sys
stock, kern, rd, sec, out = sys.argv[1:6]
h = bytearray(open(stock, "rb").read(2048))
k, r, s = (open(p, "rb").read() for p in (kern, rd, sec))
assert h[:8] == b"ANDROID!" and struct.unpack_from("<I", h, 36)[0] == 2048, "no Android boot image with 2048 byte pages"
assert struct.unpack_from("<I", h, 8)[0] == len(k) and struct.unpack_from("<I", h, 24)[0] == len(s), \
    "the stock header's kernel or second size is not the cut's"
struct.pack_into("<I", h, 16, len(r))
open(out, "wb").write(bytes(h) + b"".join(x + bytes(-len(x) % 2048) for x in (k, r, s)))
EOF
            python3 "$repo/build/dx160/rkid.py" fix "$2" > /dev/null || die "rkid.py fix of ${2##*/} failed"
            python3 "$repo/build/dx160/rkid.py" check "$2" > /dev/null || die "rkid.py check refuses ${2##*/}"
            n=$(stat -c %s "$2")
            (( n <= cap )) || die "${2##*/} is $n bytes, over the $cap byte cap of its partition's image"
            ;;
        files)
            local f v p s m
            f=$("$repo/build/lib/trait.sh" "$b" kTouchBlankFb) || die "no kTouchBlankFb in the $b board facts"
            [[ $f =~ ^fb[0-9]+$ ]] || die "kTouchBlankFb '$f', want one fb name"
            echo "$f" | text 644 etc/funeos/touchfb
            f=$("$repo/build/lib/trait.sh" "$b" kDataUuid) || die "no kDataUuid in the $b board facts"
            [[ $f =~ ^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$ ]] ||
                die "kDataUuid '$f', want one lowercase random UUID"
            echo "$f" | text 644 etc/funeos/datauuid
            while read -r p s m; do
                [[ -f $vendor/$s ]] || die "no $vendor/$s, set FUNEOS_DX160_VENDOR to the OTA's vendor tree"
                v=$(sha256sum < "$vendor/$s" | cut -c1-64)
                [[ $v == "$m" ]] || die "$vendor/$s sha256 $v, build/dx160/vendor.txt has $m"
                add 644 "$vendor/$s" "$p" vendor
            done < "$repo/build/dx160/vendor.txt"
            if package bt; then
                add 755 "$bt/bin/hciattach" usr/bin/hciattach bt
            fi
            stage_ramdisk "$dir/writer.files" "$dir/wrd" writer
            font_check "$dir/wrd" "the writer ramdisk"
            python3 "$repo/build/lib/cpio.py" write "$dir/writer.files" "$dir/wrd" "$epoch" "$dir/writer.img" gzip funeos-menu-1 ||
                die "writer.img: cpio.py write failed"
            truncate -s %4 "$dir/writer.img"
            for f in $(hook_kernel fws); do
                hook_kernel image "$f" "$dir/recovery-$f.img" "$dir/writer.img" "$recovery_max"
            done
            add 644 "$dir/writer.img" usr/libexec/funeos-writer/ramdisk.img build
            for f in $(hook_kernel fws); do
                echo "$f $(stat -c %s "$dir/recovery-$f.img") $(sha256sum < "$dir/recovery-$f.img" | cut -c1-64)"
            done | text 644 etc/funeos/writer
            gzip -dc "$repo/build/dx160/logo.bmp.gz" | sha256sum | cut -c1-64 | text 644 etc/funeos/logo
            ;;
        ramdisk_rows)
            local d f x faces lics=("$o/licenses") g=$dir/rdgen-writer
            if [[ ${1:-} == writer ]]; then
                rm -rf "${g:?}"
                mkdir -p "$g"
                trust_class "$o" > "$g/trust" || exit 1
                testkey_mark "$o" > "$g/testkey" || exit 1
                gzip -dc "$repo/build/dx160/logo.bmp.gz" | sha256sum | cut -c1-64 > "$g/logo"
                "$repo/build/lib/trait.sh" "$b" kDataUuid > "$g/datauuid" || die "no kDataUuid in the $b board facts"
                add 755 "$repo/build/dx160/early/writer" init dx160
                add 755 "$o/$arch/funeos-writer" usr/bin/funeos-writer player
                add 755 "$o/$arch/funeos-fbmsg" usr/bin/funeos-fbmsg player
                add 755 "$o/$arch/funeos-rescue" usr/bin/funeos-rescue player
                add 755 "$o/$arch/funeos-fatck" usr/bin/funeos-fatck player
                add 755 "$o/$arch/funeos-plslot" usr/bin/funeos-plslot player
                add 755 "$o/$arch/funeos-flock" usr/bin/funeos-flock player
                add 755 "$exf/fsck.exfat" usr/lib/funeos/fsck/fsck.exfat exfatprogs
                echo "./usr/lib/funeos/fsck d 111 exfatprogs" >> "$manifest"
                add 755 "$e2fs/e2fsck" sbin/e2fsck e2fsprogs
                add 755 "$e2fs/mke2fs" sbin/mke2fs e2fsprogs
                add 644 "$repo/build/dx160/rootfs/etc/mke2fs.conf" etc/mke2fs.conf dx160
                add 644 "$g/datauuid" etc/funeos/datauuid build
                add 644 "$e2fs/NOTICE" usr/share/doc/funeos/licenses/e2fsprogs.txt e2fsprogs
                add 755 "$adbd/$arch/adbd" usr/bin/adbd adbd
                add 755 "$repo/build/stage/rootfs/sbin/usb_adb_enable.sh" sbin/usb_adb_enable.sh stage
                add 755 "$repo/build/stage/rootfs/etc/init.d/S05adb" etc/init.d/S05adb stage
                add 755 "$repo/build/recovery/funeos-rec" usr/libexec/funeos-rec player
                add 755 "$repo/build/rootfs/usr/libexec/funeos-datafw" usr/libexec/funeos-datafw player
                add 644 "$repo/build/rootfs/usr/libexec/funeos-bounded.sh" usr/libexec/funeos-bounded.sh player
                add 644 "$repo/build/rootfs/usr/libexec/funeos-logmask.sed" usr/libexec/funeos-logmask.sed player
                add 644 "$o/datatable" etc/funeos/datatable player
                faces=$(face_files ramdisk) || exit 1
                for f in $faces OFL.txt; do
                    add 644 "$o/fonts/$f" "usr/share/funeos/fonts/$f" player
                done
                add 644 "$g/trust" etc/funeos/trust build
                add 644 "$g/testkey" etc/funeos/testkey build
                add 644 "$g/logo" etc/funeos/logo build
                x=$("$repo/build/lib/trait.sh" "$b" kExfatReadOnly) && [[ $x == [01] ]] ||
                    die "no kExfatReadOnly in the $b board facts"
                if [[ $x == 0 ]]; then
                    : > "$g/exfat.rw"
                    add 644 "$g/exfat.rw" etc/funeos/exfat.rw build
                fi
                lics+=("$adbd/licenses" "$exf/licenses")
            else
                add 755 "$repo/build/dx160/early/init" init dx160
            fi
            add 644 "$repo/build/stage/rootfs/usr/libexec/funeos-stage.sh" usr/libexec/funeos-stage.sh stage
            add 644 "$repo/build/dx160/rootfs/usr/libexec/funeos-dx160.sh" usr/libexec/funeos-dx160.sh dx160
            add 755 "$o/$arch/funeos-early" usr/bin/funeos-early player
            add 644 "$repo/build/dx160/rootfs/etc/funeos/board" etc/funeos/board dx160
            for d in "${lics[@]}"; do
                compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
                for f in "$d"/*.txt; do
                    add 644 "$f" "usr/share/doc/funeos/licenses/${f##*/}" license
                done
            done
            ;;
        pack)
            local rd=$dir/ramdisk.img f s p n imgs=()
            for f in $(hook_kernel fws); do
                imgs+=("boot-$f.img")
            done
            for f in boot.img "${imgs[@]}" verified.txt; do
                rm -f "$out/$f"
            done
            hook_kernel check
            stage_inputs
            [[ -f $out/system.img && -f $dir/writer.img && -f $dir/writer.files ]] ||
                die "no $out/system.img, writer.img or writer.files, run build/dx160/fw.sh rootfs"
            stage_ramdisk "$dir/ramdisk.files" "$dir/rd"
            python3 "$repo/build/lib/cpio.py" write "$dir/ramdisk.files" "$dir/rd" "$epoch" "$rd" || die "ramdisk.img: cpio.py write failed"
            truncate -s %4 "$rd"
            for f in $(hook_kernel fws); do
                hook_kernel image "$f" "$out/boot-$f.img" "$rd" "$boot_max"
            done
            p=$(awk '$1 == "fw" && $3 == "from" && $4 == "parts" {print $2}' "$table")
            cp "$out/boot-$p.img" "$out/boot.img"
            {
                for f in $(hook_kernel fws); do
                    s=$(hook_kernel src "$f") || exit 1
                    echo "firmware $f: kernel $(hook_kernel fv "$f" kernel | cut -d' ' -f1) second $(hook_kernel fv "$f" second | cut -d' ' -f1)" \
                        "from $s $(hook_kernel fv "$f" boot | cut -d' ' -f1)"
                    echo "firmware $f: rk-kernel.dtb $(md5sum < "$dir/fw/$f/dtb/stock.dtb" | cut -c1-32) as cut," \
                        "$(md5sum < "$dir/fw/$f/dtb/new.dtb" | cut -c1-32) with bt-wake-host-pull, second" \
                        "$(md5sum < "$dir/fw/$f/dtb/second.logo" | cut -c1-32), the dtb second with the fune logo in" \
                        "logo.bmp and logo_kernel.bmp"
                    echo "firmware $f: boot-$f.img $(stat -c %s "$out/boot-$f.img") bytes, the stock header but ramdisk_size and id"
                done
                echo "boot.img the boot-$p.img of firmware $p, the dev unit's cut"
                echo "release $(hook_kernel name)"
                echo "ramdisk $(stat -c %s "$rd") bytes, $(wc -l < "$dir/ramdisk.files") entries"
                echo "writer ramdisk $(stat -c %s "$dir/writer.img") bytes, $(wc -l < "$dir/writer.files") entries"
            } > "$out/build.txt"
            (cd "$out" && md5sum boot.img "${imgs[@]}" system.img > md5.txt)
            n=$(stat -c %s "$out/boot.img")
            echo "fw-dx160: packed $out, boot.img $n of $boot_max bytes:"
            sed 's/^/fw-dx160:   /' "$out/md5.txt" "$out/build.txt"
            ;;
        verify)
            local f s want size p w n tc scripts
            [[ -f $out/boot.img && -f $out/md5.txt ]] || die "no $out/boot.img, run build/dx160/fw.sh all"
            (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images"
            p=$(awk '$1 == "fw" && $3 == "from" && $4 == "parts" {print $2}' "$table")
            cmp -s "$out/boot.img" "$out/boot-$p.img" || die "boot.img is not boot-$p.img, the image of the dev unit's firmware $p"
            rm -rf "${t:?}"
            mkdir -p "$t"
            for f in $(hook_kernel fws); do
                s=$(hook_kernel src "$f") || exit 1
                [[ -f $out/boot-$f.img ]] || die "no $out/boot-$f.img, run build/dx160/fw.sh pack"
                hook_kernel entry "$dir/fw/$f/cut/second" "$t/fw/$f"
                read -r want size <<< "$(hook_kernel fv "$f" dtb)"
                python3 - "$out/boot-$f.img" "$s" "$dir/fw/$f/cut/kernel" "$dir/fw/$f/cut/second" "$dir/ramdisk.img" "$boot_max" \
                    "$t/fw/$f/entry" "$want" "$size" "$f" "$repo/build/dx160/logo.bmp.gz" \
                    "$(hook_kernel kv logo)" <<'EOF' || die "boot-$f.img check failed"
import gzip, hashlib, struct, sys
img, stock, kern, sec, rd, cap, ent, dsha, dsize, fw, gz, lmd5 = sys.argv[1:13]
b = open(img, "rb").read()
a = open(stock, "rb").read(2048)
k, s, r = (open(p, "rb").read() for p in (kern, sec, rd))
e, ds, end = (int(x) for x in open(ent).read().split())
n = int(dsize)
ks, rs, ss, page = (struct.unpack_from("<I", b, o)[0] for o in (8, 16, 24, 36))
assert b[:8] == b"ANDROID!" and page == 2048, "magic or page size"
assert b[:16] == a[:16] and b[20:576] == a[20:576] and b[608:2048] == a[608:2048], \
    "header differs from the stock boot cut beyond ramdisk_size and id"
assert ks % 4 == 0 and rs % 4 == 0 and ss % 4 == 0, f"sizes {ks} {rs} {ss}, U-Boot hashes in 32 bit words"
at = page + -(-ks // page) * page
assert b[page:page + ks] == k, "kernel bytes differ from the cut"
assert rs == len(r) and b[at:at + rs] == r, "ramdisk bytes differ from ramdisk.img"
at += -(-rs // page) * page
c = b[at:at + ss]
assert ss == len(s) and struct.unpack_from("<I", c, e + 264)[0] == n and hashlib.sha256(c[ds:ds + n]).hexdigest() == dsha, \
    "the second's rk-kernel.dtb is not the patched dtb of build/dx160/kernel.txt"
lg = gzip.decompress(open(gz, "rb").read())
assert hashlib.md5(lg).hexdigest() == lmd5, "build/dx160/logo.bmp.gz is not the logo row of build/dx160/kernel.txt"
x, logos = bytearray(c), 0
for i in range(struct.unpack_from("<I", c, 12)[0]):
    o = (c[9] + i * c[10]) * 512
    name = c[o + 4:o + 224].split(b"\0")[0]
    if name in (b"logo.bmp", b"logo_kernel.bmp"):
        la, ln = struct.unpack_from("<II", c, o + 260)
        la *= 512
        assert ln == len(lg) and c[la:la + ln] == lg and s[la:la + 54] == lg[:54], \
            f"the second's {name.decode()} is not the fune logo over a stock logo of its size and header"
        x[la:la + ln] = s[la:la + ln]
        logos += 1
assert logos == 2, f"{logos} logo entries in the second, want logo.bmp and logo_kernel.bmp"
assert x[:e + 264] == s[:e + 264] and x[e + 268:ds] == s[e + 268:ds] and x[ds + n:end] == bytes(end - ds - n) and x[end:] == s[end:], \
    "second bytes beyond rk-kernel.dtb, its zero fill and its size, and the two logos, differ from the cut"
assert len(b) == at + -(-ss // page) * page and len(b) <= int(cap), f"{len(b)} bytes"
print(f"fw-dx160: boot-{fw}.img v0, header as firmware {fw}'s stock boot but ramdisk_size and id, kernel {ks} bytes"
      f" equal to its cut, second {ss} bytes equal to its cut but rk-kernel.dtb, the patched dtb of sha256 {dsha[:16]}"
      f" and {n} bytes, and its size, and logo.bmp and logo_kernel.bmp, the fune logo of md5 {lmd5[:8]}, ramdisk {rs}"
      f" bytes, {len(b)} of {cap} bytes")
EOF
                python3 "$repo/build/dx160/rkid.py" check "$out/boot-$f.img" > /dev/null || die "rkid.py check refuses boot-$f.img"
                python3 "$repo/build/lib/cpio.py" check "$dir/ramdisk.files" "$out/boot-$f.img" "$epoch" ||
                    die "boot-$f.img ramdisk check failed"
            done
            ! grep -qE '^\./(usr/bin/adbd|etc/init\.d/S05adb|usr/bin/funeos) ' "$dir/ramdisk.files" ||
                die "the ramdisk holds adbd, S05adb or the player"
            for f in init usr/bin/funeos-early usr/libexec/funeos-stage.sh usr/libexec/funeos-dx160.sh etc/funeos/board; do
                grep -q "^\./$f f " "$dir/ramdisk.files" || die "no /$f in the ramdisk"
            done
            echo "fw-dx160: rkid.py check ok, boot.img the boot-$p.img of the dev unit's firmware, ramdisk /init the early stage" \
                "with funeos-early, funeos-stage.sh, funeos-dx160.sh and the board file, no adbd"
            [[ -f $dir/writer.img && -f $dir/writer.files ]] || die "no $dir/writer.img or writer.files, run build/dx160/fw.sh rootfs"
            for f in $(hook_kernel fws); do
                python3 - "$out/boot-$f.img" "$dir/writer.img" "$t/fw/$f/recovery.img" <<'EOF' || die "no writer composed from boot-$f.img"
import struct, sys
boot, rd, out = sys.argv[1:4]
b, r = (open(p, "rb").read() for p in (boot, rd))
pg = lambda x: -(-x // 2048) * 2048
ks, rs, ss = (struct.unpack_from("<I", b, o)[0] for o in (8, 16, 24))
ro = 2048 + pg(ks)
so = ro + pg(rs)
assert len(r) % 4 == 0, f"the writer ramdisk is {len(r)} bytes, off a 4 byte word"
d = bytearray(b[:ro] + r + bytes(pg(len(r)) - len(r)) + b[so:so + pg(ss)])
struct.pack_into("<I", d, 16, len(r))
assert d[ro:ro + 4] == b"\x1f\x8b\x08\x08" and d[ro + 10:ro + 24] == b"funeos-menu-1\0", \
    "no funeos-menu-1 name in the gzip header of the writer ramdisk"
open(out, "wb").write(d)
EOF
                python3 "$repo/build/dx160/rkid.py" fix "$t/fw/$f/recovery.img" > /dev/null ||
                    die "rkid.py fix of the writer composed from boot-$f.img failed"
                cmp -s "$t/fw/$f/recovery.img" "$dir/recovery-$f.img" ||
                    die "recovery-$f.img is not the writer composed from boot-$f.img as the unit composes it"
                n=$(stat -c %s "$t/fw/$f/recovery.img")
                ((n <= recovery_max)) || die "recovery-$f.img is $n bytes, over the $recovery_max byte cap of a recovery image"
                python3 "$repo/build/lib/cpio.py" check "$dir/writer.files" "$t/fw/$f/recovery.img" "$epoch" ||
                    die "the writer ramdisk check of firmware $f failed"
            done
            ! awk '$2 == "f" && ($1 == "./usr/bin/funeos" ||
                ($1 ~ /^\.\/etc\/init\.d\// && $1 != "./etc/init.d/S05adb")) {f = 1} END {exit !f}' "$dir/writer.files" ||
                die "the writer ramdisk holds the player or an init script other than S05adb"
            while read -r f s; do
                [[ $(awk -v p="./$f" '$1 == p && $2 == "f" {print $5}' "$dir/writer.files") == "$s" ]] ||
                    die "the writer ramdisk's $f is not $s"
            done <<EOF
init $repo/build/dx160/early/writer
usr/bin/funeos-writer $o/$arch/funeos-writer
usr/bin/funeos-fbmsg $o/$arch/funeos-fbmsg
usr/bin/funeos-early $o/$arch/funeos-early
usr/bin/funeos-rescue $o/$arch/funeos-rescue
usr/bin/funeos-fatck $o/$arch/funeos-fatck
usr/bin/funeos-plslot $o/$arch/funeos-plslot
usr/bin/funeos-flock $o/$arch/funeos-flock
usr/bin/adbd $adbd/$arch/adbd
usr/lib/funeos/fsck/fsck.exfat $exf/fsck.exfat
sbin/e2fsck $e2fs/e2fsck
sbin/mke2fs $e2fs/mke2fs
etc/mke2fs.conf $repo/build/dx160/rootfs/etc/mke2fs.conf
sbin/usb_adb_enable.sh $repo/build/stage/rootfs/sbin/usb_adb_enable.sh
etc/init.d/S05adb $repo/build/stage/rootfs/etc/init.d/S05adb
usr/libexec/funeos-stage.sh $repo/build/stage/rootfs/usr/libexec/funeos-stage.sh
usr/libexec/funeos-dx160.sh $repo/build/dx160/rootfs/usr/libexec/funeos-dx160.sh
usr/libexec/funeos-rec $repo/build/recovery/funeos-rec
usr/libexec/funeos-datafw $repo/build/rootfs/usr/libexec/funeos-datafw
usr/libexec/funeos-bounded.sh $repo/build/rootfs/usr/libexec/funeos-bounded.sh
usr/libexec/funeos-logmask.sed $repo/build/rootfs/usr/libexec/funeos-logmask.sed
etc/funeos/board $repo/build/dx160/rootfs/etc/funeos/board
etc/funeos/datatable $o/datatable
usr/share/funeos/fonts/selawk.ttf $o/fonts/selawk.ttf
EOF
            grep -q '^\./usr/lib/funeos/fsck d 111 ' "$dir/writer.files" ||
                die "usr/lib/funeos/fsck, the check's own root, is not a dir of mode 111 in the writer ramdisk"
            for f in etc/funeos/trust etc/funeos/testkey; do
                grep -q "^\./$f f " "$dir/writer.files" || die "no /$f in the writer ramdisk"
            done
            f=$(awk '$1 == "./etc/funeos/logo" && $2 == "f" {print $5}' "$dir/writer.files")
            [[ -n $f && $(cat "$f") == "$(gzip -dc "$repo/build/dx160/logo.bmp.gz" | sha256sum | cut -c1-64)" ]] ||
                die "the writer ramdisk's etc/funeos/logo is not the sha256 of the fune logo, an install from the" \
                    "menu is refused"
            w=$o/$arch/funeos-writer
            scripts=("$repo/build/dx160/early/writer" "$repo/build/stage/rootfs/usr/libexec/funeos-stage.sh"
                "$repo/build/dx160/rootfs/usr/libexec/funeos-dx160.sh" "$repo/build/rootfs/usr/libexec/funeos-datafw")
            p=$(grep -hE '(^|[^A-Za-z0-9_-])(poweroff|reboot|halt)($|[^A-Za-z0-9_-])' "${scripts[@]}" || true)
            [[ $p == '    funeos-writer run; [ $? = 3 ] || { sync; poweroff -f; while :; do sleep 60; done; }' ]] ||
                die "the writer ramdisk's init runs a power command other than the one after a funeos-writer run with no" \
                    "recovery menu exit"
            grep -qF '/etc/init.d/S05adb on funemenu ' "${scripts[0]}" ||
                die "the recovery menu's adb does not take the serial prefix funemenu, a computer reads it as funeOS"
            p=$(grep -hE '(poweroff|reboot) -f' "$repo/build/recovery/funeos-rec" || true)
            [[ $p == 'do_reboot=${FUNEOS_REBOOT:-reboot -f}'$'\n''do_poweroff=${FUNEOS_POWEROFF:-poweroff -f}' ]] &&
                grep -qxF '    /usr/libexec/funeos-rec run $want "$because"' "${scripts[0]}" ||
                die "the recovery menu's restart and power off are not funeos-rec's own two"
            ! grep -nE '(^|[^A-Za-z0-9_-])(poweroff|reboot)($|[^A-Za-z0-9_-])' "$repo/build/stage/rootfs/etc/init.d/S05adb" ||
                die "the writer ramdisk's S05adb runs a power command"
            f=$repo/build/recovery/funeos-rec
            p=$(grep -hE '(^|[^A-Za-z0-9_-])(of=|mke2fs|mkdosfs|mkfs|blkdiscard)' "${scripts[@]}" "$f" \
                "$repo/build/stage/rootfs/etc/init.d/S05adb" | grep -vE '^ +(say |why=)"[^";|&]*"$' || true)
            [[ $p == '    MKE2FS_CONFIG=$r/etc/mke2fs.conf "$r/sbin/mke2fs" -q -F -t ext4 -b 4096 -m 0 -U "${3:?}" \' &&
                $(cat "${scripts[@]}" "$f" | grep -c data_format) == 2 ]] &&
                grep -qxF '            dx160:format) format_dx160 ;;' "$f" &&
                grep -qxF '        failed | empty) ;;' "$f" ||
                die "a script of the writer ramdisk writes a partition, or formats other than by FORMAT STORAGE after a" \
                    "failed repair"
            f=$(awk '$1 == "./etc/funeos/datauuid" && $2 == "f" {print $5}' "$dir/writer.files")
            [[ -n $f && $(cat "$f") == "$("$repo/build/lib/trait.sh" "$b" kDataUuid)" ]] ||
                die "the writer ramdisk's etc/funeos/datauuid is not kDataUuid"
            tc=$(trust_class "$o") || exit 1
            [[ $(cat "$(awk '$1 == "./etc/funeos/trust" && $2 == "f" {print $5}' "$dir/writer.files")") == "$tc" &&
                $(cat "$(awk '$1 == "./etc/funeos/testkey" && $2 == "f" {print $5}' "$dir/writer.files")") == "$(testkey_mark "$o")" ]] ||
                die "the writer ramdisk's etc/funeos/trust and testkey are not the $tc build's class and marker"
            if [[ $tc == release ]]; then
                python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$w" "$o/$arch/funeos-rescue" ||
                    die "the writer ramdisk's funeos-writer or funeos-rescue carries a test key in a release build"
            else
                python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "$w" ||
                    die "the writer ramdisk's funeos-writer lacks the firmware test key of a $tc build"
            fi
            echo "fw-dx160: recovery-FW.img for firmware" $(hook_kernel fws) "the writer composed from boot-FW.img as the" \
                "unit composes it, within recovery_max $recovery_max, its ramdisk build/dx160/early/writer as init, which" \
                "powers off after funeos-writer or opens the recovery menu, whose restart and power off are funeos-rec's," \
                "the $tc build's funeos-writer, trust and marker, the build's funeos-rescue, adbd and tools, no player, mke2fs" \
                "for FORMAT STORAGE alone, funeos-menu-1 as its gzip name"
            ;;
        name)
            echo "$(hook_kernel kv release), iBasso firmware" $(hook_kernel fws)
            ;;
        imglist)
            local f
            echo "$out/boot.img $out/md5.txt $out/build.txt $out/verified.txt"
            for f in $(hook_kernel fws); do
                echo "$out/boot-$f.img"
            done
            ;;
        dirs) ;;
        *)
            die "hook_kernel: no step $op"
            ;;
    esac
}

upt_facts() {
    local f s
    seq=$(cat "$o/seq")
    ver=$(tag_of "$o/$arch/funeos")
    [[ $ver =~ ^[A-Za-z0-9._+-]+$ ]] || die "$o/$arch/funeos carries no single FUNEOS_VERSION"
    [[ -z $prev || -z $first ]] || die "FUNEOS_DX160_FIRST and FUNEOS_DX160_PREV both set: a first release has no previous ${upt##*/}"
    ((seq == 0)) || [[ -n $prev || $first == "$ver" ]] ||
        die "seq $seq with no FUNEOS_DX160_PREV: set it to the previous release's ${upt##*/}, or FUNEOS_DX160_FIRST=$ver for the first release"
    changes=$(awk '$1 == "./etc/funeos/changes" && $2 == "f" {print $5}' "$dir/$b.files")
    [[ -n $changes && -f $changes ]] || die "$b.files: no etc/funeos/changes"
    fwargs=()
    for f in $(hook_kernel fws); do
        s=$(hook_kernel src "$f") || exit 1
        fwargs+=("$f" "$s" "$out/boot-$f.img")
    done
    e2fs_host
    "$e2h/debugfs" -R "cat /etc/funeos/writer" "$out/system.img" > "$dir/writer.rows" 2> "$dir/writer.err" ||
        die "debugfs refuses $out/system.img"
    [[ -z $(grep -v '^debugfs ' "$dir/writer.err") && -s $dir/writer.rows ]] ||
        die "etc/funeos/writer not read from $out/system.img: $(grep -v '^debugfs ' "$dir/writer.err" | sed -n 1,3p)"
}

hook_pack() {
    local seq ver changes fwargs note tc v
    case $1 in
        self)
            local f=$o/host/funeos-fwsig rc=0 tc k
            [[ $(cat "$o/seq") == 0 ]] || return 0
            [[ -x $f ]] || die "no $f, run BOARD=dx160 player/build.sh host"
            tc=$(trust_class "$o") || exit 1
            if [[ $tc == release ]]; then
                [[ ! -e $upt.sig ]] || die "$upt.sig beside a class release seq 0 ${upt##*/}"
                python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$f" ||
                    die "$f carries a test key, it is not built like the device binaries"
                "$f" "$upt" "$upt.sig" 0 > /dev/null || rc=$?
                ((rc == 1)) || die "$f gives ${upt##*/} with no .sig rc $rc, want 1 (unsigned), as a class release unit reads it"
                echo "fw-dx160: ${upt##*/} seq 0 class release, unsigned, read unsigned by the host funeos-fwsig of class release, as on the unit"
                return 0
            fi
            [[ $tc == testkey && ${FUNEOS_SIG_TESTKEY:-} == 1 ]] ||
                die "a seq 0 ${upt##*/} of class $tc: the dx160 builds class release, or class testkey with FUNEOS_SIG_TESTKEY=1"
            [[ -f $upt.sig ]] || die "no $upt.sig beside a class testkey seq 0 ${upt##*/}"
            python3 "$repo/build/sign/fwstate.py" test-key --seed funeos-fw-test-1 --out "$dir/fw-test.pem"
            k=$(python3 "$repo/build/sign/fwstate.py" pub --key "$dir/fw-test.pem" | cut -d' ' -f1)
            [[ $(od -An -tx1 -j8 -N8 "$upt.sig" | tr -d ' \n') == "$k" ]] || die "$upt.sig is not a statement of the test key $k"
            python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "$f" ||
                die "$f does not trust the test key, it is not built like the device binaries"
            "$f" "$upt" "$upt.sig" 0 > /dev/null || rc=$?
            ((rc == 0)) || die "$f refuses ${upt##*/} with rc $rc, the unit would refuse it too"
            echo "fw-dx160: ${upt##*/} accepted by the host funeos-fwsig built with the device flags"
            ;;
        upt)
            [[ -f $out/system.img && -f $out/md5.txt ]] || die "no $out/system.img or $out/md5.txt, run build/dx160/fw.sh pack"
            (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images, run build/dx160/fw.sh pack"
            upt_facts
            rm -f "$upt" "$upt.sig"
            python3 -I "$repo/build/dx160/upt.py" pack "$seq" "$(hook_kernel kv release)" "$changes" "$out/system.img" \
                "$dir/writer.rows" "$repo/build/dx160/logo.bmp.gz" "$table" "$repo/build/dx160/installer.txt" "$upt" \
                "${prev:--}" "${fwargs[@]}" || die "${upt##*/} not written"
            note=", unsigned until build/sign/fw-sign.sh signs a tagged release"
            if ((seq == 0)); then
                tc=$(trust_class "$o") || exit 1
                note=", unsigned"
                if [[ $tc != release ]]; then
                    [[ $tc == testkey && ${FUNEOS_SIG_TESTKEY:-} == 1 ]] ||
                        die "a seq 0 build of class $tc: the dx160 builds class release, or class testkey with FUNEOS_SIG_TESTKEY=1"
                    note=", test signed"
                    v=$ver
                    [[ ! ${v%%-*} =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ||
                        $("$repo/build/sign/fwseq.sh" "${v%%-*}") != 0 ]] || v=
                    python3 "$repo/build/sign/fwstate.py" test-key --seed funeos-fw-test-1 --out "$dir/fw-test.pem"
                    python3 "$repo/build/sign/fwstate.py" sign --key "$dir/fw-test.pem" --board "$b" --version "${v:-dev}" \
                        --seq 0 --image "$upt" --out "$upt.sig" > /dev/null
                fi
                hook_pack self
            fi
            sed -i '/^upt /d' "$out/build.txt"
            echo "upt ${upt##*/} sha256 $(sha256sum < "$upt" | cut -c1-64) md5 $(md5sum < "$upt" | cut -c1-32)" >> "$out/build.txt"
            echo "fw-dx160: $upt $(stat -c %s "$upt") bytes, seq $seq, version $ver$note"
            ;;
        verify)
            [[ -f $upt ]] || die "no $upt, run build/dx160/fw.sh upt"
            upt_facts
            grep -qxF "upt ${upt##*/} sha256 $(sha256sum < "$upt" | cut -c1-64) md5 $(md5sum < "$upt" | cut -c1-32)" "$out/build.txt" ||
                die "$out/build.txt has no upt line for these bytes of $upt"
            python3 -I "$repo/build/dx160/upt.py" table "$repo/build/dx160/installer.txt" || die "build/dx160/installer.txt does not check"
            python3 -I "$repo/build/dx160/upt.py" check "$seq" "$(hook_kernel kv release)" "$changes" "$out/system.img" \
                "$dir/writer.rows" "$repo/build/dx160/logo.bmp.gz" "$table" "$repo/build/dx160/installer.txt" "$upt" \
                "${prev:--}" "${fwargs[@]}" || die "${upt##*/} check failed"
            hook_pack self
            ;;
        summary)
            (cd "$out" && md5sum -c --quiet md5.txt && cp md5.txt verified.txt.tmp && mv -f verified.txt.tmp verified.txt) ||
                die "verified.txt not written"
            echo "fw-dx160: verified.txt, the images install.sh takes:"
            sed 's/^/fw-dx160:   /' "$out/verified.txt"
            ;;
        imglist)
            echo "$upt"
            ;;
    esac
}

hook_verify_extra() {
    local w o n=0 h nls g v p s m rel f
    if [[ ${FUNEOS_SIG_TESTKEY:-} == 1 ]]; then
        [[ $(cat "$t/rn/etc/funeos/board") == dx160 && $(cat "$t/rn/etc/funeos/trust") == testkey &&
            $(cat "$t/rn/etc/funeos/testkey") == 1 && $(cat "$t/rn/etc/funeos/seq") == 0 ]] ||
            die "FUNEOS_SIG_TESTKEY=1, and etc/funeos board, trust, testkey and seq are not dx160, testkey, 1 and 0"
    else
        [[ $(cat "$t/rn/etc/funeos/board") == dx160 && $(cat "$t/rn/etc/funeos/trust") == release &&
            $(cat "$t/rn/etc/funeos/testkey") == 0 ]] || die "etc/funeos board, trust and testkey are not dx160, release and 0"
    fi
    [[ ! -e $t/rn/usr/bin/funeos-wdt ]] || die "usr/bin/funeos-wdt in the image, nothing arms a watchdog on the dx160"
    [[ $(cat "$t/rn/etc/funeos/touchfb") =~ ^fb[0-9]+$ && $(wc -l < "$t/rn/etc/funeos/touchfb") == 1 &&
        $(cat "$t/rn/etc/funeos/touchfb") == "$("$repo/build/lib/trait.sh" "$b" kTouchBlankFb)" ]] ||
        die "etc/funeos/touchfb is not the one line kTouchBlankFb"
    [[ $(wc -l < "$t/rn/etc/funeos/datauuid") == 1 &&
        $(cat "$t/rn/etc/funeos/datauuid") == "$("$repo/build/lib/trait.sh" "$b" kDataUuid)" ]] ||
        die "etc/funeos/datauuid is not the one line kDataUuid"
    h=$("$repo/build/lib/trait.sh" "$b" kCardHost)
    [[ -n $h && $h != ff0f0000.dwmmc ]] || die "kCardHost '$h', want the card host, not empty or the eMMC's ff0f0000.dwmmc"
    read -r -a nls <<< "$(awk '$1 == "nls" {$1 = ""; print substr($0, 2)}' "$table")"
    for w in $(cat "$t/rn/etc/funeos/vfat.opts" "$t/rn/etc/funeos/card.opts" | tr , ' '); do
        case $w in
            codepage=*) o=cp${w#*=} ;;
            iocharset=*) o=$(echo "${w#*=}" | tr - _) ;;
            *) continue ;;
        esac
        [[ " ${nls[*]} " == *" $o "* ]] || die "$w needs NLS $o, the nls row of build/dx160/kernel.txt lists ${nls[*]}"
        n=$((n + 1))
    done
    [[ -L $t/rn/system/vendor && $(readlink "$t/rn/system/vendor") == /vendor ]] || die "system/vendor is not a link to /vendor"
    [[ $(stat -c %a "$t/rn/system") == 755 && $(stat -c %a "$t/rn/vendor") == 755 ]] ||
        die "system is $(stat -c %a "$t/rn/system") and vendor $(stat -c %a "$t/rn/vendor"), want both 755"
    g=$("$repo/build/lib/trait.sh" "$b" kGlId)
    [[ -n $g ]] && grep -qx "gl:x:$g:$g:gl:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "gl:x:$g:" "$t/rn/etc/group" ||
        die "etc/passwd and etc/group hold no gl at kGlId ${g:-unread}"
    grep -qF -- '-t ext4 -o ro,noload,nodev,nosuid "$r/dev/$v" "$r/vendor"' "$t/rn/etc/init.d/S10_dx160_early" ||
        die "etc/init.d/S10_dx160_early carries no read only vendor mount"
    o=$(awk -v grant='        if [ -c "$r/dev/$n" ] && chown root:gl "$r/dev/$n" && chmod 660 "$r/dev/$n"; then' '{
        for (l = $0; match(l, "dev/[A-Za-z0-9_.+-][A-Za-z0-9_./+-]*"); l = substr(l, RSTART + RLENGTH))
            if ((n = substr(l, RSTART, RLENGTH)) !~ "^dev/(dri/card1|pvr_sync|ion|null)$" && !seen[n]++)
                printf "%s ", n
        for (l = $0; match(l, "dev/[$][{]?[A-Za-z0-9_]+"); l = substr(l, RSTART + RLENGTH)) {
            n = substr(l, RSTART, RLENGTH)
            sub("[{]", "", n)
            if (n !~ "^dev/[$](p|v|1)$" && !(n == "dev/$n" && $0 == grant) && !seen[n]++)
                printf "%s ", n
        }
    }' "$t/rn/etc/init.d/S10_dx160_early") || die "etc/init.d/S10_dx160_early not read for its dev paths"
    grep -qx '    for n in dri/card1 pvr_sync ion; do' "$t/rn/etc/init.d/S10_dx160_early" && [[ -z $o ]] &&
        ! grep -qE 'card0|renderD|sw_sync|ashmem' "$t/rn/etc/init.d/S10_dx160_early" ||
        die "etc/init.d/S10_dx160_early gives gl other nodes than dri/card1, pvr_sync and ion${o:+, it names ${o% }}"
    grep -qxF '        if [ -c "$r/dev/$n" ] && chown root:gl "$r/dev/$n" && chmod 660 "$r/dev/$n"; then' \
        "$t/rn/etc/init.d/S10_dx160_early" &&
        [[ $(grep -cE '(^|[^[:alnum:]_])(chown|chmod|chgrp|mknod|install|setfacl|ln)([^[:alnum:]_]|$)|--mode=' \
            "$t/rn/etc/init.d/S10_dx160_early") == 1 ]] ||
        die "etc/init.d/S10_dx160_early grants other than root:gl 660"
    grep -qx -- '-rwxr-xr-x 0/0 ./usr/bin/funeos-gl' "$t/list" || die "usr/bin/funeos-gl is not 0:0 755"
    v=$("$repo/build/lib/trait.sh" "$b" kGlVersion)
    [[ -n $v ]] && grep -qF -- "$v" < <(strings -a "$t/rn/usr/bin/funeos-gl") ||
        die "usr/bin/funeos-gl does not carry kGlVersion ${v:-unread}"
    o=$("$repo/build/lib/trait.sh" "$b" kWebId)
    [[ -n $o ]] && grep -qx "web:x:$o:$o:web:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "web:x:$o:" "$t/rn/etc/group" &&
        grep -qx 'web:\*:0:0:99999:7:::' "$t/rn/etc/shadow" || die "no web ${o:-unread} user, group and locked shadow line"
    grep -qx -- '-rwxr-xr-x 0/0 ./usr/libexec/funeos-web/funeos-web' "$t/list" ||
        die "usr/libexec/funeos-web/funeos-web is not 0:0 755"
    echo "fw-dx160: board dx160, trust $(cat "$t/rn/etc/funeos/trust"), marker $(cat "$t/rn/etc/funeos/testkey")," \
        "no funeos-wdt, touchfb $(cat "$t/rn/etc/funeos/touchfb"), card host $h," \
        "datauuid $(cat "$t/rn/etc/funeos/datauuid"), gpufloor $(cat "$t/rn/etc/funeos/gpufloor")," \
        "$n codepage and iocharset words in the kernel's NLS tables, system/vendor a link to /vendor, system and vendor 755," \
        "gl at $g in etc/passwd and etc/group, S10 mounts vendor read only and gives gl dri/card1, pvr_sync and ion," \
        "root:gl 660 on its one grant line, usr/bin/funeos-gl 0:0 755 for driver $v," \
        "web at $o with a locked password, usr/libexec/funeos-web/funeos-web 0:0 755"
    while read -r p s m; do
        [[ $(sha256sum < "$t/rn/$p" | cut -c1-64) == "$m" ]] || die "$p in the image is not sha256 $m, its build/dx160/vendor.txt row"
    done < "$repo/build/dx160/vendor.txt"
    cmp -s "$repo/build/dx160/rootfs/lib/firmware/bcmdhd/config.txt" "$t/rn/lib/firmware/bcmdhd/config.txt" ||
        die "lib/firmware/bcmdhd/config.txt in the image is not build/dx160/rootfs/lib/firmware/bcmdhd/config.txt"
    [[ ! -e $t/rn/lib/firmware/bcmdhd/nvram_unknown.txt && ! -L $t/rn/lib/firmware/bcmdhd/nvram_unknown.txt ]] ||
        die "lib/firmware/bcmdhd/nvram_unknown.txt is in the image, the nvram_path no chip may load"
    rel=$(hook_kernel kv release)
    grep -qaF -- "vermagic=$rel " "$t/rn/lib/modules/$rel/bcmdhd.ko" ||
        die "lib/modules/$rel/bcmdhd.ko is missing or not built for the $rel kernel"
    echo "fw-dx160: $(wc -l < "$repo/build/dx160/vendor.txt") vendor files at their build/dx160/vendor.txt sha256," \
        "lib/firmware/bcmdhd/config.txt as in the repo and no nvram_unknown.txt, lib/modules/$rel/bcmdhd.ko with vermagic $rel"
    grep -qx -- '-rw-r--r-- 0/0 ./usr/libexec/funeos-writer/ramdisk.img' "$t/list" &&
        cmp -s "$t/rn/usr/libexec/funeos-writer/ramdisk.img" "$dir/writer.img" ||
        die "usr/libexec/funeos-writer/ramdisk.img in the image is not 0:0 644 or not the build's $dir/writer.img"
    for f in $(hook_kernel fws); do
        echo "$f $(stat -c %s "$t/fw/$f/recovery.img") $(sha256sum < "$t/fw/$f/recovery.img" | cut -c1-64)"
    done > "$t/writer.want"
    grep -qx -- '-rw-r--r-- 0/0 ./etc/funeos/writer' "$t/list" && cmp -s "$t/rn/etc/funeos/writer" "$t/writer.want" &&
        (($(stat -c %s "$t/rn/etc/funeos/writer") <= 4096)) ||
        die "etc/funeos/writer in the image is not 0:0 644, over 4096 bytes, or not one row per firmware of the writer" \
            "composed from its boot-FW.img"
    grep -qx -- '-rw-r--r-- 0/0 ./etc/funeos/logo' "$t/list" &&
        [[ $(cat "$t/rn/etc/funeos/logo") == "$(gzip -dc "$repo/build/dx160/logo.bmp.gz" | sha256sum | cut -c1-64)" ]] ||
        die "etc/funeos/logo in the image is not 0:0 644 or not the sha256 of the fune logo, the upt's logo entry"
    echo "fw-dx160: usr/libexec/funeos-writer/ramdisk.img the build's writer ramdisk, etc/funeos/writer its row for" \
        "firmware" $(hook_kernel fws)", etc/funeos/logo the sha256 of the fune logo, all 0:0 644"
}

cmd_data() {
    local d=$1 s
    [[ -d $d ]] || die "data: no dir $d"
    e2fs_host
    s=$d/data.stage
    rm -rf "$s"
    mkdir -p "$s"
    mkdir -m 700 "$s/funeos"
    echo dx160 > "$s/.funeos-data"
    chmod 644 "$s/.funeos-data"
    printf '%s\n' usbDebug=on setupDone=off > "$s/funeos/settings.ini"
    chmod 600 "$s/funeos/settings.ini"
    ext4_pack "$s" "$d/data.img" "$(conf data_size)" yes no
    rm -rf "$s"
    ext4_check "$d/data.img" data.img
    [[ $(stat -c %s "$d/data.img") == "$(conf data_size)" ]] || die "data.img is $(stat -c %s "$d/data.img") bytes, want $(conf data_size)"
    [[ " $("$e2h/dumpe2fs" -h "$d/data.img" 2> /dev/null | sed -n 's/^Filesystem features: *//p') " == *" has_journal "* ]] ||
        die "data.img has no journal"
    ext4_ls "$d/data.img" "$d/data.list"
    diff <(printf '%s\n' '-rw-r--r-- 0/0 ./.funeos-data' 'drwx------ 0/0 ./funeos' '-rw------- 0/0 ./funeos/settings.ini' \
        'drwx------ 0/0 ./lost+found' | LC_ALL=C sort) <(LC_ALL=C sort "$d/data.list") ||
        die "data.img entries differ from .funeos-data, funeos/, funeos/settings.ini and lost+found, all 0:0"
    [[ $("$e2h/debugfs" -R "cat /.funeos-data" "$d/data.img" 2> /dev/null) == dx160 &&
        $("$e2h/debugfs" -R "cat /funeos/settings.ini" "$d/data.img" 2> /dev/null) == $'usbDebug=on\nsetupDone=off' ]] ||
        die "data.img .funeos-data or funeos/settings.ini does not read dx160, usbDebug=on and setupDone=off"
    rm -f "$d/data.list"
    echo "fw-dx160: $d/data.img $(conf data_size) bytes with a journal, .funeos-data dx160, funeos/settings.ini usbDebug=on setupDone=off 600," \
        "md5 $(md5sum < "$d/data.img" | cut -c1-32)"
}

cmd_rows() {
    local f=$1 s d=$dir/rows n
    [[ $f =~ ^[0-9]+(\.[0-9]+)+$ ]] || die "rows: firmware $f, want a dotted number"
    s=$(realpath -e "$2" 2> /dev/null) && [[ -f $s ]] || die "rows: no $2"
    rm -rf "${d:?}"
    hook_kernel cut "$s" "$d/cut"
    hook_kernel patch "$d/cut/second" "$d/dtb"
    echo "fw $f boot $(md5sum < "$s" | cut -c1-32) $(stat -c %s "$s")"
    for n in kernel second; do
        echo "fw $f $n $(md5sum < "$d/cut/$n" | cut -c1-32) $(stat -c %s "$d/cut/$n")"
    done
    echo "fw $f dtb $(sha256sum < "$d/dtb/new.dtb" | cut -c1-64) $(stat -c %s "$d/dtb/new.dtb")"
    python3 -I "$repo/build/dx160/upt.py" head "$f" "$s" || die "rows: upt.py head refuses $s"
    rm -rf "${d:?}"
}
