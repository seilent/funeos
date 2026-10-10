# funeos

Custom firmware for the HiBy AP80.

Status at `132be58` (2026-10-10): the firmware pipeline repacks stock v2.3 and passes its checks. Nothing has been
flashed or run on a device yet.

## Layout

| Path | Content |
|---|---|
| `build/` | Firmware unpack, repack and verify, run in a podman container. |
| `overlay/<variant>/` | Files added to the rootfs for a variant. |
| `device/` | Scripts run on the AP80: partition backup, stock player stop and restart. |
| `bench/` | Display, decode and audio benchmark for the AP80. |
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

`kverify.sh` needs passwordless `sudo -n` and the `nandsim` module.

## Benchmark

```bash
bench/build.sh
bench/assets.sh path/to/track.flac
```

Copy `bench/out/` to the SD card and run `run.sh` there over ADB.

## Docs

- docs/AP80.md: hardware, boot, init, USB and update format of stock v2.3
- docs/FIRMWARE.md: what `fw.sh` and `kverify.sh` do and check
- docs/BENCH.md: benchmark tests and output
- docs/DEVICE.md: device procedure, backup and flashing
