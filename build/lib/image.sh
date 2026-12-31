recipe=${recipe:-$repo/build/$b/image.conf}
[[ -f $recipe ]] || { echo "fw-$b: no $recipe" >&2; exit 2; }
rdir=${recipe%/image.conf}
work=${FUNEOS_WORK:-$repo/work}
devroot=0

conf() {
    awk -v k="$1" -v m="$1@$b" '$1 == k || $1 == m {w = $1; $1 = ""; if (w == m) {o = o substr($0, 2) "\n"; f = 1}
        else d = d substr($0, 2) "\n"} END {printf "%s", (f ? o : d)}' "$recipe"
}

die() {
    echo "fw-$b: $*" >&2
    exit 1
}

dev_paths() {
    [[ $(cat "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/devctl") == 1 ]] || conf devonly | tr ' ' '\n'
}

need() {
    local k
    for k in "$@"; do
        [[ -n $(conf "$k") ]] || die "no $k line in $recipe"
    done
}

. "$repo/build/lib/identity.sh"
. "$repo/build/lib/cardhost.sh"
. "$repo/build/lib/lfmkeys.sh"
lfm_gen=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/gen/scrobkey_data.cpp

need container
read -r -a cfiles <<< "$(conf container)"
image=funeos-fw:$(cat "${cfiles[@]/#/$repo/}" | sha256sum | cut -c1-12)
pm=(podman)
read -r -a sglob <<< "${FUNEOS_PODMAN_SUDO:-}"
spm=(sudo -n podman "${sglob[@]}")
read -r -a ctr <<< "${FUNEOS_PODMAN_RUN:-}"
if [[ -n ${FUNEOS_PODMAN_ROOT:-} ]]; then
    pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
    spm+=(--root "$FUNEOS_PODMAN_ROOT/root" --runroot "$FUNEOS_PODMAN_ROOT/root-run")
fi
epoch=${SOURCE_DATE_EPOCH:-${FUNEOS_BUILD_UTC:-$(git -C "$repo" log -1 --format=%ct 2> /dev/null || date +%s)}}
[[ $epoch =~ ^[0-9]+$ ]] || { echo "fw-$b: SOURCE_DATE_EPOCH $epoch, want seconds" >&2; exit 2; }

need arch base fs tools overlay
arch=$(conf arch)
read -r kind stock_md5 unpack <<< "$(conf base)"
read -r fs comp block fsmax fill <<< "$(conf fs)"
read -r -a tools <<< "$(conf tools)"
ak=$(awk '$1 ~ /@/ && $1 !~ /^(packages|accounts|tools)@[a-z0-9]+$/ {print $1; exit}' "$recipe")
[[ -z $ak ]] ||
    die "$recipe has a $ak row: only packages, accounts and tools take KEY@BOARD rows," \
        "the release tools read the others plain"
if [[ $kind == stock ]]; then
    [[ -z $(conf overlay | awk '$1 ~ /:/') ]] ||
        die "$recipe has a TAG:PACKAGE overlay, which only the stage path gates"
    need ximax chunk delete alsa mtdtools nvram wpa_stock cywdhd exec pack rootroom
    [[ -n $stock_md5 && ($unpack == scratch || $unpack == kept) ]] || die "$recipe base is not stock MD5 scratch|kept"
    [[ $fs == squashfs && $(conf pack) == ota ]] || die "$recipe is not a squashfs ota recipe"
    mtd2=$fsmax
    read -r room warn <<< "$(conf rootroom)"
    [[ $room =~ ^[0-9]+$ && $warn =~ ^[0-9]+$ ]] || die "$recipe rootroom is not ERASE_BLOCKS WARN_BYTES"
    room=$((room * 131072))
    rootra=$(conf rootra)
    [[ -z $rootra || $rootra =~ ^[0-9]+$ ]] || die "$recipe rootra $rootra is not a KiB count"
    ximax=$(conf ximax)
    chunk=$(conf chunk)
    read -r -a mtdtools <<< "$(conf mtdtools)"
    read -r -a coex <<< "$(conf nvram)"
    nvram=${coex[0]}
    coex=("${coex[@]:1}")
    read -r wpa_path wpa_md5 <<< "$(conf wpa_stock)"
    [[ -n $wpa_path && $wpa_md5 =~ ^[0-9a-f]{32}$ ]] || die "$recipe wpa_stock is not PATH MD5"
    cywdhd=$(conf cywdhd)
    read -r compat compat_md5 <<< "$(conf ota_compat)"
    [[ -z $compat || ($compat_md5 =~ ^[0-9a-f]{32}$ && $(printf '%s\n' "$compat" | md5sum | cut -c1-32) == "$compat_md5") ]] ||
        die "$recipe ota_compat is not LINE MD5, MD5 the md5 of the line and its newline"
    otarel=$(conf ota_release | tr ' ' '\n')
    [[ -z $otarel || $otarel =~ ^product=[a-z0-9]+$'\n'version=[0-9]+(\.[0-9]+)*$ ]] || die "$recipe ota_release is not product=NAME version=N.N"
    read -r -a otahooks <<< "$(conf ota_hooks)"
    for x in "${otahooks[@]}"; do
        [[ $x =~ ^[a-z][a-z_.]*:(444|555)$ ]] || die "$recipe ota_hooks $x is not NAME:444 or NAME:555"
    done
    read -r -a execs <<< "$(conf exec)"
    read -r -a fallnames <<< "$(conf fallback)"
elif [[ $kind == stage ]]; then
    need dirs fonts system_fonts fallback
    [[ $fs == squashfs || ($fs == ext4 && $comp == none && $block == 4096) || ($fs == cpio && -z $comp) ]] ||
        die "$recipe fs is not squashfs, ext4 none 4096 or cpio"
    [[ -z $fill || ($fs == ext4 && $fill == fill) ]] || die "$recipe fs ends in $fill, want fill on an ext4 line or nothing"
    if [[ $fs == ext4 ]]; then
        need ext4_features
        read -r -a ext4feat <<< "$(conf ext4_features)"
    fi
    rdcomp=$(conf ramdisk)
    rdcomp=${rdcomp:-gzip}
    [[ $rdcomp == gzip || $rdcomp == lzma ]] || die "$recipe ramdisk is $rdcomp, want gzip or lzma"
    rdmax=$(conf ramdisk_max)
    [[ -z $rdmax || $rdmax =~ ^[1-9][0-9]*$ ]] || die "$recipe ramdisk_max is $rdmax, want a byte count"
    [[ $fs != cpio || -n $rdmax ]] || die "$recipe fs cpio with no ramdisk_max"
    read -r -a dirs <<< "$(conf dirs)"
    read -r -a rd_dirs <<< "$(conf ramdisk_dirs)"
    read -r -a fontnames <<< "$(conf fonts)"
    read -r -a sysfontnames <<< "$(conf system_fonts)"
    read -r -a fallnames <<< "$(conf fallback)"
    read -r -a packages <<< "$(conf packages)"
    read -r -a accts <<< "$(conf accounts)"
    for a in "${packages[@]}"; do
        [[ " mtp web wifi bt ca svc " == *" $a "* ]] || die "$recipe names package $a, want mtp, web, wifi, bt, ca or svc"
    done
else
    die "$recipe base is not stock or stage"
fi

id_of() {
    printf 'format 1\nboard %s\nversion %s\nseq %s\nbuild %s\ncardfw %s\nrescue %s\n' "$@"
}

id_root() {
    local r=$1 cf=no rs=no
    sudo -n test -f "$r/usr/libexec/funeos-cardfw" && cf=yes
    sudo -n test -f "$r/usr/bin/funeos-rescue" && rs=yes
    id_of "$(sudo -n cat "$r/etc/funeos/board")" "$(sudo -n cat "$r/etc/funeos/version")" "$(sudo -n cat "$r/etc/funeos/seq")" \
        "$(sudo -n cat "$r/etc/funeos/build")" "$cf" "$rs"
}

trailer_of() {
    [[ $(tail -c 8 "$1" | tr -c 'A-Z0-9' '.') == FNFWEND1 ]]
}

mtp_id() {
    "$repo/build/lib/trait.sh" "$b" kMtpId || true
}

web_id() {
    "$repo/build/lib/trait.sh" "$b" kWebId || true
}

dhcp_id() {
    "$repo/build/lib/trait.sh" "$b" kDhcpId || true
}

fsck_id() {
    "$repo/build/lib/trait.sh" "$b" kFsckId || true
}

fx_id() {
    "$repo/build/lib/trait.sh" "$b" kFxId || true
}

field() {
    awk -v n="$2" -v k="$3" '$0 == "img_name=" n {f = 1; next} f && index($0, "img_name=") == 1 {exit} f && index($0, k "=") == 1 {print substr($0, length(k) + 2); exit}' "$1"
}

walk() {
    local o=$1 name=$2 dst=$3 sum size list pre num part want have
    sum=$(field "$o/ota_update.in" "$name" img_md5)
    size=$(field "$o/ota_update.in" "$name" img_size)
    list=$o/ota_md5_$name.$sum
    [[ -n $sum && -f $list ]] || die "$name: no md5 list"
    pre=$sum
    num=1
    : > "$dst"
    while :; do
        part=$o/$name.$(printf %04d $((num - 1))).$pre
        [[ -f $part ]] || break
        want=$(sed -n "${num}p" "$list")
        have=$(md5sum < "$part" | cut -c1-32)
        [[ $want == "$have" ]] || die "$name chunk $num md5 $have, list $want"
        cat "$part" >> "$dst"
        pre=$have
        num=$((num + 1))
    done
    (( num - 1 == $(wc -l < "$list") )) || die "$name used $((num - 1)) of $(wc -l < "$list") chunks"
    [[ $(md5sum < "$dst" | cut -c1-32) == "$sum" && $(stat -c %s "$dst") == "$size" ]] || die "$name whole md5 or size"
    echo "fw-$b: $name chain $((num - 1)) chunks md5 $sum size $size"
}

