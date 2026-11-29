# funeOS

A music player firmware for the TempoTec V1 and the HiBy R1, in place of the stock player. It also builds for the Hidizs AP80 and the Sony NW-A105 (no installer yet). On the Pocket Block it builds as an app for the Blockie image, the library in `music/` on the data partition, and as the menu of Blockie's recovery (boot targets and card mounts). In `music/` it writes only playlists.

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

## Music in the Screenshots

The screenshots show music from my library:

- [HARMONICS vol.2 夢](https://open.spotify.com/album/2xauMFJ19RRdEXx0pOArg9), various artists
- [吟遊詩人の置き手紙](https://www.minstrel-record-1223.com/) by 酔シグレ
- [Alchemy (SiL Ver.)](https://www.she-is-legend.com/#discography) by She is Legend
- [Bougainvillea](https://open.spotify.com/album/3VPJdPLhVXSShrthk5eD4R) by 麻枝 准 × やなぎなぎ
- [ふんわりロマンティック](https://mooove.world/discography/discography-2137/) by #Mooove!
- [恋の宅配便](https://hololive.hololivepro.com/news/20211101-1-30/) by 瀬名航 feat. AZKi
- [ディア♥ヴォーカリスト Raving Beats!!!](https://rejetweb.jp/climax-records/news/cr210226_2/) by JET RAT FURY (ユゥ, CV. 花江夏樹)
- [暗殺教室 ベストアルバム ～Music Memories～](https://www.ansatsu-anime.com/2014-2016/discography/detail.php?id=1014141), 旅立ちのうた by 3年E組
- [Chocolate Adventure](https://www.youtube.com/watch?v=wlRpnn312Sc) (Neko Hacker), covered by ころねぽち
- [Human (a Android works)](https://www.youtube.com/watch?v=AYp5aUKipgw) (椎名もた), covered by 000

The artist photo behind Now Playing is [酔シグレ](https://www.youtube.com/channel/UC6LfIWARVzv6l2OexwbKNHw)'s.

## Issues and Pull Requests

Issues and pull requests are off for now. funeOS is still in active development, with bugs and optimization left to do. Bug reports open once development slows down.

## License

GPL-3.0-or-later with an additional permission for linking with fdk-aac and libdbus, see [LICENSE](LICENSE).
Third party components and their licenses: [THIRD_PARTY.md](THIRD_PARTY.md).
