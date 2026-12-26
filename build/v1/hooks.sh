hook_kernel() {
    local want have s n g set module file src from sets opt
    case $1 in
        ximage)
            echo "$kernel/xImage"
            ;;
        check)
            [[ -z $codec || $codec == dev ]] || die "FUNEOS_V1_CODEC '$codec', want dev or nothing"
            [[ -f $kernel/xImage && -f $kernel/report.txt ]] || die "no kernel in $kernel, run kernel/build.sh all"
            want=$("$repo/kernel/build.sh" hash)
            have=$(awk '$1 == "tree" {print $2}' "$kernel/report.txt")
            [[ $have == "$want" ]] || die "kernel $kernel built from kernel/ tree $have, this tree is $want"
            want=$(awk '$1 == "xImage" {print $3}' "$kernel/report.txt")
            have=$(md5sum < "$kernel/xImage" | cut -c1-32)
            [[ $have == "$want" ]] || die "kernel $kernel xImage md5 $have, report.txt has $want"
            [[ -f $kernel/ktext.sum ]] || die "no $kernel/ktext.sum, run kernel/build.sh all"
            want=$(awk '$1 == "ktext" {print $2}' "$kernel/report.txt")
            have=$(md5sum < "$kernel/ktext.sum" | cut -c1-32)
            [[ -n $want && $have == "$want" ]] || die "kernel $kernel ktext.sum md5 $have, report.txt has '$want'"
            if [[ -f $u/xImage ]]; then
                want=$(awk '$1 == "stock" && $2 == "xImage" {print $3}' "$kernel/report.txt")
                have=$(md5sum < "$u/xImage" | cut -c1-32)
                [[ $have == "$want" ]] || die "kernel $kernel was checked against the stock V1 xImage $want, the unpack has $have"
            fi
            for s in ${ksets//,/ }; do
                awk -F'\t' -v s="$s" 'NR > 1 && $1 == s {f = 1} END {exit !f}' "$repo/kernel/modules.tsv" ||
                    die "set $s is not in kernel/modules.tsv"
            done
            [[ ,$ksets, == *,touch,* ]] ||
                die "FUNEOS_V1_SETS '$ksets' has no touch set, the player maps touch by our cst8xx_touch absinfo"
            [[ -f $kernel/sets-need.txt ]] || die "no sets-need.txt in $kernel"
            while IFS=$'\t' read -r s n; do
                [[ ,$ksets, != *,$s,* || ,$ksets, == *,$n,* ]] || die "set $s needs set $n"
            done < "$kernel/sets-need.txt"
            ;;
        prep)
            want=$(head -n 1 "$u/rootfs/module_driver/axp2101.sh" | sed 's/ *$//')
            have=$(grep '^insmod axp2101.ko ' "$repo/build/v1/rootfs/module_driver/axp2101.sh" |
                sed 's/\$v/1200000/g')
            [[ $want == "insmod axp2101.ko "* && $have == "$want" &&
                $(grep -c . "$u/rootfs/module_driver/axp2101.sh") == 1 ]] ||
                die "build/v1/rootfs/module_driver/axp2101.sh at DCDC4 1200000 is not the stock axp2101.sh line"
            want=$(sed 's/[[:space:]]*$//' "$u/rootfs/module_driver/soc_msc.sh")
            have=$(sed -n '/^insmod soc_msc.ko /,$p' "$repo/build/v1/rootfs/module_driver/soc_msc.sh" |
                sed 's/\$cd/non-removable/; s/[[:space:]]*$//')
            [[ $want == "insmod soc_msc.ko "* && $have == "$want" ]] ||
                die "build/v1/rootfs/module_driver/soc_msc.sh at non-removable is not the stock soc_msc.sh"
            (( $(stat -L -c %s "$(hook_kernel ximage)") <= ximax )) ||
                die "xImage $(stat -L -c %s "$(hook_kernel ximage)") bytes, the V1 limit is $ximax"
            ;;
        rows)
            for s in kernel $(tr , '\n' <<< "$ksets" | grep -vx kernel); do
                awk -F'\t' -v s="$s" 'NR > 1 && $1 == s' "$repo/kernel/modules.tsv"
            done
            ;;
        files)
            g=$dir/kgen
            rm -rf "$g"
            while IFS=$'\t' read -r set module _ file src; do
                case $src in
                    out:*) from=$kernel/${src#out:} ;;
                    kernel/*) from=$repo/$src ;;
                    *) die "modules.tsv $file: source $src" ;;
                esac
                [[ $codec == dev && $module == codec_cs43198_dual ]] && from=${from%/*}/dev/${from##*/}
                [[ -f $from ]] || die "modules.tsv $file: no $from"
                install -D -m "$( [[ -x $from ]] && echo 775 || echo 664)" "$from" "$g/$file"
            done < <(hook_kernel rows)
            install -D -m 644 "$kernel/ktext.sum" "$g/usr/lib/funeos/ktext.sum"
            mkdir -p "$g/etc"
            {
                awk '$1 == "tree" || $1 == "uname"' "$kernel/report.txt"
                echo "xImage $(md5sum < "$kernel/xImage" | cut -c1-32)"
                [[ $codec != dev || ! -f $g/module_driver/codec_cs43198_dual.ko ]] ||
                    echo "module codec_cs43198_dual.ko $(md5sum < "$g/module_driver/codec_cs43198_dual.ko" | cut -c1-32) dev"
                sets=${ksets//,/ }
                echo "sets ${sets:-none}"
                hook_kernel rows |
                    awk -F'\t' '$1 != "base" && $1 != "kernel" && $4 ~ /^module_driver\/[^\/]*\.sh$/ {print "script", substr($4, 15)}'
            } > "$g/etc/funeos-kernel"
            ;;
        name)
            echo "kernel $kernel"
            ;;
        sets)
            want=${ksets//,/ }
            have=$(awk '$1 == "sets" {$1 = ""; print substr($0, 2)}' "$dir/kgen/etc/funeos-kernel" 2> /dev/null)
            [[ $have == "${want:-none}" ]] || die "$out packed with sets '$have', FUNEOS_V1_SETS gives '${want:-none}'"
            ;;
        image)
            (( $(stat -L -c %s "$2") <= ximax )) || die "xImage above $ximax bytes"
            ;;
        as)
            echo "$kernel ($(md5sum < "$2" | cut -c1-8))"
            ;;
        verify)
            for opt in DEVTMPFS DEVTMPFS_MOUNT; do
                grep -qsx "CONFIG_$opt=y" "$kernel/config" ||
                    die "/dev as the kernel's devtmpfs needs CONFIG_$opt=y, $kernel/config does not have it"
            done
            echo "fw-v1: kernel $(awk '$1 == "uname" {$1 = ""; print}' "$kernel/report.txt"), tree $(awk '$1 == "tree" {print $2}' "$kernel/report.txt")"
            echo "fw-v1: sets ${ksets:-none}, replaced modules: $(hook_kernel rows | awk -F'\t' '$3 != "-" {printf "%s ", $3}')"
            sudo -n cmp -s "$t/rn/etc/funeos-kernel" "$dir/kgen/etc/funeos-kernel" || die "/etc/funeos-kernel differs from the build"
            ;;
        *)
            die "hook_kernel: no step $1"
            ;;
    esac
}
