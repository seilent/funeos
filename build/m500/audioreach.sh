#!/usr/bin/env bash
set -euo pipefail
export FUNEOS_PKG_ARCH=a64
. "$(dirname "$0")/../pkg/pkg.sh"

srcs=(
    "graphservices Audioreach/audioreach-graphservices 0f183f475a0130f9318a5b022cac2489fa2162a2 618b595b0790f07b7da70545aa6b91c90534fa4ed026b9fe6d9c3e5547336456"
    "graphmgr Audioreach/audioreach-graphmgr 220b3880b7fdc88f61ae9ffdad334e4de557720d ff8fe0cb89c9781cb9021b61133af9237c4aec989a37fd243c8f916df7b8b9db"
    "conf Audioreach/audioreach-conf caf6f02155926ce4ce65da887f41710e8ac47477 8b12c5e636e83d26953957ead5e24f61d04d5bfcf526ad50abe99d97be2ac974"
    "kernel Audioreach/audioreach-kernel 08683c726d2bb61e85c1e7b84f48207b64f802c7 a6759855fa087d629098fb0b588234ad91851d4597bb0fd332986976db0e4126"
    "tinyalsa tinyalsa/tinyalsa 0310596b6a50ac413fb8bfaa66385c4f01e8debb 4defd6ecdd11c2f9e2a62bed3d514a5eeec673d279b6ae11ea13f215c6103e6c"
    "expat libexpat/libexpat ae760097b8f845ad9f169d509c249e4d5cccf176 b302353b0fa2df991bf5ae2c362702c3b3eda5db13bbfb3acac1e2136b309883"
    "qrtr linux-msm/qrtr 29e36ae164389580a0f8ea7a7fdb728140ae978d 66f846c447a0a0302e7dd9b5450c38945081100b04697bb9eb39994c45ddae4e"
    "xz tukaani-project/xz 59fe283691c0d18793e3aad43cdf45ea700a3972 5abfa04bf547fe16cf223f7710f2b86cebc4a6ae8f62c50b493dcf1025080f6c"
    "pd-mapper linux-msm/pd-mapper 34ae9570a7ab70850c84ba65bcc6994a73eabc79 1f1ffed1ec9f69589e0ba16f5e1d890f7fa77442892dcbfbed80e495b4339f11"
    "rmtfs linux-msm/rmtfs b30a3eb38f9af283f18dbd3c7755653efc52c094 058da51cac48b247c0e7494c02e4330916accbc92da29757b547a2faf78c4b27"
    "tqftpserv linux-msm/tqftpserv eb4b9a04ff92d2753ededf32cc3b6ed287f6e29b a8739ad1c8c8d159ed8f83fc3b20020d222557343a634e0308fc535f80dcaaf7"
    "fastrpc quic/fastrpc cee3789f0dad7238908acf3c6fded7d17a71ba6a 71f8294aebc9ad0a440293ae64976e9a0610d97235234639d7c0eef2c83acec6"
    "libyaml yaml/libyaml 1ebd83d894d4fc476a23977e85a2164c28aadf6b b4c0a1a531d7adeca6f66bfe595a8ac1117233ad1fe1df43f5b3db01a9749f79"
)
frp=$repo/build/m500/fastrpc-static.patch
rmp=$repo/build/m500/rmtfs.patch
tqp=$repo/build/m500/tqftpserv.patch
export SOURCE_DATE_EPOCH=$repro_epoch

if ! pkg_start audioreach "${srcs[@]}" "$(cat "$frp" "$rmp" "$tqp" | sha256sum)"; then
    echo "$dst"
    exit 0
fi
rm -rf "${src:?}"
mkdir -p "$src"
for s in "${srcs[@]}"; do
    read -r n r c h <<< "$s"
    pkg_fetch "https://github.com/$r/archive/$c.tar.gz" "$cache/$n-$c.tar.gz" "$h"
    mkdir "$src/$n"
    tar -C "$src/$n" --strip-components=1 -xzf "$cache/$n-$c.tar.gz"