within() {
    [[ $1 == "$2" || $1 == "$2"/* || $2 == "$1"/* ]]
}

scratch_check() {
    local s p
    s=$(realpath -m "$dir")
    for p in "${kept[@]}"; do
        ! within "$s" "$(realpath -m "$p")" || die "scratch $s is, holds or is inside $p"
    done
    [[ ! -d $s || -z $(find "$s" -name '*.upt' -print -quit) ]] || die "scratch $s holds an .upt file"
}

unpack_check() {
    local o=$u/iso/ota_v0 f name sum size
    [[ -d $u/rootfs && -f $u/xImage && -f $u/rootfs.squashfs && -f $o/ota_update.in ]] ||
        die "no stock unpack in $u, run build/$b/fw.sh unpack"
    mkdir -p "$dir"
    f=$dir/unpack.check
    for name in xImage rootfs.squashfs; do
        walk "$o" "$name" "$f"
        sum=$(field "$o/ota_update.in" "$name" img_md5)
        size=$(field "$o/ota_update.in" "$name" img_size)
        [[ $(md5sum < "$u/$name" | cut -c1-32) == "$sum" && $(stat -c %s "$u/$name") == "$size" ]] ||
            die "$u/$name differs from $o/ota_update.in, the stock unpack is not stock"
    done
    rm -f "$f"
    echo "fw-$b: stock unpack $u as $o/ota_update.in"
}

release() {
    local m
    for m in $(awk -v d="$1/" 'index($2, d) == 1 {print $2}' /proc/mounts | LC_ALL=C sort -r); do
        sudo -n umount "$m"
    done
}

iso_mount() {
    mkdir -p "$2"
    sudo -n mount -o loop,ro "$1" "$2"
}

stock_check() {
    local have
    have=$(md5sum < "$1" | cut -c1-32)
    [[ $have == "$stock_md5" || -n $stock_given ]] || die "stock image $1 md5 $have, want $stock_md5"
    echo "$have"
}

cmd_unpack() {
    local m=$dir/mnt n=$u.new sum
    if [[ $unpack == kept ]]; then
        [[ ! -e $u ]] || die "$u exists, it is never rebuilt or removed by this script"
        [[ ! -e $n ]] || die "$n exists from an earlier unpack, remove it by hand"
        [[ -f $stock ]] || die "no stock image $stock"
        release "$dir"
        mkdir -p "$n"
    else
        [[ -f $stock ]] || die "no stock image $stock"
        sum=$(stock_check "$stock")
        release "$dir"
        sudo -n rm -rf "$dir"
        mkdir -p "$dir"
        n=$dir
    fi
    iso_mount "$stock" "$m"
    cp -r "$m" "$n/iso"
    sudo -n umount "$m"
    chmod -R u+w "$n/iso"
    walk "$n/iso/ota_v0" xImage "$n/xImage"
    walk "$n/iso/ota_v0" rootfs.squashfs "$n/rootfs.squashfs"
    sudo -n unsquashfs -q -d "$n/rootfs" "$n/rootfs.squashfs"
    if [[ $unpack == kept ]]; then
        mv "$n" "$u"
        echo "fw-$b: unpacked $stock ($(md5sum < "$stock" | cut -c1-32)) to $u"
    else
        echo "$sum" > "$dir/stock.md5"
        echo "fw-$b: unpacked $stock ($sum) to $dir"
    fi
}

player_files() {
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b bt=${FUNEOS_BT_OUT:-$repo/player/bt/out} g=$dir/gen d f
    local mtp=${FUNEOS_MTP_OUT:-$repo/player/mtp/out} adbd=${FUNEOS_ADBD_OUT:-$repo/build/pkg/adbd/out}
    local id web dhcp fsckid mtd exf x y bb ver fonts wr
    face_set "$o/fonts"
    local falls=("${fallnames[@]%%:*}")
    for f in "${tools[@]/#/$o/$arch/}" "$o/seq" "$o/devctl" "$o/datatable" "$o/formats" "${fonts[@]}" "$o/ca/ca.der" \
        "$o/ca/ca.idx" "$o/$arch/funeos-web" "$o/web/manifest" "${falls[@]/#/$o/fallback/}"; do
        [[ -f $f ]] || die "no $f, run BOARD=$b player/build.sh $arch"
    done
    web_budget "$o"
    release_keys "$o"
    hooks_check "$o/$arch/funeos" "$o/$arch/funeos"
    devctl_check "$o/$arch/funeos" "$o/$arch/funeos" "$(cat "$o/devctl")"
    [[ -f $bt/bin/bluetoothd && -f $bt/bin/bluealsad && -f $bt/bin/amixer && -f $bt/alsa/alsa.conf ]] ||
        die "no Bluetooth build in $bt/bin, run player/bt/build.sh"
    FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
    [[ -f $mtp/$arch/umtprd ]] || die "no $mtp/$arch/umtprd, run player/mtp/build.sh $arch"
    id=$(mtp_id)
    [[ $id =~ ^[0-9]+$ ]] || die "no kMtpId in the $b board facts"
    awk -F: -v id="$id" '$1 == "mtp" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/passwd" ||
        die "uid $id or the name mtp is taken in the stock /etc/passwd"
    awk -F: -v id="$id" '$1 == "mtp" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/group" ||
        die "gid $id or the name mtp is taken in the stock /etc/group"
    web=$(web_id)
    [[ $web =~ ^[0-9]+$ ]] || die "no kWebId in the $b board facts"
    (( web > 0 )) || die "kWebId $web in the $b board facts, the web account needs an id above 0"
    awk -F: -v id="$web" '$1 == "web" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/passwd" ||
        die "uid $web or the name web is taken in the stock /etc/passwd"
    awk -F: -v id="$web" '$1 == "web" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/group" ||
        die "gid $web or the name web is taken in the stock /etc/group"
    dhcp=$(dhcp_id)
    [[ $dhcp =~ ^[0-9]+$ ]] || die "no kDhcpId in the $b board facts"
    if ((dhcp > 0)); then
        ((dhcp != id && dhcp != web)) || die "kDhcpId $dhcp equals kMtpId or kWebId"
        awk -F: -v id="$dhcp" '$1 == "dhcp" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/passwd" ||
            die "uid $dhcp or the name dhcp is taken in the stock /etc/passwd"
        awk -F: -v id="$dhcp" '$1 == "dhcp" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/group" ||
            die "gid $dhcp or the name dhcp is taken in the stock /etc/group"
    fi
    y=$("$repo/build/lib/trait.sh" "$b" kFsckExfat) || die "no kFsckExfat in the $b board facts"
    fsckid=$(fsck_id)
    [[ $fsckid =~ ^[0-9]+$ ]] || die "no kFsckId in the $b board facts"
    [[ -z $y ]] || ((fsckid > 0)) || die "kFsckId $fsckid in the $b board facts, $y runs as an account with an id above 0"
    if ((fsckid > 0)); then
        ((fsckid != id && fsckid != web && fsckid != dhcp)) || die "kFsckId $fsckid equals kMtpId, kWebId or kDhcpId"
        awk -F: -v id="$fsckid" '$1 == "fsck" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/passwd" ||
            die "uid $fsckid or the name fsck is taken in the stock /etc/passwd"
        awk -F: -v id="$fsckid" '$1 == "fsck" || $3 == id {f = 1} END {exit f}' "$u/rootfs/etc/group" ||
            die "gid $fsckid or the name fsck is taken in the stock /etc/group"
    fi
    rm -rf "$g"
    for f in "${tools[@]}"; do
        size_check "$o/$arch/$f"
    done
    install -D -m 775 -t "$g/usr/bin" "${tools[@]/#/$o/$arch/}"
    if [[ -f $o/con && $(cat "$o/con") == 1 ]]; then
        [[ -f $o/$arch/funeos-con ]] || die "FUNEOS_CON=1 build with no $o/$arch/funeos-con"
        grep -qaF FUNECON_FD_CON_HELPER "$o/$arch/funeos-con" || die "funeos-con carries no FD_CON tag"
        ! grep -qaF -- --test-serve "$o/$arch/funeos-con" || die "funeos-con carries the --test-serve seam"
        grep -qaF FUNECON_FD_CON_PLAYER "$o/$arch/funeos" || die "FUNEOS_CON=1 player carries no FD_CON tag"
        install -D -m 775 "$o/$arch/funeos-con" "$g/usr/bin/funeos-con"
    fi
    if [[ $(cat "$o/devctl") == 1 ]]; then
        [[ -f $o/$arch/funeos-devctl ]] || die "FUNEOS_DEVCTL=1 build with no $o/$arch/funeos-devctl"
        install -D -m 700 "$o/$arch/funeos-devctl" "$g/usr/bin/funeos-devctl"
    fi
    install -D -m 664 -t "$g/usr/share/funeos/fonts" "${fonts[@]}"
    fall_check "$o/fallback"
    for f in "${fallnames[@]}"; do
        install -D -m 664 "$o/fallback/${f%%:*}" "$g/usr/resource/fonts/${f%%:*}"
    done
    install -D -m 664 -t "$g/usr/share/funeos" "$o/ca/ca.der" "$o/ca/ca.idx"
    install -D -m 664 -t "$g/usr/share/doc/funeos" "$repo/LICENSE" "$repo/THIRD_PARTY.md"
    mkdir -p "$g/etc/funeos"
    "$repo/build/lib/vfatopts.sh" "$b" > "$g/etc/funeos/vfat.opts"
    install -m 664 "$o/seq" "$g/etc/funeos/seq"
    trust_class "$o" > "$g/etc/funeos/trust"
    chmod 664 "$g/etc/funeos/trust"
    testkey_mark "$o" > "$g/etc/funeos/testkey"
    chmod 644 "$g/etc/funeos/testkey"
    case $(conf rescue_form) in
        '' | power) ;;
        logo)
            : > "$g/etc/funeos/rescue.logo"
            chmod 644 "$g/etc/funeos/rescue.logo"
            ;;
        *) die "rescue_form in $recipe is not power or logo" ;;
    esac
    case $("$repo/build/lib/trait.sh" "$b" kPlayerKeepData) in
        0) ;;
        1)
            : > "$g/etc/funeos/keepdata"
            chmod 644 "$g/etc/funeos/keepdata"
            ;;
        *) die "no kPlayerKeepData in the $b board facts" ;;
    esac
    case $("$repo/build/lib/trait.sh" "$b" kExfatReadOnly) in
        0)
            : > "$g/etc/funeos/exfat.rw"
            chmod 644 "$g/etc/funeos/exfat.rw"
            ;;
        1) ;;
        *) die "no kExfatReadOnly in the $b board facts" ;;
    esac
    install -m 664 "$o/datatable" "$g/etc/funeos/datatable"
    install -m 664 "$o/formats" "$g/etc/funeos/formats"
    md5sum < "$o/$arch/funeos" | cut -c1-32 > "$g/etc/funeos/build"
    chmod 664 "$g/etc/funeos/build"
    ver=$(version_of "$o/$arch/funeos") || exit 1
    echo "$ver" > "$g/etc/funeos/version"
    chmod 664 "$g/etc/funeos/version"
    changes_cut "$o" "$ver" "$g/etc/funeos/changes"
    chmod 664 "$g/etc/funeos/changes"
    if [[ -n $rootra ]]; then
        install -D -m 775 "$repo/build/lib/rootra/S23_funeos_rootra" "$g/etc/init.d/S23_funeos_rootra"
        echo "$rootra" > "$g/etc/funeos/rootra"
        chmod 664 "$g/etc/funeos/rootra"
    fi
    "$repo/build/lib/vfatopts.sh" "$b" group > "$g/etc/funeos/card.opts"
    install -D -m 775 -t "$g/usr/libexec/funeos-bt" "$bt/bin/bluetoothd" "$bt/bin/bluealsad"
    for f in $(conf bttools); do
        [[ -f $bt/bin/$f ]] || die "no $bt/bin/$f, run player/bt/build.sh"
        install -D -m 775 -t "$g/usr/libexec/funeos-bt" "$bt/bin/$f"
    done
    if [[ $(cat "$o/devctl") == 1 ]]; then
        install -D -m 775 -t "$g/usr/bin" "$bt/bin/amixer"
        alsa_tree "$u/rootfs" "$bt" "$(conf alsa)" "$(conf delete)" "$g"
    fi
    "$repo/build/lib/svcpack.sh" pack "$b" "$o" "$g"
    wr=$("$repo/build/lib/trait.sh" "$b" kWebRoot) || die "no kWebRoot in the $b board facts"
    [[ $wr == /usr/share/funeos ]] ||
        die "kWebRoot $wr of $b: the $b overlay puts the web pages only in /usr/share/funeos, beside the player's fonts"
    install -D -m 755 "$o/$arch/funeos-web" "$g/usr/libexec/funeos-web/funeos-web"
    web_list "$o/web"
    for f in "${webfiles[@]}"; do
        install -D -m 664 "$o/web/$f" "$g$wr/web/$f"
    done
    install -D -m 775 -t "$g/usr/bin" "$mtp/$arch/umtprd"
    "$repo/build/pkg/adbd/build.sh" "$arch" || die "build/pkg/adbd/build.sh $arch failed"
    install -D -m 775 "$adbd/$arch/adbd" "$g/usr/bin/adbd"
    mtd=$("$repo/build/pkg/mtd-utils.sh" | tail -n 1) || die "build/pkg/mtd-utils.sh failed"
    for f in "${mtdtools[@]}"; do
        [[ -f $u/rootfs/usr/sbin/$f ]] || die "no stock usr/sbin/$f"
        install -D -m 775 "$mtd/$f" "$g/usr/sbin/$f"
    done
    x=$("$repo/build/lib/trait.sh" "$b" kMkfsExfat) || die "no kMkfsExfat in the $b board facts"
    exf=
    if [[ -n $x || -n $y ]]; then
        exf=$("$repo/build/pkg/exfatprogs.sh" | tail -n 1) || die "build/pkg/exfatprogs.sh failed"
    fi
    [[ -z $x ]] || install -D -m 775 "$exf/mkfs.exfat" "$g$x"
    [[ -z $y ]] || install -D -m 755 "$exf/fsck.exfat" "$g$y"
    bb=$(BOARD=$b FUNEOS_BUSYBOX_STOCK=$u/rootfs/bin/busybox "$repo/build/pkg/busybox.sh" "$arch") ||
        die "build/pkg/busybox.sh $arch failed"
    bb=${bb%/bin}
    install -D -m 755 "$bb/bin/busybox" "$g/bin/busybox"
    { cat "$u/rootfs/etc/passwd"; echo "mtp:x:$id:$id:mtp:/:/bin/false"; echo "web:x:$web:$web:web:/:/bin/false"
        ((dhcp == 0)) || echo "dhcp:x:$dhcp:$dhcp:dhcp:/:/bin/false"
        ((fsckid == 0)) || echo "fsck:x:$fsckid:$fsckid:fsck:/:/bin/false"; } > "$g/etc/passwd"
    { cat "$u/rootfs/etc/group"; echo "mtp:x:$id:"; echo "web:x:$web:"; ((dhcp == 0)) || echo "dhcp:x:$dhcp:"
        ((fsckid == 0)) || echo "fsck:x:$fsckid:"; } > "$g/etc/group"
    chmod 644 "$g/etc/passwd" "$g/etc/group"
    sudo -n awk -F: -v OFS=: '$2 == "" {$2 = "*"} {print}' "$u/rootfs/etc/shadow" > "$g/etc/shadow"
    chmod 600 "$g/etc/shadow"
    for d in "$o/licenses" "$o/audio/$b/licenses" "$bt/licenses" "$mtp/licenses" "$adbd/licenses" "$mtd/licenses" \
        ${exf:+"$exf/licenses"}; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        install -D -m 664 -t "$g/usr/share/doc/funeos/licenses" "$d"/*.txt
    done
    install -m 664 "$bb/LICENSE" "$g/usr/share/doc/funeos/licenses/busybox.txt"
    install -m 664 "$repo/kernel/COPYING" "$g/usr/share/doc/funeos/licenses/linux.txt"
    own_terms "$g/usr/share/doc/funeos/licenses"/*.txt
    stock_font_texts "$u/rootfs" "$repo/$(conf delete)" "$g"
    [[ -f $u/rootfs/$nvram ]] || die "no stock $nvram"
    install -D -m 664 "$u/rootfs/$nvram" "$g/$nvram"
    for f in "${coex[@]}"; do
        grep -q "^${f%%=*}=" "$g/$nvram" || printf '%s\r\n' "$f" >> "$g/$nvram"
    done
    [[ -f $u/rootfs/$cywdhd ]] || die "no stock $cywdhd"
    mkdir -p "$(dirname "$g/$cywdhd")"
    python3 "$repo/build/lib/cywdhdfix.py" "$u/rootfs/$cywdhd" "$g/$cywdhd" ||
        die "build/lib/cywdhdfix.py refuses $u/rootfs/$cywdhd"
    chmod 664 "$g/$cywdhd"
}

sources() {
    local tag path files p
    while read -r tag path files; do
        if [[ -n $files ]]; then
            for p in $files; do
                echo "$repo/$path $p $tag"
            done
        else
            (cd "$repo/$path" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$repo/$path |; s|$| $tag|"
        fi
    done < <(conf overlay)
    (cd "$dir/gen" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$dir/gen |; s|$| build|"
    if [[ -d $dir/kgen ]]; then
        (cd "$dir/kgen" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$dir/kgen |; s|$| kernel|"
    fi
}

fit() {
    (( $1 <= mtd2 - room )) || die "rootfs $1 bytes, over mtd2 less $room bytes of bad block room"
    (( mtd2 - room - $1 >= warn )) || echo "fw-$b: warn: $((mtd2 - room - $1)) bytes left after the bad block room, under $warn"
}

ota_hook() { printf '#!/bin/sh\n:\n'; }

ota_added() {
    printf '%s\n' ./funeos.id ./funeos.changes
    [[ -z $compat ]] || echo ./ota_v0/ota_compatibility.in
    [[ -z $otarel ]] || echo ./ota_v0/ota_release.in
    ((${#otahooks[@]} == 0)) || printf './%s\n' "${otahooks[@]%:*}"
}

ota_added_check() {
    local x f
    f=$1/ota_v0/ota_release.in
    [[ -z $otarel || ! -e $f ]] || cmp -s <(printf '%s\n' "$otarel") "$f" || die "$2 ota_v0/ota_release.in is not the ota_release line of $recipe"
    for x in "${otahooks[@]}"; do
        f=$1/${x%:*}
        [[ ! -e $f ]] || { cmp -s <(ota_hook) "$f" && [[ $(stat -c %a "$f") == "${x#*:}" ]]; } ||
            die "$2 ${x%:*} is not the empty script of mode ${x#*:}"
    done
}

cmd_pack() {
    local stage=$dir/stage iso=$dir/isotree p t from base src d part parts mode ck
    ck=$("$repo/build/lib/trait.sh" "$b" kFsckExfat) || die "no kFsckExfat in the $b board facts"
    if [[ $unpack == scratch ]]; then
        [[ -d $u/rootfs && -f $u/xImage ]] || die "no unpacked stock in $dir, run build/$b/fw.sh unpack"
        [[ $(cat "$u/stock.md5" 2> /dev/null) == "$stock_md5" || -n $stock_given ]] ||
            die "$dir was not unpacked from the stock image $stock_md5, run build/$b/fw.sh unpack"
    fi
    hook_kernel check
    hook_kernel prep
    player_files
    hook_kernel files
    release "$dir"
    sudo -n rm -rf "$stage" "$iso"
    sudo -n cp -a "$u/rootfs" "$stage"
    : > "$dir/$b.deleted"
    while IFS= read -r p; do
        [[ -n $p ]] || continue
        [[ $p != /* && /$p/ != */../* && /$p/ != */./* ]] || die "delete path $p is not a plain relative path"
        [[ -e $stage/$p || -L $stage/$p ]] || die "delete path $p is not in the stock rootfs"
        [[ ! -L $(dirname "$stage/$p") ]] || die "delete path $p crosses a symlink"
        (cd "$stage" && sudo -n find "./$p" -printf '%p %y\n') >> "$dir/$b.deleted"
        sudo -n rm -rf "${stage:?}/$p"
    done < <(cat "$repo/$(conf delete)" && dev_paths)
    : > "$dir/$b.overlay"
    while read -r base p from; do
        src=$base/$p
        awk -v p="./$p" '$1 == p || index($1, p "/") == 1 {exit 1}' "$dir/$b.deleted" || die "overlay path $p is deleted"
        awk -v p="./$p" '$1 == p {exit 1}' "$dir/$b.overlay" || die "overlay path $p is in more than one source"
        d=$stage
        IFS=/ read -ra parts <<< "$(dirname "$p")"
        for part in "${parts[@]}"; do
            [[ $part == . ]] && continue
            d=$d/$part
            [[ ! -L $d ]] || die "overlay path $p crosses symlink ${d#"$stage"}"
            if [[ ! -d $d ]]; then
                mode=775
                [[ ${d#"$stage/"} == usr/libexec/funeos-svc* || ${d#"$stage/"} == usr/libexec/funeos-web ]] && mode=755
                [[ -n $ck && /${d#"$stage/"} == "${ck%/*}" ]] && mode=111
                sudo -n install -d -m "$mode" -o 0 -g 0 "$d"
                echo ".${d#"$stage"} d $mode $from" >> "$dir/$b.overlay"
            fi
        done
        [[ ! -L $stage/$p && ! -d $stage/$p ]] || die "overlay path $p replaces a symlink or directory"
        mode=664
        [[ -x $src ]] && mode=775
        [[ $p == usr/bin/funeos || $p == usr/libexec/funeos-svc/* || $p == usr/libexec/funeos-web/* ]] &&
            mode=$((mode == 775 ? 755 : 644))
        [[ $p == usr/bin/funeos-devctl ]] && mode=700
        [[ $p == etc/shadow ]] && mode=600
        [[ $p == bin/busybox || (-n $ck && /$p == "$ck") ]] && mode=755
        sudo -n install -m "$mode" -o 0 -g 0 "$src" "$stage/$p"
        echo "./$p f $mode $from" >> "$dir/$b.overlay"
    done < <(sources)
    : > "$dir/$b.modes"
    while IFS= read -r p; do
        sudo -n chmod u-s,g-s "$stage/$p"
        echo "$p $(sudo -n stat -c %a "$stage/$p")" >> "$dir/$b.modes"
    done < <(cd "$stage" && sudo -n find . -perm /6000 | LC_ALL=C sort)
    t=$dir/rootfs.new
    sudo -n rm -f "$t"
    "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
    "${spm[@]}" image exists "$image" || "${pm[@]}" save "$image" | "${spm[@]}" load -q > /dev/null
    sudo -n find "$stage" -exec touch -h -d "@$epoch" {} +
    LFM_SUDO=1 lfm_scan_stage "$stage" "$lfm_gen" || die "the Last.fm scan of $stage failed"
    "${spm[@]}" run --rm "${ctr[@]}" --network none -v "$dir:/w" "$image" mksquashfs /w/stage /w/rootfs.new -comp "$comp" \
        -b "$block" -noappend -no-xattrs -quiet -no-progress -all-time "$epoch" -mkfs-time "$epoch" > /dev/null
    sudo -n chown "$(id -u):$(id -g)" "$t"
    (( $(stat -c %s "$t") <= mtd2 )) || die "rootfs $(stat -c %s "$t") bytes, mtd2 holds $mtd2"
    fit "$(stat -c %s "$t")"
    mkdir -p "$iso/ota_v0"
    chain() {
        local name=$1 file=$2 md5 first next part
        md5=$(md5sum < "$file" | cut -c1-32)
        first=$md5
        (cd "$iso/ota_v0" && split -d -a 4 -b "$chunk" "$file" "$name.")
        : > "$iso/ota_v0/ota_md5_$name.$first"
        for part in $(cd "$iso/ota_v0" && ls "$name".[0-9][0-9][0-9][0-9] | LC_ALL=C sort); do
            next=$(md5sum < "$iso/ota_v0/$part" | cut -c1-32)
            echo "$next" >> "$iso/ota_v0/ota_md5_$name.$first"
            mv "$iso/ota_v0/$part" "$iso/ota_v0/$part.$md5"
            md5=$next
        done
        printf 'img_type=%s\nimg_name=%s\nimg_size=%s\nimg_md5=%s\n\n' "$3" "$name" "$(stat -L -c %s "$file")" "$first"
    }
    {
        printf 'ota_version=0\n\n'
        chain xImage "$(hook_kernel ximage)" kernel
        chain rootfs.squashfs "$t" rootfs
    } > "$iso/ota_v0/ota_update.in"
    cp "$u/iso/ota_v0/ota_v0.ok" "$iso/ota_v0/ota_v0.ok"
    cp "$u/iso/ota_config.in" "$iso/ota_config.in"
    [[ -z $compat ]] || printf '%s\n' "$compat" > "$iso/ota_v0/ota_compatibility.in"
    [[ -z $otarel ]] || printf '%s\n' "$otarel" > "$iso/ota_v0/ota_release.in"
    for p in "${otahooks[@]}"; do
        ota_hook > "$iso/${p%:*}"
        chmod "${p#*:}" "$iso/${p%:*}"
    done
    id_root "$stage" > "$iso/funeos.id"
    sudo -n cat "$stage/etc/funeos/changes" | tee "$iso/funeos.changes" > /dev/null ||
        die "no etc/funeos/changes in $stage"
    mkdir -p "$(dirname "$out")"
    rm -f "$dir/$b.iso"
    find "$iso" -exec touch -h -d "@$epoch" {} +
    "${pm[@]}" run --rm --network none -v "$dir:/w" "$image" xorriso -as mkisofs -quiet -J -r -V CDROM -sysid LINUX \
        --modification-date="$(date -u -d "@$epoch" +%Y%m%d%H%M%S00)" --set_all_file_dates set_to_mtime \
        -o "/w/$b.iso" /w/isotree
    mv "$dir/$b.iso" "$out"
    echo "fw-$b: $out $(hook_kernel name)${ksets:+ sets $ksets}, rootfs $(stat -c %s "$t") of $mtd2 bytes," \
        "$((mtd2 - room - $(stat -c %s "$t"))) left after $room of bad block room, md5 $(md5sum < "$out" | cut -c1-32)"
}

listing() {
    (cd "$1" && sudo -n find . -printf '%p\t%y\t%m\t%U\t%G\t%s\t%n\t%l\n' | LC_ALL=C sort) > "$2.list"
    (cd "$1" && sudo -n find . -type f -print0 | LC_ALL=C sort -z | sudo -n xargs -0 sha256sum) > "$2.sha"
}

init_exit() {
    local r=$1 p
    shift
    for p in "$@"; do
        [[ $(grep -v '^$' "$p" | tail -n 1) == "exit 0" ]] || die "${p#"$r/"} does not end in exit 0"
    done
}

strict_check() {
    local p strict sw has ctl ctls=() run=()
    [[ ${3:-} != sudo ]] || run=(sudo -n)
    for p in kMixerStrict kRemoteSw kHasDre kCtlDre kHasFullScale kCtlFullScale kCtlNos kCtlMute; do
        "$repo/build/lib/trait.sh" "$b" "$p" > /dev/null || die "no $p in the $b board facts"
    done
    strict=$("$repo/build/lib/trait.sh" "$b" kMixerStrict)
    sw=$("$repo/build/lib/trait.sh" "$b" kRemoteSw)
    if [[ $strict == 1 ]]; then
        for p in kHasDre:kCtlDre kHasFullScale:kCtlFullScale; do
            has=$("$repo/build/lib/trait.sh" "$b" "${p%%:*}")
            ctl=$("$repo/build/lib/trait.sh" "$b" "${p#*:}")
            [[ $has != 1 ]] || ctls+=("$ctl")
        done
        for p in kCtlNos kCtlMute; do
            ctl=$("$repo/build/lib/trait.sh" "$b" "$p")
            [[ -z $ctl ]] || ctls+=("$ctl")
        done
    fi
    "${run[@]}" "$repo/build/lib/strictcheck.sh" "$1" "$sw" "${ctls[@]}" ||
        die "$2 lacks what the strict mixer or the remote switch needs"
    echo "fw-$b: mixer controls $( (IFS=,; echo "${ctls[*]:-none}") ) in $2, remote module $([[ -n $sw ]] && echo present || echo "not needed")"
}

launch_check() {
    local run=()
    [[ ${2:-} != sudo ]] || run=(sudo -n)
    "$repo/build/lib/trait.sh" "$b" kRtGrant > /dev/null || die "no kRtGrant in the $b board facts"
    [[ $("$repo/build/lib/trait.sh" "$b" kRtGrant) == 1 ]] || return 0
    "${run[@]}" "$repo/build/lib/launchcheck.sh" "$1" ||
        die "the launch chain changes the player's uid, capabilities, limits, cgroup, RT runtime or SELinux state"
    echo "fw-$b: the player starts from rcS, S92 and funeos.sh with init's uid, capabilities and limits," \
        "no cgroup, RT runtime or SELinux change"
}

cmd_verify() {
    local bad s92 p type mode from base want have got id web dhcp fsckid f mo inits bs reports rc x
    t=$dir/verify
    [[ -f $out ]] || die "no $out, run build/$b/fw.sh pack"
    hook_kernel check
    hook_kernel sets
    release "$dir"
    sudo -n rm -rf "$t"
    mkdir -p "$t/iso" "$t/rs" "$t/rn"
    trap 'release "$dir"' EXIT
    iso_mount "$out" "$t/iso"
    files() { (cd "$1" && find . -type f | sed -E 's/\.[0-9a-f]{32}$//; s/\.[0-9]{4}$/.N/' | LC_ALL=C sort -u); }
    if [[ -n $compat ]]; then
        cmp -s <(printf '%s\n' "$compat") "$t/iso/ota_v0/ota_compatibility.in" ||
            die "ota_v0/ota_compatibility.in is not the ota_compat line of $recipe"
    else
        [[ ! -e $t/iso/ota_v0/ota_compatibility.in ]] || die "ota_v0/ota_compatibility.in in the image, $recipe has no ota_compat line"
    fi
    ota_added_check "$t/iso" "$out"
    diff <({
        files "$u/iso"
        ota_added
    } | LC_ALL=C sort -u) <(files "$t/iso") || die "iso file set differs from stock and $(ota_added | tr '\n' ' ')"
    cmp -s "$u/iso/ota_config.in" "$t/iso/ota_config.in" && cmp -s "$u/iso/ota_v0/ota_v0.ok" "$t/iso/ota_v0/ota_v0.ok" ||
        die "ota_config.in or ota_v0.ok differs from stock"
    mask() {
        sed -E '/^img_name=(rootfs|xImage)/,/^$/ s/^img_(size|md5)=.*/img_\1=X/' "$1"
    }
    diff <(mask "$u/iso/ota_v0/ota_update.in") <(mask "$t/iso/ota_v0/ota_update.in") ||
        die "ota_update.in differs from stock beyond the rootfs and kernel size and md5"
    echo "fw-$b: iso file set as stock with $(ota_added | tr '\n' ' ')and" \
        "ota_config.in, ota_v0.ok and ota_update.in as stock"
    walk "$t/iso/ota_v0" xImage "$t/xImage"
    walk "$t/iso/ota_v0" rootfs.squashfs "$t/rootfs.squashfs"
    cmp -s "$t/xImage" "$(hook_kernel ximage)" || die "xImage differs from $(hook_kernel ximage)"
    hook_kernel image "$t/xImage"
    python3 - "$t/xImage" <<'EOF' || die "xImage has no MemAvailable in /proc/meminfo, the service manager reads it"
import sys, zlib
d = open(sys.argv[1], "rb").read()
k = zlib.decompressobj(31).decompress(d[d.find(b"\x1f\x8b\x08"):])
sys.exit(b"MemAvailable:" not in k)
EOF
    (( $(stat -c %s "$t/rootfs.squashfs") <= mtd2 )) || die "rootfs above $mtd2 bytes"
    fit "$(stat -c %s "$t/rootfs.squashfs")"
    [[ $(od -An -tu2 -j20 -N2 "$t/rootfs.squashfs") == "$(od -An -tu2 -j20 -N2 "$u/rootfs.squashfs")" ]] ||
        die "squashfs compression differs from stock"
    bs=$(od -An -tu4 -j12 -N4 "$t/rootfs.squashfs" | tr -d ' ')
    (( bs >= 4096 && bs <= 131072 && (bs & (bs - 1)) == 0 )) ||
        die "squashfs block $bs bytes, not a power of two from 4096 to 131072"
    (( bs == block )) || die "squashfs block $bs bytes, the recipe packs $block"
    echo "fw-$b: xImage as $(hook_kernel as "$t/xImage"), rootfs $(stat -c %s "$t/rootfs.squashfs") of $mtd2 bytes," \
        "$((mtd2 - room - $(stat -c %s "$t/rootfs.squashfs"))) left after $room of bad block room, $comp $((bs / 1024)) KiB blocks," \
        "compression as stock"
    sudo -n mount -t squashfs -o loop,ro "$u/rootfs.squashfs" "$t/rs"
    sudo -n mount -t squashfs -o loop,ro "$t/rootfs.squashfs" "$t/rn"
    listing "$t/rs" "$t/orig"
    listing "$t/rn" "$t/$b"
    sudo -n cmp -s "$t/rn/usr/libexec/funeos-logmask.sed" "$repo/build/rootfs/usr/libexec/funeos-logmask.sed" ||
        die "usr/libexec/funeos-logmask.sed is not the build/rootfs one"
    sudo -n cmp -s "$t/rn/usr/share/doc/funeos/licenses/linux.txt" "$repo/kernel/COPYING" ||
        die "usr/share/doc/funeos/licenses/linux.txt is not kernel/COPYING"
    { awk '{print $1}' "$dir/$b.overlay"; sed 's/ [^ ]*$//' "$dir/$b.deleted" "$dir/$b.modes"; } > "$t/files"
    while IFS= read -r p; do
        while [[ $p != . ]]; do
            p=$(dirname "$p")
            echo "$p"
        done
    done < "$t/files" | LC_ALL=C sort -u > "$t/parents"
    lines() { { diff "$1" "$2" || true; } | { grep -E '^[<>]' || true; }; }
    mask_list() {
        awk -F'\t' -v OFS='\t' 'FILENAME == ARGV[1] {p[$0] = 1; next} $2 == "d" {$6 = "*"} ($1 in p) {$7 = "*"} {print}' \
            "$t/parents" "$1"
    }
    unexpected() {
        lines "$1" "$2" | awk -v col="$3" '
            FILENAME == ARGV[1] {f[$0] = 1; next}
            {line = substr($0, 3); split(line, a, "\t"); path = col == "sha" ? substr(line, 67) : a[1]}
            !(path in f) {print}' "$t/files" -
    }
    bad=$(
        unexpected <(mask_list "$t/orig.list") <(mask_list "$t/$b.list") list
        unexpected "$t/orig.sha" "$t/$b.sha" sha
        while read -r p type mode from; do
            got=$(awk -F'\t' -v p="$p" '$1 == p {print $2, $3, $4, $5}' "$t/$b.list")
            [[ $got == "$type $mode 0 0" ]] || echo "overlay $p: image has '$got', expected '$type $mode 0 0'"
        done < "$dir/$b.overlay"
        while read -r base p from; do
            want=$(sha256sum < "$base/$p" | cut -c1-64)
            have=$(awk -v p="./$p" '$2 == p {print $1}' "$t/$b.sha")
            [[ $have == "$want" ]] || echo "overlay $p: image sha256 '$have', source '$want'"
        done < <(sources)
        while IFS= read -r p; do
            type=${p##* }
            p=${p% *}
            awk -F'\t' -v p="$p" -v t="$type" '$1 == p && $2 == t {f = 1} END {exit !f}' "$t/orig.list" ||
                echo "deleted $p: not a $type in stock"
            ! awk -F'\t' -v p="$p" '$1 == p {f = 1} END {exit !f}' "$t/$b.list" || echo "deleted $p: still in the image"
        done < "$dir/$b.deleted"
        while IFS= read -r p; do
            mode=${p##* }
            p=${p% *}
            from=$(awk -F'\t' -v p="$p" '$1 == p {print $3}' "$t/orig.list")
            want=$(awk -F'\t' -v p="$p" -v m="$mode" '$1 == p {print $2, m, $4, $5, $6}' "$t/orig.list")
            got=$(awk -F'\t' -v p="$p" '$1 == p {print $2, $3, $4, $5, $6}' "$t/$b.list")
            [[ -n $from && $mode == "$(printf %o $((8#$from & 8#1777)))" && $got == "$want" ]] ||
                echo "mode $p: image has '$got', stock mode '$from' without setuid and setgid is not '$mode'"
            sum() { awk -v p="$p" 'substr($0, 67) == p {print substr($0, 1, 64)}' "$1"; }
            [[ $(sum "$t/orig.sha") == "$(sum "$t/$b.sha")" ]] || echo "mode $p: content differs from stock"
        done < "$dir/$b.modes"
    )
    [[ -z $bad ]] || { echo "$bad" | head -20 >&2; die "image differs from stock beyond its overlay and deletes"; }
    echo "fw-$b: rootfs vs stock: $(wc -l < "$t/$b.list") entries, $(wc -l < "$dir/$b.overlay") overlay entries," \
        "$(wc -l < "$dir/$b.deleted") deleted, $(wc -l < "$dir/$b.modes") modes, nothing else changed"
    mapfile -t inits < <(awk -v r="$t/rn" '$2 == "f" && $1 ~ /^\.\/etc\/init\.d\/(S[^\/]*|rcS|rcK)$/ {print r substr($1, 2)}' "$dir/$b.overlay")
    init_exit "$t/rn" "${inits[@]}"
    echo "fw-$b: the ${#inits[@]} init scripts of the overlay end in exit 0"
    python3 "$repo/build/lib/rootset.py" "$u/rootfs" "$t" "$b" "$dir/$b.deleted" "$dir/$b.overlay" --image "$t/rn"
    "$repo/build/lib/svcpack.sh" verify "$b" "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b" "$t/rn"
    [[ $(sudo -n cat "$t/rn/etc/funeos/seq") == 0 ]] || ! sudo -n test -e "$t/rn/usr/bin/funeos-con" ||
        die "release image (seq $(sudo -n cat "$t/rn/etc/funeos/seq")) packs usr/bin/funeos-con"
    bad=$(sudo -n find "$t/rn" -perm /6000 -printf '/%P\n')
    [[ -z $bad ]] || die "setuid or setgid in the image: $(echo $bad)"
    ! sudo -n test -e "$t/rn/module_driver/vendor" || die "module_driver/vendor/ in the image"
    grep -qxE 'Xattrs are not stored|Number of xattr ids 0' <<< "$(sudo -n unsquashfs -s "$t/rootfs.squashfs")" || die "xattrs in the image"
    sudo -n awk -F: '$1 == "root" {r = $2 ~ /^[*!]/} $2 == "" {e = 1} END {exit e || !r}' "$t/rn/etc/shadow" ||
        die "/etc/shadow leaves root unlocked or a password empty"
    sudo -n awk -F: '$2 != "x" {f = 1} END {exit f}' "$t/rn/etc/passwd" || die "/etc/passwd holds a password field other than x"
    bad=$(sudo -n find "$t/rn" \( -iname '*mtd0w*' -o -iname '*mtd0*.sh' \) -printf '/%P\n')
    [[ -z $bad ]] || die "the mtd0 write helper in the image: ${bad//$'\n'/ }"
    sudo -n true || die "sudo -n refused, the mtd0 write helper's marker search cannot run"
    rc=0
    bad=$(sudo -n grep -rlaF -D skip -e funeos-mtd0-writer "$t/rn") || rc=$?
    bad=${bad//"$t/rn"/}
    ((rc != 0)) || die "the mtd0 write helper's marker in the image: ${bad//$'\n'/ }"
    ((rc == 1)) || die "the mtd0 write helper's marker search failed"
    echo "fw-$b: no setuid or setgid files ($(wc -l < "$dir/$b.modes") stripped from stock), no xattrs," \
        "root password locked, no mtd0 write helper or its marker"
    s92=$(sudo -n cat "$t/rn/etc/init.d/S92_03_start_music_player" "$t/rn/etc/funeos/board")
    grep -qF '( setsid -- /usr/bin/funeos.sh' <<< "$s92" && grep -qx "$b" <<< "$s92" ||
        die "S92 does not start the launcher with the $b board"
    sudo -n grep -qF '"$r/usr/bin/adbon"' "$t/rn/usr/bin/funeos.sh" || die "the launcher does not start adb"
    [[ -z $(sudo -n find "$t/rn/etc/init.d" -maxdepth 1 -name 'S92*' ! -name S92_03_start_music_player) ]] ||
        die "another S92 script"
    launch_check "$t/rn" sudo
    host_check "$t/rn" sudo
    absent=$(dev_paths)
    for p in "${execs[@]}"; do
        ! grep -qxF -- "$p" <<< "$absent" || continue
        sudo -n test -x "$t/rn/$p" || die "$p not executable in the image"
    done
    "$repo/build/lib/adbdcheck.sh" "$t/rn/usr/bin/adbd" "$arch" || die "usr/bin/adbd fails adbdcheck"
    id=$(mtp_id)
    sudo -n grep -qx "mtp:x:$id:$id:mtp:/:/bin/false" "$t/rn/etc/passwd" && sudo -n grep -qx "mtp:x:$id:" "$t/rn/etc/group" ||
        die "no mtp user and group $id in the image"
    [[ $(sudo -n awk -F: -v id="$id" '$3 == id' "$t/rn/etc/passwd" "$t/rn/etc/group" | wc -l) == 2 ]] ||
        die "id $id is used more than once in /etc/passwd or /etc/group"
    web=$(web_id)
    [[ $web =~ ^[0-9]+$ ]] || die "no kWebId in the $b board facts"
    sudo -n grep -qx "web:x:$web:$web:web:/:/bin/false" "$t/rn/etc/passwd" && sudo -n grep -qx "web:x:$web:" "$t/rn/etc/group" ||
        die "no web user and group $web in the image"
    [[ $(sudo -n awk -F: -v id="$web" '$3 == id' "$t/rn/etc/passwd" "$t/rn/etc/group" | wc -l) == 2 ]] ||
        die "id $web is used more than once in /etc/passwd or /etc/group"
    dhcp=$(dhcp_id)
    [[ $dhcp =~ ^[0-9]+$ ]] || die "no kDhcpId in the $b board facts"
    if ((dhcp > 0)); then
        sudo -n grep -qx "dhcp:x:$dhcp:$dhcp:dhcp:/:/bin/false" "$t/rn/etc/passwd" &&
            sudo -n grep -qx "dhcp:x:$dhcp:" "$t/rn/etc/group" || die "no dhcp user and group $dhcp in the image"
        [[ $(sudo -n awk -F: -v id="$dhcp" '$3 == id' "$t/rn/etc/passwd" "$t/rn/etc/group" | wc -l) == 2 ]] ||
            die "id $dhcp is used more than once in /etc/passwd or /etc/group"
    fi
    fsckid=$(fsck_id)
    [[ $fsckid =~ ^[0-9]+$ ]] || die "no kFsckId in the $b board facts"
    if ((fsckid > 0)); then
        sudo -n grep -qx "fsck:x:$fsckid:$fsckid:fsck:/:/bin/false" "$t/rn/etc/passwd" &&
            sudo -n grep -qx "fsck:x:$fsckid:" "$t/rn/etc/group" || die "no fsck user and group $fsckid in the image"
        [[ $(sudo -n awk -F: -v id="$fsckid" '$3 == id' "$t/rn/etc/passwd" "$t/rn/etc/group" | wc -l) == 2 ]] ||
            die "id $fsckid is used more than once in /etc/passwd or /etc/group"
    fi
    [[ $(sudo -n cat "$t/rn/etc/funeos/vfat.opts") == "$("$repo/build/lib/vfatopts.sh" "$b")" ]] ||
        die "vfat.opts differs from kVfatData"
    case $("$repo/build/lib/trait.sh" "$b" kPlayerKeepData) in
        0) ! sudo -n test -e "$t/rn/etc/funeos/keepdata" || die "etc/funeos/keepdata with kPlayerKeepData 0" ;;
        1) sudo -n test -f "$t/rn/etc/funeos/keepdata" || die "kPlayerKeepData 1 with no etc/funeos/keepdata" ;;
        *) die "no kPlayerKeepData in the $b board facts" ;;
    esac
    case $("$repo/build/lib/trait.sh" "$b" kExfatReadOnly) in
        0) sudo -n test -f "$t/rn/etc/funeos/exfat.rw" || die "kExfatReadOnly 0 with no etc/funeos/exfat.rw" ;;
        1) ! sudo -n test -e "$t/rn/etc/funeos/exfat.rw" || die "etc/funeos/exfat.rw with kExfatReadOnly 1" ;;
        *) die "no kExfatReadOnly in the $b board facts" ;;
    esac
    [[ $(sudo -n cat "$t/rn/etc/funeos/seq") == "$(cat "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/seq")" ]] ||
        die "/etc/funeos/seq differs from the player build"
    [[ $(sudo -n cat "$t/rn/etc/funeos/datatable") == "$(cat "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/datatable")" ]] ||
        die "/etc/funeos/datatable differs from the player build"
    [[ $(sudo -n cat "$t/rn/etc/funeos/formats") == "$(cat "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/formats")" ]] ||
        die "/etc/funeos/formats differs from the player build"
    tar_rows "$t/rn" sudo -n
    [[ $(sudo -n cat "$t/rn/etc/funeos/build") == "$(sudo -n md5sum < "$t/rn/usr/bin/funeos" | cut -c1-32)" ]] ||
        die "/etc/funeos/build is not the md5 of usr/bin/funeos"
    hooks_check "$t/rn/usr/bin/funeos" usr/bin/funeos
    f=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/devctl
    [[ -f $f ]] || die "no $f, run BOARD=$b player/build.sh $arch"
    devctl_check "$t/rn/usr/bin/funeos" usr/bin/funeos "$(cat "$f")"
    for p in $(conf devonly); do
        if [[ $(cat "$f") == 1 ]]; then
            sudo -n test -e "$t/rn/$p" || die "$p is not in the dev control image"
        else
            ! sudo -n test -e "$t/rn/$p" || die "$p is in an image without the dev control"
        fi
    done
    [[ $(sudo -n cat "$t/rn/etc/funeos/card.opts") == "$("$repo/build/lib/vfatopts.sh" "$b" group)" ]] ||
        die "card.opts differs from kCardGroup"
    sudo -n "$repo/build/lib/buscheck.sh" "$t/rn/etc/funeos-bt" || die "the system bus policy lets another uid in"
    sudo -n "$repo/build/lib/devcheck.sh" "$t/rn" "$repo/$(conf busybox | awk '{print $5}')" || die "/dev is not the kernel's devtmpfs alone"
    for mo in "$("$repo/build/lib/vfatopts.sh" "$b")" "$("$repo/build/lib/vfatopts.sh" "$b" group)"; do
        [[ ,$mo, == *,gid=$id,* && ,$mo, == *,fmask=0007,* && ,$mo, == *,dmask=0007,* && ,$mo, == *,noatime,* ]] ||
            die "the card mount options $mo do not carry gid=$id, fmask=0007, dmask=0007 and noatime"
    done
    [[ ,$("$repo/build/lib/vfatopts.sh" "$b" group), == *,nodelayed_meta,* ]] ||
        die "card.opts does not turn exFAT delayed metadata off"
    [[ ,$("$repo/build/lib/vfatopts.sh" "$b"), != *,nodelayed_meta,* ]] || die "vfat.opts carries nodelayed_meta, vfat refuses it"
    echo "fw-$b: S92 starts funeos.sh, the launcher runs adbon first, adb and recovery tools in place"
    player_faces "$t/rn" "the image" sudo
    font_check "$t/rn" "the image" sudo
    fall_check "$t/rn/usr/resource/fonts" sudo
    echo "fw-$b: usr/resource/fonts ${fallnames[*]%%:*}, sha256 as the player/build.sh pins"
    for f in "${fallnames[@]}"; do
        sudo -n cmp -s "$t/rn/usr/resource/fonts/${f%%:*}" "$dir/gen/usr/resource/fonts/${f%%:*}" ||
            die "usr/resource/fonts/${f%%:*} is not the player/build.sh ${f#*:} one"
    done
    for f in "${mtdtools[@]}"; do
        sudo -n cmp -s "$t/rn/usr/sbin/$f" "$dir/gen/usr/sbin/$f" || die "usr/sbin/$f is not the build/pkg/mtd-utils.sh one"
        ! sudo -n cmp -s "$t/rn/usr/sbin/$f" "$u/rootfs/usr/sbin/$f" || die "usr/sbin/$f is the stock one"
        echo "fw-$b: usr/sbin/$f mtd-utils $(sudo -n md5sum < "$t/rn/usr/sbin/$f" | cut -c1-32)"
    done
    x=$("$repo/build/lib/trait.sh" "$b" kMkfsExfat) || die "no kMkfsExfat in the $b board facts"
    if [[ -n $x ]]; then
        sudo -n cmp -s "$t/rn$x" "$dir/gen$x" || die "${x#/} is not the build/pkg/exfatprogs.sh one"
        echo "fw-$b: ${x#/} exfatprogs $(sudo -n md5sum < "$t/rn$x" | cut -c1-32)"
    else
        ! sudo -n test -e "$t/rn/usr/sbin/mkfs.exfat" || die "usr/sbin/mkfs.exfat in the image, kMkfsExfat is empty"
    fi
    x=$("$repo/build/lib/trait.sh" "$b" kFsckExfat) || die "no kFsckExfat in the $b board facts"
    if [[ -n $x ]]; then
        ((fsckid > 0)) || die "kFsckId $fsckid in the $b board facts, ${x#/} runs as an account with an id above 0"
        sudo -n cmp -s "$t/rn$x" "$dir/gen$x" || die "${x#/} is not the build/pkg/exfatprogs.sh one"
        [[ $(sudo -n stat -c '%u %g %a' "$t/rn${x%/*}" "$t/rn$x") == "0 0 111"$'\n'"0 0 755" ]] ||
            die "${x%/*} is not root 0111 with ${x##*/} root 0755 in the image"
        [[ $(sudo -n find "$t/rn${x%/*}" -mindepth 1 -printf '%P\n') == "${x##*/}" ]] ||
            die "${x%/*} holds more than ${x##*/} in the image"
        echo "fw-$b: ${x#/} exfatprogs $(sudo -n md5sum < "$t/rn$x" | cut -c1-32), alone in ${x%/*} root 0111, uid $fsckid"
    else
        ! sudo -n test -e "$t/rn/usr/sbin/fsck.exfat" || die "usr/sbin/fsck.exfat in the image, kFsckExfat is empty"
        ! sudo -n test -e "$t/rn/usr/lib/funeos/fsck" || die "usr/lib/funeos/fsck in the image, kFsckExfat is empty"
    fi
    sudo -n cmp -s "$t/rn/bin/busybox" "$dir/gen/bin/busybox" || die "bin/busybox is not the build/pkg/busybox.sh one"
    ! sudo -n cmp -s "$t/rn/bin/busybox" "$u/rootfs/bin/busybox" || die "bin/busybox is the stock one"
    sudo -n grep -qaF 'relayed packet, ignoring' "$t/rn/bin/busybox" || die "bin/busybox has no relay drop"
    sudo -n python3 "$repo/build/lib/bblinks.py" "$t/rs" "$t/rn" || die "a stock busybox link does not reach an applet"
    sudo -n env FUNEOS_PLAYER_OUT="${FUNEOS_PLAYER_OUT:-$repo/player/out}" python3 "$repo/build/lib/shcmds.py" \
        --stock "$t/rs" "$t/rn" "$t/rn/bin/busybox" "$b" ||
        die "shcmds.py failed, see its lines above"
    echo "fw-$b: bin/busybox busybox.sh $arch $(sudo -n md5sum < "$t/rn/bin/busybox" | cut -c1-32)"
    sudo -n cmp -s "$t/rn/usr/bin/bootmode.sh" "$repo/build/x1600/rootfs/usr/bin/bootmode.sh" ||
        die "usr/bin/bootmode.sh is not the build/x1600/rootfs one"
    sudo -n cmp -s "$t/rn/etc/init.d/S11jpeg_display_shell" "$repo/build/x1600/rootfs/etc/init.d/S11jpeg_display_shell" ||
        die "etc/init.d/S11jpeg_display_shell is not the build/x1600/rootfs one"
    if [[ " ${tools[*]} " == *" funeos-rescue "* ]]; then
        sudo -n cmp -s "$t/rn/usr/bin/funeos-rescue" "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/$arch/funeos-rescue" ||
            die "usr/bin/funeos-rescue is not the player build's"
        sudo -n cmp -s "$t/rn/etc/init.d/S12z_funeos_rescue" "$repo/build/x1600/rootfs/etc/init.d/S12z_funeos_rescue" ||
            die "etc/init.d/S12z_funeos_rescue is not the build/x1600/rootfs one"
        sudo -n cmp -s "$t/rn/usr/libexec/funeos-datafw" "$repo/build/rootfs/usr/libexec/funeos-datafw" ||
            die "usr/libexec/funeos-datafw is not the build/rootfs one"
        if [[ $(conf rescue_form) == logo ]]; then
            sudo -n test -f "$t/rn/etc/funeos/rescue.logo" || die "rescue_form logo with no etc/funeos/rescue.logo"
        else
            ! sudo -n test -e "$t/rn/etc/funeos/rescue.logo" || die "etc/funeos/rescue.logo with no rescue_form logo"
        fi
        echo "fw-$b: funeos-rescue, S12z and funeos-datafw from the build, rescue key form $([[ $(conf rescue_form) == logo ]] && echo logo || echo power)"
    fi
    for p in etc/logo1.jpeg etc/logo2.jpeg etc/funeos/logo-stock.jpeg; do
        ! sudo -n test -e "$t/rn/$p" || die "$p in the image"
    done
    echo "fw-$b: S11 from build/x1600/rootfs, no logo1.jpeg, logo2.jpeg or logo-stock.jpeg"
    strict_check "$t/rn" "the image" sudo
    for f in "${coex[@]}"; do
        [[ $(sudo -n grep -c "^${f%%=*}=" "$t/rn/$nvram") == 1 ]] && sudo -n grep -qx "$f"$'\r' "$t/rn/$nvram" ||
            die "$nvram does not hold exactly one $f"
    done
    echo "fw-$b: $nvram holds ${coex[*]}"
    have=$(sudo -n md5sum < "$t/rn/$wpa_path" | cut -c1-32)
    [[ $have == "$wpa_md5" ]] ||
        die "$wpa_path md5 $have, funeos-wifi's bss_wpa 200 is the default of the stock $wpa_md5"
    echo "fw-$b: $wpa_path is the stock $wpa_md5"
    python3 "$repo/build/lib/cywdhdfix.py" "$u/rootfs/$cywdhd" "$t/cywdhd.ko" > /dev/null ||
        die "build/lib/cywdhdfix.py refuses $u/rootfs/$cywdhd"
    sudo -n cmp -s "$t/rn/$cywdhd" "$t/cywdhd.ko" ||
        die "$cywdhd is not the build/lib/cywdhdfix.py patch of the stock module"
    echo "fw-$b: $cywdhd patched by build/lib/cywdhdfix.py, sha256 $(sha256sum < "$t/cywdhd.ko" | cut -c1-64)"
    f=$(tag_of <(sudo -n cat "$t/rn/usr/bin/funeos"))
    [[ -n $f && $(sudo -n cat "$t/rn/etc/funeos/version") == "$f" ]] ||
        die "/etc/funeos/version is not the FUNEOS_VERSION ${f:-none} of usr/bin/funeos"
    bad=$({ diff <(id_root "$t/rn") "$t/iso/funeos.id" || (($? == 1)); } | sed -n '/^[<>]/p' | tr '\n' ' ') ||
        die "funeos.id does not compare with the rootfs"
    [[ -z $bad ]] || die "funeos.id differs from the rootfs: $bad"
    echo "fw-$b: funeos.id names the rootfs: $(tr '\n' ' ' < "$t/iso/funeos.id")"
    changes_cut "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b" "$f" "$t/changes.want"
    sudo -n cat "$t/rn/etc/funeos/changes" | cmp -s - "$t/changes.want" &&
        cmp -s "$t/iso/funeos.changes" "$t/changes.want" ||
        die "/etc/funeos/changes or funeos.changes is not the cut of build/release/changes.txt"
    echo "fw-$b: /etc/funeos/changes and funeos.changes are the cut at its seq, $(wc -l < "$t/changes.want") lines"
    hook_kernel verify
    hook_verify_extra
    reports=()
    for f in "$kernel/report.txt" "$kernel/r1/report.txt"; do
        [[ ! -f $f ]] || reports+=("$f")
    done
    sudo -n env FUNEOS_CACHE="${FUNEOS_CACHE:-$HOME/.cache/funeos}" python3 "$repo/build/lib/audiopath.py" "$b" "$t/rn" \
        "$dir/$b.overlay" "$u/rootfs" "${reports[@]}" || die "the audio path holds stock bytes"
    echo "fw-$b: verify ok $out md5 $(md5sum < "$out" | cut -c1-32)"
}

