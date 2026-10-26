#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
out=${1:?usage: kernel/initramfs-ap80/build.sh OUT}
epoch=${SOURCE_DATE_EPOCH:?}
jobs=${JOBS:-$(nproc)}

tc_name=mips32el--musl--stable-2026.08-1
tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/mips32el/tarballs/${tc_name}.tar.xz
tc_sha=e8517d51ba86699d5efaac62fc50fd9267dbdbc8b2cd3eb5b658db3582286778
bb_ver=1.31.1
bb_url=https://busybox.net/downloads/busybox-$bb_ver.tar.bz2
bb_sha=d0f940a72f648943c1f2211e0e3117387c31d765137d92bd8284a3fb9752a998
mtd_ver=2.2.1
mtd_url=https://infraroot.at/pub/mtd/mtd-utils-$mtd_ver.tar.bz2
mtd_sha=f7ae20b2eb79ee83441468f0b99d897024cd96ff853eea59106fb1952065c803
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
adbd_srcs=(adbd/adb.c adbd/backup_service.c adbd/fdevent.c adbd/transport.c adbd/transport_local.c adbd/transport_usb.c
    adbd/adb_auth_client.c adbd/sockets.c adbd/services.c adbd/file_sync_service.c adbd/jdwp_service.c
    adbd/framebuffer_service.c adbd/remount_service.c adbd/usb_linux_client.c adbd/log_service.c adbd/utils.c
    adbd/base64.c libcutils/abort_socket.c libcutils/socket_inaddr_any_server.c libcutils/socket_local_client.c
    libcutils/socket_local_server.c libcutils/socket_loopback_client.c libcutils/socket_loopback_server.c
    libcutils/socket_network_client.c libcutils/list.c libcutils/load_file.c libcutils/android_reboot.c
    libmincrypt/rsa.c libmincrypt/rsa_e_3.c libmincrypt/rsa_e_f4.c libmincrypt/sha.c)

bb_opts=(STATIC LFS LONG_OPTS FEATURE_DEVPTS ASH SH_IS_ASH BASH_IS_NONE ASH_OPTIMIZE_FOR_SIZE ASH_INTERNAL_GLOB ASH_ECHO
    ASH_PRINTF ASH_TEST ASH_GETOPTS ASH_CMDCMD ASH_JOB_CONTROL ASH_ALIAS FEATURE_SH_MATH FEATURE_SH_MATH_64
    FEATURE_EDITING INIT FEATURE_USE_INITTAB FEATURE_INIT_SCTTY HALT REBOOT POWEROFF FEATURE_CALL_TELINIT MOUNT FEATURE_MOUNT_FLAGS
    FEATURE_MOUNT_FSTAB UMOUNT FEATURE_UMOUNT_ALL MKDIR LN CAT ECHO FEATURE_FANCY_ECHO PRINTF SLEEP
    FEATURE_FANCY_SLEEP USLEEP DEVMEM DD FEATURE_DD_SIGNAL_HANDLING FEATURE_DD_IBS_OBS OD MD5SUM LS FEATURE_LS_FILETYPES
    FEATURE_LS_FOLLOWLINKS FEATURE_LS_RECURSIVE FEATURE_LS_SORTFILES FEATURE_LS_TIMESTAMPS FEATURE_LS_USERNAME PS
    FEATURE_PS_WIDE FEATURE_PS_LONG KILL KILLALL PIDOF PGREP PKILL GREP FEATURE_GREP_CONTEXT EGREP SED AWK
    WATCHDOG DMESG UNAME CHMOD CP MV RM HEAD FEATURE_FANCY_HEAD TAIL FEATURE_FANCY_TAIL TR CUT WC SETSID NOHUP FIND
    FEATURE_FIND_TYPE FEATURE_FIND_NAME FEATURE_FIND_MAXDEPTH DF FREE SYNC TEST TEST1 TEST2 TRUE FALSE SORT UNIQ DATE
    CMP XARGS HEXDUMP ENV WHICH MOUNTPOINT BASENAME DIRNAME READLINK TOUCH SEQ TIMEOUT STAT MKTEMP EXPR TEE UPTIME
    MKNOD LSOF RMDIR SH_IS_ASH)
bb_applets=(sh mount umount devmem dd od md5sum watchdog setsid usleep reboot poweroff halt init awk sed grep cut tr
    head tail wc ps kill pidof dmesg uname cat echo printf sleep ls mkdir ln cp mv rm chmod find sync test seq timeout
    stat df free sort xargs hexdump cmp env date mountpoint readlink touch expr tee uptime mknod rmdir)

