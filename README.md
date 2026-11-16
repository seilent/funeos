# fune

A music player firmware for the TempoTec V1 and the HiBy R1, in place of the stock player. It also builds for the Hidizs AP80 and the Sony NW-A105 (no installer yet). On the Pocket Block it builds as an app for the Blockie image, the library in `music/` on the data partition, and as the menu of Blockie's recovery (boot targets, card mounts, USB storage, card erase). In `music/` it writes only playlists and the scrobbler log.

USB debugging (adb) is off on release images: Settings > connect > usb debugging.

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

## Features

- Home with Quickplay, music hub (albums, artists, playlists, songs, genres, folders), artist and album pages, now playing, queue, playlists, history
- Quickplay: the current track on top while the queue has one (a paused track resumes), then pins, history and new albums; a tap on any of them opens now playing
- Apps on the home menu. Installs and updates from `apps/` on the SD card. Hold an app to remove it or clear its data
- Search from the jump grid. Matches titles, artists and albums, kana and romaji
- Album column: a letter picked in the Albums jump grid opens the album list at that letter, each album with its tracks
- Albums with no album artist tag group by folder. Mixed artists show as various artists, CD1 and CD2 folders are one album
- Play through: at the end of the queue the next folder or album, a picked playlist or the whole library plays. Settings > Library > Play through
- Resume from the last track and position, the last track or nothing. Settings > Library > Resume
- A play, shuffle or song pick opens now playing
- Album pages have play and shuffle under the art
- Favorites in `Playlists/favorites.m3u8` on the SD card
- Lyrics on now playing from an `.lrc` file beside the track, embedded tags, or sent by the phone app. Synced lyrics win. Word timed `.lrc` files show as line synced lyrics
- Lyrics mode on now playing: hold power 0.5 s or tap the lyrics mark. It stays on across songs and restarts until the power hold or back turns it off. Lyrics without timestamps scroll by touch
- Lyrics mode background is the song's cover, the artist photo when the song has none
- Lyrics offset per song, from -60 s to +60 s in 100 ms steps. Tap the lyrics in lyrics mode > Offset
- Current lyric line on the lock screen
- Hebrew and Arabic lyrics read right to left
- Saver scenes pan the artist, title, album, elapsed time and cover in upright, upward and 45 degree rows over the artist photo, the song's cover when there is none. Each new song shows now playing for a few seconds.
- Saver off, on, or only while charging. It starts on now playing 10 s after the last input, and any other page opens now playing after 20 s without input. Settings > Screens > Saver
- Saver with the song's lyrics as its text, synced or plain. Settings > Screens > Lyrics scene
- Blurred artist photo behind the saver. Settings > Screens > Saver blur
- Previous and next over the saver change the song and keep the saver
- Lock screen at each wake, swipe up to unlock. Play, previous, next and volume work on it. Off by default. Settings > Screens > Lockscreen
- Playlist editing and rename for `.m3u8`, `.m3u` read only. New playlists go to `Playlists/`
- Imported playlists with no song in the library are hidden
- The playlist being played shows in the accent
- The playing song's artists, album, genre and folders show in the accent
- Accent off draws everything white. Settings > Display > Accent
- Small text on the TempoTec V1 draws larger and heavier
- CUE sheets, a `.cue` in the folder or embedded in FLAC. An `.lrc` beside the image is cut to each track
- FLAC, ALAC, MP3, AAC, Vorbis, Opus, WAV, AIFF, CAF, APE, DSF, DFF. Gapless.
- MP4 files of any length
- Quick MP3 seeks in long files, sample exact in CUE images
- DSD plays as DoP on the V1 and on the HiBy R1 with the `codec` set (up to DSD128 on the R1), or as PCM with EQ, at
  the PCM level with overs limited. Settings > Output > DSD output
