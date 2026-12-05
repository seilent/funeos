# funeOS

Music player firmware for portable music players. It replaces the stock player.

It works best with [funeCOMP](https://github.com/seilent/funecomp), the Android app for funeOS.

## Devices

- TempoTec V1
- HiBy R1
- Sony NW-A105

In progress: the Sony NW-A30 and NW-A50 series, the iBasso DX160 and the Hidizs AP80.

## Install

Firmware images are on [funeos.com](https://funeos.com).

The NW-A105 installs from Windows with funeos-install.exe, on the same page. It fetches the image itself and walks
through the A105's settings, a backup and the install.

## funeCOMP

The Android app for funeOS, over Bluetooth:

- Playback, volume, queue, library, settings and EQ from the phone
- Lyrics fetched on the phone and sent to the player
- Artist photos fetched on the phone, shown as the Now Playing backdrop

Pair it from Settings > system > phone app, then pair phone app. The APK is on [funeos.com](https://funeos.com),
the source at [seilent/funecomp](https://github.com/seilent/funecomp).

## Recovery

The V1 and R1 have their own recovery: safe start, brightness, screen off and max volume, backup and restore to the
card, settings and factory reset, USB storage and USB debugging, a log copy, firmware flashing from the card, and the
built in player back after a player update. Power menu > recovery (Settings > Power with the power menu off), or hold
Play while it boots.

The NW-A105's recovery installs an image from the card, boots Android or reboots to fastboot. Power menu > reboot >
recovery.

## Audiobooks

`.m4b` files, audiobook tagged files and anything in an Audiobooks folder are books. They get their own Home item,
list their chapters and resume where they stopped. Now Playing skips 30 s and plays books at 0.75x to 2x.

## Screenshots

Captured on the Sony NW-A105.

<table>
<tr><td align="center"><img src="media/turnstile.gif" width="180"><br>Turnstile</td><td align="center"><img src="media/lyrics.gif" width="180"><br>Lyrics</td><td align="center"><img src="media/saver.gif" width="180"><br>Saver</td></tr>
</table>

<table>
<tr><td align="center"><img src="media/home.png" width="140"><br>Home</td><td align="center"><img src="media/hub-albums.png" width="140"><br>Albums</td><td align="center"><img src="media/album.png" width="140"><br>Album</td><td align="center"><img src="media/artist.png" width="140"><br>Artist</td><td align="center"><img src="media/nowplaying.png" width="140"><br>Now playing</td></tr>
<tr><td align="center"><img src="media/queue.png" width="140"><br>Queue</td><td align="center"><img src="media/settings.png" width="140"><br>Settings</td><td align="center"><img src="media/eq.png" width="140"><br>EQ</td><td align="center"><img src="media/quickplay.png" width="140"><br>Quickplay</td></tr>
</table>

## Music in the Screenshots

[HARMONICS vol.2 夢](https://open.spotify.com/album/2xauMFJ19RRdEXx0pOArg9)

## Issues and Pull Requests

Issues and pull requests are off for now. There are still bugs and optimization left, and development is not slowing
down yet. Bug reports open when it does.

## License

GPL-3.0-or-later, with an additional permission for linking with fdk-aac and libdbus. See [LICENSE](LICENSE). Third
party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).
