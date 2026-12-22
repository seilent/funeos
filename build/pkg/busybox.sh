#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
. "$repo/player/jobs.sh"
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
work=${FUNEOS_WORK:-$repo/work}
cfg= stock_sha=
case ${BOARD:-ap80} in
    ap80) stock=$work/stock/rootfs/bin/busybox bb_ver=1.25.0 dst=$cache/busybox-1.25.0 skip=
        bb_sha=5a0fe06885ee1b805fb459ab6aaa023fe4f2eccee4fb8c0fd9a6c17c0daca2fc ;;
    *)
        recipe=$repo/build/$BOARD/image.conf
        [[ $BOARD =~ ^[a-z0-9]+$ && -f $recipe ]] && grep -q '^busybox ' "$recipe" ||
            { echo "busybox.sh: BOARD ${BOARD}, want ap80 or a board with a busybox line in build/<board>/image.conf" >&2; exit 2; }
        read -r bb_ver dst skip bb_sha cfg <<< "$(awk '$1 == "busybox" {print $2, $3, $4, $5, $6}' "$recipe")"
        read -r from rel stock_sha <<< "$(awk '$1 == "busybox_stock" {print $2, $3, $4}' "$recipe")"
        [[ $stock_sha =~ ^[0-9a-f]{64}$ ]] ||
            { echo "busybox.sh: $recipe busybox_stock has no sha256, want FROM PATH SHA256" >&2; exit 2; }
        dst=$cache/$dst
        [[ $skip != - ]] || skip=
        [[ -z $cfg ]] || cfg=$repo/$cfg
        case $from in
            work) stock=$work/$rel ;;
            env:*:*) v=${from#env:} && v=${v%%:*} && stock=${!v:-$repo/${from##*:}}/$rel ;;
            *) echo "busybox.sh: $recipe busybox_stock $from, want work or env:VAR:DEFAULT" >&2; exit 2 ;;
        esac
        ;;
esac
mkfs_patch= udhcpc_patch=
[[ $bb_ver != 1.31.1 ]] || mkfs_patch=$repo/build/pkg/busybox-mkfs-vfat.patch
[[ $bb_ver != 1.31.1 ]] || udhcpc_patch=$repo/build/pkg/busybox-udhcpc-len.patch
relay_patch=
[[ ${BOARD:-ap80} == ap80 ]] || relay_patch=$repo/build/pkg/busybox-udhcpd-relay.patch
stock=${FUNEOS_BUSYBOX_STOCK:-$stock}
target=${1:-host}
cc=gcc
cpu=()
case $target in
    host) [[ -z $cfg ]] || skip=tc ;;
    a64)
        [[ -n ${recipe:-} && $(awk '$1 == "arch" {print $2}' "$recipe") == a64 ]] ||
            { echo "busybox.sh: target a64 is for a BOARD whose build/<board>/image.conf has arch a64" >&2; exit 2; }
        . "$repo/build/pkg/pkg.sh"
        tc_vars a64
        cc=$cache/$tc_name/bin/$tc_host-gcc
        cpu=("${tc_cpu[@]}")
        dst=$cache/busybox-$BOARD-a64-$bb_ver
        ;;
    a32)
        [[ -n ${recipe:-} && $(awk '$1 == "arch" {print $2}' "$recipe") == a32 ]] ||
            { echo "busybox.sh: target a32 is for a BOARD whose build/<board>/image.conf has arch a32" >&2; exit 2; }
        FUNEOS_PKG_ARCH=a32 . "$repo/build/pkg/pkg.sh"
        tc_vars a32
        cc=$cache/$tc_name/bin/$tc_host-gcc
        cpu=("${tc_cpu[@]}")
        dst=$cache/busybox-$BOARD-a32-$bb_ver
        ;;
    mips)
        [[ -n $cfg ]] || { echo "busybox.sh: target mips is for BOARD=v1 or r1" >&2; exit 2; }
        . "$repo/build/pkg/pkg.sh"
        cpu=("${tc_cpu[@]}" -fno-delayed-branch)
        dst=$cache/busybox-x1600-mips-$bb_ver
        ;;
    *) echo "busybox.sh: target $target, want host, a64, a32 or mips" >&2; exit 2 ;;
