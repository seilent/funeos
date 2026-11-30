# Third Party Components

funeOS's own code is GPL-3.0-or-later, with the additional permission in [LICENSE](LICENSE). That permission covers
funeOS's own code, nothing more. Each image carries the license texts of its components in
`/usr/share/doc/funeos/licenses/`.

## funeos (`/usr/bin/funeos`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| libmad, patched (Debian `md_size.diff`, `length-check.patch`) | 0.15.1b | GPL-2.0-or-later | https://deb.debian.org/debian/pool/main/libm/libmad/ | `libmad-0.15.1b.tar.gz` (Debian `libmad_0.15.1b.orig.tar.gz`), `libmad_0.15.1b-11.debian.tar.xz` |
| libdemac (Rockbox), patched (`player/audio/build.sh`) | `a6b7321d` | GPL-2.0-or-later | https://github.com/Rockbox/rockbox/tree/a6b7321d9f8b2ec4d4b810391d5eb377b25d850d/lib/rbcodec/codecs/demac/libdemac | `libdemac-a6b7321d.tar.gz` (the 21 files `player/audio/build.sh` pins) |
| FDK AAC | 2.0.3 | Software License for The Fraunhofer FDK AAC Codec Library for Android | https://github.com/mstorsjo/fdk-aac | `fdk-aac-2.0.3.tar.gz` |
| ALAC, patched (`player/audio/build.sh`) | `c38887c5` | Apache-2.0 | https://github.com/macosforge/alac | `alac-c38887c5c5e64a4b31108733bd79ca9b2496d987.tar.gz` |
| libogg | 1.3.5 | BSD-3-Clause | https://xiph.org/ogg/ | `libogg-1.3.5.tar.gz` |
| Tremor, patched (`player/audio/patches/`) | `820fb323` | BSD-3-Clause | https://gitlab.xiph.org/xiph/tremor | `tremor-820fb3237ea81af44c9cc468c8b4e20128e3e5ad.tar.gz` |
| Opus | 1.5.2 | BSD-3-Clause | https://opus-codec.org/ | `opus-1.5.2.tar.gz` |
| opusfile | 0.12 | BSD-3-Clause | https://opus-codec.org/ | `opusfile-0.12.tar.gz` |
| tinyalsa, patched (`player/audio/build.sh`) | 2.0.0 | BSD-3-Clause | https://github.com/tinyalsa/tinyalsa | `tinyalsa-2.0.0.tar.gz` |
| libjpeg-turbo | 2.1.5.1 | IJG and BSD-3-Clause | https://github.com/libjpeg-turbo/libjpeg-turbo | `libjpeg-turbo-2.1.5.1.tar.gz` |
| libspng | 0.7.4 | BSD-2-Clause | https://github.com/randy408/libspng | `libspng-0.7.4.tar.gz` |
| zlib | 1.3.1 | Zlib | https://zlib.net/ | `zlib-1.3.1.tar.gz` |
| dr_flac, dr_wav (dr_libs) | `dfe83776` | Unlicense or MIT-0 | https://github.com/mackron/dr_libs | `dr_flac.h`, `dr_wav.h` |
| stb_truetype | `6e9f34d5` | MIT or Unlicense | https://github.com/nothings/stb | `stb_truetype.h` |
| GNU FriBidi | 1.0.16 | LGPL-2.1-or-later | https://github.com/fribidi/fribidi | `fribidi-1.0.16.tar.xz` (sha256 `1b1cde5b235d40479e91be2f0e88a309e3214c8ab470ec8a2744d82a5a9ea05c`) |
| HarfBuzz | 14.3.0 | Old MIT; USE data in `src/ms-use/` MIT | https://github.com/harfbuzz/harfbuzz | `harfbuzz-14.3.0.tar.xz` (sha256 `16070d77cfc4ba1f1e7327e83bf9b3f55898081cabdb94e56a33e04fc8874eae`) |
| QR Code generator (C) | 1.8.0 (`720f62bd`) | MIT | https://github.com/nayuki/QR-Code-generator | `qrcodegen.c`, `qrcodegen.h` |
| bs2b filter, ported | 3.1.0 | MIT | https://sourceforge.net/projects/bs2b/ | `libbs2b-3.1.0.tar.gz` |
| libdbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| Mbed TLS, custom config (`player/net/funeos_net_mbedtls.h`, `player/sig/mbedtls_sig_config.h`) | 3.6.7 | Apache-2.0 or GPL-2.0-or-later, used under Apache-2.0 | https://github.com/Mbed-TLS/mbedtls | `mbedtls-3.6.7.tar.bz2` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libstdc++, libgcc, libgcc_eh | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |

## bluetoothd (`/usr/libexec/funeos-bt/bluetoothd`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| BlueZ daemon and internal libraries, patched (`player/bt/bluez/`) | 5.87 | GPL-2.0-or-later and LGPL-2.1-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| GLib | 2.88.4 | LGPL-2.1-or-later | https://gitlab.gnome.org/GNOME/glib | `glib-2.88.4.tar.xz` |
| libdbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## bluealsad (`/usr/libexec/funeos-bt/bluealsad`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| bluez-alsa, patched (`player/bt/build.sh`, `player/bt/patches/`) | 5.0.0 | MIT | https://github.com/arkq/bluez-alsa | `bluez-alsa-5.0.0.tar.gz` |
| libbluetooth (BlueZ) | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| GLib | 2.88.4 | LGPL-2.1-or-later | https://gitlab.gnome.org/GNOME/glib | `glib-2.88.4.tar.xz` |
| PCRE2 | 10.49 | BSD-3-Clause with the PCRE2 exception | https://github.com/PCRE2Project/pcre2 | `pcre2-10.49.tar.bz2` |
| libffi | 3.8.0 | MIT | https://github.com/libffi/libffi | `libffi-3.8.0.tar.gz` |
| SBC | 2.2 | LGPL-2.1-or-later | https://www.kernel.org/pub/linux/bluetooth/ | `sbc-2.2.tar.xz` |
| libopenaptx | 0.2.1 | GPL-3.0-or-later | https://github.com/pali/libopenaptx | `libopenaptx-0.2.1.tar.gz` |
| ldacBT | `6579bd58` | Apache-2.0 | https://github.com/EHfive/ldacBT | `ldacBT-6579bd58.tar.gz` (`git archive`, `gzip -n`, sha256 `167adbc52c0f6df4f70133861fa5e487a4416f00e8fae5934a1b2911af8bb116`) |
| libldac | `82b6a1ab` | Apache-2.0 | https://android.googlesource.com/platform/external/libldac | `libldac-82b6a1ab.tar.gz` (`git archive`, `gzip -n`, sha256 `e27e0b593f40a74a3c42f68ed6109cc09c958c8f52c6628c4623cf2bdbe1fbf8`) |
| libldac decoder (open-vela) | `6e0474c9` | Apache-2.0 | https://github.com/open-vela/external_libldac | `external_libldac-6e0474c9.tar.gz` (`git archive`, `gzip -n`, sha256 `77eb5898b16d9581caa16abe9516d56b82df2a0b41a87237f4303e709b1b7c09`) |
| FDK AAC | 2.0.3 | Software License for The Fraunhofer FDK AAC Codec Library for Android | https://github.com/mstorsjo/fdk-aac | `fdk-aac-2.0.3.tar.gz` |
| zlib | 1.3.1 | Zlib | https://zlib.net/ | `zlib-1.3.1.tar.gz` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## amixer (`/usr/bin/amixer`, TempoTec V1 and HiBy R1)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| alsa-utils, `amixer` only | 1.2.16 | GPL-2.0-or-later | https://www.alsa-project.org/ | `alsa-utils-1.2.16.tar.bz2` (built by `player/bt/build.sh`) |
| alsa-lib, static | 1.2.16.1 | LGPL-2.1-or-later | https://www.alsa-project.org/ | `alsa-lib-1.2.16.1.tar.bz2` (built by `player/bt/build.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## btattach (`/usr/libexec/funeos-bt/btattach`, HiBy R1)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| BlueZ tools, `btattach` only | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` (built by `player/bt/build.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## umtprd (`/usr/bin/umtprd`, TempoTec V1, HiBy R1 and Sony NW-A105)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| uMTP-Responder, patched (`player/mtp/patches/`) | 1.8.1 | GPL-3.0-or-later | https://github.com/viveris/uMTP-Responder | `umtprd-1.8.1-funeos-src.tar.gz` (the upstream `umtprd-1.8.1.tar.gz`, the patches, `player/mtp/build.sh`, `player/objects.sh` and `player/jobs.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

