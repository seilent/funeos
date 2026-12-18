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
            local r
            r=$(realpath -e "$stock/$bootimg") || die "no $stock/$bootimg, the stock boot of firmware $fw"
            [[ -f $stock/$bootimg.sha256 ]] || die "no $stock/$bootimg.sha256, the sum of $stock/$bootimg"
            (cd "$stock" && sha256sum -c --quiet --strict "$bootimg.sha256") > /dev/null ||
                die "$stock/$bootimg ($r) is not its $bootimg.sha256"
            echo "fw-m500: the stock boot of $stock matches its sum"
            ;;
        check)
            local s want size have rel
            [[ $(awk '$1 == "fw" {print $2}' "$table" | sort -u | wc -l) == 1 && $fw =~ ^[0-9]+(\.[0-9]+)+$ &&
                $(awk -v f="$fw" '$1 == "fw" && $2 == f {print $3}' "$table" | sort | tr '\n' ' ') == "boot " ]] ||
                die "build/m500/kernel.txt names no firmware or more than one, or not one dotted number with one boot row"
            s=$stock/$bootimg
            [[ -f $s ]] || die "no $s, the stock boot of firmware $fw: set FUNEOS_M500_STOCK"
            read -r want size <<< "$(hook_kernel fv boot)"
            [[ $want =~ ^[0-9a-f]{64}$ && $size =~ ^[1-9][0-9]*$ ]] ||
                die "build/m500/kernel.txt gives firmware $fw the boot row '$want $size', want a sha256 and a size"
            have=$(sha256sum < "$s" | cut -c1-64)
            [[ $have == "$want" && $(stat -L -c %s "$s") == "$size" ]] ||
                die "$s is sha256 $have, $(stat -L -c %s "$s") bytes; build/m500/kernel.txt has firmware $fw boot $want, $size bytes"
            hook_kernel cut "$s" "$dir/fw/$fw"
            rel=$(hook_kernel kv release)
            grep -qaF -- "Linux version $rel " "$dir/fw/$fw/kernel" || die "the $fw kernel is not release $rel"
            ;;
        cut)
            mkdir -p "$2"
            python3 - "$1" "$2" <<'EOF' || die "no kernel and config cut from $1"
import gzip, struct, sys
d = open(sys.argv[1], "rb").read()
o = sys.argv[2]
ks, rs, hs, ver = (struct.unpack_from("<I", d, x)[0] for x in (8, 12, 20, 40))
assert d[:8] == b"ANDROID!" and ver == 4 and hs == 1584, "no Android boot image v4"
assert ks and rs == 0, "no kernel, or a ramdisk, in the stock boot"
k = d[4096:4096 + ks]
i = k.find(b"IKCFG_ST")
e = k.find(b"IKCFG_ED", i + 8)
assert i >= 0 and e > i, "no IKCFG_ST and IKCFG_ED config in the kernel"
open(o + "/kernel", "wb").write(k)
open(o + "/config", "wb").write(gzip.decompress(k[i + 8:e]))
EOF
            ;;
        pack)
            local f
            for f in boot.img init_boot.img rootfs.tgz md5.txt build.txt verified.txt; do
                rm -f "$out/$f"
            done
            hook_kernel check
            stage_inputs
            [[ -f $dir/$b.files && -d $dir/stage && -f $out/system.img ]] ||
                die "no $dir/stage or $out/system.img, run build/m500/fw.sh rootfs"
            [[ -n $initboot && -f $initboot ]] ||
                die "set FUNEOS_M500_INITBOOT to the init_boot image build/m500/init/mkrel.sh writes"
            cp "$stock/$bootimg" "$out/boot.img"
            cp "$initboot" "$out/init_boot.img"
            hook_kernel initcheck "$out/init_boot.img"
            python3 -I "$repo/build/m500/upt.py" rootfs "$dir/$b.files" "$dir/stage" "$epoch" "$out/rootfs.tgz" ||
                die "rootfs.tgz not written"
            {
                echo "firmware $fw: boot.img from $stock/$bootimg $(hook_kernel fv boot | cut -d' ' -f1)"
                echo "init_boot.img from $initboot $(sha256sum < "$out/init_boot.img" | cut -c1-64)"
                echo "rootfs.tgz $(stat -c %s "$out/rootfs.tgz") bytes, $(wc -l < "$dir/$b.files") entries"
                echo "release $(hook_kernel name)"
            } > "$out/build.txt"
            (cd "$out" && md5sum boot.img init_boot.img system.img rootfs.tgz > md5.txt)
            echo "fw-m500: packed $out:"
            sed 's/^/fw-m500:   /' "$out/md5.txt" "$out/build.txt"
            ;;
        verify)
            [[ -f $out/boot.img && -f $out/md5.txt ]] || die "no $out/boot.img, run build/m500/fw.sh all"
            (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images"
            [[ $(sha256sum < "$out/boot.img" | cut -c1-64) == "$(hook_kernel fv boot | cut -d' ' -f1)" ]] ||
                die "boot.img is not the stock boot of build/m500/kernel.txt firmware $fw"
            [[ -n $initboot && -f $initboot ]] ||
                die "set FUNEOS_M500_INITBOOT to the init_boot image build/m500/init/mkrel.sh writes"
            cmp -s "$out/init_boot.img" "$initboot" || die "init_boot.img is not $initboot"
            hook_kernel initcheck "$out/init_boot.img"
            python3 -I "$repo/build/m500/upt.py" tree "$dir/$b.files" "$epoch" "$out/rootfs.tgz" ||
                die "rootfs.tgz does not hold what build/m500/fw.sh rootfs staged"
            ;;
        initcheck)
            local t=$dir/initcheck po=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b n s
            rm -rf "${t:?}"
            mkdir -p "$t"
            unpack_bootimg --boot_img "$1" --out "$t" > /dev/null || die "$1 is not a boot image unpack_bootimg reads"
            while read -r n s; do
                lz4 -dc "$t/ramdisk" | cpio -i --quiet --to-stdout "$n" 2> /dev/null | cmp -s - "$s" ||
                    die "$1: $n is not $s"
            done <<EOF