die() {
    echo "initramfs-ap80: $*" >&2
    exit 1
}

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    mkdir -p "$(dirname "$dst")"
    curl -sSfL --retry 4 --retry-all-errors -o "$dst.part" "$url" || curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url"
    if [[ $url == *'?format=TEXT' ]]; then
        base64 -d < "$dst.part" > "$dst.dec" && mv "$dst.dec" "$dst.part"
    fi
    echo "$sha  $dst.part" | sha256sum -c --status || die "sha256 mismatch for $url"
    mv "$dst.part" "$dst"
}

stamp_of() {
    (echo "$epoch"; "$cc" --version | head -n 1; echo "${cflags[*]}"; cat "$0" "$@") | sha256sum | cut -c1-16
}

fresh() {
    [[ -f $1/.stamp && $(cat "$1/.stamp") == "$2" ]]
}

fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
if [[ ! -d $cache/$tc_name ]]; then
    rm -rf "$cache/$tc_name.part"
    mkdir "$cache/$tc_name.part"
    tar -C "$cache/$tc_name.part" -xJf "$cache/$tc_name.tar.xz"
    mv "$cache/$tc_name.part/$tc_name" "$cache/$tc_name"
    rmdir "$cache/$tc_name.part"
fi
cc=$cache/$tc_name/bin/mipsel-linux-gcc
strip=$cache/$tc_name/bin/mipsel-linux-strip
cflags=(-march=mips32r2 -O2 -ffunction-sections -fdata-sections)
mkdir -p "$out"
export SOURCE_DATE_EPOCH=$epoch

busybox() {
    local d=$out/busybox s
    s=$(stamp_of)
    fresh "$d" "$s" && return
    fetch "$bb_url" "$cache/busybox-$bb_ver.tar.bz2" "$bb_sha"
    rm -rf "${d:?}"
    mkdir -p "$d/src"
    tar -C "$d/src" --strip-components=1 -xjf "$cache/busybox-$bb_ver.tar.bz2"
    (
        cd "$d/src"
        for f in coreutils/date.c util-linux/rdate.c; do
            grep -q 'stime(&' "$f" || die "no stime call in $f"
            sed -i 's/stime(&\([a-z_.]*\))/clock_settime(CLOCK_REALTIME, \&(struct timespec){\1})/' "$f"
        done
        export KCONFIG_NOTIMESTAMP=1
        make allnoconfig > build.log 2>&1
        for o in "${bb_opts[@]}" CROSS_COMPILER_PREFIX EXTRA_CFLAGS; do
            sed -i -E "/^(# )?CONFIG_$o[= ]/d" .config
        done
        {
            for o in "${bb_opts[@]}"; do
                echo "CONFIG_$o=y"
            done
            echo "CONFIG_CROSS_COMPILER_PREFIX=\"${cc%gcc}\""
            echo "CONFIG_EXTRA_CFLAGS=\"-std=gnu99 ${cflags[*]} -ffile-prefix-map=$d/src=.\""
        } >> .config
        { yes '' || true; } | make oldconfig >> build.log 2>&1
        make -j"$jobs" CRYPT_AVAILABLE=n busybox >> build.log 2>&1 || { tail -n 40 build.log >&2; die "busybox build failed, $d/src/build.log"; }
        make busybox.links >> build.log 2>&1
    )
    "$strip" -o "$d/busybox" "$d/src/busybox"
    cp "$d/src/busybox.links" "$d/src/LICENSE" "$d/"
    for a in "${bb_applets[@]}"; do
        grep -qx "/[a-z/]*/$a" "$d/busybox.links" || die "busybox has no $a applet"
    done
    echo "$s" > "$d/.stamp"
}

nanddump() {
    local d=$out/mtd-utils s m
    s=$(stamp_of)
    fresh "$d" "$s" && return
    fetch "$mtd_url" "$cache/mtd-utils-$mtd_ver.tar.bz2" "$mtd_sha"
    rm -rf "${d:?}"
    mkdir -p "$d/src"
    tar -C "$d/src" --strip-components=1 -xjf "$cache/mtd-utils-$mtd_ver.tar.bz2"
    m=$d/src
    : > "$m/include/config.h"
    "$cc" "${cflags[@]}" -ffile-prefix-map="$m"=. -D_GNU_SOURCE -DVERSION="\"$mtd_ver\"" -I"$m/include" -static -Wl,--gc-sections \
        -o "$d/nanddump" "$m/nand-utils/nanddump.c" "$m/lib/libmtd.c" "$m/lib/libmtd_legacy.c" "$m/lib/common.c"
    "$strip" "$d/nanddump"
    cp "$m/COPYING" "$d/COPYING"
    echo "$s" > "$d/.stamp"
}