done

st=$src/stage
mkdir -p "$st/usr/include/linux" "$st/usr/lib/pkgconfig"
cxx=$bin/$tc_host-g++
inc=-I$st/usr/include
export PKG_CONFIG=pkg-config PKG_CONFIG_LIBDIR=$st/usr/lib/pkgconfig PKG_CONFIG_PATH= PKG_CONFIG_SYSROOT_DIR=$st
export CFLAGS="$cflags $inc" CXXFLAGS="$cflags $inc" CPPFLAGS=$inc LDFLAGS="-static -L$st/usr/lib"
at=(--host="$tc_host" --prefix=/usr --enable-static --disable-shared CC="$cc" CXX="$cxx" AR="$bin/$tc_host-ar"
    RANLIB="$bin/$tc_host-ranlib" STRIP="$bin/$tc_host-strip")

fail() {
    tail -n 30 "$src/$1.log" >&2
    echo "$me: $1 failed, $src/$1.log" >&2
    exit 1
}

autobuild() {
    local d=$1
    shift
    (cd "$src/$d" && autoreconf -fi && ./configure "${at[@]}" "$@") > "$src/$d.log" 2>&1 || fail "$d"
}

sed -e 's/^\(#define IOCTL_MAP_HYP_ASSIGN _IOW(AUDIO_IOCTL_MAGIC, \)99, int)/\1109, int)/' \
    -e 's/^\(#define IOCTL_UNMAP_HYP_ASSIGN _IOW(AUDIO_IOCTL_MAGIC, \)100, int)/\1110, int)/' \
    "$src/kernel/include/uapi/linux/msm_audio.h" > "$st/usr/include/linux/msm_audio.h"
[[ $(grep -cE 'HYP_ASSIGN _IOW\(AUDIO_IOCTL_MAGIC, 1(09|10), int\)' "$st/usr/include/linux/msm_audio.h") == 2 ]] ||
    { echo "$me: msm_audio.h has no hyp assign at nr 109 and 110" >&2; exit 1; }
printf '#include <sys/stat.h>\n#define __unused __attribute__((__unused__))\n' > "$st/usr/include/m500unused.h"

mkdir "$src/tinyalsa/o"
for f in pcm pcm_hw pcm_plugin snd_card_plugin mixer mixer_hw mixer_plugin limits; do
    "$cc" $CFLAGS -I"$src/tinyalsa/include" -c "$src/tinyalsa/src/$f.c" -o "$src/tinyalsa/o/$f.o" >> "$src/tinyalsa.log" 2>&1 ||
        fail tinyalsa
done
"$bin/$tc_host-ar" rcsD "$st/usr/lib/libtinyalsa.a" "$src/tinyalsa/o/"*.o
cp -r "$src/tinyalsa/include/tinyalsa" "$st/usr/include/"
printf 'prefix=/usr\nlibdir=${prefix}/lib\nincludedir=${prefix}/include\nName: tinyalsa\nDescription: tinyalsa\nVersion: 2\nLibs: -L${libdir} -ltinyalsa\nCflags: -I${includedir}\n' \
    > "$st/usr/lib/pkgconfig/tinyalsa.pc"