esac
bb_url=https://busybox.net/downloads/busybox-${bb_ver}.tar.bz2
src=$cache/src/${dst##*/}
tar=$cache/busybox-$bb_ver.tar.bz2

[[ -f $stock ]] || { echo "busybox.sh: no stock busybox at $stock, run fw.sh unpack" >&2; exit 1; }
[[ -z $stock_sha ]] || echo "$stock_sha  $stock" | sha256sum -c --status ||
    { echo "busybox.sh: $stock is not the stock busybox $stock_sha of $recipe" >&2; exit 1; }
table() {
    python3 -c '
import sys
d = open(sys.argv[1], "rb").read()
i = d.find(b"[\0[[\0")
if i < 0:
    sys.exit("busybox.sh: no applet table in " + sys.argv[1])
print("\n".join(n.decode() for n in d[i:d.index(b"\0\0", i)].split(b"\0")))
' "$1"
}
list=$(table "$stock" | grep -vxF "${skip:-.}")
findopts() {
    python3 -c '
import sys
d = open(sys.argv[1], "rb").read()
i = d.find(b"\0-follow\0")
if i < 0:
    sys.exit("busybox.sh: no find option table in " + sys.argv[1])
print("\n".join(sorted(n.decode() for n in d[i + 1:d.index(b"\0\0", i + 1)].split(b"\0"))))
' "$1"
}
fopts=$(findopts "$stock")
ccid() {
    if [[ $target == host ]]; then
        gcc -dumpfullversion
    else
        echo "$tc_sha"
    fi
}
stamp=$( (echo "$bb_sha"; echo "$list"; echo "$fopts"; ccid; echo "${cpu[*]}"
    cat "$0" ${cfg:+"$cfg"} ${mkfs_patch:+"$mkfs_patch"} ${relay_patch:+"$relay_patch"} \
        ${udhcpc_patch:+"$udhcpc_patch"}) | sha256sum | cut -c1-16)
lock=$dst.lock
dst=$dst-$stamp
fresh() { [[ -x $dst/bin/busybox ]]; }
if fresh; then
    echo "$dst/bin"
    exit 0
fi
mkdir -p "$cache/src"
exec 9> "$lock"
flock 9
if fresh; then
    echo "$dst/bin"
    exit 0
fi
if [[ $target != host && ! -x $cc ]]; then
    pkg_fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    tc_unpack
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
if [[ -n $mkfs_patch ]]; then
    patch -p1 -s --no-backup-if-mismatch < "$mkfs_patch" || { echo "busybox.sh: $mkfs_patch does not apply" >&2; exit 1; }
fi
if [[ -n $relay_patch ]]; then
    patch -p1 -s -F0 --no-backup-if-mismatch < "$relay_patch" || { echo "busybox.sh: $relay_patch does not apply" >&2; exit 1; }
fi
if [[ -n $udhcpc_patch ]]; then
    patch -p1 -s -F0 --no-backup-if-mismatch < "$udhcpc_patch" ||
        { echo "busybox.sh: $udhcpc_patch does not apply" >&2; exit 1; }
fi
[[ -z $cfg && $target == host ]] || export KCONFIG_NOTIMESTAMP=1
if [[ -n $cfg ]]; then
    own=
    [[ $target != host ]] || own='|USE_BB_PWD_GRP|USE_BB_SHADOW'
    {
        grep -vE "^(# )?CONFIG_(EXTRA_CFLAGS|CROSS_COMPILER_PREFIX${skip:+|TC|FEATURE_TC_[A-Z_]+}$own)[= ]" "$cfg"
        echo "CONFIG_EXTRA_CFLAGS=\"-std=gnu99${cpu[*]:+ ${cpu[*]}}\""
        [[ $target == host ]] && echo 'CONFIG_CROSS_COMPILER_PREFIX=""' || echo "CONFIG_CROSS_COMPILER_PREFIX=\"${cc%gcc}\""
        [[ -z $skip ]] || echo '# CONFIG_TC is not set'
        [[ -z $own ]] || printf 'CONFIG_%s=y\n' USE_BB_PWD_GRP USE_BB_SHADOW
    } > .config
    cp .config .config.want
    make oldconfig < /dev/null > build.log 2>&1 || { tail -n 20 build.log >&2; echo "busybox.sh: $cfg is not a full 1.31.1 config" >&2; exit 1; }
    diff <(grep -v '^#' .config.want | sort) <(grep -v '^#' .config | sort) >&2 ||
        { echo "busybox.sh: make oldconfig changed $cfg" >&2; exit 1; }
else
    make defconfig > build.log 2>&1
    grep -rhoE 'IF_[A-Z0-9_]+\( *(IF_[A-Z0-9_]+\( *)*APPLET[A-Z_]*\([^,]+,' include/applets.src.h $(grep -rlE '^//applet:' --include=*.c .) |
        sed -E 's/^IF_([A-Z0-9_]+)\( *(IF_[A-Z0-9_]+\( *)*APPLET[A-Z_]*\( *([^ ,]+) *,$/\1 \3/' |
        awk 'NR == FNR {want[$0] = 1; next} {on[$1] = ($1 in on ? on[$1] : 1) && ($2 in want)} END {for (s in on) print s, on[s] ? "y" : "n"}' \
            <(echo "$list"; echo busybox) - > applets.cfg
    grep -oE 'IF_FEATURE_FIND_[A-Z0-9_]+\([[:space:]]*"[^"\\]+' findutils/find.c | sed -E 's/^IF_([A-Z0-9_]+)\([[:space:]]*"/\1 /' |
        awk 'NR == FNR {have[$0] = 1; next} {on[$1] = on[$1] || ($2 in have)} END {for (s in on) if (!on[s]) print s, "n"}' \
            <(echo "$fopts") - >> applets.cfg
    awk 'NR == FNR {s["CONFIG_" $1] = 1; next} {k = $0; sub(/^# /, "", k); sub(/[= ].*/, "", k)} !(k in s)' applets.cfg .config > .config.new
    {
        if [[ $target == a32 ]]; then
            grep -vE '^(# )?CONFIG_(STATIC|EXTRA_CFLAGS|CROSS_COMPILER_PREFIX|MONOTONIC_SYSCALL)[= ]' .config.new
            echo '# CONFIG_MONOTONIC_SYSCALL is not set'
        else
            grep -vE '^(# )?CONFIG_(STATIC|EXTRA_CFLAGS|CROSS_COMPILER_PREFIX)[= ]' .config.new
        fi
        awk '{print ($2 == "y") ? "CONFIG_" $1 "=y" : "# CONFIG_" $1 " is not set"}' applets.cfg
        echo CONFIG_STATIC=y
        echo "CONFIG_EXTRA_CFLAGS=\"-std=gnu99${cpu[*]:+ ${cpu[*]}}\""
        [[ $target == host ]] || echo "CONFIG_CROSS_COMPILER_PREFIX=\"${cc%gcc}\""
    } > .config
    rm .config.new
    { yes '' || true; } | make oldconfig >> build.log 2>&1
fi
make -j"$jobs" CRYPT_AVAILABLE=n busybox >> build.log 2>&1 || { tail -n 40 build.log >&2; echo "busybox.sh: build failed, $src/build.log" >&2; exit 1; }
if [[ $target == host ]]; then
    have=$(./busybox --list | grep -vx busybox | sort)
else
    "${cc%gcc}strip" busybox
    [[ $target == a64 ]] || pkg_elf busybox
    have=$(table busybox | grep -vx busybox | sort)
fi
if [[ $have != "$(echo "$list" | grep -vx busybox | sort)" ]]; then
    echo "busybox.sh: applets differ from the stock busybox:" >&2
    diff <(echo "$list" | grep -vx busybox | sort) <(echo "$have") >&2 || true
    exit 1
fi
if [[ $(findopts busybox) != "$fopts" ]]; then
    echo "busybox.sh: find options differ from the stock busybox:" >&2
    diff <(echo "$fopts") <(findopts busybox) >&2 || true
    exit 1
fi
rm -rf "$dst.part"
mkdir -p "$dst.part/bin"
cp busybox "$dst.part/bin/busybox"
if [[ $target == host ]]; then
    for a in $have; do
        [[ $a == busybox ]] || ln -s busybox "$dst.part/bin/$a"
    done
else
    make busybox.links >> build.log 2>&1
    cp busybox.links LICENSE "$dst.part/"
    cp .config "$dst.part/busybox.config"
fi
rm -rf "$dst"
mv "$dst.part" "$dst"
if [[ $target == host ]]; then
    echo "busybox.sh: $("$dst/bin/busybox" 2>&1 | sed -n 1p), $(echo "$have" | wc -l) applets" >&2
else
    echo "busybox.sh: $dst/bin/busybox $bb_ver $target, $(echo "$have" | wc -l) applets" >&2
fi
echo "$dst/bin"
