# fune

A music player firmware for the TempoTec V1 and the HiBy R1, in place of the stock player. It also builds for the Hidizs AP80 and the Sony NW-A105 (no installer yet). On the Pocket Block it builds as an app for the Blockie image, the library in `music/` on the data partition, and as the menu of Blockie's recovery (boot targets, card mounts, USB storage, card erase). In `music/` it writes only playlists and the scrobbler log.

Initially developed with the AP80 in mind, but I bought a TempoTec V1 and it's simply the better device. AP80 images
are on hold, other devices come once I have them.

## Screenshots

Captured on the Sony NW-A105.

<table>
<tr><td align="center"><img src="media/turnstile.gif" width="180"><br>Turnstile</td><td align="center"><img src="media/lyrics.gif" width="180"><br>Lyrics</td><td align="center"><img src="media/saver.gif" width="180"><br>Saver</td></tr>
</table>

<table>
<tr><td align="center"><img src="media/home.png" width="140"><br>Home</td><td align="center"><img src="media/hub-albums.png" width="140"><br>Albums</td><td align="center"><img src="media/album.png" width="140"><br>Album</td><td align="center"><img src="media/artist.png" width="140"><br>Artist</td><td align="center"><img src="media/nowplaying.png" width="140"><br>Now playing</td></tr>
<tr><td align="center"><img src="media/queue.png" width="140"><br>Queue</td><td align="center"><img src="media/settings.png" width="140"><br>Settings</td><td align="center"><img src="media/eq.png" width="140"><br>EQ</td><td align="center"><img src="media/quickplay.png" width="140"><br>Quickplay</td></tr>
</table>

## Build

On x86 Linux with podman and passwordless `sudo -n` (the image scripts unpack and mount as root). The scripts fetch
the Bootlin toolchains and every source by pinned sha256 into `$FUNEOS_CACHE` (default `~/.cache/funeos`).

The V1 and R1 share one kernel build, which reads both stock firmwares. With the stock V1 `v1.upt` in
`work/tempotec-v1/v1.upt` and the stock R1 v1.6 `r1.upt` in `work/r1/stock-v1.6-r1.upt`:

```bash
build/v1/fw.sh unpack
build/r1/fw.sh unpack
kernel/fetch.sh
FUNEOS_V1_STOCK_DIR=$PWD/work/v1 kernel/build.sh all
player/bt/build.sh
player/mtp/build.sh mips
BOARD=v1 player/build.sh
build/v1/fw.sh all
BOARD=r1 player/build.sh
build/r1/fw.sh all
```

`build/v1/fw.sh unpack` checks the stock md5 (`FUNEOS_V1_STOCK` for another file) and unpacks to `work/v1`,
`build/r1/fw.sh unpack` to `work/hiby-r1`. `kernel/fetch.sh` downloads Ingenic's X1600 SDK (about 1 GB).
`kernel/build.sh` builds the kernel and modules in a podman container into `<checkout>-kernel-out`
(`FUNEOS_KERNEL_OUT`).

`build/v1/fw.sh all` writes `work/out/v1.upt` with that kernel and the `kernel,base,fb,aic,audio-core,audio-card` sets
of `kernel/modules.tsv`, and checks it against stock. `FUNEOS_V1_SETS` picks the sets (the needs between them are in
`sets-need.txt` of the kernel output), `FUNEOS_V1_KERNEL` another kernel output, `FUNEOS_V1_KERNEL=stock` the stock
kernel and modules.

`build/r1/fw.sh all` writes `work/out/r1.upt` with the funeOS kernel and the `kernel,base,fb,aic,codec,remote` sets of
`kernel/boards/r1/modules.tsv`, the stock modules kept in `module_driver/vendor/`. `FUNEOS_R1_SETS` picks the sets.
`FUNEOS_R1_XIMAGE=stock` keeps the stock kernel with the `kernel,fb` sets, or the stock modules with `FUNEOS_R1_SETS=`.
The `codec` set adds funeOS's CS43131 codec and R1 sound card: NOS, DoP, DRE, gain, the mute in the DAC and the
headphone amp kept on between tracks. The stock pair loads instead when the open pair does not come up, after two boots
in a row that failed on it (`/usr/data/funeos/codecfail`, `echo 0 > /usr/data/funeos/codecfail` to retry) and after
two hangs in the codec or AIC (`codechang` the same); `/usr/data/funeos/dev/nocodec` keeps the stock pair.
The `remote` set adds funeOS's earpods remote driver, which owns the mic bias. The stock driver loads instead when ours
does not come up, and after two failed boots (`/usr/data/funeos/remotefail`, `echo 0 > /usr/data/funeos/remotefail`
to retry, `remotehang` the same after two hangs in the remote thread); `/usr/data/funeos/dev/noremote` keeps the stock
driver.

AP80 (images on hold), with its stock `update.upt`:

```bash
build/ap80/fw.sh image
build/ap80/fw.sh unpack path/to/stock/update.upt
player/bt/build.sh
player/build.sh
build/ap80/fw.sh all
```

`build/ap80/fw.sh all` writes `work/out/funeos-player.upt`, the AP80 `update.upt`, beside the `funeos-stock.upt` and
`funeos-adb.upt` variants. `build/ap80/kverify.sh` (the `nandsim` module) mounts each image and checks it against
stock.

NW-A105, the player only (its image needs a kernel built outside this repo):

```bash
BOARD=a105 player/bt/build.sh
BOARD=a105 player/build.sh
```

Pocket Block, the Blockie app and the recovery UI:

```bash
BOARD=pb player/bt/build.sh
BOARD=pb player/build.sh
BOARD=pbrec player/build.sh
```

`BOARD=pb` builds against the Fedora 44 sysroot of `build/pb/sysroot.txt` and needs the host Wayland client and server
development files.

`player/build.sh` (`BOARD` `ap80` by default) builds the device binaries and the host build, runs the host tests and
writes screenshots to `player/out/<board>/shots/`. `FUNEOS_SHOTS=0` skips the screenshots; `host`, `dev`, `test` and
`shots` run one step. The tests need mkfs.fat, mtools and exfatprogs. `FUNEOS_ASAN=1` builds and runs the host tests
with ASan and UBSan in `asan/`, `FUNEOS_TSAN=1` with TSan in `tsan/`. `player/dev/device-test.sh --board v1` runs the
MIPS tests on the device over ADB.

funeCON, a Bluetooth developer console, is a `FUNEOS_CON=1` build only, never in a release.

## Issues and Pull Requests

Issues and pull requests are off for now. funeOS is still in active development, with bugs and optimization left to do. Bug reports open once development slows down.

## License

GPL-3.0-or-later with an additional permission for linking with fdk-aac and libdbus, see [LICENSE](LICENSE).
Third party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).
