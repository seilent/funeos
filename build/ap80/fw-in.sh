#!/usr/bin/env bash
set -euo pipefail

src=/src
repo=$src
b=ap80
ovl=/work/overlay
leb=126976
max_lebs=480
fsck_dir=/usr/lib/funeos/fsck
web_dir=/usr/libexec/funeos-web
declare -A stage_names=([UBOOT.BIN]=uboot.bin [VERSION.TXT]=version.txt [_GITIGNO.]=.gitignore)

die() {
    echo "fw: $*" >&2
    exit 1
}

. "$src/build/lib/identity.sh"
. "$src/build/lib/cardhost.sh"

iso_set() {
    if [[ $1 == player ]]; then
        iso_names=(SYSTEM.UBI UIMAGE.BIN UPDATE.TXT VERSION.TXT _GITIGNO. FUNEOS.ID FUNEOS.CHG)
        iso_kept=(VERSION.TXT _GITIGNO.)
    else
        iso_names=(SYSTEM.UBI UBOOT.BIN UIMAGE.BIN UPDATE.TXT VERSION.TXT _GITIGNO.)
        iso_kept=(UBOOT.BIN VERSION.TXT _GITIGNO.)
    fi
}

id_text() {
    local r=$1/etc/funeos cf=no rs=no
    [[ ! -f $1/usr/libexec/funeos-cardfw ]] || cf=yes
    [[ ! -f $1/usr/bin/funeos-rescue ]] || rs=yes
    printf 'format 1\nboard %s\nversion %s\nseq %s\nbuild %s\ncardfw %s\nrescue %s\nkernel %s\n' "$(< "$r/board")" \
        "$(< "$r/version")" "$(< "$r/seq")" "$(< "$r/build")" "$cf" "$rs" "${FUNEOS_AP80_KTREE:?}"
}

kernel_for() {
    if [[ $2 == player ]]; then
        echo "${FUNEOS_AP80_KERNEL:?}/xImage"
    else
        echo "$1/iso/UIMAGE.BIN"
    fi
}

iso_list() {
    isoinfo -l -i "$1" | awk '/;1 *$/ {print $(NF-7), $(NF-2), $NF}' | sort -n -k2 | awk '{print $3, $1}'
}

iso_plain() {
    local n
    n=$(python3 -I "$src/build/ap80/fwnorm.py" names "$1" "$2") || die "$2 is no plain ap80 image"
    [[ $(LC_ALL=C sort <<< "$n") == "$(printf '%s;1\n' "${iso_names[@]}" | LC_ALL=C sort)" ]] ||
        die "$2 holds the files ${n//$'\n'/ }, want ${iso_names[*]}"
}

update_md5() {
    awk -v want="$1" '/^[[:space:]]*name=/ {sub(/^[[:space:]]*name=/, ""); cur = $0}
        /^[[:space:]]*md5=/ && cur == want {sub(/^[[:space:]]*md5=/, ""); print}' "$2"
}

mkfs_args() {
    local sb=$1
    get() { sed -n "s/^$1=//p" "$sb"; }
    [[ $(get flags) == 0 ]] || die "stock superblock flags $(get flags), expected 0"
    [[ $(get default_compr) == 1 ]] || die "stock compression $(get default_compr), expected 1 (lzo)"
    [[ $(get key_hash) == 0 ]] || die "stock key hash $(get key_hash), expected 0 (r5)"
    echo -m "$(get min_io_size)" -e "$(get leb_size)" -c "$(get max_leb_cnt)" -x lzo -k r5 \
        -f "$(get fanout)" -l "$(get log_lebs)" -p "$(get orph_lebs)" -j "$(get max_bud_bytes)" -R "$(get rp_size)"
}

cmd_unpack() {
    local upt=$1 dir=$2
    iso_set stock
    rm -rf "$dir"
    mkdir -p "$dir/iso"
    iso_list "$upt" > "$dir/iso.list"
    local listed
    listed=$(awk '{print $1}' "$dir/iso.list" | sed 's/;1$//' | sort | tr '\n' ' ')
    [[ $listed == "$(printf '%s\n' "${iso_names[@]}" | sort | tr '\n' ' ')" ]] || die "unexpected iso files: $listed"
    for n in "${iso_names[@]}"; do
        isoinfo -i "$upt" -x "/$n;1" > "$dir/iso/$n"
    done
    isoinfo -d -i "$upt" > "$dir/iso.desc"
    python3 "$src/build/ap80/sb.py" "$dir/iso/SYSTEM.UBI" "$leb" > "$dir/stock.sb"
    ubireader_extract_files -k -o "$dir/rootfs" "$dir/iso/SYSTEM.UBI" > "$dir/extract.log" 2>&1
    ! grep -qiE 'error|warn|fail' "$dir/extract.log" || die "ubireader reported problems, see $dir/extract.log"
    python3 "$src/build/ap80/fwnorm.py" mtimes "$dir/iso/SYSTEM.UBI" "$leb" "$dir/rootfs" > /dev/null
    echo "fw: unpacked $upt to $dir"
}

