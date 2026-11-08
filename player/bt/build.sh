#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

here=$(cd "$(dirname "$0")" && pwd)
cache=${FUNEOS_CACHE:-$HOME/.cache/funeos}
case ${BOARD:-} in
    a105) bt_arch=a64 cpu_family=aarch64 cpu=cortex-a53 call=R_AARCH64_CALL26 out=$here/out-a64 ;;
    pb) bt_arch=a64g cpu_family=aarch64 cpu=cortex-a53 call=R_AARCH64_CALL26 out=$here/out-pb ;;
    *) bt_arch=mips cpu_family=mips cpu=mips32r2 call=R_MIPS_CALL16 out=$here/out ;;
esac
out=${FUNEOS_BT_OUT:-$out}
what=${1:-all}
export SOURCE_DATE_EPOCH=1703156807
root=/mnt/funeos-bt
. "$here/../objects.sh"
tc_vars "$bt_arch"

sources=(
    "bluez-5.87.tar.xz https://www.kernel.org/pub/linux/bluetooth/bluez-5.87.tar.xz 26bdcf2cebd7310c6f598850606b037ef0c515fe6608ebc54d22c50c4c32b35f"
    "bluez-alsa-5.0.0.tar.gz https://github.com/arkq/bluez-alsa/archive/refs/tags/v5.0.0.tar.gz e1249cbebd24925c977814f62adab71f2ebd771e28e6a4ac58bb1ac97ce3beb5"
    "glib-2.88.4.tar.xz https://download.gnome.org/sources/glib/2.88/glib-2.88.4.tar.xz 25fd169f3b2f91fe2391ad297883ce0fcf30c69fc789ffd1c9672d1332b1c5a8"
    "pcre2-10.49.tar.bz2 https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.49/pcre2-10.49.tar.bz2 53c156e1ba416a20da8e65395daa132da0d80e76910424caca3fcdae7831d384"
    "libffi-3.8.0.tar.gz https://github.com/libffi/libffi/releases/download/v3.8.0/libffi-3.8.0.tar.gz 7da3e2d9a171eb0a038f592ecad3ff2bb2550f3496d87b3b29ad0cf4430c0db4"
    "dbus-1.16.2.tar.xz https://dbus.freedesktop.org/releases/dbus/dbus-1.16.2.tar.xz 0ba2a1a4b16afe7bceb2c07e9ce99a8c2c3508e5dec290dbb643384bd6beb7e2"
    "expat-2.9.0.tar.xz https://github.com/libexpat/libexpat/releases/download/R_2_9_0/expat-2.9.0.tar.xz 1e6371862cc31999b368c3b89b49994f0677e1bab5f1b2b85ae3741f5d803051"
    "sbc-2.2.tar.xz https://www.kernel.org/pub/linux/bluetooth/sbc-2.2.tar.xz a1ada76ef35e5af9c2fbd063754dc9e37a8d989417c6eb1ecebb089b1383ae9e"
    "alsa-lib-1.2.16.1.tar.bz2 https://www.alsa-project.org/files/pub/lib/alsa-lib-1.2.16.1.tar.bz2 f740db7f488255944ffd4428416ee3390a96742856916433df468c281436480e"
    "libopenaptx-0.2.1.tar.gz https://github.com/pali/libopenaptx/archive/refs/tags/0.2.1.tar.gz a19b3b642def6f86441b73dd4efda6e6f13d49e7e2d6e5e91cc7eb464ebb505a"
    "src/fdk-aac-2.0.3.tar.gz https://github.com/mstorsjo/fdk-aac/archive/refs/tags/v2.0.3.tar.gz e25671cd96b10bad896aa42ab91a695a9e573395262baed4e4a2ff178d6a3a78"
    "zlib-1.3.1.tar.gz https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz 9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23"
    "ncurses-6.6.tar.gz https://ftp.gnu.org/gnu/ncurses/ncurses-6.6.tar.gz 355b4cbbed880b0381a04c46617b7656e362585d52e9cf84a67e2009b749ff11"
    "readline-8.3.tar.gz https://ftp.gnu.org/gnu/readline/readline-8.3.tar.gz fe5383204467828cd495ee8d1d3c037a7eba1389c22bc6a041f627976f9061cc"
)
ldac_url=https://github.com/EHfive/ldacBT
ldac_rev=6579bd585a618f2e1612b3c1650d2b7fcfb1d43f
libldac_rev=82b6a1abee84787b8fa167efe20290073f60db2d
vela_url=https://github.com/open-vela/external_libldac
vela_rev=6e0474c954103ff7aefb7908b97e65522c9208fa
V=$cache/external_libldac-${vela_rev:0:8}

T=$cache/$tc_name
P=$out/sysroot
S=$out/src
B=$out/build
H=$tc_host
J=$(nproc 2>/dev/null || echo 4)
small=-Os
fast=-O2
arch="${tc_cpu[*]} -ffunction-sections -fdata-sections -ffile-prefix-map=$root=. -ffile-prefix-map=$cache=cache -ffile-prefix-map=$here=bt"
fdk_type=${FDK_BUILD_TYPE:-MinSizeRel}

fetch() {
    local url=$1 dst=$2 sha=$3
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        return
    fi
    mkdir -p "$(dirname "$dst")"
    curl -sSfL --retry 4 --retry-all-errors -o "$dst.part" "$url" || curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url"
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "bt/build.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
}

deps() {
    local e name url sha
    for e in "${sources[@]}"; do
        read -r name url sha <<< "$e"
        fetch "$url" "$cache/$name" "$sha"
    done
    fetch "$tc_url" "$cache/$tc_name.tar.xz" "$tc_sha"
    tc_unpack
    local l=$cache/ldacBT-2.0.2.6
    if [[ ! -d $l ]]; then
        rm -rf "$l.part"
        git clone -q "$ldac_url" "$l.part"
        git -C "$l.part" checkout -q "$ldac_rev"
        git -C "$l.part" submodule -q update --init
        mv "$l.part" "$l"
    fi
    [[ $(git -C "$l" rev-parse HEAD) == "$ldac_rev" ]] || { echo "bt/build.sh: ldacBT is not at $ldac_rev" >&2; exit 1; }
    [[ $(git -C "$l/libldac" rev-parse HEAD) == "$libldac_rev" ]] ||
        { echo "bt/build.sh: libldac is not at $libldac_rev" >&2; exit 1; }
    if [[ ! -d $V ]]; then
        rm -rf "$V.part"
        git clone -q "$vela_url" "$V.part"
        git -C "$V.part" checkout -q "$vela_rev"
        mv "$V.part" "$V"
    fi
    [[ $(git -C "$V" rev-parse HEAD) == "$vela_rev" ]] ||
        { echo "bt/build.sh: external_libldac is not at $vela_rev" >&2; exit 1; }
}

