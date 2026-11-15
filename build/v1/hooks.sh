hook_kernel() {
    local want have s n g set module vendor file src from sets p
    case $1 in
        ximage)
            if [[ $kernel == stock ]]; then
                echo "$u/xImage"
            else
                echo "$kernel/xImage"
            fi
            ;;
        check)
            [[ -z $codec || $codec == dev ]] || die "FUNEOS_V1_CODEC '$codec', want dev or nothing"
            if [[ $kernel == stock ]]; then
                [[ -z $ksets ]] || die "FUNEOS_V1_SETS needs a built kernel, not FUNEOS_V1_KERNEL=stock"
                [[ -z $codec ]] || die "FUNEOS_V1_CODEC needs a built kernel, not FUNEOS_V1_KERNEL=stock"
                return
            fi
            [[ -f $kernel/xImage && -f $kernel/report.txt ]] ||
                die "no kernel in $kernel, run kernel/build.sh all (FUNEOS_V1_KERNEL=stock for the stock kernel)"
            want=$("$repo/kernel/build.sh" hash)
            have=$(awk '$1 == "tree" {print $2}' "$kernel/report.txt")
            [[ $have == "$want" ]] || die "kernel $kernel built from kernel/ tree $have, this tree is $want"
            want=$(awk '$1 == "xImage" {print $3}' "$kernel/report.txt")
            have=$(md5sum < "$kernel/xImage" | cut -c1-32)
            [[ $have == "$want" ]] || die "kernel $kernel xImage md5 $have, report.txt has $want"
            for s in ${ksets//,/ }; do
                awk -F'\t' -v s="$s" 'NR > 1 && $1 == s {f = 1} END {exit !f}' "$repo/kernel/modules.tsv" ||
                    die "set $s is not in kernel/modules.tsv"
            done
            [[ -f $kernel/sets-need.txt ]] || die "no sets-need.txt in $kernel"
            while IFS=$'\t' read -r s n; do
                [[ ,$ksets, != *,$s,* || ,$ksets, == *,$n,* ]] || die "set $s needs set $n"
            done < "$kernel/sets-need.txt"
            ;;
        prep)
            (( $(stat -c %s "$(hook_kernel ximage)") <= ximax )) ||
                die "xImage $(stat -c %s "$(hook_kernel ximage)") bytes, the V1 limit is $ximax"
            ;;
        rows)
            [[ $kernel != stock ]] || return 0
            for s in kernel $(tr , '\n' <<< "$ksets" | grep -vx kernel); do
                awk -F'\t' -v s="$s" 'NR > 1 && $1 == s' "$repo/kernel/modules.tsv"
            done
            ;;
        dropped)
            hook_kernel rows | awk -F'\t' '$5 == "-" {print $4}'
            ;;
        files)
            g=$dir/kgen
            rm -rf "$g"
            if [[ $kernel != stock ]]; then
                while IFS=$'\t' read -r set module vendor file src; do
                    [[ $src == - ]] && continue
                    case $src in
                        out:*) from=$kernel/${src#out:} ;;
                        kernel/*) from=$repo/$src ;;
                        *) die "modules.tsv $file: source $src" ;;
                    esac
                    [[ $codec == dev && $module == codec_cs43198_dual ]] && from=${from%/*}/dev/${from##*/}
                    [[ -f $from ]] || die "modules.tsv $file: no $from"
                    install -D -m "$( [[ -x $from ]] && echo 775 || echo 664)" "$from" "$g/$file"
                    if [[ $vendor != - ]]; then
                        [[ -f $u/rootfs/$vendor ]] || die "modules.tsv $file: no stock $vendor"
                        install -D -m 664 "$u/rootfs/$vendor" "$g/module_driver/vendor/$(basename "$vendor")"
                    fi
                done < <(hook_kernel rows)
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
            fi
            while IFS= read -r p; do
                [[ -f $repo/build/v1/rootfs/$p ]] || die "modules.tsv drops $p, not a build/v1/rootfs file"
            done < <(hook_kernel dropped)
            ;;
        name)
            echo "kernel $kernel"
            ;;
        stock)
            [[ $kernel == stock ]]
            ;;
        sets)
            [[ $kernel != stock ]] || return 0
            want=${ksets//,/ }
            have=$(awk '$1 == "sets" {$1 = ""; print substr($0, 2)}' "$dir/kgen/etc/funeos-kernel" 2> /dev/null)
            [[ $have == "${want:-none}" ]] || die "$out packed with sets '$have', FUNEOS_V1_SETS gives '${want:-none}'"
            ;;
        image)
            (( $(stat -c %s "$2") <= ximax )) || die "xImage above $ximax bytes"
            ;;
        as)
            echo "$kernel ($(md5sum < "$2" | cut -c1-8))"
            ;;
        verify)
            [[ $kernel != stock ]] || return 0
            echo "fw-v1: kernel $(awk '$1 == "uname" {$1 = ""; print}' "$kernel/report.txt"), tree $(awk '$1 == "tree" {print $2}' "$kernel/report.txt")"
            echo "fw-v1: sets ${ksets:-none}, replaced modules: $(hook_kernel rows | awk -F'\t' '$3 != "-" {printf "%s ", $3}')"
            sudo -n cmp -s "$t/rn/etc/funeos-kernel" "$dir/kgen/etc/funeos-kernel" || die "/etc/funeos-kernel differs from the build"
            ;;
        *)
            die "hook_kernel: no step $1"
            ;;
    esac
}
