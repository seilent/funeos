#!/usr/bin/env bash
set -euo pipefail
export MAGICK_THREAD_LIMIT=1

out=$(realpath -m "${1:?usage: fixtures.sh DIR [FONT_DIR]}")
fonts=$(realpath -m "${2:-${out%/*}/fonts}")
rm -rf "$out.part"
mkdir -p "$out.part"
cd "$out.part"

ff() { ffmpeg -hide_banner -loglevel error -y "$@"; }
tone() { echo -f lavfi -i "sine=frequency=440:sample_rate=$1:duration=$2"; }

mkdir -p img lib/flac lib/mp3 lib/m4a lib/wav lib/folder lib/broken rg same artfail shared artbig/folder

magick -size 600x600 gradient:'#3050a0-#e0a030' -sampling-factor 4:4:4 -interlace none -quality 90 img/cover600.jpg
magick -size 200x200 gradient:'#c04040-#40c0c0' -sampling-factor 4:4:4 -interlace none -quality 90 img/cover200.jpg
magick -size 1000x1000 gradient:'#20a060-#a02060' -sampling-factor 4:2:0 -interlace JPEG -quality 90 img/prog1mp.jpg
magick -size 1140x1140 gradient:'#a0a020-#2020a0' -sampling-factor 4:4:4 -interlace JPEG -quality 90 img/prog444.jpg
magick -size 3000x3000 gradient:'#601010-#10a0a0' -sampling-factor 4:2:0 -interlace JPEG -quality 85 img/prog3000.jpg
magick -size 4000x4000 gradient:'#000000-#ffffff' -rotate 90 PNG24:img/big4000.png
magick -size 1000x1000 gradient:'#ff0000-#0000ff' -interlace PNG PNG24:img/adam7big.png
magick -size 1000x1000 gradient:'#ff0000-#0000ff' -interlace none PNG24:img/flat1000.png
magick -size 400x400 gradient:'#00ff00-#ff00ff' -interlace PNG PNG24:img/adam7small.png
magick -size 900x900 gradient:'#ffff00-#0000ff' -interlace PNG PNG24:img/adam7cap.png
magick -seed 17 -size 1400x1400 plasma:'#304050-#d0b070' -blur 0x2 -interlace PNG PNG24:img/adam7_1400.png
magick -seed 19 -size 300x300 plasma:'#503020-#70b0d0' -blur 0x1 -interlace PNG PNG24:img/adam7_300.png
magick -seed 5 -size 800x800 plasma:'#203040-#c0a060' -interlace none -quality 92 img/noise800.jpg
magick -seed 7 -size 1400x1400 plasma:'#304050-#d0b070' -blur 0x2 -sampling-factor 4:2:0 -interlace JPEG -quality 90 \
    img/prog1400.jpg
magick -seed 9 -size 1600x1600 plasma:'#502030-#70c0d0' -blur 0x2 -sampling-factor 4:2:0 -interlace JPEG -quality 90 \
    img/prog1600.jpg
magick -seed 13 -size 2000x2000 xc:gray +noise Random -sampling-factor 4:4:4 -interlace JPEG -quality 100 img/prognoise.jpg
magick -seed 15 -size 1200x1200 plasma:'#406020-#c0a0e0' -blur 0x2 -sampling-factor 4:2:2 -interlace JPEG -quality 90 \
    img/prog422.jpg
magick -seed 17 -size 1600x1600 plasma:'#202020-#e0e0e0' -blur 0x2 -colorspace Gray -interlace JPEG -quality 90 \
    img/proggray.jpg
magick -seed 21 -size 1300x1300 plasma:'#603040-#a0e0c0' -blur 0x2 -sampling-factor 1x2 -interlace JPEG -quality 90 \
    img/prog440.jpg
magick -seed 23 -size 1300x1300 plasma:'#204060-#e0a0c0' -blur 0x2 -sampling-factor 4x1 -interlace JPEG -quality 90 \
    img/prog411.jpg
magick -seed 25 -size 600x600 xc:gray +noise Random -sampling-factor 4:4:4 -interlace JPEG -quality 100 img/prognoise600.jpg
magick -seed 19 -size 1400x1400 plasma:'#305070-#e0c080' -blur 0x2 -sampling-factor 4:2:0 -interlace none -quality 92 \
    img/base1400.jpg
printf '%s\n' '0,1,2: 0-0, 0, 2;' '0: 1-5, 0, 3;' '2: 1-63, 0, 2;' '1: 1-63, 0, 2;' '0: 6-63, 0, 3;' '0: 1-63, 3, 2;' \
    '0: 1-63, 2, 1;' '0: 1-63, 1, 0;' '2: 1-63, 2, 1;' '2: 1-63, 1, 0;' '1: 1-63, 2, 1;' '1: 1-63, 1, 0;' \
    '0,1,2: 0-0, 2, 1;' '0,1,2: 0-0, 1, 0;' > img/refine.scans
jpegtran -scans img/refine.scans -outfile img/progrefine.jpg img/base1400.jpg
magick -seed 41 -size 160x160 plasma:'#2050a0-#e0a050' -blur 0x2 -sampling-factor 4:2:0 -interlace JPEG -quality 90 \
    img/prog160.jpg
magick -seed 43 -size 320x320 plasma:'#a03060-#60c0a0' -blur 0x2 -sampling-factor 4:2:0 -interlace JPEG -quality 90 \
    img/prog320.jpg
magick -seed 45 -size 750x750 plasma:'#305020-#d0a0e0' -blur 0x2 -sampling-factor 4:2:0 -interlace JPEG -quality 90 \
    img/prog750.jpg
magick -seed 47 -size 750x750 plasma:'#603010-#20a0e0' -blur 0x2 -sampling-factor 4:4:4 -interlace JPEG -quality 90 \
    img/prog750s444.jpg
magick -seed 49 -size 750x750 plasma:'#406080-#e0c060' -blur 0x2 -sampling-factor 4:2:0 -interlace none -quality 90 \
    img/base750.jpg
printf '%s\n' '0: 0-63, 0, 0;' '1: 0-63, 0, 0;' '2: 0-63, 0, 0;' > img/multi.scans
jpegtran -scans img/multi.scans -outfile img/basemulti.jpg img/base750.jpg
magick -size 900x500 xc:'#4080c0' -interlace none -quality 90 img/wide.jpg
magick -seed 31 -size 4000x3000 plasma:'#203050-#e0c090' -attenuate 0.4 +noise Gaussian -sampling-factor 4:2:0 \
    -interlace none -quality 95 img/photo4000.jpg
magick -seed 33 -size 8192x800 plasma:'#203050-#e0c090' -attenuate 0.4 +noise Gaussian -sampling-factor 4:2:0 \
    -interlace none -quality 90 img/pano8192.jpg
magick -size 4000x3000 gradient:'#205080-#e0a040' -sampling-factor 4:2:0 -interlace JPEG -quality 85 img/prog12mp.jpg
magick -size 800x1200 gradient:'#000000-#ffffff' -rotate -90 -interlace none -quality 95 img/land1200.jpg
magick -size 800x1200 gradient:'#000000-#ffffff' -interlace none -quality 95 img/port1200.jpg
magick -size 400x300 xc:'#808080' -interlace none -quality 90 img/small400x300.jpg
magick -size 200x300 xc:'#808080' -interlace none -quality 90 img/small200x300.jpg
for s in 360x480 240x320 384x480 256x320 480x800 512x800 540x720 576x720 960x720 992x720 720x1280 768x1280 750x1334 \
    1080x1920; do
    magick -seed 3 -size $s plasma:'#304060-#c09060' -blur 0x3 -sampling-factor 4:4:4 -interlace none -quality 90 \
        img/bd${s%x*}a.jpg
    magick -seed 11 -size $s plasma:'#602030-#40a0c0' -blur 0x3 -sampling-factor 4:4:4 -interlace none -quality 90 \
        img/bd${s%x*}b.jpg
    q=90
    ((${s%x*} < 720)) || q=75
    magick -seed 3 -size $s plasma:'#304060-#c09060' -interlace JPEG -quality $q img/bd${s%x*}prog.jpg
    magick -size $s xc:'#f0f0f0' -interlace none -quality 90 img/bd${s%x*}white.jpg
    magick -size $s gradient:'#000000-#141414' -sampling-factor 4:4:4 -interlace none -quality 95 img/bd${s%x*}dark.jpg
    magick -seed 5 -size $s plasma:'#e0e0d0-#ffffff' -interlace none -quality 90 img/bd${s%x*}hi.jpg
    magick -size $s xc:'#40a0c0' -colorspace CMYK -interlace none -quality 90 img/bd${s%x*}cmyk.jpg
done
magick -size 1000x1000 gradient:'#ffffff-#ece6d8' -interlace none -quality 92 img/lybright.jpg
magick -seed 51 -size 1000x1000 plasma:'#1c2a44-#f0b860' -interlace none -quality 92 img/lybusy.jpg
magick -size 1000x1000 xc:'#f2ead8' -font "$fonts/selawkb.ttf" -fill '#101010' -pointsize 230 -gravity center \
    -annotate 0 'LOUD\nTYPE' -interlace none -quality 92 img/lytext.jpg
magick -seed 53 -size 320x320 plasma:'#402060-#60d0a0' -blur 0x2 -interlace none -quality 92 img/lysmall.jpg
magick -size 1000x1000 xc:'#3070b0' -interlace none -quality 95 img/lyflat.jpg
mkdir -p lybg
for c in bright busy text small plain; do
    mkdir -p lybg/$c
    ff -f lavfi -i anullsrc=r=8000:cl=mono -t 60 -c:a flac -metadata title="Lyrics ${c^}" -metadata artist='Lumen' \
        -metadata album="Lyrics ${c^}" lybg/$c/01.flac
    printf '[00:00.00]Frost on the glade\n[00:05.00]Every wave sings once more\n' > lybg/$c/01.lrc
    [[ $c == plain ]] || cp img/ly$c.jpg lybg/$c/cover.jpg
done
mkdir -p lybg/song
ff -f lavfi -i anullsrc=r=8000:cl=mono -t 200 -c:a flac -metadata title='Lyrics Song' -metadata artist='Lumen' \
    -metadata album='Lyrics Song' lybg/song/01.flac
cp img/cover600.jpg lybg/song/cover.jpg
head -c $(($(stat -c %s img/cover600.jpg) / 2)) img/cover600.jpg > img/truncated.jpg
head -c $(($(stat -c %s img/prog1600.jpg) / 2)) img/prog1600.jpg > img/progtrunc.jpg
ff $(tone 44100 1) -i img/prog1400.jpg -map 0:a -map 1:v -c:a flac -c:v copy -disposition:v attached_pic \
    -metadata title='Big Embedded' artbig/prog1400.flac
ff $(tone 44100 1) -i img/adam7big.png -map 0:a -map 1:v -c:a flac -c:v copy -disposition:v attached_pic \
    -metadata title='Big Interlaced' artbig/adam7big.flac
ff $(tone 44100 1) -c:a flac -metadata title='Big Folder' artbig/folder/a.flac
cp img/prog1600.jpg artbig/folder/folder.jpg

ff $(tone 44100 1) -i img/cover600.jpg -map 0:a -map 1:v -c:a flac -c:v copy -disposition:v attached_pic \
    -metadata title='First Light' -metadata artist='Alpha / Beta' -metadata album='Fixture Album' \
    -metadata album_artist='Alpha' -metadata genre='Ambient' -metadata track='3/10' -metadata disc='2/2' \
    -metadata date='2019-05-01' -metadata REPLAYGAIN_TRACK_GAIN='-6.54 dB' -metadata REPLAYGAIN_TRACK_PEAK='0.988547' \
    -metadata REPLAYGAIN_ALBUM_GAIN='-7.10 dB' -metadata REPLAYGAIN_ALBUM_PEAK='1.000000' lib/flac/01.flac
ff $(tone 96000 2) -c:a flac -sample_fmt s32 -bits_per_raw_sample 24 \
    -metadata title='夢に見せる' -metadata artist='ヨミビト' -metadata album='テスト盤' -metadata genre='J-Pop' \
    -metadata track='1' -metadata date='2020' lib/flac/cjk.flac