cmd_info() {
    local img=${1:-} want=${2:-} m ib bld bin seq ver sums n tag tk fs id=no tr=no bad dc=0 dl=absent
    [[ -f $img ]] || die "info: no image ${img:-given}"
    [[ -f $u/iso/ota_config.in && -f $u/iso/ota_v0/ota_update.in ]] || die "info: no stock iso in $u/iso, run build/$b/fw.sh unpack"
    it=$(mktemp -d "${TMPDIR:-$work}/fwinfo.XXXXXX")
    trap 'sudo -n umount "$it/iso" 2> /dev/null; grep -qF " $it/iso " /proc/mounts || rm -rf "${it:?}"' EXIT
    mkdir "$it/iso"
    sudo -n mount -o loop,ro "$img" "$it/iso" || die "info: $img does not mount"
    files() { (cd "$1" && find . -type f | sed -E 's/\.[0-9a-f]{32}$//; s/\.[0-9]{4}$/.N/' | LC_ALL=C sort -u); }
    [[ -f $it/iso/funeos.id ]] && id=yes
    if [[ -e $it/iso/ota_v0/ota_compatibility.in ]]; then
        [[ -n $compat ]] || die "info: $img carries ota_v0/ota_compatibility.in, $recipe has no ota_compat line"
        cmp -s <(printf '%s\n' "$compat") "$it/iso/ota_v0/ota_compatibility.in" ||
            die "info: $img ota_v0/ota_compatibility.in is not the ota_compat line of $recipe"
    fi
    ota_added_check "$it/iso" "info: $img"
    diff <(files "$u/iso" | grep -vxF -f <(ota_added)) <(files "$it/iso" | grep -vxF -f <(ota_added)) \
        > /dev/null || die "info: $img iso file set differs from stock and $(ota_added | tr '\n' ' ')"
    cmp -s "$u/iso/ota_config.in" "$it/iso/ota_config.in" && cmp -s "$u/iso/ota_v0/ota_v0.ok" "$it/iso/ota_v0/ota_v0.ok" ||
        die "info: $img ota_config.in or ota_v0.ok differs from stock"
    mask() { sed -E '/^img_name=(rootfs|xImage)/,/^$/ s/^img_(size|md5)=.*/img_\1=X/' "$1"; }
    diff <(mask "$u/iso/ota_v0/ota_update.in") <(mask "$it/iso/ota_v0/ota_update.in") > /dev/null ||
        die "info: $img ota_update.in differs from stock beyond the rootfs and kernel size and md5"
    walk "$it/iso/ota_v0" xImage "$it/xImage" >&2
    walk "$it/iso/ota_v0" rootfs.squashfs "$it/rootfs.squashfs" >&2
    m=$(md5sum < "$img" | cut -c1-32)
    sums=$(dirname "$img")/MD5SUMS
    if [[ -f $sums ]]; then
        n=$(basename "$img")
        [[ $(awk -v n="$n" '{f = $2; sub(/^\*/, "", f); sub(/^\.\//, "", f)} f == n {print $1}' "$sums") == "$m" ]] || die "info: $img md5 $m is not its MD5SUMS line"
    fi
    unsquashfs -q -d "$it/rn" "$it/rootfs.squashfs" etc/funeos/board etc/funeos/build etc/funeos/seq usr/bin/funeos > /dev/null ||
        die "info: $img rootfs does not unpack"
    ib=$(cat "$it/rn/etc/funeos/board")
    bld=$(cat "$it/rn/etc/funeos/build")
    seq=$(cat "$it/rn/etc/funeos/seq")
    unsquashfs -q -d "$it/rk" "$it/rootfs.squashfs" etc/funeos/testkey etc/funeos/version etc/funeos/board etc/funeos/build \
        etc/funeos/seq usr/libexec/funeos-cardfw usr/bin/funeos-rescue usr/bin/funeos-fwsig usr/bin/funeos-devctl \
        > /dev/null 2>&1 || true
    tk=$(cat "$it/rk/etc/funeos/testkey" 2> /dev/null) || tk=none
    fs=none
    if [[ -f $it/rk/usr/bin/funeos-fwsig ]]; then
        fs=$(md5sum < "$it/rk/usr/bin/funeos-fwsig" | cut -c1-32)
        [[ -z ${FUNEOS_INFO_FWSIG:-} ]] || cp "$it/rk/usr/bin/funeos-fwsig" "$FUNEOS_INFO_FWSIG" ||
            die "info: usr/bin/funeos-fwsig of $img not copied to $FUNEOS_INFO_FWSIG"
    fi
    bin=$(md5sum < "$it/rn/usr/bin/funeos" | cut -c1-32)
    [[ $ib == "$b" ]] || die "info: $img is for board '$ib', not $b"
    [[ $bld == "$bin" ]] || die "info: $img etc/funeos/build $bld is not the md5 $bin of usr/bin/funeos"
    hooks_check "$it/rn/usr/bin/funeos" "info: $img usr/bin/funeos"
    [[ ! -e $it/rk/usr/bin/funeos-devctl ]] || dc=1 dl=packed
    devctl_check "$it/rn/usr/bin/funeos" "info: $img usr/bin/funeos (usr/bin/funeos-devctl $dl)" "$dc" 0
    ver=$(sed -n 's/^FUNEOS_VERSION //p' < <(strings -n 8 "$it/rn/usr/bin/funeos") | LC_ALL=C sort -u)
    [[ $ver != *$'\n'* ]] || die "info: $img usr/bin/funeos carries more than one version tag: ${ver//$'\n'/ }"
    if [[ -n $ver ]]; then
        tag=yes
        [[ -z $want || $ver == "$want" ]] || die "info: $img is version $ver, not $want"
    else
        tag=no
        if [[ -n $want ]]; then
            grep -qxF -- "$want" < <(strings -n 3 "$it/rn/usr/bin/funeos") || die "info: $img usr/bin/funeos does not carry the version $want"
            ver=$want
        fi
    fi
    if [[ $id == yes ]]; then
        [[ $tag == yes && $(cat "$it/rk/etc/funeos/version" 2> /dev/null) == "$ver" ]] ||
            die "info: $img has a funeos.id, its etc/funeos/version is not the FUNEOS_VERSION ${ver:-none} of usr/bin/funeos"
        bad=$({ diff <(id_root "$it/rk") "$it/iso/funeos.id" || (($? == 1)); } | sed -n '/^[<>]/p' | tr '\n' ' ') ||
            die "info: $img funeos.id does not compare with its rootfs"
        [[ -z $bad ]] || die "info: $img funeos.id differs from its rootfs: $bad"
    fi
    trailer_of "$img" && tr=yes
    echo "board $ib"
    echo "build $bld"
    echo "seq $seq"
    echo "testkey ${tk:-none}"
    echo "version ${ver:-unknown}"
    echo "tag $tag"
    echo "md5 $m"
    echo "size $(stat -c %s "$img")"
    echo "id $id"
    echo "trailer $tr"
    echo "fwsig $fs"
}

