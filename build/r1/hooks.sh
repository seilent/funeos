panel_gone() {
    [[ -z $x ]] || rm -rf "${x:?}"
    [[ -z $t ]] || rm -f "${t:?}"
    die "$@"
}

hook_panel() {
    local c=${FUNEOS_CACHE:-$HOME/.cache/funeos}/hiby-r1-v2 name url sum file want m x='' t=''
    read -r name url sum file want <<< "$(conf panel)"
    [[ -n $want ]] || die "$recipe panel is not NAME URL SHA256 FILE SHA256"
    m=$c/${file##*/}
    case $1 in
        want)
            echo "$file $want"
            ;;
        path)
            mkdir -p "$c" || die "$c not made"
            [[ -O $c && ! -L $c ]] || die "$c is not a dir of $(id -un)"
            (( (8#$(stat -c %a "$c") & 8#022) == 0 )) || die "$c is group or world writable"
            if ! echo "$want  $m" | sha256sum -c --status 2> /dev/null; then
                if ! echo "$sum  $c/$name" | sha256sum -c --status 2> /dev/null; then
                    t=$(mktemp "$c/$name.XXXXXX") || die "no temp file in $c"
                    curl -sSfL --proto =https --connect-timeout 30 --max-time 900 --retry 5 -o "$t" "$url" ||
                        panel_gone "$url not fetched"
                    echo "$sum  $t" | sha256sum -c --status || panel_gone "sha256 mismatch for $url"
                    mv "$t" "$c/$name" || panel_gone "$c/$name not written"
                    t=
                fi
                x=$(mktemp -d "$c/x.XXXXXX") || die "no temp dir in $c"
                bsdtar -xf "$c/$name" -C "$x" ota_v0 || panel_gone "$c/$name not unpacked"
                chmod -R u+w "$x" || panel_gone "$x not made writable"
                (walk "$x/ota_v0" rootfs.squashfs "$x/rootfs.squashfs" > /dev/null) ||
                    panel_gone "rootfs.squashfs of $c/$name not joined"
                unsquashfs -q -n -d "$x/r" "$x/rootfs.squashfs" "$file" > /dev/null || panel_gone "no $file in $c/$name"
                t=$(mktemp "$m.XXXXXX") || panel_gone "no temp file in $c"
                cp "$x/r/$file" "$t" || panel_gone "$t not written"
                rm -rf "${x:?}"
                x=
                echo "$want  $t" | sha256sum -c --status || panel_gone "$file of $name is not sha256 $want"
                mv "$t" "$m" || panel_gone "$m not written"
                t=
            fi
            [[ $(hook_kernel vermagic "$m") == "$(hook_kernel vermagic "$u/rootfs/$file")" ]] ||
                die "$file of $name vermagic is not the stock R1 module's"
            echo "$m"
            ;;
        *)
            die "hook_panel: no step $1"
            ;;
    esac
}

hook_kernel() {
    local table=$repo/kernel/boards/r1/modules.tsv load want have f set module vendor file src from g x h size opt
    load=$(conf kernel | awk '{print $2}')
    case $1 in
        ximage)
            echo "$kernel/xImage"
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
            size=$(stat -L -c %s "$x")
            [[ ${h:0:8} == 27051956 ]] || die "$x is not a uImage"
            (( 16#${h:24:8} + 64 == size )) || die "$x uImage data size $((16#${h:24:8})), file $size bytes"
            [[ ${h:32:8} == "$load" && ${h:40:8} == "$load" ]] || die "$x load ${h:32:8} entry ${h:40:8}, want $load"
            (( size <= ximax )) || die "$x $size bytes, the R1 limit is $ximax"
            ;;
        check)
            want=$(head -n 1 "$u/rootfs/module_driver/lcd_lg35583.sh")
            [[ $want == "insmod lcd_lg35583.ko "* &&
                $(grep -cF "$want" "$repo/build/r1/rootfs/module_driver/lcd_lg35583.sh") == 1 ]] ||
                die "build/r1/rootfs/module_driver/lcd_lg35583.sh does not load the panel as the stock lcd_lg35583.sh"
            want=$(head -n 1 "$u/rootfs/module_driver/axp2101.sh" | sed 's/ *$//')
            have=$(grep '^insmod axp2101.ko ' "$repo/build/r1/rootfs/module_driver/axp2101.sh" |
                sed 's/\$v/1200000/g; s/\$bv/2800000/g')
            [[ $want == "insmod axp2101.ko "* && $have == "$want" &&
                $(grep -c . "$u/rootfs/module_driver/axp2101.sh") == 1 ]] ||
                die "build/r1/rootfs/module_driver/axp2101.sh at DCDC4 1200000 is not the stock axp2101.sh line"
            [[ -z ${FUNEOS_R1_XIMAGE+x} ]] || die "FUNEOS_R1_XIMAGE is no option, the image takes the xImage of \$FUNEOS_R1_KERNEL"
            [[ -z $codec || $codec == dev ]] || die "FUNEOS_R1_CODEC '$codec', want dev or nothing"
            [[ -f $(hook_kernel ximage) ]] || die "no $(hook_kernel ximage), run kernel/build.sh all"
            hook_kernel image "$(hook_kernel ximage)"
            [[ ,$ksets, == *,kernel,* ]] || die "FUNEOS_R1_SETS '$ksets' has no kernel set"
            [[ ,$ksets, != *,cpufreq,* || ${FUNEOS_R1_CPUFREQ:-} == 1 ]] ||
                die "FUNEOS_R1_SETS '$ksets' has the cpufreq set, which hung the R1 (FUNEOS_R1_CPUFREQ=1 to pack it anyway)"
            [[ ,$ksets, == *,touch,* ]] ||
                die "FUNEOS_R1_SETS '$ksets' has no touch set, the player maps touch by our cst8xx_touch absinfo"
            for f in etc/init.d/S21mount_ubifs:4b52acacb89452b916bc81b94420e8b9 usr/bin/mount_ubifs.sh:d6fc73f39cb43dac2b477bc214817bc5; do
                have=$(md5sum < "$u/rootfs/${f%%:*}" | cut -c1-32)
                [[ $have == "${f#*:}" ]] || die "stock ${f%%:*} md5 $have, the kernel set is built for ${f#*:}"
            done
            [[ -f $kernel/report.txt && -f $kernel/r1/report.txt ]] ||
                die "no report.txt or r1/report.txt in $kernel, run kernel/build.sh all"
            want=$("$repo/kernel/build.sh" hash)
            for f in report.txt r1/report.txt; do
                have=$(awk '$1 == "tree" {print $2}' "$kernel/$f")
                [[ $have == "$want" ]] || die "kernel $kernel/$f built from kernel/ tree $have, this tree is $want"
            done
            want=$(awk '$1 == "xImage" {print $3}' "$kernel/report.txt")
            have=$(md5sum < "$kernel/xImage" | cut -c1-32)
            [[ $have == "$want" ]] || die "kernel $kernel xImage md5 $have, report.txt has $want"
            [[ -f $kernel/ktext.sum ]] || die "no $kernel/ktext.sum, run kernel/build.sh all"
            want=$(awk '$1 == "ktext" {print $2}' "$kernel/report.txt")
            have=$(md5sum < "$kernel/ktext.sum" | cut -c1-32)
            [[ -n $want && $have == "$want" ]] || die "kernel $kernel ktext.sum md5 $have, report.txt has '$want'"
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
        prep)
            ;;
        files)
            g=$dir/kgen
            rm -rf "$g"
            while IFS=$'\t' read -r set module vendor file src; do
                case $src in
                    out:*) from=$kernel/${src#out:} ;;
                    kernel/*) from=$repo/$src ;;
                    *) die "$table $file: source $src" ;;
                esac
                [[ $codec == dev && $module == codec_cs43131 ]] && from=${from%/*}/dev/${from##*/}
                [[ -f $from ]] || die "$table $file: no $from"
                install -D -m "$( [[ -x $from ]] && echo 775 || echo 664)" "$from" "$g/$file"
            done < <(ksets_rows "$table" "$ksets")
            install -D -m 644 "$kernel/ktext.sum" "$g/usr/lib/funeos/ktext.sum"
            from=$(hook_panel path)
            read -r file h <<< "$(hook_panel want)"
            install -D -m 664 "$from" "$g/$file"
            echo "$h  $g/$file" | sha256sum -c --status || die "$g/$file is not sha256 $h"
            mkdir -p "$g/etc"
            {
                awk '$1 == "tree"' "$kernel/report.txt"
                awk '$1 == "uname"' "$kernel/report.txt"
                echo "xImage $(md5sum < "$kernel/xImage" | cut -c1-32)"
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
            echo "kernel $kernel"
            ;;
        sets)
            have=$(awk '$1 == "sets" {$1 = ""; print substr($0, 2)}' "$dir/kgen/etc/funeos-kernel" 2> /dev/null | tr ' ' ,)
            [[ $have == "$ksets" ]] || die "$out packed with sets '$have', FUNEOS_R1_SETS gives '$ksets'"
            ;;
        as)
            echo "$(hook_kernel ximage) ($(md5sum < "$2" | cut -c1-8)), load and entry 0x$load"
            ;;
        verify)
            for opt in DEVTMPFS DEVTMPFS_MOUNT; do
                grep -qsx "CONFIG_$opt=y" "$kernel/config" ||
                    die "/dev as the kernel's devtmpfs needs CONFIG_$opt=y, $kernel/config does not have it"
            done
            sudo -n cmp -s "$t/rn/etc/funeos-kernel" "$dir/kgen/etc/funeos-kernel" || die "/etc/funeos-kernel differs from the build"
            read -r file want <<< "$(hook_panel want)"
            have=$(sudo -n sha256sum < "$t/rn/$file" | cut -c1-64)
            [[ $have == "$want" ]] || die "$file sha256 $have, the panel line of $recipe has $want"
            echo "fw-r1: sets $ksets, open modules $(ksets_rows "$table" "$ksets" | awk -F'\t' '$2 != "-" {print $2}' | paste -sd ' ')"
            ;;
        *)
            die "hook_kernel: no step $1"
            ;;
    esac
}
