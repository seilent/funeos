# funeos

Custom firmware for the HiBy AP80.

Status (2026-10-10): the firmware pipeline repacks stock v2.3 and passes the checks below. Nothing has been
flashed or run on a device yet. The benchmark is built and has not run on hardware.

## Hardware

From the stock v2.3 image (`AP80_V2.3_Firmware.zip`, `update.upt` md5 `52725233f6b704259fecd36466bce90f`):

| | |
|---|---|
| SoC | Ingenic X1000 (U-Boot board string `n3pro`) |
| RAM | 32 MB (`mem=32M` in the U-Boot bootargs) |
| Kernel | Linux 3.10.14, MIPS, uImage gzip |
| Rootfs | UBIFS on `ubi.mtd=4`, user data on `ubi.mtd=5` |
| Panel | 360x480 portrait (`hiby_about_dev.view`) |
| Touch | FT6X06 and Goodix GTP drivers in the kernel |

## Update Format

`update.upt` is an ISO 9660 image (genisoimage, volume id `CDROM`, system id `LINUX`, level 1 names, no Rock Ridge,
no Joliet) holding `SYSTEM.UBI`, `UBOOT.BIN`, `UIMAGE.BIN`, `UPDATE.TXT`, `VERSION.TXT` and `_GITIGNO.`.
`UPDATE.TXT` lists the kernel (`autoupdate/uimage.bin`) and the rootfs (`autoupdate/system.ubi`, `full_upgrade=yes`)
with an md5 each, no signature. `UBOOT.BIN` is not listed.

`SYSTEM.UBI` is a raw UBIFS image: min I/O 2048, LEB 126976, 418 LEBs, max 480 LEBs, LZO, key hash r5, fanout 8,
4 log LEBs, 1 orphan LEB, `max_bud_bytes` 7491584, flags 0, format 4. Every inode is owned 1001:1001, the root
directory is mode 775, no device nodes, no setuid. The image is full at 418 LEBs (a rw mount in a 418 LEB volume
has no free space); in a 480 LEB volume it resizes on the first rw mount and leaves about 5 MB free.

The updater runs from a recovery mode in U-Boot (`recovery key(gpio) press`) with its own ramdisk. It is not in the
rootfs or the upt. The player enters it with `echo recovery > /proc/jz/reset/reset`.

## Layout

| Path | Content |
|---|---|
| `build/Containerfile` | Debian bookworm with mtd-utils, genisoimage, attr, ubi_reader 0.8.10. |
| `build/fw.sh` | Host entry point, runs `fw-in.sh` in the container. Work tree `$FUNEOS_WORK`, default `~/funeos-work`. |
| `build/fw-in.sh` | `unpack`, `pack`, `verify`. |
| `build/sb.py` | Prints the UBIFS superblock fields and the root inode mode. |
| `build/kverify.sh` | Kernel mount check through nandsim (needs `sudo -n`). |
| `overlay/<variant>/` | Files added to the rootfs for a variant. |
| `bench/` | Display, decode and audio benchmark for the device. |
| `device/backup.sh` | Records the partition and UBI layout and dumps every MTD partition to SD. |
| `device/player.sh` | Stops and restarts the stock player, sourced by `backup.sh` and `run.sh`. |

## Firmware

```bash
build/fw.sh image
build/fw.sh unpack path/to/update.upt
build/fw.sh all
build/kverify.sh
```

Outputs land in `$FUNEOS_WORK/out/funeos-<variant>.upt`. Files the container chowns to 1001 belong to a subuid on
the host; remove the work tree with `podman unshare rm -rf`.

Variants:
- `stock`: the stock rootfs repacked unchanged.
- `adb`: adds `/etc/init.d/S95_funeos_adb`, which runs `/etc/init.d/K90adb start` at boot.