package() {
    [[ " ${packages[*]} " == *" $1 "* ]]
}

e2fs_host() {
    e2h=$("$repo/build/pkg/e2fsprogs.sh" host) || die "build/pkg/e2fsprogs.sh host failed"
}

ext4_pack() {
    local stage=$1 img=$2 size=$3 journal=$4 stamp=$5 h u s o=()
    (( size > 0 && size % 4096 == 0 )) || die "${img##*/}: size $size is not a whole number of 4096 byte blocks"
    lfm_scan_stage "$stage" "$lfm_gen" || die "the Last.fm scan of $stage failed"
    h=$( (cd "$stage" && find . -printf '%p %y %m %l\n' | LC_ALL=C sort && find . -type f -print0 | LC_ALL=C sort -z |
        xargs -0 -r md5sum) | sha256sum | cut -c1-64)
    u=${h:0:8}-${h:8:4}-${h:12:4}-${h:16:4}-${h:20:12}
    s=${h:32:8}-${h:40:4}-${h:44:4}-${h:48:4}-${h:52:12}
    [[ $journal == yes ]] || o=(-O ^has_journal)
    rm -f "$img"
    truncate -s "$size" "$img"
    "${pm[@]}" unshare env MKE2FS_CONFIG="$rdir/rootfs/etc/mke2fs.conf" SOURCE_DATE_EPOCH="$epoch" LC_ALL=C \
        "$e2h/mke2fs" -q -F -t ext4 -T default -b 4096 -m 0 -e remount-ro -U "$u" -E "hash_seed=$s" "${o[@]}" -d "$stage" \
        "$img" $((size / 4096)) > /dev/null ||
        die "mke2fs of ${img##*/} from $stage failed"
    [[ $stamp == yes ]] || return 0
    truncate -s $((size + 4096)) "$img"
    printf 'funeos-system %s %s\n' "$u" $((size / 4096)) | dd of="$img" bs=4096 seek=$((size / 4096)) conv=notrunc status=none
}

