fune_second() {
    local lz=$repo/build/dx160/logo.bmp.gz bm bs bz n at size m
    local -A lat lsz
    read -r bm bs bz <<< "$(awk '$1 == "logo" {print $2, $3, $4}' "$table")"
    [[ -n $bz ]] || die "no logo row in build/dx160/kernel.txt"
    m=$(md5sum < "$lz" | cut -c1-32)
    [[ $m == "$bz" ]] || die "build/dx160/logo.bmp.gz is md5 $m, the logo row of build/dx160/kernel.txt has $bz"
    python3 "$repo/build/dx160/rsce.py" repack "$dir/cut/second" "$dir/second.repack" ||
        { rm -f "$dir/second.repack"; die "rsce.py repack of the stock second failed"; }
    m=$(md5sum < "$dir/second.repack" | cut -c1-32)
    rm -f "$dir/second.repack"
    [[ $m == "$(hook_kernel kv second)" ]] ||
        die "rsce.py repack of the stock second is md5 $m, the second row has $(hook_kernel kv second): its layout is not the one rsce.py writes"
    python3 "$repo/build/dx160/rsce.py" list "$dir/cut/second" > "$dir/second.list" ||
        { rm -f "$dir/second.list"; die "rsce.py list of the stock second failed"; }
    while read -r n at size m; do
        lat[$n]=$at
        lsz[$n]=$size
    done < "$dir/second.list"
    rm -f "$dir/second.list"
    [[ ${lsz[logo.bmp]:-} == "$bs" && ${lsz[logo_kernel.bmp]:-} == "$bs" ]] ||
        die "the stock second's logo.bmp and logo_kernel.bmp are ${lsz[logo.bmp]:-none} and ${lsz[logo_kernel.bmp]:-none} bytes, the logo row has $bs"
    python3 - "$lz" "$dir/logo.bmp" "$bm" "$bs" "$dir/cut/second" "${lat[logo.bmp]}" "${lat[logo_kernel.bmp]}" <<'EOF' || die "the logo asset check failed"
import gzip, hashlib, sys
lz, out, md5, size, sec = sys.argv[1:6]
d = gzip.decompress(open(lz, "rb").read())
assert len(d) == int(size) and hashlib.md5(d).hexdigest() == md5, \
    f"build/dx160/logo.bmp.gz gunzips to {len(d)} bytes md5 {hashlib.md5(d).hexdigest()}, the logo row has {size} bytes md5 {md5}"
s = open(sec, "rb").read()
for name, at in (("logo.bmp", sys.argv[6]), ("logo_kernel.bmp", sys.argv[7])):
    o = int(at) * 512
    assert d[:54] == s[o:o + 54], f"the logo's 54 byte header differs from the stock {name}'s"
row = 1080 * 3
assert not any(d[54:54 + 420 * row]) and not any(d[54 + 1500 * row:]), "the logo has lit pixels outside rows 420 to 1499"
open(out, "wb").write(d)
print(f"fw-dx160: logo {md5}, {size} bytes, header as both stock logos', rows outside 420 to 1499 black")
EOF
    python3 "$repo/build/dx160/rsce.py" swap "$dir/dtb/second" "$dir/second" logo.bmp "$dir/logo.bmp" logo_kernel.bmp "$dir/logo.bmp" ||
        die "rsce.py swap of the logos failed"
    python3 - "$dir/dtb/second" "$dir/second" "$dir/logo.bmp" "${lat[logo.bmp]}" "${lat[logo_kernel.bmp]}" <<'EOF' || die "the fune second check failed"
import sys
s, f, a = (open(p, "rb").read() for p in sys.argv[1:4])
assert len(f) == len(s), f"the fune second is {len(f)} bytes, the second with the patched rk-kernel.dtb {len(s)}"
x = bytearray(f)
for at in sys.argv[4:6]:
    o = int(at) * 512
    e = o + -(-len(a) // 512) * 512
    assert f[o:o + len(a)] == a, f"the logo at block {at} differs from the asset"
    assert not any(f[o + len(a):e]), f"the padding after the logo at block {at} is not zero"
    x[o:o + len(a)] = s[o:o + len(a)]
assert x == s, "the fune second differs from the second with the patched rk-kernel.dtb outside the two logos"
print(f"fw-dx160: fune second {len(f)} bytes, the second with the patched rk-kernel.dtb but both logos the asset")
EOF
    return 0
}

hook_kernel() {
    local op=$1
    shift
    case $op in
        kv)
            awk -v k="$1" '$1 == k {print $2}' "$table"
            ;;
        inputs)
            avb=$("$repo/build/a105/avb/tools.sh")
            if package bt; then
                bpp=$(FUNEOS_PKG_ARCH=$arch "$repo/build/pkg/brcm_patchram_plus.sh") ||
                    die "build/pkg/brcm_patchram_plus.sh $arch failed"
            fi
            ;;
        check)
            local n want size have
            [[ -f $parts/boot.img ]] || die "no $parts/boot.img, run build/dx160/install.sh parts or set FUNEOS_DX160_PARTS"
            have=$(md5sum < "$parts/boot.img" | cut -c1-32)
            want=$(hook_kernel kv boot)
            [[ $have == "$want" ]] || die "$parts/boot.img md5 $have, build/dx160/kernel.txt has $want"
            mkdir -p "$dir/cut"
            python3 - "$parts/boot.img" "$dir/cut" <<'EOF' || die "no kernel and second cut from $parts/boot.img"
