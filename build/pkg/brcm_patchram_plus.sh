#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

rev=8b4a2d841b15ab312a99cccbe465f9c4fc3af5f4
base=https://raw.githubusercontent.com/AsteroidOS/brcm-patchram-plus/$rev
sha=3c2e440e7ea1bf95e1cfaa2c913a851e1ea60df07e6f2d9db5b2c5648f60d80f
lic_sha=26324f5c563b7e338c2876c8abe90c3681c1e9a6163fc59b494c94ad6493eda4
apache_url=https://www.apache.org/licenses/LICENSE-2.0.txt
apache_sha=cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30
c=$cache/brcm_patchram_plus-${rev:0:8}.c
export SOURCE_DATE_EPOCH=1775001600

pkg_fetch "$base/src/main.c" "$c" "$sha"
pkg_fetch "$base/COPYING" "$c.COPYING" "$lic_sha"
[[ ${1:-} != source ]] || exit 0
if ! pkg_start brcm_patchram_plus "$sha" "$lic_sha" "$apache_sha"; then
    echo "$dst"
    exit 0
fi
pkg_fetch "$apache_url" "$cache/Apache-2.0.txt" "$apache_sha"
rm -rf "${dst:?}.part"
mkdir -p "$dst.part/licenses"
"$cc" $cflags -w -static -Wl,--gc-sections -o "$dst.part/brcm_patchram_plus" "$c"
"$bin/$tc_host-strip" "$dst.part/brcm_patchram_plus"
pkg_elf "$dst.part/brcm_patchram_plus"
for o in enable_hci no2bytes baudrate patchram tosleep bd_addr use_baudrate_for_download; do
    grep -qx "$o" <(strings "$dst.part/brcm_patchram_plus") || { echo "$me: no option $o" >&2; exit 1; }
done
cat "$c.COPYING" "$cache/Apache-2.0.txt" > "$dst.part/licenses/brcm_patchram_plus.txt"
pkg_done brcm_patchram_plus
