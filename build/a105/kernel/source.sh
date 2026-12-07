#!/usr/bin/env bash
set -euo pipefail
umask 022

here=$(cd "$(dirname "$0")" && pwd)
ksrc=vendor/nxp-opensource/kernel_imx

die() {
    echo "a105 kernel source.sh: $*" >&2
    exit 1
}

[[ $# == 2 ]] || { echo "usage: source.sh WORK DIR (WORK from build.sh, the tarball goes to DIR)" >&2; exit 2; }
src=$1/tree/$ksrc
dst=$2
[[ -f $src/Makefile && -f $src/fs/exfat/super.c ]] || die "no patched kernel_imx in $src, run build.sh tree first"
mkdir -p "$dst"
t=(tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --exclude=__pycache__ --exclude='*.pyc')
"${t[@]}" -C "$(dirname "$src")" -c kernel_imx -C "$(dirname "$here")" "$(basename "$here")" |
    gzip -n > "$dst/funeos-a105-kernel.tar.gz"
(cd "$dst" && sha256sum funeos-a105-kernel.tar.gz)