ext4_mode() {
    local img=$1 p=$2 m=$3 err
    err=$(SOURCE_DATE_EPOCH="$epoch" LC_ALL=C "$e2h/debugfs" -w -R "sif $p mode $m" "$img" 2>&1 > /dev/null) ||
        die "${img##*/}: debugfs sif $p mode $m failed"
    err=$(grep -v '^debugfs ' <<< "$err" || true)
    [[ -z $err ]] || die "${img##*/}: debugfs sif $p mode $m: ${err//$'\n'/ }"
}

ext4_check() {
    local w n=0
    [[ $(od -An -tx1 -j1080 -N2 "$1" | tr -d ' \n') == 53ef ]] || die "$2 has no ext4 magic 0xEF53 at byte 1080"
    for w in $("$e2h/dumpe2fs" -h "$1" 2> /dev/null | sed -n 's/^Filesystem features: *//p'); do
        [[ " ${ext4feat[*]} " == *" $w "* ]] || die "$2 has ext4 feature $w, which the ext4_features line of $recipe does not list"
        n=$((n + 1))
    done
    (( n > 0 )) || die "no ext4 features read from $2"
    echo "fw-$b: $2 ext4, its $n features within ext4_features"
}

ext4_ls() {
    python3 - "$e2h/debugfs" "$1" "$2" <<'EOF' || die "${1##*/}: the debugfs walk failed"
import stat, subprocess, sys
debugfs, img, out = sys.argv[1:4]
rows, todo = [], ["/"]
while todo:
    d = todo.pop()
    r = subprocess.run([debugfs, "-R", f"ls -p {d}", img], capture_output=True, text=True)
    err = [l for l in r.stderr.splitlines() if not l.startswith("debugfs ")]
    if r.returncode != 0 or err:
        sys.exit(f"debugfs ls -p {d}: rc {r.returncode} {' '.join(err)}")
    for line in r.stdout.splitlines():
        f = line.split("/")
        if len(f) < 7 or f[1] == "0" or f[5] in ("", ".", ".."):
            continue
        mode, p = int(f[2], 8), d.rstrip("/") + "/" + f[5]
        rows.append(f"{stat.filemode(mode)} {f[3]}/{f[4]} .{p}")
        if stat.S_ISDIR(mode):
            todo.append(p)
with open(out, "w") as w:
    w.write("".join(r + "\n" for r in sorted(rows)))
EOF
}