- Parametric EQ up to 10 bands, Reset custom starts over. Settings > Effects > EQ
- EQ peak gain, preamp included. Settings > Effects > EQ > Peak gain
- 10 band graphic EQ, automatic preamp. Settings > Effects > EQ > Mode
- Correction EQ for the earphone, before the EQ, per output and per Bluetooth headset. Settings > Effects > Correction EQ
- Named EQ presets, renamed and updated on the device. An unsaved custom EQ is saved as a preset before an edit replaces it. Settings > Effects > EQ > Save preset, Update preset, Rename preset
- Volume drops to a safe level when the headphones EQ file is missing
- AutoEQ ParametricEQ and GraphicEQ import from anywhere on the SD card, presets export to `EQ`. Settings > Effects > EQ > Import, Export preset
- Typed EQ values, date and time. Hold the value
- Settings values pick from a list. A turn tries the value, back undoes it. Priority, max volume, gain, DSD output,
  crossfeed, tube, stereo width and ReplayGain apply on select
- DAC digital filter (NOS on the TempoTec V1, and on the HiBy R1 with the `codec` set), balance, max volume and power on
  volume. Settings > Output
- Volume 1 is -66 dB and 100 is the max volume level (TempoTec V1, HiBy R1). At max volume 100 the steps are 1 dB, then 0.5 dB at the top
- DRE always on (TempoTec V1, HiBy R1 with the `codec` set)
- Gain, HIGH, MID, LOW (TempoTec V1, HiBy R1 with the `codec` set). Settings > Output > Gain
- DAC power up in the datasheet order, no pop at the first track (TempoTec V1)
- Brightness, 10 to 100%. Settings > Display > Brightness
- Boot logo: fune, the stock logo or a picture from the SD card `Pictures` folder (TempoTec V1, HiBy R1). Settings > Display > Boot logo
- ReplayGain, track or album. Settings > Effects > Replaygain
- Crossfade, off by default. Settings > Effects > Crossfade
- Crossfeed, off by default. Settings > Effects > Crossfeed
- Tube stage, off by default. Settings > Effects > Tube
- Stereo width, 50% to 200%, off by default. Settings > Effects > Stereo width
- Bluetooth in: phone audio with track info and cover art, LDAC (TempoTec V1, HiBy R1, Sony NW-A105). When the player connects the phone it uses the codec set in Bluetooth > Settings > Codec, else the best one the phone has. A phone that connects on its own keeps its codec
- The Bluetooth page connects the last used phone. Some phones stop a stream the player starts; the player then waits for the phone to connect. A stream the player starts runs at 48 kHz or lower
- Bluetooth out: LDAC, aptX HD, aptX, AAC, SBC, reconnects after a dropout. After a stall the headphones pick up at normal speed. Headsets and cars get the track info, position, repeat and shuffle. Off with Bluetooth > Settings > Bluetooth
- A device that both sends and takes audio, like a Linux handheld, is under Bluetooth > Phone and Bluetooth > Headphones. A pick under one switches to that role
- Headphones and cars pair from Bluetooth > Headphones > Search, or from their own screen while Bluetooth > Pairing or Settings > System > Pair phone app is open. A car that also sends audio, paired while Bluetooth > Pairing is open, is a phone
- A headset or car that wants a PIN other than 0000 asks for it on Search, a car on its second tap (wait a few seconds after the first). A car with a screen shows its code to confirm, a keypad device the code to type on it
- Plugged in headphones take over from a Bluetooth headset and turn Bluetooth off, or the last plugged or connected plays, or the headset stays. Settings > Output > Priority
- The TempoTec V1 has no headphone detect: Jack plays on the jack, Bluetooth on a connected headset. A headset picked on the Bluetooth page stays the output under Jack until the jack or another headset is picked
- EQ for Bluetooth: phone audio uses the headphones EQ, headsets their own. Bluetooth > EQ
- Android companion app over Bluetooth: playback, queue, library with genres, delete songs and albums, settings, EQ, track art, lyrics, clock, plays for scrobbling and firmware images. Settings > System > Phone app, then Pair phone app
- Plays past the scrobble rule go to `.scrobbler.log` on the SD card root, which the phone app uploads and clears when linked, or to the phone app only, or nowhere. Settings > System > Scrobble
- Away from the phone, waiting plays go to Last.fm and ListenBrainz over Wi-Fi with the phone app's login. The player turns Wi-Fi on for a short send at most once an hour, above 20 % battery (TempoTec V1, HiBy R1)
- TIDAL plays scrobble as card plays
- Artist photos from the app as the now playing backdrop. Settings > Screens > Artist photo. Long press the backdrop to block the photo or pick one on the phone
- TIDAL rows show covers and artist pictures. A photo from the app wins over the TIDAL picture
- TIDAL lyrics on now playing. Synced lyrics win, then lyrics from the app over TIDAL's
- The row menu on TIDAL tracks, albums, playlists and mixes: play, play next, add to now playing, shuffle on albums, playlists and mixes
- TIDAL plays show in History and Quickplay
- TIDAL plays go to TIDAL's Recently played, whatever the Scrobble setting
- TIDAL downloads to the card for offline play, locked after 30 days offline
- TIDAL sign in and sign out from the phone app
- Wi-Fi join, 2.4 GHz, WPA2 or open (TempoTec V1, HiBy R1). Settings > Connect > Wi-Fi
- Wi-Fi comes up while a TIDAL page is open
- Settings and EQ presets backup to the SD card `Backup` folder, Wi-Fi and pairings stay on the player. Settings > System > Export settings, Import settings
- Wi-Fi networks from `wifi.txt` on the card root: `ssid=` and `password=` lines, a blank line between networks. Deleted after the import
- TIDAL client keys from `tidal.txt` on the card root: `client_id=`, `client_secret=`, `pkce_client_id=` and `pkce_client_secret=` lines. Deleted after the import, with streaming on
- The player shows as fune v1, fune r1 or fune ap80 over USB, MTP and Bluetooth, and as fune-v1 or fune-r1 on Wi-Fi
- USB storage. A plug asks: USB storage, MTP (TempoTec V1 and HiBy R1), USB audio or cancel. Settings > Connect > USB mode > Prompt, or Storage to go straight in
- MTP on the TempoTec V1 and the HiBy R1: the card stays on the player and keeps playing. Settings > Connect > USB mode > MTP, or MTP in the plug dialog. A plug in MTP mode reconnects once
- MTP on the Pocket Block: Blockie runs umtprd from `build/pb/umtprd.conf` on `music/`; files added over MTP show in the library about 2 s after the copy ends
- On the Pocket Block leaving funeOS asks CLOSE PLAYER or KEEP IN BACKGROUND; kept, the music goes on and a Home tap shows the mini player over the app in front
- On the Pocket Block the mini player hides while the power menu is open
- Bluetooth headphones pair from the Bluetooth page on the Pocket Block too; a headset that only pairs when it starts the pairing itself cannot pair there
- On the Pocket Block the keyboard takes the D-pad in four directions: A types, X deletes, Start is done, B goes back
- USB DAC page (TempoTec V1, HiBy R1): host rate and EQ, gain, USB DAC feedback and output (jack or Bluetooth headset). Settings > Connect > USB mode > Audio
- Each SD card keeps its own library, queue, history and pins. With no card the lists show NO CARD
- A card insert shows MOUNTING SD CARD until its library is loaded, a new card until its first scan ends. At power on a known card opens on the home screen
- Rescan library shows a SCANNING page with the song count until the scan ends. Settings > Library > Rescan library. Long press it to read every file again
- A folder that fails to read keeps its songs until it reads again
- Format the SD card as FAT32, labeled FUNEV1, FUNER1 or FUNEAP80. Settings > Library > Format card
- The card is checked after an unclean removal, read only until the check ends. Settings > Library > Check card
- Lost clusters and service files left too long by a cut are repaired when the card is not in use: at power off,
  before the next mount, or with Check card. Other damage keeps the card read only: repair it on a computer (USB STORAGE)
