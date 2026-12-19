r4_release_check() {
    [[ ${FUNEOS_SIG_TESTKEY:-} == 1 || $devroot == 1 ]] ||
        die "a release r4 image needs the recovery menu for a /data miss, so the r4 builds only with" \
            "FUNEOS_R4_DEVROOT=1 (a dev unit) or FUNEOS_SIG_TESTKEY=1"
}

hook_kernel() {
    local op=$1
    shift
    case $op in
        kv)
            awk -v k="$1" '$1 == k {print $2}' "$table"
            ;;
        fv)
            awk -v f="$fw" -v k="$1" '$1 == "fw" && $2 == f && $3 == k {print $4, $5}' "$table"
            ;;
        stock)
            local v r
            r=$(realpath -e "$stock/boot_a.img") || die "no $stock/boot_a.img, the stock boot of firmware $fw"
            [[ -f $stock/boot_a.img.sha256 ]] || die "no $stock/boot_a.img.sha256, the sum of $stock/boot_a.img"
            (cd "$stock" && sha256sum -c --quiet --strict boot_a.img.sha256) > /dev/null ||
                die "$stock/boot_a.img ($r) is not its boot_a.img.sha256"
            for v in "$stock/system" "$stock/vendor"; do
                r=$(realpath -e "$v") || die "no $v, a stock tree of firmware $fw"
                [[ -f $v.list && -f $v.list.sha256 ]] || die "no $v.list or $v.list.sha256, the sums of $v"
                (cd "${v%/*}" && sha256sum -c --quiet --strict "${v##*/}.list.sha256") > /dev/null ||
                    die "$v.list is not the one $v.list.sha256 sums"
                cmp -s "$v.list" <(cd "$r" && find . -type f -printf "%y %m %s %P\n" -o -printf "%y %m - %P\n" |
                    LC_ALL=C sort -k4) ||
                    die "$r is not the tree $v.list lists"
            done
            echo "fw-r4: the stock boot and the system and vendor trees of $stock match their sums"
            ;;
        check)
            local s n want size have rel
            [[ $(awk '$1 == "fw" {print $2}' "$table" | sort -u | wc -l) == 1 && $fw =~ ^hiby[0-9]{8}$ &&
                $(awk -v f="$fw" '$1 == "fw" && $2 == f {print $3}' "$table" | sort | tr '\n' ' ') == "boot dtb kernel " ]] ||
                die "build/r4/kernel.txt names no firmware or more than one, or not one hibyNNNNNNNN with a boot, kernel and dtb row"
            s=$stock/boot_a.img
            [[ -f $s ]] || die "no $s, the stock boot of firmware $fw: set FUNEOS_R4_STOCK"
            read -r want size <<< "$(hook_kernel fv boot)"
            have=$(md5sum < "$s" | cut -c1-32)
            [[ $have == "$want" && $(stat -L -c %s "$s") == "$size" ]] ||
                die "$s is md5 $have, $(stat -L -c %s "$s") bytes; build/r4/kernel.txt has firmware $fw boot $want, $size bytes"
            hook_kernel cut "$s" "$dir/fw/$fw"
            for n in kernel dtb; do
                read -r want size <<< "$(hook_kernel fv "$n")"
                have=$(md5sum < "$dir/fw/$fw/$n" | cut -c1-32)
                [[ $have == "$want" && $(stat -c %s "$dir/fw/$fw/$n") == "$size" ]] ||
                    die "the $n cut of $s is md5 $have, $(stat -c %s "$dir/fw/$fw/$n") bytes; build/r4/kernel.txt has" \
                        "firmware $fw $n $want, $size bytes"
            done
            [[ $(cat "$dir/fw/$fw/cmdline") == "$(conf cmdline_stock)" ]] ||
                die "the cmdline of $s is not the recipe's cmdline_stock"
            rel=$(hook_kernel kv release)
            grep -qaF -- "Linux version $rel " "$dir/fw/$fw/kernel" || die "the $fw kernel is not release $rel"
            grep -qx "CONFIG_RD_${rdcomp^^}=y" "$kconfig" ||
                die "the $fw kernel config has no CONFIG_RD_${rdcomp^^}=y, the kernel cannot unpack a $rdcomp ramdisk"
            ! grep -qx 'CONFIG_DEVTMPFS=y' "$kconfig" ||
                die "the $fw kernel config has CONFIG_DEVTMPFS=y, the root's own dev nodes and mdev.conf are for a kernel with none"
            ;;
        cut)
            mkdir -p "$2"
            python3 - "$1" "$2" <<'EOF' || die "no kernel, dtb, cmdline and config cut from $1"