unpack() {
    local f=$1 d=$2
    [[ -d $S/$d ]] && return
    rm -rf "$S/$d.part"
    mkdir -p "$S/$d.part"
    tar -C "$S/$d.part" --strip-components=1 -xf "$cache/$f"
    mv "$S/$d.part" "$S/$d"
}

env_for() {
    local opt="$1 $arch"
    export CC=$H-gcc CXX=$H-g++ AR=$H-ar RANLIB=$H-ranlib STRIP=$H-strip NM=$H-nm
    export CFLAGS="$opt -I$P/usr/include" CXXFLAGS="$opt -I$P/usr/include" CPPFLAGS="-I$P/usr/include"
    export LDFLAGS="-L$P/usr/lib -Wl,--gc-sections"
    cat > "$B/cross-$1.ini" <<EOF
[binaries]
c = '$T/bin/$H-gcc'
cpp = '$T/bin/$H-g++'
ar = '$T/bin/$H-ar'
strip = '$T/bin/$H-strip'
pkg-config = 'pkg-config'
[built-in options]
c_args = ['$1', $(printf "'%s', " "${tc_cpu[@]}")'-ffunction-sections', '-fdata-sections', '-ffile-prefix-map=$root=.', '-ffile-prefix-map=$cache=cache', '-I$P/usr/include']
c_link_args = ['-L$P/usr/lib', '-Wl,--gc-sections', '-static']
default_library = 'static'
prefer_static = true
[properties]
pkg_config_libdir = '$P/usr/lib/pkgconfig:$P/usr/share/pkgconfig'
sys_root = '$P'
[host_machine]
system = 'linux'
cpu_family = '$cpu_family'
cpu = '$cpu'
endian = 'little'
EOF
    cross=$B/cross-$1.ini
}

ac=(--host=$H --prefix=/usr --enable-static --disable-shared)

st_zlib() {
    env_for $fast
    unpack zlib-1.3.1.tar.gz zlib-1.3.1
    rm -rf "$B/zlib"
    cp -a "$S/zlib-1.3.1" "$B/zlib"
    cd "$B/zlib"
    CHOST=$H ./configure --static --prefix=/usr
    make -j"$J"
    make install DESTDIR="$P"
}

st_pcre2() {
    env_for $fast
    unpack pcre2-10.49.tar.bz2 pcre2-10.49
    rm -rf "$B/pcre2" && mkdir -p "$B/pcre2" && cd "$B/pcre2"
    "$S/pcre2-10.49/configure" "${ac[@]}" --disable-pcre2grep-libz --disable-pcre2grep-libbz2 \
        --disable-pcre2test-libreadline
    make -j"$J"
    make install DESTDIR="$P"
}

st_libffi() {
    env_for $fast
    unpack libffi-3.8.0.tar.gz libffi-3.8.0
    rm -rf "$B/libffi" && mkdir -p "$B/libffi" && cd "$B/libffi"
    "$S/libffi-3.8.0/configure" "${ac[@]}" --disable-docs --disable-multi-os-directory
    make -j"$J"
    make install DESTDIR="$P"
}

st_glib() {
    env_for $small
    unpack glib-2.88.4.tar.xz glib-2.88.4
    rm -rf "$B/glib"
    meson setup "$B/glib" "$S/glib-2.88.4" --cross-file "$cross" --prefix=/usr --libdir=lib --sysconfdir=/etc \
        --localstatedir=/var --buildtype=plain \
        -Dselinux=disabled -Dxattr=false -Dlibmount=disabled -Dman-pages=disabled -Ddtrace=disabled \
        -Dsystemtap=disabled -Dsysprof=disabled -Ddocumentation=false -Dtests=false -Dinstalled_tests=false \
        -Dnls=disabled -Dlibelf=disabled -Dintrospection=disabled -Dglib_debug=disabled -Dglib_assert=false \
        -Dglib_checks=false --wrap-mode=nofallback
    ninja -C "$B/glib"
    DESTDIR=$P ninja -C "$B/glib" install
}

st_expat() {
    env_for $fast
    unpack expat-2.9.0.tar.xz expat-2.9.0
    rm -rf "$B/expat" && mkdir -p "$B/expat" && cd "$B/expat"
    "$S/expat-2.9.0/configure" "${ac[@]}" --without-docbook --without-examples --without-tests
    make -j"$J"
    make install DESTDIR="$P"
}

dbus_opts=(-Dmodular_tests=disabled -Dinstalled_tests=false -Dsystemd=disabled -Dselinux=disabled
    -Dapparmor=disabled -Dlibaudit=disabled -Dx11_autolaunch=disabled -Ddoxygen_docs=disabled -Dxml_docs=disabled
    -Dducktype_docs=disabled -Dqt_help=disabled -Dinotify=disabled -Depoll=enabled -Dasserts=false -Dchecks=false
    -Dverbose_mode=false -Dsystem_socket=/var/run/dbus/system_bus_socket -Druntime_dir=/var/run -Ddbus_user=dbus)

st_dbus() {
    env_for $small
    unpack dbus-1.16.2.tar.xz dbus-1.16.2
    rm -rf "$B/dbus"
    meson setup "$B/dbus" "$S/dbus-1.16.2" --cross-file "$cross" --prefix=/usr --libdir=lib --buildtype=plain \
        --localstatedir=/var --sysconfdir=/etc -Dmessage_bus=true -Dtools=true "${dbus_opts[@]}"
    ninja -C "$B/dbus"
    rm -rf "$out/stage/dbus"
    DESTDIR=$out/stage/dbus ninja -C "$B/dbus" install
    mkdir -p "$P/usr"
    cp -a "$out/stage/dbus/usr/." "$P/usr/"
}

st_ncurses() {
    env_for $fast
    unpack ncurses-6.6.tar.gz ncurses-6.6
    rm -rf "$B/ncurses" && mkdir -p "$B/ncurses" && cd "$B/ncurses"
    "$S/ncurses-6.6/configure" --host=$H --prefix=/usr --without-shared --without-cxx --without-cxx-binding \
        --without-ada --without-progs --without-tests --without-manpages --disable-db-install \
        --with-fallbacks=linux,vt100,xterm --without-debug --enable-pc-files \
        --with-pkg-config-libdir=/usr/lib/pkgconfig --disable-stripping
    make -j"$J"
    make install DESTDIR="$P"
}

