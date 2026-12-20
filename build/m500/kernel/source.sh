#!/usr/bin/env bash
set -euo pipefail
umask 022

here=$(cd "$(dirname "$0")" && pwd)

die() {
    echo "m500 kernel source.sh: $*" >&2
    exit 1
}

[[ $# == 2 ]] || { echo "usage: source.sh WORK DIR (WORK from build.sh tree, the tarball goes to DIR)" >&2; exit 2; }
src=$1/tree
dst=$2
table=$here/kernel.txt
[[ -f $table ]] || die "no kernel table $table"
recipe=$here/../image.conf
[[ -f $recipe ]] || die "no recipe $recipe with the ktree line"
want=$(awk '$1 == "ktree" {print $2}' "$recipe")
have=$("$here/build.sh" hash)
[[ $have == "$want" ]] || die "$here hashes to $have, the ktree line of $recipe is ${want:-missing}"
[[ -f $src/Makefile && -f $src/certs/funeos-m500.pem && -f $src/drivers/bluetooth/hci_qca.c ]] ||
    die "no patched kernel tree in $src, run build.sh tree first"
mkdir -p "$dst"
tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --mode=go-w,a+rX --format=gnu \
    --transform 's|^tree|common|' -C "$1" -cf - tree -C "$(dirname "$here")" "$(basename "$here")" |
    gzip -n > "$dst/funeos-m500-kernel.tar.gz"
(cd "$dst" && sha256sum funeos-m500-kernel.tar.gz)
