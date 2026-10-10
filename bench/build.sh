#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${1:-$here/out}

tc_name=mips32el--musl--stable-2026.08-1
tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/${tc_name}.tar.xz
tc_sha=e8517d51ba86699d5efaac62fc50fd9267dbdbc8b2cd3eb5b658db3582286778

deps=(
    "stb_truetype.h https://raw.githubusercontent.com/nothings/stb/6e9f34d5429cf16790ec43c9bac3f1ee4ad1f760/stb_truetype.h ecd30b05e0dd4fea3a13c26810dd9e1992dc379049482c393d5a19e6b5090aab"
    "stb_image.h https://raw.githubusercontent.com/nothings/stb/013ac3beddff3dbffafd5177e7972067cd2b5083/stb_image.h 594c2fe35d49488b4382dbfaec8f98366defca819d916ac95becf3e75f4200b3"
    "dr_flac.h https://raw.githubusercontent.com/mackron/dr_libs/dfe8377631000664666519fdb83da193fd8037f4/dr_flac.h 111144e778f55738db6851cb226015c419e00d04b916a09506d4856d9cff945c"
)

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    curl -sSfL -o "$dst.part" "$url"
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

mkdir -p "$cache/inc" "$out"
fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
if [[ ! -d $cache/$tc_name ]]; then
    rm -rf "$cache/$tc_name.part"
    mkdir "$cache/$tc_name.part"
    tar -C "$cache/$tc_name.part" -xJf "$cache/$tc_name.tar.xz"
    mv "$cache/$tc_name.part/$tc_name" "$cache/$tc_name"
    rmdir "$cache/$tc_name.part"
fi
for d in "${deps[@]}"; do
    read -r name url sha <<<"$d"
    fetch "$url" "$cache/inc/$name" "$sha"
done

bin=$cache/$tc_name/bin
"$bin/mipsel-linux-g++" -std=c++17 -O2 -march=mips32r2 -static -Wall -Wno-unused-function \
    -I"$cache/inc" -o "$out/dapbench" "$here/dapbench.cpp" -lpthread
"$bin/mipsel-linux-strip" "$out/dapbench"
cp "$here/run.sh" "$out/run.sh"
cp "$here/../device/player.sh" "$here/../device/backup.sh" "$out/"
chmod +x "$out/dapbench" "$out/run.sh" "$out/backup.sh"
echo "build.sh: $out/dapbench"