ff $(tone 44100 1) -i img/cover600.jpg -map 0:a -map 1:v -c:a libmp3lame -b:a 128k -c:v copy -id3v2_version 3 \
    -disposition:v attached_pic -metadata title='Version Three' -metadata artist='Gamma' -metadata album='Tags' \
    -metadata genre='Rock' -metadata track='7' -metadata date='2001' -metadata REPLAYGAIN_ALBUM_GAIN='-1.00 dB' \
    lib/mp3/v23.mp3
ff $(tone 48000 1) -c:a libmp3lame -b:a 192k -id3v2_version 4 -metadata title='안녕 세계' -metadata artist='가수' \
    -metadata album='앨범' -metadata album_artist='가수' -metadata track='2/9' -metadata date='2022' \
    -metadata replaygain_track_gain='+2.10 dB' -metadata replaygain_track_peak='0.5' lib/mp3/v24.mp3
ff $(tone 44100 1) -c:a libmp3lame -b:a 128k -id3v2_version 0 -map_metadata -1 lib/mp3/v1.mp3
python3 -c 'import sys
f = lambda s, n: s.encode().ljust(n, b"\0")
sys.stdout.buffer.write(b"TAG" + f("Old Style", 30) + f("Delta", 30) + f("Legacy", 30) + b"1999" + f("", 28) + bytes([0, 5, 8]))' \
    >> lib/mp3/v1.mp3
ff $(tone 44100 1) -i img/cover600.jpg -map 0:a -map 1:v -c:a aac -b:a 128k -c:v copy -disposition:v attached_pic \
    -metadata title='Container' -metadata artist='Epsilon' -metadata album='Atoms' -metadata album_artist='Epsilon' \
    -metadata genre='Electronic' -metadata track='4/12' -metadata disc='1/1' -metadata date='2015' lib/m4a/aac.m4a
ff $(tone 48000 1) -c:a pcm_s16le -metadata title='Riff' -metadata artist='Zeta' -metadata album='Chunks' \
    -metadata genre='Folk' -metadata date='2010' -metadata track='6' lib/wav/info.wav
ff $(tone 44100 1) -c:a flac -metadata title='Folder Art' -metadata artist='Eta' -metadata album='Dir' \
    lib/folder/a.flac
cp img/cover600.jpg lib/folder/cover.jpg
cp img/wide.jpg lib/folder/folder.jpg
mkdir -p lib/long
ff $(tone 44100 1) -c:a flac -metadata title='0 Long Title That Runs Past The Right Edge Of Its Row' \
    -metadata artist='An Artist Name Long Enough To Clip At The Right Edge' \
    -metadata album='0 Long Album Title Clipped At The Tile Width' lib/long/long.flac
