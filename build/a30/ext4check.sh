#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
conf=$repo/build/a30/rootfs/etc/mke2fs.conf
ok=(has_journal ext_attr resize_inode dir_index filetype extent 64bit flex_bg mmp inline_data meta_bg sparse_super
    large_file uninit_bg dir_nlink extra_isize huge_file bigalloc quota)
die() {
    echo "ext4check: $*" >&2
    exit 1
}
e2h=$("$repo/build/pkg/e2fsprogs.sh" host) || die "build/pkg/e2fsprogs.sh host failed"
t=$(mktemp -d)
trap 'rm -rf "${t:?}"' EXIT
truncate -s 64M "$t/ext4.img"
MKE2FS_CONFIG=$conf "$e2h/mke2fs" -q -F -t ext4 -T default -U 52427100-0ea0-4df9-a1a4-525a8bc5faa4 \
    -E nodiscard,lazy_itable_init=0 "$t/ext4.img" > /dev/null || die "mke2fs with $conf failed"
n=0
for w in $("$e2h/dumpe2fs" -h "$t/ext4.img" 2> /dev/null | sed -n 's/^Filesystem features: *//p'); do
    [[ " ${ok[*]} " == *" $w "* ]] || die "$conf gives ext4 feature $w, which the 3.10 ext4 does not mount read write"
    n=$((n + 1))
done
((n > 0)) || die "no ext4 features read from dumpe2fs"
echo "ext4check: $conf: $n ext4 features, each one 3.10 mounts read write, metadata_csum off"