- A read only card shows CARD READ ONLY
- Sleep timer, idle shutdown
- Power off shows POWERING OFF until the power is cut
- Charge limit: charging stops at 4.20 V (TempoTec V1, HiBy R1). Settings > Power > Charge limit
- Charge speed: normal, 500 mA or 300 mA (TempoTec V1, HiBy R1). Settings > Power > Charge speed
- Status clock, 24 or 12 hour, battery percent and volume. Settings > Display
- Status LED by stream rate, codec and charging, a color per state (TempoTec V1, HiBy R1). Settings > Display > LED
- Quickplay panel on or off. Settings > Screens > Quickplay
- Nav bar with back, home and a custom button (play/pause, now playing, bluetooth, next, shuffle all, search or settings), back on the left or right. Off by default. Settings > Screens > Nav bar, Nav order, Nav button. Hidden on home and on now playing. On now playing swipe up from the bottom edge to show it, swipe up on it for the queue. Above menus and dialogs on pages, its back closes them
- Shortcut panel: drag down from the status row. Bluetooth, Wi-Fi, gain, sleep timer, brightness and playback

## Controls

TempoTec V1 and Hidizs AP80:

| Input | Action |
|---|---|
| Previous / next | Move focus. Previous or next track on now playing |
| Previous / next hold | Keep moving focus. On now playing seek, faster the longer it's held, on into the next song. Also with the screen off and under the saver |
| Play | Select. Play/pause on now playing |
| Play double press | Back. Closes menus, lyrics mode and now playing, restores a value being adjusted. Shuffles the library on home with music focused |
| Play hold | Menu for the focused row. Quickplay on home. On now playing a menu: repeat and shuffle (play steps them), add to or remove from favorites, queue, track info, the backdrop's block image and wrong artist, lyrics offset |
| Volume up / down | Previous or next pivot on pages with pivots, hold for the volume overlay. Volume elsewhere |
| Power | Screen off and on |
| Power hold 0.5 s on now playing | Lyrics mode on and off |
| Power double press | Now playing, and back |
| Power hold 2 s | Power menu |

