declare -A dmg=([a50-1.02]=NW-A50_V1_02.dmg [a30-1.20]=NW-A30_V1_20.dmg [zx300-2.02]=NW-ZX300_V2_02.dmg [a40-1.10]=NW-A40_V1_10.exe)
declare -A sonykey=([a50-1.02]=nw-a50 [a30-1.20]=nw-a30 [zx300-2.02]=nw-zx300 [a40-1.10]=nw-a40)
stockfiles=$here/stockfiles.txt
kp=build/a30/kmod/${kpins##*/}
btmods=(bluetooth.ko rfcomm.ko hci_vhci.ko)
ourmods=(exfat.ko funeos-card.ko funeos-uac.ko funeos-ncm.ko funeos-swi.ko)
wifimods=(compat.ko cfg80211.ko mtk_wmt_wifi_soc.ko wlan_mt.ko)
package wifi || wifimods=()
mapfile -t oots < <(awk '$1 == "rebuilt" && NF == 4 {print $2}' "$kpins")
guarded=(optproc_for_boot.sh optproc_for_boot_1288.sh optproc_for_boot_1290.sh optproc_for_boot_1291.sh
    optproc_for_updater.sh optproc_for_updater_1288.sh optproc_for_updater_1290.sh optproc_for_updater_1291.sh
    sony_tovis_updater.sh cxd3778gf_ucom_fwupdate.sh cxd3778gf_ucom_fwerase.sh nfc_cxd225x_updater.sh)
blobs=('Sony_Tovis_*.bin' cxd3778gf_ucom_fw_00_16.bin cxd225x_firmware.bin cxd225x_config.txt)

a30_stockfiles() {
    awk -v b="$b" '(NF == 3 && b != "a40") || $4 == b {print $1, $2, $3}' "$stockfiles"
}

a30_pin() {
    local want
    want=$(awk -v i="$2" -v n="$3" '$1 == i && $2 == n {print $3, $4}' "$here/stock.txt")
    [[ -n $want ]] || die "build/a30/stock.txt has no $2 $3 row"
    [[ "$(stat -L -c %s "$1") $(sha256sum < "$1" | cut -c1-64)" == "$want" ]] ||
        die "$1 is not $2 $3 by build/a30/stock.txt (size and sha256 $want)"
}

a30_tool() {
    awk -v k="$1" '$1 == k {$1 = ""; print substr($0, 2)}' "$here/tools.txt"
}

a30_fetch() {
    [[ -f $2 ]] && echo "$3  $2" | sha256sum -c --status && return 0
    mkdir -p "$(dirname "$2")"
    curl -sSfL --retry 4 --connect-timeout 30 --max-time 1800 -o "$2.part" "$1" || die "$1 not fetched"
    echo "$3  $2.part" | sha256sum -c --status || { rm -f "$2.part"; die "sha256 mismatch for $1"; }
    mv "$2.part" "$2"
}

a30_tool_url() {
    local c=$HOME/.config/funeos/a30-tools.conf v
    [[ -f $c && ! -L $c && -O $c ]] ||
        die "no $c of this user: its '$1 <url>' line names the base URL of $1's sources"
    (((8#$(stat -c %a "$c") & 8#022) == 0)) || die "$c is group or world writable"
    v=$(awk -v k="$1" '$1 == k && NF == 2 {print $2; n++} END {exit n != 1}' "$c") ||
        die "$c holds no single '$1 <url>' line"
    [[ $v =~ ^https://[!-~]+$ ]] || die "$c: $1 $v is not an https URL"
    echo "$v"
}

a30_tools() {
    local ver url sha bin base= n s t
    read -r ver url sha <<< "$(a30_tool 7zip)"
    bin=$(a30_tool 7zzs)
    z=$cache/7zip-$ver/7zzs
    if [[ ! -f $z || $(sha256sum < "$z" | cut -c1-64) != "$bin" ]]; then
        a30_fetch "$url" "$cache/${url##*/}" "$sha"
        rm -rf "${cache:?}/7zip-$ver"
        mkdir -p "$cache/7zip-$ver"
        tar -C "$cache/7zip-$ver" -xJf "$cache/${url##*/}" 7zzs
        [[ $(sha256sum < "$z" | cut -c1-64) == "$bin" ]] || die "$z is not sha256 $bin"
    fi
    s=$( (a30_tool upgtool; cat "$here/upgtool/mg_ossl.c") | sha256sum | cut -c1-16)
    ut=$cache/upgtool-$s/upgtool
    if [[ ! -x $ut ]]; then
        t=$cache/upgtool-$s
        rm -rf "${t:?}"
        mkdir -p "$t"
        while read -r n sha; do
            if ! { [[ -f $cache/upgtool-src/$n ]] && echo "$sha  $cache/upgtool-src/$n" | sha256sum -c --status; }; then
                [[ -n $base ]] || base=$(a30_tool_url upgtool) || exit 1
                a30_fetch "$base/$n" "$cache/upgtool-src/$n" "$sha"
            fi
            cp "$cache/upgtool-src/$n" "$t/$n"
        done <<< "$(a30_tool upgtool)"
        cp "$here/upgtool/mg_ossl.c" "$t/mg_ossl.c"
        (cd "$t" && gcc -O2 -std=c99 -Wall -Wno-deprecated-declarations -o upgtool.part upgtool.c upg.c misc.c \
            keysig_search.c mg_ossl.c -lcrypto -lz -lpthread) > "$t/build.log" 2>&1 || die "upgtool build failed, $t/build.log"
        mv "$t/upgtool.part" "$ut"
    fi
    e2fs_host
}

a30_clear() {
    [[ ! -e $1 ]] || "${pm[@]}" unshare rm -rf "${1:?}" || die "$1 not removed"
}

a30_stamp() {
    (awk -v i="$1" '$1 == i' "$here/stock.txt"; cat "$here/tools.txt" "$here/upgtool/mg_ossl.c" "$here/sysimg.py") |
        sha256sum | cut -c1-64
}

a30_inputs() {
    local s p
    [[ -d $stock ]] || die "no stock dir $stock, link it to \$FUNEOS_STOCK_WORK/sony-a30"
    s=$(realpath -e "$stock")
    for p in "$u" "$dir" "$work/out"; do
        ! within "$p" "$s" || die "$p is, holds or is inside the stock dir $s"
        [[ $(realpath -m "$p") == "$p" ]] || die "$p is or sits under a link, write it by its own path"
    done
    for p in "$s" "$s"/*; do
        [[ $(realpath -e "$p") != */a30-backup && $(realpath -e "$p") != */a30-backup/* ]] ||
            die "the stock input $p is under an a30-backup dir"
    done
}

a30_exe_upg() {
    local f=$1 d=$2 id=$3 off size r= c i
    read -r off size < <(awk -v i="$id" '$1 == i && $2 == "payload" {print $3, $4}' "$here/stock.txt") || true
    [[ $off =~ ^[0-9]+$ && $size =~ ^[0-9]+$ ]] || die "build/a30/stock.txt has no $id payload row, want OFFSET SIZE"
    for ((i = 255; i >= 0; i--)); do
        printf -v c '\\%03o' "$i"
        r+=$c
    done
    "$z" e -so "$f" '[0]' > "$d/overlay.bin" 2> "$d/7z.log" ||
        die "7zzs did not extract the payload of $f, $d/7z.log"
    tail -c +$((off + 1)) "$d/overlay.bin" | tr '\000-\377' "$r" > "$d/payload.cab" ||
        die "the cab of $f did not decode at $off"
    [[ $(stat -c %s "$d/payload.cab") -ge $size ]] || die "the payload of $f is shorter than its $size byte cab"
    truncate -s "$size" "$d/payload.cab" || die "$d/payload.cab did not cut to $size bytes"
    "$z" e -so "$d/payload.cab" Data/Device/NW_WM_FW.UPG > "$d/NW_WM_FW.UPG" 2>> "$d/7z.log" ||
        die "7zzs did not extract NW_WM_FW.UPG from the payload of $f, $d/7z.log"
    rm -f "$d/overlay.bin" "$d/payload.cab"
}

a30_unpack() {
    local id d f p
    a30_inputs
    a30_tools
    for id in "${ups[@]}"; do
        d=$u/$id
        if [[ $(cat "$d/stamp" 2> /dev/null) == "$(a30_stamp "$id")" ]]; then
            echo "fw-$b: $id unpacked in $d"
            continue
        fi
        a30_clear "$d"
        mkdir -p "$d/part"
        f=$stock/${dmg[$id]}
        [[ -f $f ]] || die "no $f"
        a30_pin "$f" "$id" "${dmg[$id]}"
        if [[ ${dmg[$id]} == *.exe ]]; then
            a30_exe_upg "$f" "$d" "$id"
        else
            "$z" e -so "$f" "${dmg[$id]%.dmg}/.Data/Device/NW_WM_FW.UPG" > "$d/NW_WM_FW.UPG" 2> "$d/7z.log" ||
                die "7zzs did not extract NW_WM_FW.UPG from $f, $d/7z.log"
        fi
        a30_pin "$d/NW_WM_FW.UPG" "$id" NW_WM_FW.UPG
        "$ut" -e -m "${sonykey[$id]}" -z 6 -o "$d/part/" "$d/NW_WM_FW.UPG" > "$d/upgtool.log" 2>&1 ||
            die "upgtool did not decrypt $d/NW_WM_FW.UPG, $d/upgtool.log"
        grep -q 'Signature: .* Ok' <(sed 's/\x1b\[[0-9;]*m//g' "$d/upgtool.log") ||
            die "upgtool found no good signature on $d/NW_WM_FW.UPG, $d/upgtool.log"
        for p in 2 5 6; do
            a30_pin "$d/part/$p.bin" "$id" "$p.bin"
        done
        find "$d/part" -type f ! -name 2.bin ! -name 5.bin ! -name 6.bin -delete
        "${pm[@]}" unshare python3 -I "$here/sysimg.py" tree "$e2h/debugfs" "$d/part/6.bin" "$d/system" ||
            die "the system tree of $id did not unpack"
        a30_stamp "$id" > "$d/stamp"
        echo "fw-$b: unpacked $f to $d"
    done
}

a30_unpacked() {
    local id p
    a30_inputs
    for id in "${ups[@]}"; do
        [[ $(cat "$u/$id/stamp" 2> /dev/null) == "$(a30_stamp "$id")" ]] ||
            die "no unpack of $id for this stock.txt, tools.txt and sysimg.py in $u," \
                "run BOARD=$b build/a30/fw.sh unpack"
        for p in 2 5; do
            a30_pin "$u/$id/part/$p.bin" "$id" "$p.bin"
        done
    done
}

a30_kmod() {
    local s=()
    a30_unpacked
    ! package wifi || s=(wifi)
    FUNEOS_A30_KERNEL_OUT=$km FUNEOS_A30_KPINS=$kpins "$repo/build/a30/kmod/build.sh" "$u/$kern/part" "${s[@]}" ||
        die "build/a30/kmod/build.sh $u/$kern/part ${s[*]} with $kp failed"
}

a30_info() {
    local img=${1:-$upg}
    if (($# == 0)) && [[ $devroot == 1 ]]; then
        [[ -f $out/build.txt && -f $out/verified.txt ]] ||
            die "info: no $out/build.txt or verified.txt, run BOARD=$b build/a30/fw.sh all"
        echo "fw-$b: a dev root build, no ${upg##*/}"
        cat "$out/build.txt" "$out/verified.txt"
        return 0
    fi
    [[ -f $img ]] || die "info: no image $img"
    python3 -I "$here/upg.py" info "$img" || die "info: $img does not parse"
    echo "parts heads windows bootimg:bootimg tee:tee1,tee2 android:android"
}

a30_ramdisk_files() {
    python3 -I - "$here" "$1" "$2" <<'EOF' || die "no ramdisk files cut from $1"
import gzip, os, stat, sys
sys.path.insert(0, sys.argv[1])
import mkboot
b = mkboot.parse_boot(open(sys.argv[2], "rb").read())
ents, _ = mkboot.cpio_parse(gzip.decompress(mkboot.mtk_split(b["ramdisk"], b"ROOTFS")[1]))
os.makedirs(sys.argv[3], mode=0o700)
for e in ents[:-1]:
    name, mode = e["name"], e["f"][1]
    if name == "." or not stat.S_ISREG(mode):
        continue
    if name.startswith("/") or ".." in name.split("/"):
        sys.exit("ramdisk entry name %s" % name)
    p = os.path.join(sys.argv[3], name)
    os.makedirs(os.path.dirname(p), mode=0o700, exist_ok=True)
    with open(p, "wb") as f:
        f.write(e["data"])
    os.chmod(p, 0o755 if mode & 0o111 else 0o644)
EOF
}

stock_src() {
    local id=${1%%:*} p=${1#*:}
    [[ $1 == *:* && " ${ups[*]} " == *" $id "* ]] || die "build/a30/stockfiles.txt source $1, want <unpacked id>:<path>"
    case $p in
        ramdisk/*) echo "$dir/rd-$id/${p#ramdisk/}" ;;
        system/*) echo "$u/$id/$p" ;;
        *) die "build/a30/stockfiles.txt source $1, want a system/ or ramdisk/ path" ;;
    esac
}

hook_kernel() {
    local op=$1
    shift
    case $op in
        check)
            local f n m
            [[ -f $kpins ]] || die "no $kp"
            a30_unpacked
            for f in "${btmods[@]}" "${ourmods[@]}"; do
                [[ -f $km/modules/$f ]] || die "no $km/modules/$f, run BOARD=$b build/a30/fw.sh kmod"
            done
            for f in "${wifimods[@]}"; do
                [[ -f $km/wifi/modules/$f ]] || die "no $km/wifi/modules/$f, run BOARD=$b build/a30/fw.sh kmod"
            done
            for f in "${oots[@]}"; do
                [[ -f $km/rebuilt/$f && $(md5sum < "$km/stock/modules/$f" | cut -c1-32) == \
                    $(awk -v m="$f" '$1 == "module" && $2 == m {print $3}' "$kpins") ]] ||
                    die "no $km/rebuilt/$f or no Sony $f at its $kp md5, run BOARD=$b build/a30/fw.sh kmod"
            done
            [[ $(md5sum < "$km/stock/config" | cut -c1-32) == $(awk '$1 == "config" {print $3}' "$kpins") ]] ||
                die "no $km/stock/config of the $kern kernel, run BOARD=$b build/a30/fw.sh kmod"
            [[ $(cut -d' ' -f1 "$km/stock/.src" 2> /dev/null) == $(md5sum < "$kpins" | cut -c1-32) ]] ||
                die "the kmod stock stage did not run on this $kp, run BOARD=$b build/a30/fw.sh kmod"
            [[ -f $stockfiles ]] || die "no $stockfiles"
            n=$(awk '!(NF == 3 || (NF == 4 && ($4 == "a30" || $4 == "a40" || $4 == "a50"))) {print NR; exit}' "$stockfiles")
            [[ -z $n ]] || die "build/a30/stockfiles.txt line $n, want PATH SOURCE SHA256 or PATH link TARGET, and a30, a40 or a50 on a one board row"
            while read -r n m; do
                [[ -n $n ]] || continue
                [[ $n =~ ^[a-z][A-Za-z0-9._/+-]*$ && $n != */ && $n != *//* && $n != *..* ]] ||
                    die "build/a30/stockfiles.txt image path '$n', want a relative path"
            done < <(a30_stockfiles | awk '{print $1, $2}')
            [[ -z $(a30_stockfiles | awk '{print $1}' | sort | uniq -d) ]] || die "build/a30/stockfiles.txt names an image path twice for $b"
            ;;
        inputs)
            local kb
            [[ -f $bt/bin/funeos-stpbt ]] || die "no $bt/bin/funeos-stpbt, run BOARD=$b player/bt/build.sh"
            [[ -f $o/$arch/funeos-writer ]] || die "no $o/$arch/funeos-writer, run BOARD=$b player/build.sh $arch"
            kb=$(sed -n 's/^kGlBufKb=//p' "$o/board.facts")
            [[ $kb =~ ^[0-9]+$ ]] || die "$o/board.facts has no kGlBufKb"
            grep -qF "size=${kb}k,mode=0700 funeos-gl \"\$d\"" "$here/rootfs/etc/init.d/S10_a30_early" ||
                die "build/a30/rootfs/etc/init.d/S10_a30_early does not mount /dev/funeos-gl at kGlBufKb ${kb}k"
            ;;
        dirs) ;;
        files)
            local p s m f id rows
            "$here/ext4check.sh" || die "build/a30/ext4check.sh refuses build/a30/rootfs/etc/mke2fs.conf"
            rows=$(a30_stockfiles)
            for id in "${ups[@]}"; do
                grep -q " $id:ramdisk/" <<< "$rows" || continue
                rm -rf "${dir:?}/rd-$id"
                a30_ramdisk_files "$u/$id/part/2.bin" "$dir/rd-$id"
            done
            while read -r p s m; do
                if [[ $s == link ]]; then
                    link "$p" "$m"
                    continue
                fi
                f=$(stock_src "$s") || exit 1
                [[ -f $f && ! -L $f ]] || die "no $f, the source of $p in build/a30/stockfiles.txt"
                [[ $(sha256sum < "$f" | cut -c1-64) == "$m" ]] || die "$f is not sha256 $m, its build/a30/stockfiles.txt row"
                add "$([[ -x $f ]] && echo 755 || echo 644)" "$f" "$p" stock
            done <<< "$rows"
            add 644 "$here/licenses/aosp-libglibc_bridge.txt" usr/share/doc/funeos/licenses/aosp-libglibc_bridge.txt license
            add 644 "$here/licenses/aosp-libcutils-liblog.txt" usr/share/doc/funeos/licenses/aosp-libcutils-liblog.txt license
            add 755 "$bt/bin/funeos-stpbt" usr/libexec/funeos-bt/funeos-stpbt bt
            case $("$repo/build/lib/trait.sh" "$b" kBtCleared) in
                0) ;;
                1)
                    for f in "${btmods[@]}"; do
                        add 644 "$km/modules/$f" "usr/libexec/funeos-bt/$f" kmod
                    done
                    ;;
                *) die "no kBtCleared in the $b board facts" ;;
            esac
            for f in "${wifimods[@]}"; do
                add 644 "$km/wifi/modules/$f" "usr/libexec/funeos-wifi/$f" kmod
            done
            : > "$dir/oot.txt"
            for f in "${oots[@]}"; do
                if cmp -s "$km/rebuilt/$f" "$km/stock/modules/$f"; then
                    add 644 "$km/stock/modules/$f" "lib/modules/$f" stock
                    echo "$f sony $(md5sum < "$km/stock/modules/$f" | cut -c1-32)" >> "$dir/oot.txt"
                else
                    add 644 "$km/rebuilt/$f" "lib/modules/$f" kmod
                    echo "$f ours $(md5sum < "$km/rebuilt/$f" | cut -c1-32)" >> "$dir/oot.txt"
                fi
            done
            for f in "${ourmods[@]}"; do
                add 644 "$km/modules/$f" "lib/modules/$f" kmod
            done
            echo "$b" | text 644 etc/funeos/board
            [[ $devroot == 0 ]] || echo funeos-devroot-image | text 644 etc/funeos/devroot
            hook_kernel writer
            add 644 "$dir/recovery.img" usr/libexec/funeos-writer/recovery.img build
            sha256sum < "$dir/recovery.img" | cut -c1-64 | text 644 etc/funeos/writer
            ;;
        writer)
            hook_kernel boot "$dir/writer.files" "$dir/wrd" "$dir/writer.img" "$dir/recovery.img" "$dir/writer.log" \
                writer
            ;;
        ramdisk_rows)
            local f g=$dir/rdgen${1:+-$1}
            rm -rf "${g:?}"
            mkdir -p "$g/etc/funeos"
            echo "$b" > "$g/etc/funeos/board"
            if [[ ${1:-} == writer ]]; then
                add 755 "$repo/build/a30/early/writer" init a30
                add 755 "$o/$arch/funeos-writer" usr/bin/funeos-writer player
            else
                add 755 "$repo/build/a30/early/init" init a30
            fi
            add 644 "$repo/build/stage/rootfs/usr/libexec/funeos-stage.sh" usr/libexec/funeos-stage.sh stage
            add 644 "$g/etc/funeos/board" etc/funeos/board build
            add 644 "$repo/build/a30/rootfs/etc/mdev.conf" etc/mdev.conf a30
            [[ ${1:-} == writer || $devroot == 0 ]] ||
                add 644 "$repo/build/a30/early/devroot" usr/libexec/funeos-devroot.sh a30
            add 755 "$o/$arch/funeos-fbmsg" usr/bin/funeos-fbmsg player
            add 644 "$o/fonts/selawk.ttf" usr/share/funeos/fonts/selawk.ttf player
            add 644 "$o/fonts/OFL.txt" usr/share/funeos/fonts/OFL.txt player
            compgen -G "$o/licenses/*.txt" > /dev/null || die "no license texts in $o/licenses"
            for f in "$o/licenses"/*.txt; do
                add 644 "$f" "usr/share/doc/funeos/licenses/${f##*/}" license
            done
            ;;
        boot)
            local n name=ROOTFS
            [[ ${6:-} != writer ]] || name=RECOVERY
            stage_ramdisk "$1" "$2" "${@:6}"
            python3 "$repo/build/lib/cpio.py" write "$1" "$2" "$epoch" "$3" || die "${3##*/}: cpio.py write failed"
            python3 -I "$here/mkboot.py" own "$u/$kern/part/2.bin" "$3" "$4" "$name" > "$5" ||
                { cat "$5" >&2; die "mkboot.py own of ${4##*/} failed"; }
            n=$(stat -c %s "$4")
            (( n <= boot_max )) || die "${4##*/} $n bytes, over boot_max $boot_max"
            ;;
        pack)
            local rd=$dir/ramdisk.img n
            rm -f "$out/boot.img" "$out/tz.img" "$out/build.txt" "$out/sums.txt" "$out/verified.txt"
            hook_kernel check
            stage_inputs
            [[ -f $out/system.img ]] || die "no $out/system.img, run BOARD=$b build/a30/fw.sh rootfs"
            hook_kernel boot "$dir/ramdisk.files" "$dir/rd" "$rd" "$out/boot.img" "$dir/mkboot.log"
            n=$(stat -c %s "$out/boot.img")
            cp "$u/$tee/part/5.bin" "$out/tz.img"
            {
                sed 's/^/boot /' "$dir/mkboot.log"
                echo "root $([[ $devroot == 1 ]] && echo "dev, funeos-root on Sony's system" || echo "the stamped android partition")"
                echo "release $(hook_kernel name)"
                echo "ramdisk $(stat -c %s "$rd") bytes, $(wc -l < "$dir/ramdisk.files") entries"
                echo "tee $tee 5.bin"
                sed 's/^/module /' "$dir/oot.txt"
            } > "$out/build.txt"
            echo "fw-$b: packed $out, boot.img $n of $boot_max bytes:"
            sed "s/^/fw-$b:   /" "$out/build.txt"
            ;;
        ramdisk_check)
            local f p
            python3 -I "$here/mkboot.py" check "$u/$kern/part/2.bin" "$2" "$3" "$boot_max" "$4" ||
                die "${3##*/} check failed"
            python3 "$repo/build/lib/cpio.py" check "$1" "$3" "$epoch" 40 || die "${3##*/} ramdisk check failed"
            ! grep -qE '^\./(usr/bin/adbd|etc/init\.d/S05adb|usr/bin/funeos) ' "$1" ||
                die "the ${3##*/} ramdisk holds adbd, S05adb or the player"
            for f in init usr/libexec/funeos-stage.sh etc/funeos/board usr/bin/funeos-fbmsg usr/share/funeos/fonts/selawk.ttf; do
                grep -q "^\./$f f " "$1" || die "no /$f in the ${3##*/} ramdisk"
            done
            [[ $(awk '$1 == "./etc/mdev.conf" && $2 == "f" {print $5}' "$1") == "$repo/build/a30/rootfs/etc/mdev.conf" ]] ||
                die "the ${3##*/} ramdisk's etc/mdev.conf is not build/a30/rootfs/etc/mdev.conf, the rootfs's"
            f=$(awk '$1 == "./init" && $2 == "f" {print $5}' "$1")
            awk '$0 == "true > /dev/mdev.seq" && !h {s = NR} $0 == "echo /sbin/mdev > /proc/sys/kernel/hotplug" {h = NR}
                END {exit !(s && h)}' "$f" ||
                die "the ${3##*/} ramdisk's init sets /sbin/mdev as the hotplug helper with no empty /dev/mdev.seq made before it"
            p=$(python3 "$repo/build/lib/cpio.py" find "$3" "${guarded[@]}") || die "the ${3##*/} ramdisk not read"
            p=${p%%$'\n'*}
            [[ -z $p ]] || die "${p% *} in the ${3##*/} ramdisk names ${p##* }"
            ;;
        verify)
            local p
            [[ -f $out/boot.img && -f $out/tz.img && -f $out/build.txt && -f $dir/ramdisk.img ]] ||
                die "no $out/boot.img, tz.img or build.txt, run BOARD=$b build/a30/fw.sh pack"
            [[ -f $dir/recovery.img && -f $dir/writer.img && -f $dir/writer.files ]] ||
                die "no $dir/recovery.img, writer.img or writer.files, run BOARD=$b build/a30/fw.sh rootfs"
            rm -rf "${t:?}"
            mkdir -p "$t"
            hook_kernel ramdisk_check "$dir/ramdisk.files" "$dir/ramdisk.img" "$out/boot.img" ROOTFS
            [[ $(sha256sum < "$out/tz.img" | cut -c1-64) == $(awk -v i="$tee" '$1 == i && $2 == "5.bin" {print $4}' "$here/stock.txt") ]] ||
                die "tz.img is not $tee 5.bin"
            if [[ $devroot == 1 ]]; then
                grep -q '^\./usr/libexec/funeos-devroot\.sh f ' "$dir/ramdisk.files" || die "a dev root build with no dev root ramdisk"
            else
                p=$(python3 "$repo/build/lib/cpio.py" find "$out/boot.img" funeos-root) || die "the boot.img ramdisk not read"
                [[ -z $p ]] || die "${p%% *} in the boot.img ramdisk names the dev root funeos-root"
            fi
            echo "fw-$b: boot.img the $kern boot but ramdisk_size and id, its ramdisk our early stage" \
                "($([[ $devroot == 1 ]] && echo "dev root" || echo "the stamped android partition")), no adbd, S05adb," \
                "player, guarded script$([[ $devroot == 1 ]] || echo " or dev root"); tz.img $tee 5.bin"
            hook_kernel writer_check
            ;;
        writer_check)
            local f p w tc
            hook_kernel ramdisk_check "$dir/writer.files" "$dir/writer.img" "$dir/recovery.img" RECOVERY
            p=$(python3 "$repo/build/lib/cpio.py" find "$dir/recovery.img" funeos-root) ||
                die "the recovery.img ramdisk not read"
            [[ -z $p ]] || die "${p%% *} in the recovery.img ramdisk names the dev root funeos-root"
            [[ $(awk '$1 == "./init" && $2 == "f" {print $5}' "$dir/writer.files") == "$repo/build/a30/early/writer" ]] ||
                die "the recovery.img ramdisk's init is not build/a30/early/writer"
            w=$(awk '$1 == "./usr/bin/funeos-writer" && $2 == "f" {print $5}' "$dir/writer.files")
            [[ $w == "$o/$arch/funeos-writer" ]] || die "the recovery.img ramdisk holds no usr/bin/funeos-writer of $o/$arch"
            f=$(awk '$1 == "./usr/libexec/funeos-stage.sh" && $2 == "f" {print $5}' "$dir/writer.files")
            p=$(grep -hE '(^|[^A-Za-z0-9_-])(poweroff|reboot|halt)($|[^A-Za-z0-9_-])' "$repo/build/a30/early/writer" \
                "$f" || true)
            [[ $p == 'funeos-writer run; sync; poweroff -f' ]] ||
                die "the recovery.img ramdisk's scripts run a power command other than init's" \
                    "funeos-writer run; sync; poweroff -f"
            tc=$(trust_class "$o") || exit 1
            if [[ $tc == release ]]; then
                python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "$w" ||
                    die "the recovery.img ramdisk's funeos-writer carries a test key in a release build"
            else
                python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "$w" ||
                    die "the recovery.img ramdisk's funeos-writer lacks the firmware test key of a $tc build"
            fi
            echo "fw-$b: recovery.img the $kern boot but ramdisk_size and id, within boot_max $boot_max, its ramdisk" \
                "under a MediaTek header named RECOVERY, the writer: build/a30/early/writer as init, whose one power" \
                "command is its funeos-writer run; sync; poweroff -f, the $tc build's funeos-writer, no adbd, S05adb," \
                "player, dev root or guarded script"
            ;;
        name)
            echo "$(awk '$1 == "banner" {print $4}' "$kpins"), Sony $kern"
            ;;
        imglist)
            echo "$out/boot.img $out/tz.img $out/build.txt $out/verified.txt $dir/recovery.img"
            ;;
        *)
            die "hook_kernel: no step $op"
            ;;
    esac
}

