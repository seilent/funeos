# Third Party Components

funeOS's own code is GPL-3.0-or-later with the additional permission in [LICENSE](LICENSE). The images and their
binaries contain the components below, taken from the link maps and link lines of `funeos`, `funeos-rescue`,
`funeos-fbmsg`, `funeos-fatck`, `funeos-syncfs`, `funeos-fwsig`, `funeos-socid`, `funeos-abrefill`, `funeos-wdt`,
`funeos-drmprobe`, `funeos-gl`, `funeos-web`, `bluetoothd`, `bluealsad`, `btattach`, `amixer` and `umtprd`. Each
release attaches the source asset named in the tables; `player/build.sh`, `player/audio/build.sh`, `player/bt/build.sh`,
`player/mtp/build.sh`, `build/pkg/mtd-utils.sh`, `build/pkg/busybox.sh`, `build/pkg/e2fsprogs.sh`,
`build/pkg/wpa_supplicant.sh`, `build/pkg/libnl.sh`, `build/pkg/adbd/build.sh`, `build/pkg/fontlic.sh`,
`kernel/fetch.sh` and `build/lib/cacerts.sh` fetch the same files and check them by sha256. Each image carries the
license texts of its components in `/usr/share/doc/funeos/licenses/`, copied from these sources.

## funeos (`/usr/bin/funeos`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| libmad | 0.15.1b with Debian 0.15.1b-11 `md_size.diff` and `length-check.patch` | GPL-2.0-or-later | https://deb.debian.org/debian/pool/main/libm/libmad/ | `libmad-0.15.1b.tar.gz` (Debian `libmad_0.15.1b.orig.tar.gz`), `libmad_0.15.1b-11.debian.tar.xz` |
| libdemac (Rockbox) | `a6b7321d`, `entropy.c` patched by `player/audio/build.sh` | GPL-2.0-or-later | https://github.com/Rockbox/rockbox/tree/a6b7321d9f8b2ec4d4b810391d5eb377b25d850d/lib/rbcodec/codecs/demac/libdemac | `libdemac-a6b7321d.tar.gz` (the 21 files `player/audio/build.sh` pins) |
| FDK AAC | 2.0.3 | Software License for The Fraunhofer FDK AAC Codec Library for Android | https://github.com/mstorsjo/fdk-aac | `fdk-aac-2.0.3.tar.gz` |
| ALAC | `c38887c5`, `ALACDecoder.cpp` patched by `player/audio/build.sh` | Apache-2.0 | https://github.com/macosforge/alac | `alac-c38887c5c5e64a4b31108733bd79ca9b2496d987.tar.gz` |
| libogg | 1.3.5 | BSD-3-Clause | https://xiph.org/ogg/ | `libogg-1.3.5.tar.gz` |
| Tremor | `820fb323`, `vorbisfile.c` patched with `player/audio/patches/tremor-rescale64.patch` | BSD-3-Clause | https://gitlab.xiph.org/xiph/tremor | `tremor-820fb3237ea81af44c9cc468c8b4e20128e3e5ad.tar.gz` |
| Opus | 1.5.2 | BSD-3-Clause | https://opus-codec.org/ | `opus-1.5.2.tar.gz` |
| opusfile | 0.12 | BSD-3-Clause | https://opus-codec.org/ | `opusfile-0.12.tar.gz` |
| tinyalsa | 2.0.0, `pcm.c` patched by `player/audio/build.sh` | BSD-3-Clause | https://github.com/tinyalsa/tinyalsa | `tinyalsa-2.0.0.tar.gz` |
| libjpeg-turbo | 2.1.5.1 | IJG and BSD-3-Clause | https://github.com/libjpeg-turbo/libjpeg-turbo | `libjpeg-turbo-2.1.5.1.tar.gz` |
| libspng | 0.7.4 | BSD-2-Clause | https://github.com/randy408/libspng | `libspng-0.7.4.tar.gz` |
| zlib | 1.3.1 | Zlib | https://zlib.net/ | `zlib-1.3.1.tar.gz` |
| dr_flac, dr_wav (dr_libs) | `dfe83776` | Unlicense or MIT-0 | https://github.com/mackron/dr_libs | `dr_flac.h`, `dr_wav.h` |
| stb_truetype | `6e9f34d5` | MIT or Unlicense | https://github.com/nothings/stb | `stb_truetype.h` |
| GNU FriBidi | 1.0.16 | LGPL-2.1-or-later | https://github.com/fribidi/fribidi | `fribidi-1.0.16.tar.xz` (sha256 `1b1cde5b235d40479e91be2f0e88a309e3214c8ab470ec8a2744d82a5a9ea05c`) |
| HarfBuzz, built with `HB_TINY` | 14.3.0 | Old MIT; the USE table data from `src/ms-use/` MIT | https://github.com/harfbuzz/harfbuzz | `harfbuzz-14.3.0.tar.xz` (sha256 `16070d77cfc4ba1f1e7327e83bf9b3f55898081cabdb94e56a33e04fc8874eae`) |
| QR Code generator (C) | 1.8.0 (`720f62bd`) | MIT | https://github.com/nayuki/QR-Code-generator | `qrcodegen.c`, `qrcodegen.h` |
| bs2b filter (ported) | 3.1.0 | MIT | https://sourceforge.net/projects/bs2b/ | `libbs2b-3.1.0.tar.gz` |
| libdbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| Mbed TLS | 3.6.7, config `player/net/funeos_net_mbedtls.h` (TempoTec V1, HiBy R1, Sony NW-A105), `player/sig/mbedtls_sig_config.h` (Hidizs AP80, Pocket Block) | Apache-2.0 or GPL-2.0-or-later, used under Apache-2.0 | https://github.com/Mbed-TLS/mbedtls | `mbedtls-3.6.7.tar.bz2` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libstdc++, libgcc, libgcc_eh | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |

## funeos on the Pocket Block (`BOARD=pb`, not in a Blockie image)

