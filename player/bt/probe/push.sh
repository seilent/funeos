#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
out=${FUNEOS_BT_OUT:-$repo/player/bt/out}
a=(adb -s "${ANDROID_SERIAL:-0123456789ABCDEF}")
P=/data/funeos/bt-probe
ov=$repo/overlay/player
tmp=$out/tmp/probe
rm -rf "$tmp"
mkdir -p "$tmp/etc/system.d" "$tmp/bin"
sed "s|<includedir>/etc/funeos-bt/system.d</includedir>|<includedir>$P/etc/system.d</includedir>|" \
    "$ov/etc/funeos-bt/system.conf" > "$tmp/etc/system.conf"
cp "$ov"/etc/funeos-bt/system.d/*.conf "$tmp/etc/system.d/"
cp "$ov/etc/funeos-bt/main.conf.in" "$tmp/etc/"
cat > "$tmp/etc/system.d/fdprobe.conf" <<'X'
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <policy user="root">
    <allow own="org.funeos.FdProbe"/>
    <allow send_destination="org.funeos.FdProbe"/>
  </policy>
</busconfig>
X
cp "$out"/bin/* "$tmp/bin/"
po=${FUNEOS_PLAYER_OUT:-$repo/player/out}/mips/funeos-btcheck
[[ -f $po ]] && cp "$po" "$tmp/"
cp "$ov/usr/libexec/funeos-bt/funeos-bt" "$here/probe.sh" "$ov/var/lib/dbus/machine-id" "$tmp/"
"${a[@]}" shell "rm -rf $P && mkdir -p $P"
"${a[@]}" push "$tmp/." "$P/" > /dev/null
"${a[@]}" shell "chmod 755 $P/bin/* $P/funeos-bt $P/probe.sh $P/funeos-btcheck 2>/dev/null; ls -lR $P | head -30"
[[ ${1:-} == nosd ]] || "$repo/player/bt/build.sh" sd