upt_facts() {
    local class
    class=$(trust_class "$o") || exit 1
    seq=$(cat "$o/seq")
    ver=$(version_of "$o/$arch/funeos") || exit 1
    [[ $("$repo/build/sign/fwseq.sh" "$ver") == "$seq" ]] || die "$o/seq $seq is not the seq of version $ver"
    ((seq == 0)) || [[ $class == release ]] || die "seq $seq with a $class build"
    [[ -z $prev || -z $first ]] || die "FUNEOS_A30_FIRST and FUNEOS_A30_PREV both set: a first release has no previous ${upg##*/}"
    if ((seq > 0)) && [[ -z $prev ]]; then
        [[ $first == "$ver" ]] ||
            die "seq $seq with no FUNEOS_A30_PREV: set it to the previous release's ${upg##*/}, or FUNEOS_A30_FIRST=$ver for the first release"
        ! grep -q '^[^ ]* funeos ' "$here/heads-$b.txt" ||
            die "FUNEOS_A30_FIRST is set and build/a30/heads-$b.txt holds a funeos row: set FUNEOS_A30_PREV to the previous ${upg##*/}"
    fi
}

hook_pack() {
    local seq ver
    case $1 in
        upt)
            local f
            for f in boot.img tz.img system.img; do
                [[ -f $out/$f ]] || die "no $out/$f, run BOARD=$b build/a30/fw.sh rootfs and pack"
            done
            if [[ $devroot == 1 ]]; then
                rm -f "$upg"
                (cd "$out" && sha256sum boot.img tz.img system.img) > "$out/sums.txt"
                echo "fw-$b: no ${upg##*/} for a dev root build, its system.img would replace the system partition it binds"
                return 0
            fi
            upt_facts
            rm -f "$upg"
            python3 -I "$here/upg.py" pack "$magic" "$seq" "$out" "$upg" "$here/heads-$b.txt" "$ver" "${prev:--}" ||
                die "${upg##*/} not written"
            (cd "$out" && sha256sum boot.img tz.img system.img heads.txt windows.txt) > "$out/sums.txt"
            sed -i '/^upg /d' "$out/build.txt" 2> /dev/null || true
            echo "upg ${upg##*/} sha256 $(sha256sum < "$upg" | cut -c1-64) md5 $(md5sum < "$upg" | cut -c1-32)" >> "$out/build.txt"
            echo "fw-$b: $upg $(stat -c %s "$upg") bytes, seq $seq, version $ver, unsigned until build/sign/fw-sign.sh signs a tagged release"
            ;;
        verify)
            local m= n i k
            while read -r _ n i _; do
                k=$(awk -v n="$n" '$1 == "kas" && $2 == n {print $3}' "$here/installer.txt")
                [[ -n $k ]] || die "no kas row for set $n in build/a30/installer.txt"
                m+="${m:+,}{\"$n\",$((i)),\"$k\"}"
            done < <(awk '$1 == "set"' "$here/installer.txt")
            [[ -n $m && $(sed -n 's/^trait kNvpSets //p' "$repo/player/board/values-$b.txt") == "{$m}" ]] ||
                die "kNvpSets of player/board/values-$b.txt is not the set and kas rows of build/a30/installer.txt"
            [[ $(sed -n 's/^trait kNvpSet "\(.*\)"$/\1/p' "$repo/player/board/values-$b.txt") == "$b" ]] ||
                die "kNvpSet of player/board/values-$b.txt is not $b"
            if [[ $devroot == 1 ]]; then
                [[ ! -e $upg && -f $out/sums.txt ]] || die "$upg beside a dev root build, or no $out/sums.txt"
                (cd "$out" && sha256sum -c --quiet sums.txt) || die "$out/sums.txt does not match the images"
                return 0
            fi
            [[ -f $upg && -f $out/sums.txt ]] || die "no $upg or its sums, run BOARD=$b build/a30/fw.sh upt"
            (cd "$out" && sha256sum -c --quiet sums.txt) || die "$out/sums.txt does not match the images"
            grep -qxF "upg ${upg##*/} sha256 $(sha256sum < "$upg" | cut -c1-64) md5 $(md5sum < "$upg" | cut -c1-32)" "$out/build.txt" ||
                die "$out/build.txt has no line for these ${upg##*/} bytes"
            upt_facts
            python3 -I "$here/upg.py" check "$magic" "$seq" "$out" "$upg" "$here/heads-$b.txt" "$ver" "${prev:--}" \
                "$sony=$u/$sony/part" || die "${upg##*/} check failed"
            python3 -I "$here/table.py" "$here" "$b" || die "build/a30/installer.txt does not check against build/a30/heads-$b.txt"
            ;;
        summary)
            (cd "$out" && sha256sum -c --quiet sums.txt && cp sums.txt verified.txt.tmp && mv -f verified.txt.tmp verified.txt) ||
                die "verified.txt not written"
            echo "fw-$b: verified.txt, the images of ${upg##*/}:"
            sed "s/^/fw-$b:   /" "$out/verified.txt"
            ;;
        imglist)
            [[ $devroot == 1 ]] || echo "$upg"
            ;;
    esac
}