On the AP80 the knob press is the play key and the play/pause key is the power key. The wheel moves the focus
as previous and next do on the V1, and is the volume on now playing, with the screen off and while the volume overlay
is up (clockwise louder). Previous and next switch pivots on pages with pivots and open the volume overlay elsewhere
or when held; on now playing they are the track keys and their holds seek as on the V1. The in-line
remote and headset buttons are previous track, play/pause and next track on every page, the remote's rewind and fast
forward seek.

Touch, on every device:

| Input | Action |
|---|---|
| Tap | Select |
| Finger on a dim title, pivot label or item | Lit white while held, a home item also turns bold |
| Finger on a row, menu item or home item | Its title glows while held |
| Title on now playing | Queue |
| Swipe left or right on now playing | Next or previous track |
| Swipe left or right on a page with pivots | Next or previous pivot, also right after a scroll without lifting |
| Tap on the active pivot label | Scroll to the top |
| Swipe right on home | Quickplay. Swipe left on the shrunken home menu to go back |
| Swipe in from either side edge | Back, also closes a menu |
| Swipe down on a menu | Close it |
| Swipe up from the bottom edge on now playing | Queue |
| Swipe up on the lock screen | Unlock, past halfway or with a flick |
| Progress line on now playing | Tap or drag to seek |
| Play ring on home | Shuffle the library and open now playing |
| Play ring on an album (artist page, album column page) | Play the album and open now playing |
| Heart on now playing | Add or remove the favorite |
| Cover on now playing | Volume overlay |
| Long press on a row or tile | Menu: play next, add to now playing, add to playlist, pin to Quickplay; on songs track info, go to album, delete. On a Quickplay tile: pin or unpin, play next, add to now playing. On an album page's rings, art or title: the album's menu |
| Long press on the title on now playing | Track info: album, genre, year, format, rate, bit depth, channels, bitrate, duration, size, path |
| Long press on the now playing backdrop | Block image, wrong artist, pick image (phone app linked). Not on the song's cover in lyrics mode |
| Lyrics mark on now playing | Lyrics mode |
| Tap in lyrics mode | Lyrics offset |
| Plus or minus on a value | Step it. Exit keeps it, long press on the number to type it |
| Volume overlay | Slide up or down for volume, plus or minus to step it. Play/pause, previous and next on the middle row, slide sideways on it to seek, hold previous or next to seek. An edge swipe doesn't go back while it's up. Tap elsewhere to close |
| Page title tap | Back. Up one folder in folders |
| Track toast tap (the strip at the bottom) | Now playing |

