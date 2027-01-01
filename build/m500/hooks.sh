initboot_build() {
    local po=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b
    rm -rf "${dir:?}/init"
    mkdir -p "$dir/init/tmp"
    FONTS=$po/fonts OUT=$dir/init/extra bash "$repo/build/m500/recovery/extra.sh" ||
        die "build/m500/recovery/extra.sh failed"
    TMPDIR=$dir/init/tmp BUSYBOX=$bb/bin/busybox FLASH=$po/$arch/funeos-m500-flash SLOT=$po/$arch/funeos-m500slot \
        BOOTIMG=$kernel/boot.img SYMVERS=$kernel/vmlinux.symvers MODDIR=$work/m500/1.10/modules \
        EXTRA=$dir/init/extra/extra.txt OUT=$dir/init bash "$repo/build/m500/init/mkrel.sh" ||
        die "build/m500/init/mkrel.sh failed"
}

hook_kernel() {
    local op=$1
    shift
    case $op in
        kv)
            awk -v k="$1" '$1 == k {print $2}' "$ktable"
            ;;
        check)
            local p want have rel
            [[ $(awk '$1 == "fw" {print $2}' "$table" | sort -u | wc -l) == 1 && $fw =~ ^[0-9]+(\.[0-9]+)+$ &&
                $(awk -v f="$fw" '$1 == "fw" && $2 == f {print $3}' "$table" | sort | tr '\n' ' ') == "boot " ]] ||
                die "build/m500/kernel.txt names no firmware or more than one, or not one dotted number with one boot row"
            want=$(conf ktree)
            have=$("$repo/build/m500/kernel/build.sh" hash) || die "build/m500/kernel/build.sh hash failed"
            [[ $have == "$want" ]] ||
                die "build/m500/kernel/ hashes to $have, the ktree line of $recipe is ${want:-missing}"
            have=
            [[ ! -f $kernel/ktree ]] || have=$(cat "$kernel/ktree")
            [[ $have == "$want" ]] ||
                die "$kernel/ktree is ${have:-missing}, the ktree line of $recipe is ${want:-missing}"
            while read -r p want; do
                case $p in dir | rev | release) continue ;; esac
                [[ -f $kernel/$p ]] || die "no $kernel/$p"
                have=$(sha256sum < "$kernel/$p" | cut -c1-64)
                [[ $have == "$want" ]] || die "$kernel/$p sha256 $have, build/m500/kernel/kernel.txt has $want"
            done < "$ktable"
            rel=$(hook_kernel kv release)
            grep -qaF "Linux version $rel (" "$kernel/Image" || die "$kernel/Image is not release $rel"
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
            initboot_build
            cp "$kernel/boot.img" "$out/boot.img"
            cp "$initboot" "$out/init_boot.img"
            hook_kernel initcheck "$out/init_boot.img"
            python3 -I "$repo/build/m500/upt.py" rootfs "$dir/$b.files" "$dir/stage" "$epoch" "$out/rootfs.tgz" ||
                die "rootfs.tgz not written"
            {
                echo "boot.img from $kernel, kernel rev $(hook_kernel kv rev) $(sha256sum < "$out/boot.img" | cut -c1-64)"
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
            [[ $(sha256sum < "$out/boot.img" | cut -c1-64) == "$(hook_kernel kv boot.img)" ]] ||
                die "boot.img is not the boot.img of build/m500/kernel/kernel.txt"
            [[ -f $initboot ]] || die "no $initboot, run build/m500/fw.sh pack"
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
            n=$(lz4 -dc "$t/ramdisk" | cpio -t --quiet) || die "$1: its ramdisk is not read"
            s=$(grep '\.ko$' <<< "$n" | sed 's|.*/||' | LC_ALL=C sort | tr '\n' ' ')
            [[ $s == "$(cut -c67- "$repo/build/m500/init/mods.sha256" | LC_ALL=C sort | tr '\n' ' ')" ]] ||
                die "$1 holds other modules than build/m500/init/mods.sha256 names: $s"
            python3 -I "$repo/build/m500/init/ksums.py" "$out/boot.img" "$kernel/vmlinux.symvers" "$t/ksums" ||
                die "no table of the sums of $out/boot.img"
            while read -r n s; do
                lz4 -dc "$t/ramdisk" | cpio -i --quiet --to-stdout "$n" 2> /dev/null | cmp -s - "$s" ||
                    die "$1: $n is not $s"
            done <<EOF
init $repo/build/m500/init/rel.sh
m500w/busybox $bb/bin/busybox
m500w/rb $repo/build/m500/init/rb.sh
m500w/nodes.sh $repo/build/m500/init/nodes.sh
etc/mdev.conf $repo/build/m500/init/mdev.conf
m500w/modules.list $repo/build/m500/init/modules.list
m500w/audio.list $repo/build/m500/init/audio.list
m500w/gpu.list $repo/build/m500/init/gpu.list
m500w/ksums $t/ksums
m500w/mounts.list $repo/build/m500/init/mounts.list
m500w/adbd ${FUNEOS_ADBD_OUT:-$repo/build/pkg/adbd/out}/$arch/adbd
usr/libexec/funeos-m500-flash $po/$arch/funeos-m500-flash
usr/libexec/funeos-m500slot $po/$arch/funeos-m500slot
usr/libexec/funeos-rec $repo/build/recovery/funeos-rec
usr/bin/funeos-rescue $po/$arch/funeos-rescue
usr/bin/funeos-flock $po/$arch/funeos-flock
usr/bin/funeos-fbmsg $po/$arch/funeos-fbmsg
usr/bin/funeos-fatck $po/$arch/funeos-fatck
usr/bin/funeos-plslot $po/$arch/funeos-plslot
usr/lib/funeos/fsck/fsck.exfat $exf/fsck.exfat
usr/bin/e2fsck $e2fs/e2fsck
usr/bin/mke2fs $e2fs/mke2fs
usr/share/funeos/mke2fs.conf $repo/build/m500/rootfs/etc/mke2fs.conf
usr/libexec/funeos-datafw $repo/build/rootfs/usr/libexec/funeos-datafw
usr/libexec/funeos-bounded.sh $repo/build/rootfs/usr/libexec/funeos-bounded.sh
usr/libexec/funeos-m500-clock.sh $repo/build/m500/init/clock.sh
usr/libexec/funeos-m500-storage.sh $repo/build/m500/recovery/storage.sh
usr/libexec/funeos-logmask.sed $repo/build/rootfs/usr/libexec/funeos-logmask.sed
etc/funeos/datatable $po/datatable
etc/funeos/board $repo/build/m500/rootfs/etc/funeos/board
etc/funeos/build $dir/init/extra/build
EOF
            n=$(lz4 -dc "$t/ramdisk" | cpio -tv --quiet) || die "$1: its ramdisk does not list"
            grep -qE '^d--x--x--x +[0-9]+ (root|0) +(root|0) .* usr/lib/funeos/fsck$' <<< "$n" ||
                die "$1: usr/lib/funeos/fsck, the check's own root, is not a dir of mode 111"
            rm -rf "${t:?}"
            echo "fw-m500: $1 holds this build's init, adbd, flasher, slot tool, recovery and its tools"
            ;;
        name)
            echo "$(hook_kernel kv release), HiBy firmware $fw"
            ;;
        imglist)
            echo "$out/boot.img $out/init_boot.img $out/rootfs.tgz $out/md5.txt $out/build.txt $out/verified.txt"
            ;;
        files)
            local ar
            ar=$("$repo/build/m500/audioreach.sh") || die "build/m500/audioreach.sh failed"
            for f in pd-mapper rmtfs tqftpserv; do
                add 755 "$ar/bin/$f" "usr/bin/$f" audioreach
            done
            for f in pd-mapper rmtfs tqftpserv qrtr xz-liblzma audioreach-graphservices audioreach-graphservices-gpr \
                audioreach-graphservices-spf audioreach-graphmgr audioreach-graphmgr-notice audioreach-conf \
                audioreach-kernel; do
                add 644 "$ar/licenses/$f.txt" "usr/share/doc/funeos/licenses/$f.txt" audioreach
            done
            add 644 "$ar/licenses/tinyalsa.txt" usr/share/doc/funeos/licenses/audioreach-tinyalsa.txt audioreach
            add 644 "$ar/licenses/expat.txt" usr/share/doc/funeos/licenses/audioreach-expat.txt audioreach
            ;;
        inputs)
            local kb
            kb=$(sed -n 's/^kGlBufKb=//p' "$o/board.facts")
            [[ $kb =~ ^[0-9]+$ ]] || die "$o/board.facts has no kGlBufKb"
            grep -qF "size=${kb}k,mode=0700 funeos-gl /dev/funeos-gl" "$repo/build/m500/rootfs/start" ||
                die "build/m500/rootfs/start does not mount /dev/funeos-gl at kGlBufKb ${kb}k"
            ;;
        dirs) ;;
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
    local w o g v n=0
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
        grep -qx "$o=y" "$kconfig" || die "$w needs $o=y, which the kernel config $kconfig lacks"
        n=$((n + 1))
    done
    g=$("$repo/build/lib/trait.sh" "$b" kGlId)
    [[ -n $g ]] && grep -qx "gl:x:$g:$g:gl:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "gl:x:$g:" "$t/rn/etc/group" ||
        die "etc/passwd and etc/group hold no gl at kGlId ${g:-unread}"
    grep -qxF "  \$B chown 0:$g /dev/kgsl-3d0" "$repo/build/m500/init/rel.sh" ||
        die "build/m500/init/rel.sh does not give /dev/kgsl-3d0 to group $g"
    [[ $(stat -c %a "$t/rn/usr/bin/funeos-gl") == 755 ]] || die "usr/bin/funeos-gl is not 755"
    o=$("$repo/build/lib/trait.sh" "$b" kWebId)
    [[ -n $o ]] && grep -qx "web:x:$o:$o:web:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "web:x:$o:" "$t/rn/etc/group" &&
        grep -qx 'web:\*:0:0:99999:7:::' "$t/rn/etc/shadow" || die "no web ${o:-unread} user, group and locked shadow line"
    [[ $(stat -c %a "$t/rn/usr/libexec/funeos-web/funeos-web") == 755 ]] || die "usr/libexec/funeos-web/funeos-web is not 755"
    v=$("$repo/build/lib/trait.sh" "$b" kGlVersion)
    [[ -n $v ]] && grep -qF -- "$v" < <(strings -a "$t/rn/usr/bin/funeos-gl") ||
        die "usr/bin/funeos-gl does not carry kGlVersion ${v:-unread}"
    echo "fw-m500: board m500, trust $(cat "$t/rn/etc/funeos/trust"), marker $(cat "$t/rn/etc/funeos/testkey")," \
        "$n codepage and iocharset words built into the kernel, gl at $g, web at $o, usr/bin/funeos-gl 755 for driver $v"
}