stage_inputs() {
    local f a want
    o=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b
    adbd=${FUNEOS_ADBD_OUT:-$repo/build/pkg/adbd/out}
    mtp=${FUNEOS_MTP_OUT:-$repo/player/mtp/out}
    bb=$(BOARD=${rdir##*/} FUNEOS_WORK=$repo/work "$repo/build/pkg/busybox.sh" "$arch")
    bb=${bb%/bin}
    e2fs=$("$repo/build/pkg/e2fsprogs.sh" "$arch")
    mkexf=$("$repo/build/lib/trait.sh" "$b" kMkfsExfat) || die "no kMkfsExfat in the $b board facts"
    ckexf=$("$repo/build/lib/trait.sh" "$b" kFsckExfat) || die "no kFsckExfat in the $b board facts"
    exf=
    if [[ -n $mkexf || -n $ckexf ]]; then
        exf=$(FUNEOS_PKG_ARCH=$arch "$repo/build/pkg/exfatprogs.sh" | tail -n 1) || die "build/pkg/exfatprogs.sh failed"
    fi
    if [[ $arch == a32 ]]; then
        glibc=$(FUNEOS_PKG_ARCH=$arch "$repo/build/pkg/glibc.sh") || die "build/pkg/glibc.sh failed"
    fi
    if package wifi; then
        wpa=$(FUNEOS_PKG_ARCH=$arch "$repo/build/pkg/wpa_supplicant.sh")
    fi
    [[ $fs != ext4 ]] || e2fs_host
    bt=${FUNEOS_BT_OUT:-$repo/player/bt/out-$arch}
    if package bt; then
        for f in bluetoothd bluealsad btattach btmgmt dbus-daemon; do
            [[ -f $bt/bin/$f ]] || die "no $bt/bin/$f, run BOARD=$b player/bt/build.sh"
        done
        BOARD=$b FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
    fi
    hook_kernel inputs
    fonts=("${fontnames[@]/#/$o/fonts/}")
    sysfonts=("${sysfontnames[@]/#/$o/fonts/}")
    fall=()
    for f in "${fallnames[@]}"; do
        fall+=("$o/fallback/${f%%:*}")
    done
    toolpaths=()
    for f in "${tools[@]}"; do
        if [[ $arch == a32 && $f == funeos-gl ]]; then
            toolpaths+=("$o/a32g/$f")
        else
            toolpaths+=("$o/$arch/$f")
        fi
    done
    want=("${toolpaths[@]}" "$o/seq" "$o/devctl" "$o/datatable" "$o/formats" "${fonts[@]}" "${sysfonts[@]}"
        "${fall[@]}")
    if package ca; then
        want+=("$o/ca/ca.der" "$o/ca/ca.idx")
    fi
    if package web; then
        want+=("$o/$arch/funeos-web" "$o/web/manifest")
    fi
    fxid=$(fx_id)
    [[ $fxid =~ ^[0-9]+$ ]] || die "no kFxId in the $b board facts"
    ((fxid == 0)) || want+=("$o/$arch/funeos-fx")
    for f in "${want[@]}"; do
        [[ -f $f ]] || die "no $f, run BOARD=$b player/build.sh $arch"
    done
    if package web; then
        web_budget "$o"
    fi
    release_keys "$o"
    hooks_check "$o/$arch/funeos" "$o/$arch/funeos"
    devctl_check "$o/$arch/funeos" "$o/$arch/funeos" "$(cat "$o/devctl")"
    for f in "${toolpaths[@]}"; do
        size_check "$f"
    done
    if package bt; then
        BOARD=$b FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || exit 1
    fi
    "$repo/build/pkg/adbd/build.sh" "$arch" || die "build/pkg/adbd/build.sh $arch failed"
    if package mtp; then
        [[ -f $mtp/$arch/umtprd ]] || die "no $mtp/$arch/umtprd, run BOARD=$b player/mtp/build.sh $arch"
    fi
    [[ -f $bb/busybox.links ]] || die "no $bb/busybox.links, run BOARD=${rdir##*/} build/pkg/busybox.sh $arch"
    for a in "${accts[@]}"; do
        case $a in
            mtp)
                id=$(mtp_id)
                [[ $id =~ ^[0-9]+$ ]] || die "no kMtpId in the $b board facts"
                ;;
            gl)
                gl=$("$repo/build/lib/trait.sh" "$b" kGlId || true)
                [[ $gl =~ ^[0-9]+$ ]] || die "no kGlId in the $b board facts"
                (( gl > 0 )) || die "kGlId $gl in the $b board facts, the gl account needs an id above 0"
                ;;
            web)
                web=$(web_id)
                [[ $web =~ ^[0-9]+$ ]] || die "no kWebId in the $b board facts"
                (( web > 0 )) || die "kWebId $web in the $b board facts, the web account needs an id above 0"
                ;;
            dhcp)
                dhcp=$(dhcp_id)
                [[ $dhcp =~ ^[0-9]+$ ]] || die "no kDhcpId in the $b board facts"
                (( dhcp > 0 )) || die "kDhcpId $dhcp in the $b board facts, the dhcp account needs an id above 0"
                ;;
            fsck)
                [[ -n $ckexf ]] || die "$recipe names account fsck, kFsckExfat is empty in the $b board facts"
                fsckid=$(fsck_id)
                [[ $fsckid =~ ^[0-9]+$ ]] || die "no kFsckId in the $b board facts"
                (( fsckid > 0 )) || die "kFsckId $fsckid in the $b board facts, the fsck account needs an id above 0"
                ;;
            fx) ((fxid > 0)) || die "$recipe names account fx, kFxId is 0 in the $b board facts" ;;
            *) die "$recipe names account $a, want mtp, gl, web, dhcp, fsck or fx" ;;
        esac
    done
    [[ $fxid == 0 || " ${accts[*]} " == *" fx "* ]] || die "$recipe has no fx account, the sound effects helper runs as it"
    [[ -z $ckexf || " ${accts[*]} " == *" fsck "* ]] || die "$recipe has no fsck account, ${ckexf#/} runs as it"
    [[ $(dhcp_id) == 0 || " ${accts[*]} " == *" dhcp "* ]] ||
        die "$recipe has no dhcp account, the web ui over usb runs udhcpd as it"
    [[ -z $(for a in "${accts[@]}"; do account "$a"; done | LC_ALL=C sort | uniq -d) ]] ||
        die "the ids of the accounts ${accts[*]} are not distinct"
}

fx_build() {
    local w m
    w=$(LC_ALL=C readelf -n "$1" 2> /dev/null | sed -n 's/^ *Build ID: //p') || true
    m=$("$repo/build/lib/trait.sh" "$b" kFxBuild)
    [[ -n $m && $w == "$m" ]] || die "$1 is build ${w:-unread}, not kFxBuild ${m:-unread}"
}

fx_verify() {
    local pre=$1 lib=${2:-} n r w
    n=$(fx_id)
    r=$("$repo/build/lib/trait.sh" "$b" kFxRoot) || die "no kFxRoot in the $b board facts"
    [[ $n =~ ^[1-9][0-9]*$ ]] && grep -qx "fx:x:$n:$n:fx:/:/bin/false" "$t/rn/etc/passwd" &&
        grep -qx "fx:x:$n:" "$t/rn/etc/group" || die "etc/passwd and etc/group hold no fx at kFxId ${n:-unread}"
    w=$(grep -E -- " $pre${r//./\\.}(/|$)" "$t/list" | awk '{print $1, $2, $NF}' | LC_ALL=C sort) || true
    [[ $w == "-rwxr-xr-x 0/0 $pre$r/funeos-fx"$'\n'"drwxr-xr-x 0/0 $pre$r" ]] ||
        die "$r holds more or other than funeos-fx at 0:0 755: ${w//$'\n'/ }"
    [[ -z $lib || $(sha256sum < "$lib" | cut -c1-64) == $("$repo/build/lib/trait.sh" "$b" kFxSha) ]] ||
        die "${lib#"$t/rn"} is not sha256 kFxSha"
    [[ -z $lib ]] || fx_build "$lib"
    echo "fw-$b: $r holds funeos-fx alone, 0:0 755, user and group fx $n"
}

fall_check() {
    local f want have run=()
    [[ ${2:-} == sudo ]] && run=(sudo -n)
    for f in "${fallnames[@]}"; do
        want=$(sed -n "s/^${f#*:}=//p" "$repo/player/build.sh")
        have=$("${run[@]}" sha256sum "$1/${f%%:*}" | cut -c1-64)
        [[ -n $want && $have == "$want" ]] || die "$1/${f%%:*} sha256 $have, player/build.sh pins ${f#*:}=${want:-nothing}"
    done
}

add() {
    local mode=$1 src=$2 p=$3 from=$4
    [[ ! -e $stage/$p && ! -L $stage/$p ]] || die "$p is in more than one source"
    install -D -m "$mode" "$src" "$stage/$p"
    echo "./$p f $mode $from $src" >> "$manifest"
}

link() {
    local p=$1 target=$2
    [[ ! -e $stage/$p && ! -L $stage/$p ]] || die "$p is in more than one source"
    mkdir -p "$(dirname "$stage/$p")"
    ln -s "$target" "$stage/$p"
    echo "./$p l 777 link $target" >> "$manifest"
}

gpu_floor_line() {
    local n v
    n=$("$repo/build/lib/trait.sh" "$b" kGpuFloorNode) || die "no kGpuFloorNode in the $b board facts"
    [[ -n $n ]] || return 0
    v=$("$repo/build/lib/trait.sh" "$b" kGpuFloorRestHz) || die "no kGpuFloorRestHz in the $b board facts"
    [[ $n =~ ^/sys/class/devfreq/[A-Za-z0-9_-][A-Za-z0-9.,_-]*$ && $v =~ ^[1-9][0-9]*$ ]] ||
        die "kGpuFloorNode '$n' and kGpuFloorRestHz '$v', want a devfreq node and its release frequency"
    echo "$n $v"
}

dark_rest_line() {
    local n
    n=$("$repo/build/lib/trait.sh" "$b" kDarkMemNode) || die "no kDarkMemNode in the $b board facts"
    [[ -n $n ]] || return 0
    [[ $n =~ ^/sys/class/devfreq/[A-Za-z0-9_-][A-Za-z0-9.,_-]*$ ]] || die "kDarkMemNode '$n', want a devfreq node"
    echo "$n"
}

text() {
    local mode=$1 p=$2 g=$dir/gen/$2
    mkdir -p "$(dirname "$g")"
    cat > "$g"
    add "$mode" "$g" "$p" build
}

license_add() {
    local g=$dir/gen/licenses/$2
    install -D -m 644 "$1" "$g"
    own_terms "$g"
    add 644 "$g" "usr/share/doc/funeos/licenses/$2" "$3"
}

account() {
    case $1 in
        mtp) echo "$id" ;;
        gl) echo "$gl" ;;
        web) echo "$web" ;;
        dhcp) echo "$dhcp" ;;
        fsck) echo "$fsckid" ;;
        fx) echo "$fxid" ;;
        *) die "$recipe names account $1, want mtp, gl, web, dhcp, fsck or fx" ;;
    esac
}

stage_image() {
    "${pm[@]}" image exists "$image" || "${pm[@]}" build -q -t "$image" "$repo/build/lib/container" > /dev/null
}

stage_rootfs() {
    local p d f a m tag path files tc lics n= size ver wr wf jail= gf
    hook_kernel check
    stage_inputs
    fall_check "$o/fallback"
    stage=$dir/stage
    manifest=$dir/$b.files
    rm -rf "$stage" "$dir/gen"
    mkdir -p "$stage"
    : > "$manifest"
    for d in "${dirs[@]}" $(hook_kernel dirs); do
        m=755
        [[ $d == tmp ]] && m=1777
        install -d -m "$m" "$stage/$d"
        echo "./$d d $m build" >> "$manifest"
    done
    add 755 "$bb/bin/busybox" bin/busybox busybox
    while read -r a; do
        p=${a#/}
        [[ $p != bin/busybox && $p != sbin/mke2fs && ($arch != a32 || $p != sbin/tune2fs) ]] || continue
        link "$p" "$(echo "$p" | sed 's|[^/]*/|../|g; s|[^/]*$||')bin/busybox"
    done < "$bb/busybox.links"
    for a in $(conf links); do
        link "${a%%:*}" "${a#*:}"
    done
    for f in "${toolpaths[@]}"; do
        add 755 "$f" "usr/bin/${f##*/}" player
    done
    if [[ -f $o/con && $(cat "$o/con") == 1 ]]; then
        [[ -f $o/$arch/funeos-con ]] || die "FUNEOS_CON=1 build with no $o/$arch/funeos-con"
        grep -qaF FUNECON_FD_CON_HELPER "$o/$arch/funeos-con" || die "funeos-con carries no FD_CON tag"
        ! grep -qaF -- --test-serve "$o/$arch/funeos-con" || die "funeos-con carries the --test-serve seam"
        grep -qaF FUNECON_FD_CON_PLAYER "$o/$arch/funeos" || die "FUNEOS_CON=1 player carries no FD_CON tag"
        add 755 "$o/$arch/funeos-con" usr/bin/funeos-con player
    fi
    if [[ $(cat "$o/devctl") == 1 ]]; then
        [[ -f $o/$arch/funeos-devctl ]] || die "FUNEOS_DEVCTL=1 build with no $o/$arch/funeos-devctl"
        add 700 "$o/$arch/funeos-devctl" usr/bin/funeos-devctl player
    fi
    if package svc; then
        helpers=$("$repo/build/lib/svcpack.sh" files "$b" "$o") || die "svcpack.sh files $b failed"
        while read -r m p f; do
            [[ -n $m ]] || continue
            add "$m" "$f" "$p" svcpack
        done <<< "$helpers"
    fi
    add 755 "$adbd/$arch/adbd" usr/bin/adbd adbd
    add 755 "$e2fs/e2fsck" sbin/e2fsck e2fsprogs
    add 755 "$e2fs/mke2fs" sbin/mke2fs e2fsprogs
    license_add "$e2fs/NOTICE" e2fsprogs.txt e2fsprogs
    if [[ -n $mkexf ]]; then
        add 755 "$exf/mkfs.exfat" "${mkexf#/}" exfatprogs
    fi
    if [[ -n $ckexf ]]; then
        add 755 "$exf/fsck.exfat" "${ckexf#/}" exfatprogs
        jail=${ckexf#/}
        jail=${jail%/*}
        echo "./$jail d 111 exfatprogs" >> "$manifest"
    fi
    if [[ $arch == a32 ]]; then
        add 755 "$e2fs/tune2fs" sbin/tune2fs e2fsprogs
        while IFS= read -r p; do
            if [[ -L $glibc/$p ]]; then
                link "$p" "$(readlink "$glibc/$p")"
            else
                add "$( [[ -x $glibc/$p ]] && echo 755 || echo 644)" "$glibc/$p" "$p" glibc
            fi
        done < <(cd "$glibc" && find lib ! -type d | LC_ALL=C sort)
    fi
    if package mtp; then
        add 755 "$mtp/$arch/umtprd" usr/bin/umtprd mtp
    fi
    if package web; then
        wr=$("$repo/build/lib/trait.sh" "$b" kWebRoot) && [[ $wr == /?* ]] || die "no kWebRoot in the $b board facts"
        add 755 "$o/$arch/funeos-web" usr/libexec/funeos-web/funeos-web player
        web_list "$o/web"
        for p in "${webfiles[@]}"; do
            add 644 "$o/web/$p" "${wr#/}/web/$p" player
        done
        if [[ $wr != /usr/share/funeos ]]; then
            wf=()
            while read -r _ _ _ _ p; do
                [[ $p == fonts/* ]] || continue
                f=${p#fonts/}
                [[ $f =~ ^[A-Za-z0-9._-]+$ && $f != . && $f != .. ]] ||
                    die "web/manifest row path $p is not fonts/ and one name"
                wf+=("$f")
            done < "$o/web/manifest"
            for f in "${wf[@]}"; do
                add 644 "$o/fonts/$f" "${wr#/}/fonts/$f" player
            done
        fi
    fi
    if ((fxid)); then
        p=$("$repo/build/lib/trait.sh" "$b" kFxRoot) && [[ $p == /?* ]] || die "no kFxRoot in the $b board facts"
        add 755 "$o/$arch/funeos-fx" "${p#/}/funeos-fx" player
    fi
    if package wifi; then
        add 755 "$wpa/wpa_supplicant" usr/sbin/wpa_supplicant pkg
    fi
    if package bt; then
        for f in bluetoothd bluealsad; do
            add 755 "$bt/bin/$f" "usr/libexec/funeos-bt/$f" bt
        done
        for f in btattach btmgmt dbus-daemon; do
            add 755 "$bt/bin/$f" "usr/bin/$f" bt
        done
    fi
    if [[ -n $(conf vendor) ]]; then
        while read -r p a m; do
            link "$p" "/vendor/$a"
        done < "$repo/$(conf vendor)"
    fi
    for f in "${fonts[@]}" "${sysfonts[@]}"; do
        add 644 "$f" "usr/share/funeos/fonts/${f##*/}" player
    done
    for f in "${fall[@]}"; do
        add 644 "$f" "usr/resource/fonts/${f##*/}" player
    done
    add 644 "$o/seq" etc/funeos/seq player
    tc=$(trust_class "$o") || exit 1
    echo "$tc" | text 644 etc/funeos/trust
    testkey_mark "$o" > "$dir/testkey"
    add 644 "$dir/testkey" etc/funeos/testkey player
    add 644 "$o/datatable" etc/funeos/datatable player
    add 644 "$o/formats" etc/funeos/formats player
    case $("$repo/build/lib/trait.sh" "$b" kPlayerKeepData) in
        0) ;;
        1) text 644 etc/funeos/keepdata < /dev/null ;;
        *) die "no kPlayerKeepData in the $b board facts" ;;
    esac
    case $("$repo/build/lib/trait.sh" "$b" kExfatReadOnly) in
        0) text 644 etc/funeos/exfat.rw < /dev/null ;;
        1) ;;
        *) die "no kExfatReadOnly in the $b board facts" ;;
    esac
    gf=$(gpu_floor_line) || exit 1
    [[ -z $gf ]] || echo "$gf" | text 644 etc/funeos/gpufloor
    dr=$(dark_rest_line) || exit 1
    [[ -z $dr ]] || echo "$dr" | text 644 etc/funeos/darkrest
    md5sum < "$o/$arch/funeos" | cut -c1-32 | text 644 etc/funeos/build
    ver=$(version_of "$o/$arch/funeos") || exit 1
    echo "$ver" | text 644 etc/funeos/version
    mkdir -p "$dir/gen/etc/funeos"
    changes_cut "$o" "$(tag_of "$o/$arch/funeos")" "$dir/gen/etc/funeos/changes"
    add 644 "$dir/gen/etc/funeos/changes" etc/funeos/changes player
    if package ca; then
        add 644 "$o/ca/ca.der" usr/share/funeos/ca.der player
        add 644 "$o/ca/ca.idx" usr/share/funeos/ca.idx player
    fi
    add 644 "$repo/LICENSE" usr/share/doc/funeos/LICENSE repo
    add 644 "$repo/THIRD_PARTY.md" usr/share/doc/funeos/THIRD_PARTY.md repo
    license_add "$bb/LICENSE" busybox.txt busybox
    add 644 "$repo/kernel/COPYING" usr/share/doc/funeos/licenses/linux.txt repo
    lics=("$o/licenses" "$o/audio/$b/licenses" "$adbd/licenses")
    if package mtp; then
        lics+=("$mtp/licenses")
    fi
    if package wifi; then
        lics+=("$wpa/licenses")
    fi
    if package bt; then
        lics+=("$bt/licenses")
    fi
    if [[ $arch == a32 ]]; then
        lics+=("$glibc/licenses")
    fi
    if [[ -n $exf ]]; then
        lics+=("$exf/licenses")
    fi
    for d in "${lics[@]}"; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        for f in "$d"/*.txt; do
            p=usr/share/doc/funeos/licenses/${f##*/}
            if [[ -e $stage/$p ]]; then
                cmp -s "$f" "$stage/$p" || die "$p differs between two license sources"
                continue
            fi
            license_add "$f" "${f##*/}" license
        done
    done
    while read -r tag path files; do
        if [[ $tag == *:* ]]; then
            package "${tag#*:}" || continue
            tag=${tag%%:*}
        fi
        if [[ -n $files ]]; then
            for p in $files; do
                add "$( [[ -x $repo/$path/$p ]] && echo 755 || echo 644)" "$repo/$path/$p" "$p" "$tag"
            done
        else
            while IFS= read -r p; do
                add "$( [[ -x $repo/$path/$p ]] && echo 755 || echo 644)" "$repo/$path/$p" "$p" "$tag"
            done < <(cd "$repo/$path" && find . -type f | sed 's|^\./||' | LC_ALL=C sort)
        fi
    done < <(conf overlay)
    while read -r m f p tag; do
        add "$m" "$repo/$f" "$p" "$tag"
    done < <(conf extra)
    hook_kernel files
    {
        echo 'root:x:0:0:root:/root:/bin/sh'
        for a in "${accts[@]}"; do
            echo "$a:x:$(account "$a"):$(account "$a"):$a:/:/bin/false"
        done
    } | text 644 etc/passwd
    {
        echo 'root:x:0:'
        for a in "${accts[@]}"; do
            echo "$a:x:$(account "$a"):"
        done
    } | text 644 etc/group
    {
        echo 'root:*:0:0:99999:7:::'
        for a in "${accts[@]}"; do
            echo "$a:*:0:0:99999:7:::"
        done
    } | text 600 etc/shadow
    "$repo/build/lib/vfatopts.sh" "$b" | text 644 etc/funeos/vfat.opts
    "$repo/build/lib/vfatopts.sh" "$b" group | text 644 etc/funeos/card.opts
    [[ ${bringup:-0} == 0 ]] || echo bringup | text 644 "$(conf bringup)"
    (cd "$stage" && find . -mindepth 1 -type d | LC_ALL=C sort) | while IFS= read -r d; do
        awk -v p="$d" '$1 == p {f = 1} END {exit !f}' "$manifest" || echo "$d d 755 build" >> "$manifest"
    done
    find "$stage" -exec touch -h -d "@$epoch" {} +
    [[ $fs == ext4 ]] || lfm_scan_stage "$stage" "$lfm_gen" || die "the Last.fm scan of $stage failed"
    if [[ $fs == cpio ]]; then
        echo "fw-$b: stage $(du -s -B 1 "$stage" | cut -f1) bytes, $(wc -l < "$manifest") entries, the root" \
            "${rdir#"$repo"/}/fw.sh pack puts in the boot ramdisk"
        return 0
    fi
    rm -f "$dir/system.new"
    if [[ $fs == ext4 ]]; then
        n=$(($(du -s -B 4096 "$stage" | cut -f1) * 4096))
        size=$(((n * 6 / 5 + 4194303) / 4194304 * 4194304))
        if [[ -n $fill ]]; then
            (( size <= fsmax - 4096 )) || die "a $n byte stage plus 20 % does not fit the $fsmax byte partition less its stamp"
            size=$((fsmax - 4096))
        fi
        (( size <= fsmax - 4096 )) ||
            die "system.img $size bytes for a $n byte stage plus 20 %, the system partition holds $fsmax less the 4096 byte stamp"
        ext4_pack "$stage" "$dir/system.new" "$size" no yes
        [[ -z $jail ]] || ext4_mode "$dir/system.new" "/$jail" 040111
    else
        stage_image
        "${pm[@]}" run --rm --network none -v "$dir:/w" "$image" mksquashfs /w/stage /w/system.new -comp "$comp" -b "$block" \
            -noappend -no-xattrs -all-root -quiet -no-progress -all-time "$epoch" -mkfs-time "$epoch" \
            ${jail:+-p "$jail m 111 0 0"} > /dev/null
        truncate -s %4096 "$dir/system.new"
    fi
    (( $(stat -c %s "$dir/system.new") <= fsmax )) || die "system.img $(stat -c %s "$dir/system.new") bytes, the system partition holds $fsmax"
    mkdir -p "$out"
    mv "$dir/system.new" "$out/system.img"
    echo "fw-$b: $out/system.img $(stat -c %s "$out/system.img") bytes, $(wc -l < "$manifest") entries${n:+, stage $n bytes}"
}

