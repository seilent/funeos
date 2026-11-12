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

On x86 Linux with podman and the stock firmware `v1.upt` in `work/tempotec-v1/v1.upt`:

```bash
kernel/fetch.sh
kernel/build.sh all
player/bt/build.sh
BOARD=v1 player/build.sh
build/v1/fw.sh all
```

The scripts fetch the Bootlin musl toolchain and every source by pinned sha256 into `$FUNEOS_CACHE` (default
`~/.cache/funeos`). `player/build.sh` builds the host and MIPS `funeos`, runs the tests on the host and writes
screenshots to `player/out/v1/shots/`. `player/dev/device-test.sh --board v1` runs the MIPS tests on the device over ADB.
`BOARD=v1 FUNEOS_ASAN=1 player/build.sh` builds the host tests with ASan and UBSan in `player/out/v1/asan/` and runs them.
`build/v1/fw.sh all` (passwordless `sudo -n`) writes `work/out/v1.upt` and checks it against stock.

The V1 kernel builds from Ingenic's X1600 SDK (`kernel/fetch.sh` downloads it, about 1 GB) with `kernel/build.sh` in a
podman container, output beside the checkout in `<checkout>-kernel-out` (`FUNEOS_KERNEL_OUT`). `build/v1/fw.sh`
puts that kernel in the image with every module set of `kernel/modules.tsv`. `FUNEOS_V1_KERNEL` picks another kernel
output, `FUNEOS_V1_SETS` the sets (the needs between them are in `sets-need.txt` of the kernel output, empty for the
kernel set only).
`FUNEOS_V1_KERNEL=stock` keeps the stock kernel and modules.
`kernel/build.sh all` also needs the stock R1 unpack in `work/hiby-r1` (`build/r1/fw.sh unpack`, below).

R1, with the stock v1.6 `r1.upt` in `work/r1/stock-v1.6-r1.upt`:

```bash
build/r1/fw.sh unpack
BOARD=r1 player/build.sh
kernel/fetch.sh
kernel/build.sh all
build/r1/fw.sh all
```

`kernel/build.sh` needs the stock V1 unpack (`xImage` and `rootfs`) in `work/tempotec-v1`.
`build/r1/fw.sh all` (passwordless `sudo -n`) writes `work/out/r1.upt` with the funeOS kernel and the
`kernel,base,fb,aic,codec,remote` sets of `kernel/boards/r1/modules.tsv`: zram, funeOS's `soc_fb.ko` and `soc_aic.ko`,
and the `codec` and `remote` sets below, the stock modules kept in `module_driver/vendor/`. `FUNEOS_R1_SETS` picks the sets.
`FUNEOS_R1_XIMAGE=stock` keeps the stock kernel with the `kernel,fb` sets, or the stock modules with `FUNEOS_R1_SETS=`.
The `codec` set adds funeOS's CS43131 codec and R1 sound card: NOS, DoP, DRE, gain, the mute in the DAC and the
headphone amp kept on between tracks. The stock pair loads instead when the open pair does not come up, and after two
boots in a row that failed on it (`/usr/data/funeos/codecfail`, `echo 0 > /usr/data/funeos/codecfail` to retry);
`/usr/data/funeos/dev/nocodec` keeps the stock pair.
The `remote` set adds funeOS's earpods remote driver, which owns the mic bias. The stock driver loads instead when ours
does not come up, and after two failed boots (`/usr/data/funeos/remotefail`, `echo 0 > /usr/data/funeos/remotefail`
to retry, `remotehang` the same after two hangs in the remote thread); `/usr/data/funeos/dev/noremote` keeps the stock
driver.

AP80, with its stock `update.upt`:

```bash
build/ap80/fw.sh image
build/ap80/fw.sh unpack path/to/stock/update.upt
player/bt/build.sh
player/build.sh
build/ap80/fw.sh all
```

`build/ap80/fw.sh all` writes `work/out/funeos-player.upt`, the AP80 `update.upt`. `build/ap80/kverify.sh` (passwordless
`sudo -n`, the `nandsim` module) mounts each image and checks it against stock.

funeCON, a Bluetooth developer console, is a `FUNEOS_CON=1` build only, never in a release. Armed by root pushed
`/data/funeos/dev/funecon*`, disarmed by `funecon disarm`.

## Issues and Pull Requests

Issues and pull requests are off for now. funeOS is still in active development, with bugs and optimization left to do. Bug reports open once development slows down.

## License

GPL-3.0-or-later with an additional permission for linking with fdk-aac and libdbus, see [LICENSE](LICENSE).
Third party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).