init $repo/build/m500/init/rel.sh
usr/libexec/funeos-m500-flash $po/$arch/funeos-m500-flash
usr/libexec/funeos-m500slot $po/$arch/funeos-m500slot
usr/libexec/funeos-m500-rec $repo/build/m500/recovery/funeos-m500-rec
usr/bin/funeos-rescue $po/$arch/funeos-rescue
usr/bin/funeos-flock $po/$arch/funeos-flock
usr/bin/funeos-fbmsg $po/$arch/funeos-fbmsg
usr/bin/funeos-fatck $po/$arch/funeos-fatck
usr/bin/e2fsck $e2fs/e2fsck
usr/libexec/funeos-datafw $repo/build/rootfs/usr/libexec/funeos-datafw
usr/libexec/funeos-bounded.sh $repo/build/rootfs/usr/libexec/funeos-bounded.sh
usr/libexec/funeos-logmask.sed $repo/build/rootfs/usr/libexec/funeos-logmask.sed
etc/funeos/datatable $po/datatable
EOF
            rm -rf "${t:?}"
            echo "fw-m500: $1 holds this build's init, flasher, slot tool, recovery and its tools"
            ;;
        name)
            echo "$(hook_kernel kv release), HiBy firmware $fw"
            ;;
        imglist)
            echo "$out/boot.img $out/init_boot.img $out/rootfs.tgz $out/md5.txt $out/build.txt $out/verified.txt"
            ;;
        inputs | dirs | files) ;;
        *)
            die "hook_kernel: no step $op"
            ;;
    esac
}

upt_facts() {
    seq=$(cat "$o/seq")
    ver=$(tag_of "$o/$arch/funeos")
    [[ $ver =~ ^[A-Za-z0-9._+-]+$ ]] || die "$o/$arch/funeos carries no single FUNEOS_VERSION"
    changes=$(awk '$1 == "./etc/funeos/changes" && $2 == "f" {print $5}' "$dir/$b.files")
    [[ -n $changes && -f $changes ]] || die "$b.files: no etc/funeos/changes"
}

