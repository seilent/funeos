#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
b=${BOARD:-}
o=${FUNEOS_PLAYER_OUT:-$repo/player/out}/$b
bt=${FUNEOS_BT_OUT:-$repo/player/bt/out-a32}
km=${FUNEOS_A30_KERNEL_OUT:-$repo-a30-kernel-out}/modules
gl=1030
die() {
    echo "payload: $*" >&2
    exit 1
}
(($# == 1)) && [[ $b == a30 || $b == a40 || $b == a50 ]] ||
    { echo "usage: BOARD=a30|a40|a50 payload.sh <new out dir>" >&2; exit 2; }
out=$1
[[ ! -e $out ]] || die "$out exists"
for f in "$o/a32/funeos" "$o/a32g/funeos-gl" "$o/a32/funeos-fbmsg" "$o/a32/funeos-fatck" "$o/trust" "$o/seq" \
    "$o/datatable"; do
    [[ -f $f ]] || die "no $f, run BOARD=$b player/build.sh dev"
done
if [[ $b == a30 ]]; then
    for f in bluetoothd bluealsad btattach btmgmt dbus-daemon funeos-stpbt; do
        [[ -f $bt/bin/$f ]] || die "no $bt/bin/$f, run BOARD=a30 player/bt/build.sh"
    done
    BOARD=a30 FUNEOS_BT_OUT=$bt "$repo/player/bt/build.sh" check || die "player/bt/build.sh check refuses $bt"
    compgen -G "$bt/licenses/*.txt" > /dev/null || die "no license texts in $bt/licenses"
    for f in bluetooth.ko rfcomm.ko hci_vhci.ko; do
        [[ -f $km/$f ]] || die "no $km/$f, run build/a30/kmod/build.sh"
    done
fi
n=$(find "$o/fonts" -maxdepth 1 -type f 2> /dev/null | wc -l)
[[ $n == 12 && -f $o/fonts/selawk.ttf ]] || die "$o/fonts holds $n files, want the 12 with selawk.ttf"
for f in default.otf Korean.ttf; do
    [[ -f $o/fallback/$f ]] || die "no $o/fallback/$f, run BOARD=$b player/build.sh dev"
done
c=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$o/a32/funeos") ||
    die "keys.py --trust refuses $o/a32/funeos"
[[ $(< "$o/trust") == "$c" ]] || die "$o/a32/funeos is a $c build, $o/trust says $(< "$o/trust")"
bb=$(BOARD=a30 "$repo/build/pkg/busybox.sh" a32) || die "BOARD=a30 build/pkg/busybox.sh a32 failed"
e2=$("$repo/build/pkg/e2fsprogs.sh" a32) || die "build/pkg/e2fsprogs.sh a32 failed"
[[ -f ${bb%/bin}/busybox.links ]] || die "no ${bb%/bin}/busybox.links"
umask 022
mkdir -p "$out/usr/bin" "$out/usr/libexec/funeos-bin" "$out/usr/share/funeos/fonts" "$out/usr/resource/fonts" \
    "$out/etc/funeos"
install -m 755 "$o/a32/funeos" "$o/a32/funeos-fbmsg" "$o/a32/funeos-fatck" "$repo/build/rootfs/usr/bin/funeos.sh" \
    "$out/usr/bin/"
install -m 750 "$o/a32g/funeos-gl" "$out/usr/bin/funeos-gl"
install -m 644 "$repo/build/rootfs/usr/libexec/funeos-bounded.sh" "$repo/build/rootfs/usr/libexec/funeos-logmask.sed" \
    "$out/usr/libexec/"
install -m 755 "$repo/build/a30/rootfs/usr/libexec/funeos-adb" "$repo/build/a30/rootfs/usr/libexec/funeos-data" \
    "$repo/build/rootfs/usr/libexec/funeos-datafw" "$out/usr/libexec/"
install -m 755 "$bb/busybox" "$e2/e2fsck" "$e2/mke2fs" "$e2/tune2fs" "$out/usr/libexec/funeos-bin/"
while read -r a; do
    a=${a##*/}
    [[ $a == busybox || -e $out/usr/libexec/funeos-bin/$a ]] || ln -s busybox "$out/usr/libexec/funeos-bin/$a"
done < "${bb%/bin}/busybox.links"
for a in sh dd od tr md5sum mount umount mv cp wc readlink mkdir rmdir ls grep head chmod sync rm pidof sleep sed find \
    tail cat awk chown cut dirname mkdosfs setsid df date touch xargs nice; do
    [[ -L $out/usr/libexec/funeos-bin/$a ]] || die "busybox has no $a applet, which our scripts run"
done
install -m 644 "$o"/fonts/* "$out/usr/share/funeos/fonts/"
install -m 644 "$o/fallback/default.otf" "$o/fallback/Korean.ttf" "$out/usr/resource/fonts/"
install -m 644 "$repo/build/a30/rootfs/etc/mke2fs.conf" "$out/etc/mke2fs.conf"
if [[ $b == a30 ]]; then
    install -d -m 755 "$out/usr/libexec/funeos-bt" "$out/etc/funeos-bt/system.d"
    install -m 755 "$bt/bin/bluetoothd" "$bt/bin/bluealsad" "$bt/bin/funeos-stpbt" \
        "$repo/build/rootfs/usr/libexec/funeos-bt/funeos-bt" "$out/usr/libexec/funeos-bt/"
    install -m 644 "$km/bluetooth.ko" "$km/rfcomm.ko" "$km/hci_vhci.ko" "$out/usr/libexec/funeos-bt/"
    install -m 755 "$bt/bin/btattach" "$bt/bin/btmgmt" "$bt/bin/dbus-daemon" "$out/usr/bin/"
    install -m 644 "$repo/build/rootfs/etc/funeos-bt/main.conf.in" "$repo/build/rootfs/etc/funeos-bt/system.conf" \
        "$out/etc/funeos-bt/"
    install -m 644 "$repo/build/rootfs/etc/funeos-bt/system.d/bluetooth.conf" \
        "$repo/build/rootfs/etc/funeos-bt/system.d/org.bluealsa.conf" "$out/etc/funeos-bt/system.d/"
fi
lics=("$o/licenses" "$o/audio/$b/licenses")
[[ $b != a30 ]] || lics+=("$bt/licenses")
install -d -m 755 "$out/usr/share/doc/funeos/licenses"
install -m 644 "$repo/LICENSE" "$repo/THIRD_PARTY.md" "$out/usr/share/doc/funeos/"
install -m 644 "${bb%/bin}/LICENSE" "$out/usr/share/doc/funeos/licenses/busybox.txt"
install -m 644 "$e2/NOTICE" "$out/usr/share/doc/funeos/licenses/e2fsprogs.txt"
install -m 644 "$repo/kernel/COPYING" "$out/usr/share/doc/funeos/licenses/linux.txt"
for d in "${lics[@]}"; do
    compgen -G "$d/*.txt" > /dev/null || die "no license texts in $d"
    for f in "$d"/*.txt; do
        p=$out/usr/share/doc/funeos/licenses/${f##*/}
        if [[ -e $p ]]; then
            cmp -s "$f" "$p" || die "${p#"$out"/} differs between two license sources"
            continue
        fi
        install -m 644 "$f" "$p"
    done
done
echo "$b" > "$out/etc/funeos/board"
md5sum < "$o/a32/funeos" | cut -c1-32 > "$out/etc/funeos/build"
echo "$c" > "$out/etc/funeos/trust"
[[ $c == release ]] && echo 0 > "$out/etc/funeos/testkey" || echo 1 > "$out/etc/funeos/testkey"
install -m 644 "$o/seq" "$out/etc/funeos/seq"
install -m 644 "$o/datatable" "$out/etc/funeos/datatable"
case $("$repo/build/lib/trait.sh" "$b" kLogCopy) in
    Datafw)
        cmp -s "$out/usr/libexec/funeos-datafw" "$repo/build/rootfs/usr/libexec/funeos-datafw" &&
            cmp -s "$out/usr/libexec/funeos-logmask.sed" "$repo/build/rootfs/usr/libexec/funeos-logmask.sed" &&
            cmp -s "$out/etc/funeos/datatable" "$o/datatable" && [[ -f $out/usr/libexec/funeos-bounded.sh ]] ||
            die "kLogCopy Datafw, and the payload lacks funeos-datafw, funeos-bounded.sh, the log mask or the datatable"
        ;;
    Cardfw) [[ -f $out/usr/libexec/funeos-cardfw ]] || die "kLogCopy Cardfw, and the payload has no funeos-cardfw" ;;
    None) ;;
    *) die "no kLogCopy in the $b board facts" ;;
esac
echo "gl:x:$gl:" > "$out/etc/group"
chmod 644 "$out/etc/funeos/board" "$out/etc/funeos/build" "$out/etc/funeos/trust" "$out/etc/funeos/testkey" \
    "$out/etc/group"
(
    cd "$out"
    find . -mindepth 1 | sort | while read -r p; do
        q=${p#./}
        g=0
        [[ $q == usr/bin/funeos-gl ]] && g=$gl
        if [[ -L $p ]]; then
            echo "l 0 0 $(stat -c %a "$p") $(readlink "$p") $q"
        elif [[ -d $p ]]; then
            echo "d 0 0 $(stat -c %a "$p") - $q"
        else
            echo "f 0 $g $(stat -c %a "$p") $(md5sum < "$p" | cut -c1-32) $q"
        fi
    done
) > "$out.manifest"
! find "$out" -perm /6000 | grep -q . || die "a setuid or setgid file in $out"
echo "payload: $b, $out, $(grep -c . "$out.manifest") entries, trust $c, manifest $out.manifest" \
    "md5 $(md5sum < "$out.manifest" | cut -c1-32)"
