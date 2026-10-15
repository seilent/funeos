#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
stock=${FUNEOS_V1_STOCK:-$work/tempotec-v1/v1.upt}
dir=$work/v1
out=$work/out/v1.upt
image=funeos-fw
mtd2=47185920
chunk=524288
shared=(usr/bin/funeos.sh etc/init.d/S92_03_start_music_player usr/libexec/funeos-bt/funeos-bt
    etc/funeos-bt/main.conf.in etc/funeos-bt/system.conf etc/funeos-bt/system.d/bluetooth.conf
    etc/funeos-bt/system.d/org.bluealsa.conf)

die() {
    echo "fw-v1: $*" >&2
    exit 1
}

usage() {
    cat >&2 <<EOF
usage: fw-v1.sh unpack
       fw-v1.sh pack
       fw-v1.sh verify
       fw-v1.sh all
Stock image: \$FUNEOS_V1_STOCK (default work/tempotec-v1/v1.upt). Output: work/out/v1.upt.
EOF
    exit 2
}

field() {
    awk -v n="$2" -v k="$3" '$0 == "img_name=" n {f = 1} f && index($0, k "=") == 1 {print substr($0, length(k) + 2); exit}' "$1"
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
    echo "fw-v1: $name chain $((num - 1)) chunks md5 $sum size $size"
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

cmd_unpack() {
    local m=$dir/mnt
    [[ -f $stock ]] || die "no stock image $stock"
    release "$dir"
    sudo -n rm -rf "$dir"
    mkdir -p "$dir"
    iso_mount "$stock" "$m"
    cp -r "$m" "$dir/iso"
    sudo -n umount "$m"
    chmod -R u+w "$dir/iso"
    walk "$dir/iso/ota_v0" xImage "$dir/xImage"
    walk "$dir/iso/ota_v0" rootfs.squashfs "$dir/rootfs.squashfs"
    sudo -n unsquashfs -q -d "$dir/rootfs" "$dir/rootfs.squashfs"
    echo "fw-v1: unpacked $stock ($(md5sum < "$stock" | cut -c1-32)) to $dir"
}

player_files() {
    local o=${FUNEOS_PLAYER_OUT:-$repo/player/out}/v1 bt=${FUNEOS_BT_OUT:-$repo/player/bt/out} g=$dir/gen d f
    local fonts=("$o/fonts/selawkl.ttf" "$o/fonts/selawk.ttf" "$o/fonts/selawkb.ttf" "$o/fonts/OFL.txt")
    for f in "$o/mips/funeos" "$o/mips/funeos-fbmsg" "${fonts[@]}"; do
        [[ -f $f ]] || die "no $f, run BOARD=v1 player/build.sh mips"
    done
    [[ -f $bt/bin/bluetoothd && -f $bt/bin/bluealsad ]] || die "no Bluetooth build in $bt/bin, run player/bt/build.sh"
    rm -rf "$g"
    install -D -m 775 -t "$g/usr/bin" "$o/mips/funeos" "$o/mips/funeos-fbmsg"
    install -D -m 664 -t "$g/usr/share/funeos/fonts" "${fonts[@]}"
    install -D -m 664 -t "$g/usr/share/doc/funeos" "$repo/LICENSE" "$repo/THIRD_PARTY.md"
    install -D -m 775 -t "$g/usr/libexec/funeos-bt" "$bt/bin/bluetoothd" "$bt/bin/bluealsad"
    for d in "$o/licenses" "$o/audio/v1/licenses" "$bt/licenses"; do
        compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
        install -D -m 664 -t "$g/usr/share/doc/funeos/licenses" "$d"/*.txt
    done
}

sources() {
    local p
    for p in "${shared[@]}"; do
        echo "$repo/overlay/player $p player"
    done
    (cd "$repo/overlay-v1" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$repo/overlay-v1 |; s|$| v1|"
    (cd "$dir/gen" && find . -type f | sed 's|^\./||' | LC_ALL=C sort) | sed "s|^|$dir/gen |; s|$| build|"
}

cmd_pack() {
    local stage=$dir/stage iso=$dir/isotree p t from base src d part parts mode
    [[ -d $dir/rootfs && -f $dir/xImage ]] || die "no unpacked stock in $dir, run fw-v1.sh unpack"
    player_files
    release "$dir"
    sudo -n rm -rf "$stage" "$iso"
    sudo -n cp -a "$dir/rootfs" "$stage"
    : > "$dir/v1.deleted"
    while IFS= read -r p; do
        [[ -n $p ]] || continue
        [[ $p != /* && /$p/ != */../* && /$p/ != */./* ]] || die "delete path $p is not a plain relative path"
        [[ -e $stage/$p || -L $stage/$p ]] || die "delete path $p is not in the stock rootfs"
        [[ ! -L $(dirname "$stage/$p") ]] || die "delete path $p crosses a symlink"
        (cd "$stage" && sudo -n find "./$p" -printf '%p %y\n') >> "$dir/v1.deleted"
        sudo -n rm -rf "${stage:?}/$p"
    done < "$repo/overlay-v1.delete"
    : > "$dir/v1.overlay"
    while read -r base p from; do
        src=$base/$p
        awk -v p="./$p" '$1 == p || index($1, p "/") == 1 {exit 1}' "$dir/v1.deleted" || die "overlay path $p is deleted"
        awk -v p="./$p" '$1 == p {exit 1}' "$dir/v1.overlay" || die "overlay path $p is in more than one source"
        d=$stage
        IFS=/ read -ra parts <<< "$(dirname "$p")"
        for part in "${parts[@]}"; do
            [[ $part == . ]] && continue
            d=$d/$part
            [[ ! -L $d ]] || die "overlay path $p crosses symlink ${d#"$stage"}"
            if [[ ! -d $d ]]; then
                sudo -n install -d -m 775 -o 0 -g 0 "$d"
                echo ".${d#"$stage"} d 775 $from" >> "$dir/v1.overlay"
            fi
        done
        [[ ! -L $stage/$p && ! -d $stage/$p ]] || die "overlay path $p replaces a symlink or directory"
        mode=664
        [[ -x $src ]] && mode=775
        sudo -n install -m "$mode" -o 0 -g 0 "$src" "$stage/$p"
        echo "./$p f $mode $from" >> "$dir/v1.overlay"
    done < <(sources)
    t=$dir/rootfs.new
    sudo -n rm -f "$t"
    sudo -n mksquashfs "$stage" "$t" -comp lzo -b 131072 -noappend -no-xattrs -quiet -no-progress
    sudo -n chown "$(id -u):$(id -g)" "$t"
    (( $(stat -c %s "$t") <= mtd2 )) || die "rootfs $(stat -c %s "$t") bytes, mtd2 holds $mtd2"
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
        printf 'img_type=%s\nimg_name=%s\nimg_size=%s\nimg_md5=%s\n\n' "$3" "$name" "$(stat -c %s "$file")" "$first"
    }
    {
        printf 'ota_version=0\n\n'
        chain xImage "$dir/xImage" kernel
        chain rootfs.squashfs "$t" rootfs
    } > "$iso/ota_v0/ota_update.in"
    cp "$dir/iso/ota_v0/ota_v0.ok" "$iso/ota_v0/ota_v0.ok"
    cp "$dir/iso/ota_config.in" "$iso/ota_config.in"
    podman image exists "$image" || podman build -q -t "$image" "$repo/build" > /dev/null
    mkdir -p "$(dirname "$out")"
    rm -f "$dir/v1.upt"
    podman run --rm -v "$dir:/w" "$image" genisoimage -quiet -J -r -V CDROM -sysid LINUX -o /w/v1.upt /w/isotree
    mv "$dir/v1.upt" "$out"
    echo "fw-v1: $out rootfs $(stat -c %s "$t") of $mtd2 bytes, md5 $(md5sum < "$out" | cut -c1-32)"
}

listing() {
    (cd "$1" && sudo -n find . -printf '%p\t%y\t%m\t%U\t%G\t%s\t%n\t%l\n' | LC_ALL=C sort) > "$2.list"
    (cd "$1" && sudo -n find . -type f -print0 | LC_ALL=C sort -z | sudo -n xargs -0 sha256sum) > "$2.sha"
}

cmd_verify() {
    local bad s92 p type mode from base want have got
    t=$dir/verify
    [[ -f $out ]] || die "no $out, run fw-v1.sh pack"
    release "$dir"
    sudo -n rm -rf "$t"
    mkdir -p "$t/iso" "$t/rs" "$t/rn"
    trap 'release "$dir"' EXIT
    iso_mount "$out" "$t/iso"
    files() { (cd "$1" && find . -type f | sed -E 's/\.[0-9a-f]{32}$//; s/\.[0-9]{4}$/.N/' | LC_ALL=C sort -u); }
    diff <(files "$dir/iso") <(files "$t/iso") || die "iso file set differs from stock"
    cmp -s "$dir/iso/ota_config.in" "$t/iso/ota_config.in" && cmp -s "$dir/iso/ota_v0/ota_v0.ok" "$t/iso/ota_v0/ota_v0.ok" ||
        die "ota_config.in or ota_v0.ok differs from stock"
    mask() { sed -E '/^img_name=rootfs/,/^$/ s/^img_(size|md5)=.*/img_\1=X/' "$1"; }
    diff <(mask "$dir/iso/ota_v0/ota_update.in") <(mask "$t/iso/ota_v0/ota_update.in") ||
        die "ota_update.in differs from stock beyond the rootfs size and md5"
    echo "fw-v1: iso file set, ota_config.in, ota_v0.ok and ota_update.in as stock"
    walk "$t/iso/ota_v0" xImage "$t/xImage"
    walk "$t/iso/ota_v0" rootfs.squashfs "$t/rootfs.squashfs"
    cmp -s "$t/xImage" "$dir/xImage" || die "xImage differs from stock"
    (( $(stat -c %s "$t/rootfs.squashfs") <= mtd2 )) || die "rootfs above $mtd2 bytes"
    sb() { od -An -tu2 -j20 -N2 "$1" | tr -d ' '; od -An -tu4 -j12 -N4 "$1" | tr -d ' '; }
    [[ $(sb "$t/rootfs.squashfs") == "$(sb "$dir/rootfs.squashfs")" ]] || die "squashfs compression or block size differs from stock"
    echo "fw-v1: xImage as stock, rootfs $(stat -c %s "$t/rootfs.squashfs") of $mtd2 bytes, lzo 128 KiB as stock"
    sudo -n mount -t squashfs -o loop,ro "$dir/rootfs.squashfs" "$t/rs"
    sudo -n mount -t squashfs -o loop,ro "$t/rootfs.squashfs" "$t/rn"
    listing "$t/rs" "$t/orig"
    listing "$t/rn" "$t/v1"
    awk '{print $1}' "$dir/v1.overlay" "$dir/v1.deleted" > "$t/files"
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
            {line = substr($0, 3); split(line, a, col == "sha" ? " " : "\t"); path = col == "sha" ? a[2] : a[1]}
            !(path in f) {print}' "$t/files" -
    }
    bad=$(
        unexpected <(mask_list "$t/orig.list") <(mask_list "$t/v1.list") list
        unexpected "$t/orig.sha" "$t/v1.sha" sha
        while read -r p type mode from; do
            got=$(awk -F'\t' -v p="$p" '$1 == p {print $2, $3, $4, $5}' "$t/v1.list")
            [[ $got == "$type $mode 0 0" ]] || echo "overlay $p: image has '$got', expected '$type $mode 0 0'"
        done < "$dir/v1.overlay"
        while read -r base p from; do
            want=$(sha256sum < "$base/$p" | cut -c1-64)
            have=$(awk -v p="./$p" '$2 == p {print $1}' "$t/v1.sha")
            [[ $have == "$want" ]] || echo "overlay $p: image sha256 '$have', source '$want'"
        done < <(sources)
        while read -r p type; do
            awk -F'\t' -v p="$p" -v t="$type" '$1 == p && $2 == t {f = 1} END {exit !f}' "$t/orig.list" ||
                echo "deleted $p: not a $type in stock"
            ! awk -F'\t' -v p="$p" '$1 == p {f = 1} END {exit !f}' "$t/v1.list" || echo "deleted $p: still in the image"
        done < "$dir/v1.deleted"
    )
    [[ -z $bad ]] || { echo "$bad" | head -20 >&2; die "image differs from stock beyond its overlay and deletes"; }
    echo "fw-v1: rootfs vs stock: $(wc -l < "$t/v1.list") entries, $(wc -l < "$dir/v1.overlay") overlay entries," \
        "$(wc -l < "$dir/v1.deleted") deleted, nothing else changed"
    python3 "$repo/build/rootset.py" "$dir/rootfs" "$t" v1 "$dir/v1.deleted" "$dir/v1.overlay"
    s92=$(sudo -n cat "$t/rn/etc/init.d/S92_03_start_music_player" "$t/rn/etc/funeos/board")
    grep -qF '( setsid /usr/bin/funeos.sh' <<< "$s92" && grep -qx v1 <<< "$s92" ||
        die "S92 does not start the launcher with the v1 board"
    sudo -n grep -qF '"$r/usr/bin/adbon"' "$t/rn/usr/bin/funeos.sh" || die "the launcher does not start adb"
    [[ -z $(sudo -n find "$t/rn/etc/init.d" -maxdepth 1 -name 'S92*' ! -name S92_03_start_music_player) ]] ||
        die "another S92 script"
    for p in usr/bin/adbon etc/init.d/adb/S440adb sbin/adbserver.sh usr/bin/adbd usr/bin/bootmode.sh usr/bin/funeos \
        usr/bin/funeos-fbmsg; do
        sudo -n test -x "$t/rn/$p" || die "$p not executable in the image"
    done
    echo "fw-v1: S92 starts funeos.sh, the launcher runs adbon first, adb and recovery tools in place"
    echo "fw-v1: verify ok $out md5 $(md5sum < "$out" | cut -c1-32)"
}

case ${1:-} in
    unpack) cmd_unpack ;;
    pack) cmd_pack ;;
    verify) cmd_verify ;;
    all)
        [[ -d $dir/rootfs ]] || cmd_unpack
        cmd_pack
        cmd_verify
        ;;
    *) usage ;;
esac