import gzip, struct, sys
d = open(sys.argv[1], "rb").read()
o = sys.argv[2]
ks, rs, ss, page, ver = (struct.unpack_from("<I", d, x)[0] for x in (8, 16, 24, 36, 40))
rds, hs, ds = (struct.unpack_from("<I", d, x)[0] for x in (1632, 1644, 1648))
assert d[:8] == b"ANDROID!" and page == 4096 and ver == 2 and hs == 1660, "no Android boot image v2 with 4096 byte pages"
assert ss == 0 and rds == 0, "a second or a recovery dtbo in the stock boot"
at = page + -(-ks // page) * page + -(-rs // page) * page
k = d[page:page + ks]
i = k.find(b"IKCFG_ST")
e = k.find(b"IKCFG_ED", i + 8)
assert i >= 0 and e > i, "no IKCFG_ST and IKCFG_ED config in the kernel"
open(o + "/kernel", "wb").write(k)
open(o + "/dtb", "wb").write(d[at:at + ds])
open(o + "/cmdline", "wb").write(d[64:576].split(b"\0")[0] + d[608:1632].split(b"\0")[0])
open(o + "/config", "wb").write(gzip.decompress(k[i + 8:e]))
EOF
            ;;
        files)
            local f p s m n
            f=$("$repo/build/lib/trait.sh" "$b" kDataUuid) || die "no kDataUuid in the $b board facts"
            [[ $f =~ ^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$ ]] ||
                die "kDataUuid '$f', want one lowercase random UUID"
            echo "$f" | text 644 etc/funeos/datauuid
            [[ $devroot == 0 ]] || echo funeos-devroot-image | text 644 etc/funeos/devroot
            while read -r p s m; do
                if [[ $s == link ]]; then
                    link "$p" "$m"
                    continue
                fi
                [[ ${s%%:*} == system || ${s%%:*} == vendor ]] ||
                    die "build/r4/stockfiles.txt row $p has source $s, want system:PATH or vendor:PATH"
                f=$stock/${s%%:*}/${s#*:}
                [[ -f $f && ! -L $f ]] || die "no $f, the source of $p in build/r4/stockfiles.txt"
                [[ $(sha256sum < "$f" | cut -c1-64) == "$m" ]] || die "$f is not sha256 $m, its build/r4/stockfiles.txt row"
                add "$([[ -x $f ]] && echo 755 || echo 644)" "$f" "$p" stock
            done < "$stockfiles"
            for f in console:600:5:1 null:666:1:3 zero:666:1:5 random:666:1:8 urandom:666:1:9 kmsg:600:1:11 tty:666:5:0 \
                ptmx:666:5:2; do
                IFS=: read -r p m s n <<< "$f"
                echo "./dev/$p c $m node $s:$n" >> "$manifest"
            done
            ;;
        pack)
            local rd=$dir/ramdisk.img n avb
            r4_release_check
            [[ ($devroot == 1 && -f $dir/stage/etc/funeos/devroot) ||
                ($devroot == 0 && ! -e $dir/stage/etc/funeos/devroot && ! -L $dir/stage/etc/funeos/devroot) ]] ||
                die "$dir/stage is not a FUNEOS_R4_DEVROOT=$devroot stage (etc/funeos/devroot is in a dev root stage only)," \
                    "run build/r4/fw.sh rootfs with the same FUNEOS_R4_DEVROOT"
            rm -f "$out/boot.img" "$out/verified.txt"
            hook_kernel check
            stage_inputs
            [[ -f $dir/$b.files && -d $dir/stage ]] || die "no $dir/stage, run build/r4/fw.sh rootfs"
            python3 "$repo/build/lib/cpio.py" write "$dir/$b.files" "$dir/stage" "$epoch" "$rd" "$rdcomp" ||
                die "ramdisk.img: cpio.py write failed"
            n=$(stat -c %s "$rd")
            ((n <= rdmax)) || die "ramdisk.img $n bytes, the boot holds $rdmax for a ramdisk"
            avb=$("$repo/build/a105/avb/tools.sh") || die "build/a105/avb/tools.sh failed"
            mkdir -p "$out"
            python3 "$avb/mkbootimg.py" --header_version 2 --os_version 11.0.0 --os_patch_level 2021-09 \
                --kernel "$dir/fw/$fw/kernel" --ramdisk "$rd" --dtb "$dir/fw/$fw/dtb" --pagesize 4096 --base 0 \
                --kernel_offset 0x8000 --ramdisk_offset 0x01000000 --second_offset 0 --tags_offset 0x100 \
                --dtb_offset 0x01f00000 --cmdline "$cmdline" -o "$dir/boot.new" || die "mkbootimg.py did not write boot.img"
            n=$(stat -c %s "$dir/boot.new")
            ((n <= boot_max)) || die "boot.img $n bytes, the boot partition holds $boot_max"
            if [[ $devroot == 1 ]]; then
                ((n % 4096 == 0 && n < boot_max)) || die "boot.img $n bytes, no page after the dtb for the dev root mark"
                echo funeos-devroot-image >> "$dir/boot.new"
            fi
            truncate -s "$boot_max" "$dir/boot.new"
            mv "$dir/boot.new" "$out/boot.img"
            {
                echo "firmware $fw: kernel $(hook_kernel fv kernel | cut -d' ' -f1) dtb $(hook_kernel fv dtb | cut -d' ' -f1)" \
                    "from $stock/boot_a.img $(hook_kernel fv boot | cut -d' ' -f1)"
                echo "boot.img $n bytes zero padded to $boot_max, the stock header but ramdisk_size, cmdline and id"
                [[ $devroot == 0 ]] || echo "dev root: etc/funeos/devroot, and the plain mark at byte $n, the page after the dtb"
                echo "release $(hook_kernel name)"
                echo "ramdisk $rdcomp $(stat -c %s "$rd") of $rdmax bytes, $(wc -l < "$dir/$b.files") entries"
                echo "cmdline $cmdline"
            } > "$out/build.txt"
            (cd "$out" && md5sum boot.img > md5.txt)
            echo "fw-r4: packed $out:"
            sed 's/^/fw-r4:   /' "$out/md5.txt" "$out/build.txt"
            ;;
        verify)
            [[ -f $out/boot.img && -f $out/md5.txt ]] || die "no $out/boot.img, run build/r4/fw.sh all"
            (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match boot.img"
            rm -rf "${t:?}"
            mkdir -p "$t"
            python3 - "$out/boot.img" "$stock/boot_a.img" "$dir/fw/$fw/kernel" "$dir/fw/$fw/dtb" "$dir/ramdisk.img" \
                "$boot_max" "$rdmax" "$rdcomp" "$cmdline" "$devroot" <<'EOF' || die "boot.img check failed"
import hashlib, struct, sys
img, stock, kern, dtb, rd, cap, rcap, comp, cmdline, dev = sys.argv[1:11]
b = open(img, "rb").read()
a = open(stock, "rb").read(4096)
k, t, r = (open(p, "rb").read() for p in (kern, dtb, rd))
ks, rs, ss, page, ver = (struct.unpack_from("<I", b, o)[0] for o in (8, 16, 24, 36, 40))
rds, hs, ds = (struct.unpack_from("<I", b, o)[0] for o in (1632, 1644, 1648))
assert b[:8] == b"ANDROID!" and page == 4096 and ver == 2 and hs == 1660, "magic, page size, header version or size"
assert b[:16] == a[:16] and b[20:64] == a[20:64] and b[1632:4096] == a[1632:4096], \
    "header differs from the stock boot beyond ramdisk_size, cmdline and id"
cmd = b[64:576].split(b"\0")[0] + b[608:1632].split(b"\0")[0]
assert cmd.decode() == cmdline, f"cmdline {cmd!r}"
assert ks == len(k) and b[page:page + ks] == k, "kernel bytes differ from the cut"
at = page + -(-ks // page) * page
assert rs == len(r) and b[at:at + rs] == r and rs <= int(rcap), f"ramdisk {rs} bytes, not ramdisk.img or above {rcap}"
assert r[:1] == (b"\x5d" if comp == "lzma" else b"\x1f"), f"ramdisk is not {comp}"
at += -(-rs // page) * page
assert ss == 0 and rds == 0 and ds == len(t) and b[at:at + ds] == t, "dtb bytes differ from the cut"
end = at + -(-ds // page) * page
mark = b"funeos-devroot-image\n" if dev == "1" else b""
assert len(b) == int(cap) and b[end:end + len(mark)] == mark and not b[end + len(mark):].strip(b"\0"), \
    f"{len(b)} bytes or bytes after the dtb, want {cap}{' with the dev root mark at the page after the dtb,' if mark else ''} zero padded"
h = hashlib.sha1()
for x in (k, r, b"", b"", t):
    h.update(x)
    h.update(struct.pack("<I", len(x)))
assert b[576:608] == h.digest() + bytes(12), "id is not the sha1 of the v2 sections"
print(f"fw-r4: boot.img v2, header as the stock boot but ramdisk_size, cmdline and id, kernel {ks} and dtb {ds} bytes"
      f" equal to their cuts, ramdisk {comp} {rs} of {rcap} bytes, id the sha1 of the sections, {len(b)} bytes"
      f"{' with the dev root mark at the page after the dtb,' if mark else ''} zero padded")
EOF
            ;;
        name)
            echo "$(hook_kernel kv release), HiBy firmware $fw"
            ;;
        imglist)
            echo "$out/boot.img $out/md5.txt $out/build.txt $out/verified.txt"
            ;;
        inputs | dirs) ;;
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
            echo "fw-r4: verified.txt, the image an install takes:"
            sed 's/^/fw-r4:   /' "$out/verified.txt"
            ;;
    esac
}