The `pb` build links the table above, except musl, tinyalsa and libdbus, with the GCC 14.3.0 runtime of
`aarch64--glibc--stable-2025.08-1` (libstdc++, libgcc and libgcc_eh linked statically, GPL-3.0-or-later with the GCC
Runtime Library Exception), and links these Fedora 44 libraries dynamically, as `build/pb/sysroot.txt` pins them:

| Library | Fedora package | License (Fedora) | Upstream | Source |
|---|---|---|---|---|
| glibc (`libc.so.6`, `libm.so.6`, `ld-linux-aarch64.so.1`) | glibc 2.43-2.fc44 | LGPL-2.1-or-later and others (the package's License tag) | https://www.gnu.org/software/glibc/ | `glibc-2.43-2.fc44.src.rpm` |
| alsa-lib (`libasound.so.2`) | alsa-lib 1.2.15.3-3.fc44 | LGPL-2.1-or-later | https://www.alsa-project.org/ | `alsa-lib-1.2.15.3-3.fc44.src.rpm` |
| libwayland-client (`libwayland-client.so.0`) | libwayland-client 1.24.0-3.fc44 | MIT | https://wayland.freedesktop.org/ | `wayland-1.24.0-3.fc44.src.rpm` |
| libdbus (`libdbus-1.so.3`) | dbus-libs 1.16.2-1.fc44 | (AFL-2.1 or GPL-2.0-or-later) and GPL-2.0-or-later | https://www.freedesktop.org/wiki/Software/dbus/ | `dbus-1.16.2-1.fc44.src.rpm` |
| libffi (`libffi.so.8`, needed by libwayland-client) | libffi 3.5.2-2.fc44 | MIT and others (the package's License tag) | https://sourceware.org/libffi/ | `libffi-3.5.2-2.fc44.src.rpm` |
| libsystemd (`libsystemd.so.0`, needed by libdbus) | systemd-libs 259.5-1.fc44 | LGPL-2.1-or-later and MIT | https://systemd.io/ | `systemd-259.5-1.fc44.src.rpm` |
| libgcc_s (`libgcc_s.so.1`, needed by libsystemd) | libgcc 16.0.1-0.10.fc44 | GPL-3.0-or-later with the GCC Runtime Library Exception and others (the package's License tag) | https://gcc.gnu.org/ | `gcc-16.0.1-0.10.fc44.src.rpm` |

The image provides these libraries from its own Fedora packages; funeOS ships none of them.

`funeos` on `pb` also links the protocol code `wayland-scanner` writes from three protocol files. The build compiles the
scanner from source and runs it on the build host; the scanner ships nowhere.

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| xdg-shell protocol | wayland-protocols 1.41 | MIT | https://gitlab.freedesktop.org/wayland/wayland-protocols | `xdg-shell-1.41.xml` (stable/xdg-shell/xdg-shell.xml at 1.41) |
| presentation-time protocol | wayland-protocols 1.41 | MIT | https://gitlab.freedesktop.org/wayland/wayland-protocols | `presentation-time-1.41.xml` (stable/presentation-time/presentation-time.xml at 1.41) |
| wlr-layer-shell protocol | wlr-protocols 1106a4a1 | HPND-sell-variant (the file's own notice) | https://gitlab.freedesktop.org/wlroots/wlr-protocols | `wlr-layer-shell-1106a4a1.xml` (unstable/wlr-layer-shell-unstable-v1.xml at 1106a4a1c57562ddd438c547da4c0d6dc150d624) |
| wayland-scanner (build time) | wayland 1.23.1 | MIT | https://wayland.freedesktop.org/ | not attached (build time tool, ships nowhere) |
| Expat (in the scanner, build time) | 2.9.0 | MIT | https://libexpat.github.io/ | `expat-2.9.0.tar.xz` |

## pbrec, the Blockie recovery UI (`BOARD=pbrec`, `/blockie/recovery/bin/pbrec` in the Blockie recovery payload)

One static binary built with `aarch64--musl--stable-2026.08-1`. It links:

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| musl, static | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libstdc++, libgcc, libgcc_eh | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |
| GNU FriBidi, static | 1.0.16 | LGPL-2.1-or-later | https://github.com/fribidi/fribidi | `fribidi-1.0.16.tar.xz` (sha256 `1b1cde5b235d40479e91be2f0e88a309e3214c8ab470ec8a2744d82a5a9ea05c`) |
| HarfBuzz, built with `HB_TINY` | 14.3.0 | Old MIT; the USE table data from `src/ms-use/` MIT | https://github.com/harfbuzz/harfbuzz | `harfbuzz-14.3.0.tar.xz` (sha256 `16070d77cfc4ba1f1e7327e83bf9b3f55898081cabdb94e56a33e04fc8874eae`) |
| stb_truetype | `6e9f34d5` | MIT or Unlicense | https://github.com/nothings/stb | `stb_truetype.h` |

The Blockie image that ships `pbrec` ships the funeOS source of the commit it is built from. The Selawik faces (Fonts)
come beside the binary in `fonts/` with `OFL.txt`.

## bluetoothd (`/usr/libexec/funeos-bt/bluetoothd`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| BlueZ (daemon, `libbluetooth-internal`, `libshared-glib`, `libgdbus-internal`) | 5.87, `a2dp.c`, `avdtp.c`, `avrcp.c`, `avrcp-player.c`, `media.c` and `player.c` patched by the files in `player/bt/bluez/` | GPL-2.0-or-later and LGPL-2.1-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| GLib | 2.88.4 | LGPL-2.1-or-later | https://gitlab.gnome.org/GNOME/glib | `glib-2.88.4.tar.xz` |
| libdbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## bluealsad (`/usr/libexec/funeos-bt/bluealsad`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| bluez-alsa | 5.0.0, `a2dp-ldac.c` and `ba-transport-pcm.c` patched by `player/bt/build.sh`, `codec-aptx.c` and `shared/rt.c` by the files in `player/bt/patches/` | MIT | https://github.com/arkq/bluez-alsa | `bluez-alsa-5.0.0.tar.gz` |
| libbluetooth (BlueZ) | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| GLib (glib, gio, gobject, gmodule) | 2.88.4 | LGPL-2.1-or-later | https://gitlab.gnome.org/GNOME/glib | `glib-2.88.4.tar.xz` |
| PCRE2 | 10.49 | BSD-3-Clause with the PCRE2 exception | https://github.com/PCRE2Project/pcre2 | `pcre2-10.49.tar.bz2` |
| libffi | 3.8.0 | MIT | https://github.com/libffi/libffi | `libffi-3.8.0.tar.gz` |
| SBC | 2.2 | LGPL-2.1-or-later | https://www.kernel.org/pub/linux/bluetooth/ | `sbc-2.2.tar.xz` |
| libopenaptx | 0.2.1 | GPL-3.0-or-later | https://github.com/pali/libopenaptx | `libopenaptx-0.2.1.tar.gz` |
| ldacBT | `6579bd58` | Apache-2.0 | https://github.com/EHfive/ldacBT | `ldacBT-6579bd58.tar.gz` (`git archive`, `gzip -n`, sha256 `167adbc52c0f6df4f70133861fa5e487a4416f00e8fae5934a1b2911af8bb116`) |
| libldac | `82b6a1ab` | Apache-2.0 | https://android.googlesource.com/platform/external/libldac | `libldac-82b6a1ab.tar.gz` (`git archive`, `gzip -n`, sha256 `e27e0b593f40a74a3c42f68ed6109cc09c958c8f52c6628c4623cf2bdbe1fbf8`) |
| libldac decoder (open-vela external_libldac) | `6e0474c9` | Apache-2.0 (repository LICENSE) | https://github.com/open-vela/external_libldac | `external_libldac-6e0474c9.tar.gz` (`git archive`, `gzip -n`, sha256 `77eb5898b16d9581caa16abe9516d56b82df2a0b41a87237f4303e709b1b7c09`) |
| FDK AAC | 2.0.3 | Software License for The Fraunhofer FDK AAC Codec Library for Android | https://github.com/mstorsjo/fdk-aac | `fdk-aac-2.0.3.tar.gz` |
| zlib | 1.3.1 | Zlib | https://zlib.net/ | `zlib-1.3.1.tar.gz` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

`player/bt/build.sh source DIR` writes the three LDAC tarballs (`git archive`, `gzip -n`), copies the other source
assets of `bluetoothd`, `bluealsad`, `amixer`, `btattach` and the Sony NW-A105 BlueZ and D-Bus tools and prints their
sha256.

## amixer (`/usr/bin/amixer`, TempoTec V1 and HiBy R1)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| alsa-utils (`amixer` only) | 1.2.16 | GPL-2.0-or-later | https://www.alsa-project.org/ | `alsa-utils-1.2.16.tar.bz2` (built by `player/bt/build.sh`) |
| alsa-lib, static | 1.2.16.1 | LGPL-2.1-or-later | https://www.alsa-project.org/ | `alsa-lib-1.2.16.1.tar.bz2` (built by `player/bt/build.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## btattach (`/usr/libexec/funeos-bt/btattach`, HiBy R1)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| BlueZ tools (`btattach` only) | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` (built by `player/bt/build.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## umtprd (`/usr/bin/umtprd`, TempoTec V1, HiBy R1 and Sony NW-A105)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| uMTP-Responder | 1.8.1 with `player/mtp/patches/0001-names-part-files-write-errors.patch`, `0002-funeos-channel.patch` and `0004-ffs-io-thread-survives-an-endpoint-reset.patch` | GPL-3.0-or-later | https://github.com/viveris/uMTP-Responder | `umtprd-1.8.1-funeos-src.tar.gz` (the upstream `umtprd-1.8.1.tar.gz`, the patches, `player/mtp/build.sh`, `player/objects.sh` and `player/jobs.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

`player/mtp/build.sh src` writes `umtprd-1.8.1-funeos-src.tar.gz` (`gzip`, fixed tar order, owner and times). Its
`build.sh mips` (bash 5.1 or later) builds the same static binary from it. The V1 and R1 recovery classes a card image
as signed, test, older, unsigned or unknownkey and flashes an unsigned one after its confirm, so an image with a
rebuilt `umtprd` installs that way. `BOARD=a105 build.sh a64` builds the NW-A105 binary from it.

## Service Helpers (`/usr/libexec/funeos-svc/<id>/funeos-<id>`, TempoTec V1, HiBy R1 and Sony NW-A105)

The helpers in `build/lib/svc.txt` (`funeos-svcdemo`, `funeos-canvastest`) are `dev` only: they go into test key images
and get no table. Apps carry their notices beside their packages on funeos.com.

## Static Tools (`build/pkg/`, TempoTec V1 and HiBy R1)

Each script builds one static MIPS binary set with the player toolchain from sources it checks by sha256.

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `flash_erase`, `nandwrite`, `nanddump`, `ubiattach`, `ubimkvol`, `ubidetach` | mtd-utils | 2.3.1 | GPL-2.0-or-later | https://git.infradead.org/mtd-utils.git | `mtd-utils-2.3.1.tar.bz2` (built by `build/pkg/mtd-utils.sh` with `build/pkg/pkg.sh` and `player/objects.sh`) |
| `busybox` | BusyBox, config `build/pkg/busybox-x1600.config`, `stime` calls replaced by `build/pkg/busybox.sh` | 1.31.1 | GPL-2.0-only | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh` with `build/pkg/busybox-x1600.config` and `build/pkg/pkg.sh`) |
| `adbd` (the aarch64 build is under Sony NW-A105 Tools) | android-tools adbd with the Ubuntu `3ubuntu41` debian patches, Buildroot 2026.08 patches 0001 to 0017 and `build/pkg/adbd/patches/` | 4.2.2+git20130218 | Apache-2.0, the `3ubuntu41` debian patches GPL-2.0-or-later | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (the Buildroot patches are fetched by `build/pkg/adbd/build.sh` from Buildroot 2026.08 `package/android-tools/`; the script and `build/pkg/adbd/patches/` are in this repo) |
| `adbd` | libmincrypt | `android-4.2.2_r1` | BSD-3-Clause | https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt | `rsa.c`, `rsa_e_3.c`, `rsa_e_f4.c`, `sha.c`, `NOTICE` |
| all | musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| all | libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## Sony NW-A105 Tools (`build/pkg/`, `player/bt/build.sh`)

Each script builds static aarch64 binaries with the a64 player toolchain from sources it checks by sha256.

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `busybox` | BusyBox, `defconfig` with the applet set of the stock V1 busybox, `stime` calls replaced by `build/pkg/busybox.sh` | 1.31.1 | GPL-2.0-only | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh a64`) |
| `adbd` (the image and its recovery ramdisk) | android-tools adbd with the Ubuntu `3ubuntu41` debian patches, Buildroot 2026.08 patches 0001 to 0017 and `build/pkg/adbd/patches/` | 4.2.2+git20130218 | Apache-2.0, the `3ubuntu41` debian patches GPL-2.0-or-later | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (the Buildroot patches are fetched by `build/pkg/adbd/build.sh` from Buildroot 2026.08 `package/android-tools/`; the script and `build/pkg/adbd/patches/` are in this repo) |
| `adbd` | libmincrypt | `android-4.2.2_r1` | BSD-3-Clause | https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt | `rsa.c`, `rsa_e_3.c`, `rsa_e_f4.c`, `sha.c`, `NOTICE` |
| `e2fsck`, `mke2fs` | e2fsprogs | 1.47.1 | GPL-2.0-only, with `lib/ext2fs` and `lib/e2p` LGPL-2.0-only, `lib/uuid` BSD-3-Clause and `lib/et`, `lib/ss` MIT (its `NOTICE`) | https://e2fsprogs.sourceforge.net/ | `e2fsprogs-1.47.1.tar.xz` (built by `build/pkg/e2fsprogs.sh`) |
| `wpa_supplicant` | wpa_supplicant, nl80211 driver, `CONFIG_TLS=internal` | 2.12 | BSD-3-Clause | https://w1.fi/wpa_supplicant/ | `wpa_supplicant-2.12.tar.gz` (built by `build/pkg/wpa_supplicant.sh` with `FUNEOS_PKG_ARCH=a64`) |
| `wpa_supplicant` | libnl (`libnl-3`, `libnl-genl-3`) | 3.12.0 | LGPL-2.1-only | https://github.com/thom311/libnl | `libnl-3.12.0.tar.gz` (built by `build/pkg/libnl.sh`) |
| `btattach`, `btmgmt` | BlueZ tools | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| `btmgmt` | GNU Readline | 8.3 | GPL-3.0-or-later | https://tiswww.case.edu/php/chet/readline/rltop.html | `readline-8.3.tar.gz` |
| `btmgmt` | ncurses | 6.6 | X11-distribute-modifications-variant | https://invisible-island.net/ncurses/ | `ncurses-6.6.tar.gz` |
| `dbus-daemon` | dbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| `dbus-daemon` | Expat | 2.9.0 | MIT | https://libexpat.github.io/ | `expat-2.9.0.tar.xz` |
| all | musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| all | libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## Installer (`funeos-install`, `funeos-install.exe`)

`installer/build.sh deps` fetches libusb, libwdi and Mbed TLS and checks them by sha256 (`installer/deps.txt`,
`player/pins.sh`). The C and C++ runtimes come with the toolchains and are linked statically: `funeos-install` with
`g++ -static` in the Alpine 3.24 image of `installer/container/Containerfile`, `funeos-install.exe` with
`x86_64-w64-mingw32-g++ -static -static-libgcc -static-libstdc++` (UCRT).

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `funeos-install`, `funeos-install.exe` | libusb | 1.0.30 | LGPL-2.1-or-later | https://github.com/libusb/libusb | `libusb-1.0.30.tar.bz2` |
| `funeos-install.exe` | libwdi, patched with `installer/patches/libwdi-winusb-inbox.patch` | 1.5.1 | LGPL-3.0-or-later | https://github.com/pbatard/libwdi | `libwdi-1.5.1.tar.gz` |
| `funeos-install`, `funeos-install.exe` | Mbed TLS, config `installer/core/installer_mbedtls.h` | 3.6.7 | Apache-2.0 or GPL-2.0-or-later, used under Apache-2.0 | https://github.com/Mbed-TLS/mbedtls | `mbedtls-3.6.7.tar.bz2` |
| `funeos-install` | musl | 1.2.6 | MIT | https://musl.libc.org/ | not attached |
| `funeos-install` | libstdc++, libgcc, libgcc_eh | GCC 15.2.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |
| `funeos-install.exe` | mingw-w64 runtime (UCRT) | 14.0.0 | ZPL-2.1, with parts in the public domain or under BSD style licenses | https://www.mingw-w64.org/ | not attached |
| `funeos-install.exe` | winpthreads (mingw-w64) | 14.0.0 | MIT, `pthread.h` BSD-3-Clause, parts in the public domain | https://www.mingw-w64.org/ | not attached |
| `funeos-install.exe` | libstdc++, libgcc, libgcc_eh | GCC 16.2.0 (mingw-w64-gcc) | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |

## TempoTec V1 Kernel (`v1.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Ingenic X1600 SDK v6.0 (`xImage`) | 4.4.94 | GPL-2.0-only | ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/ (user `ingenic_public`, password `BFdg2f9B12`) | `ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz` (the SDK `kernel/kernel-4.4.94` tree) |
| hiby-custom-kernel patches 0001 to 0018, `compare.py`, module `soc_msc` with changes (set `msc`, not in the default) | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` (`kernel/`: patches, configs, build scripts, and `kernel/dts/` with the device tree source the xImage was built from, decompiled from the stock V1 kernel) |
| `Containerfile` (the kernel build environment) | unpinned | GPL-2.0 (repository LICENSE) | https://github.com/MatthewBriggs/hiby-r1-linux-kernel-compiling | `funeos-kernel-<tree hash>.tar.gz` |
| hiby-custom-kernel modules, with changes: `soc_fb`; `sa_sound_hbc3000`; `codec_cs43198_dual`; `x1600_tempotec_v1_sound_card` from the R3 Pro II `x1600_hiby_r3proii_sound_card`; `soc_aic`; `sa_earpods_adc` (set `remote`); `sa_sound_switch` (set `remote`); `keyboard_adc` from the R3 Pro II `keyboard_adc`, one source with the R1 `keyboard_adc_multifunc` (set `keys`); `leds_sgm31324_add` from the R3 Pro II `leds_sgm31324_add` (set `led`); `cw2015` (set `gauge`); `cst8xx_touch` from the R1 `cst8xx_touch`, one source with the R1 build (set `touch`) | unpinned | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel (a later copy of the original repository) | `funeos-kernel-<tree hash>.tar.gz` |
| funeOS kernel patches 0019 to 0024, `v1-kbuild-gzip-n.patch`, `v1-x1600-cpufreq.patch` and module `v1_cpufreq` (`kernel/modules/`) | this repo | GPL-2.0-only | this repo | `funeos-kernel-<tree hash>.tar.gz` |
| Linux commit `9564a8cf422d`, backported as `v1-kbuild-pound.patch` | `9564a8cf422d` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=9564a8cf422d | `funeos-kernel-<tree hash>.tar.gz` |
| CellWise and Rockchip CW2015 driver (SDK `drivers/power/cw2015_battery.c`, `include/linux/power/cw2015_battery.h`), which module `cw2015` comes from through hiby-custom-kernel (set `gauge`) | 4.4.94 | GPL-2.0-only | the Ingenic SDK above | `funeos-kernel-<tree hash>.tar.gz` |
| `hbc3000.fw` (HBC3000 FPGA configuration, `kernel/hbc3000/`, built by `kernel/hbc3000/build.sh` with yowasp-yosys 0.71.0.0.post1285, yowasp-nextpnr-himbaechel-gowin 0.11.1.89.post871.dev0 and apycula 0.35) | this repo | GPL-3.0-or-later | this repo | `funeos-kernel-<tree hash>.tar.gz` |

`kernel/build.sh source DIR` writes both tarballs (`gzip -n`, fixed tar order and times) and prints their sha256;
each release with a V1 kernel attaches them. `kernel/COPYING` is the kernel's GPL-2.0 text.

## HiBy R1 Kernel (`r1.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Ingenic X1600 SDK v6.0 (`xImage`), the same build as the V1 kernel | 4.4.94 | GPL-2.0-only | ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/ (user `ingenic_public`, password `BFdg2f9B12`) | `ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz` (the SDK `kernel/kernel-4.4.94` tree) |
| hiby-custom-kernel patches 0001 to 0018, `compare.py`, module `soc_msc` with changes (set `msc`, not in the default) | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` (`kernel/` with `kernel/boards/r1/`, and `kernel/dts/`; the stock R1 device tree is the V1 one) |
| `Containerfile` (the kernel build environment) | unpinned | GPL-2.0 (repository LICENSE) | https://github.com/MatthewBriggs/hiby-r1-linux-kernel-compiling | `funeos-kernel-<tree hash>.tar.gz` |
| hiby-custom-kernel modules, with changes: `soc_fb`; `soc_aic`; `codec_cs43131` and `x1600_hiby_r1_sound_card` in `kernel/boards/r1/modules/` (set `codec`); `sa_earpods_adc` (set `remote`); `sa_sound_switch` (set `remote`); `keyboard_adc_multifunc`, one source with the R3 Pro II `keyboard_adc` (set `keys`); `cw2015` (set `gauge`); `cst8xx_touch`, one source with the V1 build (set `touch`) | unpinned | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel (a later copy of the original repository) | `funeos-kernel-<tree hash>.tar.gz` |
| funeOS kernel patches 0019 to 0024, `v1-kbuild-gzip-n.patch`, `v1-x1600-cpufreq.patch` and module `v1_cpufreq` (`kernel/modules/`; set `cpufreq` not in the R1 default) | this repo | GPL-2.0-only | this repo | `funeos-kernel-<tree hash>.tar.gz` |
| Linux commit `9564a8cf422d`, backported as `v1-kbuild-pound.patch` | `9564a8cf422d` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=9564a8cf422d | `funeos-kernel-<tree hash>.tar.gz` |
| CellWise and Rockchip CW2015 driver (SDK `drivers/power/cw2015_battery.c`, `include/linux/power/cw2015_battery.h`), which module `cw2015` comes from through hiby-custom-kernel (set `gauge`) | 4.4.94 | GPL-2.0-only | the Ingenic SDK above | `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800 driver, modules `aic8800_bsp`, `aic8800_btlpm` and `aic8800_fdrv` from `src/SDIO/driver_fw/driver/aic8800` (AICSemi release `2026_0123_5f7be68d`) with `kernel/boards/r1/aic8800/0001-ingenic-r1.patch` and `0002-x1600-build.patch` (set `radio`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | GPL-2 for `src/*` (the archive's `debian/copyright`); the modules declare `MODULE_LICENSE("GPL")` | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` (sha256 `69200aa0bf268e480af6f6ba4fa472f5bf6869341062c32b627c8cd6f64f88b4`), `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800D80 firmware in `/lib/firmware/aic8800D80/`, the files of `kernel/boards/r1/aic8800/firmware.txt` from `src/SDIO/driver_fw/fw/aic8800D80` (AICSemi release `2026_0123_5f7be68d`, set `radio`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | no license text of its own (the archive's `debian/copyright` lists `src/*` under GPL-2) | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` |

`kernel/build.sh source DIR` writes the same two tarballs and copies the AIC8800 archive; each release with an R1 image
attaches all three.

## Overlay Files

| File | Derived from | License |
|---|---|---|
| `/etc/funeos-bt/system.conf` | dbus 1.16.2 `bus/system.conf.in` | AFL-2.1 or GPL-2.0-or-later |
| `/etc/funeos-bt/system.d/bluetooth.conf` | BlueZ 5.87 `src/bluetooth.conf` | GPL-2.0-or-later |
| `/etc/funeos-bt/main.conf.in` | BlueZ 5.87 `src/main.conf` | GPL-2.0-or-later |
| `/etc/funeos-bt/system.d/org.bluealsa.conf` | bluez-alsa 5.0.0 `src/bluealsa.conf.in` | MIT |
| `/usr/share/alsa/` (TempoTec V1 and HiBy R1) | alsa-lib 1.2.16.1 `src/conf/`, as its `make install` writes it | LGPL-2.1-or-later |
| `/etc/inittab` (TempoTec V1 and HiBy R1) | Buildroot 2020.02.1 `package/busybox/inittab` (Copyright (C) 2001 Erik Andersen), through the stock V1 `/etc/inittab` | GPL-2.0-or-later |
| `/etc/mdev.conf` (TempoTec V1 and HiBy R1) | Buildroot 2020.02.1 `package/busybox/mdev.conf`, through the stock V1 `/etc/mdev.conf` | GPL-2.0-or-later |
| `/usr/libexec/funeos-wifi/udhcpc.script` (TempoTec V1 and HiBy R1) | Buildroot 2020.02.1 `package/busybox/udhcpc.script`, the stock V1 `/usr/share/udhcpc/default.script` | GPL-2.0-or-later |
| `/etc/mke2fs.conf` (Sony NW-A105) | e2fsprogs 1.47.1 `misc/mke2fs.conf.in`, its `[defaults]` and the `ext4` type only, without `orphan_file` | GPL-2.0-only |

## CA Certificates (TempoTec V1, HiBy R1 and Sony NW-A105)

| Data | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Mozilla root certificates (`/usr/share/funeos/ca.der`, `ca.idx`), as extracted by curl | `cacert-2026-10-20.pem` (118 roots) | MPL-2.0 | https://curl.se/docs/caextract.html | `cacert-2026-10-20.pem` |

`build/lib/cacerts.sh` writes the two files from it (the roots as DER, a subject index).

## Fonts

| Font | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Selawik (`/usr/share/funeos/fonts`) | 1.01 | OFL-1.1 | https://github.com/microsoft/Selawik | `OFL.txt` installed next to the faces |
| Noto Sans Arabic (`/usr/share/funeos/fonts`, TempoTec V1, HiBy R1 and Sony NW-A105) | 2.013 | OFL-1.1 | https://github.com/notofonts/arabic | `NotoSansArabic-OFL.txt` installed next to the faces |
| Noto Sans Hebrew (`/usr/share/funeos/fonts`, TempoTec V1, HiBy R1 and Sony NW-A105) | 3.001 | OFL-1.1 | https://github.com/notofonts/hebrew | `NotoSansHebrew-OFL.txt` installed next to the faces |
| Noto Serif JP Regular, subset (`/usr/share/funeos/fonts`, TempoTec V1, HiBy R1 and Sony NW-A105) | 2.003 (noto-cjk `Serif2.003`), cut by fontTools 4.63.0 to `player/gfx/fontserif.txt` | OFL-1.1 | https://github.com/notofonts/noto-cjk | `NotoSerifJP-OFL.txt` installed next to the face |
| Noto Sans S Chinese DemiLight (`/usr/resource/fonts/default.otf`: on the Sony NW-A105 the fetched `NotoSansHans-DemiLight.otf`, on the TempoTec V1, HiBy R1 and Hidizs AP80 the stock file, byte equal) | 1.000, noto-cjk `a384263c` | Apache-2.0 | https://github.com/googlefonts/noto-cjk | `noto-cjk-a384263c-LICENSE` |
| NanumGothic Bold (`/usr/resource/fonts/Korean.ttf`: on the Sony NW-A105 `NanumGothicBold.ttf` from Debian fonts-nanum 20140930-1, on the TempoTec V1, HiBy R1 and Hidizs AP80 the stock file) | 3.020 | OFL-1.1 | https://sources.debian.org/src/fonts-nanum/20140930-1/ | `fonts-nanum-20140930-1-copyright` |
| CS ChatThaiUI (`/usr/resource/fonts/Thai.ttf`, the stock file, TempoTec V1 and HiBy R1; funeOS does not load it) | v1 | CC-BY-4.0 | http://boonuni.org | not attached (the stock file, unchanged) |

Copyright 2015, Microsoft Corporation (www.microsoft.com), with Reserved Font Name Selawik.

Noto Sans Arabic: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/arabic).
Noto Sans Hebrew: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/hebrew).
Noto Serif JP: Copyright © 2017-2024 Adobe (http://www.adobe.com/).

Noto Sans CJK: Copyright © 2014 Adobe Systems Incorporated.

NanumGothic Bold, the stock file: Copyright 2011 NHN Corporation. Font designed by Sandoll Communications Inc.

CS ChatThaiUI: Copyright (c) 2014 by Chanok Samiti (http://boonuni.org), under CC BY 4.0
(https://creativecommons.org/licenses/by/4.0/).

Copyright (c) 2010, NAVER Corporation (http://www.nhncorp.com), with Reserved Font Name Nanum, Naver Nanum, NanumGothic,
Naver NanumGothic, NanumMyeongjo, Naver NanumMyeongjo, NanumBrush, Naver NanumBrush, NanumPen, Naver NanumPen, Naver
NanumGothicEco, NanumGothicEco, Naver NanumMyeongjoEco, NanumMyeongjoEco, Naver NanumGothicLight, NanumGothicLight,
NanumBarunGothic, Naver NanumBarunGothic.

## Copyright Notices

- FDK AAC: © Copyright 1995 - 2018 Fraunhofer-Gesellschaft zur Förderung der angewandten Forschung e.V.
  All rights reserved.
- ALAC: Copyright (c) 2011 Apple Inc. All rights reserved.
- libogg, Tremor: Copyright (c) 2002, Xiph.org Foundation.
- Opus: Copyright 2001-2023 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin, Timothy B. Terriberry, CSIRO, Gregory
  Maxwell, Mark Borgerding, Erik de Castro Lopo, Mozilla, Amazon.
- opusfile: Copyright (c) 1994-2013 Xiph.Org Foundation and contributors.
- tinyalsa: Copyright 2011, The Android Open Source Project.
- libjpeg-turbo: Copyright (C)2009-2023 D. R. Commander. All Rights Reserved. Copyright (C)2015 Viktor Szathmáry.
  All Rights Reserved. This software is based in part on the work of the Independent JPEG Group (copyright (C)
  1991-2020, Thomas G. Lane, Guido Vollbeding).
- libspng: Copyright (c) 2018-2023, Randy <randy408@protonmail.com>. All rights reserved.
- zlib: (C) 1995-2024 Jean-loup Gailly and Mark Adler.
- dr_libs: Copyright 2023 David Reid.
- stb_truetype: Copyright (c) 2017 Sean Barrett.
- GNU FriBidi: Copyright (C) 2004 Sharif FarsiWeb, Inc., Copyright (C) 2001, 2002, 2004, 2005 Behdad Esfahbod,
  Copyright (C) 1999, 2000, 2017, 2018, 2019 Dov Grobgeld.
- HarfBuzz: Copyright © 2010-2022 Google, Inc., and the other holders its `COPYING` lists (in `harfbuzz.txt`).
- HarfBuzz USE data (`src/ms-use/`): Copyright (c) Microsoft Corporation.
- Unicode data in the FriBidi tables (`lib/*.tab.i`, from the Unicode 16.0.0 character database) and the HarfBuzz
  tables generated from Unicode data (for example `src/hb-ucd-table.hh`, `src/hb-ot-shaper-arabic-table.hh`,
  `src/hb-ot-shaper-use-table.hh`): Copyright © 1991-2026 Unicode, Inc., under the Unicode License v3 (in
  `unicode.txt`).
- QR Code generator: Copyright (c) Project Nayuki.
- bs2b: Copyright (c) 2005 Boris Mikhaylov.
- musl: Copyright © 2005-2020 Rich Felker, et al.
- bluez-alsa: Copyright (c) 2016-2025 BlueALSA developers.
- PCRE2: Copyright (c) 1997-2007 University of Cambridge, Copyright (c) 2007-2024 Philip Hazel, Copyright (c)
  2010-2024 Zoltan Herczeg, Copyright (c) 2009-2024 Zoltan Herczeg (SLJIT).
- libffi: Copyright (c) 1996-2026 Anthony Green, Red Hat, Inc and others.
- libldac: Copyright (C) 2003 - 2017 Sony Corporation.
- libldac decoder: Copyright (C) 2003 - 2021 Sony Corporation.
- ldacBT: Copyright 2018-2019 Huang-Huang Bao.
- uMTP-Responder: Copyright (c) 2018 - 2025 Viveris Technologies.
- Mbed TLS: Copyright The Mbed TLS Contributors.
- android-tools adbd and libcutils: Copyright 2006-2012, The Android Open Source Project, Copyright 2006, Brian
  Swetland <swetland@frotz.net>.
- libmincrypt: Copyright 2008, The Android Open Source Project.
- wpa_supplicant: Copyright (c) 2002-2026, Jouni Malinen <j@w1.fi> and contributors. All Rights Reserved.
- Expat: Copyright (c) 1998-2000 Thai Open Source Software Center Ltd and Clark Cooper, Copyright (c) 2001-2025 Expat
  maintainers.
- ncurses: Copyright 2018-2024,2025 Thomas E. Dickey, Copyright 1998-2017,2018 Free Software Foundation, Inc.
- AIC8800 driver: Copyright (C) AICSemi 2018-2020, Copyright (C) RivieraWaves 2012-2019, and the other holders its
  sources name.

License texts in `/usr/share/doc/funeos/licenses/`:

| File | Component |
|---|---|
| `musl.txt` | musl `COPYRIGHT` |
| `libjpeg-turbo.txt`, `libjpeg-turbo-ijg.txt` | libjpeg-turbo `LICENSE.md`, `README.ijg` |
| `libspng.txt` | libspng `LICENSE` |
| `zlib.txt` | zlib `LICENSE` |
| `bs2b.txt` | libbs2b `COPYING` |
| `qrcodegen.txt` | the license comment at the top of `qrcodegen.h` |
| `stb_truetype.txt`, `dr_libs.txt` | the license section at the end of `stb_truetype.h` and `dr_flac.h` |
| `fribidi.txt` | GNU FriBidi `COPYING` (LGPL-2.1) |
| `harfbuzz.txt` | HarfBuzz `COPYING` (Old MIT), then `src/ms-use/COPYING` (MIT) |
| `unicode.txt` | the Unicode License v3, the first section of ICU `LICENSE` at `release-79.1` (`ddc6b669`), for the Unicode data in the FriBidi and HarfBuzz tables |
| `libmad.txt` | libmad `COPYING` (GPL-2.0) |
| `libdemac.txt` | Rockbox `COPYING` (GPL-2.0) |
| `fdk-aac.txt` | FDK AAC `NOTICE` |
| `alac.txt` | ALAC `LICENSE` (Apache-2.0) |
| `libogg.txt`, `tremor.txt`, `opus.txt`, `opusfile.txt` | their `COPYING` |
| `tinyalsa.txt` | tinyalsa `NOTICE` |
| `bluez.txt`, `bluez-lgpl.txt` | BlueZ `COPYING` (GPL-2.0), `COPYING.LIB` (LGPL-2.1) |
| `bluez-alsa.txt` | bluez-alsa `LICENSE` |
| `alsa-lib.txt`, `alsa-utils.txt` | alsa-lib `COPYING` (LGPL-2.1), alsa-utils `COPYING` (GPL-2.0, V1 and R1) |
| `dbus.txt` | dbus `COPYING` (AFL-2.1 and GPL-2.0) |
| `glib.txt` | GLib `COPYING` (LGPL-2.1) |
| `pcre2.txt` | PCRE2 `LICENCE.md` |
| `libffi.txt` | libffi `LICENSE` |
| `sbc.txt` | SBC `COPYING.LIB` (LGPL-2.1) |
| `libopenaptx.txt`, `libopenaptx-readme.txt` | libopenaptx `COPYING` (GPL-3.0), `README` |
| `ldacBT.txt` | ldacBT `LICENSE` (Apache-2.0) |
| `libldac.txt`, `libldac-notice.txt` | libldac `LICENSE` (Apache-2.0), `NOTICE` |
| `libldac-dec.txt`, `libldac-dec-notice.txt` | external_libldac `LICENSE` (Apache-2.0), `NOTICE` |
| `umtprd.txt` | uMTP-Responder `LICENSE` (GPL-3.0) |
| `mbedtls.txt` | Mbed TLS `LICENSE` (Apache-2.0) |
| `mtd-utils.txt` | mtd-utils `COPYING` (GPL-2.0) |
| `busybox.txt` | BusyBox `LICENSE` (GPL-2.0) |
| `linux.txt` | Linux `COPYING` (GPL-2.0), for the kernel, its modules and the AIC8800 modules (V1 and R1) |
| `android-tools.txt`, `mincrypt.txt` | android-tools `debian/copyright` (Apache-2.0), libmincrypt `NOTICE` (V1, R1 and NW-A105) |
| `e2fsprogs.txt` | e2fsprogs `NOTICE` (GPL-2.0, NW-A105) |
| `wpa_supplicant.txt`, `libnl.txt` | the license section of wpa_supplicant `README`, libnl `COPYING` (LGPL-2.1, NW-A105) |
| `expat.txt`, `readline.txt`, `ncurses.txt` | Expat `COPYING`, Readline `COPYING` (GPL-3.0), ncurses `COPYING` (NW-A105) |
| `ca-certificates.txt` | the MPL-2.0 text (https://www.mozilla.org/media/MPL/2.0/index.txt, V1, R1 and NW-A105) |
| `noto-cjk.txt` | noto-cjk `LICENSE` (Apache-2.0) |
| `nanum.txt` | fonts-nanum `debian/copyright` (OFL-1.1) |
| `chatthai.txt` | the CS ChatThaiUI copyright line and SPDX license-list-data `CC-BY-4.0.txt` (CC BY 4.0) |

## Patents

The FDK AAC license grants no patent rights. AAC decoding in `funeos` and AAC in `bluealsad` may need a patent
license where AAC patents apply.

## Known License Conflicts

The release ships as built:
- The AP80 image keeps HiBy's stock 3.10 kernel and rootfs (the part a funeOS boot runs, the fonts `default.otf` and
  `Korean.ttf` included); their source comes from HiBy.
- The TempoTec V1 `.upt` carries a kernel built here from the Ingenic SDK. It loads the stock binary modules in
  `/module_driver` that no set replaces (`license=GPL` in their modinfo, no source published) and carries the stock
  rootfs less `build/v1/stock.delete`: glibc and the rest of the stock userland, the Wi-Fi and Bluetooth chip firmware
  and the fonts. An image with the `audio-core` set (the default) also carries `hbc3000.fw`, built here from
  `kernel/hbc3000/`.
- The HiBy R1 `.upt` carries the kernel built here. It loads the stock binary modules in `/module_driver` that no set
  replaces (`license` GPL, GPL v2, or GPL and additional rights for `cywdhd` in their modinfo, no source published)
  and carries the stock rootfs less `build/r1/stock.delete`, with the same parts as the V1. An image with the `radio`
  set (the default) also carries the AIC8800D80 firmware in `/lib/firmware/aic8800D80/`, from
  `src/SDIO/driver_fw/fw/aic8800D80` of the AIC8800 archive, with no license text. By md5 each of its 7 files equals a
  stock R1 v2.0 file in `/lib/firmware/aic8800d40_sdio_fw/`: `fw_adid_8800d80_u02.bin`, `fw_patch_8800d80_u02.bin`,
  `fw_patch_8800d80_u02_ext0.bin`, `fw_patch_table_8800d80_u02.bin` and `aic_userconfig_8800d80.txt` the stock file
  of the same name, `fmacfw_8800d80_u02.bin` and `fmacfw_8800d80_h_u02.bin` stock's `fmacfw_8800d80_u02_ipc.bin` and
  `fmacfw_8800d80_h_u02_ipc.bin`. Stock's own `fmacfw_8800d80_u02.bin` and `fmacfw_8800d80_h_u02.bin` differ.
- `funeos` links libmad and libdemac (GPL-2.0-or-later) together with FDK AAC.
- The `pb` `funeos` links libmad, libdemac and FDK AAC together. No Blockie image ships it; one that does carries the
  source of every source asset this file names for the `pb` link under `/usr/share/blockie/sources/funeos`.
- `bluealsad` links libbluetooth (GPL-2.0-or-later) and libopenaptx (GPL-3.0-or-later) together with FDK AAC.
- libopenaptx's README adds use restrictions beyond GPL-3.0-or-later; `bluealsad` ships with it as built.

The permission in LICENSE covers only funeOS's own code.