`unpack` fails if ubi_reader logs an error. `pack` copies the extracted rootfs, sets the stock root mode, applies the
overlay file by file (executables 775, other files 664, new directories 775, refusing paths through a symlink),
chowns everything to 1001:1001, refuses xattrs, runs `mkfs.ubifs` with the stock superblock parameters, fails above
418 LEBs, copies every other file from stock and rewrites only the rootfs md5 in `UPDATE.TXT`. It writes the overlay
manifest to `$FUNEOS_WORK/stock/<variant>.overlay`.

`verify` checks the ISO descriptor, file names and extent order against stock, that every non-rootfs file is byte
identical, that the md5 in the `kernel` and `rootfs` blocks of `UPDATE.TXT` match those files and nothing else
changed in it, and that the superblock matches stock apart from `leb_cnt`.

`kverify.sh` loads nandsim (2048 byte pages, 128 KiB blocks), formats it with VID offset 2048 so the LEB is 126976,
writes each image with `ubiupdatevol` into a 480 LEB volume, mounts it ro, rw and ro again, and compares path, type,
mode, owner, size, link count, link target, sha256, hardlinks and xattrs against the stock image. A variant may
differ only by its overlay files and the size and link count of their parent directories, and every manifest entry must be in the
image with its type, mode, 1001:1001 and the source sha256. It refuses to run when nandsim, ubi or ubifs are already
loaded and unloads every MTD, NAND and UBI module it loaded. The mount uses the host kernel, not the AP80's 3.10.

## Benchmark

```bash
bench/build.sh
bench/assets.sh path/to/track.flac
```

`build.sh` fetches the pinned Bootlin `mips32el--musl--stable-2026.08-1` toolchain and the stb and dr_flac headers
into `$FUNEOS_CACHE` (default `~/.cache/funeos`) and builds a static MIPS32r2 `dapbench`. `assets.sh` cuts 45 s
of the track to 44.1/16 and 96/24 FLAC at -12 dB, extracts the cover to 600 and 1200 px JPEG and fetches Selawik.
Copy `bench/out/` to the SD card and run `run.sh` there over ADB. It stops the stock player, prints the framebuffer
and memory info, times FLAC and JPEG decode, runs the fill, list, turnstile and fade render tests uncapped, capped and
into memory, repeats list and turnstile while a FLAC decode feeds `aplay` through a FIFO in `/tmp` (both at default
priority, then both `SCHED_FIFO`) and counts underruns. The stock player restarts detached when the script ends,
including on a signal or an ADB disconnect.

`player.sh` kills the parent of each `hiby_player` (the launcher, whichever script S92 started), and stops the
player only once its parent is init, since the launcher reboots the device when the player exits.

`dapbench` measures whether a pan blocks until vsync and skips the extra `FBIO_WAITFORVSYNC` when it does; each
RESULT line reports `pan blocks`, `pan async` or `pan none`. With a blocking pan the uncapped frame rate is bounded by
the refresh, and the `render` row is the throughput. `DB_FB=mem:WxHx16` (or `x32`) renders into memory instead of
`/dev/fb0`.

## Device Order

1. ADB on stock: Settings > USB mode > ADB (the dialog has the entry; unverified on hardware).
2. `device/backup.sh` (with `player.sh` next to it) to SD. It refuses to run unless `/mnt/sd_0` is mounted with room
   for every partition, stops the player, remounts `/data` and `/` read only for the dump where it can (and notes in
   `info.txt` which stayed rw), then restores both and restarts the player. Copy the SD contents off the device.
3. Check `info.txt` for the rootfs volume size (`reserved_ebs`) and confirm the recovery key combo with the stock upt.
4. Run the benchmark.
5. Flash `funeos-stock.upt` from the SD card root through the player's firmware update (Settings > Firmware update
   on the X1600 models; the AP80 menu path is unverified), then `funeos-adb.upt` if ADB needs it. The stock zip
   names the file `update.upt`; whether the updater requires that name is unverified, so copy it as `update.upt`.