apply_overlay() {
    local stage=$1 from=$2 manifest=$3
    [[ -d $ovl/$from ]] || die "no overlay/$from"
    local p d part parts mode
    while IFS= read -r p; do
        p=${p#./}
        awk -v p="./$p" '$1 == p {exit 1}' "$manifest" || die "overlay path $p is in more than one overlay"
        d=$stage
        IFS=/ read -ra parts <<< "$(dirname "$p")"
        for part in "${parts[@]}"; do
            [[ $part == . ]] && continue
            d=$d/$part
            [[ ! -L $d ]] || die "overlay path $p crosses symlink ${d#"$stage"}"
            if [[ ! -d $d ]]; then
                mode=775
                [[ ${d#"$stage"} == "$fsck_dir" ]] && mode=111
                [[ ${d#"$stage"} == "$web_dir" ]] && mode=755
                mkdir "$d"
                chmod "$mode" "$d"
                echo ".${d#"$stage"} d $mode $from" >> "$manifest"
            fi
        done
        [[ ! -L $stage/$p && ! -d $stage/$p ]] || die "overlay path $p replaces a symlink or directory"
        rm -f "$stage/$p"
        cp -P "$ovl/$from/$p" "$stage/$p"
        if [[ -L $stage/$p ]]; then
            echo "./$p l 777 $from" >> "$manifest"
        elif [[ -x $ovl/$from/$p ]]; then
            mode=775
            [[ $p == usr/bin/funeos || $p == bin/busybox || /$p == "$fsck_dir"/* || /$p == "$web_dir"/* ]] && mode=755
            chmod "$mode" "$stage/$p"
            echo "./$p f $mode $from" >> "$manifest"
        else
            mode=664
            [[ $p == etc/passwd || $p == etc/group ]] && mode=644
            chmod "$mode" "$stage/$p"
            echo "./$p f $mode $from" >> "$manifest"
        fi
    done < <(cd "$ovl/$from" && find . \( -type f -o -type l \) | LC_ALL=C sort)
}

delete_paths() {
    local stage=$1 list=$2 manifest=$3 out=$4 p d part parts
    while IFS= read -r p; do
        [[ -n $p ]] || continue
        [[ $p != /* && /$p/ != */../* && /$p/ != */./* ]] || die "delete path $p is not a plain relative path"
        d=$stage
        IFS=/ read -ra parts <<< "$(dirname "$p")"
        for part in "${parts[@]}"; do
            [[ $part == . ]] && continue
            d=$d/$part
            [[ -d $d && ! -L $d ]] || die "delete path $p crosses ${d#"$stage"}, not a directory"
        done
        [[ -e $stage/$p || -L $stage/$p ]] || die "delete path $p is not in the stock rootfs"
        awk -v p="./$p" '$1 == p || index($1, p "/") == 1 {exit 1}' "$manifest" || die "delete path $p is in an overlay"
        (cd "$stage" && find "./$p" -printf '%p %y\n') >> "$out"
        rm -rf "${stage:?}/$p"
    done < "$list"
}

stage_times() {
    local stage=$1 rootfs=$2 manifest=$3 p
    while IFS= read -r -d '' p; do
        if [[ -d $rootfs/$p && ! -L $rootfs/$p ]]; then
            touch -h -r "$rootfs/$p" "$stage/$p"
        else
            touch -h -d "@$SOURCE_DATE_EPOCH" "$stage/$p"
        fi
    done < <(cd "$stage" && find . -type d -print0)
    awk '$2 != "d" {print $1}' "$manifest" | while IFS= read -r p; do
        touch -h -d "@$SOURCE_DATE_EPOCH" "$stage/$p"
    done
}

mdevseq_check() {
    local d=$1/etc/init.d h s first rc=0
    [[ -d $d ]] || die "$2 has no etc/init.d"
    h=$(cd "$d" && grep -l -E '/sbin/mdev[[:space:]]*>[[:space:]]*/proc/sys/kernel/hotplug' S??*) || rc=$?
    ((rc <= 1)) || die "etc/init.d of $2 was not read for the hotplug helper, grep rc $rc"
    [[ -n $h ]] || die "no init script in etc/init.d of $2 sets /sbin/mdev as the hotplug helper"
    [[ $h != *$'\n'* ]] ||
        die "more than one init script in etc/init.d of $2 sets /sbin/mdev as the hotplug helper: ${h//$'\n'/ }"
    rc=0
    s=$(cd "$d" && grep -l -E '^[[:space:]]*\[ -e "\$r/dev/mdev\.seq" \] \|\| true > "\$r/dev/mdev\.seq"' S??*) || rc=$?
    ((rc <= 1)) || die "etc/init.d of $2 was not read for /dev/mdev.seq, grep rc $rc"
    [[ -n $s ]] || die "no init script in etc/init.d of $2 makes /dev/mdev.seq"
    [[ $s != *$'\n'* ]] || die "more than one init script in etc/init.d of $2 makes /dev/mdev.seq: ${s//$'\n'/ }"
    [[ -x $d/$s ]] || die "$s in etc/init.d of $2 makes /dev/mdev.seq but is not executable"
    first=$(printf '%s\n' "$h" "$s" | LC_ALL=C sort | sed -n 1p)
    [[ $first == "$s" && $s != "$h" ]] ||
        die "$s in etc/init.d of $2 makes /dev/mdev.seq after $h sets /sbin/mdev as the hotplug helper"
}

account_check() {
    local root=$1 n=$2 id
    id=$(sed -n "s/^$n:x:\([1-9][0-9]*\):\1:$n:\/:\/bin\/false\$/\1/p" "$root/etc/passwd")
    [[ $id =~ ^[0-9]+$ ]] && grep -qx "$n:x:$id:" "$root/etc/group" || die "no $n user and group in $3"
    [[ $id == "$("$src/build/lib/trait.sh" ap80 "$4")" ]] || die "the $n account of $3 is $id, not $4 of the ap80 board facts"
    [[ $(cat "$root/etc/passwd" "$root/etc/group" | awk -F: -v id="$id" '$3 == id' | wc -l) == 2 ]] ||
        die "id $id is used more than once in /etc/passwd or /etc/group of $3"
    echo "$id"
}

web_check() {
    local root=$1 x=$1$web_dir/funeos-web o=${FUNEOS_PLAYER_OUT:-$src/player/out} w=$1/usr/share/funeos/web wid did n h p rows
    [[ $(stat -c '%u %g %a' "$root$web_dir" "$x" "$root/bin/busybox") == "0 0 755"$'\n'"0 0 755"$'\n'"0 0 755" ]] ||
        die "$web_dir, its funeos-web or /bin/busybox is not root 0755 in $2"
    [[ $(find "$root$web_dir" -mindepth 1 -printf '%P\n') == funeos-web ]] || die "$web_dir holds more than funeos-web in $2"
    cmp -s "$x" "$o/mips/funeos-web" || die "$web_dir/funeos-web of $2 is not the player build's"
    diff <(cd "$o/web" && find . -type f | LC_ALL=C sort) <(cd "$w" && find . ! -type d | LC_ALL=C sort) > /dev/null ||
        die "usr/share/funeos/web of $2 holds other files than the player build's"
    rows=0
    while read -r _ _ n h p; do
        [[ -f $w/../$p && ! -L $w/../$p && $(stat -c %s "$w/../$p") == "$n" && $(sha256sum < "$w/../$p" | cut -c1-64) == "$h" ]] ||
            die "web/manifest row $p is no file of $n bytes and its sha256 in $2"
        rows=$((rows + 1))
    done < "$w/manifest"
    ((rows > 0)) || die "web/manifest of $2 has no rows"
    wid=$(account_check "$root" web "$2" kWebId) || exit 1
    did=$(account_check "$root" dhcp "$2" kDhcpId) || exit 1
    echo "fw: ${web_dir#/}/funeos-web $(md5sum < "$x" | cut -c1-32), uid $wid, $rows files in its manifest, udhcpd as uid $did"
}

mtp_check() {
    local root=$1 x=$1/usr/bin/umtprd id f o
    [[ $(stat -c '%u %g %a' "$x") == "0 0 775" ]] || die "usr/bin/umtprd is not root 0775 in $2"
    cmp -s "$x" "$ovl/player/usr/bin/umtprd" || die "usr/bin/umtprd of $2 is not the player/mtp/build.sh one"
    id=$(account_check "$root" mtp "$2" kMtpId) || exit 1
    for f in vfat.opts:kVfatData card.opts:kCardGroup; do
        o=$("$src/build/lib/trait.sh" ap80 "${f#*:}") || die "no ${f#*:} in the ap80 board facts"
        [[ $(cat "$root/etc/funeos/${f%:*}") == "$o" ]] || die "etc/funeos/${f%:*} of $2 differs from ${f#*:}"
        [[ ,$o, == *,gid=$id,* && ,$o, == *,fmask=0007,* && ,$o, == *,dmask=0007,* && ,$o, == *,noatime,* ]] ||
            die "the card mount options $o do not carry gid=$id, fmask=0007, dmask=0007 and noatime"
        case $f in
            card.opts:*) [[ ,$o, == *,nodelayed_meta,* ]] || die "card.opts does not turn exFAT delayed metadata off" ;;
            *) [[ ,$o, != *,nodelayed_meta,* ]] || die "vfat.opts carries nodelayed_meta, vfat refuses it" ;;
        esac
    done
    echo "fw: usr/bin/umtprd $(md5sum < "$x" | cut -c1-32), uid $id"
}

fsck_check() {
    local root=$1 d=$1$fsck_dir x=$1$fsck_dir/fsck.exfat id
    [[ $(stat -c '%u %g %a' "$d" "$x") == "0 0 111"$'\n'"0 0 755" ]] ||
        die "$fsck_dir is not root 0111 with fsck.exfat root 0755 in $2"
    [[ $(find "$d" -mindepth 1 -printf '%P\n') == fsck.exfat ]] || die "$fsck_dir holds more than fsck.exfat in $2"
    cmp -s "$x" "$ovl/player$fsck_dir/fsck.exfat" || die "$fsck_dir/fsck.exfat of $2 is not the build/pkg/exfatprogs.sh one"
    id=$(account_check "$root" fsck "$2" kFsckId) || exit 1
    [[ $(stat -c '%u %g %a' "$root/etc/passwd" "$root/etc/group") == "0 0 644"$'\n'"0 0 644" ]] ||
        die "/etc/passwd and /etc/group are not root 0644 in $2"
    echo "fw: ${fsck_dir#/}/fsck.exfat $(md5sum < "$x" | cut -c1-32), alone in its root 0111 folder, uid $id"
}

login_check() {
    local root=$1 s=$1/etc/init.d/S95_funeos_adb
    cmp -s <(awk -F: -v OFS=: '$1 == "root" || $1 == "default" {$2 = "*"} 1' "$3/etc/shadow") "$root/etc/shadow" ||
        die "etc/shadow of $2 is not the stock one with no password login for root and default"
    awk -F: '$2 == "" {f = 1} END {exit f}' "$root/etc/shadow" || die "an account with an empty password in etc/shadow of $2"
    grep -qF '[ "$(cat "$r/etc/funeos/testkey" 2> /dev/null)" = 1 ]' "$s" ||
        die "etc/init.d/S95_funeos_adb of $2 starts adbd at boot with no test of etc/funeos/testkey"
}

stage_tree() {
    local dir=$1 variant=$2 stage=$1/stage-$2
    cp -a "$dir/rootfs" "$stage"
    chmod "$(sed -n 's/^root_mode=//p' "$dir/stock.sb")" "$stage"
    : > "$dir/$variant.overlay"
    if [[ $variant != stock ]]; then
        apply_overlay "$stage" "$variant" "$dir/$variant.overlay"
    fi
    : > "$dir/$variant.deleted"
    if [[ $variant != stock && -f $ovl/$variant.delete ]]; then
        delete_paths "$stage" "$ovl/$variant.delete" "$dir/$variant.overlay" "$dir/$variant.deleted"
    fi
    [[ $variant != player ]] || mdevseq_check "$stage" "the $variant stage"
    local bad
    bad=$(find "$stage" -perm /6000 -printf '/%P\n')
    [[ -z $bad ]] || die "setuid or setgid in the $variant stage: ${bad//$'\n'/ }"
    local owner=1001:1001
    [[ $variant != player ]] || owner=0:0
    chown -R -h "$owner" "$stage"
    local xattrs
    xattrs=$(getfattr -R -h -d -m - "$stage" 2>/dev/null || true)
    [[ -z $xattrs ]] || die "xattrs in staging tree: ${xattrs:0:200}"
    stage_times "$stage" "$dir/rootfs" "$dir/$variant.overlay"
}

cmd_pack() {
    local dir=$1 variant=$2 out=$3
    [[ ${SOURCE_DATE_EPOCH:-} =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH ${SOURCE_DATE_EPOCH:-unset}, want seconds"
    local stage=$dir/stage-$variant isodir=$dir/iso-$variant n
    iso_set "$variant"
    rm -rf "$stage" "$isodir"
    python3 "$src/build/ap80/fwnorm.py" mtimes "$dir/iso/SYSTEM.UBI" "$leb" "$dir/rootfs" > /dev/null
    stage_tree "$dir" "$variant"

    mkdir -p "$isodir"
    local args
    args=$(mkfs_args "$dir/stock.sb")
    read -ra args <<< "$args"
    LD_PRELOAD=/opt/sortdir/sortdir.so mkfs.ubifs "${args[@]}" -r "$stage" -o "$isodir/system.ubi"
    python3 "$src/build/ap80/fwnorm.py" ubifs "$isodir/system.ubi" "$leb" "$(find "$stage" -printf '%i\n' | sort -u | wc -l)" > /dev/null
    python3 "$src/build/ap80/sb.py" "$isodir/system.ubi" "$leb" > "$dir/$variant.sb"
    local lebs
    lebs=$(sed -n 's/^leb_cnt=//p' "$dir/$variant.sb")
    (( lebs <= max_lebs )) || die "rootfs needs $lebs LEBs, max_leb_cnt allows $max_lebs"

    for n in "${iso_kept[@]}"; do
        cp "$dir/iso/$n" "$isodir/${stage_names[$n]}"
    done
    if [[ $variant == player ]]; then
        id_text "$stage" > "$isodir/funeos.id"
        cp "$stage/etc/funeos/changes" "$isodir/funeos.chg"
    fi
    cp "$(kernel_for "$dir" "$variant")" "$isodir/uimage.bin"
    local old new kold knew
    old=$(md5sum < "$dir/iso/SYSTEM.UBI" | cut -c1-32)
    new=$(md5sum < "$isodir/system.ubi" | cut -c1-32)
    kold=$(md5sum < "$dir/iso/UIMAGE.BIN" | cut -c1-32)
    knew=$(md5sum < "$isodir/uimage.bin" | cut -c1-32)
    [[ $(update_md5 rootfs "$dir/iso/UPDATE.TXT") == "$old" ]] || die "stock rootfs md5 not in the rootfs block"
    grep -c "md5=$old" "$dir/iso/UPDATE.TXT" | grep -qx 1 || die "stock rootfs md5 not found once in UPDATE.TXT"
    [[ $(update_md5 kernel "$dir/iso/UPDATE.TXT") == "$kold" ]] || die "stock kernel md5 not in the kernel block"
    grep -c "md5=$kold" "$dir/iso/UPDATE.TXT" | grep -qx 1 || die "stock kernel md5 not found once in UPDATE.TXT"
    sed -e "s/md5=$old/md5=$new/" -e "s/md5=$kold/md5=$knew/" "$dir/iso/UPDATE.TXT" > "$isodir/update.txt"

    rm -f "$out"
    find "$isodir" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} +
    genisoimage -quiet -V CDROM -sysid LINUX -o "$out" "$isodir"
    python3 "$src/build/ap80/fwnorm.py" iso "$out" "$SOURCE_DATE_EPOCH" > /dev/null
    echo "fw: $out ($variant, $lebs LEBs)"
}

cmd_verify() {
    local dir=$1 variant=$2 out=$3
    local tmp n
    iso_set "$variant"
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' RETURN

    iso_list "$out" > "$tmp/iso.list"
    diff <(awk '{print $1}' "$dir/iso.list" | grep -xF "$(printf '%s;1\n' "${iso_names[@]}")") \
        <(awk '$1 != "FUNEOS.ID;1" && $1 != "FUNEOS.CHG;1" {print $1}' "$tmp/iso.list") || die "iso file names or extent order differ from stock"
    isoinfo -d -i "$out" > "$tmp/iso.desc"
    diff <(grep -vE '^Volume size' "$dir/iso.desc") <(grep -vE '^Volume size' "$tmp/iso.desc") \
        || die "iso descriptor differs from stock"

    mkdir -p "$tmp/iso"
    for n in "${iso_names[@]}"; do
        isoinfo -i "$out" -x "/$n;1" > "$tmp/iso/$n"
    done
    for n in "${iso_kept[@]}"; do
        cmp -s "$dir/iso/$n" "$tmp/iso/$n" || die "$n differs from stock"
    done
    if [[ $variant == player ]]; then
        [[ $(md5sum < "$tmp/iso/UIMAGE.BIN" | cut -c1-32) == "$(sed -n 's/^xImage [0-9]* \([0-9a-f]*\)$/\1/p' "${FUNEOS_AP80_KERNEL:?}/report.txt")" ]] ||
            die "UIMAGE.BIN is not the xImage in $FUNEOS_AP80_KERNEL/report.txt"
    else
        cmp -s "$dir/iso/UIMAGE.BIN" "$tmp/iso/UIMAGE.BIN" || die "UIMAGE.BIN differs from stock"
    fi

    local k r
    k=$(md5sum < "$tmp/iso/UIMAGE.BIN" | cut -c1-32)
    r=$(md5sum < "$tmp/iso/SYSTEM.UBI" | cut -c1-32)
    [[ $(update_md5 kernel "$tmp/iso/UPDATE.TXT") == "$k" ]] || die "UPDATE.TXT kernel md5 mismatch"
    [[ $(update_md5 rootfs "$tmp/iso/UPDATE.TXT") == "$r" ]] || die "UPDATE.TXT rootfs md5 mismatch"
    diff <(sed -E 's/md5=[0-9a-f]{32}/md5=X/' "$dir/iso/UPDATE.TXT") \
        <(sed -E 's/md5=[0-9a-f]{32}/md5=X/' "$tmp/iso/UPDATE.TXT") > /dev/null \
        || die "UPDATE.TXT differs from stock beyond md5 values"
    [[ $(wc -c < "$dir/iso/UPDATE.TXT") == $(wc -c < "$tmp/iso/UPDATE.TXT") ]] || die "UPDATE.TXT size changed"

    python3 "$src/build/ap80/sb.py" "$tmp/iso/SYSTEM.UBI" "$leb" > "$tmp/new.sb"
    diff <(grep -v '^leb_cnt=' "$dir/stock.sb") <(grep -v '^leb_cnt=' "$tmp/new.sb") \
        || die "superblock differs from stock"
    local lebs
    lebs=$(sed -n 's/^leb_cnt=//p' "$tmp/new.sb")
    (( lebs <= max_lebs )) || die "rootfs needs $lebs LEBs"
    if [[ $variant == stock ]]; then
        [[ $(wc -c < "$tmp/iso/SYSTEM.UBI") == $(wc -c < "$dir/iso/SYSTEM.UBI") ]] || die "stock rootfs size changed"
    fi
    if [[ $variant == player ]]; then
        ubireader_extract_files -k -o "$tmp/rootfs" "$tmp/iso/SYSTEM.UBI" > "$tmp/extract.log" 2>&1
        local xl rc=0
        xl=$(grep -v '^Extracting files to: ' "$tmp/extract.log") || rc=$?
        ((rc <= 1)) || die "cannot read $tmp/extract.log"
        ! grep -qiE 'error|warn|fail' <<< "$xl" ||
            { cat "$tmp/extract.log" >&2; die "ubireader reported problems in the packed $variant rootfs"; }
        cmp <(id_text "$tmp/rootfs") "$tmp/iso/FUNEOS.ID" || die "FUNEOS.ID does not name the packed rootfs and its kernel"
        cmp "$tmp/rootfs/etc/funeos/changes" "$tmp/iso/FUNEOS.CHG" || die "FUNEOS.CHG is not etc/funeos/changes of the packed rootfs"
        font_check "$tmp/rootfs" "the packed $variant rootfs"
        mdevseq_check "$tmp/rootfs" "the packed $variant rootfs"
        python3 "$src/build/lib/audiopath.py" "$b" "$tmp/rootfs" "$dir/$variant.overlay" "$dir/rootfs" ||
            die "the audio path holds stock bytes"
        for n in bin/busybox usr/sbin/flash_erase usr/sbin/ubimkvol; do
            cmp -s "$tmp/rootfs/$n" "$ovl/player/$n" || die "$n of the packed rootfs is not the player overlay's"
        done
        python3 "$src/build/ap80/static.py" "$tmp/rootfs" || die "static.py failed, see its lines above"
        python3 "$src/build/lib/shcmds.py" "$tmp/rootfs" "$tmp/rootfs/bin/busybox" "$b" ||
            die "shcmds.py failed, see its lines above"
        for n in usr/libexec/funeos-datafw usr/libexec/funeos-bounded.sh usr/libexec/funeos-logmask.sed usr/libexec/funeos-startkeep; do
            cmp -s "$tmp/rootfs/$n" "$src/build/rootfs/$n" ||
                die "$n of the packed rootfs is not the build/rootfs one"
        done
        host_check "$tmp/rootfs"
        fsck_check "$tmp/rootfs" "the packed $variant rootfs"
        web_check "$tmp/rootfs" "the packed $variant rootfs"
        mtp_check "$tmp/rootfs" "the packed $variant rootfs"
        login_check "$tmp/rootfs" "the packed $variant rootfs" "$dir/rootfs"
        cmp -s "$tmp/rootfs/etc/funeos/board" "$src/build/ap80/rootfs/etc/funeos/board" ||
            die "etc/funeos/board of the packed rootfs is not the build/ap80/rootfs one"
        cmp -s "$tmp/rootfs/etc/funeos/datatable" "${FUNEOS_PLAYER_OUT:-$src/player/out}/datatable" ||
            die "etc/funeos/datatable of the packed rootfs is not the player build's"
        cmp -s "$tmp/rootfs/etc/funeos/formats" "${FUNEOS_PLAYER_OUT:-$src/player/out}/formats" ||
            die "etc/funeos/formats of the packed rootfs is not the player build's"
        [[ ! -e $tmp/rootfs/etc/funeos/keepdata && ! -L $tmp/rootfs/etc/funeos/keepdata ]] ||
            die "etc/funeos/keepdata in the packed rootfs, the ap80 keeps the last update on the card"
        case $("$src/build/lib/trait.sh" ap80 kPlayerPkg) in
            0) ;;
            1)
                cmp -s "$tmp/rootfs/usr/bin/funeos-plslot" "${FUNEOS_PLAYER_OUT:-$src/player/out}/mips/funeos-plslot" ||
                    die "usr/bin/funeos-plslot of the packed rootfs is not the player build's"
                [[ -x $tmp/rootfs/usr/bin/funeos-plslot ]] ||
                    die "usr/bin/funeos-plslot of the packed rootfs is not executable"
                ;;
            *) die "no kPlayerPkg in the ap80 board facts" ;;
        esac
        cmp -s "$tmp/rootfs/usr/bin/funeos-rescue" "${FUNEOS_PLAYER_OUT:-$src/player/out}/mips/funeos-rescue" ||
            die "usr/bin/funeos-rescue of the packed rootfs is not the player build's"
        [[ -x $tmp/rootfs/usr/bin/funeos-rescue ]] || die "usr/bin/funeos-rescue of the packed rootfs is not executable"
        cmp -s "$tmp/rootfs/etc/init.d/S31_funeos_pstore" "$src/kernel/rootfs/etc/init.d/S10z_funeos_pstore" ||
            die "etc/init.d/S31_funeos_pstore of the packed rootfs is not the kernel/rootfs one"
        cmp -s "$tmp/rootfs/etc/init.d/S12z_funeos_rescue" "$src/build/x1600/rootfs/etc/init.d/S12z_funeos_rescue" ||
            die "etc/init.d/S12z_funeos_rescue of the packed rootfs is not the build/x1600/rootfs one"
    fi
    echo "fw: verify ok $out ($variant, $lebs LEBs, rootfs md5 $r)"
}

cmd_seq() {
    local tmp
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' RETURN
    isoinfo -i "$1" -x "/SYSTEM.UBI;1" > "$tmp/SYSTEM.UBI" && [[ -s $tmp/SYSTEM.UBI ]] || die "no SYSTEM.UBI in $2"
    python3 "$src/build/ap80/fwnorm.py" seq "$tmp/SYSTEM.UBI" "$leb" "$2"
}

cmd_bins() {
    local tmp
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' RETURN
    isoinfo -i "$1" -x "/SYSTEM.UBI;1" > "$tmp/SYSTEM.UBI" && [[ -s $tmp/SYSTEM.UBI ]] || die "no SYSTEM.UBI in $2"
    python3 "$src/build/ap80/fwnorm.py" bins "$tmp/SYSTEM.UBI" "$leb" "$2" "$3"
}

cmd_id() {
    local tmp r
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' RETURN
    iso_set player
    iso_plain "$1" "$2"
    isoinfo -i "$1" -x "/SYSTEM.UBI;1" > "$3/system" && [[ -s $3/system ]] || die "no SYSTEM.UBI in $2"
    isoinfo -i "$1" -x "/UPDATE.TXT;1" > "$tmp/UPDATE.TXT" && [[ -s $tmp/UPDATE.TXT ]] || die "no UPDATE.TXT in $2"
    r=$(md5sum < "$3/system" | cut -c1-32)
    [[ $(update_md5 rootfs "$tmp/UPDATE.TXT") == "$r" ]] || die "SYSTEM.UBI of $2 is not the rootfs md5 its UPDATE.TXT names"
    python3 -I "$src/build/ap80/fwnorm.py" id "$3/system" "$leb" "$2"
}

cmd_tree() {
    [[ -d $3 && -z $(ls -A "$3") ]] || die "$3 is no empty dir for the tree of $2"
    python3 -I "$src/build/ap80/fwnorm.py" tree "$1" "$leb" "$2" "$3"
}

cmd_parts() {
    local n k
    iso_set stock
    iso_plain "$1" "the stock file"
    iso_set player
    iso_plain "$2" "$3"
    for n in "${iso_names[@]}"; do
        case $n in
            SYSTEM.UBI | UPDATE.TXT | FUNEOS.CHG) continue ;;
            FUNEOS.ID)
                k=$(isoinfo -i "$2" -x "/$n;1" | sed -n 's/^kernel //p')
                [[ $k == "$4" ]] || die "$n of $3 names the kernel ${k:-none}, kernel/ is $4"
                continue
                ;;
            UIMAGE.BIN)
                k=$(isoinfo -i "$2" -x "/$n;1" | md5sum | cut -c1-32)
                [[ $(update_md5 kernel <(isoinfo -i "$2" -x "/UPDATE.TXT;1")) == "$k" ]] ||
                    die "$n of $3 is not the kernel its UPDATE.TXT names"
                continue
                ;;
        esac
        cmp <(isoinfo -i "$1" -x "/$n;1") <(isoinfo -i "$2" -x "/$n;1") || die "$n of $3 differs from stock"
    done
}

cmd_stock() {
    mkdir "$2" "$2/iso" "$2/rootfs"
    isoinfo -i "$1" -x "/SYSTEM.UBI;1" > "$2/iso/SYSTEM.UBI" && [[ -s $2/iso/SYSTEM.UBI ]] || die "no SYSTEM.UBI in $1"
    python3 -I "$src/build/ap80/sb.py" "$2/iso/SYSTEM.UBI" "$leb" > "$2/stock.sb"
    cmd_tree "$2/iso/SYSTEM.UBI" "the stock SYSTEM.UBI" "$2/rootfs"
}

cmd_stage() {
    [[ ${SOURCE_DATE_EPOCH:-} =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH ${SOURCE_DATE_EPOCH:-unset}, want seconds"
    stage_tree "$1" "$2"
}

case ${1:-} in
    unpack) cmd_unpack "$2" "$3" ;;
    pack) cmd_pack "$2" "$3" "$4" ;;
    verify) cmd_verify "$2" "$3" "$4" ;;
    seq) cmd_seq "$2" "$3" ;;
    bins) cmd_bins "$2" "$3" "$4" ;;
    id) cmd_id "$2" "$3" "$4" ;;
    tree) cmd_tree "$2" "$3" "$4" ;;
    parts) cmd_parts "$2" "$3" "$4" "$5" ;;
    stock) cmd_stock "$2" "$3" ;;
    stage) cmd_stage "$2" "$3" ;;
    *) die "usage: fw-in.sh unpack UPT DIR | pack DIR VARIANT OUT | verify DIR VARIANT OUT | seq UPT NAME | bins UPT NAME DIR |" \
        "id UPT NAME DIR | tree UBI NAME DIR | parts STOCK UPT NAME KTREE | stock UPT DIR | stage DIR VARIANT" ;;
esac
