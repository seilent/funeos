# funeOS

A music player firmware for the TempoTec V1 and the HiBy R1, in place of the stock player. It also builds for the Hidizs AP80 and the Sony NW-A105 (no installer yet). On the Pocket Block it builds as an app for the Blockie image, the library in `music/` on the data partition, and as the menu of Blockie's recovery (boot targets and card mounts). In `music/` it writes only playlists and the scrobbler log.

USB debugging (adb) is off on release images: Settings > connect > usb debugging.

Recovery on the V1 and R1: start safe, brightness, screen off and max volume, backup and restore to the card,
settings and factory reset, USB storage, a log copy and firmware flashing from the card. Power menu > recovery.
Or hold Play while it boots.

Initially developed with the AP80 in mind, but I bought a TempoTec V1 and it's simply the better device. AP80 images
are on hold, other devices come once I have them.

## Install

Firmware images are on [funeos.com](https://funeos.com).

## Screenshots

Captured on the Sony NW-A105.

<table>
<tr><td align="center"><img src="media/turnstile.gif" width="180"><br>Turnstile</td><td align="center"><img src="media/lyrics.gif" width="180"><br>Lyrics</td><td align="center"><img src="media/saver.gif" width="180"><br>Saver</td></tr>
</table>

<table>
<tr><td align="center"><img src="media/home.png" width="140"><br>Home</td><td align="center"><img src="media/hub-albums.png" width="140"><br>Albums</td><td align="center"><img src="media/album.png" width="140"><br>Album</td><td align="center"><img src="media/artist.png" width="140"><br>Artist</td><td align="center"><img src="media/nowplaying.png" width="140"><br>Now playing</td></tr>
<tr><td align="center"><img src="media/queue.png" width="140"><br>Queue</td><td align="center"><img src="media/settings.png" width="140"><br>Settings</td><td align="center"><img src="media/eq.png" width="140"><br>EQ</td><td align="center"><img src="media/quickplay.png" width="140"><br>Quickplay</td></tr>
</table>

## Issues and Pull Requests

Issues and pull requests are off for now. funeOS is still in active development, with bugs and optimization left to do. Bug reports open once development slows down.

## License

GPL-3.0-or-later with an additional permission for linking with fdk-aac and libdbus, see [LICENSE](LICENSE).
Third party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).