hook_verify_extra() {
    local g v l lb p s m n f h lw lg wid did bad ct cz wr j wm wj= cm= rc jl
    [[ $(cat "$t/rn/etc/funeos/board") == "$b" && $(cat "$t/rn/etc/funeos/trust") == "$(trust_class "$o")" &&
        $(cat "$t/rn/etc/funeos/testkey") == "$(testkey_mark "$o")" ]] ||
        die "etc/funeos board, trust and testkey are not $b and the player build's class and marker"
    if [[ $devroot == 1 ]]; then
        [[ -f $t/rn/etc/funeos/devroot && ! -L $t/rn/etc/funeos/devroot &&
            $(cat "$t/rn/etc/funeos/devroot") == funeos-devroot-image ]] ||
            die "a dev root build with no etc/funeos/devroot mark"
    else
        [[ ! -e $t/rn/etc/funeos/devroot && ! -L $t/rn/etc/funeos/devroot ]] ||
            die "etc/funeos/devroot in a build with no dev root"
        rc=0
        p=$(grep -rlF -D skip -- funeos-devroot-image "$t/rn") || rc=$?
        ((rc <= 1)) || die "the dev root mark scan of $t/rn failed, grep rc $rc${p:+, and ${p%%$'\n'*} holds the mark}"
        [[ -z $p ]] || die "${p%%$'\n'*} holds the dev root mark in a build with no dev root"
    fi
    f=$t/rn/usr/libexec/funeos-writer/recovery.img
    [[ -f $f && ! -L $f ]] && cmp -s "$f" "$dir/recovery.img" ||
        die "usr/libexec/funeos-writer/recovery.img in the image is not the build's $dir/recovery.img"
    n=$(stat -c %s "$f")
    ((n > 0 && n <= boot_max)) || die "usr/libexec/funeos-writer/recovery.img $n bytes, want 1 to boot_max $boot_max"
    [[ -f $t/rn/etc/funeos/writer && ! -L $t/rn/etc/funeos/writer &&
        $(cat "$t/rn/etc/funeos/writer") == "$(sha256sum < "$f" | cut -c1-64)" ]] ||
        die "etc/funeos/writer in the image is not the sha256 of usr/libexec/funeos-writer/recovery.img"
    l=$(sed -n 's/^trait kCodecLoader "\(.*\)"$/\1/p' "$repo/player/board/values-a30.txt")
    [[ $l == /etc/funeos/* && -f $t/rn$l && ! -L $t/rn$l && ! -s $t/rn$l ]] &&
        cmp -s "$t/rn$l" "$repo/build/a30/rootfs$l" || die "the a30 kCodecLoader mark ${l:-unread} is not an empty file of the a30 overlay in the image"
    lb=$(sed -n 's/^trait kCodecLoader "\(.*\)"$/\1/p' "$repo/player/board/values-$b.txt")
    [[ -z $lb || $lb == "$l" ]] || die "kCodecLoader $lb of $b is not the a30 overlay's mark $l"
    [[ -L $t/rn/system/lib/modules && $(readlink "$t/rn/system/lib/modules") == /lib/modules ]] ||
        die "system/lib/modules is not a link to /lib/modules"
    for p in etc/firmware:/system/etc/firmware etc/resolv.conf:/run/resolv.conf; do
        [[ -L $t/rn/${p%%:*} && $(readlink "$t/rn/${p%%:*}") == "${p#*:}" ]] || die "${p%%:*} is not a link to ${p#*:}"
    done
    if package wifi; then
        for f in "${wifimods[@]}"; do
            cmp -s "$t/rn/usr/libexec/funeos-wifi/$f" "$km/wifi/modules/$f" ||
                die "usr/libexec/funeos-wifi/$f in the image is not the build's $km/wifi/modules/$f"
            [[ ! -e $t/rn/lib/modules/$f && ! -L $t/rn/lib/modules/$f ]] ||
                die "lib/modules/$f is in the image, where wmt_loader gives it one try at S11"
        done
        m=$(awk '$1 == "order" {$1 = ""; print substr($0, 2)}' "$here/kmod/wifi.txt")
        h=$(sed -n 's/^mtmods="\(.*\)"$/\1/p' "$t/rn/usr/libexec/funeos-wifi/funeos-wifi")
        [[ -n $m && $m == "${wifimods[*]}" && -n $h && $m == "${h// /.ko }.ko" ]] ||
            die "build/a30/kmod/wifi.txt order '$m', hooks.sh wifimods '${wifimods[*]}' and the helper's mtmods '$h' differ"
    else
        [[ ! -e $t/rn/usr/libexec/funeos-wifi && ! -e $t/rn/usr/sbin/wpa_supplicant ]] ||
            die "usr/libexec/funeos-wifi or usr/sbin/wpa_supplicant in a $b image with no wifi package"
    fi
    for p in usr/bin/adbon sbin/usb_adb_enable.sh dev/usb-ffs; do
        [[ ! -e $t/rn/$p && ! -L $t/rn/$p ]] || die "$p is in the image, the a30's adb is funeos-adb on the android_usb gadget"
    done
    cmp -s "$t/rn/etc/init.d/S05adb" "$repo/build/a30/rootfs/etc/init.d/S05adb" ||
        die "etc/init.d/S05adb is not build/a30/rootfs's"
    cmp -s "$t/rn/etc/mdev.conf" "$repo/build/a30/rootfs/etc/mdev.conf" || die "etc/mdev.conf is not build/a30/rootfs's"
    g=$("$repo/build/lib/trait.sh" "$b" kGlId)
    [[ -n $g ]] && grep -qx "gl:x:$g:$g:gl:/:/bin/false" "$t/rn/etc/passwd" && grep -qx "gl:x:$g:" "$t/rn/etc/group" ||
        die "etc/passwd and etc/group hold no gl at kGlId ${g:-unread}"
    did=$("$repo/build/lib/trait.sh" "$b" kDhcpId)
    [[ $did =~ ^[1-9][0-9]*$ ]] && grep -qx "dhcp:x:$did:$did:dhcp:/:/bin/false" "$t/rn/etc/passwd" &&
        grep -qx "dhcp:x:$did:" "$t/rn/etc/group" ||
        die "etc/passwd and etc/group hold no dhcp at kDhcpId ${did:-unread}"
    grep -qx -- '-rwxr-xr-x 0/0 ./usr/bin/funeos-gl' "$t/list" || die "usr/bin/funeos-gl is not 0:0 755"
    if package web; then
        wid=$("$repo/build/lib/trait.sh" "$b" kWebId)
        [[ $wid =~ ^[1-9][0-9]*$ ]] && grep -qx "web:x:$wid:$wid:web:/:/bin/false" "$t/rn/etc/passwd" &&
            grep -qx "web:x:$wid:" "$t/rn/etc/group" ||
            die "etc/passwd and etc/group hold no web at kWebId ${wid:-unread}"
        grep -qx -- '-rwxr-xr-x 0/0 ./usr/libexec/funeos-web/funeos-web' "$t/list" ||
            die "usr/libexec/funeos-web/funeos-web is not 0:0 755"
        wr=$("$repo/build/lib/trait.sh" "$b" kWebRoot) && [[ $wr == /?* ]] || die "no kWebRoot in the $b board facts"
        if [[ /usr/libexec/funeos-web/funeos-web == "$wr/funeos-web" ]]; then
            j=${wr//./\\.}
            wm="drwxr-xr-x 0/0 \.$j|-rwxr-xr-x 0/0 \.$j/funeos-web|drwxr-xr-x 0/0 \.$j/(web|fonts)(/[^/]+)*"
            wm+="|-rw-r--r-- 0/0 \.$j/(web|fonts)/[^/]+(/[^/]+)*"
            rc=0
            jl=$(grep -E -- " \.$j(/|$)" "$t/list") || rc=$?
            ((rc == 0)) || die "the $wr jail rows of $t/list were not read, grep rc $rc"
            rc=0
            bad=$(grep -vxE -- "$wm" <<< "$jl") || rc=$?
            ((rc <= 1)) || die "the $wr jail scan of $t/list failed, grep rc $rc"
            [[ -z $bad ]] || die "$wr holds ${bad%%$'\n'*}, beyond the helper, web/ and fonts/ at 0:0 755 and 644"
            [[ -f $t/rn$wr/web/manifest && ! -L $t/rn$wr/web/manifest ]] || die "no web/manifest under $wr in the image"
            wj=", its jail $wr checked whole"
            while read -r _ _ n h p; do
                f=$t/rn$wr/$p
                [[ -f $f && ! -L $f && $(stat -c %s "$f") == "$n" && $(sha256sum < "$f" | cut -c1-64) == "$h" ]] ||
                    die "web/manifest row $p is not a regular file of $n bytes and its sha256 under $wr in the image"
            done < "$t/rn$wr/web/manifest"
        fi
    else
        [[ ! -e $t/rn/usr/libexec/funeos-web && ! -e $t/rn/usr/share/funeos/web ]] ||
            die "usr/libexec/funeos-web or usr/share/funeos/web in a $b image with no web package"
    fi
    v=$("$repo/build/lib/trait.sh" "$b" kGlVersion)
    p=$("$repo/build/lib/trait.sh" "$b" kGlLibDir)
    [[ -n $v && -n $p && $(md5sum < "$t/rn$p/libMali_linux.so" | cut -c1-32) == "$v" ]] ||
        die "$p/libMali_linux.so in the image is not md5 kGlVersion ${v:-unread}"
    while read -r p s m; do
        [[ $s == link ]] && continue
        [[ $(sha256sum < "$t/rn/$p" | cut -c1-64) == "$m" ]] || die "$p in the image is not sha256 $m, its build/a30/stockfiles.txt row"
    done < <(a30_stockfiles)
    ct=$(sed -n 's/^trait kCodecTables .*{"\([^"]*\)","[^"]*\/ovt",[0-9]*}.*$/\1/p' "$repo/player/board/values-$b.txt")
    cz=$("$repo/build/lib/trait.sh" "$b" kCodecPorts | tr ',' '\n' | sed -n 's/^ovt://p')
    [[ $cz =~ ^[0-9]+$ ]] || die "no ovt size in the kCodecPorts of $b"
    [[ $ct == /system/usr/share/audio_dac/*.tbl && -f $t/rn$ct && ! -L $t/rn$ct && $(stat -c %s "$t/rn$ct") == "$cz" ]] ||
        die "${ct:-no path}, the ovt table of kCodecTables, is not a regular file of $cz bytes in the image's system/usr/share/audio_dac"
    cm=" $ct at $cz bytes as the ovt table,"
    for f in "${oots[@]}"; do
        read -r p s m < <(awk -v n="$f" '$1 == n' "$dir/oot.txt") || true
        h=$(md5sum < "$t/rn/lib/modules/$f" | cut -c1-32)
        if [[ $s == sony ]]; then
            [[ $h == "$m" && $h == $(awk -v k="$f" '$1 == "module" && $2 == k {print $3}' "$kpins") ]] &&
                cmp -s "$t/rn/lib/modules/$f" "$km/rebuilt/$f" ||
                die "lib/modules/$f in the image is not Sony's $f at its $kp md5 and equal to its rebuild"
        else
            [[ $s == ours && $h == "$m" && $h == $(md5sum < "$km/rebuilt/$f" | cut -c1-32) ]] &&
                ! cmp -s "$km/rebuilt/$f" "$km/stock/modules/$f" ||
                die "lib/modules/$f in the image is not the rebuild of $f where it differs from Sony's"
        fi
    done
    for f in "${ourmods[@]}"; do
        cmp -s "$t/rn/lib/modules/$f" "$km/modules/$f" ||
            die "lib/modules/$f in the image is not the build's $km/modules/$f"
    done
    for f in "${guarded[@]}" "${blobs[@]}"; do
        p=$(find "$t/rn" -name "$f" -printf '/%P\n')
        [[ -z $p ]] || die "${p%%$'\n'*} is in the image"
    done
    for f in "${guarded[@]}"; do
        rc=0
        p=$(grep -rlIF -D skip -- "$f" "$t/rn") || rc=$?
        ((rc <= 1)) || die "the scan of $t/rn for $f failed, grep rc $rc${p:+, and ${p%%$'\n'*} names it}"
        [[ -z $p ]] || die "${p%%$'\n'*} names $f"
    done
    bad=$(python3 - "$t/rn" "$("$repo/build/lib/trait.sh" "$b" kGlLibDir)" <<'EOF'
import os, re, subprocess, sys
root, gldir = sys.argv[1], sys.argv[2].strip("/")
base = ["lib/arm-linux-gnueabihf", "usr/lib/arm-linux-gnueabihf", "lib", "usr/lib"]


def inside(p):
    q = os.path.realpath(os.path.join(root, p))
    return q if q == os.path.realpath(root) or q.startswith(os.path.realpath(root) + os.sep) else None


def read(p):
    r = subprocess.run(["readelf", "-W", "-d", "-l", "-V", p], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"readelf {p}: rc {r.returncode}: {r.stderr.strip()}")
    need, run, interp, defs, wants, part, cur = [], [], None, set(), [], None, None
    for line in r.stdout.splitlines():
        m = re.search(r"\(NEEDED\).*\[(.*)\]", line)
        if m:
            need.append(m.group(1))
        m = re.search(r"\((RUNPATH|RPATH)\).*\[(.*)\]", line)
        if m:
            run += m.group(2).split(":")
        m = re.search(r"Requesting program interpreter: (.*)\]", line)
        if m:
            interp = m.group(1)
        if line.startswith("Version definition section"):
            part = "d"
        elif line.startswith("Version needs section"):
            part = "n"
        elif line.startswith("Version symbols section") or not line.strip():
            part = None if line.startswith("Version symbols") else part
        if part == "d" and "Rev:" in line:
            m = re.search(r"Name: (\S+)", line)
            if m:
                defs.add(m.group(1))
        elif part == "n":
            m = re.search(r"File: (\S+)", line)
            if m:
                cur = m.group(1)
            m = re.search(r"Name: (\S+)\s+Flags", line)
            if m and cur:
                wants.append((cur, m.group(1)))
    return need, run, interp, defs, wants


bad, info = [], {}


def load(entry, env):
    seen, order = {}, [entry]
    while order:
        rel = order.pop(0)
        if rel not in info:
            info[rel] = read(os.path.join(root, rel))
        need, run, interp, defs, wants = info[rel]
        for n in need:
            if n in seen:
                continue
            dirs = [d.replace("$ORIGIN", os.path.dirname(rel)) for d in run] + env + base
            if n == "ld-linux-armhf.so.3":
                dirs = ["lib"]
            hit = next((inside(os.path.join(d, n)) for d in dirs if inside(os.path.join(d, n)) and
                        os.path.isfile(inside(os.path.join(d, n)))), None)
            if hit is None:
                bad.append(f"{entry}: {rel} needs {n}, found in none of {' '.join(dirs)}")
                seen[n] = None
                continue
            seen[n] = os.path.relpath(hit, os.path.realpath(root))
            order.append(seen[n])
    for rel in list(dict.fromkeys([entry] + [v for v in seen.values() if v])):
        for f, name in info[rel][4]:
            got = seen.get(f)
            if got and name not in info[got][3]:
                bad.append(f"{entry}: {rel} wants {name} of {f}, which {got} does not define")


for top, dirs, files in os.walk(root):
    for n in files:
        full = os.path.join(top, n)
        rel = os.path.relpath(full, root)
        if os.path.islink(full) or not os.path.isfile(full):
            continue
        with open(full, "rb") as f:
            h = f.read(18)
        if h[:4] != b"\x7fELF" or h[16] not in (2, 3):
            continue
        info[rel] = read(full)
        need, run, interp = info[rel][:3]
        if interp is None and not need:
            continue
        if interp is not None and interp != "/lib/ld-linux-armhf.so.3":
            bad.append(f"{rel}: interpreter {interp}, want /lib/ld-linux-armhf.so.3")
        env = [gldir] if rel in ("usr/bin/funeos-gl", gldir + "/libMali_linux.so") else \
            ["system/lib"] if rel.startswith("system/") else []
        load(rel, env)
for b in dict.fromkeys(bad):
    print(b)
EOF
    ) || die "the NEEDED walk of system.img did not run"
    [[ -z $bad ]] || { echo "$bad" | head -20 >&2; die "a dynamic ELF in system.img needs a library or version the image does not hold"; }
    lw=$(awk '$1 == "load" {print $2, $3}' "$kpins")
    lg=$(
        grep -o -E 'lib/modules/[A-Za-z0-9_.-]+\.ko' "$t/rn/etc/init.d/S10_a30_early" | sed 's|.*/||; s|$| S10_a30_early|'
        awk '$1 == "load" && $3 == "wmt_loader" {print $2, $3}' "$kpins"
        grep -o -E 'lib/modules/[A-Za-z0-9_.-]+\.ko' "$t/rn/etc/init.d/S12_a30_mods" | sed 's|.*/||; s|$| S12_a30_mods|'
        sed -nE 's/^[[:space:]]*for m in ([a-z0-9_. ]+\.ko); do$/\1/p' "$t/rn/usr/libexec/funeos-bt/funeos-bt" |
            tr ' ' '\n' | sed 's/$/ funeos-bt/'
    )
    [[ -n $lw && $lg == "$lw" ]] || die "$kp load rows ($(paste -sd, <<< "$lw"))" \
        "are not the image's insmod order ($(paste -sd, <<< "$lg"))"
    n=$(a30_stockfiles | awk '$2 != "link" {n++} END {print n + 0}')
    echo "fw-$b: board $b, trust $(cat "$t/rn/etc/funeos/trust"), marker $(cat "$t/rn/etc/funeos/testkey")," \
        "$([[ $devroot == 1 ]] && echo "the dev root mark" || echo "no dev root mark"), the build's recovery.img in" \
        "usr/libexec/funeos-writer within boot_max and its sha256 in etc/funeos/writer, kCodecLoader" \
        "${lb:-unset}, the mark $l empty, system/lib/modules a link to /lib/modules, etc/firmware a link to" \
        "/system/etc/firmware, etc/resolv.conf a link to /run/resolv.conf," \
        "$(package wifi && echo "${wifimods[*]} the build's in usr/libexec/funeos-wifi in the order of kmod/wifi.txt and the helper's mtmods, none in lib/modules" ||
            echo "no Wi-Fi helper, modules or wpa_supplicant")," \
        "S05adb the a30's with no adbon, usb_adb_enable.sh or usb-ffs," \
        "gl at $g, dhcp at $did, usr/bin/funeos-gl 0:0 755," \
        "$(package web && echo "web at $wid, usr/libexec/funeos-web/funeos-web 0:0 755$wj" || echo "no web helper or pages")," \
        "libMali_linux.so md5 $v, $n stock files at their build/a30/stockfiles.txt" \
        "sha256,$cm" \
        "$(awk '{print $1, $2}' "$dir/oot.txt" | paste -sd, | sed 's/,/, /g') as oot.txt names," \
        "the build's ${ourmods[*]} in lib/modules," \
        "the $kp load rows the insmod order of S10, wmt_loader, S12 and funeos-bt," \
        "no guarded script or firmware, every NEEDED and version of every dynamic ELF found in the image" \
        "(funeos-gl and libMali with LD_LIBRARY_PATH $("$repo/build/lib/trait.sh" "$b" kGlLibDir), the system/ files" \
        "with /system/lib)"
}