hook_pack() {
    local seq ver changes note tc v
    case $1 in
        self)
            local f=$o/host/funeos-fwsig rc=0 tc k
            [[ $(cat "$o/seq") == 0 ]] || return 0
            [[ -x $f ]] || die "no $f, run BOARD=m500 player/build.sh host"
            tc=$(trust_class "$o") || exit 1
            if [[ $tc == release ]]; then
                [[ ! -e $upt.sig ]] || die "$upt.sig beside a class release seq 0 ${upt##*/}"
                python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$f" ||
                    die "$f carries a test key, it is not built like the device binaries"
                "$f" "$upt" "$upt.sig" 0 > /dev/null || rc=$?
                ((rc == 1)) || die "$f gives ${upt##*/} with no .sig rc $rc, want 1 (unsigned), as a class release unit reads it"
                echo "fw-m500: ${upt##*/} seq 0 class release, unsigned, read unsigned by the host funeos-fwsig of class release, as on the unit"
                return 0
            fi
            [[ $tc == testkey && ${FUNEOS_SIG_TESTKEY:-} == 1 ]] ||
                die "a seq 0 ${upt##*/} of class $tc: the m500 builds class release, or class testkey with FUNEOS_SIG_TESTKEY=1"
            [[ -f $upt.sig ]] || die "no $upt.sig beside a class testkey seq 0 ${upt##*/}"
            python3 "$repo/build/sign/fwstate.py" test-key --seed funeos-fw-test-1 --out "$dir/fw-test.pem"
            k=$(python3 "$repo/build/sign/fwstate.py" pub --key "$dir/fw-test.pem" | cut -d' ' -f1)
            [[ $(od -An -tx1 -j8 -N8 "$upt.sig" | tr -d ' \n') == "$k" ]] || die "$upt.sig is not a statement of the test key $k"
            python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "$f" ||
                die "$f does not trust the test key, it is not built like the device binaries"
            "$f" "$upt" "$upt.sig" 0 > /dev/null || rc=$?
            ((rc == 0)) || die "$f refuses ${upt##*/} with rc $rc, the unit would refuse it too"
            echo "fw-m500: ${upt##*/} accepted by the host funeos-fwsig built with the device flags"
            ;;
        upt)
            [[ -f $out/rootfs.tgz && -f $out/md5.txt ]] || die "no $out/rootfs.tgz or $out/md5.txt, run build/m500/fw.sh pack"
            (cd "$out" && md5sum -c --quiet md5.txt) || die "md5.txt does not match the images, run build/m500/fw.sh pack"
            upt_facts
            rm -f "$upt" "$upt.sig"
            python3 -I "$repo/build/m500/upt.py" pack "$seq" "$(hook_kernel kv release)" "$changes" "$out/boot.img" \
                "$out/init_boot.img" "$out/rootfs.tgz" "$upt" || die "${upt##*/} not written"
            note=", unsigned until build/sign/fw-sign.sh signs a tagged release"
            if ((seq == 0)); then
                tc=$(trust_class "$o") || exit 1
                note=", unsigned"
                if [[ $tc != release ]]; then
                    [[ $tc == testkey && ${FUNEOS_SIG_TESTKEY:-} == 1 ]] ||
                        die "a seq 0 build of class $tc: the m500 builds class release, or class testkey with FUNEOS_SIG_TESTKEY=1"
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
            echo "fw-m500: $upt $(stat -c %s "$upt") bytes, seq $seq, version $ver$note"
            ;;
        verify)
            [[ -f $upt ]] || die "no $upt, run build/m500/fw.sh upt"
            upt_facts
            grep -qxF "upt ${upt##*/} sha256 $(sha256sum < "$upt" | cut -c1-64) md5 $(md5sum < "$upt" | cut -c1-32)" "$out/build.txt" ||
                die "$out/build.txt has no upt line for these bytes of $upt"
            python3 -I "$repo/build/m500/upt.py" check "$seq" "$(hook_kernel kv release)" "$changes" "$out/boot.img" \
                "$out/init_boot.img" "$out/rootfs.tgz" "$upt" || die "${upt##*/} check failed"
            hook_pack self
            ;;
        summary)
            (cd "$out" && md5sum -c --quiet md5.txt && cp md5.txt verified.txt.tmp && mv -f verified.txt.tmp verified.txt) ||
                die "verified.txt not written"
            echo "fw-m500: verified.txt, the images m500.upt carries:"
            sed 's/^/fw-m500:   /' "$out/verified.txt"
            ;;
        imglist)
            echo "$upt"
            ;;
    esac
}

hook_verify_extra() {
    local w o n=0
    if [[ ${FUNEOS_SIG_TESTKEY:-} == 1 ]]; then
        [[ $(cat "$t/rn/etc/funeos/board") == m500 && $(cat "$t/rn/etc/funeos/trust") == testkey &&
            $(cat "$t/rn/etc/funeos/testkey") == 1 && $(cat "$t/rn/etc/funeos/seq") == 0 ]] ||
            die "FUNEOS_SIG_TESTKEY=1, and etc/funeos board, trust, testkey and seq are not m500, testkey, 1 and 0"
    else
        [[ $(cat "$t/rn/etc/funeos/board") == m500 && $(cat "$t/rn/etc/funeos/trust") == release &&
            $(cat "$t/rn/etc/funeos/testkey") == 0 ]] || die "etc/funeos board, trust and testkey are not m500, release and 0"
    fi
    for w in $(cat "$t/rn/etc/funeos/vfat.opts" "$t/rn/etc/funeos/card.opts" | tr , ' '); do
        case $w in
            codepage=*) o=CONFIG_NLS_CODEPAGE_${w#*=} ;;
            iocharset=*) o=CONFIG_NLS_$(echo "${w#*=}" | tr a-z- A-Z_) ;;
            *) continue ;;
        esac
        grep -qx "$o=y" "$kconfig" || die "$w needs $o=y, which the $fw kernel config lacks"
        n=$((n + 1))
    done
    echo "fw-m500: board m500, trust $(cat "$t/rn/etc/funeos/trust"), marker $(cat "$t/rn/etc/funeos/testkey")," \
        "$n codepage and iocharset words built into the $fw kernel"
}