st_readline() {
    env_for $fast
    unpack readline-8.3.tar.gz readline-8.3
    rm -rf "$B/readline" && mkdir -p "$B/readline" && cd "$B/readline"
    bash_cv_wcwidth_broken=no "$S/readline-8.3/configure" "${ac[@]}" --with-curses
    make -j"$J"
    make install-static install-headers DESTDIR="$P"
    mkdir -p "$P/usr/lib/pkgconfig"
    cat > "$P/usr/lib/pkgconfig/readline.pc" <<EOF
prefix=/usr
libdir=\${prefix}/lib
includedir=\${prefix}/include
Name: readline
Description: readline
Version: 8.3
Libs: -L\${libdir} -lreadline -lncursesw
Cflags: -I\${includedir}
EOF
}

st_sbc() {
    env_for $fast
    unpack sbc-2.2.tar.xz sbc-2.2
    rm -rf "$B/sbc" && mkdir -p "$B/sbc" && cd "$B/sbc"
    "$S/sbc-2.2/configure" "${ac[@]}" --disable-tools --disable-tester
    make -j"$J"
    make install DESTDIR="$P"
}

fdk_build() {
    local type=$1 dir=$2 dest=$3
    unpack src/fdk-aac-2.0.3.tar.gz fdk-aac-2.0.3
    rm -rf "$dir" && mkdir -p "$dir" && cd "$dir"
    cmake "$S/fdk-aac-2.0.3" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=$cpu_family -DCMAKE_C_COMPILER="$CC" \
        -DCMAKE_CXX_COMPILER="$CXX" -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib \
        -DBUILD_SHARED_LIBS=OFF -DBUILD_PROGRAMS=OFF -DCMAKE_BUILD_TYPE="$type" -DCMAKE_C_FLAGS="$arch" \
        -DCMAKE_CXX_FLAGS="$arch"
    make -j"$J"
    make install DESTDIR="$dest"
}

st_fdk() {
    env_for $fast
    local t
    for t in Release MinSizeRel; do
        rm -rf "$out/fdk-$t"
        fdk_build "$t" "$B/fdk-$t" "$out/fdk-$t"
    done
    mkdir -p "$P/usr"
    cp -a "$out/fdk-$fdk_type/usr/." "$P/usr/"
}

st_aptx() {
    env_for $fast
    unpack libopenaptx-0.2.1.tar.gz libopenaptx-0.2.1
    rm -rf "$B/aptx"
    cp -a "$S/libopenaptx-0.2.1" "$B/aptx"
    cd "$B/aptx"
    make CC="$CC" AR="$AR" CFLAGS="$CFLAGS" ANAME=libopenaptx.a libopenaptx.a
    install -D -m 644 libopenaptx.a "$P/usr/lib/libopenaptx.a"
    install -D -m 644 openaptx.h "$P/usr/include/openaptx.h"
    cat > "$P/usr/lib/pkgconfig/libopenaptx.pc" <<EOF
prefix=/usr
libdir=\${prefix}/lib
includedir=\${prefix}/include
Name: libopenaptx
Description: aptX
Version: 0.2.1
Libs: -L\${libdir} -lopenaptx
Cflags: -I\${includedir}
EOF
}

st_ldac() {
    env_for $fast
    rm -rf "$S/ldacBT"
    cp -a "$cache/ldacBT-2.0.2.6" "$S/ldacBT"
    sed -i "s/ SHARED$/ STATIC/" "$S/ldacBT/CMakeLists.txt"
    rm -rf "$B/ldac" && mkdir -p "$B/ldac" && cd "$B/ldac"
    cmake "$S/ldacBT" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=$cpu_family -DCMAKE_C_COMPILER="$CC" \
        -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib -DLDAC_SOFT_FLOAT=ON \
        -DBUILD_SHARED_LIBS=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="$fast $arch"
    make -j"$J"
    make install DESTDIR="$P"
}

dec_lib() {
    local cc=$1 tc=$2 dir=$3 f
    shift 3
    rm -rf "$dir" && mkdir -p "$dir"
    for f in ldaclib ldacBT; do
        (cd "$V/src" && "$cc" "$@" -D_DECODE_ONLY -D_32BIT_FIXED_POINT -I"$V/inc" -I"$V/src" -c -o "$dir/$f.o" "$f.c") ||
            exit 1
    done
    rm -f "$dir/raw.a"
    "${tc}ar" rcs "$dir/raw.a" "$dir/ldaclib.o" "$dir/ldacBT.o"
    "${tc}nm" -g --defined-only "$dir/raw.a" | awk 'NF == 3 {print $3, "ldacdec_" $3}' | sort -u > "$dir/syms"
    "${tc}objcopy" --redefine-syms="$dir/syms" "$dir/raw.a" "$dir/libldacBT_dec.a"
    ! "${tc}nm" -g --defined-only "$dir/libldacBT_dec.a" | awk 'NF == 3 {print $3}' | grep -v '^ldacdec_' ||
        { echo "bt/build.sh: decoder globals left without the ldacdec_ prefix" >&2; exit 1; }
    echo "bt/build.sh: $(wc -l < "$dir/syms") decoder globals renamed in $dir"
}

enc_lib() {
    local cc=$1 dir=$2 f l=$cache/ldacBT-2.0.2.6/libldac
    shift 2
    mkdir -p "$dir"
    for f in ldaclib ldacBT; do
        (cd "$l/src" && "$cc" "$@" -D_32BIT_FIXED_POINT -I"$l/inc" -c -o "$dir/enc-$f.o" "$f.c") || exit 1
    done
    rm -f "$dir/libldacBT_enc.a"
    ar rcs "$dir/libldacBT_enc.a" "$dir/enc-ldaclib.o" "$dir/enc-ldacBT.o"
}

st_ldacdec() {
    env_for $fast
    dec_lib "$CC" "$H-" "$B/ldacdec" $fast $arch
    install -D -m 644 "$B/ldacdec/libldacBT_dec.a" "$P/usr/lib/libldacBT_dec.a"
    install -D -m 644 "$here/ldacdec.h" "$P/usr/include/ldac/ldacdec.h"
    cat > "$P/usr/lib/pkgconfig/ldacBT-dec.pc" <<EOF
prefix=/usr
libdir=\${prefix}/lib
includedir=\${prefix}/include/ldac
Name: ldacBT-dec
Description: LDAC decoder
Version: 2.0.72
Libs: -L\${libdir} -lldacBT_dec
Cflags: -I\${includedir}
EOF
}