HiBy R1:

| Input | Action |
|---|---|
| Previous (the previous icon key) | Previous track |
| Previous hold | Seek back, faster the longer it's held, also with the screen off and under the saver |
| Next | Next track |
| Next hold | Seek forward, faster the longer it's held, on into the next song, also with the screen off and under the saver |
| Volume up / down | Volume |
| Power | Screen off and on |
| Power hold 0.5 s on now playing | Lyrics mode on and off |
| Power double press | Play/pause |
| Power hold 2 s | Power menu |

With a phone connected, back on the Bluetooth page asks to hold play or the screen 2 s; the page title held 2 s also
closes it. The USB DAC page does the same with a host connected.

Volume with the screen off (Settings > Power > Lock volume).

Sony NW-A105:

| Input | Action |
|---|---|
| Previous | Previous track |
| Previous hold | Seek back, faster the longer it's held, also with the screen off and under the saver |
| Play | Play/pause |
| Next | Next track |
| Next hold | Seek forward, faster the longer it's held, on into the next song, also with the screen off and under the saver |
| Volume up / down | Volume |
| Power | Screen off and on |
| Power hold 0.5 s on now playing | Lyrics mode on and off |
| Power double press | Play/pause |
| Power hold 2 s | Power menu |
| HOLD switch | Drops touch, the keys or both while on. Settings > Power > Hold |

Pocket Block:

| Input | Action |
|---|---|
| D-pad up / down | Move focus. Volume on now playing |
| D-pad left / right | Previous or next pivot |
| A | Select |
| B | Back |
| Y | Play/pause |
| L1 / R1 | Previous or next track |

With the mini player up, A is play/pause, left and right the tracks and up and down the volume.

## To Do

- Native DSD

## Install

Releases carry `v1.upt.sig` and `r1.upt.sig` beside the images. An image sent from the phone app needs its `.sig`:
fune stores no image whose signature does not check.

### TempoTec V1