An image with a rebuilt `umtprd` installs from the V1 and R1 recovery after its unsigned image confirm.

## Static Tools (TempoTec V1 and HiBy R1)

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `flash_erase`, `nandwrite`, `nanddump`, `ubiattach`, `ubimkvol`, `ubidetach` | mtd-utils | 2.3.1 | GPL-2.0-or-later | https://git.infradead.org/mtd-utils.git | `mtd-utils-2.3.1.tar.bz2` (built by `build/pkg/mtd-utils.sh` with `build/pkg/pkg.sh` and `player/objects.sh`) |
| `busybox` | BusyBox, custom config, patched | 1.31.1 | GPL-2.0-only | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh` with `build/pkg/busybox-x1600.config` and `build/pkg/pkg.sh`) |
| `adbd` | android-tools adbd, patched | 4.2.2+git20130218 | Apache-2.0; the Ubuntu `3ubuntu41` patches GPL-2.0-or-later | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (the Buildroot patches are fetched by `build/pkg/adbd/build.sh` from Buildroot 2026.08 `package/android-tools/`; the script and `build/pkg/adbd/patches/` are in this repo) |
| `adbd` | libmincrypt | `android-4.2.2_r1` | BSD-3-Clause | https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt | `rsa.c`, `rsa_e_3.c`, `rsa_e_f4.c`, `sha.c`, `NOTICE` |
| all | musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| all | libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## Sony NW-A105 Tools

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `busybox` | BusyBox, custom config, patched | 1.31.1 | GPL-2.0-only | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh a64`) |
| `adbd` | android-tools adbd, patched | 4.2.2+git20130218 | Apache-2.0; the Ubuntu `3ubuntu41` patches GPL-2.0-or-later | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (the Buildroot patches are fetched by `build/pkg/adbd/build.sh` from Buildroot 2026.08 `package/android-tools/`; the script and `build/pkg/adbd/patches/` are in this repo) |
| `adbd` | libmincrypt | `android-4.2.2_r1` | BSD-3-Clause | https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt | `rsa.c`, `rsa_e_3.c`, `rsa_e_f4.c`, `sha.c`, `NOTICE` |
| `e2fsck`, `mke2fs` | e2fsprogs | 1.47.1 | GPL-2.0-only; `lib/ext2fs`, `lib/e2p` LGPL-2.0-only; `lib/uuid` BSD-3-Clause; `lib/et`, `lib/ss` MIT | https://e2fsprogs.sourceforge.net/ | `e2fsprogs-1.47.1.tar.xz` (built by `build/pkg/e2fsprogs.sh`) |
| `wpa_supplicant` | wpa_supplicant, custom config | 2.12 | BSD-3-Clause | https://w1.fi/wpa_supplicant/ | `wpa_supplicant-2.12.tar.gz` (built by `build/pkg/wpa_supplicant.sh` with `FUNEOS_PKG_ARCH=a64`) |
| `wpa_supplicant` | libnl | 3.12.0 | LGPL-2.1-only | https://github.com/thom311/libnl | `libnl-3.12.0.tar.gz` (built by `build/pkg/libnl.sh`) |
| `btattach`, `btmgmt` | BlueZ tools | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| `btmgmt` | GNU Readline | 8.3 | GPL-3.0-or-later | https://tiswww.case.edu/php/chet/readline/rltop.html | `readline-8.3.tar.gz` |
| `btmgmt` | ncurses | 6.6 | X11-distribute-modifications-variant | https://invisible-island.net/ncurses/ | `ncurses-6.6.tar.gz` |
| `dbus-daemon` | dbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| `dbus-daemon` | Expat | 2.9.0 | MIT | https://libexpat.github.io/ | `expat-2.9.0.tar.xz` |
| all | musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| all | libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## Installer (`funeos-install`, `funeos-install.exe`)

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `funeos-install`, `funeos-install.exe` | libusb | 1.0.30 | LGPL-2.1-or-later | https://github.com/libusb/libusb | `libusb-1.0.30.tar.bz2` |
| `funeos-install.exe` | libwdi, patched (`installer/patches/`) | 1.5.1 | LGPL-3.0-or-later | https://github.com/pbatard/libwdi | `libwdi-1.5.1.tar.gz` |
| `funeos-install`, `funeos-install.exe` | Mbed TLS, custom config (`installer/core/installer_mbedtls.h`) | 3.6.7 | Apache-2.0 or GPL-2.0-or-later, used under Apache-2.0 | https://github.com/Mbed-TLS/mbedtls | `mbedtls-3.6.7.tar.bz2` |
| `funeos-install` | musl | 1.2.6 | MIT | https://musl.libc.org/ | not attached |
| `funeos-install` | libstdc++, libgcc, libgcc_eh | GCC 15.2.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |
| `funeos-install.exe` | mingw-w64 runtime (UCRT) | 14.0.0 | ZPL-2.1, parts public domain or BSD style | https://www.mingw-w64.org/ | not attached |
| `funeos-install.exe` | winpthreads (mingw-w64) | 14.0.0 | MIT, `pthread.h` BSD-3-Clause, parts public domain | https://www.mingw-w64.org/ | not attached |
| `funeos-install.exe` | libstdc++, libgcc, libgcc_eh | GCC 16.2.0 (mingw-w64-gcc) | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |

## TempoTec V1 Kernel (`v1.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Ingenic X1600 SDK v6.0 (`xImage`) | 4.4.94 | GPL-2.0-only | ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/ (user `ingenic_public`) | `ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz` (the SDK `kernel/kernel-4.4.94` tree) |
| hiby-custom-kernel patches 0001 to 0018, `compare.py`, `soc_msc` (patched, off by default) | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` (`kernel/`: patches, configs, build scripts, and `kernel/dts/` with the device tree source the xImage was built from, decompiled from the stock V1 kernel) |
| `Containerfile` (kernel build environment) | unpinned | GPL-2.0 | https://github.com/MatthewBriggs/hiby-r1-linux-kernel-compiling | `funeos-kernel-<tree hash>.tar.gz` |
| hiby-custom-kernel modules, patched: `soc_fb`, `sa_sound_hbc3000`, `codec_cs43198_dual`, `x1600_tempotec_v1_sound_card`, `soc_aic`, `sa_earpods_adc`, `sa_sound_switch`, `keyboard_adc`, `leds_sgm31324_add`, `cw2015`, `cst8xx_touch` | unpinned | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` |
| funeOS kernel patches and module `v1_cpufreq` | this repo | GPL-2.0-only | this repo | `funeos-kernel-<tree hash>.tar.gz` |
| Linux commit, backported | `9564a8cf422d` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=9564a8cf422d | `funeos-kernel-<tree hash>.tar.gz` |
| CellWise and Rockchip CW2015 driver, the base of `cw2015` | 4.4.94 | GPL-2.0-only | Ingenic SDK | `funeos-kernel-<tree hash>.tar.gz` |
| `hbc3000.fw`, HBC3000 FPGA configuration (`kernel/hbc3000/`) | this repo | GPL-3.0-or-later | this repo | `funeos-kernel-<tree hash>.tar.gz` |