import struct, sys
d = open(sys.argv[1], "rb").read()
ks, rs, ss, page = (struct.unpack_from("<I", d, o)[0] for o in (8, 16, 24, 36))
assert d[:8] == b"ANDROID!" and page == 2048, "no Android boot image with 2048 byte pages"
at = page + -(-ks // page) * page + -(-rs // page) * page
open(sys.argv[2] + "/kernel", "wb").write(d[page:page + ks])
open(sys.argv[2] + "/second", "wb").write(d[at:at + ss])
EOF
            for n in kernel second; do
                read -r want size <<< "$(awk -v k="$n" '$1 == k {print $2, $3}' "$table")"
                have=$(md5sum < "$dir/cut/$n" | cut -c1-32)
                [[ $have == "$want" && $(stat -c %s "$dir/cut/$n") == "$size" ]] ||
                    die "the $n cut of $parts/boot.img is md5 $have, $(stat -c %s "$dir/cut/$n") bytes; build/dx160/kernel.txt has $want, $size bytes"
            done
            ;;
        entry)
            mkdir -p "$1"
            python3 - "$dir/cut/second" "$1" <<'EOF' || die "no rk-kernel.dtb pulled from the cut second"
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
        second)
            local d=$1 e at end want size have
            command -v dtc > /dev/null || die "no dtc on this host, the rk-kernel.dtb patch of the second needs it"
            hook_kernel entry "$d"
            dtc -q -I dtb -O dts -o "$d/stock.dts" "$d/stock.dtb" || die "dtc did not read the cut rk-kernel.dtb"
            python3 - "$d/stock.dts" "$d/new.dts" <<'EOF' || die "the bt-wake-host-pull edits do not apply to the cut rk-kernel.dtb"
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
            dtc -q -I dts -O dtb -o "$d/new.dtb" "$d/new.dts" || die "dtc did not compile the patched rk-kernel.dtb"
            read -r want size <<< "$(awk '$1 == "dtb" {print $2, $3}' "$table")"
            have=$(sha256sum < "$d/new.dtb" | cut -c1-64)
            [[ $have == "$want" && $(stat -c %s "$d/new.dtb") == "$size" ]] ||
                die "the patched rk-kernel.dtb is sha256 $have, $(stat -c %s "$d/new.dtb") bytes; build/dx160/kernel.txt has $want, $size bytes"
            read -r e at end < "$d/entry"
            python3 - "$dir/cut/second" "$d/new.dtb" "$d/second" "$e" "$at" "$end" <<'EOF' || die "no second written with the patched rk-kernel.dtb"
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
        files)
            local f n v p s m
            f=$("$repo/build/lib/trait.sh" "$b" kTouchBlankFb) || die "no kTouchBlankFb in the $b board facts"
            [[ $f =~ ^fb[0-9]+$ ]] || die "kTouchBlankFb '$f', want one fb name"
            echo "$f" | text 644 etc/funeos/touchfb
            n=$("$repo/build/lib/trait.sh" "$b" kGpuFloorNode) || die "no kGpuFloorNode in the $b board facts"
            v=$("$repo/build/lib/trait.sh" "$b" kGpuFloorRestHz) || die "no kGpuFloorRestHz in the $b board facts"
            [[ $n =~ ^/sys/class/devfreq/[A-Za-z0-9_-][A-Za-z0-9._-]*$ && $v =~ ^[1-9][0-9]*$ ]] ||
                die "kGpuFloorNode '$n' and kGpuFloorRestHz '$v', want a devfreq node and its release frequency"
            echo "$n $v" | text 644 etc/funeos/gpufloor
            while read -r p s m; do
                [[ -f $vendor/$s ]] || die "no $vendor/$s, set FUNEOS_DX160_VENDOR to the OTA's vendor tree"
                v=$(sha256sum < "$vendor/$s" | cut -c1-64)
                [[ $v == "$m" ]] || die "$vendor/$s sha256 $v, build/dx160/vendor.txt has $m"
                add 644 "$vendor/$s" "$p" vendor
            done < "$repo/build/dx160/vendor.txt"
            if package bt; then
                add 755 "$bpp/brcm_patchram_plus" usr/bin/brcm_patchram_plus pkg
                add 644 "$bpp/licenses/brcm_patchram_plus.txt" usr/share/doc/funeos/licenses/brcm_patchram_plus.txt license
            fi
            ;;
        ramdisk_rows)
            local f
            add 755 "$repo/build/dx160/early/init" init dx160
            add 755 "$o/$arch/funeos-early" usr/bin/funeos-early player
            add 644 "$repo/build/stage/rootfs/usr/libexec/funeos-stage.sh" usr/libexec/funeos-stage.sh stage
            add 644 "$repo/build/dx160/rootfs/etc/funeos/board" etc/funeos/board dx160
            compgen -G "$o/licenses/*.txt" > /dev/null || die "no license texts in $o/licenses"
            for f in "$o/licenses"/*.txt; do
                add 644 "$f" "usr/share/doc/funeos/licenses/${f##*/}" license
            done
            ;;
        pack)
            local rd=$dir/ramdisk.img ko ro so to osv osp n mk
            rm -f "$out/boot.img" "$out/verified.txt"
            hook_kernel check
            hook_kernel second "$dir/dtb"
            fune_second
            stage_inputs
            [[ -f $out/system.img ]] || die "no $out/system.img, run build/dx160/fw.sh rootfs"
            stage_ramdisk "$dir/ramdisk.files" "$dir/rd"
            python3 "$repo/build/lib/cpio.py" write "$dir/ramdisk.files" "$dir/rd" "$epoch" "$rd" || die "ramdisk.img: cpio.py write failed"
            truncate -s %4 "$rd"
            read -r ko ro so to <<< "$(conf boot_offsets)"
            read -r osv osp <<< "$(conf boot_os)"
            python3 "$avb/mkbootimg.py" --header_version 0 --kernel "$dir/cut/kernel" --ramdisk "$rd" --second "$dir/second" \
                --base "$(conf boot_base)" --kernel_offset "$ko" --ramdisk_offset "$ro" --second_offset "$so" --tags_offset "$to" \
                --pagesize "$(conf boot_page)" --os_version "$osv" --os_patch_level "$osp" --cmdline "$(conf cmdline_stock)" \
                -o "$out/boot.img"
            python3 "$repo/build/dx160/rkid.py" fix "$out/boot.img" > /dev/null || die "rkid.py fix of boot.img failed"
            python3 "$repo/build/dx160/rkid.py" check "$out/boot.img" > /dev/null || die "rkid.py check refuses boot.img"
            n=$(stat -c %s "$out/boot.img")
            (( n <= boot_max )) || die "boot.img $n bytes, the boot partition holds $boot_max"
            mk=$(md5sum < "$avb/mkbootimg.py" | cut -c1-32)
            {
                echo "kernel $(hook_kernel kv kernel) second $(hook_kernel kv second) from $parts/boot.img $(hook_kernel kv boot)"
                echo "rk-kernel.dtb $(md5sum < "$dir/dtb/stock.dtb" | cut -c1-32) as cut, $(md5sum < "$dir/dtb/new.dtb" | cut -c1-32) with bt-wake-host-pull," \
                    "second $(md5sum < "$dir/dtb/second" | cut -c1-32)"
                echo "fune second $(md5sum < "$dir/second" | cut -c1-32), logo.bmp and logo_kernel.bmp the logo"
                echo "logo $(awk '$1 == "logo" {print $2, $3 " bytes, build/dx160/logo.bmp.gz", $4}' "$table")"
                echo "release $(hook_kernel name)"
                echo "cmdline $(conf cmdline_stock)"
                echo "ramdisk $(stat -c %s "$rd") bytes, $(wc -l < "$dir/ramdisk.files") entries"
                echo "mkbootimg.py md5 $mk, the kit 1 copy eb8e4d08d9f9b9237346b856c95afd7f: $([[ $mk == eb8e4d08d9f9b9237346b856c95afd7f ]] && echo equal || echo differs)"
            } > "$out/build.txt"
            (cd "$out" && md5sum boot.img system.img > md5.txt)
            echo "fw-dx160: packed $out, boot.img $n of $boot_max bytes:"
            sed 's/^/fw-dx160:   /' "$out/md5.txt" "$out/build.txt"
            ;;
        verify)
            local f want size have bm bs
            [[ -f $out/boot.img && -f $out/md5.txt ]] || die "no $out/boot.img, run build/dx160/fw.sh all"
            (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images"
            want=$(awk '$1 == "fune" && $2 == "second" {sub(",", "", $3); print $3}' "$out/build.txt" 2> /dev/null)
            have=$(md5sum < "$dir/second" | cut -c1-32)
            [[ $want =~ ^[0-9a-f]{32}$ && $have == "$want" ]] ||
                die "$dir/second is md5 $have, build.txt's fune second line has ${want:-none}: run build/dx160/fw.sh pack"
            rm -rf "$t"
            mkdir -p "$t"
            hook_kernel entry "$t"
            python3 "$repo/build/dx160/rsce.py" list "$dir/cut/second" > "$t/second.list" || die "rsce.py list of the stock second failed"
            read -r want size <<< "$(awk '$1 == "dtb" {print $2, $3}' "$table")"
            read -r bm bs <<< "$(awk '$1 == "logo" {print $2, $3}' "$table")"
            python3 - "$out/boot.img" "$parts/boot.img" "$dir/cut/kernel" "$dir/cut/second" "$dir/ramdisk.img" "$boot_max" \
                "$t/entry" "$want" "$size" "$dir/second" "$t/second.list" "$repo/build/dx160/logo.bmp.gz" "$bm" "$bs" <<'EOF' || die "boot.img check failed"
import gzip, hashlib, struct, sys
img, stock, kern, sec, rd, cap, ent, dsha, dsize, fune, lst, lz, lmd5, lsize = sys.argv[1:15]
b = open(img, "rb").read()
a = open(stock, "rb").read(2048)
k, s, r, f = (open(p, "rb").read() for p in (kern, sec, rd, fune))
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
assert c == f, "second bytes differ from the fune second"
lg = gzip.decompress(open(lz, "rb").read())
assert len(lg) == int(lsize) and hashlib.md5(lg).hexdigest() == lmd5, \
    "build/dx160/logo.bmp.gz does not gunzip to the logo row's BMP"
x = bytearray(c)
seen = set()
for name, blk, sz, _ in (l.split() for l in open(lst)):
    if name in ("logo.bmp", "logo_kernel.bmp"):
        o = int(blk) * 512
        assert int(sz) == len(lg) and c[o:o + len(lg)] == lg, f"the second's {name} is not the logo row's BMP"
        x[o:o + int(sz)] = s[o:o + int(sz)]
        seen.add(name)
assert seen == {"logo.bmp", "logo_kernel.bmp"}, f"the cut second lists {sorted(seen)} of logo.bmp and logo_kernel.bmp"
c = bytes(x)
assert ss == len(s) and struct.unpack_from("<I", c, e + 264)[0] == n and hashlib.sha256(c[ds:ds + n]).hexdigest() == dsha, \
    "the second's rk-kernel.dtb is not the patched dtb of build/dx160/kernel.txt"
assert c[:e + 264] == s[:e + 264] and c[e + 268:ds] == s[e + 268:ds] and c[ds + n:end] == bytes(end - ds - n) and c[end:] == s[end:], \
    "second bytes beyond logo.bmp, logo_kernel.bmp, rk-kernel.dtb, its zero fill and its size differ from the cut"
assert len(b) == at + -(-ss // page) * page and len(b) <= int(cap), f"{len(b)} bytes"
print(f"fw-dx160: boot.img v0, header as the stock boot cut but ramdisk_size and id, kernel {ks} bytes equal to the cut,"
      f" second {ss} bytes the fune second: equal to the cut but logo.bmp and logo_kernel.bmp, both the logo row's BMP,"
      f" and rk-kernel.dtb, the patched dtb of sha256 {dsha[:16]} and {n} bytes, and its size, ramdisk {rs} bytes,"
      f" {len(b)} of {cap} bytes")
EOF
            python3 "$repo/build/dx160/rkid.py" check "$out/boot.img" > /dev/null || die "rkid.py check refuses boot.img"
            python3 "$repo/build/lib/cpio.py" check "$dir/ramdisk.files" "$out/boot.img" "$epoch" || die "boot.img ramdisk check failed"
            ! grep -qE '^\./(usr/bin/adbd|etc/init\.d/S05adb|usr/bin/funeos) ' "$dir/ramdisk.files" ||
                die "the ramdisk holds adbd, S05adb or the player"
            for f in init usr/bin/funeos-early usr/libexec/funeos-stage.sh etc/funeos/board; do
                grep -q "^\./$f f " "$dir/ramdisk.files" || die "no /$f in the ramdisk"
            done
            echo "fw-dx160: rkid.py check ok, ramdisk /init the early stage with funeos-early, funeos-stage.sh and the board file, no adbd"
            ;;
        name)
            echo "$(hook_kernel kv release) $(hook_kernel kv version)"
            ;;
        imglist)
            echo "$out/boot.img $out/md5.txt $out/build.txt $out/verified.txt"
            ;;
        dirs) ;;
        *)
            die "hook_kernel: no step $op"
            ;;
    esac
}

