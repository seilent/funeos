#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

ver=2.12
url=https://w1.fi/releases/wpa_supplicant-$ver.tar.gz
sha=08e23937e16d0155e55cab2b51f51fbe10d80a1aa91c4e15442645059b737ef6
tar=$cache/wpa_supplicant-$ver.tar.gz
refused=$repo/build/pkg/wpa_supplicant-refused-join.patch
aborted=$repo/build/pkg/wpa_supplicant-aborted-scan.patch
first=$repo/build/pkg/wpa_supplicant-2ghz-first.patch
export SOURCE_DATE_EPOCH=1786060800

nl=$("$repo/build/pkg/libnl.sh")
if ! pkg_start wpa_supplicant "$sha" "$(cat "$nl/.stamp")" "$(sha256sum < "$refused")" "$(sha256sum < "$aborted")" \
    "$(sha256sum < "$first")"; then
    echo "$dst"
    exit 0
fi
pkg_fetch "$url" "$tar" "$sha"
pkg_unpack "$tar"
for p in "$refused" "$aborted" "$first"; do
    patch -d "$src" -p1 -F0 -s --no-backup-if-mismatch < "$p" || { echo "$me: $p does not apply" >&2; exit 1; }
done
cd "$src/wpa_supplicant"
grep -qx '#define DEFAULT_BSS_MAX_COUNT 1000' config.h ||
    { echo "$me: no DEFAULT_BSS_MAX_COUNT 1000 in $src/wpa_supplicant/config.h (funeos-wifi bss_wpa)" >&2; exit 1; }
cat > .config <<'CFG'
CONFIG_DRIVER_NL80211=y
CONFIG_LIBNL32=y
CONFIG_CTRL_IFACE=y
CONFIG_BACKEND=file
CONFIG_OS=unix
CONFIG_ELOOP=eloop
CONFIG_L2_PACKET=linux
CONFIG_SME=y
CONFIG_TLS=internal
CONFIG_INTERNAL_LIBTOMMATH=y
CONFIG_GETRANDOM=y
CFG
make -j"$jobs" CC="$cc" LIBNL_INC="$nl/include" EXTRA_CFLAGS="$cflags" LDFLAGS="-static -Wl,--gc-sections -L$nl/lib" \
    EXTRALIBS="-lnl-3" V=1 wpa_supplicant wpa_cli > build.log 2>&1 ||
    { tail -n 30 build.log >&2; echo "$me: build failed, $src/wpa_supplicant/build.log" >&2; exit 1; }
rm -rf "${dst:?}.part"
mkdir -p "$dst.part/licenses" "$dst.part/dev"
cp wpa_supplicant "$dst.part/"
cp wpa_cli "$dst.part/dev/"
"$bin/$tc_host-strip" "$dst.part/wpa_supplicant" "$dst.part/dev/wpa_cli"
pkg_elf "$dst.part/wpa_supplicant" "$dst.part/dev/wpa_cli"
grep -qx "wpa_supplicant v$ver" <(strings "$dst.part/wpa_supplicant") || { echo "$me: no version string v$ver" >&2; exit 1; }
awk 'NR <= 5 {print; next} NR == 6 {print ""} /^License$/ {on = 1} on {print} on && /POSSIBILITY OF SUCH DAMAGE\.$/ {exit}' \
    "$src/README" > "$dst.part/licenses/wpa_supplicant.txt"
grep -q 'Redistributions in binary form' "$dst.part/licenses/wpa_supplicant.txt" ||
    { echo "$me: no license terms in $src/README" >&2; exit 1; }
cp "$nl/licenses/libnl.txt" "$dst.part/licenses/"
pkg_done wpa_supplicant dev/wpa_cli