1. Download `v1.upt` from the [releases](https://github.com/seilent/funeos/releases).
2. Copy it to the root of the SD card. Keep no `update.upt` on a card used in the V1, its recovery flashes that file too.
3. Run the firmware update in the stock player.

Leave `v1.upt` on the card. Recovery flashes it again with no PC.

ADB is on at boot, the serial is `fune_v1_` and the first 4 hex digits of the chip ID.

### HiBy R1

Download `r1.upt` from the releases and copy it to the root of the SD card. Keep no other `.upt` there, the R1
recovery flashes `update.upt` too. Hold Volume Up at power on for the recovery, or run the SD update in the stock
player. From ADB: `bootmode.sh Recovery; reboot`. Leave `r1.upt` on the card.

ADB is on at boot, the serial is `fune_r1_` and the first 4 hex digits of the chip ID.

### Hidizs AP80

The releases have no AP80 image. Build `update.upt` (see Build), copy it to the root of the SD card and run the
firmware update in the stock player.

ADB is on at boot: `adb -s 0123456789ABCDEF shell`.

### Sony NW-A105

No installer yet.

Home, the Quickplay pan and the toast draw on the GPU. After two GPU faults the CPU draws everything and Settings >
System > About shows GPU OFF; `echo 0 > /data/funeos/gpufail` over ADB brings the GPU back at the next start.

## Back to Stock

Download V1.2 from the [TempoTec firmware page](https://www.tempotec.net/pages/firmware-download) (the V1.2 "Click
here" folder holds `v1.upt`), copy `v1.upt` to the SD card root and start recovery with the hardware buttons. From
ADB: `bootmode.sh Recovery; reboot` with the image on the card.

R1: download `r1.upt` (V1.6) from the [HiBy help center](https://store.hiby.com/apps/help-center), "R1 Firmware V1.6
Update", copy it to the SD card root and hold Volume Up at power on. From ADB: `bootmode.sh Recovery; reboot` with the
image on the card.

AP80: download "AP80 V2.3 Firmware" from the [Hidizs download center](https://www.hidizs.net/pages/download-center),
copy it to the SD card root as `update.upt` (remove any `ap80.upt` there), then Settings > System > About > Update
firmware. From ADB: `echo recovery > /proc/jz/reset/reset; reboot` with the image on the card.

## Crash Loop

Three crashes in a row before fune has run 10 minutes reboot the V1 or the R1 into recovery once, which flashes the
`v1.upt` or `r1.upt` on the SD card. If the same build crashes three more times, fune stays off, ADB stays up and the
screen asks for the stock image and the button recovery.

Before that reboot fune checks every image recovery would flash (`v1.upt` or `r1.upt`, and `update.upt`) against
its `.sig`. An image that is not signed, is for another board or is older than the running build, no card, or a card
that does not mount read only, keeps fune off with the reason on the screen and no reboot.

On a dev build, when `v1.upt` (`r1.upt`) on the card is the known good image its `v1.upt.k` (`r1.upt.k`) record names,
the screen asks only for the button recovery (V1: hold Volume Up at power on).

AP80: three crashes in a row reboot into recovery, which flashes the `update.upt` on the SD card, after the same check
(`ap80.upt`, `update.upt`).

A freeze where fune waits on the card does not count toward the recovery flash. The log of the last freeze is kept in
`/data/funeos/hang.log`. If the card still does not answer a minute later, the device reboots, at most once every
30 minutes.

A player crash leaves its fault record in `/data/funeos/crash.log`.

After a kernel freeze or panic the V1 restarts by itself and keeps the kernel log in `/data/funeos/kcrash/`. After a
kernel fault the V1 or the R1 reboots once, at most every 30 minutes, and the next start shows a notice.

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
screenshots to `player/out/v1/shots/`. `player/dev/device-test.sh` runs the MIPS tests on the device over ADB.
`FUNEOS_ASAN=1 player/build.sh` builds the host tests with ASan and UBSan in `player/out/v1/asan/` and runs them.
`build/v1/fw.sh all` (passwordless `sudo -n`) writes `work/out/v1.upt` and checks it against stock.
The builds fail when `player/board/configs.txt` or the values and compiler tables there no longer match the build
lists; `player/tools/configs.sh` rewrites them (`--lists` for `configs.txt` alone, no compiler run).
`player/tools/reach.py BASE HEAD` lists the boards, builds and test cases a change reaches.

The V1 kernel builds from Ingenic's X1600 SDK (`kernel/fetch.sh` downloads it, about 1 GB) with `kernel/build.sh` in a
podman container, output beside the checkout in `<checkout>-kernel-out` (`FUNEOS_KERNEL_OUT`). `build/v1/fw.sh`
puts that kernel in the image with every module set of `kernel/modules.tsv`. `FUNEOS_V1_KERNEL` picks another kernel
output, `FUNEOS_V1_SETS` the sets (the needs between them are in `sets-need.txt` of the kernel output, empty for the
kernel set only).
`FUNEOS_V1_KERNEL=stock` keeps the stock kernel and modules.
The V1 codec module rewrites only what changed since its last full load when a stream starts muted.
`/usr/data/funeos/dev/nowarmtrim` turns that off at the next boot or player start.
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
