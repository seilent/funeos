#!/usr/bin/env bash
set -euo pipefail
. "$(dirname "$0")/pkg.sh"

cjk_url=https://raw.githubusercontent.com/googlefonts/noto-cjk/a384263c8b32e184c824cd1a2d2b87db06e8455d/LICENSE
cjk_sha=cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30
nanum_url=https://sources.debian.org/data/main/f/fonts-nanum/20140930-1/debian/copyright
nanum_sha=22fec9ba9c9eee012d05bfe0ea0c8f75ad5fec4a557e3506e94cacde04b4dba0
ccby_url=https://raw.githubusercontent.com/spdx/license-list-data/d685a936bed3dbdd9b668c51f5e0f467ed5d1bd5/text/CC-BY-4.0.txt
ccby_sha=d557539df68e771cc1eedcc91d13f70fca930e508d11eedcafa4b15db49e3744
dst=$pkgout/fontlic

pkg_fetch "$cjk_url" "$cache/noto-cjk-a384263c-LICENSE" "$cjk_sha"
pkg_fetch "$nanum_url" "$cache/fonts-nanum-20140930-1-copyright" "$nanum_sha"
pkg_fetch "$ccby_url" "$cache/spdx-d685a936-CC-BY-4.0.txt" "$ccby_sha"
mkdir -p "$pkgout"
exec 9> "$dst.lock"
flock 9
rm -rf "${dst:?}.part"
mkdir -p "$dst.part/licenses"
cp "$cache/noto-cjk-a384263c-LICENSE" "$dst.part/licenses/noto-cjk.txt"
cp "$cache/fonts-nanum-20140930-1-copyright" "$dst.part/licenses/nanum.txt"
{
    printf 'CS ChatThaiUI (/usr/resource/fonts/Thai.ttf, unchanged): Copyright (c) 2014 by Chanok Samiti\n'
    printf '(http://boonuni.org), under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/).\n\n'
    cat "$cache/spdx-d685a936-CC-BY-4.0.txt"
} > "$dst.part/licenses/chatthai.txt"
rm -rf "${dst:?}"
mv "$dst.part" "$dst"
echo "$dst"