hook_verify_extra() {
    local w o n=0 h rel p s m rc s10=$t/rn/etc/init.d/S10_r4_early s02=$t/rn/etc/init.d/S02_r4_dev
    r4_release_check
    if [[ ${FUNEOS_SIG_TESTKEY:-} == 1 ]]; then
        [[ $(cat "$t/rn/etc/funeos/board") == r4 && $(cat "$t/rn/etc/funeos/trust") == testkey &&
            $(cat "$t/rn/etc/funeos/testkey") == 1 && $(cat "$t/rn/etc/funeos/seq") == 0 ]] ||
            die "FUNEOS_SIG_TESTKEY=1, and etc/funeos board, trust, testkey and seq are not r4, testkey, 1 and 0"
    else
        [[ $(cat "$t/rn/etc/funeos/board") == r4 && $(cat "$t/rn/etc/funeos/trust") == release &&
            $(cat "$t/rn/etc/funeos/testkey") == 0 ]] || die "etc/funeos board, trust and testkey are not r4, release and 0"
    fi
    if [[ $devroot == 1 ]]; then
        [[ -f $t/rn/etc/funeos/devroot && ! -L $t/rn/etc/funeos/devroot && $(wc -l < "$t/rn/etc/funeos/devroot") == 1 &&
            $(cat "$t/rn/etc/funeos/devroot") == funeos-devroot-image ]] ||
            die "a dev root build with no etc/funeos/devroot mark"
        grep -qaF funeos-devroot-image "$out/boot.img" || die "a dev root build with no dev root mark in boot.img"
    else
        [[ ! -e $t/rn/etc/funeos/devroot && ! -L $t/rn/etc/funeos/devroot ]] ||
            die "etc/funeos/devroot in a build with no dev root"
        rc=0
        p=$(LC_ALL=C grep -rlaF -- funeos-devroot-image "$t/rn" "$out/boot.img") || rc=$?
        ((rc != 0)) || die "${p%%$'\n'*} holds the dev root mark in a build with no dev root"
        ((rc == 1)) || die "$t/rn and $out/boot.img not read for the dev root mark, grep exit $rc"
    fi
    [[ $(wc -l < "$t/rn/etc/funeos/datauuid") == 1 &&
        $(cat "$t/rn/etc/funeos/datauuid") == "$("$repo/build/lib/trait.sh" "$b" kDataUuid)" ]] ||
        die "etc/funeos/datauuid is not the one line kDataUuid"
    h=$("$repo/build/lib/trait.sh" "$b" kCardHost) || die "no kCardHost in the r4 board facts"
    [[ -n $h && $h != 4744000.sdhci ]] || die "kCardHost '$h', want the card host, not empty or the eMMC's 4744000.sdhci"
    for w in $(cat "$t/rn/etc/funeos/vfat.opts" "$t/rn/etc/funeos/card.opts" | tr , ' '); do
        case $w in
            codepage=*) o=CONFIG_NLS_CODEPAGE_${w#*=} ;;
            iocharset=*) o=CONFIG_NLS_$(echo "${w#*=}" | tr a-z- A-Z_) ;;
            *) continue ;;
        esac
        grep -qx "$o=y" "$kconfig" || die "$w needs $o=y, which the $fw kernel config lacks"
        n=$((n + 1))
    done
    [[ $(wc -l < "$t/rn/etc/funeos/selinux-deny0") == 1 && $(cat "$t/rn/etc/funeos/selinux-deny0") == 0 ]] ||
        die "etc/funeos/selinux-deny0 is not the one line 0"
    rel=$(hook_kernel kv release)
    grep -qaF -- "vermagic=$rel " "$t/rn/lib/modules/$rel/qca_cld3_wlan.ko" ||
        die "lib/modules/$rel/qca_cld3_wlan.ko is missing or not built for the $rel kernel"
    while read -r p s m; do
        [[ $s == link ]] && continue
        [[ $(sha256sum < "$t/rn/$p" | cut -c1-64) == "$m" ]] || die "$p in the image is not sha256 $m, its build/r4/stockfiles.txt row"
    done < "$stockfiles"
    for p in vendor/bin/hw/wpa_supplicant system/bin/toybox usr/libexec/funeos-bt etc/funeos-bt usr/bin/dbus-daemon \
        usr/bin/btattach usr/bin/btmgmt; do
        [[ ! -e $t/rn/$p && ! -L $t/rn/$p ]] || die "/$p in the image, the r4 carries no stock supplicant, toybox or BlueZ"
    done
    for p in 'modem_a vfat ro,nodev,nosuid,noexec /vendor/firmware_mnt' \
        'bluetooth_a vfat ro,nodev,nosuid,noexec /vendor/bt_firmware' \
        'persist ext4 ro,noload,nodev,nosuid,noexec /mnt/vendor/persist'; do
        grep -qE -- "^    (if )?ro $p(; then)?\$" "$s10" || die "etc/init.d/S10_r4_early has no step ro $p"
    done
    [[ $(grep -cE 'modem_a|bluetooth_a|persist' "$s10") == 3 ]] &&
        grep -qxF -- '    bounded_run 30 say /dev/null : "$r/bin/mount" -t "$2" -o "$3" "$r/dev/block/$5" "$r$4" || {' "$s10" &&
        grep -qxF -- '    "$r/usr/bin/funeos-early" setro "$r/dev/block/$5" || {' "$s10" ||
        die "etc/init.d/S10_r4_early names modem_a, bluetooth_a or persist elsewhere, or its ro step mounts other than read only"
    awk '$0 == "    true > \"$r/dev/mdev.seq\" || say \"mdev.seq not made, mdev runs unordered\"" && !h {s = NR}
        $0 == "    echo /sbin/mdev > \"$r/proc/sys/kernel/hotplug\" || say \"hotplug not set to mdev\"" {h = NR}
        END {exit !(s && h)}' "$s02" ||
        die "etc/init.d/S02_r4_dev does not make an empty /dev/mdev.seq before it sets /sbin/mdev as the hotplug helper"
    echo "fw-r4: board r4, trust $(cat "$t/rn/etc/funeos/trust"), marker $(cat "$t/rn/etc/funeos/testkey")," \
        "$([[ $devroot == 1 ]] && echo "the dev root mark in the root and boot.img" || echo "no dev root mark"), card host $h," \
        "datauuid $(cat "$t/rn/etc/funeos/datauuid"), $n codepage and iocharset words built into the kernel," \
        "$(grep -vc ' link ' "$stockfiles") stock files at their build/r4/stockfiles.txt sha256," \
        "lib/modules/$rel/qca_cld3_wlan.ko with vermagic $rel, no stock supplicant, toybox or BlueZ," \
        "S10 mounts modem_a, bluetooth_a and persist read only after setro," \
        "S02 makes /dev/mdev.seq before it sets the mdev hotplug helper"
}