st_alsa() {
    env_for $fast
    unpack alsa-lib-1.2.16.1.tar.bz2 alsa-lib-1.2.16.1
    rm -rf "$B/alsa" && mkdir -p "$B/alsa" && cd "$B/alsa"
    "$S/alsa-lib-1.2.16.1/configure" "${ac[@]}" --disable-python --disable-topology --disable-ucm --disable-alisp \
        --disable-old-symbols --without-debug --with-versioned=no
    make -j"$J"
    make install DESTDIR="$P"
}

st_bluez() {
    env_for $small
    unpack bluez-5.87.tar.xz bluez-5.87
    rm -rf "$B/bluez-src" "$B/bluez" "$out/stage/bluez"
    cp -a "$S/bluez-5.87" "$B/bluez-src"
    patch -d "$B/bluez-src" -p1 -s --no-backup-if-mismatch --fuzz=0 <<'X' || { echo "bt/build.sh: bluez imtu patch does not apply" >&2; exit 1; }
--- a/profiles/audio/a2dp.c
+++ b/profiles/audio/a2dp.c
@@ -2774,8 +2774,7 @@
 				BT_IO_OPT_MODE, mode,
 				BT_IO_OPT_SEC_LEVEL, BT_IO_SEC_MEDIUM,
 				BT_IO_OPT_CENTRAL, true,
-				/* Set Input MTU to 0 for auto-tune attempt */
-				BT_IO_OPT_IMTU, 0,
+				BT_IO_OPT_IMTU, 1021,
 				BT_IO_OPT_INVALID);
 	if (server->io)
 		return true;
--- a/profiles/audio/avdtp.c
+++ b/profiles/audio/avdtp.c
@@ -2520,28 +2520,16 @@
 	const bdaddr_t *src;
 	src = btd_adapter_get_address(device_get_adapter(session->device));
 
-	if (session->phy)
-		io = bt_io_connect(avdtp_connect_cb, session,
-					NULL, &err,
-					BT_IO_OPT_SOURCE_BDADDR, src,
-					BT_IO_OPT_DEST_BDADDR,
-					device_get_address(session->device),
-					BT_IO_OPT_PSM, AVDTP_PSM,
-					BT_IO_OPT_MODE, mode,
-					BT_IO_OPT_SEC_LEVEL, BT_IO_SEC_MEDIUM,
-					/* Set Input MTU to 0 to auto-tune */
-					BT_IO_OPT_IMTU, 0,
-					BT_IO_OPT_INVALID);
-	else
-		io = bt_io_connect(avdtp_connect_cb, session,
-					NULL, &err,
-					BT_IO_OPT_SOURCE_BDADDR, src,
-					BT_IO_OPT_DEST_BDADDR,
-					device_get_address(session->device),
-					BT_IO_OPT_PSM, AVDTP_PSM,
-					BT_IO_OPT_MODE, mode,
-					BT_IO_OPT_SEC_LEVEL, BT_IO_SEC_MEDIUM,
-					BT_IO_OPT_INVALID);
+	io = bt_io_connect(avdtp_connect_cb, session,
+				NULL, &err,
+				BT_IO_OPT_SOURCE_BDADDR, src,
+				BT_IO_OPT_DEST_BDADDR,
+				device_get_address(session->device),
+				BT_IO_OPT_PSM, AVDTP_PSM,
+				BT_IO_OPT_MODE, mode,
+				BT_IO_OPT_SEC_LEVEL, BT_IO_SEC_MEDIUM,
+				BT_IO_OPT_IMTU, 1021,
+				BT_IO_OPT_INVALID);
 	if (!io) {
 		error("%s", err->message);
 		g_error_free(err);
X
    echo "bt/build.sh: bluez avdtp imtu 1021"
    mkdir -p "$B/bluez" && cd "$B/bluez"
    "$B/bluez-src/configure" --host=$H --prefix=/usr --sysconfdir=/etc/funeos-bt --localstatedir=/data/funeos/bt \
        --enable-static --disable-shared --enable-library --enable-client --enable-monitor --enable-tools --enable-admin \
        --disable-udev --disable-cups --disable-obex --disable-mesh --disable-systemd --disable-manpages \
        --disable-hog --disable-hid --disable-network --disable-midi --disable-bap --disable-bass --disable-mcp \
        --disable-vcp --disable-micp --disable-ccp --disable-csip --disable-asha --disable-hfp --disable-tmap \
        --disable-gmap --disable-nfc --disable-sixaxis --disable-deprecated --disable-external-ell \
        --disable-btpclient --disable-lsan --disable-ubsan --with-dbusconfdir=/etc/funeos-bt \
        --with-dbussystembusdir=/usr/share/dbus-1/system-services LIBS=-lncursesw
    make -j"$J" LDFLAGS="$LDFLAGS -all-static"
    mkdir -p "$out/map"
    rm -f src/bluetoothd
    make src/bluetoothd LDFLAGS="$LDFLAGS -all-static -Wl,-Map,$out/map/bluetoothd.map"
    make install DESTDIR="$out/stage/bluez"
    rm -rf "$P/usr/include/bluetooth"
    cp -r "$out/stage/bluez/usr/include/bluetooth" "$P/usr/include/"
    cp "$out/stage/bluez/usr/lib/libbluetooth.a" "$P/usr/lib/"
    cp "$out/stage/bluez/usr/lib/pkgconfig/bluez.pc" "$P/usr/lib/pkgconfig/bluez.pc"
}

