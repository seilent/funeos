# Third Party Components

funeOS's own code is GPL-3.0-or-later, with the additional permission in [LICENSE](LICENSE). That permission covers
funeOS's own code, nothing more. Each image carries the license texts of its components in
`/usr/share/doc/funeos/licenses/`.

## funeos (`/usr/bin/funeos`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| libmad, patched (Debian `md_size.diff`, `length-check.patch`) | 0.15.1b | GPL-2.0-or-later | https://deb.debian.org/debian/pool/main/libm/libmad/ | `libmad-0.15.1b.tar.gz` (Debian `libmad_0.15.1b.orig.tar.gz`), `libmad_0.15.1b-11.debian.tar.xz` |
| FDK AAC | 2.0.3 | Software License for The Fraunhofer FDK AAC Codec Library for Android | https://github.com/mstorsjo/fdk-aac | `fdk-aac-2.0.3.tar.gz` |
| ALAC, patched (`player/audio/build.sh`) | `c38887c5` | Apache-2.0 | https://github.com/macosforge/alac | `alac-c38887c5c5e64a4b31108733bd79ca9b2496d987.tar.gz` |
| libogg | 1.3.5 | BSD-3-Clause | https://xiph.org/ogg/ | `libogg-1.3.5.tar.gz` |
| Tremor, patched (`player/audio/patches/`) | `820fb323` | BSD-3-Clause | https://gitlab.xiph.org/xiph/tremor | `tremor-820fb3237ea81af44c9cc468c8b4e20128e3e5ad.tar.gz` |
| Opus | 1.5.2 | BSD-3-Clause | https://opus-codec.org/ | `opus-1.5.2.tar.gz` |
| opusfile | 0.12 | BSD-3-Clause | https://opus-codec.org/ | `opusfile-0.12.tar.gz` |
| WavPack | 5.9.0 | BSD-3-Clause | https://github.com/dbry/WavPack | `wavpack-5.9.0.tar.xz` (sha256 `b5291bc4e6d69ebbd3da3800c5bf4a70f19bb92679b23e09b3b612c1e648d1ff`) |
| tinyalsa, patched (`player/audio/build.sh`) | 2.0.0 | BSD-3-Clause | https://github.com/tinyalsa/tinyalsa | `tinyalsa-2.0.0.tar.gz` |
| AudioReach graphservices, the GSL, ACDB, GPR, OSAL and utility libraries and the SPF API headers (HiBy M500) | `0f183f47` | BSD-3-Clause; the `gpr` and `spf` directories also carry an Apache-2.0 LICENSE file | https://github.com/Audioreach/audioreach-graphservices | `graphservices-0f183f475a0130f9318a5b022cac2489fa2162a2.tar.gz` (built by `build/m500/audioreach.sh`) |
| AudioReach graphmgr, AGM and its sound card parser (HiBy M500) | `220b3880` | BSD-3-Clause; `service/inc/agm_list.h` Apache-2.0 | https://github.com/Audioreach/audioreach-graphmgr | `graphmgr-220b3880b7fdc88f61ae9ffdad334e4de557720d.tar.gz` |
| AudioReach conf (HiBy M500) | `caf6f021` | BSD-3-Clause | https://github.com/Audioreach/audioreach-conf | `conf-caf6f02155926ce4ce65da887f41710e8ac47477.tar.gz` |
| AudioReach kernel, the `msm_audio.h` UAPI header only, two ioctl numbers changed (HiBy M500) | `08683c72` | GPL-2.0 WITH Linux-syscall-note | https://github.com/Audioreach/audioreach-kernel | `kernel-08683c726d2bb61e85c1e7b84f48207b64f802c7.tar.gz` |
| tinyalsa for AGM, its global names prefixed `fd_ar_` (HiBy M500) | `0310596b` | BSD-3-Clause | https://github.com/tinyalsa/tinyalsa | `tinyalsa-0310596b6a50ac413fb8bfaa66385c4f01e8debb.tar.gz` |
| Expat for AGM (HiBy M500) | `ae760097` | MIT; `lib/siphash.h` CC0-1.0 | https://github.com/libexpat/libexpat | `expat-ae760097b8f845ad9f169d509c249e4d5cccf176.tar.gz` |
| libjpeg-turbo | 2.1.5.1 | IJG and BSD-3-Clause | https://github.com/libjpeg-turbo/libjpeg-turbo | `libjpeg-turbo-2.1.5.1.tar.gz` |
| libspng | 0.7.4 | BSD-2-Clause | https://github.com/randy408/libspng | `libspng-0.7.4.tar.gz` |
| zlib | 1.3.1 | Zlib | https://zlib.net/ | `zlib-1.3.1.tar.gz` |
| dr_flac (dr_libs), patched (`player/audio/patches/`) | 0.13.4 (`806ee9ad`) | Unlicense or MIT-0 | https://github.com/mackron/dr_libs | `dr_flac.h` |
| dr_wav (dr_libs) | `dfe83776` | Unlicense or MIT-0 | https://github.com/mackron/dr_libs | `dr_wav.h` |
| stb_truetype, patched (`player/gfx/patches/`) | `6e9f34d5` | MIT or Unlicense | https://github.com/nothings/stb | `stb_truetype.h` |
| GNU FriBidi | 1.0.16 | LGPL-2.1-or-later | https://github.com/fribidi/fribidi | `fribidi-1.0.16.tar.xz` (sha256 `1b1cde5b235d40479e91be2f0e88a309e3214c8ab470ec8a2744d82a5a9ea05c`) |
| HarfBuzz | 14.3.0 | Old MIT; USE data in `src/ms-use/` MIT | https://github.com/harfbuzz/harfbuzz | `harfbuzz-14.3.0.tar.xz` (sha256 `16070d77cfc4ba1f1e7327e83bf9b3f55898081cabdb94e56a33e04fc8874eae`) |
| QR Code generator (C) | 1.8.0 (`720f62bd`) | MIT | https://github.com/nayuki/QR-Code-generator | `qrcodegen.c`, `qrcodegen.h` |
| MurmurHash3 by Austin Appleby, the `fmix64` function of `src/MurmurHash3.cpp` only (`mix` in `player/lib/util.cpp`) | not recorded | public domain | https://github.com/aappleby/smhasher | not attached (the code is in `player/lib/util.cpp`) |
| FNV-1a by Glenn Fowler, Landon Curt Noll and Phong Vo (`fnv` in `player/lib/util.cpp` and the same hash in other files under `player/`, in `build/lib/cacerts.sh` and in `build/pkg/exfatprogs-fsck-names.patch`) | not recorded | CC0-1.0 | http://www.isthe.com/chongo/tech/comp/fnv/ | not attached (the code is in these files) |
| xorshift by George Marsaglia, the 32 bit generator with the shifts 13, 17 and 5 | "Xorshift RNGs", Journal of Statistical Software 8(14), 2003 | CC-BY-3.0 | https://doi.org/10.18637/jss.v008.i14 | not attached (the code is in `player/audio/src/dither.h`, `player/audio/src/queue.cpp`, `player/ui/player.cpp` and `player/ui/saver.cpp`) |
| exFAT recommended up-case table (`player/sys/exfatup.h`, generated by `player/tools/exfatup.py`) | exFAT File System Specification, MicrosoftDocs/win32 `8ea4fb74` | CC-BY-4.0 | https://github.com/MicrosoftDocs/win32/blob/8ea4fb742b61a0fcc85672f30cf433ba087bb1a0/desktop-src/FileIO/exfat-specification.md | `exfat-specification.md` (sha256 `09454c9663cbd7b33c6dfe3ad37baa1351779ad5ab73034c53fcf864ccdee825`), Table 25 |
| Unicode Character Database, the case, decomposition, composition and category tables (`player/lib/unitab.h`, generated by `player/tools/unitab.py`) | 16.0.0 | Unicode-3.0 | https://www.unicode.org/Public/16.0.0/ucd/ | not attached (read from the `unicodedata` module of Python 3.14, which is built from the Unicode 16.0.0 data) |
| Unicode Character Database, the font case table (`player/gfx/fontcase.h`, generated by `player/tools/fontcase.py`) | 16.0.0 | Unicode-3.0 | https://www.unicode.org/Public/16.0.0/ucd/ | not attached (read from `gen.tab/unidata/UnicodeData.txt` in `fribidi-1.0.16.tar.xz`, sha256 `ff58e5823bd095166564a006e47d111130813dcf8bf234ef79fa51a870edb48f`) |
| Unicode Character Database, the base letter table for decomposed letters (`player/ui/nfdbase.h`, generated by `player/tools/nfdbase.py`) | 17.0.0 | Unicode-3.0 | https://www.unicode.org/Public/17.0.0/ucd/UnicodeData.txt | not attached (read from `UnicodeData.txt`, sha256 `2e1efc1dcb59c575eedf5ccae60f95229f706ee6d031835247d843c11d96470c`) |
| Unicode Standard Annex #50, the vertical orientation ranges (`kOrient` in `player/gfx/shape.cpp`) | not recorded | Unicode-3.0 | https://www.unicode.org/reports/tr50/ | not attached (the orientation of each character, joined into ranges) |
| Unihan, the Japanese kanji set (`player/net/jahan.h`, generated by `player/tools/jahan.py`) | 18.0.0 | Unicode-3.0 | https://www.unicode.org/Public/18.0.0/ucd/Unihan.zip | not attached (read from `Unihan.zip`, sha256 `4c93ea9c1f636451729a840978f1667a53886af37ba854fdcce109721c63d43e`) |
| Microsoft cp932 to Unicode table (`player/net/jahan.h`, generated by `player/tools/jahan.py`) | table version 2.01 | Unicode-3.0, by the Unicode Terms of Use for the Unicode Public directory (no notice in the file) | https://www.unicode.org/Public/MAPPINGS/VENDORS/MICSFT/WINDOWS/CP932.TXT | not attached (read from `CP932.TXT`, sha256 `c9bc0b0cd42e0fbcb82a09635bb5abed86afbdd4abc9e76fa5716638217cb59f`) |
| JIS X 0213:2004 vs Unicode mapping table (`player/net/jahan.h`, generated by `player/tools/jahan.py`) | 3 May 2009 | the table's own terms (Copyright Notices) | http://x0213.org/codetable/jisx0213-2004-std.txt | not attached (read from `jisx0213-2004-std.txt`, sha256 `388ae7822cbf0aecff09b8466dd630ea343673d01a3c7df9d61947ad1ad5b2dd`) |
| IANA Time Zone Database, the zone rules and the country and city tables (`player/lib/tzdata.h`, generated by `player/tools/tzdata.py`) | 2026f | public domain | https://data.iana.org/time-zones/releases/ | not attached (read from `tzdata2026f.tar.gz`, sha256 `01b4a91cec5167ed48c11e8ab78f2048cead78ce94b0cafcad0ae8c5a3044d3d`, compiled by `zic` from tzcode 2026c) |
| libdbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later; parts of `dbus/dbus-hash.c` Tcl license, `dbus/dbus-sha.c` Python Cryptography Toolkit terms, `dbus/dbus-server-launchd.h` MIT (all in `dbus.txt`) | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| Mbed TLS, custom config (`player/net/funeos_net_mbedtls.h`, `player/sig/mbedtls_sig_config.h`) | 3.6.7 | Apache-2.0 or GPL-2.0-or-later, used under Apache-2.0 | https://github.com/Mbed-TLS/mbedtls | `mbedtls-3.6.7.tar.bz2` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libstdc++, libgcc, libgcc_eh | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |

## bluetoothd (`/usr/libexec/funeos-bt/bluetoothd`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| BlueZ daemon and internal libraries, patched (`player/bt/bluez/`) | 5.87 | GPL-2.0-or-later and LGPL-2.1-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| GLib, patched (`player/bt/glib/`, GLib's own code, the same fix as its commit `b08505f120b2`) | 2.88.4 | LGPL-2.1-or-later; parts of `glib/gutilsprivate.c` MIT, `glib/valgrind.h` BSD style (both in `glib.txt`) | https://gitlab.gnome.org/GNOME/glib | `glib-2.88.4.tar.xz` |
| libdbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later; parts of `dbus/dbus-hash.c` Tcl license, `dbus/dbus-sha.c` Python Cryptography Toolkit terms, `dbus/dbus-server-launchd.h` MIT (all in `dbus.txt`) | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## bluealsad (`/usr/libexec/funeos-bt/bluealsad`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| bluez-alsa, patched (`player/bt/build.sh`, `player/bt/patches/`) | 5.0.0 | MIT | https://github.com/arkq/bluez-alsa | `bluez-alsa-5.0.0.tar.gz` |
| libbluetooth (BlueZ) | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| GLib, patched (`player/bt/glib/`, GLib's own code, the same fix as its commit `b08505f120b2`) | 2.88.4 | LGPL-2.1-or-later; parts of `glib/gutilsprivate.c` MIT, `glib/valgrind.h` BSD style (both in `glib.txt`) | https://gitlab.gnome.org/GNOME/glib | `glib-2.88.4.tar.xz` |
| PCRE2 | 10.49 | BSD-3-Clause with the PCRE2 exception | https://github.com/PCRE2Project/pcre2 | `pcre2-10.49.tar.bz2` |
| libffi | 3.8.0 | MIT; `src/dlmalloc.c` public domain | https://github.com/libffi/libffi | `libffi-3.8.0.tar.gz` |
| SBC | 2.2 | LGPL-2.1-or-later | https://www.kernel.org/pub/linux/bluetooth/ | `sbc-2.2.tar.xz` |
| libopenaptx | 0.2.1 | GPL-3.0-or-later | https://github.com/pali/libopenaptx | `libopenaptx-0.2.1.tar.gz` |
| ldacBT | `6579bd58` | Apache-2.0 | https://github.com/EHfive/ldacBT | `ldacBT-6579bd58.tar.gz` (`git archive`, `gzip -n`, sha256 `167adbc52c0f6df4f70133861fa5e487a4416f00e8fae5934a1b2911af8bb116`) |
| libldac | `82b6a1ab` | Apache-2.0 | https://android.googlesource.com/platform/external/libldac | `libldac-82b6a1ab.tar.gz` (`git archive`, `gzip -n`, sha256 `e27e0b593f40a74a3c42f68ed6109cc09c958c8f52c6628c4623cf2bdbe1fbf8`) |
| libldac decoder (open-vela) | `6e0474c9` | Apache-2.0 | https://github.com/open-vela/external_libldac | `external_libldac-6e0474c9.tar.gz` (`git archive`, `gzip -n`, sha256 `77eb5898b16d9581caa16abe9516d56b82df2a0b41a87237f4303e709b1b7c09`) |
| FDK AAC | 2.0.3 | Software License for The Fraunhofer FDK AAC Codec Library for Android | https://github.com/mstorsjo/fdk-aac | `fdk-aac-2.0.3.tar.gz` |
| zlib | 1.3.1 | Zlib | https://zlib.net/ | `zlib-1.3.1.tar.gz` |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## amixer (`/usr/bin/amixer`, Hidizs AP80, and TempoTec V1 and HiBy R1 development images)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| alsa-utils, `amixer` only | 1.2.16 | GPL-2.0-or-later; `amixer/volume_mapping.c` ISC (in `alsa-utils.txt`) | https://www.alsa-project.org/ | `alsa-utils-1.2.16.tar.bz2` (built by `player/bt/build.sh`) |
| alsa-lib, static | 1.2.16.1 | LGPL-2.1-or-later | https://www.alsa-project.org/ | `alsa-lib-1.2.16.1.tar.bz2` (built by `player/bt/build.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## btattach (`/usr/libexec/funeos-bt/btattach`, HiBy R1)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| BlueZ tools, `btattach` only | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` (built by `player/bt/build.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## umtprd (`/usr/bin/umtprd`, TempoTec V1, HiBy R1, Hidizs AP80, Sony NW-A105, iBasso DX160, HiBy M500, and Sony NW-A30, NW-A40 and NW-A50 series)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| uMTP-Responder, patched (`player/mtp/patches/`) | 1.8.1 | GPL-3.0-or-later; parts of `src/usbstring.c` LGPL-2.1-or-later, `inc/mtp_constant.h` Apache-2.0 (both in `umtprd.txt`) | https://github.com/viveris/uMTP-Responder | `umtprd-1.8.1-funeos-src.tar.gz` (the upstream `umtprd-1.8.1.tar.gz`, the patches, `player/mtp/build.sh`, `player/objects.sh` and `player/jobs.sh`) |
| musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

An image with a rebuilt `umtprd` installs from the V1 and R1 recovery after its unsigned image confirm.

## Static Tools (TempoTec V1 and HiBy R1)

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `flash_erase`, `nandwrite`, `nanddump`, `ubiattach`, `ubimkvol`, `ubidetach` | mtd-utils | 2.3.1 | GPL-2.0-or-later | https://git.infradead.org/mtd-utils.git | `mtd-utils-2.3.1.tar.bz2` (built by `build/pkg/mtd-utils.sh` with `build/pkg/pkg.sh` and `player/objects.sh`) |
| `mkfs.exfat`, `fsck.exfat` | exfatprogs, patched | 1.3.2 | GPL-2.0-or-later; the up-case table in `include/upcase_table.h` CC BY 4.0 | https://github.com/exfatprogs/exfatprogs | `exfatprogs-1.3.2.tar.xz` (built by `build/pkg/exfatprogs.sh` with `build/pkg/exfatprogs-fat-zero.patch`, `build/pkg/exfatprogs-fsck-fix.patch`, `build/pkg/exfatprogs-fsck-fd.patch`, `build/pkg/exfatprogs-fsck-nomem.patch`, `build/pkg/exfatprogs-fsck-names.patch`, `build/pkg/exfatprogs-fsck-one.patch`, `build/pkg/pkg.sh` and `player/objects.sh`) |
| `busybox` | BusyBox, custom config, patched | 1.31.1 | GPL-2.0-only; most of `util-linux/volume_id/` LGPL-2.1-or-later (in `bluez-lgpl.txt`), `e2fsprogs/e2fs_lib.h` LGPL; some files also under BSD, MIT, ISC, RSA Data Security, Prentice Hall or beer-ware terms, and `networking/traceroute.c` and `networking/inetd.c` under BSD terms with the advertising clause (in `busybox.txt`) | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh` with `build/pkg/busybox-mkfs-vfat.patch`, `build/pkg/busybox-udhcpd-relay.patch`, `build/pkg/busybox-udhcpc-len.patch`, `build/pkg/busybox-x1600.config` and `build/pkg/pkg.sh`; `busybox.sh` also changes the `stime` calls of `coreutils/date.c` and `util-linux/rdate.c` to `clock_settime`) |
| `adbd` | android-tools adbd, patched | 4.2.2+git20130218 | Apache-2.0; the Ubuntu `3ubuntu41` patches GPL-2.0-or-later; `base64.c` ISC and IBM terms, `arpa_nameser.h` BSD-3-Clause and ISC, `arpa_nameser_compat.h` BSD-4-Clause (all in `android-tools.txt`) | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (the Buildroot patches are fetched by `build/pkg/adbd/build.sh` from Buildroot 2026.08 `package/android-tools/`; the script and `build/pkg/adbd/patches/` are in this repo) |
| `adbd` | libmincrypt | `android-4.2.2_r1` | BSD-3-Clause | https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt | `rsa.c`, `rsa_e_3.c`, `rsa_e_f4.c`, `sha.c`, `NOTICE` |
| all | musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| all | libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## Sony NW-A105, iBasso DX160, HiBy M500, HiBy R4, Sony NW-A30, NW-A40 and NW-A50 Series Tools

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `busybox` (NW-A105, DX160, HiBy M500, HiBy R4) | BusyBox, custom config, patched | 1.31.1 | GPL-2.0-only; most of `util-linux/volume_id/` LGPL-2.1-or-later (in `bluez-lgpl.txt`, on the HiBy R4 in `libnl.txt`), `e2fsprogs/e2fs_lib.h` LGPL; some files also under BSD, MIT, ISC, RSA Data Security, Prentice Hall or beer-ware terms, and `networking/traceroute.c` and `networking/inetd.c` under BSD terms with the advertising clause (in `busybox.txt`) | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh a64` with `build/pkg/busybox-mkfs-vfat.patch`, `build/pkg/busybox-udhcpd-relay.patch`, `build/pkg/busybox-udhcpc-len.patch` and `build/pkg/pkg.sh`; `busybox.sh` also changes the `stime` calls of `coreutils/date.c` and `util-linux/rdate.c` to `clock_settime`) |
| `busybox` (NW-A30, NW-A40 and NW-A50 series) | BusyBox, custom config, patched | 1.31.1 | GPL-2.0-only; most of `util-linux/volume_id/` LGPL-2.1-or-later (in `bluez-lgpl.txt`), `e2fsprogs/e2fs_lib.h` LGPL; some files also under BSD, MIT, ISC, RSA Data Security, Prentice Hall or beer-ware terms, and `networking/traceroute.c` and `networking/inetd.c` under BSD terms with the advertising clause (in `busybox.txt`) | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh a32` with `build/pkg/busybox-mkfs-vfat.patch`, `build/pkg/busybox-udhcpd-relay.patch`, `build/pkg/busybox-udhcpc-len.patch` and `build/pkg/pkg.sh`; `busybox.sh` also changes the `stime` calls of `coreutils/date.c` and `util-linux/rdate.c` to `clock_settime`) |
| `adbd` (NW-A105, DX160, HiBy M500, HiBy R4) | android-tools adbd, patched | 4.2.2+git20130218 | Apache-2.0; the Ubuntu `3ubuntu41` patches GPL-2.0-or-later; `base64.c` ISC and IBM terms, `arpa_nameser.h` BSD-3-Clause and ISC, `arpa_nameser_compat.h` BSD-4-Clause (all in `android-tools.txt`) | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (the Buildroot patches are fetched by `build/pkg/adbd/build.sh` from Buildroot 2026.08 `package/android-tools/`; the script and `build/pkg/adbd/patches/` are in this repo) |
| `adbd` (NW-A30, NW-A40 and NW-A50 series) | android-tools adbd, patched | 4.2.2+git20130218 | Apache-2.0; the Ubuntu `3ubuntu41` patches GPL-2.0-or-later; `base64.c` ISC and IBM terms, `arpa_nameser.h` BSD-3-Clause and ISC, `arpa_nameser_compat.h` BSD-4-Clause (all in `android-tools.txt`) | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (built by `build/pkg/adbd/build.sh a32`, with the same Buildroot patches and `build/pkg/adbd/patches/`) |
| `adbd` | libmincrypt | `android-4.2.2_r1` | BSD-3-Clause | https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt | `rsa.c`, `rsa_e_3.c`, `rsa_e_f4.c`, `sha.c`, `NOTICE` |
| `e2fsck`, `mke2fs` (NW-A105, DX160, HiBy M500 in the image and in `init_boot`, HiBy R4) | e2fsprogs | 1.47.1 | GPL-2.0-only; `lib/ext2fs`, `lib/e2p` LGPL-2.0-only; `lib/blkid` LGPL; `lib/uuid` BSD-3-Clause; `lib/et` MIT; `lib/support/dict.c` kazlib terms, parts of `lib/support/profile.c` MIT Kerberos terms (all in `e2fsprogs.txt`) | https://e2fsprogs.sourceforge.net/ | `e2fsprogs-1.47.1.tar.xz` (built by `build/pkg/e2fsprogs.sh a64`) |
| `e2fsck`, `mke2fs`, `tune2fs` (NW-A30, NW-A40 and NW-A50 series) | e2fsprogs | 1.47.1 | GPL-2.0-only; `lib/ext2fs`, `lib/e2p` LGPL-2.0-only; `lib/blkid` LGPL; `lib/uuid` BSD-3-Clause; `lib/et` MIT; `lib/support/dict.c` kazlib terms, parts of `lib/support/profile.c` MIT Kerberos terms (all in `e2fsprogs.txt`) | https://e2fsprogs.sourceforge.net/ | `e2fsprogs-1.47.1.tar.xz` (built by `build/pkg/e2fsprogs.sh a32`) |
| `mkfs.exfat`, `fsck.exfat` (NW-A105, DX160, HiBy M500) | exfatprogs, patched | 1.3.2 | GPL-2.0-or-later; the up-case table in `include/upcase_table.h` CC BY 4.0 | https://github.com/exfatprogs/exfatprogs | `exfatprogs-1.3.2.tar.xz` (built by `build/pkg/exfatprogs.sh` with `FUNEOS_PKG_ARCH=a64`, `build/pkg/exfatprogs-fat-zero.patch`, `build/pkg/exfatprogs-fsck-fix.patch`, `build/pkg/exfatprogs-fsck-fd.patch`, `build/pkg/exfatprogs-fsck-nomem.patch`, `build/pkg/exfatprogs-fsck-names.patch` and `build/pkg/exfatprogs-fsck-one.patch`) |
| `mkfs.exfat`, `fsck.exfat` (NW-A30, NW-A40 and NW-A50 series) | exfatprogs, patched | 1.3.2 | GPL-2.0-or-later; the up-case table in `include/upcase_table.h` CC BY 4.0 | https://github.com/exfatprogs/exfatprogs | `exfatprogs-1.3.2.tar.xz` (built by `build/pkg/exfatprogs.sh` with `FUNEOS_PKG_ARCH=a32`, `build/pkg/exfatprogs-fat-zero.patch`, `build/pkg/exfatprogs-fsck-fix.patch`, `build/pkg/exfatprogs-fsck-fd.patch`, `build/pkg/exfatprogs-fsck-nomem.patch`, `build/pkg/exfatprogs-fsck-names.patch` and `build/pkg/exfatprogs-fsck-one.patch`) |
| `wpa_supplicant` (NW-A105, DX160, HiBy M500, HiBy R4) | wpa_supplicant, custom config, patched | 2.12 | BSD-3-Clause; `src/drivers/nl80211_copy.h` ISC (in `wpa_supplicant.txt`); `src/tls/libtommath.c` public domain | https://w1.fi/wpa_supplicant/ | `wpa_supplicant-2.12.tar.gz` (built by `build/pkg/wpa_supplicant.sh` with `FUNEOS_PKG_ARCH=a64`, `build/pkg/wpa_supplicant-refused-join.patch`, `build/pkg/wpa_supplicant-aborted-scan.patch` and `build/pkg/wpa_supplicant-2ghz-first.patch`) |
| `wpa_supplicant` (NW-A30, NW-A40 and NW-A50 series) | wpa_supplicant, custom config, patched | 2.12 | BSD-3-Clause; `src/drivers/nl80211_copy.h` ISC (in `wpa_supplicant.txt`); `src/tls/libtommath.c` public domain | https://w1.fi/wpa_supplicant/ | `wpa_supplicant-2.12.tar.gz` (built by `build/pkg/wpa_supplicant.sh` with `FUNEOS_PKG_ARCH=a32`, `build/pkg/wpa_supplicant-refused-join.patch`, `build/pkg/wpa_supplicant-aborted-scan.patch` and `build/pkg/wpa_supplicant-2ghz-first.patch`) |
| `wpa_supplicant` | libnl | 3.12.0 | LGPL-2.1-only | https://github.com/thom311/libnl | `libnl-3.12.0.tar.gz` (built by `build/pkg/libnl.sh`) |
| `btattach`, `btmgmt` (NW-A105, DX160, HiBy M500) | BlueZ tools | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| `btattach`, `btmgmt` (NW-A30, NW-A40 and NW-A50 series) | BlueZ tools | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` (built by `player/bt/build.sh` with `BOARD=a30`, `BOARD=a40` or `BOARD=a50`) |
| `btmgmt` | GNU Readline | 8.3 | GPL-3.0-or-later | https://tiswww.case.edu/php/chet/readline/rltop.html | `readline-8.3.tar.gz` |
| `btmgmt` | ncurses | 6.6 | X11-distribute-modifications-variant | https://invisible-island.net/ncurses/ | `ncurses-6.6.tar.gz` |
| `dbus-daemon` (NW-A105, DX160, HiBy M500) | dbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later; parts of `dbus/dbus-hash.c` Tcl license, `dbus/dbus-sha.c` Python Cryptography Toolkit terms, `dbus/dbus-server-launchd.h` MIT (all in `dbus.txt`) | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| `dbus-daemon` (NW-A30, NW-A40 and NW-A50 series) | dbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later; parts of `dbus/dbus-hash.c` Tcl license, `dbus/dbus-sha.c` Python Cryptography Toolkit terms, `dbus/dbus-server-launchd.h` MIT (all in `dbus.txt`) | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` (built by `player/bt/build.sh` with `BOARD=a30`, `BOARD=a40` or `BOARD=a50`) |
| `dbus-daemon` | Expat | 2.9.0 | MIT; `lib/siphash.h` CC0-1.0 | https://libexpat.github.io/ | `expat-2.9.0.tar.xz` |
| `hciattach` (DX160) | BlueZ tools, `hciattach` only | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` (built by `player/bt/build.sh` with `BOARD=dx160`) |
| `hciattach` (DX160) | libbluetooth (BlueZ) | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| `pd-mapper` (HiBy M500) | pd-mapper | git 34ae9570a7ab | BSD-3-Clause | https://github.com/linux-msm/pd-mapper | `pd-mapper-34ae9570a7ab70850c84ba65bcc6994a73eabc79.tar.gz` (built by `build/m500/audioreach.sh`) |
| `pd-mapper` (HiBy M500) | libqrtr (qrtr) | git 29e36ae16438 | BSD-3-Clause | https://github.com/linux-msm/qrtr | `qrtr-29e36ae164389580a0f8ea7a7fdb728140ae978d.tar.gz` |
| `pd-mapper` (HiBy M500) | liblzma (XZ Utils) | 5.8, git 59fe283691c0 | 0BSD | https://github.com/tukaani-project/xz | `xz-59fe283691c0d18793e3aad43cdf45ea700a3972.tar.gz` |
| `rmtfs` (HiBy M500) | rmtfs, changed by `build/m500/rmtfs.patch`; libqrtr as in `pd-mapper` | git b30a3eb38f9a | BSD-3-Clause | https://github.com/linux-msm/rmtfs | `rmtfs-b30a3eb38f9af283f18dbd3c7755653efc52c094.tar.gz` (built by `build/m500/audioreach.sh`) |
| `tqftpserv` (HiBy M500) | tqftpserv, changed by `build/m500/tqftpserv.patch`; libqrtr as in `pd-mapper` | git eb4b9a04ff92 | BSD-3-Clause | https://github.com/linux-msm/tqftpserv | `tqftpserv-eb4b9a04ff92d2753ededf32cc3b6ed287f6e29b.tar.gz` (built by `build/m500/audioreach.sh`) |
| all | musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| all | libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## Hidizs AP80 Tools