stage_ramdisk() {
    local manifest=$1 stage=$2 d a p
    shift 2
    rm -rf "$stage"
    mkdir -p "$stage"
    : > "$manifest"
    for d in "${rd_dirs[@]}"; do
        install -d -m 755 "$stage/$d"
        echo "./$d d 755 build" >> "$manifest"
    done
    install -d -m 1777 "$stage/tmp"
    echo "./tmp d 1777 build" >> "$manifest"
    echo "./dev/console c 600 node 5:1" >> "$manifest"
    add 755 "$bb/bin/busybox" bin/busybox busybox
    while read -r a; do
        p=${a#/}
        [[ $p != bin/busybox && $p != sbin/mke2fs ]] || continue
        link "$p" "$(echo "$p" | sed 's|[^/]*/|../|g; s|[^/]*$||')bin/busybox"
    done < "$bb/busybox.links"
    hook_kernel ramdisk_rows "$@"
    add 644 "$repo/LICENSE" usr/share/doc/funeos/LICENSE repo
    add 644 "$repo/THIRD_PARTY.md" usr/share/doc/funeos/THIRD_PARTY.md repo
    add 644 "$bb/LICENSE" usr/share/doc/funeos/licenses/busybox.txt busybox
    add 644 "$repo/kernel/COPYING" usr/share/doc/funeos/licenses/linux.txt repo
    (cd "$stage" && find . -mindepth 1 -type d | LC_ALL=C sort) | while IFS= read -r d; do
        awk -v p="$d" '$1 == p {f = 1} END {exit !f}' "$manifest" || echo "$d d 755 build" >> "$manifest"
    done
    lfm_scan_stage "$stage" "$lfm_gen" || die "the Last.fm scan of $stage failed"
}

tar_rows() {
    local r=$1 p
    shift
    "$@" grep -qF -- 'path) [ "$x" = secret ] && set -- "$@" --exclude "funeos/${p%/}" ;;' "$r/usr/libexec/funeos-cardfw" \
        2> /dev/null && "$@" grep -qF -- 'never) set -- "$@" --exclude "$x" ;;' "$r/usr/libexec/funeos-cardfw" ||
        die "usr/libexec/funeos-cardfw is missing or takes its tar excludes from elsewhere than etc/funeos/datatable"
    "$@" grep -qF -- '    named "$1" funeos-cardfw funeos' "$r/usr/libexec/funeos-cardfw" 2> /dev/null ||
        die "usr/libexec/funeos-cardfw does not count funeos as a live holder, so the player takes no card writer lock"
    "$@" grep -qxF -- 'lk=$t/funeos-cardfw.lock' "$r/usr/libexec/funeos-cardfw" 2> /dev/null ||
        die "usr/libexec/funeos-cardfw has no line lk=\$t/funeos-cardfw.lock, so later card writers keep taking the old lock path on this image"
    for p in 'path secret wifi*' 'path secret bt/companion.token*' 'path secret scrob/auth*' 'path secret web/' \
        'path secret sync/' 'path secret svc/*.store*' 'path secret svc/*.format*' 'path secret svc/*.floor' \
        'path secret svc/apps/' 'path secret ident/' 'path secret cards/*/chglog.*' \
        'path secret internal/media/chglog.*' 'never *.tmp'; do
        "$@" grep -qxF -- "$p" "$r/etc/funeos/datatable" 2> /dev/null ||
            die "etc/funeos/datatable has no tar row $p, so funeos-cardfw tars it"
    done
}

class_guard() {
    local m s bins tc
    tc=$(trust_class "$o") || exit 1
    for m in "$@"; do
        [[ -f $m ]] || die "no $m, run BOARD=$b ${rdir#"$repo"/}/fw.sh all"
        s=$(awk '$1 == "./etc/funeos/seq" && $2 == "f" {print $5}' "$m")
        [[ -n $s && -f $s && $(cat "$s") == 0 ]] || continue
        mapfile -t bins < <(awk '$1 ~ /^\.\/usr\/bin\/funeos(-fwsig|-abrefill|-plslot|-writer)?$/ && $2 == "f" {print $5}' "$m")
        ((${#bins[@]})) || die "${m##*/}: no funeos, funeos-fwsig, funeos-abrefill, funeos-plslot or funeos-writer"
        if [[ $tc == release ]]; then
            python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "${bins[@]}" ||
                die "${m##*/}: seq 0 class release with a test key in a binary"
        else
            python3 "$repo/player/sig/keys.py" --present-fw "$repo/build/sign" "${bins[@]}" ||
                die "${m##*/}: seq 0 with a binary that does not trust the test key, its own update would be refused"
        fi
        echo "fw-$b: ${m##*/} seq 0, class $tc, ${#bins[@]} binaries checked"
    done
}

syntax() {
    local f
    for f in "$@"; do
        sh -n "$f" || die "$f does not parse with sh -n"
    done
}

stage_verify() {
    local bad f n blocks bsz uuid tops pre=squashfs-root extra rc lab=system.img mach= gf
    t=$dir/verify
    hook_kernel check
    stage_inputs
    hook_pack keys
    class_guard "$dir/$b.files"
    hook_kernel verify
    f=$(awk '$1 == "./etc/funeos/changes" && $2 == "f" {print $5}' "$dir/$b.files")
    [[ -n $f && -f $f ]] || die "$b.files: no etc/funeos/changes"
    mkdir -p "$t"
    changes_cut "$o" "$(tag_of "$o/$arch/funeos")" "$t/changes.want"
    cmp -s "$f" "$t/changes.want" || die "$b.files: etc/funeos/changes is not the cut of build/release/changes.txt"
    if [[ $fs == ext4 ]]; then
        ext4_check "$out/system.img" system.img
        n=$(stat -c %s "$out/system.img")
        (( n <= fsmax )) || die "system.img above $fsmax bytes"
        [[ -z $(head -c 1024 "$out/system.img" | tr -d '\0' | head -c 1) ]] || die "the first 1024 bytes of system.img are not zero"
        blocks=$("$e2h/dumpe2fs" -h "$out/system.img" 2> /dev/null | sed -n 's/^Block count: *//p')
        bsz=$("$e2h/dumpe2fs" -h "$out/system.img" 2> /dev/null | sed -n 's/^Block size: *//p')
        uuid=$("$e2h/dumpe2fs" -h "$out/system.img" 2> /dev/null | sed -n 's/^Filesystem UUID: *//p')
        [[ $blocks =~ ^[0-9]+$ && $bsz == 4096 && $n == $(((blocks + 1) * 4096)) ]] ||
            die "system.img is $n bytes, its ext4 has ${blocks:-no} blocks of ${bsz:-no} bytes, want one 4096 byte stamp block after them"
        [[ $(dd if="$out/system.img" bs=4096 skip="$blocks" count=1 status=none | head -n 1) == "funeos-system $uuid $blocks" ]] ||
            die "system.img has no stamp funeos-system $uuid $blocks after its ext4 end"
        echo "fw-$b: system.img ext4 $blocks blocks of 4096 bytes and its stamp, $n of $fsmax bytes, first 1024 bytes zero, UUID $uuid"
        ext4_ls "$out/system.img" "$t/list"
        tops=$(awk '{p = substr($3, 2)} p !~ /^\/.*\// && p != "/lost+found" {printf " %s", p}' "$t/list")
        mkdir -p "$t/rn"
        "${pm[@]}" unshare "$e2h/debugfs" -R "rdump$tops $t/rn" "$out/system.img" > /dev/null 2> "$t/rdump.err" ||
            die "debugfs rdump of system.img failed"
        [[ -z $(grep -v '^debugfs ' "$t/rdump.err") ]] || die "debugfs rdump of system.img: $(grep -v '^debugfs ' "$t/rdump.err" | head -3)"
        pre=.
    elif [[ $fs == cpio ]]; then
        lab="the boot ramdisk"
        [[ $arch != a32 ]] || mach=40
        python3 "$repo/build/lib/cpio.py" check "$dir/$b.files" "$out/boot.img" "$epoch" ${mach:+"$mach"} root ||
            die "the boot.img ramdisk differs from what BOARD=$b ${rdir#"$repo"/}/fw.sh rootfs built"
        python3 "$repo/build/lib/cpio.py" unpack "$out/boot.img" "$t/rn" || die "cpio.py unpack of the boot.img ramdisk failed"
        bad=
    else
        sb() { od -An -tu4 -j"$2" -N4 "$1" | tr -d ' '; }
        [[ $(head -c 4 "$out/system.img") == hsqs ]] || die "system.img is not squashfs"
        [[ $(od -An -tu2 -j20 -N2 "$out/system.img" | tr -d ' ') == 1 && $(sb "$out/system.img" 12) == "$block" ]] ||
            die "system.img compression is not gzip with 128 KiB blocks"
        (( $(stat -c %s "$out/system.img") <= fsmax )) || die "system.img above $fsmax bytes"
        echo "fw-$b: system.img squashfs $comp $((block / 1024)) KiB, $(stat -c %s "$out/system.img") of $fsmax bytes"
        unsquashfs -q -n -d "$t/rn" "$out/system.img" > /dev/null || die "unsquashfs failed"
        unsquashfs -lln "$out/system.img" | awk '$NF ~ /^squashfs-root/ || $6 ~ /^squashfs-root/' > "$t/list"
    fi
    grep -qaF 'relayed packet, ignoring' "$t/rn/bin/busybox" || die "bin/busybox has no relay drop"
    [[ $fs == cpio ]] || bad=$(
        python3 - "$t/list" "$dir/$b.files" "$t/rn" "$pre" <<'EOF'
import hashlib, os, stat, sys
listing, manifest, root, pre = sys.argv[1:5]


def pmode(perm):
    m = sum(b for c, b in zip(perm[1:10], (0o400, 0o200, 0o100, 0o40, 0o20, 0o10, 0o4, 0o2, 0o1)) if c in "rwxst")
    return m | (perm[3] in "sS") * 0o4000 | (perm[6] in "sS") * 0o2000 | (perm[9] in "tT") * 0o1000


want = {}
for line in open(manifest):
    p, t, m, frm, *src = line.rstrip("\n").split(" ", 4)
    want[p] = (t, int(m, 8), src[0] if src else "")
seen = set()
for line in open(listing):
    c = line.split()
    perm, owner = c[0], c[1]
    name = next(x for x in c if x == pre or x.startswith(pre + "/"))
    p = "." + name[len(pre):]
    if p == ".":
        continue
    seen.add(p)
    t = {"d": "d", "-": "f", "l": "l"}.get(perm[0], perm[0])
    if p not in want:
        if not (pre == "." and p == "./lost+found" and perm == "drwx------" and owner == "0/0"):
            print(f"{p}: in the image, not built")
        continue
    wt, wm, src = want[p]
    full = os.path.join(root, p[2:])
    if not os.path.lexists(full):
        print(f"{p}: listed, not unpacked")
        continue
    mode = pmode(perm) if pre == "." else stat.S_IMODE(os.lstat(full).st_mode)
    if owner != "0/0":
        print(f"{p}: owner {owner}")
    if "s" in perm[1:].lower() or mode & 0o6000:
        print(f"{p}: setuid or setgid")
    if t != wt:
        print(f"{p}: type {t}, built {wt}")
    elif t == "f" and (mode != wm or hashlib.sha256(open(full, "rb").read()).digest() != hashlib.sha256(open(src, "rb").read()).digest()):
        print(f"{p}: mode {mode:o} or content differs from {src}")
    elif t == "d" and mode != wm:
        print(f"{p}: mode {mode:o}, built {wm:o}")
    elif t == "l" and os.readlink(full) != src:
        print(f"{p}: link to {os.readlink(full)}, built {src}")
for p in sorted(set(want) - seen):
    print(f"{p}: built, not in the image")
EOF
    )
    [[ -z $ckexf || ! -d $t/rn${ckexf%/*} ]] || chmod 755 "$t/rn${ckexf%/*}"
    [[ -z $bad ]] || { echo "$bad" | head -20 >&2; die "image differs from what BOARD=$b ${rdir#"$repo"/}/fw.sh rootfs built"; }
    [[ $fs == cpio ]] ||
        echo "fw-$b: system.img holds exactly the $(wc -l < "$dir/$b.files") built entries, owner 0:0, modes and contents as built, no setuid or setgid"
    hooks_check "$t/rn/usr/bin/funeos" "usr/bin/funeos in $lab"
    devctl_check "$t/rn/usr/bin/funeos" "usr/bin/funeos in $lab" "$(cat "$o/devctl")"
    fall_check "$t/rn/usr/resource/fonts"
    echo "fw-$b: usr/resource/fonts ${fallnames[*]%%:*}, sha256 as the player/build.sh pins"
    player_faces "$t/rn" "$lab"
    font_check "$t/rn" "the image"
    awk -F: '$2 !~ /^[*!]/ {f = 1} END {exit f}' "$t/rn/etc/shadow" || die "/etc/shadow leaves a password unlocked"
    awk -F: '$2 != "x" {f = 1} END {exit f}' "$t/rn/etc/passwd" || die "/etc/passwd holds a password field other than x"
    bad=$(find "$t/rn" \( -iname '*mtd0w*' -o -iname '*mtd0*.sh' \) -printf '/%P\n')
    [[ -z $bad ]] || die "the mtd0 write helper in $lab: ${bad//$'\n'/ }"
    rc=0
    bad=$(grep -rlaF -D skip -e funeos-mtd0-writer "$t/rn") || rc=$?
    bad=${bad//"$t/rn"/}
    ((rc != 0)) || die "the mtd0 write helper's marker in $lab: ${bad//$'\n'/ }"
    ((rc == 1)) || die "the mtd0 write helper's marker search failed"
    [[ $(cat "$t/rn/etc/funeos/board") == "$b" ]] || die "etc/funeos/board is not $b"
    host_check "$t/rn"
    [[ ${devroot:-0} == 1 || (! -e $t/rn/etc/funeos/devroot && ! -L $t/rn/etc/funeos/devroot) ]] ||
        die "etc/funeos/devroot in a build with no dev root"
    cmp -s "$t/rn/etc/funeos/formats" "$o/formats" || die "etc/funeos/formats differs from the player build"
    case $("$repo/build/lib/trait.sh" "$b" kPlayerKeepData) in
        0) [[ ! -e $t/rn/etc/funeos/keepdata ]] || die "etc/funeos/keepdata with kPlayerKeepData 0" ;;
        1) [[ -f $t/rn/etc/funeos/keepdata ]] || die "kPlayerKeepData 1 with no etc/funeos/keepdata" ;;
        *) die "no kPlayerKeepData in the $b board facts" ;;
    esac
    case $("$repo/build/lib/trait.sh" "$b" kExfatReadOnly) in
        0) [[ -f $t/rn/etc/funeos/exfat.rw ]] || die "kExfatReadOnly 0 with no etc/funeos/exfat.rw" ;;
        1) [[ ! -e $t/rn/etc/funeos/exfat.rw && ! -L $t/rn/etc/funeos/exfat.rw ]] ||
            die "etc/funeos/exfat.rw with kExfatReadOnly 1" ;;
        *) die "no kExfatReadOnly in the $b board facts" ;;
    esac
    [[ $(cat "$t/rn/etc/funeos/build") == "$(md5sum < "$t/rn/usr/bin/funeos" | cut -c1-32)" ]] ||
        die "etc/funeos/build is not the md5 of usr/bin/funeos"
    f=$(tag_of "$t/rn/usr/bin/funeos")
    [[ -n $f && $(cat "$t/rn/etc/funeos/version") == "$f" ]] ||
        die "etc/funeos/version is not the FUNEOS_VERSION ${f:-none} of usr/bin/funeos"
    echo "fw-$b: etc/funeos/formats as the player build, etc/funeos/build and version those of usr/bin/funeos"
    [[ ! -e $t/rn/usr/libexec/funeos-cardfw ]] || tar_rows "$t/rn"
    init_exit "$t/rn" "$t/rn"/etc/init.d/S* "$t/rn/etc/init.d/rcS" "$t/rn/etc/init.d/rcK"
    syntax "$t/rn"/etc/init.d/S* "$t/rn/etc/init.d/rcS" "$t/rn/etc/init.d/rcK" "$t/rn"/usr/libexec/*.sh
    read -r -a extra <<< "$(conf scripts)"
    if ((${#extra[@]})); then
        syntax "${extra[@]/#/$repo/}"
        echo "fw-$b: ${extra[*]} parse with sh -n"
    fi
    [[ $(cat "$t/rn/etc/funeos/vfat.opts") == "$("$repo/build/lib/vfatopts.sh" "$b")" &&
        $(cat "$t/rn/etc/funeos/card.opts") == "$("$repo/build/lib/vfatopts.sh" "$b" group)" ]] ||
        die "vfat.opts or card.opts differs from player/board/$b.h"
    if [[ -n $mkexf ]]; then
        cmp -s "$t/rn$mkexf" "$exf/mkfs.exfat" || die "${mkexf#/} is not the build/pkg/exfatprogs.sh one"
        echo "fw-$b: ${mkexf#/} exfatprogs $(md5sum < "$t/rn$mkexf" | cut -c1-32)"
    else
        [[ ! -e $t/rn/usr/sbin/mkfs.exfat ]] || die "usr/sbin/mkfs.exfat in system.img, kMkfsExfat is empty"
    fi
    if [[ -n $ckexf ]]; then
        cmp -s "$t/rn$ckexf" "$exf/fsck.exfat" || die "${ckexf#/} is not the build/pkg/exfatprogs.sh one"
        if [[ $fs != cpio ]]; then
            f=$(awk -v d="${ckexf%/*}" -v pre="$pre" '{p = substr($NF, length(pre) + 1)} p == d || index(p, d "/") == 1 {print $1, $2, p}' \
                "$t/list" | LC_ALL=C sort)
            [[ $f == "-rwxr-xr-x 0/0 $ckexf"$'\n'"d--x--x--x 0/0 ${ckexf%/*}" ]] ||
                die "${ckexf%/*} in $lab is not root 0111 holding only ${ckexf##*/} root 0755: ${f//$'\n'/, }"
        fi
        [[ $(find "$t/rn${ckexf%/*}" -mindepth 1 -printf '%P\n') == "${ckexf##*/}" ]] ||
            die "${ckexf%/*} holds more than ${ckexf##*/} in $lab"
        echo "fw-$b: ${ckexf#/} exfatprogs $(md5sum < "$t/rn$ckexf" | cut -c1-32), alone in ${ckexf%/*} root 0111," \
            "uid $fsckid"
    else
        [[ ! -e $t/rn/usr/sbin/fsck.exfat ]] || die "usr/sbin/fsck.exfat in $lab, kFsckExfat is empty"
        [[ ! -e $t/rn/usr/lib/funeos/fsck ]] || die "usr/lib/funeos/fsck in $lab, kFsckExfat is empty"
    fi
    echo "fw-$b: passwords locked, no mtd0 write helper or its marker, board $b, init scripts end in exit 0, init and" \
        "sourced scripts parse with sh -n, card options as the board"
    if package bt; then
        "$repo/build/lib/buscheck.sh" "$t/rn/etc/funeos-bt" || die "the system bus policy lets another uid in"
    fi
    cmp -s "$t/rn/usr/libexec/funeos-logmask.sed" "$repo/build/rootfs/usr/libexec/funeos-logmask.sed" ||
        die "usr/libexec/funeos-logmask.sed is not the build/rootfs one"
    case $("$repo/build/lib/trait.sh" "$b" kLogCopy) in
        Datafw)
            cmp -s "$t/rn/usr/libexec/funeos-datafw" "$repo/build/rootfs/usr/libexec/funeos-datafw" &&
                cmp -s "$t/rn/etc/funeos/datatable" "$o/datatable" && [[ -f $t/rn/usr/libexec/funeos-bounded.sh ]] ||
                die "kLogCopy Datafw, and $lab lacks funeos-datafw, funeos-bounded.sh or the datatable"
            ;;
        Cardfw)
            [[ -f $t/rn/usr/libexec/funeos-cardfw ]] || die "kLogCopy Cardfw, and $lab has no funeos-cardfw"
            ;;
        None) ;;
        *) die "no kLogCopy in the $b board facts" ;;
    esac
    cmp -s "$t/rn/usr/share/doc/funeos/licenses/linux.txt" "$repo/kernel/COPYING" ||
        die "usr/share/doc/funeos/licenses/linux.txt is not kernel/COPYING"
    if [[ -n ${kconfig:-} ]]; then
        "$repo/build/lib/devcheck.sh" "$t/rn" "$bb/busybox.config" "$kconfig" ||
            die "/dev is not what its kernel config $kconfig gives: the kernel's devtmpfs alone, or with none our mdev"
    else
        "$repo/build/lib/devcheck.sh" "$t/rn" "$bb/busybox.config" || die "/dev is not the kernel's devtmpfs alone"
    fi
    python3 "$repo/build/lib/shcmds.py" "$t/rn" "$bb/busybox.links" "$b" ||
        die "shcmds.py failed, see its lines above"
    launch_check "$t/rn"
    if package bt; then
        python3 - "$t/rn" "$b" usr/bin/funeos usr/libexec/funeos-bt/bluetoothd usr/libexec/funeos-bt/bluealsad <<'EOF' || die "a system bus client dials another socket than the bus listens on"
import os
import re
import sys

root, board = sys.argv[1:3]


def real(p, n=0):
    parts = p.strip("/").split("/")
    for i in range(len(parts)):
        q = os.path.join(root, *parts[:i + 1])
        if n < 16 and os.path.islink(q):
            t = os.readlink(q)
            head = t if t.startswith("/") else os.path.join("/", *parts[:i], t)
            return real(os.path.normpath(os.path.join(head, *parts[i + 1:])), n + 1)
    return "/" + "/".join(parts)


with open(os.path.join(root, "etc/funeos-bt/system.conf")) as f:
    listen = re.findall(r"<listen>unix:path=([^<]+)</listen>", f.read())
if len(listen) != 1:
    sys.exit(f"etc/funeos-bt/system.conf listens on {listen}, want one unix path")
want = real(listen[0])
bad = []
for p in sys.argv[3:]:
    with open(os.path.join(root, p), "rb") as f:
        dials = sorted({m.decode() for m in re.findall(rb"unix:path=(/[\x21-\x7e]*?/system_bus_socket)", f.read())})
    if not dials:
        bad.append(f"{p}: no system bus address")
    bad += [f"{p}: dials {d}, which is {real(d)}" for d in dials if real(d) != want]
if bad:
    sys.exit(f"system.conf listens on {listen[0]}, which is {want}; " + "; ".join(bad))
print(f"fw-{board}: {', '.join(sys.argv[3:])} dial the socket system.conf listens on, {want}")
EOF
    fi
    if [[ ${bringup:-0} == 1 ]]; then
        [[ -f $t/rn/$(conf bringup) ]] || die "bring up image without /$(conf bringup)"
        echo "fw-$b: bring up: /$(conf bringup) present, no healthy or shutdown A/B refill, every boot costs an SPL try"
    elif [[ -n $(conf bringup) ]]; then
        [[ ! -e $t/rn/$(conf bringup) ]] || die "/$(conf bringup) in a normal image"
        echo "fw-$b: no /$(conf bringup) (normal image)"
    fi
    gf=$(gpu_floor_line) || exit 1
    if [[ -n $gf ]]; then
        [[ $(cat "$t/rn/etc/funeos/gpufloor") == "$gf" && $(wc -l < "$t/rn/etc/funeos/gpufloor") == 1 ]] ||
            die "etc/funeos/gpufloor is not the one line of kGpuFloorNode and kGpuFloorRestHz"
        echo "fw-$b: gpufloor $gf"
    else
        [[ ! -e $t/rn/etc/funeos/gpufloor ]] || die "etc/funeos/gpufloor in the image, and the $b board facts name no node"
    fi
    dr=$(dark_rest_line) || exit 1
    if [[ -n $dr ]]; then
        [[ $(cat "$t/rn/etc/funeos/darkrest") == "$dr" && $(wc -l < "$t/rn/etc/funeos/darkrest") == 1 ]] ||
            die "etc/funeos/darkrest is not the one line of kDarkMemNode"
        echo "fw-$b: darkrest $dr"
    else
        [[ ! -e $t/rn/etc/funeos/darkrest ]] || die "etc/funeos/darkrest in the image, and the $b board facts name no node"
    fi
    hook_verify_extra
    python3 "$repo/build/lib/rootset.py" "$t/rn" - "$b" - "$dir/$b.files"
    if package svc; then
        FUNEOS_SVC_OWNER=$(stat -c %u "$t/rn") FUNEOS_SVC_GROUP=$(stat -c %g "$t/rn") \
            "$repo/build/lib/svcpack.sh" verify "$b" "$o" "$t/rn"
    fi
    "$repo/build/lib/adbdcheck.sh" "$t/rn/usr/bin/adbd" "$arch"
    hook_pack verify
    echo "fw-$b: verify ok, kernel $(hook_kernel name)"
    hook_pack summary
}

cmd_imglist() {
    local p
    if [[ $kind == stage ]]; then
        set -- $(hook_kernel imglist) $(hook_pack imglist) "$dir/$b.files"
        [[ $fs == cpio ]] || set -- "$out/system.img" "$@"
    else
        set -- "$out" "$dir/verify/$b.list" "$dir/verify/$b.sha" "$dir/verify/xImage" "$dir/kgen/etc/funeos-kernel"
    fi
    for p in "$@"; do
        [[ $p == "$work"/* ]] || die "imglist: $p is not under $work"
        echo "${p#"$work"/}"
    done
}

image_main() {
    declare -F hook_kernel > /dev/null || hook_kernel() { :; }
    declare -F hook_pack > /dev/null || hook_pack() { :; }
    declare -F hook_verify_extra > /dev/null || hook_verify_extra() { :; }
    if [[ $kind == stage ]]; then
        case ${1:-} in
            rootfs) stage_rootfs ;;
            inputs)
                hook_kernel check
                stage_inputs
                [[ $fs != squashfs ]] || stage_image
                echo "fw-$b: the stage inputs hold"
                ;;
            pack) hook_kernel pack ;;
            upt) stage_inputs; hook_pack upt ;;
            verify) stage_verify ;;
            imglist) cmd_imglist ;;
            all)
                "$repo/player/dev/mapkeep.sh" --store > /dev/null || (($? != 3))
                stage_rootfs
                hook_kernel pack
                hook_pack upt
                stage_verify
                "$repo/player/dev/mapkeep.sh" --class rest "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/$arch" || (($? != 3))
                ;;
            *) usage ;;
        esac
        return
    fi
    case ${1:-} in
        unpack)
            [[ $unpack == scratch ]] || scratch_check
            cmd_unpack
            ;;
        pack | verify)
            [[ $unpack == scratch ]] || { scratch_check; unpack_check; }
            "cmd_$1"
            ;;
        info) shift; cmd_info "$@" ;;
        imglist) cmd_imglist ;;
        all)
            "$repo/player/dev/mapkeep.sh" --store > /dev/null || (($? != 3))
            if [[ $unpack == scratch ]]; then
                [[ -d $u/rootfs && -f $u/stock.md5 ]] || { hook_kernel check; cmd_unpack; }
            else
                scratch_check
                [[ -e $u ]] || cmd_unpack
                unpack_check
            fi
            cmd_pack
            cmd_verify
            "$repo/player/dev/mapkeep.sh" --class rest "${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b/$arch" || (($? != 3))
            ;;
        *) usage ;;
    esac
}
