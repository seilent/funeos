# funeos

Custom firmware for the Hidizs AP80.

Status at `e2fc83f` (v0.1.0, 2026-10-12): the player is built. The release attaches
`funeos-player.upt`, flashed through recovery. ADB comes from the K90adb gadget (`mass_storage,adb`, serial
`0123456789ABCDEF`). See docs/DEVICE.md and docs/BENCH.md.

## Screenshots

Captured on the AP80.

<table>
<tr><td align="center"><img src="docs/media/turnstile.gif" width="180"><br>Turnstile</td><td align="center"><img src="docs/media/pivots.gif" width="180"><br>Pivots</td><td align="center"><img src="docs/media/nowplaying.gif" width="180"><br>Now playing</td><td align="center"><img src="docs/media/volume.gif" width="180"><br>Volume</td></tr>
</table>

<table>
<tr><td align="center"><img src="docs/media/home.png" width="140"><br>Home</td><td align="center"><img src="docs/media/hub-albums.png" width="140"><br>Albums</td><td align="center"><img src="docs/media/album.png" width="140"><br>Album</td><td align="center"><img src="docs/media/artist.png" width="140"><br>Artist</td><td align="center"><img src="docs/media/nowplaying.png" width="140"><br>Now playing</td></tr>
<tr><td align="center"><img src="docs/media/queue.png" width="140"><br>Queue</td><td align="center"><img src="docs/media/settings.png" width="140"><br>Settings</td><td align="center"><img src="docs/media/eq.png" width="140"><br>EQ</td><td align="center"><img src="docs/media/bt-art.png" width="140"><br>Phone</td><td align="center"><img src="docs/media/saver-phone.png" width="140"><br>Saver</td></tr>
</table>

## Layout

| Path | Content |
|---|---|
| `build/` | Firmware unpack, repack and verify, run in a podman container. |
| `overlay/<variant>/` | Files added to the rootfs for a variant. |
| `device/` | Scripts run on the AP80: partition backup, stock player stop and restart. |
| `bench/` | Display, decode and audio benchmark for the AP80. |
| `player/` | `funeos`, the native player: render core, library scanner and art cache, the audio engine, home with Quickplay, the music hub, artist and album detail, now playing, the queue, playlists, history, settings, volume overlay, track toast, screen off, the USB dialog and storage screen, USB AUDIO (the player as a USB DAC through the `uac_sa` gadget), the Bluetooth page and the phone now playing variant with the phone's cover art. `player/bt/`: the Bluetooth backend, phone receive and headset send through the audio engine, and the BlueZ 5 and bluez-alsa build. |
| `docs/` | Hardware, firmware format, pipeline, benchmark and device procedure; screenshots in `docs/media/`. |
| `work/` | Firmware work tree (not tracked). |

## Firmware

```bash
build/fw.sh image
build/fw.sh unpack path/to/update.upt
build/fw.sh all
build/kverify.sh
```

Images land in `work/out/funeos-<variant>.upt`. Variants:
- `stock`: the stock rootfs repacked unchanged.
- `adb`: adds `/etc/init.d/S95_funeos_adb`, which starts ADB at boot.
- `player`: `adb` plus `funeos`, its fonts and launcher `funeos.sh`, started by S92 in place of the stock player;
  unused stock files are deleted (`overlay/player.delete`).
  Needs `player/build.sh mips` and `player/bt/build.sh` first. Crash fallback to stock; see docs/DEVICE.md.
  Bluetooth boots BlueZ 5 (`funeos-bt`) and hands over to stock BlueZ 4 on the stock path. As a receiver the stack
  runs only on the Bluetooth page.

`kverify.sh` needs passwordless `sudo -n`, the `nandsim` module and host `readelf` (`build/stockset.py` checks the
stock fallback files in each image). `build/launcher-test.sh` checks `funeos.sh`
with the stock busybox under `qemu-mipsel-static`.

## Benchmark

```bash
bench/build.sh
bench/assets.sh path/to/track.flac
```

Copy `bench/out/` to the SD card and run `run.sh` there over ADB.

## Player

```bash
player/build.sh
```

Builds host and MIPS `funeos`, runs the host and qemu tests and writes screenshots of a generated demo library to
`player/out/shots/`. See docs/PLAYER.md. `player/dev.sh` pushes a build to an AP80 on the `player`
variant and restarts it.

## Docs

- docs/AP80.md: hardware, boot, init, USB and update format of stock v2.3, and facts observed on the
  device
- docs/FIRMWARE.md: what `fw.sh` and `kverify.sh` do and check
- docs/BENCH.md: benchmark tests and output
- docs/DESIGN.md:  design adapted to the AP80, parity matrix and input map
- docs/PLAYER.md: `funeos` build, rendering, input, playback, screens and device runs
- docs/AUDIO.md: audio engine, decoders, DAC sequence, volume, queue, state and `funeos-play`
- docs/DEVICE.md: device procedure, backup, flashing, launcher, dev loop and way back

## License

GPL-3.0-or-later with an additional permission for linking with fdk-aac and libdbus, see [LICENSE](LICENSE).
Third party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).
