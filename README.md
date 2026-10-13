# funeos

A music player firmware for the Hidizs AP80, in place of the stock HiBy OS player.

## Screenshots

Captured on the AP80.

<table>
<tr><td align="center"><img src="docs/media/turnstile.gif" width="180"><br>Turnstile</td><td align="center"><img src="docs/media/pivots.gif" width="180"><br>Pivots</td><td align="center"><img src="docs/media/nowplaying.gif" width="180"><br>Now playing</td><td align="center"><img src="docs/media/volume.gif" width="180"><br>Volume</td></tr>
</table>

<table>
<tr><td align="center"><img src="docs/media/home.png" width="140"><br>Home</td><td align="center"><img src="docs/media/hub-albums.png" width="140"><br>Albums</td><td align="center"><img src="docs/media/album.png" width="140"><br>Album</td><td align="center"><img src="docs/media/artist.png" width="140"><br>Artist</td><td align="center"><img src="docs/media/nowplaying.png" width="140"><br>Now playing</td></tr>
<tr><td align="center"><img src="docs/media/queue.png" width="140"><br>Queue</td><td align="center"><img src="docs/media/settings.png" width="140"><br>Settings</td><td align="center"><img src="docs/media/eq.png" width="140"><br>EQ</td><td align="center"><img src="docs/media/bt-art.png" width="140"><br>Phone</td><td align="center"><img src="docs/media/saver-phone.png" width="140"><br>Saver</td></tr>
</table>

## Features

- Interface: home with Quickplay, the music hub, artist and album pages, now playing,
  queue, playlists, history
- FLAC, ALAC, MP3, AAC, Vorbis, Opus, WAV, APE, DSF and DFF; gapless playback
- 10 band parametric EQ, AutoEQ profiles from the SD card
- Library of 50k tracks with cover art
- Bluetooth receiver: phone audio with its track info and cover art
- Bluetooth to headphones: LDAC, aptX HD, aptX, AAC, SBC
- USB storage and USB DAC modes
- Falls back to the stock player after repeated crashes

## Install

1. Download `funeos-player.upt` from the
   [releases](https://github.com/seilent/funeos/releases).
2. Copy it to the root of the SD card as `update.upt` and as `r3.upt`.
3. Run the stock player's firmware update. Recovery flashes the image and the AP80 boots into funeos.

## Back to Stock

- Put the stock `update.upt` on the SD card root and run Settings > ABOUT > UPDATE FIRMWARE in funeos.
- The stock player without a flash, over ADB: `touch /data/funeos/stock; funeos.sh restart`.
  `rm /data/funeos/stock` and a reboot return to funeos.

## Build

```bash
build/fw.sh image
build/fw.sh unpack path/to/stock/update.upt
player/bt/build.sh
player/build.sh
build/fw.sh all
```

`player/build.sh` builds the host and MIPS `funeos`, runs the tests on the host and under `qemu-mipsel-static` and
writes screenshots to `player/out/shots/`. `build/fw.sh all` writes `work/out/funeos-player.upt`. Details in
docs/FIRMWARE.md and docs/PLAYER.md.

## Docs

- docs/AP80.md: hardware, boot, USB, Bluetooth and the update format of the stock firmware
- docs/FIRMWARE.md: image build and verification
- docs/DEVICE.md: flashing, the launcher, ADB, the dev loop
- docs/PLAYER.md: the player: build, rendering, input, screens, Bluetooth
- docs/AUDIO.md: the audio engine, decoders, DAC, volume, queue
- docs/DESIGN.md: every UI value and its  source
- docs/BENCH.md: benchmarks on the device

## License

GPL-3.0-or-later with an additional permission for linking with fdk-aac and libdbus, see [LICENSE](LICENSE).
Third party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).
