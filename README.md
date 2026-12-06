# funeOS

A Zune HD style music player for the TempoTec V1, the HiBy R1 and the Sony NW-A105.

<table>
<tr><td align="center"><img src="media/turnstile.gif" width="180"><br>Turnstile</td><td align="center"><img src="media/lyrics.gif" width="180"><br>Lyrics</td><td align="center"><img src="media/saver.gif" width="180"><br>Saver</td></tr>
</table>

<table>
<tr><td align="center"><img src="media/home.png" width="140"><br>Home</td><td align="center"><img src="media/hub-albums.png" width="140"><br>Albums</td><td align="center"><img src="media/album.png" width="140"><br>Album</td><td align="center"><img src="media/artist.png" width="140"><br>Artist</td><td align="center"><img src="media/nowplaying.png" width="140"><br>Now Playing</td></tr>
<tr><td align="center"><img src="media/queue.png" width="140"><br>Queue</td><td align="center"><img src="media/settings.png" width="140"><br>Settings</td><td align="center"><img src="media/eq.png" width="140"><br>EQ</td><td align="center"><img src="media/quickplay.png" width="140"><br>Quickplay</td></tr>
</table>

Taken on the NW-A105.

## Install

Images are on [funeos.com](https://funeos.com). For the NW-A105 there is also funeos-install.exe, a Windows installer
that downloads the image and takes you through a backup and the install.

Updates come from funeos.com, the card or the phone. AUTO UPDATE: Settings > system > ABOUT > UPDATE FIRMWARE. Off by
default.

## funeCOMP

funeOS works best with [funeCOMP](https://github.com/seilent/funecomp), the Android app. Over Bluetooth, the phone
controls playback, the queue, the library, settings and EQ, and sends the player lyrics and artist photos. Music on
the phone plays on the V1 through its headphone jack.

To pair: Settings > system > PHONE APP, then PAIR PHONE APP. The APK is on [funeos.com](https://funeos.com).

## Web UI

Over Wi-Fi, in the Zune desktop's style: Settings > connect > WEB UI.

## Playback

- FLAC, ALAC, AAC, MP3, Opus, Vorbis, WAV, AIFF, APE, WavPack, DSF and DFF, gapless, up to 384 kHz (192 kHz on the NW-A105)
- Parametric and graphic EQ, ReplayGain, crossfeed and crossfade
- Bluetooth headphones over LDAC, aptX, AAC or SBC, and USB DAC on the V1 and R1
- Audiobooks with chapters, resume and 0.75x to 2x
- Scrobbling to Last.fm and ListenBrainz

## Recovery

The V1 and R1 have a recovery that needs no PC: hold Play at boot, or pick RECOVERY in the power menu. A safe version
of the firmware stays on the card for recovery to flash back. Recovery also has safe mode, the built in player after a
player update, backup and restore to the card, resets and log copies. I hope you never need it.

On the NW-A105, recovery is in the power menu under REBOOT > RECOVERY, for installing an image from the card or
booting Android.

## Devices

On the bench: the Sony NW-A30 and NW-A50 series, the iBasso DX160 and the Hidizs AP80. Other devices come once I have
them.

## Music in the Screenshots

[HARMONICS vol.2 夢](https://open.spotify.com/album/2xauMFJ19RRdEXx0pOArg9)

## Issues and Pull Requests

Issues and pull requests are off for now. There are still bugs and optimization left, and development is not slowing
down yet. Bug reports open when it does.

## License

GPL-3.0-or-later, with an additional permission for linking with fdk-aac and libdbus. See [LICENSE](LICENSE). Third
party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).

## Support Me

fune is a hobby project that I work on in my free time. Any support is greatly appreciated! Every donation goes toward
buying more DAPs for my GAS, I mean more device support.

[Support me on Ko-fi](https://ko-fi.com/seilent)