hook_pack() {
    case $1 in
        summary)
            (cd "$out" && md5sum -c --quiet md5.txt && cp md5.txt verified.txt.tmp && mv -f verified.txt.tmp verified.txt) ||
                die "verified.txt not written"
            echo "fw-dx160: verified.txt, the images install.sh takes:"
            sed 's/^/fw-dx160:   /' "$out/verified.txt"
            ;;
    esac
}

hook_verify_extra() {
    local w o n=0 h nls g v gf p s m rel
    [[ $(cat "$t/rn/etc/funeos/board") == dx160 && $(cat "$t/rn/etc/funeos/trust") == release &&
        $(cat "$t/rn/etc/funeos/testkey") == 0 ]] || die "etc/funeos board, trust and testkey are not dx160, release and 0"
    [[ ! -e $t/rn/usr/bin/funeos-wdt ]] || die "usr/bin/funeos-wdt in the image, nothing arms a watchdog on the dx160"
    [[ $(cat "$t/rn/etc/funeos/touchfb") =~ ^fb[0-9]+$ && $(wc -l < "$t/rn/etc/funeos/touchfb") == 1 &&
        $(cat "$t/rn/etc/funeos/touchfb") == "$("$repo/build/lib/trait.sh" "$b" kTouchBlankFb)" ]] ||
        die "etc/funeos/touchfb is not the one line kTouchBlankFb"
    h=$("$repo/build/lib/trait.sh" "$b" kCardHost)
    [[ -n $h && $h != ff0f0000.dwmmc ]] || die "kCardHost '$h', want the card host, not empty or the eMMC's ff0f0000.dwmmc"
    gf="$("$repo/build/lib/trait.sh" "$b" kGpuFloorNode) $("$repo/build/lib/trait.sh" "$b" kGpuFloorRestHz)"
    [[ $(cat "$t/rn/etc/funeos/gpufloor") == "$gf" && $(wc -l < "$t/rn/etc/funeos/gpufloor") == 1 ]] ||
        die "etc/funeos/gpufloor is not the one line of kGpuFloorNode and kGpuFloorRestHz"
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
    echo "fw-dx160: board dx160, trust release, marker 0, no funeos-wdt, touchfb $(cat "$t/rn/etc/funeos/touchfb"), card host $h," \
        "gpufloor $gf," \
        "$n codepage and iocharset words in the kernel's NLS tables, system/vendor a link to /vendor, system and vendor 755," \
        "gl at $g in etc/passwd and etc/group, S10 mounts vendor read only and gives gl dri/card1, pvr_sync and ion," \
        "root:gl 660 on its one grant line, usr/bin/funeos-gl 0:0 755 for driver $v"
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
    echo usbDebug=on > "$s/funeos/settings.ini"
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
        $("$e2h/debugfs" -R "cat /funeos/settings.ini" "$d/data.img" 2> /dev/null) == usbDebug=on ]] ||
        die "data.img .funeos-data or funeos/settings.ini does not read dx160 and usbDebug=on"
    rm -f "$d/data.list"
    echo "fw-dx160: $d/data.img $(conf data_size) bytes with a journal, .funeos-data dx160, funeos/settings.ini usbDebug=on 600," \
        "md5 $(md5sum < "$d/data.img" | cut -c1-32)"
}