adbd() {
    local d=$out/adbd c=$cache/adbd s e p o objs=()
    s=$(stamp_of "$here/adbd-usb-only.patch")
    fresh "$d" "$s" && return
    fetch "$at_url/$at.orig.tar.xz" "$c/$at.orig.tar.xz" "$at_sha"
    fetch "$at_url/$deb" "$c/$deb" "$deb_sha"
    for e in "${br_patches[@]}"; do
        fetch "$br_url/${e%%:*}" "$c/br/${e%%:*}" "${e#*:}"
    done
    for e in "${mc_files[@]}"; do
        fetch "$mc_url/${e%%:*}?format=TEXT" "$c/mincrypt/${e%%:*}" "${e#*:}"
    done
    rm -rf "${d:?}"
    mkdir -p "$d/src" "$d/obj"
    tar -C "$d/src" --strip-components=1 -xJf "$c/$at.orig.tar.xz"
    tar -C "$d/src" -xzf "$c/$deb"
    while read -r p; do
        [[ -n $p && $p != \#* ]] || continue
        patch -d "$d/src" -p1 -s --no-backup-if-mismatch < "$d/src/debian/patches/$p" || die "debian $p does not apply"
    done < "$d/src/debian/patches/series"
    for e in "${br_patches[@]}"; do
        patch -d "$d/src" -p1 -s --no-backup-if-mismatch < "$c/br/${e%%:*}" || die "buildroot ${e%%:*} does not apply"
    done
    mkdir -p "$d/src/core/libmincrypt"
    for e in "${mc_files[@]}"; do
        cp "$c/mincrypt/${e%%:*}" "$d/src/core/libmincrypt/"
    done
    patch -d "$d/src" -p1 -s --no-backup-if-mismatch < "$here/adbd-usb-only.patch" || die "adbd-usb-only.patch does not apply"
    local fl=("${cflags[@]}" -ffile-prefix-map="$d/src"=. -Wall -Wno-unused-parameter -DADB_HOST=0 -DHAVE_FORKEXEC=1
        -D_XOPEN_SOURCE -D_GNU_SOURCE -DALLOW_ADBD_ROOT=1 -DHAVE_SYMLINKS -DBOARD_ALWAYS_INSECURE -DHAVE_TERMIO_H
        -DADBD_NON_ANDROID -I"$d/src/core/adbd" -I"$d/src/core/include")
    for e in "${adbd_srcs[@]}"; do
        o=$d/obj/${e//\//_}.o
        objs+=("$o")
        "$cc" "${fl[@]}" -c "$d/src/core/$e" -o "$o" &
        (( $(jobs -rp | wc -l) < jobs )) || wait -n
    done
    wait
    "$cc" "${fl[@]}" -static -Wl,--gc-sections -o "$d/adbd" "${objs[@]}" -lpthread
    e=$(strings -n 6 "$d/adbd")
    grep -qxF /dev/usb-ffs/adb/ep0 <<< "$e" || die "adbd has no /dev/usb-ffs/adb/ep0"
    for p in "ADB server didn't ACK" "tcp:%d" "jdwp-control"; do
        ! grep -qF "$p" <<< "$e" || die "adbd holds '$p'"
    done
    "$strip" "$d/adbd"
    cp "$d/src/debian/copyright" "$d/android-tools.txt"
    cp "$d/src/core/libmincrypt/NOTICE" "$d/mincrypt.txt"
    echo "$s" > "$d/.stamp"
}

busybox
nanddump
adbd

l=$out/initramfs.txt
{
    for x in /bin /dev /etc /mnt /proc /sys /tmp /usr /usr/bin /usr/sbin /sbin /root; do
        echo "dir $x 755 0 0"
    done
    echo "nod /dev/console 600 0 0 c 5 1"
    echo "nod /dev/null 666 0 0 c 1 3"
    echo "file /bin/busybox $out/busybox/busybox 755 0 0"
    echo "file /usr/sbin/nanddump $out/mtd-utils/nanddump 755 0 0"
    echo "file /usr/bin/adbd $out/adbd/adbd 755 0 0"
    echo "file /etc/rcS $here/rcS 755 0 0"
    echo "file /etc/inittab $here/inittab 644 0 0"
    echo "slink /init /bin/busybox 777 0 0"
    sed -n 's|^/\(.*\)/\([^/]*\)$|\1 \2|p' "$out/busybox/busybox.links" | while read -r dir name; do
        [[ /$dir/$name == /usr/sbin/nanddump ]] && continue
        echo "slink /$dir/$name /bin/busybox 777 0 0"
    done
} | sort -u -k2,2 > "$l"
python3 "$here/cpio.py" "$l" "$out/initramfs.cpio" "$epoch"
echo "initramfs-ap80: $out/initramfs.cpio $(wc -c < "$out/initramfs.cpio") bytes, busybox $(wc -c < "$out/busybox/busybox"), nanddump $(wc -c < "$out/mtd-utils/nanddump"), adbd $(wc -c < "$out/adbd/adbd")"