## HiBy R1 Kernel (`r1.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Ingenic X1600 SDK v6.0 (`xImage`, the V1 build) | 4.4.94 | GPL-2.0-only | ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/ (user `ingenic_public`) | `ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz` (the SDK `kernel/kernel-4.4.94` tree) |
| hiby-custom-kernel patches 0001 to 0018, `compare.py`, `soc_msc` (patched, off by default) | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` (`kernel/` with `kernel/boards/r1/`, and `kernel/dts/`; the stock R1 device tree is the V1 one) |
| `Containerfile` (kernel build environment) | unpinned | GPL-2.0 | https://github.com/MatthewBriggs/hiby-r1-linux-kernel-compiling | `funeos-kernel-<tree hash>.tar.gz` |
| hiby-custom-kernel modules, patched: `soc_fb`, `soc_aic`, `codec_cs43131`, `x1600_hiby_r1_sound_card`, `sa_earpods_adc`, `sa_sound_switch`, `keyboard_adc_multifunc`, `cw2015`, `cst8xx_touch` | unpinned | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` |
| funeOS kernel patches and module `v1_cpufreq` (the module off by default) | this repo | GPL-2.0-only | this repo | `funeos-kernel-<tree hash>.tar.gz` |
| Linux commit, backported | `9564a8cf422d` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=9564a8cf422d | `funeos-kernel-<tree hash>.tar.gz` |
| CellWise and Rockchip CW2015 driver, the base of `cw2015` | 4.4.94 | GPL-2.0-only | Ingenic SDK | `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800 driver (`aic8800_bsp`, `aic8800_btlpm`, `aic8800_fdrv`), patched (`kernel/boards/r1/aic8800/`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | GPL-2 (the archive's `debian/copyright`); the modules declare `MODULE_LICENSE("GPL")` | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` (sha256 `69200aa0bf268e480af6f6ba4fa472f5bf6869341062c32b627c8cd6f64f88b4`), `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800D80 firmware (`/lib/firmware/aic8800D80/`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | no license text; the archive's `debian/copyright` lists `src/*` as GPL-2 | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` |

## Overlay Files

| File | Derived from | License |
|---|---|---|
| `/etc/funeos-bt/system.conf` | dbus 1.16.2 `bus/system.conf.in` | AFL-2.1 or GPL-2.0-or-later |
| `/etc/funeos-bt/system.d/bluetooth.conf` | BlueZ 5.87 `src/bluetooth.conf` | GPL-2.0-or-later |
| `/etc/funeos-bt/main.conf.in` | BlueZ 5.87 `src/main.conf` | GPL-2.0-or-later |
| `/etc/funeos-bt/system.d/org.bluealsa.conf` | bluez-alsa 5.0.0 `src/bluealsa.conf.in` | MIT |
| `/usr/share/alsa/` (V1, R1) | alsa-lib 1.2.16.1 `src/conf/` | LGPL-2.1-or-later |
| `/etc/inittab` (V1, R1) | Buildroot 2020.02.1 `package/busybox/inittab` (Copyright (C) 2001 Erik Andersen) | GPL-2.0-or-later |
| `/etc/mdev.conf` (V1, R1) | Buildroot 2020.02.1 `package/busybox/mdev.conf` | GPL-2.0-or-later |
| `/usr/libexec/funeos-wifi/udhcpc.script` (V1, R1) | Buildroot 2020.02.1 `package/busybox/udhcpc.script` | GPL-2.0-or-later |
| `/etc/mke2fs.conf` (NW-A105) | e2fsprogs 1.47.1 `misc/mke2fs.conf.in`, trimmed | GPL-2.0-only |

## CA Certificates (TempoTec V1, HiBy R1 and Sony NW-A105)

| Data | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Mozilla root certificates (`/usr/share/funeos/ca.der`, `ca.idx`) | 2026-10-20, 118 roots | MPL-2.0 | https://curl.se/docs/caextract.html | `cacert-2026-10-20.pem` |

## Fonts

The faces are in `/usr/share/funeos/fonts` unless a row gives another path.

| Font | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Selawik | 1.01 | OFL-1.1 | https://github.com/microsoft/Selawik | `OFL.txt` installed next to the faces |
| Noto Sans Arabic (V1, R1, NW-A105) | 2.013 | OFL-1.1 | https://github.com/notofonts/arabic | `NotoSansArabic-OFL.txt` installed next to the faces |
| Noto Sans Hebrew (V1, R1, NW-A105) | 3.001 | OFL-1.1 | https://github.com/notofonts/hebrew | `NotoSansHebrew-OFL.txt` installed next to the faces |
| Noto Serif JP Regular, subset to `player/gfx/fontserif.txt` (V1, R1, NW-A105) | 2.003 | OFL-1.1 | https://github.com/notofonts/noto-cjk | `NotoSerifJP-OFL.txt` installed next to the face |
| Noto Sans S Chinese DemiLight (`/usr/resource/fonts/default.otf`; the stock file on the V1, R1 and AP80) | 1.000, noto-cjk `a384263c` | Apache-2.0 | https://github.com/googlefonts/noto-cjk | `noto-cjk-a384263c-LICENSE` |
| NanumGothic Bold (`/usr/resource/fonts/Korean.ttf`; Debian fonts-nanum 20140930-1 on the NW-A105, the stock file on the V1, R1 and AP80) | 3.020 | OFL-1.1 | https://sources.debian.org/src/fonts-nanum/20140930-1/ | `fonts-nanum-20140930-1-copyright` |
| CS ChatThaiUI (`/usr/resource/fonts/Thai.ttf`; the stock file on the V1 and R1, not loaded) | v1 | CC-BY-4.0 | http://boonuni.org | not attached (the stock file, unchanged) |

- Copyright 2015, Microsoft Corporation (www.microsoft.com), with Reserved Font Name Selawik.
- Noto Sans Arabic: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/arabic).
- Noto Sans Hebrew: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/hebrew).
- Noto Serif JP: Copyright © 2017-2024 Adobe (http://www.adobe.com/).
- Noto Sans CJK: Copyright © 2014 Adobe Systems Incorporated.
- NanumGothic Bold, the stock file: Copyright 2011 NHN Corporation. Font designed by Sandoll Communications Inc.
- CS ChatThaiUI: Copyright (c) 2014 by Chanok Samiti (http://boonuni.org), under CC BY 4.0
  (https://creativecommons.org/licenses/by/4.0/).
- Copyright (c) 2010, NAVER Corporation (http://www.nhncorp.com), with Reserved Font Name Nanum, Naver Nanum,
  NanumGothic, Naver NanumGothic, NanumMyeongjo, Naver NanumMyeongjo, NanumBrush, Naver NanumBrush, NanumPen, Naver
  NanumPen, Naver NanumGothicEco, NanumGothicEco, Naver NanumMyeongjoEco, NanumMyeongjoEco, Naver NanumGothicLight,
  NanumGothicLight, NanumBarunGothic, Naver NanumBarunGothic.

## pbrec (`/blockie/recovery/bin/pbrec`)

This is the Blockie recovery UI. The Selawik faces ship beside it in `fonts/`, with `OFL.txt` as well.

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| musl, static | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libstdc++, libgcc, libgcc_eh | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |
| GNU FriBidi, static | 1.0.16 | LGPL-2.1-or-later | https://github.com/fribidi/fribidi | `fribidi-1.0.16.tar.xz` (sha256 `1b1cde5b235d40479e91be2f0e88a309e3214c8ab470ec8a2744d82a5a9ea05c`) |
| HarfBuzz | 14.3.0 | Old MIT; USE data in `src/ms-use/` MIT | https://github.com/harfbuzz/harfbuzz | `harfbuzz-14.3.0.tar.xz` (sha256 `16070d77cfc4ba1f1e7327e83bf9b3f55898081cabdb94e56a33e04fc8874eae`) |
| stb_truetype | `6e9f34d5` | MIT or Unlicense | https://github.com/nothings/stb | `stb_truetype.h` |

## Stock Components

These parts of the images are not built here.

- V1 and R1: the stock binary kernel modules in `/module_driver`, glibc and the rest of the stock userland, the Wi-Fi
  and Bluetooth firmware, the stock fonts
- R1: the AIC8800D80 firmware from the AICSemi archive, with no license text
- AP80: HiBy's stock 3.10 kernel and rootfs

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

## License Texts

Each file in `/usr/share/doc/funeos/licenses/` is named after its component: `musl.txt`, `libjpeg-turbo.txt`,
`libjpeg-turbo-ijg.txt`, `libspng.txt`, `zlib.txt`, `bs2b.txt`, `qrcodegen.txt`, `stb_truetype.txt`, `dr_libs.txt`,
`fribidi.txt`, `harfbuzz.txt`, `unicode.txt`, `libmad.txt`, `libdemac.txt`, `fdk-aac.txt`, `alac.txt`, `libogg.txt`,
`tremor.txt`, `opus.txt`, `opusfile.txt`, `tinyalsa.txt`, `bluez.txt`, `bluez-lgpl.txt`, `bluez-alsa.txt`,
`alsa-lib.txt`, `alsa-utils.txt`, `dbus.txt`, `glib.txt`, `pcre2.txt`, `libffi.txt`, `sbc.txt`, `libopenaptx.txt`,
`libopenaptx-readme.txt`, `ldacBT.txt`, `libldac.txt`, `libldac-notice.txt`, `libldac-dec.txt`,
`libldac-dec-notice.txt`, `umtprd.txt`, `mbedtls.txt`, `mtd-utils.txt`, `busybox.txt`, `linux.txt`, `android-tools.txt`,
`mincrypt.txt`, `e2fsprogs.txt`, `wpa_supplicant.txt`, `libnl.txt`, `expat.txt`, `readline.txt`, `ncurses.txt`,
`ca-certificates.txt`, `noto-cjk.txt`, `nanum.txt`, `chatthai.txt`. `unicode.txt` covers the Unicode data in the
FriBidi and HarfBuzz tables. `linux.txt` covers the kernel, its modules and the AIC8800 modules.

## Patents

The FDK AAC license grants no patent rights. AAC in `funeos` and `bluealsad` may need a patent license where AAC
patents apply.