st_bluealsa() {
    env_for $small
    rm -rf "$S/bluez-alsa-5.0.0"
    unpack bluez-alsa-5.0.0.tar.gz bluez-alsa-5.0.0
    local c=$S/bluez-alsa-5.0.0/src/a2dp-ldac.c
    sed -i '/a2dp_ldac_dec_thread/,/^}/{
s/ldacBT_\(get_handle\|free_handle\|init_handle_decode\|decode\|get_error_code\)\b/ldacdec_ldacBT_\1/g
s/ffb_init_uint8_t(&bt, t->mtu_read)/ffb_init_uint8_t(\&bt, t->mtu_read + 1026)/
}' "$c"
    sed -i 's/^#include <ldacBT_abr.h>$/&\n#include <ldacdec.h>/' "$c"
    [[ $(grep -c "ldacdec_ldacBT_" "$c") == 6 && $(grep -c "t->mtu_read + 1026" "$c") == 1 &&
        $(grep -c "^#include <ldacdec.h>$" "$c") == 1 ]] || { echo "bt/build.sh: a2dp-ldac.c patch did not apply" >&2; exit 1; }
    local v=$S/bluez-alsa-5.0.0/src/ba-transport-pcm.c
    sed -i '/^int ba_transport_pcm_volume_range_to_level(int value, int max) {$/a\	if (value <= 0)\n\t\treturn -9600;' "$v"
    [[ $(grep -c "^	if (value <= 0)$" "$v") == 1 ]] || { echo "bt/build.sh: ba-transport-pcm.c patch did not apply" >&2; exit 1; }
    local p
    for p in "$here"/patches/*.patch; do
        patch -d "$S/bluez-alsa-5.0.0" -p1 -s --no-backup-if-mismatch < "$p" || { echo "bt/build.sh: $p does not apply" >&2; exit 1; }
    done
    local a=$S/bluez-alsa-5.0.0/src/codec-aptx.c
    [[ $(grep -c "APTXDEC_RESYNC_CODEWORDS" "$a") == 2 && $(grep -c "= aptxdec_step(handle, input, [46], " "$a") == 2 &&
        $(grep -c "aptx_decode_sync(" "$a") == 0 ]] || { echo "bt/build.sh: codec-aptx.c patch did not apply" >&2; exit 1; }
    (cd "$S/bluez-alsa-5.0.0" && autoreconf -fi)
    rm -rf "$B/bluealsa" "$out/stage/bluealsa" && mkdir -p "$B/bluealsa" && cd "$B/bluealsa"
    "$S/bluez-alsa-5.0.0/configure" --host=$H --prefix=/usr --sysconfdir=/etc/funeos-bt \
        --localstatedir=/data/funeos/bt --enable-static --disable-shared --enable-aac --enable-aptx \
        --enable-aptx-hd --with-libopenaptx --enable-ldac --disable-manpages --disable-test \
        --with-dbusconfdir=/etc/funeos-bt/system.d --with-alsaplugindir=/usr/lib/alsa-lib \
        --with-alsaconfdir=/usr/share/alsa/alsa.conf.d GDBUS_CODEGEN="$P/usr/bin/gdbus-codegen"
    make -j"$J" LDFLAGS="$LDFLAGS -all-static"
    mkdir -p "$out/map"
    rm -f src/bluealsad
    make -C src bluealsad LDFLAGS="$LDFLAGS -all-static -Wl,-Map,$out/map/bluealsad.map"
    grep -qx "#define HAVE_LDAC_DECODE 1" config.h || { echo "bt/build.sh: HAVE_LDAC_DECODE is not set" >&2; exit 1; }
    make install DESTDIR="$out/stage/bluealsa"
}

st_host() {
    local h=$out/host
    unpack expat-2.9.0.tar.xz expat-2.9.0
    unpack dbus-1.16.2.tar.xz dbus-1.16.2
    rm -rf "$B/host-expat" "$B/host-dbus" "$h"
    mkdir -p "$B/host-expat"
    (cd "$B/host-expat" && env -u CC -u CFLAGS -u CPPFLAGS -u LDFLAGS "$S/expat-2.9.0/configure" --prefix="$h" \
        --enable-static --disable-shared --without-docbook --without-examples --without-tests &&
        env -u CFLAGS make -j"$J" && make install)
    env -u CC -u CXX -u CFLAGS -u CXXFLAGS -u CPPFLAGS -u LDFLAGS -u PKG_CONFIG_SYSROOT_DIR \
        PKG_CONFIG_LIBDIR="$h/lib/pkgconfig" meson setup "$B/host-dbus" "$S/dbus-1.16.2" --prefix="$h" --libdir=lib \
        --buildtype=plain -Dc_args=-O2 -Ddefault_library=static -Dmessage_bus=true -Dtools=true "${dbus_opts[@]}"
    ninja -C "$B/host-dbus"
    rm -rf "$out/stage/host-dbus"
    DESTDIR=$out/stage/host-dbus ninja -C "$B/host-dbus" install
    cp -a "$out/stage/host-dbus$h/." "$h/"
}

st_ldacrt() {
    local t0=$SECONDS h=$B/ldacrt r=0 seed=${FUNEOS_LDACRT_SEED:-1792322102} cu
    [[ $seed != random ]] || seed=$(date +%s)
    cu=$(awk '$1 == "#define" && $2 == "LDACBT_ERR_DEC_CONFIG_UPDATED" {print $3}' "$V/inc/ldacBT.h")
    [[ -n $cu ]] || { echo "ldacrt: no LDACBT_ERR_DEC_CONFIG_UPDATED in $V/inc/ldacBT.h" >&2; exit 1; }
    local inc=(-I"$cache/ldacBT-2.0.2.6/libldac/inc" -I"$here" -DLDACBT_ERR_DEC_CONFIG_UPDATED="$cu")
    local san=(-fsanitize=address,undefined -fno-sanitize=shift,signed-integer-overflow -fno-sanitize-recover=all
        -fno-omit-frame-pointer -g -ffile-prefix-map="$here"=bt -ffile-prefix-map="$root"=. -ffile-prefix-map="$cache"=cache)
    rm -rf "$h"
    cd "$here"
    dec_lib cc "" "$h/plain" -O2
    enc_lib cc "$h/plain" -O2
    dec_lib cc "" "$h/san" -O1 "${san[@]}"
    enc_lib cc "$h/san" -O1 "${san[@]}"
    cc -O2 -Wall -Wextra "${inc[@]}" -o "$h/ldacrt-plain" tools/ldacrt.c "$h/plain/libldacBT_dec.a" \
        "$h/plain/libldacBT_enc.a" -lm || exit 1
    cc -O1 "${san[@]}" -Wall -Wextra "${inc[@]}" -o "$h/ldacrt-san" tools/ldacrt.c "$h/san/libldacBT_dec.a" \
        "$h/san/libldacBT_enc.a" -lm || exit 1
    export ASAN_OPTIONS=detect_leaks=0
    "$h/ldacrt-plain" snr || exit 1
    "$h/ldacrt-san" corrupt "$seed" || exit 1
    "$h/ldacrt-san" switch || exit 1
    "$h/ldacrt-san" exact > "$h/exact.log" 2>&1 || r=$?
    ((r != 0)) && grep -q "heap-buffer-overflow" "$h/exact.log" ||
        { cat "$h/exact.log"; echo "ldacrt: exact size buffers did not fault under ASan" >&2; exit 1; }
    echo "ldacrt: exact size buffers fault under ASan (exit $r)"
    echo "ldacrt: all gates passed in $((SECONDS - t0)) s"
}

st_aptxrt() {
    local t0=$SECONDS h=$B/aptxrt a=$S/bluez-alsa-5.0.0/src
    local def=(-DENABLE_APTX=1 -DHAVE_APTX_DECODE=1 -DENABLE_APTX_HD=1 -DHAVE_APTX_HD_DECODE=1 -DWITH_LIBOPENAPTX=1)
    local san=(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g
        -ffile-prefix-map="$here"=bt -ffile-prefix-map="$root"=. -ffile-prefix-map="$cache"=cache)
    rm -rf "$h" && mkdir -p "$h" && cd "$here"
    cc -O1 "${san[@]}" -Wall -Wextra "${def[@]}" -I"$S/libopenaptx-0.2.1" -I"$a" -o "$h/aptxrt" \
        tools/aptxrt.c "$a/codec-aptx.c" "$S/libopenaptx-0.2.1/openaptx.c" -lm || exit 1
    ASAN_OPTIONS=detect_leaks=0 "$h/aptxrt" || exit 1
    echo "aptxrt: passed in $((SECONDS - t0)) s"
}

stages=(zlib pcre2 libffi glib expat dbus ncurses readline sbc fdk aptx ldac ldacdec alsa bluez bluealsa ldacrt aptxrt host)

key() {
    { cd "$here" && sha256sum build.sh ldacdec.h && echo "$fdk_type"
        [[ $bt_arch == mips ]] || echo "$tc_sha ${tc_cpu[*]}"
        [[ $1 != ldacrt ]] || sha256sum tools/ldacrt.c
        [[ $1 != bluealsa && $1 != aptxrt ]] || sha256sum patches/*.patch
        [[ $1 != aptxrt ]] || sha256sum tools/aptxrt.c
        [[ $1 != out ]] || sha256sum tools/*.c patches/*.patch; } | sha256sum | cut -c1-16
}

check() {
    [[ -f $out/stamp/out && $(cat "$out/stamp/out") == "$(key out)" ]] ||
        { echo "bt/build.sh: $out built from another tree, run player/bt/build.sh" >&2; exit 1; }
}

stage() {
    local s=$1 k
    k=$(key "$s")
    [[ -f $out/stamp/$s && $(cat "$out/stamp/$s") == "$k" ]] && return 0
    echo "bt/build.sh: $s"
    rm -f "$out/stamp/$s"
    (export PATH="$T/bin:$out/hostbin:$PATH" PKG_CONFIG_LIBDIR="$P/usr/lib/pkgconfig:$P/usr/share/pkgconfig" \
            PKG_CONFIG_SYSROOT_DIR="$P" BR_COMPILER_PARANOID_UNSAFE_PATH=1
        unset PKG_CONFIG_PATH
        "st_$s" && find "$P" -name '*.la' -delete) > "$out/log/$s.log" 2>&1 ||
        { tail -n 30 "$out/log/$s.log" >&2; echo "bt/build.sh: $s failed" >&2; exit 1; }
    echo "$k" > "$out/stamp/$s"
}

tools() {
    local cc=$T/bin/$H-gcc cxx=$T/bin/$H-g++ dbusinc=(-I"$P/usr/include/dbus-1.0" -I"$P/usr/lib/dbus-1.0/include") t cu
    mkdir -p "$out/sd"
    "$cc" $fast $arch -static -Wall -Wextra "${dbusinc[@]}" -o "$out/sd/bt-fdprobe" "$here/tools/fdprobe.c" \
        -L"$P/usr/lib" -ldbus-1 -Wl,--gc-sections
    for t in Release MinSizeRel; do
        "$cc" $fast $arch -Wall -Wextra -isystem "$out/fdk-$t/usr/include" -c -o "$out/tmp/aacbench-$t.o" "$here/tools/aacbench.c"
        "$cxx" $arch -static -o "$out/sd/bt-aacbench-$t" "$out/tmp/aacbench-$t.o" -L"$out/fdk-$t/usr/lib" -lfdk-aac \
            -Wl,--gc-sections
    done
    cu=$(awk '$1 == "#define" && $2 == "LDACBT_ERR_DEC_CONFIG_UPDATED" {print $3}' "$V/inc/ldacBT.h")
    "$cc" $fast $arch -static -Wall -Wextra -I"$P/usr/include/ldac" -DLDACBT_ERR_DEC_CONFIG_UPDATED="$cu" \
        -o "$out/sd/bt-ldacrt" "$here/tools/ldacrt.c" \
        -L"$P/usr/lib" -lldacBT_dec -lldacBT_enc -lm -Wl,--gc-sections
    "$T/bin/$H-strip" "$out/sd/bt-fdprobe" "$out/sd"/bt-aacbench-* "$out/sd/bt-ldacrt"
    cc -O2 -Wall -Wextra -I"$out/host/include/dbus-1.0" -I"$out/host/lib/dbus-1.0/include" \
        -o "$out/host/bt-fdprobe" "$here/tools/fdprobe.c" -L"$out/host/lib" -ldbus-1 -lpthread
}

collect() {
    local st=$T/bin/$H-strip bin=$out/bin sd=$out/sd f
    rm -rf "${bin:?}" "${sd:?}"
    mkdir -p "$bin" "$sd"
    "$st" -o "$bin/bluetoothd" "$out/stage/bluez/usr/libexec/bluetooth/bluetoothd"
    "$st" -o "$bin/bluealsad" "$out/stage/bluealsa/usr/bin/bluealsad"
    for f in bluetoothctl btmon btattach; do
        "$st" -o "$sd/$f" "$out/stage/bluez/usr/bin/$f"
    done
    "$st" -o "$sd/bluealsactl" "$out/stage/bluealsa/usr/bin/bluealsactl"
    for f in dbus-daemon dbus-send dbus-monitor; do
        "$st" -o "$sd/$f" "$P/usr/bin/$f"
    done
    if [[ $bt_arch == a64 ]]; then
        "$st" -o "$bin/btattach" "$out/stage/bluez/usr/bin/btattach"
        "$st" -o "$bin/btmgmt" "$B/bluez/tools/btmgmt"
        "$st" -o "$bin/dbus-daemon" "$P/usr/bin/dbus-daemon"
    fi
    local lic=$out/licenses
    rm -rf "$lic"
    mkdir -p "$lic"
    cp "$S/bluez-5.87/COPYING" "$lic/bluez.txt"
    cp "$S/bluez-5.87/COPYING.LIB" "$lic/bluez-lgpl.txt"
    cp "$S/bluez-alsa-5.0.0/LICENSE" "$lic/bluez-alsa.txt"
    cp "$S/dbus-1.16.2/COPYING" "$lic/dbus.txt"
    cp "$S/glib-2.88.4/COPYING" "$lic/glib.txt"
    cp "$S/pcre2-10.49/LICENCE.md" "$lic/pcre2.txt"
    cp "$S/libffi-3.8.0/LICENSE" "$lic/libffi.txt"
    cp "$S/sbc-2.2/COPYING.LIB" "$lic/sbc.txt"
    cp "$S/libopenaptx-0.2.1/COPYING" "$lic/libopenaptx.txt"
    cp "$S/libopenaptx-0.2.1/README" "$lic/libopenaptx-readme.txt"
    cp "$S/ldacBT/LICENSE" "$lic/ldacBT.txt"
    cp "$S/ldacBT/libldac/LICENSE" "$lic/libldac.txt"
    cp "$S/ldacBT/libldac/NOTICE" "$lic/libldac-notice.txt"
    cp "$V/LICENSE" "$lic/libldac-dec.txt"
    cp "$V/NOTICE" "$lic/libldac-dec-notice.txt"
    cp "$S/fdk-aac-2.0.3/NOTICE" "$lic/fdk-aac.txt"
    cp "$S/zlib-1.3.1/LICENSE" "$lic/zlib.txt"
    if [[ $bt_arch == a64 ]]; then
        cp "$S/expat-2.9.0/COPYING" "$lic/expat.txt"
        cp "$S/readline-8.3/COPYING" "$lic/readline.txt"
        cp "$S/ncurses-6.6/COPYING" "$lic/ncurses.txt"
    fi
    strings "$bin/bluealsad" | grep -x "A2DP Sink (LDAC)" > /dev/null ||
        { echo "bt/build.sh: bluealsad has no LDAC sink" >&2; exit 1; }
    local map=$out/map/bluealsad.map
    grep -q "libldacBT_dec\.a(ldaclib\.o)" "$map" && grep -q "libldacBT_enc\.a(ldaclib\.c\.o)" "$map" ||
        { echo "bt/build.sh: bluealsad.map lacks the LDAC decoder or encoder archive" >&2; exit 1; }
    local enc
    enc=$("$T/bin/$H-objdump" -dr --disassemble=a2dp_ldac_enc_thread "$B/bluealsa/src/a2dp-ldac.o")
    grep -q "$call[[:space:]]*ldacBT_encode$" <<< "$enc" && ! grep -q "ldacdec_" <<< "$enc" ||
        { echo "bt/build.sh: a2dp_ldac_enc_thread does not call the encoder alone" >&2; exit 1; }
    strings "$bin/bluealsad" | grep -x /data/funeos/bt/lib/bluealsa > /dev/null ||
        { echo "bt/build.sh: bluealsad storage dir is not /data/funeos/bt/lib/bluealsa" >&2; exit 1; }
    strings "$bin/bluetoothd" | grep -x /data/funeos/bt/lib/bluetooth > /dev/null ||
        { echo "bt/build.sh: bluetoothd storage dir is not /data/funeos/bt/lib/bluetooth" >&2; exit 1; }
    strings "$bin/bluealsad" | grep -x /usr/lib/gio/modules > /dev/null &&
        strings "$bin/bluealsad" | grep -x /var/lib/dbus/machine-id > /dev/null ||
        { echo "bt/build.sh: bluealsad gio paths are not under /usr and /var" >&2; exit 1; }
    strings "$sd/bluetoothctl" | grep -x /usr/share/terminfo > /dev/null ||
        { echo "bt/build.sh: bluetoothctl terminfo dir is not /usr/share/terminfo" >&2; exit 1; }
}

repro() {
    local day clock bad f
    day=$(LC_ALL=C date -u -d "@$SOURCE_DATE_EPOCH" '+%b %e %Y')
    clock=$(date -u -d "@$SOURCE_DATE_EPOCH" '+%T')
    for f in "$out/bin"/* "$out/sd"/*; do
        bad=$(strings -n 6 "$f" | grep -E '^(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec) [ 0-9][0-9] [0-9]{4}$|^[0-2][0-9]:[0-5][0-9]:[0-5][0-9]$' |
            grep -vxF -e "$day" -e "$clock" || true)
        [[ -z $bad ]] || { echo "bt/build.sh: $f has a build time: $bad" >&2; exit 1; }
        ! strings -n 6 "$f" | grep -F -e "$FUNEOS_BT_REAL" -e "$here" -e "$cache" -e "$root" -e "$P" > /dev/null ||
            { echo "bt/build.sh: $f has a build path" >&2; exit 1; }
    done
}

list() {
    local f
    for f in "$out/bin"/* "$out/sd"/*; do
        echo "bt/build.sh: $f $(stat -c %s "$f") bytes $(md5sum < "$f" | cut -c1-32)"
    done
}

all() {
    if [[ ${FUNEOS_BT_OUT:-} != "$root" ]]; then
        unshare -rm true 2> /dev/null ||
            { echo "bt/build.sh: all needs unprivileged user and mount namespaces (unshare -rm)" >&2; exit 1; }
        local rc=0
        mkdir -p "$out/tmp"
        mt=$(mktemp -d "$out/tmp/mnt.XXXXXX")
        trap 'rmdir "$mt"' EXIT
        unshare -rm bash -c 'mount -t tmpfs none "$1" || exit 1
            for e in /mnt/*; do
                [[ -d $e && $e != "$2" ]] || continue
                mkdir "$1/${e##*/}" && mount --rbind "$e" "$1/${e##*/}" || exit 1
            done
            mount --move "$1" /mnt && mkdir "$2" && mount --bind "$3" "$2" &&
                exec env FUNEOS_BT_OUT="$2" FUNEOS_BT_REAL="$3" bash "$4" all' \
            bt "$mt" "$root" "$(cd "$out" && pwd)" "$here/build.sh" || rc=$?
        exit "$rc"
    fi
    if [[ $bt_arch == a64g ]]; then
        host_only
        return 0
    fi
    deps
    [[ -f $P/.usr ]] || rm -rf "${P:?}" "${out:?}/stamp"
    mkdir -p "$S" "$B" "$P" "$out/stamp" "$out/log" "$out/tmp" "$out/hostbin"
    rm -f "$out/stamp/out"
    touch "$P/.usr"
    export TMPDIR=$out/tmp
    rm -f "$out/hostbin/gdbus-codegen"
    printf '#!/bin/sh\nexec "%s" "$@"\n' "$P/usr/bin/gdbus-codegen" > "$out/hostbin/gdbus-codegen"
    chmod 755 "$out/hostbin/gdbus-codegen"
    local s
    for s in "${stages[@]}"; do
        stage "$s"
    done
    grep "^bt/build.sh: bluez " "$out/log/bluez.log"
    grep "^ldacrt: " "$out/log/ldacrt.log"
    grep "^aptxrt: " "$out/log/aptxrt.log"
    collect
    tools
    repro
    list
    key out > "$out/stamp/out"
}