cat > "$src/cross.cmake" << EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER $cc)
set(CMAKE_CXX_COMPILER $cxx)
set(CMAKE_FIND_ROOT_PATH $st)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
EOF
margs=$(printf "'%s', " $CFLAGS)
cat > "$src/cross.meson" << EOF
[binaries]
c = '$cc'
ar = '$bin/$tc_host-ar'
strip = '$bin/$tc_host-strip'
pkg-config = 'pkg-config'
[built-in options]
c_args = [${margs%, }]
[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'cortex-a53'
endian = 'little'
EOF

{ cmake -S "$src/expat/expat" -B "$src/b-expat" -DCMAKE_TOOLCHAIN_FILE="$src/cross.cmake" -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_BUILD_TYPE=Release -DEXPAT_SHARED_LIBS=OFF -DEXPAT_BUILD_TOOLS=OFF -DEXPAT_BUILD_EXAMPLES=OFF \
    -DEXPAT_BUILD_TESTS=OFF -DEXPAT_BUILD_DOCS=OFF -DCMAKE_INSTALL_LIBDIR=lib &&
    cmake --build "$src/b-expat" -j"$jobs" && DESTDIR=$st cmake --install "$src/b-expat"; } > "$src/expat.log" 2>&1 ||
    fail expat
{ cmake -S "$src/xz" -B "$src/b-xz" -DCMAKE_TOOLCHAIN_FILE="$src/cross.cmake" -DCMAKE_INSTALL_PREFIX=/usr \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF -DXZ_TOOL_LZMADEC=OFF \
    -DXZ_TOOL_LZMAINFO=OFF -DXZ_TOOL_SCRIPTS=OFF -DXZ_DOC=OFF -DXZ_NLS=OFF -DCMAKE_INSTALL_LIBDIR=lib &&
    cmake --build "$src/b-xz" -j"$jobs" && DESTDIR=$st cmake --install "$src/b-xz"; } > "$src/xz.log" 2>&1 || fail xz
{ meson setup "$src/b-qrtr" "$src/qrtr" --cross-file "$src/cross.meson" --prefix /usr --libdir lib \
    --default-library static && ninja -C "$src/b-qrtr" && DESTDIR=$st ninja -C "$src/b-qrtr" install; } \
    > "$src/qrtr.log" 2>&1 || fail qrtr
make -C "$src/pd-mapper" CC="$cc" CFLAGS="$CFLAGS" LDFLAGS="-static -L$st/usr/lib -lqrtr -llzma -Wl,--gc-sections" \
    pd-mapper > "$src/pd-mapper.log" 2>&1 || fail pd-mapper

for p in rmtfs:$rmp tqftpserv:$tqp; do
    patch -d "$src/${p%%:*}" -p1 -s --no-backup-if-mismatch < "${p#*:}" || { echo "$me: ${p#*:} does not apply" >&2; exit 1; }
done
! grep -nE 'O_WRONLY|O_RDWR|(^|[^_p])p?write\(' "$src/rmtfs/storage.c" || { echo "$me: rmtfs/storage.c can write to a partition" >&2; exit 1; }
"$cc" $CFLAGS -o "$src/rmtfs/rmtfs" "$src/rmtfs/"{qmi_rmtfs,rmtfs,rproc,sharedmem,storage,util}.c -static -L"$st/usr/lib" \
    -lqrtr -lpthread -Wl,--gc-sections > "$src/rmtfs.log" 2>&1 || fail rmtfs
"$cc" $CFLAGS -o "$src/tqftpserv/tqftpserv" "$src/tqftpserv/"{tqftpserv,translate}.c -static -L"$st/usr/lib" \
    -lqrtr -Wl,--gc-sections > "$src/tqftpserv.log" 2>&1 || fail tqftpserv

autobuild conf --with-qcom
{ make -C "$src/conf" -j"$jobs" && make -C "$src/conf" install DESTDIR="$st"; } >> "$src/conf.log" 2>&1 || fail conf

find "$src/graphservices" "$src/graphmgr" -name Makefile.am -print0 |
    xargs -0 sed -i -E '/_LDFLAGS/s/(^|[[:space:]])-shared([[:space:]]|$)/\1\2/'
find "$src/graphservices" "$src/graphmgr" -name Makefile.am -print0 |
    xargs -0 sed -i 's#-D__unused=__attribute__\\(\\(__unused__\\)\\)#-include m500unused.h#'
! grep -rqE --include=Makefile.am -e '_LDFLAGS.*(^|[[:space:]])-shared([[:space:]]|$)' -e '-D__unused=' \
    "$src/graphservices" "$src/graphmgr" || { echo "$me: a -shared or -D__unused= is left in a Makefile.am" >&2; exit 1; }
grep -rqF --include=Makefile.am -e '-include m500unused.h' "$src/graphservices" ||
    { echo "$me: no Makefile.am of graphservices takes m500unused.h" >&2; exit 1; }
osh=$src/graphservices/ar_osal/src/linux/qcom/ar_osal_shmem_db.c
sed -i 's/^    bool use_uncached_heap = false;$/    bool use_uncached_heap = true;/' "$osh"
[[ $(grep -cxF '    bool use_uncached_heap = true;' "$osh") == 1 ]] ||
    { echo "$me: ar_osal_shmem_db.c does not take the uncached dma heap" >&2; exit 1; }
autobuild graphservices --with-qcom --with-sanitized-headers="$st/usr/include" --without-cutils \
    --with-ats_transport_tcp_ip=no --with-ats_data_logging=no --with-syslog --with-audio_dma_support \
    CXXFLAGS="$CXXFLAGS -include sys/time.h"
{ make -C "$src/graphservices" -j"$jobs" && make -C "$src/graphservices" install DESTDIR="$st"; } \
    >> "$src/graphservices.log" 2>&1 || fail graphservices
find "$st/usr/lib" -name '*.la' -delete
autobuild graphmgr --with-no_ipc --with-syslog CFLAGS="$CFLAGS -include limits.h"
{ make -C "$src/graphmgr" -j"$jobs" SUBDIRS="snd_parser service" &&
    make -C "$src/graphmgr" install SUBDIRS="snd_parser service" DESTDIR="$st"; } >> "$src/graphmgr.log" 2>&1 ||
    fail graphmgr
find "$st/usr/lib" -name '*.la' -delete

autobuild libyaml
{ make -C "$src/libyaml" -j"$jobs" && make -C "$src/libyaml" install DESTDIR="$st"; } >> "$src/libyaml.log" 2>&1 ||
    fail libyaml
find "$st/usr/lib" -name '*.la' -delete
printf 'Name: libbsd-overlay\nDescription: strlcpy and strlcat from musl\nVersion: 0.12\nLibs:\nCflags: -D_DEFAULT_SOURCE\n' \
    > "$st/usr/lib/pkgconfig/libbsd-overlay.pc"
patch -d "$src/fastrpc" -p1 -s --no-backup-if-mismatch < "$frp" || { echo "$me: $frp does not apply" >&2; exit 1; }
autobuild fastrpc
{ make -C "$src/fastrpc/src" -j"$jobs" libadsprpc.la libadsp_default_listener.la &&
    "$cc" $CFLAGS -I"$src/fastrpc/inc" -DDEFAULT_DOMAIN_ID=0 -DUSE_SYSLOG -DUSE_ADSP -DDSPRPCD_STATIC \
        -o "$src/fastrpc/adsprpcd" "$src/fastrpc/src/dsprpcd.c" "$src/fastrpc/src/.libs/libadsp_default_listener.a" \
        "$src/fastrpc/src/.libs/libadsprpc.a" -static -L"$st/usr/lib" -lyaml -lm -Wl,--gc-sections; } \
    >> "$src/fastrpc.log" 2>&1 || fail fastrpc

rm -rf "${dst:?}.part"
mkdir -p "$dst.part/lib" "$dst.part/bin" "$dst.part/licenses"
libs=(libagm libsndcardparser libar-acdb libar-ats libar-gpr libar-gsl libar-osal libar-spfhdrs libar-util libtinyalsa
    libexpat)
for l in "${libs[@]}"; do
    cp "$st/usr/lib/$l.a" "$dst.part/lib/"
done
nm=$bin/$tc_host-nm
"$nm" -g --defined-only "$dst.part/lib/libtinyalsa.a" | awk 'NF == 3 {print $3, "fd_ar_" $3}' | sort -u > "$src/tinyalsa.syms"
grep -qx 'pcm_open fd_ar_pcm_open' "$src/tinyalsa.syms" && grep -qx 'mixer_open fd_ar_mixer_open' "$src/tinyalsa.syms" ||
    { echo "$me: libtinyalsa.a defines no pcm_open or mixer_open" >&2; exit 1; }
for l in "${libs[@]}"; do
    "$bin/$tc_host-objcopy" --redefine-syms="$src/tinyalsa.syms" "$dst.part/lib/$l.a"
done
left=$("$nm" -A "$dst.part/lib/"*.a | grep -cE ' [TU] (pcm|mixer)_open$' || true)
[[ $left == 0 ]] || { echo "$me: $left tinyalsa names left unrenamed in the libraries" >&2; exit 1; }
[[ $("$nm" -A "$dst.part/lib/libagm.a" | grep -cE ' U fd_ar_' || true) != 0 ]] ||
    { echo "$me: libagm.a calls no renamed tinyalsa name" >&2; exit 1; }
cp -r "$st/usr/include" "$dst.part/include"
cp "$src/pd-mapper/pd-mapper" "$src/rmtfs/rmtfs" "$src/tqftpserv/tqftpserv" "$src/fastrpc/adsprpcd" "$dst.part/bin/"
cp "$src/graphservices/LICENSE" "$dst.part/licenses/audioreach-graphservices.txt"
cp "$src/graphservices/gpr/LICENSE" "$dst.part/licenses/audioreach-graphservices-gpr.txt"
cp "$src/graphservices/spf/LICENSE" "$dst.part/licenses/audioreach-graphservices-spf.txt"
cp "$src/graphmgr/LICENSE" "$dst.part/licenses/audioreach-graphmgr.txt"
cp "$src/graphmgr/NOTICE" "$dst.part/licenses/audioreach-graphmgr-notice.txt"
cp "$src/conf/LICENSE" "$dst.part/licenses/audioreach-conf.txt"
cp "$src/kernel/LICENSE" "$dst.part/licenses/audioreach-kernel.txt"
cp "$src/tinyalsa/NOTICE" "$dst.part/licenses/tinyalsa.txt"
cp "$src/expat/expat/COPYING" "$dst.part/licenses/expat.txt"
cp "$src/qrtr/LICENSE" "$dst.part/licenses/qrtr.txt"
cp "$src/xz/COPYING.0BSD" "$dst.part/licenses/xz-liblzma.txt"
cp "$src/pd-mapper/LICENSE" "$dst.part/licenses/pd-mapper.txt"
cp "$src/rmtfs/LICENSE" "$dst.part/licenses/rmtfs.txt"
cp "$src/tqftpserv/LICENSE" "$dst.part/licenses/tqftpserv.txt"
cp "$src/fastrpc/LICENSE.txt" "$dst.part/licenses/fastrpc.txt"
cp "$src/libyaml/License" "$dst.part/licenses/libyaml.txt"
cd "$dst.part"
"$bin/$tc_host-strip" bin/pd-mapper bin/rmtfs bin/tqftpserv bin/adsprpcd
pkg_elf bin/pd-mapper bin/rmtfs bin/tqftpserv bin/adsprpcd
grep -qF '%s daemon starting' <(strings bin/adsprpcd) || { echo "$me: bin/adsprpcd is not the dsprpcd daemon" >&2; exit 1; }
! grep -qF 'dlclose failed for %s' <(strings bin/adsprpcd) ||
    { echo "$me: bin/adsprpcd still loads its listener, $frp not in it" >&2; exit 1; }
pkg_done bin/pd-mapper bin/rmtfs bin/tqftpserv bin/adsprpcd lib/libagm.a
