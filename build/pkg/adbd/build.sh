#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${FUNEOS_ADBD_OUT:-$here/out}
what=${1:-a64}
if (($# == 0)) && [[ -n ${BOARD:-} ]]; then
    . "$repo/player/dev/boards.sh"
    board_facts "$BOARD" || exit 2
    what=$board_arch
fi

at=android-tools_4.2.2+git20130218
at_url=https://launchpad.net/ubuntu/+archive/primary/+files
at_sha=9bfba987e1351b12aa983787b9ae4424ab752e9e646d8e93771538dc1e5d932f
deb=$at-3ubuntu41.debian.tar.gz
deb_sha=73c3078de3e44d8a3cadf7a360863c63155d9d558c2f0933cf38ad901a3f5998
br_url=https://raw.githubusercontent.com/buildroot/buildroot/2026.08/package/android-tools
br_patches=(
    0001-Fix-makefiles-for-out-of-tree-build.patch:0f506bc92b6a714a314425defe7af18cab8427a0fd72c667bf23b63aa2e9966f
    0002-Fix-adbd-for-non-Ubuntu-systems.patch:4599a513522a5e92970b841f55687071f9ac8113cc6b5e57ef9d79fa43df3664
    0003-Adjust-base64-function-handling.patch:3c36f3b785531e9d4992b4176b4359394a2faf2ce572ade97c0554cf41443d5a
    0004-Fix-build-issue-with-musl.patch:4956c72b7044801420ea3a287f9675cbae3c82a09738ab204a1c73b2cc479093
    0005-makefiles-use-pkgconf-to-get-libs-deps.patch:edf88581273cb83930d075576ebd421fbddc4ad91ab97bcd6c0282aeb79fcf08
    0006-Fix-build-on-big-endian-systems.patch:463a71cbf785cdfdc130340cc087270856db2a1ba4aefdc7204283ca7c5311cb
    0007-Include-cdefs.h-wherever-it-is-needed.patch:0d243c192913bcea1f6399f6d328904779c0e013a39faa4321a1c202a23ccf3f
    0008-usb_linux.c-fix-minor-major-build-failure-due-to-gli.patch:d3eae784ac50b50ac20eb75e7f57b5676295fa231f154fb75ace9389381ae1b7
    0009-Fix-makefiles-for-out-of-tree-ext4_utils-build.patch:9269868901dd1189bd1ad29493a4f62094eccad34333e30a16dda573a5db49c4
    0010-adb-added-patch-for-openssl-1.1.0-compatibility.patch:d41aa83c95036b6978dd46e5436a437156487a76e57e06ece3c5fd9acadd51f9
    0011-core-fastboot-fastboot.c-reorder-functions-to-avoid-.patch:441bc2dc05817b029a5684c38c47cae50b2a731b0191c50bed52ebb6184bfcba
    0012-core-libsparse-sparse_read.c-add-missing-output_file.patch:9909a1fb58acae5a595fb568a2e691953233c1401ff3dde15036e05cb7b132e5
    0013-extras-ext4_utils-make_ext4fs_main.c-disable-Android.patch:b33b4e0b173449c51abf772bb9c48c4abb04d1747b8eeae55c15ca92da641076
    0014-core-adbd-adb.c-open-code-capset.patch:5e1cc2b48c54b708fbaa31dc27267bbd8bba0fe5bebad5cfde625a269b7c7bbe
    0015-core-adbd-adb.c-include-correct-header-for-prctl.patch:11083cc5cf83b125d9cbeb2fb737f092921f1f0859374fb559ee3bc05b7d4769
    0016-extras-ext4_utils-make_ext4fs.c-define-__SANE_USERSP.patch:ccc1bc166917ee91604a077d90ab68577682f1d7cefb4958acc461b321420206
    0017-extras-ext4_utils-contents.c-allocate_inode-doesn-t-.patch:52f08f4bf6995997daeec9ff2f33e77b9e27f3b85fe71b51cf84359857035551
)
mc_url=https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt
mc_files=(
    rsa.c:865378dc08eb8ca78d0490016ad1ec75d4d1d9140548303f4b539760d01b2fda
    rsa_e_3.c:8f8ac513313a888ecbcf62a061596453041e19476ab130fb8e78c935db930c27
    rsa_e_f4.c:bdebdf8ca1dd41a13162e9e1f4e20fa598b5c06191860a3deec383b23c5a3efe
    sha.c:439f002fcdf064e85e853e5bfec4fe6668adffe143f442a518e75de75f2b3720
    NOTICE:b220fd3c79e0906eda798b23699305ab05576e849f45810eca74afcb2c7f2311
)
srcs=(adbd/adb.c adbd/backup_service.c adbd/fdevent.c adbd/transport.c adbd/transport_local.c adbd/transport_usb.c
    adbd/adb_auth_client.c adbd/sockets.c adbd/services.c adbd/file_sync_service.c adbd/jdwp_service.c
    adbd/framebuffer_service.c adbd/remount_service.c adbd/usb_linux_client.c adbd/log_service.c adbd/utils.c
    adbd/base64.c adbd/subproc_wait.c libcutils/abort_socket.c libcutils/socket_inaddr_any_server.c
    libcutils/socket_local_client.c libcutils/socket_local_server.c libcutils/socket_loopback_client.c
    libcutils/socket_loopback_server.c libcutils/socket_network_client.c libcutils/list.c libcutils/load_file.c
    libcutils/android_reboot.c libmincrypt/rsa.c libmincrypt/rsa_e_3.c libmincrypt/rsa_e_f4.c libmincrypt/sha.c)
export SOURCE_DATE_EPOCH=1361145600
src=$out/src

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    mkdir -p "$(dirname "$dst")"
    curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url"
    if [[ $url == *'?format=TEXT' ]]; then
        base64 -d < "$dst.part" > "$dst.dec" && mv "$dst.dec" "$dst.part"
    fi
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "adbd/build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

srcstamp() {
    (echo "$at_sha $deb_sha"; printf '%s\n' "${br_patches[@]}" "${mc_files[@]}"; cat "$here"/patches/*.patch) |
        md5sum | cut -c1-32
}

prepare() {
    local d=$cache/adbd e p stamp f
    fetch "$at_url/$at.orig.tar.xz" "$d/$at.orig.tar.xz" "$at_sha"
    fetch "$at_url/$deb" "$d/$deb" "$deb_sha"
    for e in "${br_patches[@]}"; do
        fetch "$br_url/${e%%:*}" "$d/br/${e%%:*}" "${e#*:}"
    done
    for e in "${mc_files[@]}"; do
        fetch "$mc_url/${e%%:*}?format=TEXT" "$d/mincrypt/${e%%:*}" "${e#*:}"
    done
    stamp=$(srcstamp)
    if [[ ! -f $src/.stamp || $(cat "$src/.stamp") != "$stamp" ]]; then
        rm -rf "${out:?}/src" "${out:?}/src.part"
        mkdir -p "$out/src.part"
        tar -C "$out/src.part" --strip-components=1 -xJf "$d/$at.orig.tar.xz"
        tar -C "$out/src.part" -xzf "$d/$deb"
        while read -r p; do
            [[ -n $p && $p != \#* ]] || continue
            patch -d "$out/src.part" -p1 -s --no-backup-if-mismatch < "$out/src.part/debian/patches/$p" ||
                { echo "adbd/build.sh: debian $p does not apply" >&2; exit 1; }
        done < "$out/src.part/debian/patches/series"
        for e in "${br_patches[@]}"; do
            patch -d "$out/src.part" -p1 -s --no-backup-if-mismatch < "$d/br/${e%%:*}" ||
                { echo "adbd/build.sh: buildroot ${e%%:*} does not apply" >&2; exit 1; }
        done
        mkdir -p "$out/src.part/core/libmincrypt"
        for e in "${mc_files[@]}"; do
            cp "$d/mincrypt/${e%%:*}" "$out/src.part/core/libmincrypt/"
        done
        for p in "$here"/patches/*.patch; do
            patch -d "$out/src.part" -p1 -s --no-backup-if-mismatch < "$p" || { echo "adbd/build.sh: $p does not apply" >&2; exit 1; }
        done
        echo "$stamp" > "$out/src.part/.stamp"
        mv "$out/src.part" "$src"
    fi
    mkdir -p "$out/licenses"
    for f in debian/copyright:android-tools.txt core/libmincrypt/NOTICE:mincrypt.txt; do
        cmp -s "$src/${f%%:*}" "$out/licenses/${f#*:}" || cp "$src/${f%%:*}" "$out/licenses/${f#*:}"
    done
}

. "$repo/player/objects.sh"

setup() {
    tc_vars "$1"
    cc=$cache/$tc_name/bin/$tc_host-gcc
    strip=$cache/$tc_name/bin/$tc_host-strip
    fl=("${tc_cpu[@]}" -O2 -ffunction-sections -fdata-sections -ffile-prefix-map="$src"=. -Wall
        -Wno-unused-parameter -DADB_HOST=0 -DHAVE_FORKEXEC=1 -D_XOPEN_SOURCE -D_GNU_SOURCE -DALLOW_ADBD_ROOT=1
        -DHAVE_SYMLINKS -DBOARD_ALWAYS_INSECURE -DHAVE_TERMIO_H -DADBD_NON_ANDROID -I"$src/core/adbd"
        -I"$src/core/include")
    [[ $1 != a64 ]] || fl+=(-DADBD_MS_OS)
    ver= stamp=
    [[ -x $cc ]] || return 0
    ver="$("$cc" --version | sed -n 1p) ${fl[*]} $SOURCE_DATE_EPOCH"
    stamp=$( (echo "$(srcstamp) $ver"; cat "$0" "$repo/build/lib/adbdcheck.sh") | md5sum | cut -c1-32)
}

fresh() {
    setup "$1"
    [[ -n $stamp && -f $out/$1/adbd ]] &&
        [[ $(cat "$out/$1/adbd.stamp" 2> /dev/null) == "$stamp $(md5sum < "$out/$1/adbd" | cut -c1-32)" ]]
}

build() {
    local arch=$1 obj=$out/obj/$1 part=$out/$1/adbd.part f s o objs=()
    tc_vars "$arch"
    fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    tc_unpack
    setup "$arch"
    mkdir -p "$obj" "$out/$arch"
    for s in "${srcs[@]}"; do
        o=$obj/${s//\//_}.o
        objs+=("$o")
        pool object "$o" "$cc" "${fl[@]}" -c "$src/core/$s"
    done
    drain
    "$cc" "${fl[@]}" -static -Wl,--gc-sections -o "$part" "${objs[@]}" -lpthread
    s=$("${strip%strip}nm" "$part" | awk '{print $NF}')
    for f in usb_init subproc_wait; do
        grep -qx "$f" <<<"$s" || { echo "adbd/build.sh: no $f in the nm of $part" >&2; exit 1; }
    done
    s=$(grep -xE 'listen|local_init|socket_(loopback|inaddr_any|local)_server|init_jdwp|jdwp_control_init' <<<"$s" || true)
    [[ -z $s ]] || { echo "adbd/build.sh: $part links a listener: $(echo $s)" >&2; exit 1; }
    "$strip" "$part"
    repro_check "$src" "$cache" "$out" -- "$part"
    "$repo/build/lib/adbdcheck.sh" "$part" "$arch"
    s=$(md5sum < "$part" | cut -c1-32)
    mv "$part" "$out/$arch/adbd"
    echo "$stamp $s" > "$out/$arch/adbd.stamp"
    echo "adbd/build.sh: $out/$arch/adbd $(wc -c < "$out/$arch/adbd") bytes"
}

case $what in
    a64 | mips | a32) archs=("$what") ;;
    all) archs=(a64 mips a32) ;;
    src) archs=() ;;
    *) echo "adbd/build.sh: $what, want a64, mips, a32, all or src" >&2; exit 2 ;;
esac
todo=()
for a in "${archs[@]}"; do
    fresh "$a" || todo+=("$a")
done
if [[ $what == src ]] || ((${#todo[@]})); then
    mkdir -p "$out"
    exec 9> "$out/lock"
    flock 9
    prepare
fi
[[ $what != src ]] || echo "adbd/build.sh: $src stamp $(cat "$src/.stamp")"
for a in "${archs[@]}"; do
    if fresh "$a"; then
        echo "adbd/build.sh: $out/$a/adbd is fresh, $(wc -c < "$out/$a/adbd") bytes"
    else
        build "$a"
    fi
done