cp img/cover600.jpg lib/long/cover.jpg
ff $(tone 44100 1) -c:a flac -metadata title='Duet' -metadata artist='Gemma, Hal' -metadata album='Pair' lib/flac/duo.flac
ff $(tone 44100 1) -c:a flac lib/broken/untagged.flac
for n in one:cover600 two:cover200; do
    ff $(tone 44100 1) -i img/${n#*:}.jpg -map 0:a -map 1:v -c:a aac -b:a 128k -c:v copy -disposition:v attached_pic \
        -metadata title="${n%:*}" -metadata artist='Iota' -metadata album='Uploads' same/${n%:*}.m4a
done
for n in 1:good:cover600 2:cut:truncated; do
    f=${n#*:}
    ff $(tone 44100 1) -i img/${f#*:}.jpg -map 0:a -map 1:v -c:a aac -b:a 128k -c:v copy -disposition:v attached_pic \
        -metadata title="${f%:*}" -metadata artist='Kappa' -metadata album='Faults' artfail/${n%%:*}.m4a
done
for n in a b; do
    ff $(tone 44100 1) -i img/cover200.jpg -map 0:a -map 1:v -c:a aac -b:a 128k -c:v copy -disposition:v attached_pic \
        -metadata title="$n" -metadata artist='Lambda' -metadata album='Shared' shared/$n.m4a
done
printf 'fLaC\377\377\377\377garbage' > lib/broken/bad.flac
: > lib/broken/empty.mp3

mkdir -p ogg
python3 - img/cover600.jpg img/prog1mp.jpg <<'PY'
import base64, struct, sys
def esc(v):
    for c in "\\=;#":
        v = v.replace(c, "\\" + c)
    return v
def meta(name, tags, image):
    data = open(image, "rb").read()
    mime = b"image/jpeg"
    block = struct.pack(">II", 3, len(mime)) + mime + struct.pack(">IIIIII", 0, 600, 600, 24, 0, len(data)) + data
    tags = tags + [("METADATA_BLOCK_PICTURE", base64.b64encode(block).decode())]
    open(name, "w").write(";FFMETADATA1\n" + "".join(k + "=" + esc(v) + "\n" for k, v in tags))
meta("ogg/vorbis.meta", [("title", "Ogg Song"), ("artist", "Omega; Psi"), ("album", "Vorbis Box"),
     ("album_artist", "Omega"), ("genre", "Trip-Hop"), ("track", "8/12"), ("disc", "1/2"), ("date", "2021-03-04"),
     ("REPLAYGAIN_ALBUM_GAIN", "-3.21 dB")],
     sys.argv[1])
meta("ogg/opus.meta", [("title", "夜の歌"), ("artist", "Chi"), ("album", "Opus Box"), ("track", "2"),
     ("date", "2023"), ("R128_TRACK_GAIN", "-2560")], sys.argv[2])
PY
ff $(tone 44100 1) -f ffmetadata -i ogg/vorbis.meta -map 0:a -map_metadata 1 -c:a libvorbis ogg/tagged.ogg
ff $(tone 48000 2) -f ffmetadata -i ogg/opus.meta -map 0:a -map_metadata 1 -c:a libopus -b:a 64k ogg/tagged.opus
ff $(tone 22050 1) -map_metadata -1 -c:a libvorbis ogg/plain.oga
rm ogg/vorbis.meta ogg/opus.meta

ff $(tone 44100 1) -c:a alac -metadata title='Lossless' -metadata album='Apple Box' rg/alac.m4a
python3 - rg/alac.m4a <<'PY'
import struct, sys
b = bytearray(open(sys.argv[1], "rb").read())
def atom(t, body):
    return struct.pack(">I", 8 + len(body)) + t + body
def kids(lo, hi):
    p = lo
    while p + 8 <= hi:
        n, t = struct.unpack(">I4s", b[p:p + 8])
        yield p, n, t
        p += n
def find(lo, hi, t):
    return next((p, n) for p, n, x in kids(lo, hi) if x == t)
def item(k, v):
    return atom(b"----", atom(b"mean", b"\0" * 4 + b"com.apple.iTunes") + atom(b"name", b"\0" * 4 + k.encode()) +
                atom(b"data", b"\0\0\0\1\0\0\0\0" + v.encode()))
add = item("replaygain_track_gain", "-8.25 dB") + item("replaygain_track_peak", "0.891251") + \
      item("replaygain_album_gain", "-7.5 dB")
moov = find(0, len(b), b"moov")
assert moov[0] > find(0, len(b), b"mdat")[0]
udta = find(moov[0] + 8, sum(moov), b"udta")
meta = find(udta[0] + 8, sum(udta), b"meta")
ilst = find(meta[0] + 12, sum(meta), b"ilst")
b[sum(ilst):sum(ilst)] = add
for p, n in (moov, udta, meta, ilst):
    b[p:p + 4] = struct.pack(">I", n + len(add))
open(sys.argv[1], "wb").write(b)
PY

mkdir -p cue
ff $(tone 44100 6) -c:a flac -metadata title='Image' -metadata artist='Image Artist' -metadata album_artist='Image Album Artist' \
    -metadata album='Image Tags' \
    -metadata genre='Rock' -metadata date='1999' -metadata REPLAYGAIN_ALBUM_GAIN='-4.00 dB' cue/long.flac

mkdir -p hires
ff $(tone 44100 1) -c:a alac -metadata title='Apple Core' -metadata artist='Lambda' -metadata album='Cafe' \
    -metadata track=7 -f caf hires/alac.caf
mkdir -p rate
ff $(tone 96000 1) -c:a alac -sample_fmt s32p rate/alac24_96.m4a
ff $(tone 192000 1) -c:a alac -sample_fmt s32p rate/alac24_192.m4a
ff $(tone 88200 1) -c:a alac -sample_fmt s16p rate/alac16_88.m4a
ff $(tone 96000 1) -c:a aac rate/aac96.m4a
python3 - <<'PY'
import struct
def entry(name):
    b = bytearray(open("rate/" + name + ".m4a", "rb").read())
    return b, b.find(b"stsd") + 20
for src, dst in (("alac24_96", "qt2alac"), ("aac96", "qt2aac")):
    b, e = entry(src)
    struct.pack_into(">HHI", b, e + 8, 2, 0, 0)
    struct.pack_into(">HHHHI", b, e + 16, 3, 16, 0xFFFE, 0, 1 << 16)
    b[e + 28:e + 28] = struct.pack(">IdIIIIII", 72, 96000.0, 1, 0x7F000000, 0, 0, 0, 4096)
    for at in [b.find(t) - 4 for t in (b"moov", b"trak", b"mdia", b"minf", b"stbl", b"stsd")] + [e - 8]:
        struct.pack_into(">I", b, at, struct.unpack_from(">I", b, at)[0] + 36)
    open("rate/" + dst + ".m4a", "wb").write(b)
b, e = entry("alac16_88")
at = b.find(b"alac", e)
b[at:at + 4] = b"free"
open("rate/nocookie.m4a", "wb").write(b)
PY
python3 - img/cover600.jpg <<'PY'
import struct, sys
jpeg = open(sys.argv[1], "rb").read()
def ss(n):
    return bytes([(n >> 21) & 0x7f, (n >> 14) & 0x7f, (n >> 7) & 0x7f, n & 0x7f])
def frame(i, body):
    return i.encode() + ss(len(body)) + b"\0\0" + body
def text(i, v):
    return frame(i, b"\3" + v.encode())
def id3(frames):
    body = b"".join(frames)
    return b"ID3\4\0\0" + ss(len(body)) + body
apic = frame("APIC", b"\0image/jpeg\0\3\0" + jpeg)
def item(k, v, flags=0):
    return struct.pack("<II", len(v), flags) + k.encode() + b"\0" + v
items = [item("Title", "Monkey Song".encode()), item("Artist", "Ape One\0Ape Two".encode()),
         item("Album", "Lossless Box".encode()), item("Album Artist", "Ape One".encode()), item("Year", b"2011"),
         item("Track", b"5/9"), item("Disc", b"1"), item("Genre", b"Jazz"),
         item("REPLAYGAIN_TRACK_GAIN", b"-4.00 dB"), item("Replaygain_Track_Peak", b"0.5"),
         item("Cover Art (Front)", b"cover.jpg\0" + jpeg, 2)]
body = b"".join(items)
def tag(flags):
    return b"APETAGEX" + struct.pack("<IIII", 2000, len(body) + 32, len(items), flags) + b"\0" * 8
desc = b"MAC " + struct.pack("<hhIIIIIII", 3990, 0, 52, 24, 4, 0, 4096, 0, 0) + b"\0" * 16
hdr = struct.pack("<HHIIIHHI", 2000, 0, 73728 * 4, 44100, 1, 16, 2, 44100)
seek = struct.pack("<I", len(desc) + len(hdr) + 4)
open("hires/tagged.ape", "wb").write(desc + hdr + seek + b"\0" * 4096 + tag(0xa0000000) + body + tag(0x80000000))
txxx = frame("TXXX", b"\1" + "REPLAYGAIN_TRACK_GAIN".encode("utf-16") + b"\0\0" + "-1.50 dB".encode("utf-16"))
meta = id3([text("TIT2", "一秒のDSD"), text("TPE1", "Sigma"), text("TALB", "Bitstream"), text("TRCK", "2"),
            text("TDRC", "2018"), txxx, apic])
data = b"\x69" * 8192
fmt = b"fmt " + struct.pack("<QIIIIIIQII", 52, 1, 0, 2, 2, 2822400, 1, 2822400 * 2, 4096, 0)
total = 28 + len(fmt) + 12 + len(data) + len(meta)
dsd = b"DSD " + struct.pack("<QQQ", 28, total, total - len(meta))
open("hires/tagged.dsf", "wb").write(dsd + fmt + b"data" + struct.pack("<Q", 12 + len(data)) + data + meta)
def ck(i, body):
    return i.encode() + struct.pack(">I", len(body)) + body + (b"\0" if len(body) & 1 else b"")
def comm(ch, frames, bits, rate):
    e = rate.bit_length() - 1
    return ck("COMM", struct.pack(">HIHHQ", ch, frames, bits, 16383 + e, rate << (63 - e)))
meta = id3([text("TIT2", "Big Endian"), text("TPE1", "Iota"), text("TALB", "Chunks"), txxx, apic])
form = b"AIFF" + comm(2, 96000, 24, 96000) + ck("SSND", b"\0" * 8 + b"\0" * 96000 * 6) + ck("ID3 ", meta)
open("hires/tagged.aiff", "wb").write(b"FORM" + struct.pack(">I", len(form)) + form)
info = [("title", "Core Audio"), ("artist", "Kappa"), ("album", "Packets"), ("track number", "3"), ("year", "2021"),
        ("replaygain_track_gain", "-1.50 dB")]
info = struct.pack(">I", len(info)) + b"".join(k.encode() + b"\0" + v.encode() + b"\0" for k, v in info)
def cc(i, body):
    return i.encode() + struct.pack(">q", len(body)) + body
desc = struct.pack(">dIIIIII", 48000.0, 0x6c70636d, 2, 6, 1, 2, 24)
open("hires/tagged.caf", "wb").write(b"caff\0\1\0\0" + cc("desc", desc) + cc("info", info) +
                                     cc("data", b"\0" * 4 + b"\0" * 48000 * 6))
def chunk(i, body):
    return i.encode() + struct.pack(">Q", len(body)) + body + (b"\0" if len(body) & 1 else b"")
prop = chunk("PROP", b"SND " + chunk("FS  ", struct.pack(">I", 5644800)) + chunk("CHNL", struct.pack(">H", 2) + b"SLFTSRGT")
             + chunk("CMPR", b"DSD \x0enot compressed\0"))
diin = chunk("DIIN", chunk("DITI", struct.pack(">I", 9) + b"DIIN Name") + chunk("DIAR", struct.pack(">I", 3) + b"Tau"))
frm = b"DSD " + chunk("FVER", struct.pack(">I", 0x01050000)) + prop + chunk("DSD ", b"\x69" * (5644800 // 8 * 2 * 2)) \
      + diin + chunk("ID3 ", id3([text("TALB", "Interchange")]))
open("hires/tagged.dff", "wb").write(b"FRM8" + struct.pack(">Q", len(frm)) + frm)
PY

mkdir -p mbid
m1=1a4c1e70-5d2b-4f83-b6e1-3c7d0a95f2e8 m2=b2e8b7f1-c4a9-4d60-8f2a-91b5e3c7d046
m3=6f13d2a8-9c7e-4b51-a2d4-e8f05b6c3a19 m4=e5d09e64-1a3f-4c82-9e7b-5f2c8a0d4e31
ff $(tone 44100 1) -c:a flac -metadata title='Pair Song' -metadata artist='Alpha, Beta' -metadata album='Ids' \
    -metadata album_artist='Alpha' mbid/pair.flac
metaflac --set-tag=MUSICBRAINZ_ARTISTID=$m1 --set-tag=MUSICBRAINZ_ARTISTID=$m2 mbid/pair.flac
ff $(tone 44100 1) -c:a libmp3lame -b:a 128k -id3v2_version 3 -metadata title='One Id' -metadata artist='Gamma' \
    -metadata album='Ids' -metadata "MusicBrainz Artist Id=$m3" mbid/one.mp3
ff $(tone 44100 1) -c:a libmp3lame -b:a 128k -id3v2_version 4 -metadata title='Two Ids' -metadata artist='Gamma / Delta' \
    -metadata album='Ids' -metadata "MusicBrainz Artist Id=$m3/$m4" mbid/two.mp3
ff $(tone 44100 1) -c:a aac -b:a 128k -metadata title='Atom Ids' -metadata artist='Alpha, Beta' -metadata album='Ids' \
    -metadata album_artist='Alpha' mbid/atoms.m4a
python3 - mbid/atoms.m4a $m1 $m2 <<'PY'
import struct, sys
path, ids = sys.argv[1], sys.argv[2:]
b = bytearray(open(path, "rb").read())
def box(name, payload):
    return struct.pack(">I", 8 + len(payload)) + name + payload
data = b"".join(box(b"data", struct.pack(">II", 1, 0) + i.encode()) for i in ids)
free = box(b"----", box(b"mean", b"\0\0\0\0com.apple.iTunes") + box(b"name", b"\0\0\0\0MusicBrainz Artist Id") + data)
def find(start, end, name):
    i = start
    while i + 8 <= end:
        n = struct.unpack(">I", b[i:i + 4])[0]
        if b[i + 4:i + 8] == name:
            return i, n
        i += n
    sys.exit(path + ": no " + name.decode())
chain, start, end = [], 0, len(b)
for name, skip in ((b"moov", 0), (b"udta", 0), (b"meta", 4), (b"ilst", 0)):
    i, n = find(start, end, name)
    chain.append(i)
    start, end = i + 8 + skip, i + n
if find(0, len(b), b"mdat")[0] > chain[0]:
    sys.exit(path + ": moov before mdat")
b[end:end] = free
for i in chain:
    struct.pack_into(">I", b, i, struct.unpack(">I", b[i:i + 4])[0] + len(free))
open(path, "wb").write(b)
PY

mkdir -p lyrics
ff $(tone 44100 1) -c:a libmp3lame -b:a 128k -id3v2_version 0 -write_xing 0 -map_metadata -1 lyrics/base.mp3
python3 - <<'PY'
import struct
audio = open("lyrics/base.mp3", "rb").read()
def ss(n):
    return bytes([(n >> 21) & 0x7f, (n >> 14) & 0x7f, (n >> 7) & 0x7f, n & 0x7f])
def unsync(b):
    out = bytearray()
    for i, c in enumerate(b):
        out.append(c)
        if c == 0xFF and (i + 1 == len(b) or b[i + 1] == 0 or b[i + 1] >= 0xE0):
            out.append(0)
    return bytes(out)
def f23(i, body, flags=0):
    return i.encode() + struct.pack(">IH", len(body), flags) + body
def f24(i, body, flags=0):
    return i.encode() + ss(len(body)) + struct.pack(">H", flags) + body
def f22(i, body):
    return i.encode() + struct.pack(">I", len(body))[1:] + body
def tag(ver, frames, flags=0):
    body = b"".join(frames)
    return b"ID3" + bytes([ver, 0, flags]) + ss(len(body)) + body
def u16(s):
    return s.encode("utf-16") + b"\0\0"
def uslt(enc, desc, text):
    if enc == 1:
        return b"\1eng" + u16(desc) + text.encode("utf-16")
    return bytes([enc]) + b"eng" + desc.encode("latin-1" if enc == 0 else "utf-8") + b"\0" + \
        text.encode("latin-1" if enc == 0 else "utf-8")
def tit2(t):
    return b"\1" + t.encode("utf-16")
def put(name, data):
    open("lyrics/" + name, "wb").write(data)
put("latin1.mp3", tag(3, [f23("TIT2", b"\0Latin"), f23("USLT", uslt(0, "desc", "Café au lait\nSecond line"))]) + audio)
put("utf8.mp3", tag(4, [f24("USLT", uslt(3, "", "[00:01.00]夜明け\n[00:02.50]空\n"))]) + audio)
put("utf16.mp3", tag(3, [f23("USLT", uslt(1, "d", "春の歌\r\nline two"))]) + audio)
put("two.mp3", tag(3, [f23("USLT", uslt(3, "", "plain first")), f23("USLT", uslt(3, "", "[00:03.00]stamped"))]) + audio)
put("twoplain.mp3", tag(3, [f23("USLT", uslt(3, "", "first words")), f23("USLT", uslt(3, "", "second words"))]) + audio)
put("v22.mp3", tag(2, [f22("TT2", b"\0Two Two"), f22("ULT", b"\0eng\0v22 words")]) + audio)
ext = struct.pack(">IHI", 6, 0, 0)
body23 = ext + f23("TIT2", tit2("Unsync Title")) + f23("USLT", uslt(1, "", "ÿes\nüber"))
put("unsync23.mp3", b"ID3\3\0\xc0" + ss(len(unsync(body23))) + unsync(body23) + audio)
pic = f23("APIC", b"\0image/jpeg\0\3\0" + b"\xff\xd8\xff" + bytes(range(256)) * 64 + b"\xff")
body = f23("TIT2", tit2("Unsync Picture")) + pic + f23("USLT", uslt(1, "", "after ÿ the picture"))
put("unsyncpic23.mp3", b"ID3\3\0\x80" + ss(len(unsync(body))) + unsync(body) + audio)
body22 = f22("TT2", tit2("Old Unsync")) + f22("ULT", uslt(1, "", "v22 ÿ"))
put("unsync22.mp3", b"ID3\2\0\x80" + ss(len(unsync(body22))) + unsync(body22) + audio)
dli = uslt(1, "", "DLI ÿ words")
put("dli24.mp3", tag(4, [f24("TIT2", b"\3DLI"), f24("USLT", ss(len(dli)) + unsync(dli), 0x03)]) + audio)
put("big.mp3", tag(3, [f23("USLT", uslt(3, "", "a" * 70000))]) + audio)
def item(k, v, flags=0):
    return struct.pack("<II", len(v), flags) + k.encode() + b"\0" + v
def apev2(items):
    body = b"".join(items)
    head = lambda flags: b"APETAGEX" + struct.pack("<IIII", 2000, len(body) + 32, len(items), flags) + b"\0" * 8
    return head(0xa0000000) + body + head(0x80000000)
ape = apev2([item("Title", b"Ape Words"), item("Lyrics", b"[00:04.00]ape line")])
v1 = b"TAG" + b"V1 Title".ljust(30, b"\0") + b"\0" * 94 + b"\xff"
put("ape.mp3", audio + ape)
put("apev1.mp3", audio + ape + v1)
desc = b"MAC " + struct.pack("<hhIIIIIII", 3990, 0, 52, 24, 4, 0, 4096, 0, 0) + b"\0" * 16
hdr = struct.pack("<HHIIIHHI", 2000, 0, 73728 * 4, 44100, 1, 16, 2, 44100)
seek = struct.pack("<I", len(desc) + len(hdr) + 4)
put("tagged.ape", desc + hdr + seek + b"\0" * 4096 + ape)
meta = tag(3, [f23("TIT2", b"\0Riff Words"), f23("USLT", uslt(3, "", "[00:07.00]wav line"))])
fmt = b"fmt " + struct.pack("<IHHIIHH", 16, 1, 2, 44100, 44100 * 4, 4, 16)
pcm = b"\0" * 4410 * 4
riff = b"WAVE" + fmt + b"data" + struct.pack("<I", len(pcm)) + pcm + b"id3 " + struct.pack("<I", len(meta)) + meta + \
    (b"\0" if len(meta) & 1 else b"")
put("tagged.wav", b"RIFF" + struct.pack("<I", len(riff)) + riff)
def ck(i, body):
    return i.encode() + struct.pack(">I", len(body)) + body + (b"\0" if len(body) & 1 else b"")
meta = tag(3, [f23("USLT", uslt(3, "", "[00:10.00]aiff line"))])
comm = ck("COMM", struct.pack(">HIHHQ", 2, 4410, 16, 16383 + 15, 44100 << 48))
form = b"AIFF" + comm + ck("NAME", b"Aiff Words") + ck("AUTH", b"Chunk Artist") + \
    ck("SSND", b"\0" * 8 + b"\0" * 4410 * 4) + ck("ID3 ", meta)
put("tagged.aiff", b"FORM" + struct.pack(">I", len(form)) + form)
meta = tag(3, [f23("TIT2", b"\0DSF Words"), f23("USLT", uslt(3, "", "[00:08.00]dsf line"))])
data = b"\x69" * 8192
fmt = b"fmt " + struct.pack("<QIIIIIIQII", 52, 1, 0, 2, 2, 2822400, 1, 2822400 * 2, 4096, 0)
total = 28 + len(fmt) + 12 + len(data) + len(meta)
dsd = b"DSD " + struct.pack("<QQQ", 28, total, total - len(meta))
put("tagged.dsf", dsd + fmt + b"data" + struct.pack("<Q", 12 + len(data)) + data + meta)
def chunk(i, body):
    return i.encode() + struct.pack(">Q", len(body)) + body + (b"\0" if len(body) & 1 else b"")
prop = chunk("PROP", b"SND " + chunk("FS  ", struct.pack(">I", 2822400)) + chunk("CHNL", struct.pack(">H", 2) + b"SLFTSRGT")
             + chunk("CMPR", b"DSD \x0enot compressed\0"))
meta = tag(3, [f23("USLT", uslt(3, "", "[00:09.00]dff line"))])
frm = b"DSD " + chunk("FVER", struct.pack(">I", 0x01050000)) + prop + chunk("DSD ", b"\x69" * 8192) + chunk("ID3 ", meta)
put("tagged.dff", b"FRM8" + struct.pack(">Q", len(frm)) + frm)
put("group23.mp3", tag(3, [f23("USLT", b"\x07" + uslt(3, "", "grouped three"), 0x0020)]) + audio)
g24 = uslt(3, "", "grouped four")
put("group24.mp3", tag(4, [f24("USLT", b"\x07" + ss(len(g24)) + g24, 0x0041)]) + audio)
rgx = b"\1" + u16("REPLAYGAIN_TRACK_GAIN") + "-6.50 dB".encode("utf-16")
all23 = f23("TIT2", tit2("All ÿ Fields")) + f23("TPE1", tit2("Unsync Artist")) + f23("TALB", tit2("Unsync Album")) + \
    f23("TRCK", b"\0" + b"7") + f23("TXXX", rgx)
put("unsyncall23.mp3", b"ID3\3\0\x80" + ss(len(unsync(all23))) + unsync(all23) + audio)
put("titlegroup23.mp3", tag(3, [f23("TIT2", b"\x07" + tit2("Grouped Title"), 0x0020)]) + audio)
put("unsync24.mp3", tag(4, [f24("TIT2", unsync(tit2("Frame ÿ Four")), 0x0002)]) + audio)
put("tagunsync24.mp3", tag(4, [f24("TIT2", unsync(tit2("Tag ÿ Four")))], 0x80) + audio)
import os
os.makedirs("lyrics/bad", exist_ok=True)
whole = f23("USLT", uslt(3, "", "[00:01.00]past the tag"))
put("bad/frame_past.mp3", b"ID3\3\0\0" + ss(20) + whole + audio)
cut = unsync(f23("TIT2", tit2("Cut")) + f23("USLT", uslt(1, "", "cut words " * 20)))
put("bad/unsync_cut.mp3", b"ID3\3\0\x80" + ss(4096) + cut[:len(cut) // 2])
info = struct.pack(">HH", 4096, 4096) + b"\0" * 6 + struct.pack(">Q", (44100 << 44) | (1 << 41) | (15 << 36) | 44100) + \
    b"\0" * 16
entry = b"LYRICS=[00:01.00]past the block"
vc = struct.pack("<II", 0, 0xFFFFFFFF)
put("bad/count.flac", b"fLaC" + bytes([0]) + struct.pack(">I", len(info))[1:] + info + bytes([0x84]) +
    struct.pack(">I", len(vc))[1:] + vc + struct.pack("<I", len(entry)) + entry)
lyr = item("Lyrics", b"[00:01.00]big footer")
foot = b"APETAGEX" + struct.pack("<IIII", 2000, 0x7FFFFFFF, 1, 0x80000000) + b"\0" * 8
put("bad/ape_size.mp3", audio + lyr + foot)
def atom(t, body, size=None):
    return struct.pack(">I", 8 + len(body) if size is None else size) + t + body
data = atom(b"data", struct.pack(">II", 1, 0) + b"[00:01.00]broken atom")
ilst = atom(b"ilst", atom(b"\xa9lyr", data))
moov = atom(b"moov", atom(b"udta", atom(b"meta", b"\0" * 4 + ilst)))
put("bad/atom.m4a", atom(b"ftyp", b"M4A \0\0\0\0") + struct.pack(">I", len(moov) + 4096) + moov[4:])
PY
rm lyrics/base.mp3
ff $(tone 44100 1) -c:a flac -metadata title='Vorbis Words' -metadata LYRICS='plain words' \
    -metadata UNSYNCEDLYRICS='[00:05.00]vorbis line' lyrics/vorbis.flac
ff $(tone 44100 1) -c:a flac -metadata title='First Words' -metadata LYRICS='first plain' \
    -metadata UNSYNCEDLYRICS='second plain' lyrics/first.flac
ff $(tone 44100 1) -c:a flac -metadata title='Many Words' lyrics/many.flac
metaflac $(for i in $(seq 10); do echo --set-tag=LYRICS=plain$i; done) --set-tag='UNSYNCEDLYRICS=[00:01.00]late line' \
    lyrics/many.flac
ff $(tone 44100 1) -c:a flac -metadata title='Big Words' lyrics/big.flac
head -c 70000 /dev/zero | tr '\0' 'a' > lyrics/big.txt
metaflac --set-tag-from-file=LYRICS=lyrics/big.txt lyrics/big.flac
rm lyrics/big.txt
ff $(tone 48000 1) -c:a libopus -b:a 64k -metadata title='Opus Words' -metadata LYRICS='[00:06.00]opus line' \
    lyrics/tagged.opus
ff $(tone 44100 1) -c:a aac -b:a 128k -metadata title='Atom Words' -metadata lyrics='[00:06.50]atom line' \
    lyrics/tagged.m4a

mkdir -p split
ff $(tone 44100 1) -c:a flac -metadata title='Duet' -metadata artist='Gemma, Hal' -metadata album='Pair' split/duo.flac
metaflac --set-tag=MUSICBRAINZ_ARTISTID=$m1 --set-tag=MUSICBRAINZ_ARTISTID=$m2 split/duo.flac
ff $(tone 44100 1) -c:a flac -metadata title='Bridge' -metadata artist='Skarsten, Lyndon' -metadata album='Whole' \
    -metadata album_artist='Skarsten, Lyndon' split/whole.flac
ff $(tone 44100 1) -c:a flac -metadata title='Both' -metadata album='Pair' -metadata album_artist='Alpha, Beta' split/multi.flac
metaflac --set-tag=ARTIST=Alpha --set-tag=ARTIST=Beta --set-tag=MUSICBRAINZ_ARTISTID=$m1 --set-tag=MUSICBRAINZ_ARTISTID=$m2 \
    split/multi.flac
ff $(tone 44100 1) -c:a flac -metadata title='Mixed' -metadata album='Whole' -metadata album_artist='Skarsten, Lyndon' \
    split/mixed.flac
metaflac --set-tag='ARTIST=Skarsten, Lyndon' --set-tag=ARTIST=Paul split/mixed.flac
mkdir -p splitcue/top splitcue/bare
cp split/duo.flac splitcue/top/img.flac
cp split/duo.flac splitcue/bare/img.flac
printf 'PERFORMER "A, B"\nTITLE "Sheet"\nFILE "img.flac" WAVE\n  TRACK 01 AUDIO\n    TITLE "Same"\n    PERFORMER "A, B"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE "Other"\n    PERFORMER "C, D"\n    INDEX 01 00:00:37\n' \
    > splitcue/top/img.cue
printf 'TITLE "Bare"\nFILE "img.flac" WAVE\n  TRACK 01 AUDIO\n    TITLE "Left"\n    PERFORMER "C, D"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE "Right"\n    INDEX 01 00:00:37\n' \
    > splitcue/bare/img.cue

mkdir -p comp
ff $(tone 44100 1) -c:a flac -metadata title='Comp Flac' -metadata compilation=1 comp/one.flac
ff $(tone 44100 1) -c:a flac -metadata title='Comp Zero' -metadata compilation=0 comp/zero.flac
ff $(tone 44100 1) -c:a flac -metadata title='Comp Word' comp/yes.flac
metaflac --set-tag=COMPILATION=yes comp/yes.flac
ff $(tone 44100 1) -c:a flac -metadata title='Comp None' comp/none.flac
ff $(tone 44100 1) -c:a libvorbis -metadata title='Comp Ogg' -metadata compilation=1 comp/one.ogg
ff $(tone 48000 1) -c:a libopus -b:a 64k -metadata title='Comp Opus' -metadata compilation=1 comp/one.opus
ff $(tone 44100 1) -c:a aac -b:a 128k -metadata title='Comp Atom' -metadata compilation=1 comp/one.m4a
metaflac --show-tag=COMPILATION comp/one.flac | grep -qix compilation=1 ||
    { echo "fixtures.sh: no COMPILATION in comp/one.flac" >&2; exit 1; }
for f in comp/one.ogg comp/one.opus; do
    [[ $(ffprobe -v error -show_entries stream_tags=compilation -of csv=p=0 "$f") == 1 ]] ||
        { echo "fixtures.sh: no COMPILATION in $f" >&2; exit 1; }
done
grep -qa cpil comp/one.m4a || { echo "fixtures.sh: no cpil in comp/one.m4a" >&2; exit 1; }
ff $(tone 44100 1) -c:a libmp3lame -b:a 128k -id3v2_version 0 -write_xing 0 -map_metadata -1 comp/base.mp3
python3 - <<'PY'
import struct
audio = open("comp/base.mp3", "rb").read()
def ss(n):
    return bytes([(n >> 21) & 0x7f, (n >> 14) & 0x7f, (n >> 7) & 0x7f, n & 0x7f])
def f22(i, body):
    return i.encode() + struct.pack(">I", len(body))[1:] + body
def f23(i, body):
    return i.encode() + struct.pack(">IH", len(body), 0) + body
def f24(i, body):
    return i.encode() + ss(len(body)) + b"\0\0" + body
def tag(ver, body):
    return b"ID3" + bytes([ver, 0, 0]) + ss(len(body)) + body
open("comp/v22.mp3", "wb").write(tag(2, f22("TT2", b"\0Comp Two Two") + f22("TCP", b"\0" + b"1")) + audio)
open("comp/v23.mp3", "wb").write(tag(3, f23("TIT2", b"\0Comp Three") + f23("TCMP", b"\0" + b"1")) + audio)
open("comp/v24.mp3", "wb").write(tag(4, f24("TIT2", b"\3Comp Four") + f24("TCMP", b"\3" + b"1")) + audio)
def item(k, v):
    return struct.pack("<II", len(v), 0) + k.encode() + b"\0" + v
items = [item("Title", b"Comp Ape"), item("Compilation", b"1")]
tags = b"".join(items)
head = lambda flags: b"APETAGEX" + struct.pack("<IIII", 2000, len(tags) + 32, len(items), flags) + b"\0" * 8
desc = b"MAC " + struct.pack("<hhIIIIIII", 3990, 0, 52, 24, 4, 0, 4096, 0, 0) + b"\0" * 16
hdr = struct.pack("<HHIIIHHI", 2000, 0, 73728 * 4, 44100, 1, 16, 2, 44100)
seek = struct.pack("<I", len(desc) + len(hdr) + 4)
open("comp/tagged.ape", "wb").write(desc + hdr + seek + b"\0" * 4096 + head(0xa0000000) + tags + head(0x80000000))
PY
rm comp/base.mp3

ff $(tone 44100 1) -c:a flac -map_metadata -1 grp.flac
gd=group
g() {
    local f=$gd/$1 a=() t
    shift
    mkdir -p "$(dirname "$f")"
    cp grp.flac "$f"
    for t; do a+=(--set-tag="$t"); done
    ((${#a[@]} == 0)) || metaflac --no-utf8-convert "${a[@]}" "$f"
}
for i in $(seq -w 1 12); do
    g "mixed/$i.flac" "TITLE=Mixed $i" "ARTIST=Artist $i" 'ALBUM=Mixed Bag' "TRACKNUMBER=$i"
    g "flagall/$i.flac" "TITLE=Flag All $i" "ARTIST=Artist $i" 'ALBUM=Flag All' "TRACKNUMBER=$i" COMPILATION=1
    g "flagone/$i.flac" "TITLE=Flag One $i" "ARTIST=Artist $i" 'ALBUM=Flag One' "TRACKNUMBER=$i"
done
metaflac --set-tag=COMPILATION=1 group/flagone/01.flac
g flagmaj/1.flac 'TITLE=Flag Major 1' ARTIST=Bravo 'ALBUM=Flag Major' TRACKNUMBER=1
g flagmaj/2.flac 'TITLE=Flag Major 2' ARTIST=Bravo 'ALBUM=Flag Major' TRACKNUMBER=2
g flagmaj/3.flac 'TITLE=Flag Major 3' ARTIST=Charlie 'ALBUM=Flag Major' TRACKNUMBER=3 COMPILATION=1
mkdir -p group/cjk group/cyr
ff -i grp.flac -c copy -metadata title='漢字、かな。' -metadata artist='ヨミビト' -metadata album='漢字、かな。' \
    -metadata track='1' group/cjk/1.flac
ff -i grp.flac -c copy -metadata title='夢に見せる' -metadata artist='ヨミビト' -metadata album='漢字、かな。' \
    -metadata track='2' group/cjk/2.flac
ff -i grp.flac -c copy -metadata title='旅の歌' -metadata artist='ヨミビト' -metadata album='漢字、かな。' \
    -metadata track='3' group/cjk/3.flac
ff -i grp.flac -c copy -metadata title='Звёзды ♥ ★' -metadata artist='Сова' -metadata album='Звёзды ♥ ★' \
    -metadata track='1' group/cyr/1.flac
ff -i grp.flac -c copy -metadata title='Ночь ♥' -metadata artist='Сова' -metadata album='Звёзды ♥ ★' \
    -metadata track='2' group/cyr/2.flac
i=0
for t in 'Evening Trains Along The Northern Coast Line' 'Rain' 'Slow Water Under The Old Stone Bridge' \
    'Letters From A House With No Address' 'Lanterns' 'The Last Ferry Leaves At Quarter Past Nine' 'Harbour Bells' \
    'A Map Of Every Street We Walked That Winter'; do
    i=$((i + 1))
    g "zlong/$i.flac" "TITLE=$t" 'ARTIST=Zulu Harbour Light Orchestra And Friends' \
        'ALBUM=Zulu Evenings Recorded On The Long Way Home From The Sea' "TRACKNUMBER=$i"
    g "zshort/$i.flac" "TITLE=Part $i" ARTIST=Zed ALBUM=Zest "TRACKNUMBER=$i"
done
g zmixed/1.flac TITLE=Rain ARTIST=Zed ALBUM=Zinc TRACKNUMBER=1
g zmixed/2.flac 'TITLE=Slow Water Under The Old Stone Bridge' ARTIST=Zed ALBUM=Zinc TRACKNUMBER=2
g zmixed/3.flac TITLE=Lanterns ARTIST=Zed ALBUM=Zinc TRACKNUMBER=3
g zmixed/4.flac 'TITLE=Harbour Bells' ARTIST=Zed ALBUM=Zinc TRACKNUMBER=4
for i in 1 2; do
    g "zrtl/$i.flac" "TITLE=שיר $i" 'ARTIST=להקת החוף Harbour Club מתל אביב' 'ALBUM=הקלטות מהקיץ Live בתל אביב' \
        "TRACKNUMBER=$i"
    g "zthai/$i.flac" "TITLE=เพลง $i" 'ARTIST=ชายฝั่ง ภูมิใจ ร้องเพลงอีกครั้ง' \
        'ALBUM=น้ำค้างแข็งบนทุ่งหญ้า ร้องเพลงอีกครั้ง' "TRACKNUMBER=$i"
done
i=0
for t in 'שירים שהקלטנו בלילות החורף הארוכים ליד הים הצפוני הישן' \
    'הקלטות מהקיץ האחרון Recorded On The Long Way Home From The Sea' \
    'Evening Trains Along The Coast שירים שהקלטנו בלילות החורף הארוכים' \
    'أغنيات سجلناها في ليالي الشتاء الطويلة قرب البحر الشمالي القديم' 'הקלטות מהקיץ החם Harbour בתל אביב'; do
    i=$((i + 1))
    g "zrtllong/$i.flac" "TITLE=$t" 'ARTIST=להקת החוף הצפוני והתזמורת של בית הספר הישן' "ALBUM=$t" TRACKNUMBER=1
done
mkdir -p group/nfd group/greek group/cyrcaps group/greekmix group/lettermix group/lettercaps
ff -i grp.flac -c copy -metadata title='Lent' -metadata artist=$'Cafe\xcc\x81 Sola' -metadata album='Matin' \
    -metadata track='1' group/nfd/1.flac
ff -i grp.flac -c copy -metadata title='Vif' -metadata artist=$'Cafe\xcc\x81 Sola' -metadata album='Matin' \
    -metadata track='2' group/nfd/2.flac
ff -i grp.flac -c copy -metadata title='Ήλιος' -metadata artist='ΛΥΡΑ ΑΣΤΡΟ' -metadata album='ΘΑΛΑΣΣΑ' \
    -metadata track='1' group/greek/1.flac
ff -i grp.flac -c copy -metadata title='Κύμα' -metadata artist='ΛΥΡΑ ΑΣΤΡΟ' -metadata album='ΘΑΛΑΣΣΑ' \
    -metadata track='2' group/greek/2.flac
ff -i grp.flac -c copy -metadata title='Река' -metadata artist='ТАЙГА ЛЕС' -metadata album='ВЕТЕР' \
    -metadata track='1' group/cyrcaps/1.flac
ff -i grp.flac -c copy -metadata title='Снег' -metadata artist='ТАЙГА ЛЕС' -metadata album='ВЕТЕР' \
    -metadata track='2' group/cyrcaps/2.flac
ff -i grp.flac -c copy -metadata title='Πρωινός' -metadata artist='Αύρα Νότος' -metadata album='Ώρες Φωτός' \
    -metadata track='1' group/greekmix/1.flac
ff -i grp.flac -c copy -metadata title='Βράδυ' -metadata artist='Αύρα Νότος' -metadata album='Ώρες Φωτός' \
    -metadata track='2' group/greekmix/2.flac
i=0
for t in 'Моє світло ґаздині' 'Ђачка љуљашка' 'Қысқы әңгіме' 'Ήσυχος ύπνος'; do
    i=$((i + 1))
    ff -i grp.flac -c copy -metadata title="$t" -metadata artist='Њени Ћилими' -metadata album='Її Ґанок' \
        -metadata track="$i" "group/lettermix/$i.flac"
done
i=0
for t in 'निर्मल क्षितिज' 'दूर की धुन' 'वर्षा की बूँदें' 'द्वार पर दीया'; do
    i=$((i + 1))
    g "hindi/$i.flac" "TITLE=$t" 'ARTIST=पुल के दीये' 'ALBUM=दूर का क्षितिज' "TRACKNUMBER=$i"
done
i=0
for t in 'ຄູ່ດາວ' 'ຝັ່ງນ້ຳໃນຍາມແລງ' 'ລົມເຢັນພັດຜ່ານທົ່ງຫຍ້າ' 'ໂຄມໄຟ'; do
    i=$((i + 1))
    g "lao/$i.flac" "TITLE=$t" 'ARTIST=ໂຄມໄຟຂົວໄມ້' 'ALBUM=ຄູ່ດາວ ຝັ່ງນ້ຳ' "TRACKNUMBER=$i"
done
i=0
for t in 'МОЄ СВІТЛО ҐАЗДИНІ' 'ЂАЧКА ЉУЉАШКА' 'ҚЫСҚЫ ӘҢГІМЕ' 'ΉΣΥΧΟΣ ΎΠΝΟΣ'; do
    i=$((i + 1))
    ff -i grp.flac -c copy -metadata title="$t" -metadata artist='ΈΝΑ ΌΝΕΙΡΟ' -metadata album='ҚҰС ҮНІ' \
        -metadata track="$i" "group/lettercaps/$i.flac"
done
for i in 1 2 3; do
    g "vatag/$i.flac" "TITLE=Tagged Mix $i" "ARTIST=Delta $i" 'ALBUM=Tagged Mix' 'ALBUMARTIST=Various Artists' "TRACKNUMBER=$i"
    g "feat/$i.flac" "TITLE=Solo $i" ARTIST=Solo 'ALBUM=Solo Album' "TRACKNUMBER=$i"
    g "release/$i.flac" "TITLE=Release $i" ARTIST=$([[ $i == 3 ]] && echo Uniform || echo Tango) 'ALBUM=Release Type' \
        "TRACKNUMBER=$i" RELEASETYPE=compilation
    g "case/$i.flac" "TITLE=Case $i" ARTIST=$([[ $i == 2 ]] && echo ROMEO || echo Romeo) 'ALBUM=Case Vote' "TRACKNUMBER=$i"
done
g feat/4.flac 'TITLE=Solo 4' 'ARTIST=Solo feat. Guest' 'ALBUM=Solo Album' TRACKNUMBER=4
g duo/1.flac 'TITLE=Duo 1' 'ARTIST=Skarsten, Lyndon' 'ALBUM=Duo Album' TRACKNUMBER=1
g duo/2.flac 'TITLE=Duo 2' 'ARTIST=Skarsten, Lyndon' 'ALBUM=Duo Album' TRACKNUMBER=2
for i in 1 2 3 4; do
    g "splitep/$i.flac" "TITLE=Split $i" ARTIST=$( ((i < 3)) && echo Foxtrot || echo Golf) 'ALBUM=Split EP' "TRACKNUMBER=$i"
done
for i in $(seq 1 12); do
    a=Hotel
    ((i > 7)) && a="India $i"
    g "majority/$i.flac" "TITLE=Seven $i" "ARTIST=$a" 'ALBUM=Seven Of Twelve' "TRACKNUMBER=$i"
done
for i in $(seq 1 9); do
    g "hits/q$i.flac" "TITLE=Tomes Hit $i" ARTIST=Tomes 'ALBUM=Greatest Hits' "TRACKNUMBER=$i"
    g "hits3/q$i.flac" "TITLE=Tomes Three $i" ARTIST=Tomes 'ALBUM=Hits Three' "TRACKNUMBER=$i"
done
for i in $(seq 1 7); do
    g "hits/a$i.flac" "TITLE=ARDOX Hit $i" ARTIST=ARDOX 'ALBUM=Greatest Hits' "TRACKNUMBER=$i"
    g "hits3/a$i.flac" "TITLE=ARDOX Three $i" ARTIST=ARDOX 'ALBUM=Hits Three' "TRACKNUMBER=$i"
done
g hits3/b10.flac 'TITLE=Brass Gulls Three 10' 'ARTIST=Brass Gulls' 'ALBUM=Hits Three' TRACKNUMBER=10
g hits3/b11.flac 'TITLE=Brass Gulls Three 11' 'ARTIST=Brass Gulls' 'ALBUM=Hits Three' TRACKNUMBER=11
for a in Juliet Kilo; do
    g "live/$a 1.flac" "TITLE=$a Live 1" "ARTIST=$a" ALBUM=Live
    g "live/$a 2.flac" "TITLE=$a Live 2" "ARTIST=$a" ALBUM=Live
done
g discs/CD1/1.flac 'TITLE=Disc Mix 1 1' ARTIST=Lima 'ALBUM=Disc Mix' TRACKNUMBER=1 DISCNUMBER=1
g discs/CD1/2.flac 'TITLE=Disc Mix 1 2' ARTIST=Mike 'ALBUM=Disc Mix' TRACKNUMBER=2 DISCNUMBER=1
g discs/CD2/1.flac 'TITLE=Disc Mix 2 1' ARTIST=November 'ALBUM=Disc Mix' TRACKNUMBER=1 DISCNUMBER=2
g discs/CD2/2.flac 'TITLE=Disc Mix 2 2' ARTIST=Oscar 'ALBUM=Disc Mix' TRACKNUMBER=2 DISCNUMBER=2
g 'nodisc/CD1/1.flac' 'TITLE=Folder Disc 1 1' ARTIST=Lima 'ALBUM=Folder Discs' TRACKNUMBER=1
g 'nodisc/CD1/2.flac' 'TITLE=Folder Disc 1 2' ARTIST=Mike 'ALBUM=Folder Discs' TRACKNUMBER=2
g 'nodisc/Disc 2/1.flac' 'TITLE=Folder Disc 2 1' ARTIST=November 'ALBUM=Folder Discs' TRACKNUMBER=1
g 'nodisc/Disc 2/2.flac' 'TITLE=Folder Disc 2 2' ARTIST=Oscar 'ALBUM=Folder Discs' TRACKNUMBER=2
for d in 1 2; do
    for i in 1 2; do
        g "discart/CD$d/$i.flac" "TITLE=Art Disc $d $i" ARTIST=$( ((d == 1)) && echo Lima || echo Oscar) \
            'ALBUM=Art Discs' "TRACKNUMBER=$i"
        g "tagdisc/CD$d/$i.flac" "TITLE=Tagged Disc $d $i" ARTIST=Papa ALBUMARTIST=Papa 'ALBUM=Tagged Discs' \
            "TRACKNUMBER=$i"
    done
done
cp img/cover200.jpg group/discart/cover.jpg
cp img/cover600.jpg group/tagdisc/cover.jpg
for d in 1 2; do
    g "discnum/CD$d/a.flac" "TITLE=Unnumbered $d a" ARTIST=$( ((d == 1)) && echo Lima || echo November) \
        'ALBUM=Unnumbered Discs'
    g "discnum/CD$d/b.flac" "TITLE=Unnumbered $d b" ARTIST=$( ((d == 1)) && echo Mike || echo Oscar) \
        'ALBUM=Unnumbered Discs'
done
for i in 1 2 3; do
    g "tagbeside/q$i.flac" "TITLE=Side Tomes $i" ARTIST=Tomes ALBUMARTIST=Tomes 'ALBUM=Side Hits' "TRACKNUMBER=$i"
    g "tagbeside/a$i.flac" "TITLE=Side ARDOX $i" ARTIST=ARDOX 'ALBUM=Side Hits' "TRACKNUMBER=$i"
done
g 'parts/Part One/1.flac' 'TITLE=Anthology One 1' ARTIST=Quebec ALBUM=Anthology TRACKNUMBER=1
g 'parts/Part One/2.flac' 'TITLE=Anthology One 2' ARTIST=Romeo ALBUM=Anthology TRACKNUMBER=2
g 'parts/Part Two/1.flac' 'TITLE=Anthology Two 1' ARTIST=Quebec ALBUM=Anthology TRACKNUMBER=1
g 'parts/Part Two/2.flac' 'TITLE=Anthology Two 2' ARTIST=Sierra ALBUM=Anthology TRACKNUMBER=2
cp img/cover600.jpg 'group/parts/Part Two/cover.jpg'
for d in gh1 gh2; do
    g "$d/1.flac" "TITLE=Big Hit $d 1" ARTIST=Tango 'ALBUM=Big Hits' TRACKNUMBER=1
    g "$d/2.flac" "TITLE=Big Hit $d 2" ARTIST=Uniform 'ALBUM=Big Hits' TRACKNUMBER=2
done
g bestq/1.flac 'TITLE=Best Tomes' ARTIST=Tomes 'ALBUM=Best Of' TRACKNUMBER=1
g besta/1.flac 'TITLE=Best ARDOX' ARTIST=ARDOX 'ALBUM=Best Of' TRACKNUMBER=1
g same1/1.flac 'TITLE=Twice 1' ARTIST=Tango ALBUM=Twice TRACKNUMBER=1
g same2/2.flac 'TITLE=Twice 2' ARTIST=Tango ALBUM=Twice TRACKNUMBER=2
g root1.flac 'TITLE=Root 1' ARTIST=Uniform 'ALBUM=Root Mix' TRACKNUMBER=1
g root2.flac 'TITLE=Root 2' ARTIST=Victor 'ALBUM=Root Mix' TRACKNUMBER=2
g pairmix/1.flac 'TITLE=Pair Mix 1' 'ARTIST=Echo, Foxtrot' 'ALBUM=Pair Mix' TRACKNUMBER=1
g pairmix/2.flac 'TITLE=Pair Mix 2' ARTIST=Golf 'ALBUM=Pair Mix' TRACKNUMBER=2
g roottag/1.flac 'TITLE=Root Tagged' ARTIST=Whiskey 'ALBUM=Root Mix' 'ALBUMARTIST=various artists' TRACKNUMBER=1
g loose/1.flac 'TITLE=Loose 1' ARTIST=Xray
g loose/2.flac 'TITLE=Loose 2' ARTIST=Yankee COMPILATION=1
g ripper/1.flac 'TITLE=Ripped 1' ARTIST=Xray 'ALBUM=Unknown Album' TRACKNUMBER=1
g ripper/2.flac 'TITLE=Ripped 2' ARTIST=Yankee 'ALBUM=Unknown Album' TRACKNUMBER=2
g half/1.flac 'TITLE=Half 1' ARTIST=Zulu ALBUMARTIST=Zulu 'ALBUM=Half Tagged' TRACKNUMBER=1
g half/2.flac 'TITLE=Half 2' ARTIST=Zulu ALBUMARTIST=Zulu 'ALBUM=Half Tagged' TRACKNUMBER=2
g half/3.flac 'TITLE=Half 3' ARTIST=Zulu 'ALBUM=Half Tagged' TRACKNUMBER=3
g half/4.flac 'TITLE=Half 4' 'ARTIST=Zulu feat. Alpha' 'ALBUM=Half Tagged' TRACKNUMBER=4
g fixab/1.flac 'TITLE=Fixed Mike' ARTIST=Mike ALBUMARTIST=Mike 'ALBUM=Fixed Two' TRACKNUMBER=1
g fixab/2.flac 'TITLE=Fixed November' ARTIST=November ALBUMARTIST=November 'ALBUM=Fixed Two' TRACKNUMBER=2
g fixab/3.flac 'TITLE=Fixed Oscar' ARTIST=Oscar 'ALBUM=Fixed Two' TRACKNUMBER=3
g fixcase/1.flac 'TITLE=Case Upper' ARTIST=Papa ALBUMARTIST=Papa 'ALBUM=Fixed Case' TRACKNUMBER=1
g fixcase/2.flac 'TITLE=Case Lower' ARTIST=papa ALBUMARTIST=papa 'ALBUM=Fixed Case' TRACKNUMBER=2
g fixcase/3.flac 'TITLE=Case Untagged' ARTIST=Quebec 'ALBUM=Fixed Case' TRACKNUMBER=3
g tagflag/1.flac 'TITLE=Tag Flag 1' ARTIST=Romeo ALBUMARTIST=Romeo 'ALBUM=Tag Flag' TRACKNUMBER=1 COMPILATION=1
g tagflag/2.flac 'TITLE=Tag Flag 2' ARTIST=Sierra ALBUMARTIST=Romeo 'ALBUM=Tag Flag' TRACKNUMBER=2 COMPILATION=1
g cue/img.flac ARTIST=Victor 'ALBUM=Cue Mix'
printf 'TITLE "Cue Mix"\nFILE "img.flac" WAVE\n  TRACK 01 AUDIO\n    TITLE "Cue One"\n    PERFORMER "Whiskey"\n    INDEX 01 00:00:00\n  TRACK 02 AUDIO\n    TITLE "Cue Two"\n    PERFORMER "Xray"\n    INDEX 01 00:00:37\n' \
    > group/cue/img.cue
gd=regroup
g a1.flac 'TITLE=Grow 1' ARTIST=Alpha ALBUM=Grow TRACKNUMBER=1
g a2.flac 'TITLE=Grow 2' ARTIST=Alpha ALBUM=Grow TRACKNUMBER=2
g b3.flac 'TITLE=Grow 3' ARTIST=Bravo ALBUM=Grow TRACKNUMBER=3
g c4.flac 'TITLE=Grow 4' ARTIST=Charlie ALBUM=Grow TRACKNUMBER=4
g b3tag.flac 'TITLE=Grow 3' ARTIST=Bravo ALBUMARTIST=Bravo ALBUM=Grow TRACKNUMBER=3
g a1tag.flac 'TITLE=Grow 1' ARTIST=Alpha ALBUMARTIST=Alpha ALBUM=Grow TRACKNUMBER=1
g a2tag.flac 'TITLE=Grow 2' ARTIST=Alpha ALBUMARTIST=Alpha ALBUM=Grow TRACKNUMBER=2
rm grp.flac

mkdir -p ch/cue
ff $(tone 44100 1) -ac 2 -c:a flac ch/two.flac
ff $(tone 44100 1) -ac 6 -c:a flac ch/six.flac
ff $(tone 44100 1) -ac 6 -c:a pcm_s16le ch/six.wav
ff $(tone 44100 1) -ac 6 -c:a aac ch/six.m4a
ff $(tone 48000 1) -ac 2 -c:a libopus -b:a 64k ch/two.opus
ff $(tone 44100 1) -ac 2 -c:a libvorbis ch/two.ogg
ff $(tone 44100 1) -c:a libmp3lame -b:a 128k ch/mono.mp3
ff $(tone 44100 1) -ac 2 -c:a libmp3lame -b:a 128k -joint_stereo 1 ch/joint.mp3
ff $(tone 44100 1) -ac 2 -c:a alac ch/two.m4a
ff $(tone 44100 1) -ac 2 -c:a pcm_s16be -f caf ch/two.caf
cp ch/six.flac ch/cue/six.flac
printf 'FILE "six.flac" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nTRACK 02 AUDIO\nINDEX 01 00:00:37\n' > ch/cue/six.cue
python3 - <<'PY'
import struct
def box(t, body):
    return struct.pack(">I", 8 + len(body)) + t + body
def desc(tag, body, wide):
    n = len(body)
    size = bytes([0x80 | (n >> 21 & 0x7F), 0x80 | (n >> 14 & 0x7F), 0x80 | (n >> 7 & 0x7F), n & 0x7F]) if wide else bytes([n])
    return bytes([tag]) + size + body
def asc(fields):
    v, n = 0, 0
    for bits, x in fields:
        v, n = v << bits | x, n + bits
    pad = -n % 8
    return (v << pad).to_bytes((n + pad) // 8, "big")
def esds(cfg, wide):
    dsi = desc(5, cfg, wide)
    dcd = desc(4, bytes([0x40, 0x15]) + b"\0" * 11 + dsi, wide)
    return box(b"esds", b"\0" * 4 + desc(3, b"\0\1\0" + dcd + desc(6, b"\2", wide), wide))
def m4a(name, entry, kids, version=0):
    extra = {0: b"", 1: b"\0" * 16, 2: b"\0" * 36}[version]
    sd = b"\0" * 6 + b"\0\1" + struct.pack(">HH4sHHHHI", version, 0, b"\0" * 4, entry, 16, 0, 0, 44100 << 16) + extra
    stsd = box(b"stsd", b"\0" * 4 + struct.pack(">I", 1) + box(b"mp4a", sd + kids))
    trak = box(b"trak", box(b"mdia", box(b"minf", box(b"stbl", stsd))))
    open("ch/" + name + ".m4a", "wb").write(box(b"ftyp", b"M4A \0\0\0\0") + box(b"moov", trak))
m4a("hev2", 2, esds(asc([(5, 2), (4, 4), (4, 1)]), True))
m4a("ps29", 1, esds(asc([(5, 29), (4, 4), (4, 1), (4, 3), (5, 2)]), False))
m4a("mono", 1, esds(asc([(5, 2), (4, 4), (4, 1)]), True))
m4a("freq15", 2, esds(asc([(5, 2), (4, 15), (24, 44100), (4, 6)]), False))
m4a("aot31", 2, esds(asc([(5, 31), (6, 10), (4, 4), (4, 6)]), True))
m4a("cfg12", 2, esds(asc([(5, 2), (4, 3), (4, 12)]), True))
m4a("cfg13", 2, esds(asc([(5, 2), (4, 3), (4, 13)]), False))
m4a("pce", 6, esds(asc([(5, 2), (4, 4), (4, 0)]), False))
m4a("noesds", 4, b"")
m4a("sdv1", 2, esds(asc([(5, 2), (4, 4), (4, 2)]), True), 1)
m4a("sdv2", 3, esds(asc([(5, 2), (4, 4), (4, 2)]), True), 2)
m4a("sbr", 2, esds(asc([(5, 2), (4, 7), (4, 2)]), True))
PY

mkdir -p phone
ff -f lavfi -i "anoisesrc=d=170:c=pink:r=44100:a=0.3:seed=7" -ac 2 -sample_fmt s16 -c:a flac phone/big.flac
noise() { echo -f lavfi -i "anoisesrc=d=$1:c=pink:r=44100:a=0.3:seed=$2"; }
ff $(noise 12 3) -ac 2 -sample_fmt s16 -c:a flac phone/i.flac
ff $(noise 60 4) -ac 2 -sample_fmt s16 -c:a flac phone/seek.flac
metaflac --add-seekpoint=1s phone/seek.flac
ff $(noise 60 5) -i img/photo4000.jpg -map 0:a -map 1:v -ac 2 -sample_fmt s16 -c:a flac -c:v copy \
    -disposition:v attached_pic phone/pic.flac
ff $(noise 60 6) -ac 2 -c:a aac -b:a 256k phone/long.m4a
ff $(noise 60 7) -ac 2 -c:a libvorbis -q:a 6 phone/long.ogg
ff $(noise 60 8) -ac 2 -ar 48000 -c:a libopus -b:a 160k phone/long.opus
ff $(noise 240 9) -ac 2 -c:a libmp3lame -b:a 320k phone/cbr.mp3
ff $(noise 240 10) -ac 2 -c:a libmp3lame -q:a 2 -write_xing 1 phone/vbr.mp3
ff $(noise 3600 11) -ac 1 -c:a libmp3lame -b:a 32k -write_xing 1 phone/cbr1h.mp3
ff $(noise 1200 13) -ac 1 -c:a libmp3lame -b:a 112k -write_xing 1 phone/cbr20m.mp3
ff $(noise 60 14) -f lavfi -i "anullsrc=r=44100:cl=stereo:d=60" -filter_complex "[0][1]concat=n=2:v=0:a=1" \
    -ac 2 -c:a libmp3lame -q:a 2 -write_xing 1 phone/vbrhalf.mp3
mkdir -p seek
ff $(noise 60 11) -ac 2 -c:a libmp3lame -q:a 4 -write_xing 1 seek/image.mp3
python3 - phone/seek.flac phone/noseek.flac <<'PY'
import sys
b = open(sys.argv[1], "rb").read()
assert b[:4] == b"fLaC"
at, blocks = 4, []
while True:
    h = b[at]
    n = int.from_bytes(b[at + 1:at + 4], "big")
    blocks.append((h & 0x7f, b[at + 4:at + 4 + n]))
    at += 4 + n
    if h & 0x80:
        break
assert any(t == 3 for t, _ in blocks), "seek.flac has no SEEKTABLE"
keep = [x for x in blocks if x[0] != 3]
out = b"fLaC"
for i, (t, d) in enumerate(keep):
    out += bytes([t | (0x80 if i == len(keep) - 1 else 0)]) + len(d).to_bytes(3, "big") + d
open(sys.argv[2], "wb").write(out + b[at:])
PY

mkdir -p books/.src "books/Audiobooks/Two Part" books/Audiobooks/Plain books/Audiobooks/Loose books/editions/First \
    books/editions/Second books/spread books/loose books/va bookspread bookfeed/D bookloop booktoc
aacsrc() { ff $(tone 44100 3) -c:a aac -b:a 64k -metadata title="$2" -metadata artist='Reader' -metadata album="$2" "${@:3}" \
    "books/.src/$1.m4a"; }
longsrc() { ff -f lavfi -i anullsrc=r=8000:cl=mono -t 21 -c:a aac -b:a 16k -metadata title="$2" -metadata artist='Reader' \
    -metadata album="$2" "books/.src/$1.m4a"; }
aacsrc book1 'Book One'
aacsrc book2 'Book Two'
aacsrc book5 'Book Five'
aacsrc bad 'Bad Book'
aacsrc same 'Same Story' -metadata album_artist='Author'
longsrc chap1000 'Thousand'
longsrc chap300 'Three Hundred'
longsrc chap1030 'Over Cap'
ff $(tone 44100 3) -c:a libmp3lame -b:a 64k -id3v2_version 0 -write_xing 0 -map_metadata -1 books/.src/three.mp3
ff $(tone 48000 3) -c:a libopus -b:a 32k -metadata title='Book Four' -metadata artist='Reader' -metadata album='Book Four' \
    -metadata genre='Audiobook' -metadata CHAPTER001=00:00:00.000 -metadata CHAPTER001NAME=Prologue \
    -metadata CHAPTER002=00:00:01.000 -metadata CHAPTER002NAME=Body -metadata CHAPTER003=00:00:02.000 \
    -metadata CHAPTER003NAME=Epilogue books/book4.opus
grep -qa 'CHAPTER003NAME=Epilogue' books/book4.opus ||
    { echo "fixtures.sh: no CHAPTER comments in books/book4.opus" >&2; exit 1; }
for n in 1 2 3; do
    ff $(tone 44100 1) -c:a libmp3lame -b:a 64k -id3v2_version 3 -metadata title="Plain $n" -metadata artist='Teller' \
        -metadata album='Plain Book' -metadata track=$n books/Audiobooks/Plain/0$n.mp3
done
ff $(tone 44100 1) -c:a libmp3lame -b:a 64k -id3v2_version 0 -map_metadata -1 books/Audiobooks/Loose/part.mp3
ff $(tone 44100 1) -c:a flac -metadata title='Spread 1' -metadata artist='Sayer' -metadata album='Spread Book' \
    -metadata track=1 -metadata genre='Audiobook' books/spread/01.flac
for n in 2 3; do
    ff $(tone 44100 1) -c:a flac -metadata title="Spread $n" -metadata artist='Sayer' -metadata album='Spread Book' \
        -metadata track=$n books/spread/0$n.flac
done
ff $(tone 44100 1) -c:a flac -metadata title='Loose Book' -metadata artist='Nomad' -metadata genre='Audio Books' \
    books/loose/a.flac
ff $(tone 44100 1) -c:a flac -metadata title='Loose Song' -metadata artist='Nomad' books/loose/b.flac
n=0
for a in Uno Dos Tres; do
    n=$((n + 1))
    ff $(tone 44100 1) -c:a flac -metadata title="Va $a" -metadata artist="$a" -metadata album='VA Mix' -metadata track=$n \
        books/va/0$n.flac
done
metaflac --set-tag=GENRE=Audiobook books/va/01.flac
ff $(tone 44100 3) -c:a aac -b:a 64k -metadata title='Untitled' -metadata artist='Reader' books/.src/untitled.m4a
ff $(tone 44100 1) -c:a flac -metadata title='Song D' -metadata artist='Ayla' -metadata album='D' -metadata track=1 \
    bookfeed/D/01.flac
ff $(tone 44100 3) -c:a aac -b:a 64k -metadata title='Bee' -metadata artist='Zed' -metadata album='Loop Book' \
    -metadata album_artist='Zee' books/.src/loopb.m4a
ff $(tone 44100 1) -c:a flac -metadata title='Wee' -metadata artist='Cal' -metadata album='Loop Book' bookloop/W.flac
metaflac --set-tag=COMPILATION=1 bookloop/W.flac
python3 - <<'PY'
import struct

def box(t, body):
    return struct.pack(">I", 8 + len(body)) + t + body

def kids(b):
    out, p = [], 0
    while p + 8 <= len(b):
        n, t = struct.unpack(">I4s", b[p:p + 8])
        assert n >= 8 and p + n <= len(b), t
        out.append([t, b[p + 8:p + n]])
        p += n
    return out

def pack(items):
    return b"".join(box(t, v) for t, v in items)

def child(items, t):
    return next(i for i in items if i[0] == t)

def load(name):
    b = open("books/.src/" + name + ".m4a", "rb").read()
    top = kids(b)
    names = [t for t, _ in top]
    assert names.index(b"mdat") < names.index(b"moov") == len(names) - 1, names
    return pack(top[:-1]), kids(top[-1][1])

def dur_ms(moov):
    mv = child(moov, b"mvhd")[1]
    scale, dur = struct.unpack(">IQ", mv[20:32]) if mv[0] == 1 else struct.unpack(">II", mv[12:20])
    return dur * 1000 // scale

def save(path, prefix, moov, tail=b""):
    open(path, "wb").write(prefix + box(b"moov", pack(moov)) + tail)

def chpl(chapters):
    return box(b"chpl", struct.pack(">BBBBBI", 1, 0, 0, 0, 0, len(chapters)) +
               b"".join(struct.pack(">QB", ms * 10000, len(t)) + t for ms, t in chapters))

def udta(moov, raw):
    u = [i for i in moov if i[0] == b"udta"]
    if u:
        u[0][1] += raw
    else:
        moov.append([b"udta", raw])

def item(moov, raw):
    u = child(moov, b"udta")
    uk = kids(u[1])
    m = child(uk, b"meta")
    mk = kids(m[1][4:])
    child(mk, b"ilst")[1] += raw
    m[1] = m[1][:4] + pack(mk)
    u[1] = pack(uk)

def text_track(prefix, moov, chapters):
    total = dur_ms(moov)
    snd = [i for i in moov if i[0] == b"trak"][0]
    sk = kids(snd[1])
    tk = child(sk, b"tkhd")[1]
    tid = struct.unpack(">I", tk[20:24] if tk[0] == 1 else tk[12:16])[0] + 1
    sk.insert(1, [b"tref", box(b"chap", struct.pack(">I", tid))])
    snd[1] = pack(sk)
    mv = child(moov, b"mvhd")
    at = 108 if mv[1][0] == 1 else 96
    mv[1] = mv[1][:at] + struct.pack(">I", tid + 1) + mv[1][at + 4:]
    samples = [struct.pack(">H", len(t)) + t for _, t in chapters]
    starts = [ms for ms, _ in chapters]
    deltas = [b - a for a, b in zip(starts, starts[1:] + [total])]
    def trak(off):
        stbl = pack([[b"stsd", struct.pack(">II", 0, 1) + box(b"text", bytes(6) + struct.pack(">H", 1) + bytes(43))],
                     [b"stts", struct.pack(">II", 0, len(deltas)) + b"".join(struct.pack(">II", 1, d) for d in deltas)],
                     [b"stsc", struct.pack(">IIIII", 0, 1, 1, len(samples), 1)],
                     [b"stsz", struct.pack(">III", 0, 0, len(samples)) +
                      b"".join(struct.pack(">I", len(s)) for s in samples)],
                     [b"stco", struct.pack(">III", 0, 1, off)]])
        mdia = pack([[b"mdhd", struct.pack(">IIIIIHH", 0, 0, 0, 1000, total, 0x55c4, 0)],
                     [b"hdlr", struct.pack(">II4s", 0, 0, b"text") + bytes(13)],
                     [b"minf", pack([[b"nmhd", bytes(4)], [b"stbl", stbl]])]])
        tkhd = struct.pack(">IIIIIIQHHHH", 0, 0, 0, tid, 0, total, 0, 0, 0, 0, 0) + \
            struct.pack(">9I", 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000) + bytes(8)
        return [b"trak", pack([[b"tkhd", tkhd], [b"mdia", mdia]])]
    moov.append(trak(0))
    size = 8 + len(pack(moov))
    moov[-1] = trak(len(prefix) + size + 8)
    assert 8 + len(pack(moov)) == size
    return box(b"mdat", b"".join(samples))

p, m = load("book1")
udta(m, chpl([(0, b"Opening"), (1000, b"Middle"), (2000, b"Closing")]))
save("books/book1.m4b", p, m)
p, m = load("book2")
save("books/book2.m4b", p, m, text_track(p, m, [(0, b"Uno"), (1000, b"Dos"), (2000, b"Tres")]))
p, m = load("book5")
item(m, box(b"stik", box(b"data", struct.pack(">II", 21, 0) + bytes([2]))))
save("books/book5.m4a", p, m)
for d in ("First", "Second"):
    p, m = load("same")
    udta(m, chpl([(0, b"Part A"), (1500, b"Part B")]))
    save("books/editions/" + d + "/same.m4b", p, m)
for n in (1000, 300, 1030):
    p, m = load("chap%d" % n)
    udta(m, chpl([(i * 20, b"Ch %d" % (i + 1)) for i in range(n)]))
    save("books/chap%d.m4b" % n, p, m)
p, m = load("untitled")
udta(m, chpl([(0, b"Part A"), (1500, b"Part B")]))
save("bookfeed/D/book.m4b", p, m)
p, m = load("loopb")
save("bookloop/B.m4b", p, m)
p, m = load("bad")
bad = struct.pack(">BBBBBI", 1, 0, 0, 0, 0, 5) + struct.pack(">QB", 0, 3) + b"One" + struct.pack(">QB", 10000000, 3) + \
    b"Two" + struct.pack(">QB", 20000000, 200) + b"Thr"
udta(m, box(b"chpl", bad))
save("books/badchpl.m4b", p, m)

def ss(n):
    return bytes([(n >> 21) & 0x7f, (n >> 14) & 0x7f, (n >> 7) & 0x7f, n & 0x7f])

def f23(i, body):
    return i + struct.pack(">IH", len(body), 0) + body

def t23(i, v):
    return f23(i, b"\0" + v.encode("latin-1"))

def chap(e, start, end, title, more=b""):
    return f23(b"CHAP", e + b"\0" + struct.pack(">IIII", start, end, 0xFFFFFFFF, 0xFFFFFFFF) + t23(b"TIT2", title) + more)

def ctoc(e, ids, top=True):
    return f23(b"CTOC", e + b"\0" + bytes([3 if top else 1, len(ids) & 0xFF]) + b"".join(k + b"\0" for k in ids))

mp3 = open("books/.src/three.mp3", "rb").read()

def tagged(path, frames):
    body = b"".join(frames)
    open(path, "wb").write(b"ID3\3\0\0" + ss(len(body)) + body + mp3)

tagged("books/book3.mp3", [t23(b"TIT2", "Book Three"), t23(b"TPE1", "Reader"), t23(b"TALB", "Book Three"),
                           t23(b"TCON", "Audiobook"), ctoc(b"toc", [b"c0", b"c1", b"c2"]),
                           chap(b"c2", 2000, 3000, "Third"), chap(b"cx", 500, 900, "Stray"),
                           chap(b"c1", 1000, 2000, "Second"), chap(b"c0", 0, 1000, "First")])
tagged("books/mix.mp3", [t23(b"TIT2", "Mix"), t23(b"TPE1", "Deejay"), t23(b"TALB", "Night Mix"), t23(b"TCON", "Dance"),
                         chap(b"a", 0, 1500, "Intro"), chap(b"b", 1500, 3000, "Drop")])
tagged("books/badchap.mp3", [t23(b"TIT2", "Bad Chapters"), t23(b"TPE1", "Glitch"), f23(b"CHAP", b"short\0" + bytes(8)),
                             chap(b"ok1", 0, 1000, "Fine"),
                             f23(b"CHAP", b"sub\0" + struct.pack(">IIII", 1500, 3000, 0, 0) + b"TIT2" +
                                 struct.pack(">IH", 999, 0) + b"\0x"),
                             chap(b"ok2", 2000, 3000, "Also"), chap(b"L" * 100, 2500, 3000, "Long")])
for n, word in ((1, "One"), (2, "Two")):
    tagged("books/Audiobooks/Two Part/0%d.mp3" % n,
           [t23(b"TIT2", "Part " + word), t23(b"TPE1", "Teller"), t23(b"TALB", "Two Part"), t23(b"TRCK", str(n)),
            chap(b"a", 0, 1500, word + " A"), chap(b"b", 1500, 3000, word + " B")])
    frames = [t23(b"TIT2", "Spread " + word), t23(b"TPE1", "Sayer"), t23(b"TALB", "Spread Chapters"),
              t23(b"TRCK", str(n)), chap(b"a", 0, 1500, "S%d A" % n), chap(b"b", 1500, 3000, "S%d B" % n)]
    tagged("bookspread/0%d.mp3" % n, frames + ([t23(b"TCON", "Audiobook")] if n == 1 else []))
tagged("bookloop/X.mp3", [t23(b"TIT2", "Ex"), t23(b"TPE1", "Ann"), t23(b"TALB", "Loop Book"),
                          chap(b"a", 0, 1500, "X A"), chap(b"b", 1500, 3000, "X B")])
tagged("booktoc/chap300.mp3", [t23(b"TIT2", "Many"), t23(b"TPE1", "Reader"), ctoc(b"toc", [b"ch%d" % i for i in range(300)])] +
       [chap(b"ch%d" % i, i * 10, i * 10 + 10, "C %d" % (i + 1)) for i in range(300)])
tagged("booktoc/toc2.mp3", [t23(b"TIT2", "Parts"), ctoc(b"toc", [b"p1", b"Q" * 100, b"p2"]),
                            ctoc(b"p1", [b"c0", b"c1", b"c2"], False), ctoc(b"p2", [b"c3", b"c4", b"c5"], False),
                            chap(b"cx", 750, 900, "Stray")] +
       [chap(b"c%d" % i, i * 500, i * 500 + 500, "P%d %s" % (i // 3 + 1, "ABC"[i % 3])) for i in range(6)])
tagged("booktoc/tocnone.mp3", [t23(b"TIT2", "Lost"), ctoc(b"toc", [b"zz"]), chap(b"a", 0, 1500, "One"),
                               chap(b"b", 1500, 3000, "Two")])
pic = f23(b"APIC", b"\0image/jpeg\0\3\0" + bytes(300 * 1024))
tagged("booktoc/chapimg.mp3", [t23(b"TIT2", "Pictures"), chap(b"a", 0, 1500, "Cover", pic), chap(b"b", 1500, 3000, "Plain")])
PY
rm -rf books/.src

mkdir -p read
fill='窓辺置青瓶午後光床照古地図指町名坂上海見風鳥星描鐘音遠雨石畳傘水雲小橋渡灯声夕影空手粒歌夜明時計針胸奥言葉思'
printf '%s\n' vertical "$fill" '^字、^字。とだけ書いてあった' '^字」と言って笑った' '^「かぎ」の前で待つ' > read/vertical.txt
printf '%s\n' vertical "$fill" '{漢|かん}{字|じ}の{振|ふ}り{仮|が}{名|な}を{読|よ}む' '{明日|あした}の{天気|てんき}は{晴|は}れ' \
    '{空|そらのむこう}を{見上|みあ}げた' '7月12日に2026年のpianoを弾いた' > read/ruby.txt
printf '%s\n' horizontal "$fill" '{明日|あした}の{天気|てんき}は{晴|は}れ、{空|そらのむこう}は青い' '^字、^字。と書いた' \
    '^字」と言った' '^「かぎ」の前で待つ' 'pianoを7時12分に弾いた' > read/horizontal.txt
python3 - "$fill" img/cover600.jpg img/port1200.jpg read/book.epub <<'PY'
import sys, zipfile
fill, cover, fig, dst = sys.argv[1:5]
kana = 'あいうえおかきくけこさしすせそたちつてとなにぬねのはひふへほまみむめもやゆよらりるれろわをん'
head = '<?xml version="1.0" encoding="UTF-8"?>\n'
xhtml = ('<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops" xml:lang="ja">'
         '<head><title>%s</title><link rel="stylesheet" type="text/css" href="style.css"/></head><body>%s</body></html>')

def run(src, at, n, step):
    return ''.join(src[(at + k * step) % len(src)] for k in range(n))

def para(i):
    return ('<p>%s、<ruby>明日<rt>あした</rt></ruby>%sの<ruby>漢<rt>かん</rt>字<rt>じ</rt></ruby>を%s12月に2026年の%s。</p>'
            % (run(fill, i * 11, 14, 1), run(kana, i * 7, 18, 5), run(fill, i * 5, 10, 3), run(kana, i * 3, 12, 7)))

def chapter(title, at, mid=''):
    return head + xhtml % (title, '<h1>%s</h1>' % title + ''.join(para(at + i) for i in range(3)) + mid +
                           ''.join(para(at + i) for i in range(3, 6)))

mid = ('<p><img src="in.jpg" alt=""/>%s</p><p>%s<img src="in.jpg" alt="" style="height: 1em"/>%s</p>'
       % (run(kana, 4, 12, 7), run(fill, 9, 12, 1), run(kana, 2, 12, 5)))
illust = head + (
    '<html xmlns="http://www.w3.org/1999/xhtml" xml:lang="ja"><head><title>絵</title>'
    '<meta name="viewport" content="width=800, height=1200"/></head><body>'
    '<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" version="1.1" '
    'width="100%" height="100%" viewBox="0 0 800 1200" preserveAspectRatio="xMidYMid meet">'
    '<image width="800" height="1200" xlink:href="fig.jpg"/></svg></body></html>')
nav = head + xhtml % ('目次', '<nav epub:type="toc"><ol><li><a href="c1.xhtml">一</a></li>'
                              '<li><a href="c2.xhtml">二</a></li></ol></nav>')
opf = head + (
    '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid" xml:lang="ja">'
    '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
    '<dc:identifier id="uid">urn:uuid:00000000-0000-4000-8000-000000000001</dc:identifier>'
    '<dc:title>試し読み</dc:title><dc:language>ja</dc:language>'
    '<meta property="dcterms:modified">2026-01-01T00:00:00Z</meta><meta name="cover" content="cover"/></metadata>'
    '<manifest><item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>'
    '<item id="css" href="style.css" media-type="text/css"/>'
    '<item id="cover" href="cover.jpg" media-type="image/jpeg" properties="cover-image"/>'
    '<item id="fig" href="fig.jpg" media-type="image/jpeg"/>'
    '<item id="in" href="in.jpg" media-type="image/jpeg"/>'
    '<item id="c1" href="c1.xhtml" media-type="application/xhtml+xml"/>'
    '<item id="illust" href="illust.xhtml" media-type="application/xhtml+xml" properties="svg"/>'
    '<item id="c2" href="c2.xhtml" media-type="application/xhtml+xml"/></manifest>'
    '<spine page-progression-direction="rtl"><itemref idref="c1"/>'
    '<itemref idref="illust" properties="rendition:layout-pre-paginated"/><itemref idref="c2"/></spine></package>')
container = head + (
    '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>'
    '<rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
css = ('html { writing-mode: vertical-rl; -webkit-writing-mode: vertical-rl; -epub-writing-mode: vertical-rl; }\n'
       'body { font-family: serif; }\np { text-indent: 1em; }\nh1 { font-size: 1.2em; }\n')

def add(z, name, data, stored=False):
    i = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
    i.compress_type = zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED
    i.external_attr = 0o644 << 16
    z.writestr(i, data)

with zipfile.ZipFile(dst, 'w') as z:
    add(z, 'mimetype', b'application/epub+zip', True)
    add(z, 'META-INF/container.xml', container.encode())
    add(z, 'OEBPS/content.opf', opf.encode())
    add(z, 'OEBPS/nav.xhtml', nav.encode())
    add(z, 'OEBPS/style.css', css.encode())
    add(z, 'OEBPS/c1.xhtml', chapter('一', 0).encode())
    add(z, 'OEBPS/illust.xhtml', illust.encode())
    add(z, 'OEBPS/c2.xhtml', chapter('二', 6, mid).encode())
    add(z, 'OEBPS/cover.jpg', open(cover, 'rb').read(), True)
    add(z, 'OEBPS/fig.jpg', open(fig, 'rb').read(), True)
    add(z, 'OEBPS/in.jpg', open(cover, 'rb').read())
PY

cd /
rm -rf "$out"
mv "$out.part" "$out"
echo "fixtures.sh: $out"
