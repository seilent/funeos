#!/usr/bin/env bash
set -euo pipefail

cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
dst=$cache/avb
g=https://android.googlesource.com
tools=(
    "avbtool.py platform/external/avb android-14.0.0_r1 avbtool.py 1f1fddd2764eba76dc659415406062251edcf2eb6b4e83b0f01d0224cd631281"
    "mkbootimg.py platform/system/tools/mkbootimg android-11.0.0_r1 mkbootimg.py 5579fb6bcb9e89e790a70fb9ccf3c00cf56e3e46aef74d84fcb0964887e5576e"
    "mkdtboimg.py platform/system/libufdt android-14.0.0_r1 utils/src/mkdtboimg.py 04011264802cc566cb994b71344fd20e6f58363293e4ce80757b8176a165d7be"
)

mkdir -p "$dst"
for e in "${tools[@]}"; do
    read -r name project tag path sha <<<"$e"
    f=$dst/$name
    if [[ -f $f ]] && echo "$sha  $f" | sha256sum -c --status; then
        continue
    fi
    url="$g/$project/+/refs/tags/$tag/$path?format=TEXT"
    curl -sSfL --retry 4 --retry-all-errors "$url" | base64 -d > "$f.part" ||
        { echo "avb/tools.sh: fetch failed for $url" >&2; exit 1; }
    echo "$sha  $f.part" | sha256sum -c --status || { echo "avb/tools.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$f.part" "$f"
done
echo "$dst"
