set -eu
: "${FONTS:?FONTS is the dir holding the player faces}"
: "${OUT:?OUT is the dir the list goes to}"
repo=$(cd "$(dirname "$0")/../../.." && pwd)
b=m500
die() {
    echo "extra.sh: $*" >&2
    exit 1
}
. "$repo/build/lib/identity.sh"
po=${FUNEOS_PLAYER_OUT:-$repo/player/out}/m500
e2=$("$repo/build/pkg/e2fsprogs.sh" a64) || die "build/pkg/e2fsprogs.sh a64 failed"
exf=$(FUNEOS_PKG_ARCH=a64 "$repo/build/pkg/exfatprogs.sh" | tail -n 1) || die "build/pkg/exfatprogs.sh a64 failed"
mkdir -p "$OUT"
{
    echo "755:usr/bin/funeos-rescue=$po/a64/funeos-rescue"
    echo "755:usr/bin/funeos-flock=$po/a64/funeos-flock"
    echo "755:usr/bin/funeos-fbmsg=$po/a64/funeos-fbmsg"
    echo "755:usr/bin/funeos-fatck=$po/a64/funeos-fatck"
    echo "755:usr/bin/funeos-plslot=$po/a64/funeos-plslot"
    echo "111:usr/lib/funeos/fsck/="
    echo "755:usr/lib/funeos/fsck/fsck.exfat=$exf/fsck.exfat"
    echo "755:usr/bin/e2fsck=$e2/e2fsck"
    echo "755:usr/bin/mke2fs=$e2/mke2fs"
    echo "644:usr/share/funeos/mke2fs.conf=$repo/build/m500/rootfs/etc/mke2fs.conf"
    echo "644:usr/share/doc/funeos/licenses/e2fsprogs.txt=$e2/NOTICE"
    echo "644:usr/share/doc/funeos/licenses/exfatprogs.txt=$exf/licenses/exfatprogs.txt"
    echo "755:usr/libexec/funeos-rec=$repo/build/recovery/funeos-rec"
    echo "755:usr/libexec/funeos-datafw=$repo/build/rootfs/usr/libexec/funeos-datafw"
    echo "644:usr/libexec/funeos-bounded.sh=$repo/build/rootfs/usr/libexec/funeos-bounded.sh"
    echo "644:usr/libexec/funeos-m500-clock.sh=$repo/build/m500/init/clock.sh"
    echo "644:usr/libexec/funeos-m500-storage.sh=$repo/build/m500/recovery/storage.sh"
    echo "644:usr/libexec/funeos-logmask.sed=$repo/build/rootfs/usr/libexec/funeos-logmask.sed"
    echo "644:etc/funeos/datatable=$po/datatable"
    echo "644:etc/funeos/board=$OUT/board"
    echo "644:etc/funeos/build=$OUT/build"
    echo "644:usr/share/funeos/fonts/OFL.txt=$FONTS/OFL.txt"
    for f in $(face_files ramdisk); do
        echo "644:usr/share/funeos/fonts/$f=$FONTS/$f"
    done
} > "$OUT/extra.txt"
echo m500 > "$OUT/board"
md5sum < "$po/a64/funeos" | cut -c1-32 > "$OUT/build"
twice=$(cut -d= -f1 "$OUT/extra.txt" | sort | uniq -d)
[ -z "$twice" ] || die "listed twice: $twice"
rm -rf "${OUT:?}/stage"
mkdir -p "$OUT/stage/usr/share/funeos/fonts"
while IFS== read -r dest src; do
    case ${dest#*:} in usr/share/funeos/fonts/*) cp "$src" "$OUT/stage/${dest#*:}" ;; esac
done < "$OUT/extra.txt"
font_check "$OUT/stage" "the m500 recovery ramdisk"
while IFS== read -r dest src; do
    [ "${dest%/}" = "$dest" ] || continue
    [ -s "$src" ] || die "$src is missing or empty"
done < "$OUT/extra.txt"
