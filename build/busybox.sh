#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
work=${FUNEOS_WORK:-$repo/work}
stock=$work/stock/rootfs/bin/busybox
bb_ver=1.25.0
bb_url=https://busybox.net/downloads/busybox-${bb_ver}.tar.bz2
bb_sha=5a0fe06885ee1b805fb459ab6aaa023fe4f2eccee4fb8c0fd9a6c17c0daca2fc
src=$cache/src/busybox-$bb_ver
dst=$cache/busybox-$bb_ver
tar=$cache/busybox-$bb_ver.tar.bz2

[[ -f $stock ]] || { echo "busybox.sh: no stock busybox at $stock, run fw.sh unpack" >&2; exit 1; }
list=$(python3 -c '
import sys
d = open(sys.argv[1], "rb").read()
i = d.find(b"[\0[[\0")
if i < 0:
    sys.exit("busybox.sh: no applet table in the stock busybox")
print("\n".join(n.decode() for n in d[i:d.index(b"\0\0", i)].split(b"\0")))
' "$stock")
stamp=$( (echo "$bb_sha"; echo "$list"; gcc -dumpfullversion; cat "$0") | sha256sum | cut -c1-16)
fresh() { [[ -x $dst/bin/busybox && $(cat "$dst/.stamp" 2>/dev/null) == "$stamp" ]]; }
if fresh; then
    echo "$dst/bin"
    exit 0
fi
mkdir -p "$cache/src"
exec 9> "$cache/busybox-$bb_ver.lock"
flock 9
if fresh; then
    echo "$dst/bin"
    exit 0
fi

if ! { [[ -f $tar ]] && echo "$bb_sha  $tar" | sha256sum -c --status; }; then
    curl -sSfL -o "$tar.part" "$bb_url"
    echo "$bb_sha  $tar.part" | sha256sum -c --status || { echo "busybox.sh: sha256 mismatch for $bb_url" >&2; exit 1; }
    mv "$tar.part" "$tar"
fi
rm -rf "$src"
mkdir -p "$src"
tar -C "$src" --strip-components=1 -xjf "$tar"
cd "$src"
for f in coreutils/date.c util-linux/rdate.c; do
    grep -q 'stime(&' "$f" || { echo "busybox.sh: no stime call in $f" >&2; exit 1; }
    sed -i 's/stime(&\([a-z_.]*\))/clock_settime(CLOCK_REALTIME, \&(struct timespec){\1})/' "$f"
    ! grep -q 'stime(' "$f" || { echo "busybox.sh: stime left in $f" >&2; exit 1; }
done
make defconfig > build.log 2>&1
grep -rhoE 'IF_[A-Z0-9_]+\( *APPLET[A-Z_]*\([^,]+,' include/applets.src.h $(grep -rlE '^//applet:' --include=*.c .) |
    sed -E 's/^IF_([A-Z0-9_]+)\( *APPLET[A-Z_]*\( *([^ ,]+) *,$/\1 \2/' |
    awk 'NR == FNR {want[$0] = 1; next} {on[$1] = ($1 in on ? on[$1] : 1) && ($2 in want)} END {for (s in on) print s, on[s] ? "y" : "n"}' \
        <(echo "$list") - > applets.cfg
awk 'NR == FNR {s["CONFIG_" $1] = 1; next} {k = $0; sub(/^# /, "", k); sub(/[= ].*/, "", k)} !(k in s)' applets.cfg .config > .config.new
{
    grep -vE '^(# )?CONFIG_(STATIC|EXTRA_CFLAGS)[= ]' .config.new
    awk '{print ($2 == "y") ? "CONFIG_" $1 "=y" : "# CONFIG_" $1 " is not set"}' applets.cfg
    echo CONFIG_STATIC=y
    echo 'CONFIG_EXTRA_CFLAGS="-std=gnu99"'
} > .config
rm .config.new
{ yes '' || true; } | make oldconfig >> build.log 2>&1
make -j"$(nproc)" CRYPT_AVAILABLE=n busybox >> build.log 2>&1 || { tail -n 40 build.log >&2; echo "busybox.sh: build failed, $src/build.log" >&2; exit 1; }
have=$(./busybox --list | sort)
if [[ $have != "$(echo "$list" | sort)" ]]; then
    echo "busybox.sh: applets differ from the stock busybox:" >&2
    diff <(echo "$list" | sort) <(echo "$have") >&2 || true
    exit 1
fi
rm -rf "$dst.part"
mkdir -p "$dst.part/bin"
cp busybox "$dst.part/bin/busybox"
for a in $have; do
    [[ $a == busybox ]] || ln -s busybox "$dst.part/bin/$a"
done
echo "$stamp" > "$dst.part/.stamp"
rm -rf "$dst"
mv "$dst.part" "$dst"
echo "busybox.sh: $("$dst/bin/busybox" 2>&1 | sed -n 1p), $(echo "$have" | wc -l) applets" >&2
echo "$dst/bin"