host_only() {
    local e name url sha f
    for e in "${sources[@]}"; do
        read -r name url sha <<< "$e"
        case $name in expat-* | dbus-*) fetch "$url" "$cache/$name" "$sha" ;; esac
    done
    mkdir -p "$S" "$B" "$P" "$out/stamp" "$out/log" "$out/tmp"
    rm -f "$out/stamp/out"
    export TMPDIR=$out/tmp
    stage host
    for f in "$out/host/bin/dbus-daemon" "$out/host/lib/libdbus-1.a"; do
        [[ -f $f ]] || { echo "bt/build.sh: no $f" >&2; exit 1; }
        echo "bt/build.sh: $f $(stat -c %s "$f") bytes $(md5sum < "$f" | cut -c1-32)"
    done
    key out > "$out/stamp/out"
}

sd() {
    local board=$1 mnt f owner=${FUNEOS_DEVLOCK_OWNER:-bt-build}
    lock=${FUNEOS_DEVLOCK:-/tmp/funeos-devlock}
    . "$here/../dev/boardid.sh"
    locked=0
    case $board in
    ap80)
        serial=${ANDROID_SERIAL:-0123456789ABCDEF}
        mnt=/mnt/sd_0
        ;;
    v1)
        serial=
        case ${ANDROID_SERIAL:-} in fune_v1_?*|funeos_v1_?*|ingenic_?*|usb:?*) serial=$ANDROID_SERIAL ;; esac
        [[ -n $serial ]] || serial=$(adb devices -l | awk '$1 ~ /^(fune_v1|funeos_v1|ingenic)_/ && $2 == "device" {print $1}')
        [[ -n $serial && $serial != *$'\n'* ]] ||
            { echo "bt/build.sh: want one fune_v1_, funeos_v1_ or ingenic_ device, found '${serial//$'\n'/ }'" >&2; exit 1; }
        mnt=/usr/data/mnt/sd_0
        ;;
    r1)
        serial=
        case ${ANDROID_SERIAL:-} in usb:?*|fune_r1_?*|funeos_r1_?*|r1_?*) serial=$ANDROID_SERIAL ;; esac
        serial=${serial:-usb:${FUNEOS_R1_USB:-5-2}}
        mnt=/usr/data/mnt/sd_0
        ;;
    *) echo "usage: bt/build.sh sd [ap80|v1|r1]" >&2; exit 2 ;;
    esac
    [[ $owner =~ ^[A-Za-z0-9._-]+$ ]] || { echo "bt/build.sh: bad FUNEOS_DEVLOCK_OWNER '$owner'" >&2; exit 2; }
    [[ $lock =~ ^/[A-Za-z0-9._/-]+$ ]] || { echo "bt/build.sh: bad FUNEOS_DEVLOCK '$lock'" >&2; exit 2; }
    a() { adb -s "$serial" "$@" < /dev/null; }
    if [[ $board != ap80 ]]; then
        [[ $(a shell "grep -o x1600_halley6 /proc/cpuinfo | head -n 1" | tr -d '\r') == x1600_halley6 ]] ||
            { echo "bt/build.sh: $serial is not an x1600_halley6 board" >&2; exit 1; }
        id=$(a shell "$boardid" | tr -d '\r' | head -n 1)
        [[ $id == "$board" ]] || { echo "bt/build.sh: $serial is board '$id', not the $board" >&2; exit 1; }
    fi
    trap '((locked)) && a shell "rm -rf $lock" > /dev/null' EXIT
    if [[ $(a shell "mkdir $lock 2>/dev/null && echo $owner > $lock/owner && echo ok; true" |
        tr -d '\r') == ok ]]; then
        locked=1
    else
        echo "bt/build.sh: device lock held by '$(a shell "cat $lock/owner 2>/dev/null; true" | tr -d '\r')'" >&2
        exit 75
    fi
    [[ $(a shell "grep -q ' $mnt ' /proc/mounts && echo mounted; true" | tr -d '\r') == mounted ]] ||
        { echo "bt/build.sh: $mnt is not mounted on the device" >&2; exit 1; }
    a shell "mkdir -p $mnt/funeos/bt"
    for f in "$out/sd"/*; do
        a push "$f" "$mnt/funeos/bt/" > /dev/null
    done
    a shell "ls -l $mnt/funeos/bt"
}

source_assets() {
    local dir=$1 e name url sha f=()
    [[ -n $dir ]] || { echo "usage: bt/build.sh source DIR" >&2; exit 2; }
    deps
    mkdir -p "$dir"
    f+=("ldacBT-${ldac_rev:0:8}.tar.gz" "libldac-${libldac_rev:0:8}.tar.gz" "external_libldac-${vela_rev:0:8}.tar.gz")
    git -C "$cache/ldacBT-2.0.2.6" archive --prefix="ldacBT-${ldac_rev:0:8}/" "$ldac_rev" | gzip -n > "$dir/${f[0]}"
    git -C "$cache/ldacBT-2.0.2.6/libldac" archive --prefix="libldac-${libldac_rev:0:8}/" "$libldac_rev" |
        gzip -n > "$dir/${f[1]}"
    git -C "$V" archive --prefix="external_libldac-${vela_rev:0:8}/" "$vela_rev" | gzip -n > "$dir/${f[2]}"
    for e in "${sources[@]}"; do
        read -r name url sha <<< "$e"
        cp "$cache/$name" "$dir/"
        f+=("$(basename "$name")")
    done
    (cd "$dir" && sha256sum "${f[@]}")
}

case $what in
    all) all ;;
    deps) deps ;;
    check) check ;;
    sd) sd "${2:-ap80}" ;;
    source) source_assets "${2:-}" ;;
    *) echo "usage: bt/build.sh [all|check|deps|sd [ap80|v1|r1]|source DIR]" >&2; exit 2 ;;
esac
