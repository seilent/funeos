hook_kernel() {
    local table=$repo/kernel/boards/r1/modules.tsv load want have f set module vendor file src from g x h size
    load=$(conf kernel | awk '{print $2}')
    case $1 in
        ximage)
            if [[ $ximg == stock ]]; then
                echo "$u/xImage"
            else
                echo "$kernel/xImage"
            fi
            ;;
        report)
            if [[ $2 == out:r1/* ]]; then
                echo "$kernel/r1/report.txt"
            else
                echo "$kernel/report.txt"
            fi
            ;;
        vermagic)
            tr '\0' '\n' < "$2" | sed -n 's/^vermagic=//p'
            ;;
        image)
            x=$2
            h=$(od -An -tx1 -N24 "$x" | tr -d ' \n')
            size=$(stat -c %s "$x")
            [[ ${h:0:8} == 27051956 ]] || die "$x is not a uImage"
            (( 16#${h:24:8} + 64 == size )) || die "$x uImage data size $((16#${h:24:8})), file $size bytes"
            [[ ${h:32:8} == "$load" && ${h:40:8} == "$load" ]] || die "$x load ${h:32:8} entry ${h:40:8}, want $load"
            (( size <= ximax )) || die "$x $size bytes, the R1 limit is $ximax"
            ;;
        check)
            want=$(head -n 1 "$u/rootfs/module_driver/lcd_lg35583.sh")
            [[ $want == "insmod lcd_lg35583.ko "* &&
                $(grep -cF "$want" "$repo/build/r1/rootfs/module_driver/lcd_lg35583.sh") == 2 ]] ||
                die "build/r1/rootfs/module_driver/lcd_lg35583.sh does not load the panel as the stock lcd_lg35583.sh"
            [[ $ximg == stock || $ximg == kernel ]] || die "FUNEOS_R1_XIMAGE '$ximg', want stock or kernel"
            [[ -z $codec || $codec == dev ]] || die "FUNEOS_R1_CODEC '$codec', want dev or nothing"
            if [[ $ximg == stock ]]; then
                [[ -z $ksets || ,$ksets, == ,kernel,fb, || ,$ksets, == ,fb,kernel, ]] ||
                    die "FUNEOS_R1_SETS '$ksets' with the stock xImage, which takes kernel,fb or nothing"
            fi
            [[ -f $(hook_kernel ximage) ]] ||
                die "no $(hook_kernel ximage), run kernel/build.sh all (FUNEOS_R1_XIMAGE=stock for the stock kernel)"
            hook_kernel image "$(hook_kernel ximage)"
            [[ -n $ksets || $ximg == kernel ]] || return 0
            [[ ,$ksets, == *,kernel,* ]] || die "FUNEOS_R1_SETS '$ksets' has no kernel set"
            [[ ,$ksets, != *,cpufreq,* || ${FUNEOS_R1_CPUFREQ:-} == 1 ]] ||
                die "FUNEOS_R1_SETS '$ksets' has the cpufreq set, which hung the R1 (FUNEOS_R1_CPUFREQ=1 to pack it anyway)"
            for f in etc/init.d/S21mount_ubifs:4b52acacb89452b916bc81b94420e8b9 usr/bin/mount_ubifs.sh:d6fc73f39cb43dac2b477bc214817bc5; do
                have=$(md5sum < "$u/rootfs/${f%%:*}" | cut -c1-32)
                [[ $have == "${f#*:}" ]] || die "stock ${f%%:*} md5 $have, the kernel set is built for ${f#*:}"
            done
            [[ -f $kernel/report.txt && -f $kernel/r1/report.txt ]] ||
                die "no report.txt or r1/report.txt in $kernel, run kernel/build.sh all (FUNEOS_R1_SETS= for the stock modules)"
            want=$("$repo/kernel/build.sh" hash)
            for f in report.txt r1/report.txt; do
                have=$(awk '$1 == "tree" {print $2}' "$kernel/$f")
                [[ $have == "$want" ]] || die "kernel $kernel/$f built from kernel/ tree $have, this tree is $want"
            done
            if [[ $ximg == kernel ]]; then
                want=$(awk '$1 == "xImage" {print $3}' "$kernel/report.txt")
                have=$(md5sum < "$kernel/xImage" | cut -c1-32)
                [[ $have == "$want" ]] || die "kernel $kernel xImage md5 $have, report.txt has $want"
            fi
            want=$(awk '$1 == "stock" && $2 == "xImage" {print $3}' "$kernel/r1/report.txt")
            have=$(md5sum < "$u/xImage" | cut -c1-32)
            [[ $have == "$want" ]] || die "kernel $kernel was checked against the stock R1 xImage $want, the unpack has $have"
            ksets_check "$table" "$kernel/r1/sets-need.txt" "$ksets"
            while IFS=$'\t' read -r set module vendor file src; do
                [[ $src != kernel/rootfs/module_driver/soc_msc.sh ]] ||
                    die "$table $file: kernel/rootfs/module_driver/soc_msc.sh is the V1 one, the R1 loads kernel/boards/r1/rootfs/module_driver/soc_msc.sh"
                [[ $module != - ]] || continue
                [[ $src == out:modules/$module.ko || $src == out:r1/modules/$module.ko ]] ||
                    die "$table $file: module $module from $src, want out:modules/ or out:r1/modules/"
                want=$(awk -v m="$module.ko" '$1 == "module" && $2 == m {print $3}' "$(hook_kernel report "$src")")
                have=$(md5sum < "$kernel/${src#out:}" | cut -c1-32)
                [[ -n $want && $have == "$want" ]] || die "$kernel/${src#out:} md5 $have, $(hook_kernel report "$src") has '$want'"
                if [[ $vendor != - ]]; then
                    want=$(hook_kernel vermagic "$u/rootfs/$vendor")
                    have=$(hook_kernel vermagic "$kernel/${src#out:}")
                    [[ -n $want && $have == "$want" ]] || die "$module.ko vermagic '$have', the stock R1 module has '$want'"
                fi
            done < <(ksets_rows "$table" "$ksets")
            ;;
        prep | dropped)
            ;;
        files)
            g=$dir/kgen
            rm -rf "$g"
            [[ -n $ksets || $ximg == kernel ]] || return 0
            while IFS=$'\t' read -r set module vendor file src; do
                case $src in
                    out:*) from=$kernel/${src#out:} ;;
                    kernel/*) from=$repo/$src ;;
                    *) die "$table $file: source $src" ;;
                esac
                [[ $codec == dev && $module == codec_cs43131 ]] && from=${from%/*}/dev/${from##*/}
                [[ -f $from ]] || die "$table $file: no $from"
                install -D -m "$( [[ -x $from ]] && echo 775 || echo 664)" "$from" "$g/$file"
                if [[ $vendor != - ]]; then
                    [[ -f $u/rootfs/$vendor ]] || die "$table $file: no stock $vendor"
                    install -D -m 664 "$u/rootfs/$vendor" "$g/module_driver/vendor/$(basename "$vendor")"
                fi
            done < <(ksets_rows "$table" "$ksets")
            mkdir -p "$g/etc"
            {
                awk '$1 == "tree"' "$kernel/report.txt"
                if [[ $ximg == stock ]]; then
                    echo "xImage $(md5sum < "$u/xImage" | cut -c1-32) stock"
                else
                    awk '$1 == "uname"' "$kernel/report.txt"
                    echo "xImage $(md5sum < "$kernel/xImage" | cut -c1-32)"
                fi
                while IFS=$'\t' read -r set module vendor file src; do
                    if [[ $codec == dev && $module == codec_cs43131 ]]; then
                        echo "module $module.ko $(md5sum < "$g/$file" | cut -c1-32) dev"
                    elif [[ $module != - ]]; then
                        awk -v m="$module.ko" '$1 == "module" && $2 == m' "$(hook_kernel report "$src")"
                    fi
                done < <(ksets_rows "$table" "$ksets")
                echo "sets ${ksets//,/ }"
                ksets_rows "$table" "$ksets" |
                    awk -F'\t' '$1 != "base" && $1 != "kernel" && $4 ~ /^module_driver\/[^\/]*\.sh$/ {print "script", substr($4, 15)}'
            } > "$g/etc/funeos-kernel"
            ;;
        name)
            echo "$ximg kernel"
            ;;
        stock)
            [[ $ximg == stock ]]
            ;;
        sets)
            have=
            [[ ! -f $dir/kgen/etc/funeos-kernel ]] ||
                have=$(awk '$1 == "sets" {$1 = ""; print substr($0, 2)}' "$dir/kgen/etc/funeos-kernel" | tr ' ' ,)
            [[ $have == "$ksets" ]] || die "$out packed with sets '$have', FUNEOS_R1_SETS gives '$ksets'"
            ;;
        as)
            echo "$(hook_kernel ximage) ($(md5sum < "$2" | cut -c1-8)), load and entry 0x$load"
            ;;
        verify)
            if [[ -d $dir/kgen ]]; then
                while IFS=$'\t' read -r set module vendor file src; do
                    [[ $vendor != - ]] || continue
                    want=$(sha256sum < "$u/rootfs/$vendor" | cut -c1-64)
                    have=$(awk -v p="./module_driver/vendor/$(basename "$vendor")" '$2 == p {print $1}' "$t/r1.sha")
                    [[ $have == "$want" ]] || die "module_driver/vendor/$(basename "$vendor") is not the stock $vendor"
                done < <(ksets_rows "$table" "$ksets")
                sudo -n cmp -s "$t/rn/etc/funeos-kernel" "$dir/kgen/etc/funeos-kernel" || die "/etc/funeos-kernel differs from the build"
                echo "fw-r1: sets ${ksets:-none}, open modules" \
                    "$(ksets_rows "$table" "$ksets" | awk -F'\t' '$2 != "-" {print $2}' | paste -sd ' '), the stock ones in module_driver/vendor/"
            else
                want=$(sha256sum < "$u/rootfs/module_driver/soc_fb.ko" | cut -c1-64)
                have=$(awk '$2 == "./module_driver/soc_fb.ko" {print $1}' "$t/r1.sha")
                [[ $have == "$want" ]] || die "module_driver/soc_fb.ko is not the stock soc_fb.ko"
                echo "fw-r1: no sets, stock modules"
            fi
            ;;
        *)
            die "hook_kernel: no step $1"
            ;;
    esac
}