`funeos-psload` is funeOS's own code.

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `dbus-daemon` | dbus | 1.16.2 | AFL-2.1 or GPL-2.0-or-later; parts of `dbus/dbus-hash.c` Tcl license, `dbus/dbus-sha.c` Python Cryptography Toolkit terms, `dbus/dbus-server-launchd.h` MIT (all in `dbus.txt`) | https://dbus.freedesktop.org/ | `dbus-1.16.2.tar.xz` |
| `dbus-daemon` | Expat | 2.9.0 | MIT; `lib/siphash.h` CC0-1.0 | https://libexpat.github.io/ | `expat-2.9.0.tar.xz` |
| `hciattach` | BlueZ tools, `hciattach` only | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` (built by `player/bt/build.sh`) |
| `btmgmt` | BlueZ tools, `btmgmt` only | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` (built by `player/bt/build.sh`) |
| `hciattach`, `btmgmt` | libbluetooth (BlueZ) | 5.87 | GPL-2.0-or-later | https://www.bluez.org/ | `bluez-5.87.tar.xz` |
| `btmgmt` | GLib, patched (`player/bt/glib/`, GLib's own code, the same fix as its commit `b08505f120b2`) | 2.88.4 | LGPL-2.1-or-later; parts of `glib/gutilsprivate.c` MIT, `glib/valgrind.h` BSD style (both in `glib.txt`) | https://gitlab.gnome.org/GNOME/glib | `glib-2.88.4.tar.xz` |
| `btmgmt` | GNU Readline | 8.3 | GPL-3.0-or-later | https://tiswww.case.edu/php/chet/readline/rltop.html | `readline-8.3.tar.gz` |
| `btmgmt` | ncurses | 6.6 | X11-distribute-modifications-variant | https://invisible-island.net/ncurses/ | `ncurses-6.6.tar.gz` |
| `mkfs.exfat`, `fsck.exfat` | exfatprogs, patched | 1.3.2 | GPL-2.0-or-later; the up-case table in `include/upcase_table.h` CC BY 4.0 | https://github.com/exfatprogs/exfatprogs | `exfatprogs-1.3.2.tar.xz` (built by `build/pkg/exfatprogs.sh` with `build/pkg/exfatprogs-fat-zero.patch`, `build/pkg/exfatprogs-fsck-fix.patch`, `build/pkg/exfatprogs-fsck-fd.patch`, `build/pkg/exfatprogs-fsck-nomem.patch`, `build/pkg/exfatprogs-fsck-names.patch`, `build/pkg/exfatprogs-fsck-one.patch`, `build/pkg/pkg.sh` and `player/objects.sh`) |
| `flash_erase`, `ubimkvol` | mtd-utils | 2.3.1 | GPL-2.0-or-later | https://git.infradead.org/mtd-utils.git | `mtd-utils-2.3.1.tar.bz2` (built by `build/pkg/mtd-utils.sh` with `build/pkg/pkg.sh` and `player/objects.sh`) |
| `busybox` | BusyBox, custom config, patched | 1.31.1 | GPL-2.0-only; most of `util-linux/volume_id/` LGPL-2.1-or-later (in `bluez-lgpl.txt`), `e2fsprogs/e2fs_lib.h` LGPL; some files also under BSD, MIT, ISC, RSA Data Security, Prentice Hall or beer-ware terms, and `networking/traceroute.c` and `networking/inetd.c` under BSD terms with the advertising clause (in `busybox.txt`) | https://busybox.net/ | `busybox-1.31.1.tar.bz2` (built by `build/pkg/busybox.sh` with `build/pkg/busybox-mkfs-vfat.patch`, `build/pkg/busybox-udhcpd-relay.patch`, `build/pkg/busybox-udhcpc-len.patch`, `build/pkg/busybox-x1600.config` and `build/pkg/pkg.sh`; `busybox.sh` also changes the `stime` calls of `coreutils/date.c` and `util-linux/rdate.c` to `clock_settime`) |
| `adbd` | android-tools adbd, patched | 4.2.2+git20130218 | Apache-2.0; the Ubuntu `3ubuntu41` patches GPL-2.0-or-later; `base64.c` ISC and IBM terms, `arpa_nameser.h` BSD-3-Clause and ISC, `arpa_nameser_compat.h` BSD-4-Clause (all in `android-tools.txt`) | https://launchpad.net/ubuntu/+source/android-tools | `android-tools_4.2.2+git20130218.orig.tar.xz`, `android-tools_4.2.2+git20130218-3ubuntu41.debian.tar.gz` (the Buildroot patches are fetched by `build/pkg/adbd/build.sh` from Buildroot 2026.08 `package/android-tools/`; the script and `build/pkg/adbd/patches/` are in this repo) |
| `adbd` | libmincrypt | `android-4.2.2_r1` | BSD-3-Clause | https://android.googlesource.com/platform/system/core/+/refs/tags/android-4.2.2_r1/libmincrypt | `rsa.c`, `rsa_e_3.c`, `rsa_e_f4.c`, `sha.c`, `NOTICE` |
| `dbus-daemon`, `hciattach`, `btmgmt`, `mkfs.exfat`, `fsck.exfat`, `flash_erase`, `ubimkvol`, `busybox`, `adbd`, `funeos-psload` | musl | 1.2.6 | MIT | https://musl.libc.org/ | `musl-1.2.6.tar.gz` |
| `dbus-daemon`, `hciattach`, `btmgmt`, `mkfs.exfat`, `fsck.exfat`, `flash_erase`, `ubimkvol`, `busybox`, `adbd`, `funeos-psload` | libgcc | GCC 15.3.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached |

## Installer (`funeos-install`, `funeos-install.exe`)

| Binary | Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|---|
| `funeos-install`, `funeos-install.exe` | libusb | 1.0.30 | LGPL-2.1-or-later | https://github.com/libusb/libusb | `libusb-1.0.30.tar.bz2` |
| `funeos-install.exe` | libwdi, patched (`installer/patches/`) | 1.5.1 | LGPL-3.0-or-later | https://github.com/pbatard/libwdi | `libwdi-1.5.1.tar.gz` |
| `funeos-install`, `funeos-install.exe` | Mbed TLS, custom config (`installer/core/installer_mbedtls.h`) | 3.6.7 | Apache-2.0 or GPL-2.0-or-later, used under Apache-2.0 | https://github.com/Mbed-TLS/mbedtls | `mbedtls-3.6.7.tar.bz2` |
| `funeos-install`, `funeos-install.exe` | zlib | 1.3.1 | Zlib | https://zlib.net/ | `zlib-1.3.1.tar.gz` |
| `funeos-install` | musl | 1.2.6 | MIT | https://musl.libc.org/ | not attached |
| `funeos-install` | libstdc++, libgcc, libgcc_eh | GCC 15.2.0 | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |
| `funeos-install.exe` | mingw-w64 runtime (UCRT) | 14.0.0 | ZPL-2.1, parts public domain or BSD style | https://www.mingw-w64.org/ | not attached |
| `funeos-install.exe` | winpthreads (mingw-w64) | 14.0.0 | MIT, `pthread.h` BSD-3-Clause, parts public domain | https://www.mingw-w64.org/ | not attached |
| `funeos-install.exe` | libstdc++, libgcc, libgcc_eh | GCC 16.2.0 (mingw-w64-gcc) | GPL-3.0-or-later with the GCC Runtime Library Exception | https://gcc.gnu.org/ | not attached (the exception covers the linked runtime) |
| `funeos-install`, `funeos-install.exe` | MediaTek Download Agent, the MT8590 entry of `MTK_DA_V5.bin` (stages 1 and 2 embedded, extracted by `installer/build.sh` `gen`) | mtkclient `118a000a83` | no terms on record (binary only) | https://github.com/bkerler/mtkclient | not attached (binary only: `MTK_DA_V5.bin`, sha256 `aef234190ccb8145d2e3b8459741e9adb70f2caa8481aa216c1b25152afaca1f`, fetched by `installer/deps.txt`) |
| `funeos-install`, `funeos-install.exe` | mtkclient, the MediaTek download mode protocol reference (no code included) | `118a000a83` | GPL-3.0-only | https://github.com/bkerler/mtkclient | not attached (protocol reference) |
| `funeos-install`, `funeos-install.exe` | rkdeveloptool, the Rockchip loader mode protocol reference (no code included) | 1.32 (`304f073752`) | GPL-2.0-or-later | https://github.com/rockchip-linux/rkdeveloptool | not attached (protocol reference) |

## TempoTec V1 Kernel (`v1.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Ingenic X1600 SDK v6.0 (`xImage`) | 4.4.94 | GPL-2.0-only; the up-case table in `fs/exfat/upcase.h` CC BY 4.0 | ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/ (user `ingenic_public`) | `ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz` (the SDK `kernel/kernel-4.4.94` tree) |
| hiby-custom-kernel patches 0003 to 0008, 0010 to 0012, 0014 to 0016 and 0018, `compare.py`, `soc_msc` (patched, off by default), the configs `v1-required`, `v1-parity` and `v1-ram`, and parts of `build-in.sh`, `build-ap80.sh`, `build.sh`, `dtcheck.py`, `kcmp.py`, `kctl.py` and `build/lib/cywdhdfix.py` | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` (`kernel/`: patches, configs, build scripts, and `kernel/dts/` with the device tree source the xImage was built from, decompiled from the stock V1 kernel) |
| hiby-custom-kernel modules, patched: `soc_fb`, `sa_sound_hbc3000` (with `hbc3000_rates.h`), `codec_cs43198_dual` (with `cs43198_trim.h`), `x1600_tempotec_v1_sound_card`, `soc_aic`, `sa_earpods_adc`, `sa_sound_switch`, `keyboard_adc`, `leds_sgm31324_add`, `cw2015`, `cst8xx_touch`, with their Makefiles and `hiby.symvers` lists | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` |
| funeOS kernel patches and modules `v1_cpufreq` and `radio_probe` | this repo | GPL-2.0-only | this repo | `funeos-kernel-<tree hash>.tar.gz` |
| Linux commits, backported (patches 0038, `v1-kbuild-pound.patch`) | `2c935bc57221`, `9564a8cf422d` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux code in funeOS patches 0019, 0111, 0114, 0118, 0129 and 0142 | `35da60941e44`, `529182e204db`, `3af70b39fa2d`, `2b74b0a04d3e`, `028296e480c7`, `5b24c28cfe13`, `550eef0c3530`, `c6ec929595c7`, `6334b8e4553c`, `1c7f072d94e8`; `fs/fat/inode.c` of 4.4; `sound/usb/quirks.c` of 5.15.223 | GPL-2.0-only; `f_ncm.c` and `quirks.c` GPL-2.0-or-later | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux Bluetooth fixes, backported (patches 0030 to 0034, 0036, 0037, 0039 to 0070, 0072 to 0076, 0080 to 0083, 0087 to 0102, 0104 to 0109 and 0116, each commit named in its patch) | 108 commits | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux 4.4.y and CIP Bluetooth fixes, backported (patches 0035, 0084) | `66db75c8cca3` (CIP linux-4.4.y-cip), `bfd9dcb36526` (linux-4.4.y) | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/cip/linux-cip.git | `funeos-kernel-<tree hash>.tar.gz` |
| CellWise and Rockchip CW2015 driver, the base of `cw2015` | 4.4.94 | GPL-2.0-only | Ingenic SDK | `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800 driver (`aic8800_bsp`, `aic8800_btlpm`, `aic8800_fdrv`), patched (`kernel/boards/r1/aic8800/`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | GPL-2 (the archive's `debian/copyright`); the modules declare `MODULE_LICENSE("GPL")` | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` (sha256 `69200aa0bf268e480af6f6ba4fa472f5bf6869341062c32b627c8cd6f64f88b4`), `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800D80 firmware (`/lib/firmware/aic8800D80/`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | no license text; the archive's `debian/copyright` lists `src/*` as GPL-2 | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` |
| `hbc3000.fw`, the stock HBC3000 FPGA configuration, cut at build from the stock V1 `sa_sound_hbc3000.ko` (`kernel/hbc3000fw.py`) | md5 `39b2664980a1cf0459ed3cce8c825db7` | no terms on record (binary only) | TempoTec V1 stock firmware | not attached |

## HiBy R1 Kernel (`r1.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Ingenic X1600 SDK v6.0 (`xImage`, the V1 build) | 4.4.94 | GPL-2.0-only; the up-case table in `fs/exfat/upcase.h` CC BY 4.0 | ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/ (user `ingenic_public`) | `ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz` (the SDK `kernel/kernel-4.4.94` tree) |
| hiby-custom-kernel patches 0003 to 0008, 0010 to 0012, 0014 to 0016 and 0018, `compare.py`, `soc_msc` (patched, off by default), the configs `v1-required`, `v1-parity` and `v1-ram`, and parts of `build-in.sh`, `build-ap80.sh`, `build.sh`, `dtcheck.py`, `kcmp.py`, `kctl.py` and `build/lib/cywdhdfix.py` | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` (`kernel/` with `kernel/boards/r1/`, and `kernel/dts/`; the stock R1 device tree is the V1 one) |
| hiby-custom-kernel modules, patched: `soc_fb`, `soc_aic`, `codec_cs43131`, `x1600_hiby_r1_sound_card`, `sa_earpods_adc`, `sa_sound_switch`, `keyboard_adc_multifunc`, `cw2015`, `cst8xx_touch`, with their Makefiles and `hiby.symvers` lists | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` |
| funeOS kernel patches and module `v1_cpufreq` (the module off by default) | this repo | GPL-2.0-only | this repo | `funeos-kernel-<tree hash>.tar.gz` |
| Linux commits, backported (patches 0038, `v1-kbuild-pound.patch`) | `2c935bc57221`, `9564a8cf422d` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux code in funeOS patches 0019, 0111, 0114, 0118, 0129 and 0142 | `35da60941e44`, `529182e204db`, `3af70b39fa2d`, `2b74b0a04d3e`, `028296e480c7`, `5b24c28cfe13`, `550eef0c3530`, `c6ec929595c7`, `6334b8e4553c`, `1c7f072d94e8`; `fs/fat/inode.c` of 4.4; `sound/usb/quirks.c` of 5.15.223 | GPL-2.0-only; `f_ncm.c` and `quirks.c` GPL-2.0-or-later | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux Bluetooth fixes, backported (patches 0030 to 0034, 0036, 0037, 0039 to 0070, 0072 to 0076, 0080 to 0083, 0087 to 0102, 0104 to 0109 and 0116, each commit named in its patch) | 108 commits | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux 4.4.y and CIP Bluetooth fixes, backported (patches 0035, 0084) | `66db75c8cca3` (CIP linux-4.4.y-cip), `bfd9dcb36526` (linux-4.4.y) | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/cip/linux-cip.git | `funeos-kernel-<tree hash>.tar.gz` |
| CellWise and Rockchip CW2015 driver, the base of `cw2015` | 4.4.94 | GPL-2.0-only | Ingenic SDK | `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800 driver (`aic8800_bsp`, `aic8800_btlpm`, `aic8800_fdrv`), patched (`kernel/boards/r1/aic8800/`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | GPL-2 (the archive's `debian/copyright`); the modules declare `MODULE_LICENSE("GPL")` | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` (sha256 `69200aa0bf268e480af6f6ba4fa472f5bf6869341062c32b627c8cd6f64f88b4`), `funeos-kernel-<tree hash>.tar.gz` |
| AICSemi AIC8800D80 firmware (`/lib/firmware/aic8800D80/`) | radxa-pkg `b6e136a9` (`5.0+git20260123.5f7be68d-11`) | no license text; the archive's `debian/copyright` lists `src/*` as GPL-2 | https://github.com/radxa-pkg/aic8800 | `aic8800-b6e136a9fe30a4babf0dde5ba9d02313e1c99c30.tar.gz` |

## Hidizs AP80 Kernel (`ap80.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Ingenic X1600 SDK v6.0 (`xImage`) | 4.4.94 | GPL-2.0-only; the up-case table in `fs/exfat/upcase.h` CC BY 4.0 | ftp://ftp.ingenic.com.cn/DevSupport/X1600/01_SW/06_kernel4.4.94_X1600-sdk_v6.0-20240606/ (user `ingenic_public`) | `ingenic-linux-kernel4.4.94-x1600-v6.0-20240606-kernel.tar.gz` (the SDK `kernel/kernel-4.4.94` tree) |
| hiby-custom-kernel patches 0005, 0006, 0008, 0015 and 0018, and parts of `build-ap80.sh` and `build.sh` | `2f44beb` | GPL-2.0-only | https://github.com/Tartarus6/hiby-custom-kernel | `funeos-kernel-<tree hash>.tar.gz` (`kernel/`: patches, configs, build scripts, and the device tree source `kernel/dts/ap80.dts`) |
| funeOS kernel patches (0013, 0019, 0021 to 0023, 0027 to 0029, 0077 to 0079, 0085, 0086, 0103, 0110 to 0115, 0117, 0118, 0129, 0130, 0142 and `v1-kbuild-gzip-n.patch`) and AP80 drivers (`kernel/patches/ap80-*.patch`) | this repo | GPL-2.0-only | this repo | `funeos-kernel-<tree hash>.tar.gz` |
| Ingenic framebuffer driver, the base of `ap80fb` | unpinned | GPL-2.0-only | Ingenic SDK | `funeos-kernel-<tree hash>.tar.gz` |
| Linux `pwm-jz4740` driver, the base of `pwm-ap80` | unpinned | GPL-2.0-or-later | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux commit, backported (patch 0038) | `2c935bc57221` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux code in funeOS patches 0019, 0111, 0114, 0118, 0129 and 0142 | `35da60941e44`, `529182e204db`, `3af70b39fa2d`, `2b74b0a04d3e`, `028296e480c7`, `5b24c28cfe13`, `550eef0c3530`, `c6ec929595c7`, `6334b8e4553c`, `1c7f072d94e8`; `fs/fat/inode.c` of 4.4; `sound/usb/quirks.c` of 5.15.223 | GPL-2.0-only; `f_ncm.c` and `quirks.c` GPL-2.0-or-later | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux Bluetooth fixes, backported (patches 0030 to 0034, 0036, 0037, 0039 to 0070, 0072 to 0076, 0080 to 0083, 0087 to 0102, 0104 to 0109 and 0116, each commit named in its patch) | 108 commits | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux 4.4.y and CIP Bluetooth fixes, backported (patches 0035, 0084, `ap80-btearly.patch`) | `66db75c8cca3` (CIP linux-4.4.y-cip), `bfd9dcb36526`, `eec0a9e1ca41`, `29d9c5714096` (linux-4.4.y) | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/cip/linux-cip.git | `funeos-kernel-<tree hash>.tar.gz` |
| Linux TCP fixes, backported (patches 0119 to 0127, each commit named in its patch) | 12 commits | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `funeos-kernel-<tree hash>.tar.gz` |

## Sony NW-A105 Kernel (`a105.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Sony's NW-A105 GPL source (`kernel_imx`: NXP linux-imx `p9.0.0_1.0.0-ga` with Sony's changes; the `Image` in `boot.img`, the DTBs in `dtbo.img`) | 4.14.78 | GPL-2.0-only | https://prodgpl.blob.core.windows.net/download/Audio/20211022/gpl_source.tgz, sha256 `cd8942393d154c3ff72dd0c85cd32b7b0a3c60e20afd89e7b40a7d2454319d3f` | `funeos-a105-kernel.tar.gz` (the patched `kernel_imx` tree, `build/a105/kernel/` as `kernel/`: patches, config, build scripts, and the kernel table as `kernel/kernel.txt`) |
| funeOS kernel patches and build scripts (`build/a105/kernel/`) | this repo | GPL-2.0-only; the exFAT patch 0126 GPL-2.0-or-later | this repo | `funeos-a105-kernel.tar.gz` |
| exFAT driver, imported (patch 0012) | linux-exfat-oot `68072a2` | GPL-2.0-or-later; the up-case table in `fs/exfat/nls.c` CC BY 4.0 | https://github.com/namjaejeon/linux-exfat-oot | `funeos-a105-kernel.tar.gz` |
| Linux exFAT fixes, backported (patches 0013 to 0038, each commit named in its patch) | 26 commits | GPL-2.0-or-later | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-a105-kernel.tar.gz` |
| Linux USB Audio Class 2 gadget function, imported (patch 0128: `f_uac2.c`, `u_audio.c`, `u_audio.h`, `u_uac2.h`, `uac_common.h` and `legacy/audio.c` in `drivers/usb/gadget`; 0129 fits it to 4.14) | v6.1.194 | GPL-2.0-or-later; `u_uac2.h` GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `funeos-a105-kernel.tar.gz` |
| Linux commits, backported (patches 0010, 0042, 0043, 0130, 0132, 0136 to 0139, 0163) | `ec841b8d73cf`, `ca8d18aa7b0f`, `1c2e54fbf1da`, `75e5b4849b81`, `548f48b66c0c`, `b8c7f7e1884e`, `47263478251b`, `cea2a1257a3b`, `78c76554c6b9`, `1a76b634da5e`, `11992b410083`, `421255afa2a5`, `c19dffc0a951` | GPL-2.0-only; `f_fs.c` and `composite.c` GPL-2.0-or-later | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-a105-kernel.tar.gz` |
| Linux code in funeOS patches 0123, 0126, 0129, 0134 and 0155 | `3af70b39fa2d`, `2b74b0a04d3e`, `028296e480c7`, `5b24c28cfe13`, `550eef0c3530`, `c6ec929595c7`, `6334b8e4553c`; `fs/fat/file.c` and `u_audio.c` of 4.14; `sound/usb/quirks.c` of 5.15.223 | GPL-2.0-only; `f_ncm.c`, `u_audio.c` and `quirks.c` GPL-2.0-or-later | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git, https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `funeos-a105-kernel.tar.gz` |
| Linux Bluetooth fixes, backported (patches 0044 to 0090, 0093 to 0096, 0100 to 0114, 0116 to 0121 and 0127, each commit named in its patch) | 105 commits | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-a105-kernel.tar.gz` |
| Vivante galcore GPU driver in Sony's tree, built in, with NXP linux-imx commits `791ea1313a06` and `51ee01ba9253` backported (patches 0002, 0003) | 6.2.4.p4.190076 | MIT or GPL-2.0-or-later, used under GPL-2.0-or-later | https://github.com/nxp-imx/linux-imx | `funeos-a105-kernel.tar.gz` |
| `wlan.ko` (`/lib/modules/4.14.78-g69dd21e/`), Qualcomm qcacld-2.0 in Sony's tree (`drivers/net/wireless/qcacld-2.0_sony`), built in the same tree | 4.5.25.4.004 | ISC, parts under BSD style terms (`NOTICE`) | https://prodgpl.blob.core.windows.net/download/Audio/20211022/gpl_source.tgz | `funeos-a105-kernel.tar.gz` |
| `u_audio.ko`, `usb_f_uac2.ko` (`/lib/modules/4.14.78-g69dd21e/`), the imported USB Audio Class 2 gadget function, built in the same tree | v6.1.194 | GPL-2.0-or-later; `u_uac2.h`, built into `usb_f_uac2.ko`, GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git | `funeos-a105-kernel.tar.gz` |

## Sony NW-A30 Series Kernel (`a30.upg`)

`recovery.img` is also included in the player updates for the NW-A30, NW-A40 and NW-A50 series, with the kernel and source files listed for each series.

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Sony's ZX300 2.02 kernel, as found (the zImage in `boot.img` and in `/usr/libexec/funeos-writer/recovery.img`) | 3.10.26 | GPL-2.0-only | https://prodgpl.blob.core.windows.net/download/Audio/NW-ZX300/linux-kernel-3.10.26.tar.gz (Sony's NW-ZX300 kernel source), https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (Sony's NW-A57 kernel source; `mtk_wmt_detect.ko`, `mtk_stp_wmt_soc.ko` and `mtk_stp_bt_soc.ko` rebuild from it with code and data equal to Sony's ZX300 2.02 ones) | `nw-zx300-linux-kernel-3.10.26.tar.gz` (sha256 `9ca98ce647656fdc3d8da3d5fdfb9353ac6d230f47e5ff962d244fe060a03442`), `nw-a57-linux-kernel-3.10.26.tar.gz` (sha256 `3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609`) |
| funeOS module build and patches (`build/a30/kmod/`: the Bluetooth, Wi-Fi, `wm_key` and exFAT patches, the build scripts and the module checks, with the exFAT driver patches 0012 to 0038 and 0126 of `build/a105/kernel/patches/`), with the tarballs below the source of every module patched or rebuilt here | this repo | GPL-2.0-only; the exFAT patches GPL-2.0-or-later | this repo | `funeos-a30-kmod.tar.gz` |
| `bluetooth.ko`, `rfcomm.ko`, `hci_vhci.ko` (`/usr/libexec/funeos-bt/`), patched (`build/a30/kmod/patches/bt/`: the local extended features read stops at page 1, and backports of the upstream L2CAP config fixes for CVE-2017-1000251 (`e860d2c904d1`), CVE-2017-1000410 (`06e7e776ca4d`), CVE-2019-3459 (`7c9cbd0b5e38`) and its follow-up CVE-2026-64403 (`687617555ced`), CVE-2019-3460 (`af3d5d1c8766`), CVE-2022-42895 (`b1a2cd50c035`), CVE-2022-45934 and CVE-2022-48947 (`bcd70260ef56`) and CVE-2026-143770 (`cb3251457da2`), the configuration answer that keeps an ERTM channel's set MTU (`042bb9603c44`, `d24e4a7fedae`), the L2CAP signalling and receive fixes for CVE-2026-99794 (`6320736af7dc`), CVE-2026-99793 (`a518b9a9ef6e`, `a9f9eeb5344f`), CVE-2026-99806 (`c1398cf11b31`), CVE-2026-99807 (`c5ebb0245fe9`), CVE-2026-98457 (`6c78a213d907`), CVE-2022-49910 (`3aff8aaca4e3`), CVE-2023-54214 (`df5703348813`), CVE-2026-31393 (`dd815e6e3918`), CVE-2026-97408 (`a40a5f922546`), CVE-2026-53208 (`dd2147335444`), CVE-2024-27399 (`adf0398cee86`), CVE-2026-63948 (`9dbd84990394`), the zero MPS fix for CVE-2026-31498 (`25f420a0d4cf`) and the disconnect response state check (`28261da8a26f`), the channel reference fix for CVE-2022-20566 (`d0be8347c623`) with the A2MP channel hold of `0d0e2d032811`, the global channel reference of `a24cce144b98` with the channel lock on a channel it finds (`8ffb929098a5`, `44f3b0fbaa9b`, and for CVE-2024-41062 `89e856e124f9`, `f1a8f402f13f`, `c531e63871c0`) and a local change for CVE-2026-45835 that checks a listener's state and socket under that lock, the listener cleanup fixes for CVE-2026-53357 (`ab1513597c6c`, with the SCO socket close part of `e1dee2c1de2b`) and CVE-2026-53358 (`8c8e620467a7`) with the socket checks of the channel callbacks for CVE-2026-45834 (`2ff1a41a912d`) and CVE-2026-31510 (`b6552e050397`) and a local one in the defer callback, the ERTM shutdown that waits for acknowledgements without the channel lock (`2baea85dec1a`, `f65468f6e26c`, `cb02a25583b5`, `e432c72c464d`, `e7456437c15a`, `04ba72e6b24f`, `9f7378a9d6ce`) with a local change for CVE-2026-139085 that closes the channel under the lock of a connection it joined meanwhile, the connection request fix for CVE-2024-36013 (`4d7b41c0e439`), the accept queue lock for CVE-2026-52918 (`e83f5e24da74`, `27bfbc21a0c0`) with a local change that dequeues a child under its socket spinlock against an RFCOMM state change that unlinks it and a SCO disconnect that zaps it, the socket kill fixes (`6c08fc896b60`, `2a154903cec2`, `20ae4089d0af`), the connection response fixes for CVE-2022-50386 (`35fcbc4243aa`) and the destination CID (`75767213f3d9`), the PSM 0 lookup fix (`f937b758a188`), the reassembled frame double free fix (`c4e5bafa6611`), a local change that hands out a deferred L2CAP channel only after its security check, with a local change that keeps a pending channel waiting on a security confirm until the link is authenticated and encrypted, a local change that refuses the Move commands while High Speed is off, the channel's connection reference for CVE-2026-64434 (`b66774b48dd9`) with its fixes for CVE-2026-90093 (`ca2c4c264986`) and CVE-2026-99239 (`86b55991d3cd`), the socket destructor fix for CVE-2021-3752 (`1bff51ea59a9`) with a local change for the same CVE and for CVE-2025-38473 that refuses a connect on a socket shut down meanwhile, a local change that creates the A2MP channel only with High Speed on, the HCI fixes for CVE-2020-26555 (`1ffc6f8cc332`, `33155c4aae52`), a local change that refuses a pairing the peer starts while the unit is not pairable, the SMP fixes for an SMP frame on a BR/EDR link (`7b9899dbcf43`, `3432711f49c3`) and for SMP frame and PDU lengths (`92381f5cd72b`, `c46b98bea569`), the SMP fix that runs the confirm and random steps without work items (`9dd4dd275f2e`), a local change for CVE-2026-98735 that ends a timed out SMP pairing by a disconnect (the approach of `1e91c29eb60c`) with the ACL scheduling lock for the same CVE (`f4845ab191a4`), the disconnect of an SSP link an Encryption Change leaves unencrypted (`8746f135bb01`), a local change that takes SMP keys only when asked for, on an encrypted link, and sends our keys only on one (in place of `b28b4943660f`), the BR/EDR minimum encryption key size for CVE-2019-9506 (`821f37666815`, `693cd8ce3f88`, `eca94432934f`, `32b50729d91f`, `04a342cc49a8`, `d5bb334a8e17`) with a local handler for a Command Status error on the key size read, the A2MP fix for CVE-2020-12352 (`eddb7732119d`) and the RFCOMM fixes for CVE-2024-26903 (`2535b848fa0f`), the freed session socket (`32333edb82fb`), CVE-2026-93783 (`b230e5bf501c`), CVE-2026-98600 (`6d91041bb38b`), CVE-2026-53254 (`23882b828c3c`), CVE-2026-90088 (`44c98fd082ea`), CVE-2026-99010 (`9d1afbf60ed5`), CVE-2026-89569 (`fba7ecf09bc4`, `759c185d0bbd`) and CVE-2026-99009 (`ac022970e9fb`), with a local change that keeps an RFCOMM DLC pending on a security confirm until the link is authenticated and encrypted) | 3.10.26 | GPL-2.0-only | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (Sony's NW-A57 kernel source, the tree every module here is built in) | `nw-a57-linux-kernel-3.10.26.tar.gz` (sha256 `3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609`), `funeos-a30-kmod.tar.gz` (`build/a30/kmod/`: the patches, the build scripts and the module checks) |
| `compat.ko`, `cfg80211.ko`, `wlan_mt.ko` (`/usr/libexec/funeos-wifi/`), built from the backports tree in the NW-A57 kernel source, `wlan_mt.ko` patched (`build/a30/kmod/patches/wifi-noise.patch`, `wifi-nowext.patch`, `wifi-testmode.patch`: it builds without the noise sampler, with no wireless extensions and with the backports test mode option, and registers no test mode command), `cfg80211.ko` and `wlan_mt.ko` patched (`build/a30/kmod/patches/wifi-connect.patch`: a backport of the upstream fix `51e13359cd5e` for a connect to another network while one is joined, and a connect that starts with the driver disconnected when no network is joined), `cfg80211.ko` patched (`build/a30/kmod/patches/wifi-sta-maxrate.patch`: a vendor field whose number is another field's in the kernel's own list is no longer sent with the signal level and link speed), and `mtk_wmt_wifi_soc.ko` (`/usr/libexec/funeos-wifi/`), built from the same source | 3.10.26, backports 3.17.1-1 | GPL by the `MODULE_LICENSE` of each source: `compat.ko` (`backports-3.17.1-1/compat/main.c:22`), `cfg80211.ko` (`backports-3.17.1-1/net/wireless/core.c:34`), `wlan_mt.ko` (`backports-3.17.1-1/drivers/net/wireless/mt_soc/conn_soc/mt_wifi/wlan/os/linux/gl_init.c:712`); `mtk_wmt_wifi_soc.ko` Dual BSD/GPL (`drivers/misc/mediatek/conn_soc/common/linux/pub/wmt_chrdev_wifi.c:34`) | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (`backports-3.17.1-1/`, `drivers/misc/mediatek/conn_soc/common/`) | `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `mtk_wmt_detect.ko`, `mtk_stp_wmt_soc.ko`, `mtk_stp_bt_soc.ko` (`/lib/modules`), Sony's ZX300 2.02 modules, as found; the build rebuilds each from the NW-A57 kernel source and checks its code and data equal | 3.10.26 | GPL by modinfo, `mtk_stp_bt_soc.ko` Dual BSD/GPL | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (`drivers/misc/mediatek/common_detect/`, `drivers/misc/mediatek/conn_soc/common/`) | `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `wm_key.ko`, `icx_usbconn.ko` (`/lib/modules`), built out of tree from Sony's `icx_key` and `icx_usbconn` sources against the NW-A57 kernel source, `wm_key.ko` patched (`build/a30/kmod/patches/icx_key/`: its probe marks each key channel's resume status unread, as Sony's ZX300 2.02 module does); Sony's ZX300 2.02 module ships where its bytes equal the build, the build's where they differ | 3.10.26 | GPL by modinfo | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/ (Sony's NW-A57 package set) | `icx_key.tar.gz` (sha256 `477e7e8cdfab2694b1613f5c2456a64ad89ee16277d80f03a67a746ddf262eba`), `icx_usbconn.tar.gz` (sha256 `a6f33fbaf027cf5a714809b9e97897047077acc7f579c94cd8aff724e212e9ff`), `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `funeos-card.ko` (`/lib/modules`), the memory card detect module of this repo (`build/a30/kmod/card/`), built out of tree against the NW-A57 kernel source | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `funeos-swi.ko` (`/lib/modules`), the module of this repo that removes a read of program code from the kernel's system call entry (`build/a30/kmod/swi/`), built out of tree against the NW-A57 kernel source | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `funeos-uac.ko` (`/lib/modules`), the module of this repo beside Sony's USB audio function (`build/a30/kmod/uac/`), built out of tree against the NW-A57 kernel source | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `funeos-ncm.ko` (`/lib/modules`), the USB network module: `f_ncm.c` and `u_ether.c` of the NW-A57 kernel source (`drivers/usb/gadget/`), patched (`build/a30/kmod/ncm/`: every length and offset in received data is checked, the two network addresses are set at the load, and unplugging during a transfer is safe; parts of it are Linux commits `2b74b0a04d3e`, `028296e480c7`, `5b24c28cfe13`, `550eef0c3530`, `c6ec929595c7`, `6334b8e4553c`), with a loader of this repo (`droid.c`), built out of tree against the NW-A57 kernel source | 3.10.26 | GPL-2.0-only; `f_ncm.c` and `u_ether.c` GPL-2.0-or-later | this repo; https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `exfat.ko` (`/lib/modules`), the exFAT driver of linux-exfat-oot `68072a2` with the NW-A105 exFAT fixes (patches 0013 to 0038 of `build/a105/kernel/patches/`, each commit named in its patch, and our own patch 0126) and the Linux 3.10 patches of `build/a30/kmod/exfat/`, built out of tree against the NW-A57 kernel source | linux-exfat-oot `68072a2`, 3.10.26 | GPL-2.0-or-later; the up-case table in `nls.c` CC BY 4.0 | https://github.com/namjaejeon/linux-exfat-oot | `funeos-a30-kmod.tar.gz` (the driver patches 0012 to 0038 and 0126, and `build/a30/kmod/exfat/`), `nw-a57-linux-kernel-3.10.26.tar.gz` |

## Sony NW-A50 Series Kernel (`a50.upg`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Sony's NW-A50 1.02 kernel, as found (the zImage in `boot.img` and in `/usr/libexec/funeos-writer/recovery.img`) | 3.10.26 | GPL-2.0-only | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (the kernel source Sony publishes for the NW-A57, an NW-A50 series model; `mtk_wmt_detect.ko`, `mtk_stp_wmt_soc.ko` and `mtk_stp_bt_soc.ko` rebuild from it equal to Sony's NW-A50 1.02 ones) | `nw-a57-linux-kernel-3.10.26.tar.gz` (sha256 `3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609`) |
| funeOS module build and patches (`build/a30/kmod/`: the Bluetooth, Wi-Fi, `wm_key` and exFAT patches, the build scripts and the module checks, with the exFAT driver patches 0012 to 0038 and 0126 of `build/a105/kernel/patches/`), with the tarballs below the source of every module patched or rebuilt here | this repo | GPL-2.0-only; the exFAT patches GPL-2.0-or-later | this repo | `funeos-a30-kmod.tar.gz` |
| `bluetooth.ko`, `rfcomm.ko`, `hci_vhci.ko` (`/usr/libexec/funeos-bt/`), built with the configuration of Sony's NW-A50 1.02 kernel and patched with the same patches as the NW-A30 series modules (`build/a30/kmod/patches/bt/`, each fix listed in the Sony NW-A30 Series Kernel section) | 3.10.26 | GPL-2.0-only | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (Sony's NW-A57 kernel source, the tree every module here is built in) | `nw-a57-linux-kernel-3.10.26.tar.gz` (sha256 `3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609`), `funeos-a30-kmod.tar.gz` (`build/a30/kmod/`: the patches, the build scripts and the module checks) |
| `compat.ko`, `cfg80211.ko`, `wlan_mt.ko` (`/usr/libexec/funeos-wifi/`), built from the backports tree in the NW-A57 kernel source with the configuration of Sony's NW-A50 1.02 kernel, `wlan_mt.ko` patched with the same patches as the NW-A30 series module (`build/a30/kmod/patches/wifi-noise.patch`, `wifi-nowext.patch`, `wifi-testmode.patch`), `cfg80211.ko` and `wlan_mt.ko` patched with the same patch (`wifi-connect.patch`), `cfg80211.ko` patched with the same patch (`wifi-sta-maxrate.patch`), and `mtk_wmt_wifi_soc.ko` (`/usr/libexec/funeos-wifi/`), built from the same source | 3.10.26, backports 3.17.1-1 | GPL by the `MODULE_LICENSE` of each source: `compat.ko` (`backports-3.17.1-1/compat/main.c:22`), `cfg80211.ko` (`backports-3.17.1-1/net/wireless/core.c:34`), `wlan_mt.ko` (`backports-3.17.1-1/drivers/net/wireless/mt_soc/conn_soc/mt_wifi/wlan/os/linux/gl_init.c:712`); `mtk_wmt_wifi_soc.ko` Dual BSD/GPL (`drivers/misc/mediatek/conn_soc/common/linux/pub/wmt_chrdev_wifi.c:34`) | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (`backports-3.17.1-1/`, `drivers/misc/mediatek/conn_soc/common/`) | `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `mtk_wmt_detect.ko`, `mtk_stp_wmt_soc.ko`, `mtk_stp_bt_soc.ko` (`/lib/modules`), Sony's NW-A50 1.02 modules, as found; the build rebuilds each from the NW-A57 kernel source and checks its code and data equal | 3.10.26 | GPL by modinfo, `mtk_stp_bt_soc.ko` Dual BSD/GPL | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (`drivers/misc/mediatek/common_detect/`, `drivers/misc/mediatek/conn_soc/common/`) | `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `wm_key.ko`, `icx_usbconn.ko` (`/lib/modules`), built out of tree from Sony's `icx_key` and `icx_usbconn` sources against the NW-A57 kernel source, `wm_key.ko` patched (`build/a30/kmod/patches/icx_key/`: its probe marks each key channel's resume status unread, as Sony's ZX300 2.02 module does); Sony's NW-A50 1.02 module ships where its bytes equal the build, the build's where they differ | 3.10.26 | GPL by modinfo | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/ (Sony's NW-A57 package set) | `icx_key.tar.gz` (sha256 `477e7e8cdfab2694b1613f5c2456a64ad89ee16277d80f03a67a746ddf262eba`), `icx_usbconn.tar.gz` (sha256 `a6f33fbaf027cf5a714809b9e97897047077acc7f579c94cd8aff724e212e9ff`), `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `funeos-card.ko` (`/lib/modules`), the memory card detect module of this repo (`build/a30/kmod/card/`), built out of tree against the NW-A57 kernel source with the configuration of Sony's NW-A50 1.02 kernel | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `funeos-swi.ko` (`/lib/modules`), the module of this repo that removes a read of program code from the kernel's system call entry (`build/a30/kmod/swi/`), built out of tree against the NW-A57 kernel source with the configuration of Sony's NW-A50 1.02 kernel | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `funeos-uac.ko` (`/lib/modules`), the module of this repo beside Sony's USB audio function (`build/a30/kmod/uac/`), built out of tree against the NW-A57 kernel source with the configuration of Sony's NW-A50 1.02 kernel | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `funeos-ncm.ko` (`/lib/modules`), the USB network module: `f_ncm.c` and `u_ether.c` of the NW-A57 kernel source (`drivers/usb/gadget/`), patched (`build/a30/kmod/ncm/`: every length and offset in received data is checked, the two network addresses are set at the load, and unplugging during a transfer is safe; parts of it are Linux commits `2b74b0a04d3e`, `028296e480c7`, `5b24c28cfe13`, `550eef0c3530`, `c6ec929595c7`, `6334b8e4553c`), with a loader of this repo (`droid.c`), built out of tree against the NW-A57 kernel source with the configuration of Sony's NW-A50 1.02 kernel | 3.10.26 | GPL-2.0-only; `f_ncm.c` and `u_ether.c` GPL-2.0-or-later | this repo; https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-a30-kmod.tar.gz`, `nw-a57-linux-kernel-3.10.26.tar.gz` |
| `exfat.ko` (`/lib/modules`), the exFAT driver of linux-exfat-oot `68072a2` with the NW-A105 exFAT fixes (patches 0013 to 0038 of `build/a105/kernel/patches/`, each commit named in its patch, and our own patch 0126) and the Linux 3.10 patches of `build/a30/kmod/exfat/`, built out of tree against the NW-A57 kernel source with the configuration of Sony's NW-A50 1.02 kernel | linux-exfat-oot `68072a2`, 3.10.26 | GPL-2.0-or-later; the up-case table in `nls.c` CC BY 4.0 | https://github.com/namjaejeon/linux-exfat-oot | `funeos-a30-kmod.tar.gz` (the driver patches 0012 to 0038 and 0126, and `build/a30/kmod/exfat/`), `nw-a57-linux-kernel-3.10.26.tar.gz` |

## Sony NW-A40 Series Kernel (`a40.upg`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, Sony's NW-A40 1.10 kernel, as found (the zImage in `boot.img` and in `/usr/libexec/funeos-writer/recovery.img`) | 3.10.26 | GPL-2.0-only | https://prodgpl.blob.core.windows.net/download/Audio/NW-ZX300/linux-kernel-3.10.26.tar.gz (the kernel source Sony publishes for the NW-A45 and NW-A47, NW-A40 series models, on its NW-ZX300 page) | `nw-zx300-linux-kernel-3.10.26.tar.gz` (sha256 `9ca98ce647656fdc3d8da3d5fdfb9353ac6d230f47e5ff962d244fe060a03442`) |
| funeOS module build and patches (`build/a30/kmod/`: the Bluetooth, Wi-Fi, `wm_key` and exFAT patches, the build scripts and the module checks, with the exFAT driver patches 0012 to 0038 and 0126 of `build/a105/kernel/patches/`), with the tarballs below the source of every module patched or rebuilt here | this repo | GPL-2.0-only; the exFAT patches GPL-2.0-or-later | this repo | `funeos-a30-kmod.tar.gz` |
| `bluetooth.ko`, `rfcomm.ko`, `hci_vhci.ko` (`/usr/libexec/funeos-bt/`), patched (`build/a30/kmod/patches/bt/`: the local extended features read stops at page 1, and backports of the upstream L2CAP config fixes for CVE-2017-1000251 (`e860d2c904d1`), CVE-2017-1000410 (`06e7e776ca4d`), CVE-2019-3459 (`7c9cbd0b5e38`) and its follow-up CVE-2026-64403 (`687617555ced`), CVE-2019-3460 (`af3d5d1c8766`), CVE-2022-42895 (`b1a2cd50c035`), CVE-2022-45934 and CVE-2022-48947 (`bcd70260ef56`) and CVE-2026-143770 (`cb3251457da2`), the configuration answer that keeps an ERTM channel's set MTU (`042bb9603c44`, `d24e4a7fedae`), the L2CAP signalling and receive fixes for CVE-2026-99794 (`6320736af7dc`), CVE-2026-99793 (`a518b9a9ef6e`, `a9f9eeb5344f`), CVE-2026-99806 (`c1398cf11b31`), CVE-2026-99807 (`c5ebb0245fe9`), CVE-2026-98457 (`6c78a213d907`), CVE-2022-49910 (`3aff8aaca4e3`), CVE-2023-54214 (`df5703348813`), CVE-2026-31393 (`dd815e6e3918`), CVE-2026-97408 (`a40a5f922546`), CVE-2026-53208 (`dd2147335444`), CVE-2024-27399 (`adf0398cee86`), CVE-2026-63948 (`9dbd84990394`), the zero MPS fix for CVE-2026-31498 (`25f420a0d4cf`) and the disconnect response state check (`28261da8a26f`), the channel reference fix for CVE-2022-20566 (`d0be8347c623`) with the A2MP channel hold of `0d0e2d032811`, the global channel reference of `a24cce144b98` with the channel lock on a channel it finds (`8ffb929098a5`, `44f3b0fbaa9b`, and for CVE-2024-41062 `89e856e124f9`, `f1a8f402f13f`, `c531e63871c0`) and a local change for CVE-2026-45835 that checks a listener's state and socket under that lock, the listener cleanup fixes for CVE-2026-53357 (`ab1513597c6c`, with the SCO socket close part of `e1dee2c1de2b`) and CVE-2026-53358 (`8c8e620467a7`) with the socket checks of the channel callbacks for CVE-2026-45834 (`2ff1a41a912d`) and CVE-2026-31510 (`b6552e050397`) and a local one in the defer callback, the ERTM shutdown that waits for acknowledgements without the channel lock (`2baea85dec1a`, `f65468f6e26c`, `cb02a25583b5`, `e432c72c464d`, `e7456437c15a`, `04ba72e6b24f`, `9f7378a9d6ce`) with a local change for CVE-2026-139085 that closes the channel under the lock of a connection it joined meanwhile, the connection request fix for CVE-2024-36013 (`4d7b41c0e439`), the accept queue lock for CVE-2026-52918 (`e83f5e24da74`, `27bfbc21a0c0`) with a local change that dequeues a child under its socket spinlock against an RFCOMM state change that unlinks it and a SCO disconnect that zaps it, the socket kill fixes (`6c08fc896b60`, `2a154903cec2`, `20ae4089d0af`), the connection response fixes for CVE-2022-50386 (`35fcbc4243aa`) and the destination CID (`75767213f3d9`), the PSM 0 lookup fix (`f937b758a188`), the reassembled frame double free fix (`c4e5bafa6611`), a local change that hands out a deferred L2CAP channel only after its security check, with a local change that keeps a pending channel waiting on a security confirm until the link is authenticated and encrypted, a local change that refuses the Move commands while High Speed is off, the channel's connection reference for CVE-2026-64434 (`b66774b48dd9`) with its fixes for CVE-2026-90093 (`ca2c4c264986`) and CVE-2026-99239 (`86b55991d3cd`), the socket destructor fix for CVE-2021-3752 (`1bff51ea59a9`) with a local change for the same CVE and for CVE-2025-38473 that refuses a connect on a socket shut down meanwhile, a local change that creates the A2MP channel only with High Speed on, the HCI fixes for CVE-2020-26555 (`1ffc6f8cc332`, `33155c4aae52`), a local change that refuses a pairing the peer starts while the unit is not pairable, the SMP fixes for an SMP frame on a BR/EDR link (`7b9899dbcf43`, `3432711f49c3`) and for SMP frame and PDU lengths (`92381f5cd72b`, `c46b98bea569`), the SMP fix that runs the confirm and random steps without work items (`9dd4dd275f2e`), a local change for CVE-2026-98735 that ends a timed out SMP pairing by a disconnect (the approach of `1e91c29eb60c`) with the ACL scheduling lock for the same CVE (`f4845ab191a4`), the disconnect of an SSP link an Encryption Change leaves unencrypted (`8746f135bb01`), a local change that takes SMP keys only when asked for, on an encrypted link, and sends our keys only on one (in place of `b28b4943660f`), the BR/EDR minimum encryption key size for CVE-2019-9506 (`821f37666815`, `693cd8ce3f88`, `eca94432934f`, `32b50729d91f`, `04a342cc49a8`, `d5bb334a8e17`) with a local handler for a Command Status error on the key size read, the A2MP fix for CVE-2020-12352 (`eddb7732119d`) and the RFCOMM fixes for CVE-2024-26903 (`2535b848fa0f`), the freed session socket (`32333edb82fb`), CVE-2026-93783 (`b230e5bf501c`), CVE-2026-98600 (`6d91041bb38b`), CVE-2026-53254 (`23882b828c3c`), CVE-2026-90088 (`44c98fd082ea`), CVE-2026-99010 (`9d1afbf60ed5`), CVE-2026-89569 (`fba7ecf09bc4`, `759c185d0bbd`) and CVE-2026-99009 (`ac022970e9fb`), with a local change that keeps an RFCOMM DLC pending on a security confirm until the link is authenticated and encrypted) | 3.10.26 | GPL-2.0-only | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (Sony's NW-A57 kernel source, the tree every module here is built in) | `nw-a57-linux-kernel-3.10.26.tar.gz` (sha256 `3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609`), `funeos-a30-kmod.tar.gz` (`build/a30/kmod/`: the patches, the build scripts and the module checks) |
| `compat.ko`, `cfg80211.ko`, `wlan_mt.ko` (`/usr/libexec/funeos-wifi/`), built from the backports tree in the NW-A57 kernel source with the configuration of Sony's NW-A40 1.10 kernel, `wlan_mt.ko` patched with the same patches as the NW-A30 series module (`build/a30/kmod/patches/wifi-noise.patch`, `wifi-nowext.patch`, `wifi-testmode.patch`), `cfg80211.ko` and `wlan_mt.ko` patched with the same patch (`wifi-connect.patch`), `cfg80211.ko` patched with the same patch (`wifi-sta-maxrate.patch`), and `mtk_wmt_wifi_soc.ko` (`/usr/libexec/funeos-wifi/`), built from the same source | 3.10.26, backports 3.17.1-1 | GPL by the `MODULE_LICENSE` of each source: `compat.ko` (`backports-3.17.1-1/compat/main.c:22`), `cfg80211.ko` (`backports-3.17.1-1/net/wireless/core.c:34`), `wlan_mt.ko` (`backports-3.17.1-1/drivers/net/wireless/mt_soc/conn_soc/mt_wifi/wlan/os/linux/gl_init.c:712`); `mtk_wmt_wifi_soc.ko` Dual BSD/GPL (`drivers/misc/mediatek/conn_soc/common/linux/pub/wmt_chrdev_wifi.c:34`) | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (`backports-3.17.1-1/`, `drivers/misc/mediatek/conn_soc/common/`) | `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `mtk_wmt_detect.ko`, `mtk_stp_wmt_soc.ko` (`/lib/modules`), Sony's NW-A40 1.10 modules, as found | 3.10.26 | GPL by modinfo | https://prodgpl.blob.core.windows.net/download/Audio/NW-ZX300/linux-kernel-3.10.26.tar.gz (the kernel source Sony publishes for the NW-A45 and NW-A47, on its NW-ZX300 page: `drivers/misc/mediatek/common_detect/`, `drivers/misc/mediatek/conn_soc/common/`) | `nw-zx300-linux-kernel-3.10.26.tar.gz` (sha256 `9ca98ce647656fdc3d8da3d5fdfb9353ac6d230f47e5ff962d244fe060a03442`) |
| `mtk_stp_bt_soc.ko` (`/lib/modules`), Sony's NW-A40 1.10 module, as found, with its code and data checked equal to a rebuild from the NW-A57 kernel source | 3.10.26 | Dual BSD/GPL by modinfo | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz (`drivers/misc/mediatek/conn_soc/common/`) | `nw-a57-linux-kernel-3.10.26.tar.gz` (sha256 `3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609`), `funeos-a30-kmod.tar.gz` |
| `wm_key.ko`, `icx_usbconn.ko` (`/lib/modules`), built out of tree from Sony's `icx_key` and `icx_usbconn` sources against the NW-A57 kernel source, `wm_key.ko` patched (`build/a30/kmod/patches/icx_key/`: its probe marks each key channel's resume status unread, as Sony's ZX300 2.02 module does); Sony's NW-A40 1.10 module ships where its bytes equal the build, the build's where they differ | 3.10.26 | GPL by modinfo | https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/ (Sony's NW-A57 package set) | `icx_key.tar.gz` (sha256 `477e7e8cdfab2694b1613f5c2456a64ad89ee16277d80f03a67a746ddf262eba`), `icx_usbconn.tar.gz` (sha256 `a6f33fbaf027cf5a714809b9e97897047077acc7f579c94cd8aff724e212e9ff`), `nw-a57-linux-kernel-3.10.26.tar.gz`, `funeos-a30-kmod.tar.gz` |
| `funeos-card.ko` (`/lib/modules`), the memory card detect module of this repo (`build/a30/kmod/card/`), built out of tree against the NW-ZX300 kernel source with the configuration of Sony's NW-A40 1.10 kernel | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-zx300-linux-kernel-3.10.26.tar.gz` |
| `funeos-swi.ko` (`/lib/modules`), the module of this repo that removes a read of program code from the kernel's system call entry (`build/a30/kmod/swi/`), built out of tree against the NW-ZX300 kernel source with the configuration of Sony's NW-A40 1.10 kernel | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-zx300-linux-kernel-3.10.26.tar.gz` |
| `funeos-uac.ko` (`/lib/modules`), the module of this repo beside Sony's USB audio function (`build/a30/kmod/uac/`), built out of tree against the NW-ZX300 kernel source with the configuration of Sony's NW-A40 1.10 kernel | this repo | GPL-2.0-only | this repo | `funeos-a30-kmod.tar.gz`, `nw-zx300-linux-kernel-3.10.26.tar.gz` |
| `funeos-ncm.ko` (`/lib/modules`), the USB network module: `f_ncm.c` and `u_ether.c` of the NW-ZX300 kernel source (`drivers/usb/gadget/`), patched (`build/a30/kmod/ncm/`: every length and offset in received data is checked, the two network addresses are set at the load, and unplugging during a transfer is safe; parts of it are Linux commits `2b74b0a04d3e`, `028296e480c7`, `5b24c28cfe13`, `550eef0c3530`, `c6ec929595c7`, `6334b8e4553c`), with a loader of this repo (`droid.c`), built out of tree against the NW-ZX300 kernel source with the configuration of Sony's NW-A40 1.10 kernel | 3.10.26 | GPL-2.0-only; `f_ncm.c` and `u_ether.c` GPL-2.0-or-later | this repo; https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-a30-kmod.tar.gz`, `nw-zx300-linux-kernel-3.10.26.tar.gz` |
| `exfat.ko` (`/lib/modules`), the exFAT driver of linux-exfat-oot `68072a2` with the NW-A105 exFAT fixes (patches 0013 to 0038 of `build/a105/kernel/patches/`, each commit named in its patch, and our own patch 0126) and the Linux 3.10 patches of `build/a30/kmod/exfat/`, built out of tree against the NW-A57 kernel source with the configuration of Sony's NW-A40 1.10 kernel | linux-exfat-oot `68072a2`, 3.10.26 | GPL-2.0-or-later; the up-case table in `nls.c` CC BY 4.0 | https://github.com/namjaejeon/linux-exfat-oot | `funeos-a30-kmod.tar.gz` (the driver patches 0012 to 0038 and 0126, and `build/a30/kmod/exfat/`), `nw-a57-linux-kernel-3.10.26.tar.gz` |

## HiBy M500 Kernel (`m500.upt`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Linux, the Android common kernel, tag `android13-5.15-2024-09_r1` (commit `a5cbf9472ba5`; the `Image` in `boot.img`) | 5.15.153 | GPL-2.0-only; the exFAT up-case table in `fs/exfat/nls.c` CC BY 4.0 | https://android.googlesource.com/kernel/common, the tag's `git archive --format=tar` output android13-5.15-2024-09_r1.tar, sha256 `c066b029b63e3d9c83abf84fac0c1b074b1fbdd463cdd02c36a6eed82e85eb3c` | `funeos-m500-kernel.tar.gz` (the patched tree as `common/`, `build/m500/kernel/` as `kernel/`: patches, the module certificate, build scripts and the kernel table) |
| funeOS kernel patches and build scripts (`build/m500/kernel/`) | this repo | GPL-2.0-only | this repo | `funeos-m500-kernel.tar.gz` |
| Linux WCN3950 Bluetooth support, backported (patches 0001 and 0002) | `1e61db4fe7c3` | GPL-2.0-only | https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git | `funeos-m500-kernel.tar.gz` |
| Linux ath10k driver, `qmi.c` and `qmi_wlfw_v01.{c,h}`, reference for the messages `funeos-m500vendor` sends to the Wi-Fi firmware | `a5cbf9472ba5` | ISC | https://android.googlesource.com/kernel/common | `funeos-m500-kernel.tar.gz` |
| Linux Bluetooth driver, `btqca.c`, reference for how `funeos-m500bt` reads the Bluetooth settings file | `a5cbf9472ba5` | GPL-2.0-only | https://android.googlesource.com/kernel/common | `funeos-m500-kernel.tar.gz` |

## Sony NW-A30, NW-A40 and NW-A50 Series GNU C Library and GCC Runtime (`/lib/arm-linux-gnueabihf`)

| Component | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| GNU C Library, Ubuntu's `libc6` armhf build, unchanged: `ld-2.23.so`, `libc-2.23.so`, `libdl-2.23.so`, `libpthread-2.23.so`, `libm-2.23.so`, `librt-2.23.so` | 2.23-0ubuntu11.3 | LGPL-2.1-or-later; some files under the other terms in `glibc.txt` | https://launchpad.net/ubuntu/+source/glibc/2.23-0ubuntu11.3 | `glibc_2.23.orig.tar.xz`, `glibc_2.23-0ubuntu11.3.debian.tar.xz` (fetched by `build/pkg/glibc.sh`) |
| GCC runtime library `libgcc_s.so.1`, Ubuntu's `libgcc1` armhf build, unchanged | 6.0.1-0ubuntu1 (source package `gccgo-6`) | GPL-3.0-or-later with the GCC Runtime Library Exception (`libgcc.txt`) | https://launchpad.net/ubuntu/+source/gccgo-6/6.0.1-0ubuntu1 | `gccgo-6_6.0.1.orig.tar.gz`, `gccgo-6_6.0.1-0ubuntu1.diff.gz`, `gccgo-6_6.0.1-0ubuntu1.dsc` (fetched by `build/pkg/glibc.sh`) |

## Overlay Files

| File | Derived from | License |
|---|---|---|
| `/etc/funeos-bt/system.conf` | dbus 1.16.2 `bus/system.conf.in` | AFL-2.1 or GPL-2.0-or-later |
| `/etc/funeos-bt/system.d/bluetooth.conf` | BlueZ 5.87 `src/bluetooth.conf` | GPL-2.0-or-later |
| `/etc/funeos-bt/main.conf.in` | BlueZ 5.87 `src/main.conf` | GPL-2.0-or-later |
| `/etc/funeos-bt/system.d/org.bluealsa.conf` | bluez-alsa 5.0.0 `src/bluealsa.conf.in` | MIT |
| `/usr/share/alsa/` (AP80, and V1 and R1 development images) | alsa-lib 1.2.16.1 `src/conf/` | LGPL-2.1-or-later |
| `/etc/inittab` (V1, R1) | Buildroot 2020.02.1 `package/busybox/inittab` (Copyright (C) 2001 Erik Andersen) | GPL-2.0-or-later |
| `/etc/mdev.conf` (V1, R1) | Buildroot 2020.02.1 `package/busybox/mdev.conf` | GPL-2.0-or-later |
| `/usr/libexec/funeos-wifi/udhcpc.script` (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, HiBy M500, HiBy R4) | Buildroot 2020.02.1 `package/busybox/udhcpc.script` | GPL-2.0-or-later |
| `/etc/mke2fs.conf` (NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, HiBy M500, HiBy R4), `/usr/share/funeos/mke2fs.conf` (HiBy M500 `init_boot`) | e2fsprogs 1.47.1 `misc/mke2fs.conf.in`, trimmed | GPL-2.0-only |

## CA Certificates (TempoTec V1, HiBy R1, Sony NW-A105, iBasso DX160, HiBy M500 and Sony NW-A30, NW-A40 and NW-A50 Series)

| Data | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Mozilla root certificates (`/usr/share/funeos/ca.der`, `ca.idx`) | 2026-10-20, 118 roots | MPL-2.0 | https://curl.se/docs/caextract.html | `cacert-2026-10-20.pem` |

## Fonts

The faces are in `/usr/share/funeos/fonts` unless a row gives another path. The NW-A30, NW-A40 and NW-A50 series web
UI carries its own copies of four Selawik faces in `/usr/libexec/funeos-web/fonts`.

| Font | Version | License | Upstream | Source asset |
|---|---|---|---|---|
| Selawik (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4; the NW-A30, NW-A40 and NW-A50 series web UI also carries copies in `/usr/libexec/funeos-web/fonts`) | 1.01 | OFL-1.1 | https://github.com/microsoft/Selawik | `OFL.txt` installed next to the faces (in `/usr/share/funeos/fonts`, for the web UI copies too) |
| Noto Sans Regular, subset to `player/gfx/fontletter.txt` (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4) | 2.015 | OFL-1.1 | https://github.com/notofonts/latin-greek-cyrillic | `NotoSans-OFL.txt` installed next to the face |
| Noto Sans Arabic (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4) | 2.013 | OFL-1.1 | https://github.com/notofonts/arabic | `NotoSansArabic-OFL.txt` installed next to the faces |
| Noto Sans Hebrew (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4) | 3.001 | OFL-1.1 | https://github.com/notofonts/hebrew | `NotoSansHebrew-OFL.txt` installed next to the faces |
| Noto Sans Thai Light and Regular (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4) | 2.002 | OFL-1.1 | https://github.com/notofonts/thai | `NotoSansThai-OFL.txt` installed next to the faces |
| Noto Sans Devanagari Regular (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4) | 2.007 | OFL-1.1 | https://github.com/notofonts/devanagari | `NotoSansDevanagari-OFL.txt` installed next to the face |
| Noto Sans Lao Regular (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4) | 2.003 | OFL-1.1 | https://github.com/notofonts/lao | `NotoSansLao-OFL.txt` installed next to the face |
| Noto Serif JP Regular, subset to `player/gfx/fontserif.txt` (V1, R1, NW-A105, DX160, NW-A30, NW-A40 and NW-A50 series, AP80, HiBy M500, HiBy R4) | 2.003 | OFL-1.1 | https://github.com/notofonts/noto-cjk | `NotoSerifJP-OFL.txt` installed next to the face |
| Gabarito Regular, Medium, SemiBold, Bold and ExtraBold (NW-A105, HiBy M500) | 1.000, gabarito `1f3fb39d` | OFL-1.1 | https://github.com/naipefoundry/gabarito | `Gabarito-OFL.txt` installed next to the faces |
| Noto Sans S Chinese DemiLight (`/usr/resource/fonts/default.otf`; the stock file on the V1, R1 and AP80) | 1.000, noto-cjk `a384263c` | Apache-2.0 | https://github.com/googlefonts/noto-cjk | `noto-cjk-a384263c-LICENSE` |
| NanumGothic Bold (`/usr/resource/fonts/Korean.ttf`; Debian fonts-nanum 20140930-1 on the NW-A105, DX160, HiBy M500, HiBy R4 and the NW-A30, NW-A40 and NW-A50 series, the stock file on the AP80, a modified subset of the stock file named funeOS Hangul on the V1 and R1) | 3.020 | OFL-1.1 | https://sources.debian.org/src/fonts-nanum/20140930-1/ | `fonts-nanum-20140930-1-copyright` |

- Copyright 2015, Microsoft Corporation (www.microsoft.com), with Reserved Font Name Selawik.
- Noto Sans: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic).
- Noto Sans Arabic: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/arabic).
- Noto Sans Hebrew: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/hebrew).
- Noto Sans Thai: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/thai).
- Noto Sans Devanagari: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/devanagari).
- Noto Sans Lao: Copyright 2022 The Noto Project Authors (https://github.com/notofonts/lao).
- Noto Serif JP: Copyright © 2017-2024 Adobe (http://www.adobe.com/).
- Gabarito: Copyright 2023 The Gabarito Project Authors (https://github.com/naipefoundry/gabarito).
- Noto Sans CJK: Copyright © 2014 Adobe Systems Incorporated.
- NanumGothic Bold, the stock file: Copyright 2011 NHN Corporation. Font designed by Sandoll Communications Inc.
  funeOS Hangul is a modified version of it under the same license.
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
| stb_truetype, patched (`player/gfx/patches/`) | `6e9f34d5` | MIT or Unlicense | https://github.com/nothings/stb | `stb_truetype.h` |

## Stock Components

These parts of the images are not built here.

- V1 and R1: the stock binary kernel modules in `/module_driver`, glibc and the rest of the stock userland, the Wi-Fi
  and Bluetooth firmware, the stock fonts
- V1: the stock HBC3000 FPGA configuration (`hbc3000.fw`), cut at build from the stock `sa_sound_hbc3000.ko`
- V1 and R1: the stock `cywdhd.ko` (Broadcom DHD 1.363.125.19 with the vendor's Bluetooth power driver, modinfo
  `license=GPL and additional rights` and `license=GPL v2`), its failed load exit patched at build to unregister its
  Bluetooth power device and driver (`build/lib/cywdhdfix.py`), with no source offer
- V1 and R1: the AIC8800D80 firmware from the AICSemi archive, with no license text
- AP80: from the stock rootfs, whose `/etc/os-release` names Buildroot 2014.05:
  - the boot scripts `/init`, `/etc/init.d/rcS`, `S10mdev` and `S20urandom`, and the tables `/etc/inittab`
    (Copyright (C) 2001 Erik Andersen), `/etc/mdev.conf` and `/etc/fstab`, each a text file with no license text
  - the other text files in `/etc`, the time zone data `/etc/localtime`, the `/usr/share/terminfo` entries and the fonts `default.otf` and `Korean.ttf`
  - `csr8811.psr`, the settings and patches for the CSR8811 Bluetooth chip, with no license text
- HiBy M500: in `init_boot.img`, these kernel modules of HiBy's firmware 1.10, which the funeOS init loads, each pinned
  by sha256 in `build/m500/init/mods.sha256`, with no source offer:
  - the touch driver `gt9xx.ko`, `cnss_utils.ko`, the Bluetooth power driver `btpower.ko` and the Bluetooth SLIMbus
    driver `bt_fm_slim.ko` (each modinfo `license=GPL v2`)
  - the GPU driver `msm_kgsl.ko` (modinfo `license=GPL v2`)
  - the audio drivers `q6_pdr_dlkm.ko`, `q6_notifier_dlkm.ko`, `snd_event_dlkm.ko`, `gpr_dlkm.ko`, `spf_core_dlkm.ko`,
    `audpkt_ion_dlkm.ko`, `audio_pkt_dlkm.ko`, `q6_dlkm.ko`, `adsp_loader_dlkm.ko`, `audio_prm_dlkm.ko`,
    `pinctrl_lpi_dlkm.ko`, `swr_dlkm.ko`, `swr_ctrl_dlkm.ko`, `wcd_core_dlkm.ko`, `mbhc_dlkm.ko`, `wcd9xxx_dlkm.ko`,
    `stub_dlkm.ko`, `pm2250_spmi_dlkm.ko`, `rouleur_dlkm.ko`, `wcd937x_dlkm.ko`, `aw883xx_dlkm.ko`,
    `bolero_cdc_dlkm.ko`, `machine_dlkm.ko`, `rouleur_slave_dlkm.ko`, `va_macro_dlkm.ko`, `tx_macro_dlkm.ko`,
    `rx_macro_dlkm.ko`, `wsa881x_analog_dlkm.ko` and `wcd937x_slave_dlkm.ko` (each modinfo `license=GPL v2`)
  - the audio drivers `sa_sound_settings_dlkm.ko`, `cs43198_dlkm.ko`, `hiby_m500_plat_dlkm.ko` and
    `sa_sound_switch_dlkm.ko` (each modinfo `license=GPL`)
- HiBy M500: in `init_boot.img`, the charger driver `mp2731_charger.ko` of HiBy's firmware 1.41 (modinfo
  `license=GPL`), pinned in the same file, with no source offer
- HiBy M500: the Adreno 610 firmware (`a610_zap.*`, `a630_sqe.fw`), Qualcomm's Adreno libraries and Android's
  `libc++.so` are not in the image. They stay on the unit's own `vendor` and `system` partitions, and the funeOS init
  mounts `vendor` read only and copies `libc++.so` to RAM at each start
- HiBy M500: the WCN3950 Bluetooth firmware (`cmbtfw13.tlv`, `cmnv13s.bin`) is not in the image. The firmware stays on
  the unit's own `bluetooth` partition, and funeos-bt copies it to RAM at each start, with the unit's Bluetooth
  address written into the RAM copy of `cmnv13s.bin`
- HiBy M500: the WCN3950 Wi-Fi firmware (`modem.*`, `wlanmdsp.mbn`, `bdwlan.*`), its settings (`WCNSS_qcom_cfg.ini`) and
  HiBy's Wi-Fi modules (`qca_cld3_wlan.ko`, `icnss2.ko`, `cfg80211.ko`, `cnss_nl.ko`, `cnss_prealloc.ko` and
  `wlan_firmware_service.ko`) are not in the image. They stay on the unit's own `modem`, `vendor` and `vendor_dlkm`
  partitions, and funeos-wifi copies the modules to RAM when Wi-Fi first starts
- NW-A105: the Wi-Fi and QCA Bluetooth firmware stay on the unit's own vendor partition and load from
  `/vendor/firmware`; the image holds only two links to the Bluetooth files (`rampatch_tlv_3.2.tlv`,
  `nvm_tlv_3.2.bin`) in `/lib/firmware/qca/`
- NW-A105: Sony's audio library `audio.primary.icx1293.so`, its DSEE HX files `DseeAi_ICX1295.bin` and
  `DseeAi_ICX1295.dcfg` and its Vinyl Processor file `vinylcoeff.csv` stay on the unit's own vendor partition and load
  from there; no image holds them
- DX160: iBasso's 4.4.103 kernel and dtb from each iBasso firmware the installer supports (1.05.162 and 1.09.350),
  with no source offer, the dtb with one patch: a `bt-wake-host-pull` pin group that pulls the Bluetooth host wake pin
  (gpio3 7) down (`build/dx160/hooks.sh`)
- DX160: the exFAT recommended up-case table in iBasso's kernel, under CC BY 4.0
- DX160: from the 1.09 OTA vendor tree `bcmdhd.ko` (DHD 1.579.77.41.2, modinfo `license=GPL and additional rights`),
  with no source offer, `fw_bcm43455c0_ag.bin`, `nvram_ap6255.txt` and `BCM4345C0.hcd` for the AP6255,
  `fw_bcm43456c5_ag.bin`, `nvram_ap6256.txt` and `BCM4345C5.hcd` for the AP6256, the six firmware files with no license
  text
- NW-A30 series: Sony's ZX300 2.02 kernel and its TEE, as found; the kernel and its GPL modules are listed with their
  sources in Sony NW-A30 Series Kernel above, and the TEE has no license text
- NW-A30 series: the ZX300 2.02 kernel modules `icx_nvp_emmc.ko`, `cxd3778gf_dnc_core.ko` and `icx_usbscsi.ko`, as
  found, in `/lib/modules`, Sony's, proprietary by their modinfo
- NW-A50 series: Sony's NW-A50 1.02 kernel and its TEE, as found; the kernel and its GPL modules are listed with their
  sources in Sony NW-A50 Series Kernel above, and the TEE has no license text
- NW-A50 series: the NW-A50 1.02 kernel modules `icx_nvp_emmc.ko`, `cxd3778gf_dnc_core.ko` and `icx_usbscsi.ko`, as
  found, in `/lib/modules`, Sony's, proprietary by their modinfo
- NW-A30 and NW-A50 series: from Sony's NW-A50 1.02 system, in `/system` but the Wi-Fi power table in `/etc`, each as
  found and pinned by sha256 in `build/a30/stockfiles.txt`:
  - `libcutils.so` and `liblog.so` (Apache-2.0) and `libglibc_bridge.so` (BSD-3-Clause), from The Android Open Source
    Project, by Sony's notice in that system (`/system/etc/NOTICE.html.gz`)
  - the Arm Mali user driver `libMali_linux.so`, MediaTek's connectivity tools `wmt_loader` and `6620_launcherA`, and
    from its boot ramdisk `libc++.so.1.0` and `libcxxrt.so.1`: neither the files nor Sony's notice state a license
  - with no license text: the connectivity firmware (`WMT_SOC.cfg`, `ROMv2_lm_patch_1_0_hdr.bin`,
    `ROMv2_lm_patch_1_1_hdr.bin`), the codec tables `ov_1291.tbl` and `tc_1291.tbl`, the Wi-Fi firmware
    `WIFI_RAM_CODE_8590` and MediaTek's Wi-Fi power table `MT6625L_SingleSKU_000.dat`
- NW-A30, NW-A40 and NW-A50 series: Sony's sound effect library `libSoundServiceFw.so`, its DSEE HX files
  `DseeAi_HP_ICX1291.bin` and `DseeAi_HP_ICX1291.dcfg` and its Vinyl Processor file `vinylcoeff.csv`, from Sony's NW-A50
  1.02 system, in `/usr/lib/funeos/fx`, each as found and pinned by sha256 in `build/a30/stockfiles.txt`, with no
  license text
- NW-A40 series: Sony's NW-A40 1.10 kernel and its TEE, as found; the kernel and its GPL modules are listed with their
  sources in Sony NW-A40 Series Kernel above, and the TEE has no license text
- NW-A40 series: the NW-A40 1.10 kernel modules `icx_nvp_emmc.ko`, `cxd3778gf_dnc_core.ko` and `icx_usbscsi.ko`, as
  found, in `/lib/modules`, Sony's, proprietary by their modinfo
- NW-A40 series: from Sony's NW-A40 1.10 system, in `/system`, each as found and pinned by sha256 in
  `build/a30/stockfiles.txt`:
  - `libcutils.so` and `liblog.so` (Apache-2.0) and `libglibc_bridge.so` (BSD-3-Clause), from The Android Open Source
    Project, by Sony's notice in that system (`/system/etc/NOTICE.html.gz`)
  - the Arm Mali user driver `libMali_linux.so` and MediaTek's connectivity tools `wmt_loader` and `6620_launcherA`:
    neither the files nor Sony's notice state a license
  - with no license text: the connectivity firmware (`WMT_SOC.cfg`, `ROMv2_lm_patch_1_0_hdr.bin`,
    `ROMv2_lm_patch_1_1_hdr.bin`) and the codec tables `ov_1290.tbl` and `tc_1290.tbl`
- NW-A40 series: from Sony's NW-A50 1.02 system, the Wi-Fi firmware `WIFI_RAM_CODE_8590` in `/system` and MediaTek's
  Wi-Fi power table `MT6625L_SingleSKU_000.dat` in `/etc`, as found and pinned by sha256 in `build/a30/stockfiles.txt`,
  with no license text

## Copyright Notices

- FDK AAC: © Copyright 1995 - 2018 Fraunhofer-Gesellschaft zur Förderung der angewandten Forschung e.V.
  All rights reserved.
- ALAC: Copyright (c) 2011 Apple Inc. All rights reserved.
- libogg, Tremor: Copyright (c) 2002, Xiph.org Foundation.
- Opus: Copyright 2001-2023 Xiph.Org, Skype Limited, Octasic, Jean-Marc Valin, Timothy B. Terriberry, CSIRO, Gregory
  Maxwell, Mark Borgerding, Erik de Castro Lopo, Mozilla, Amazon. Copyright (c) 2013, Koen Vos. All rights reserved.
  Copyright (c) 2013 Parrot, Copyright (c) 2014 Vidyo, Copyright (c) 2017 Google Inc.
- opusfile: Copyright (c) 1994-2013 Xiph.Org Foundation and contributors.
- WavPack: Copyright (c) 1998 - 2026 David Bryant, Copyright (c) 1998 - 2013 Conifer Software. All rights reserved.
- tinyalsa: Copyright 2011, The Android Open Source Project, Copyright (c) 2019-2020, The Linux Foundation.
- libjpeg-turbo: Copyright (C)2009-2023 D. R. Commander. All Rights Reserved. Copyright (C)2015 Viktor Szathmáry.
  All Rights Reserved. This software is based in part on the work of the Independent JPEG Group (copyright (C)
  1991-2020, Thomas G. Lane, Guido Vollbeding). Copyright (C) 2015, 2020 Google, Inc., 2019-2020 Arm Limited, 2015-2016,
  2018 Matthieu Darbois, 2011-2016 Siarhei Siamashka, 2015 Intel Corporation, 2013-2014 Linaro Limited, 2013-2014 MIPS
  Technologies, Inc., 2009, 2012 Pierre Ossman for Cendio AB, 2009-2011 Nokia Corporation and/or its subsidiary(-ies),
  1999-2006 MIYASAKA Masaru, and the other holders its sources name.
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
- Unicode data in the tables funeOS generates: `player/lib/unitab.h` (the Unicode 16.0.0 character database),
  `player/gfx/fontcase.h` (the Unicode 16.0.0 `UnicodeData.txt` in FriBidi's `gen.tab/unidata/`),
  `player/ui/nfdbase.h` (the Unicode 17.0.0 `UnicodeData.txt`), `kOrient` in `player/gfx/shape.cpp` (Unicode Standard
  Annex #50) and `player/net/jahan.h` (Unihan 18.0.0 and Microsoft's `CP932.TXT` from the Unicode Public directory):
  Copyright © 1991-2026 Unicode, Inc., under the Unicode License v3 (in `unicode.txt`).
- Unicode data in the tables of GLib (`glib/gunichartables.h`) and PCRE2 (`src/pcre2_ucd.c`), both from the Unicode
  17.0.0 character database: Copyright © 1991-2026 Unicode, Inc., under the Unicode License v3 (in `unicode.txt`).
- JIS X 0213:2004 vs Unicode mapping table, in `player/net/jahan.h`: Copyright (C) 2001 earthian@tama.or.jp, All
  Rights Reserved. Copyright (C) 2001 I'O, All Rights Reserved. Copyright (C) 2006, 2009 Project X0213, All Rights
  Reserved. You can use, modify, distribute this table freely.
- QR Code generator: Copyright (c) Project Nayuki.
- exFAT recommended up-case table: the exFAT File System Specification, Copyright (c) Microsoft Corporation, under CC BY
  4.0 (https://creativecommons.org/licenses/by/4.0/).
- xorshift: George Marsaglia, "Xorshift RNGs", Journal of Statistical Software 8(14), 2003, under CC BY 3.0
  (https://creativecommons.org/licenses/by/3.0/).
- musl: Copyright © 2005-2020 Rich Felker, et al.
- BlueZ: Copyright (C) 2002-2011 Marcel Holtmann, 2011-2025 Intel Corporation, 2001-2011 Nokia Corporation, 2012-2015
  Google Inc., 2020-2021 Google LLC, 2023-2025 NXP, 2000-2001 Qualcomm Incorporated, 2002-2003 Maxim Krasnyansky,
  2002-2003 Stephen Crane, 2011-2013 BMW Car IT GmbH, 2007-2012 Texas Instruments, Inc., 2025 Pauli Virtanen, and the
  other holders its sources name.
- GLib: Copyright (C) 1995-1998 Peter Mattis, Spencer Kimball and Josh MacDonald, 1997-2007 Tim Janik, 1998-2025 Red
  Hat, Inc., 2008-2012 Codethink Limited, 2008-2025 Collabora, Ltd., 2011-2024 Canonical Ltd., 2007-2015 Ryan Lortie,
  2008 Christian Kellner and Samuel Cormier-Iijima, 1991-2019 Free Software Foundation, Inc., 2005-2018 Emmanuele
  Bassi, 2000-2017 Julian Seward, and the other holders its sources name.
- dbus: Copyright (C) 2002-2008 Red Hat, Inc., 2002-2003 CodeFactory AB, 2006-2019 Collabora Ltd., 2011-2012 Nokia
  Corporation, 2006-2016 Ralf Habacker, 1991-1993 The Regents of the University of California, 1994 Sun Microsystems,
  Inc., 1995 A.M. Kuchling, 2008 Benjamin Reed, and the other holders its sources name.
- SBC: Copyright (C) 2004-2010 Marcel Holtmann, 2008-2010 Nokia Corporation, 2004-2005 Henryk Ploetz, 2005-2008 Brad
  Midgley, 2012-2020 Intel Corporation, 2010 Keith Mok.
- libopenaptx: Copyright (C) 2017 Aurelien Jacobs, 2018-2021 Pali Rohár.
- alsa-lib: Copyright (c) 1998-2025 Jaroslav Kysela, 2000-2003 Abramo Bagnara, 1998-2015 Takashi Iwai, 2016 Thomas
  Klausner, 2000-2002 Richard W.E. Furse, Paul Barton-Davis, Stefan Westerfeld, 1999 Uros Bizjak, 1992 Stichting
  Mathematisch Centrum, Amsterdam.
- alsa-utils: Copyright (c) 1999-2000 Jaroslav Kysela, 2010 Clemens Ladisch.
- bluez-alsa: Copyright (c) 2016-2025 BlueALSA developers.
- PCRE2: Copyright (c) 1997-2007 University of Cambridge, Copyright (c) 2007-2024 Philip Hazel, Copyright (c)
  2010-2024 Zoltan Herczeg, Copyright (c) 2009-2024 Zoltan Herczeg (SLJIT).
- libffi: Copyright (c) 1996-2026 Anthony Green, Red Hat, Inc and others.
- libldac: Copyright (C) 2003 - 2017 Sony Corporation.
- libldac decoder: Copyright (C) 2003 - 2021 Sony Corporation.
- ldacBT: Copyright 2018-2019 Huang-Huang Bao.
- uMTP-Responder: Copyright (c) 2018 - 2025 Viveris Technologies, Copyright (C) 2003 David Brownell, Copyright (C) 2010
  The Android Open Source Project.
- BusyBox: Copyright (C) 1999-2005 Erik Andersen, 2006-2019 Denys Vlasenko, 2003-2008 Rob Landley, 2001-2005 Manuel
  Novoa III, 2000-2004 Glenn McGrath, 2005-2008 Bernhard Reutner-Fischer, 2004-2005 Kay Sievers, 2003-2014 Tito Ragusa,
  2001-2005 Vladimir Oleynik, 1995-1996 Bruce Perens, 1997-2005 Herbert Xu, 1983-2000 The Regents of the University of
  California, 1989-1991 Julianne Frances Haugh, 2001-2006 Gerrit Pape, 1994 David Burren, 1991-1992 RSA Data Security,
  Inc., 1987, 1997 Prentice Hall, 2001 Aaron Lehmann, 2017 Jo-Philipp Wich, 1999 David I. Bell, Poul-Henning Kamp,
  Markus Kuhn, and the other holders its sources name.
- e2fsprogs: Copyright (C) 1993-2011 Theodore Ts'o, 1992-1994 Remy Card, 2000-2007 Andreas Dilger, 1986-1988 MIT Student
  Information Processing Board, 1985-2005 the Massachusetts Institute of Technology, 1997 Kaz Kylheku, 1997-2001
  Kungliga Tekniska Högskolan, 1998-2022 Red Hat, Inc., 2014 Oracle, and the other holders its sources name.
- exfatprogs: Copyright (C) 2019-2020 Namjae Jeon, 2020-2026 Hyunchul Lee, 2021 LG Electronics.
- mtd-utils: Copyright (C) 2006 International Business Machines Corp., 2007-2009 Nokia Corporation, 1999-2010 David
  Woodhouse, 2001-2003 Red Hat, Inc., 2021 NXP, 2007-2008 Artem Bityutskiy, 2000 Steven J. Hill, 2000 Arcom Control
  System Ltd, 2010 Mike Frysinger, 1999 Andrea Arcangeli, 2006 Silicon Graphics, Inc., 1986 Gary S. Brown, 1997-1998
  Luigi Rizzo.
- libnl: Copyright (c) 2003-2014 Thomas Graf, 2012 Cumulus Networks, Inc.
- Mbed TLS: Copyright The Mbed TLS Contributors.
- android-tools adbd and libcutils: Copyright 2006-2012, The Android Open Source Project, Copyright 2006, Brian
  Swetland <swetland@frotz.net>, Copyright (c) 1996-1999 Internet Software Consortium, Copyright (c) 2004 Internet
  Systems Consortium, Inc. ("ISC"), Portions Copyright (c) 1995 International Business Machines, Inc., Copyright (c)
  1983, 1989, 1993 The Regents of the University of California.
- libmincrypt: Copyright 2008, The Android Open Source Project.
- `libglibc_bridge.so` (NW-A30, NW-A40 and NW-A50 series): Copyright (c) 2005-2010, The Android Open Source Project. All rights
  reserved (in `aosp-libglibc_bridge.txt`).
- `libcutils.so` and `liblog.so` (NW-A30, NW-A40 and NW-A50 series): Copyright (c) 2005-2008, The Android Open Source Project
  (in `aosp-libcutils-liblog.txt`, with the Apache-2.0 text Sony gives with it).
- wpa_supplicant: Copyright (c) 2002-2026, Jouni Malinen <j@w1.fi> and contributors. All Rights Reserved.
  `nl80211_copy.h`: Copyright 2006-2010 Johannes Berg, 2008 Michael Wu, Luis Carlos Cobo, Michael Buesch, Jouni
  Malinen and Colin McCabe, 2008, 2009 Luis R. Rodriguez, 2015-2017 Intel Deutschland GmbH, 2018-2026 Intel
  Corporation.
- Expat: Copyright (c) 1998-2000 Thai Open Source Software Center Ltd and Clark Cooper, Copyright (c) 2001-2025 Expat
  maintainers.
- AudioReach graphservices, graphmgr, conf and `msm_audio.h` (HiBy M500): Copyright (c) Qualcomm Technologies, Inc.
  and/or its subsidiaries, Copyright (c) 2019-2021, The Linux Foundation. All rights reserved. Copyright (C) 2008-2013
  The Android Open Source Project.
- tinyalsa for AGM (HiBy M500): Copyright 2011, 2021, The Android Open Source Project, Copyright (c) 2019-2020, The
  Linux Foundation.
- qrtr (HiBy M500): Copyright (c) 2015, Sony Mobile Communications Inc., Copyright (c) 2017, The Linux Foundation. All
  rights reserved. Copyright (C) 2017-2018 Linaro Ltd.
- pd-mapper (HiBy M500): Copyright (c) 2018-2019, Linaro Ltd., Copyright (c) 2013, 2016, Bjorn Andersson
  <bjorn@kryo.se>.
- rmtfs (HiBy M500): Copyright (c) 2016, Linaro Ltd.
- tqftpserv (HiBy M500): Copyright (c) 2016-2019, Linaro Ltd., Copyright (c) Qualcomm Technologies, Inc. and/or its
  subsidiaries, Copyright (c) 2024, Stefan Hansson.
- GNU Readline: Copyright (C) 1985-2025 Free Software Foundation, Inc.
- ncurses: Copyright 2018-2024,2025 Thomas E. Dickey, Copyright 1998-2017,2018 Free Software Foundation, Inc.
- AIC8800 driver: Copyright (C) AICSemi 2018-2020, Copyright (C) RivieraWaves 2012-2019, and the other holders its
  sources name.
- qcacld-2.0 (`wlan.ko`, NW-A105): Copyright (c) 2004-2019 The Linux Foundation, Copyright 2019 Sony Home
  Entertainment & Sound Products Inc., Copyright (c) 2002-2009 Sam Leffler, Errno Consulting, Copyright (c) 2005-2011
  Atheros Communications, Inc., Copyright (c) 1991, 1993 The Regents of the University of California (all in
  `qcacld.txt`).
- MediaTek Download Agent (the MT8590 entry of `MTK_DA_V5.bin`, embedded in the installer): no copyright or license
  notice is present in the binary or on record. mtkclient ships the file, and its own LICENSE covers mtkclient's code.

## License Texts

Each file in `/usr/share/doc/funeos/licenses/` is named after its component: `musl.txt`, `libjpeg-turbo.txt`,
`libjpeg-turbo-ijg.txt`, `libspng.txt`, `zlib.txt`, `qrcodegen.txt`, `exfat-upcase.txt`, `stb_truetype.txt`,
`dr_libs.txt`, `fribidi.txt`, `harfbuzz.txt`, `unicode.txt`, `libmad.txt`, `fdk-aac.txt`, `alac.txt`,
`libogg.txt`, `tremor.txt`, `opus.txt`, `opusfile.txt`, `wavpack.txt`, `tinyalsa.txt`, `bluez.txt`, `bluez-lgpl.txt`,
`bluez-alsa.txt`, `alsa-lib.txt`, `alsa-utils.txt`, `dbus.txt`, `glib.txt`, `pcre2.txt`, `libffi.txt`, `sbc.txt`,
`libopenaptx.txt`, `libopenaptx-readme.txt`, `ldacBT.txt`, `libldac.txt`, `libldac-notice.txt`, `libldac-dec.txt`,
`libldac-dec-notice.txt`, `umtprd.txt`, `mbedtls.txt`, `mtd-utils.txt`, `busybox.txt`, `linux.txt`, `android-tools.txt`,
`mincrypt.txt`, `e2fsprogs.txt`, `exfatprogs.txt`, `wpa_supplicant.txt`, `libnl.txt`,
`expat.txt`, `readline.txt`, `ncurses.txt`, `ca-certificates.txt`, `noto-cjk.txt`, `nanum.txt`,
`qcacld.txt`, `glibc.txt`, `libgcc.txt`, `aosp-libglibc_bridge.txt`,
`aosp-libcutils-liblog.txt`, `tzdata.txt`, and on the HiBy M500 `audioreach-graphservices.txt`,
`audioreach-graphservices-gpr.txt`, `audioreach-graphservices-spf.txt`, `audioreach-graphmgr.txt`,
`audioreach-graphmgr-notice.txt`, `audioreach-conf.txt`, `audioreach-kernel.txt`, `audioreach-tinyalsa.txt`,
`audioreach-expat.txt`, `qrtr.txt`, `pd-mapper.txt`, `rmtfs.txt`, `tqftpserv.txt` and `xz-liblzma.txt`.
At the end of `alsa-utils.txt`, `android-tools.txt`, `busybox.txt`, `dbus.txt`, `e2fsprogs.txt`, `glib.txt`,
`umtprd.txt` and `wpa_supplicant.txt` are the license terms of single source files that have their own, each under its
file name (from `build/lib/licenses/`). The boot and recovery ramdisks of a firmware file carry only the first part of
these texts.
`unicode.txt` covers the Unicode data in the FriBidi, HarfBuzz, GLib and PCRE2 tables and in the tables funeOS generates
(`unitab.h`, `fontcase.h`, `nfdbase.h`, `jahan.h` and `kOrient`). `linux.txt` covers the kernel, its modules and the AIC8800
modules. `qcacld.txt` is the qcacld-2.0 `NOTICE` and covers the NW-A105's `wlan.ko`. `aosp-libglibc_bridge.txt` is
the notice Sony's NW-A50 1.02 system gives for `libglibc_bridge.so` in `/system/etc/NOTICE.html.gz`, and
`aosp-libcutils-liblog.txt` the one it gives there for `libcutils.so` and `liblog.so`.

## Patents

The FDK AAC license grants no patent rights. AAC in `funeos` and `bluealsad` may need a patent license where AAC
patents apply.
