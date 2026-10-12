# funeos

Custom firmware for the HiBy AP80.

Status at `4f5470c` (2026-10-11): the AP80 runs `funeos-player.upt` (built at `afc5a45`, flashed through recovery) and a dev
build of `funeos`. ADB comes from the K90adb gadget (`mass_storage,adb`, serial `0123456789ABCDEF`). The flash is backed up and the benchmark has run. See
docs/DEVICE.md and docs/BENCH.md.

## Layout

| Path | Content |
|---|---|
| `build/` | Firmware unpack, repack and verify, run in a podman container. |
| `overlay/<variant>/` | Files added to the rootfs for a variant. |
| `device/` | Scripts run on the AP80: partition backup, stock player stop and restart. |
| `bench/` | Display, decode and audio benchmark for the AP80. |
| `player/` | `funeos`, the native player: render core, library scanner and art cache, the audio engine, home with Quickplay, the music hub, artist and album detail, now playing, the queue, playlists, history, settings, volume overlay, track toast, screen off, the USB dialog and storage screen, USB AUDIO (the player as a USB DAC through the `uac_sa` gadget), the Bluetooth page and the phone now playing variant. `player/bt/`: the Bluetooth backend, phone receive and headset send through the audio engine, and the BlueZ 5 and bluez-alsa build. |
| `docs/` | Hardware, firmware format, pipeline, benchmark and device procedure. |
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
  Bluetooth boots BlueZ 5 (`funeos-bt`) and hands over to stock BlueZ 4 on the stock path.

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
