#!/usr/bin/env bash
set -euo pipefail
export MAGICK_THREAD_LIMIT=1

out=$(realpath -m "${1:?usage: pb-walklib.sh DIR}")
rm -rf "${out:?}.part"
mkdir -p "$out.part/img" "$out.part/lib"
cd "$out.part"

ff() { ffmpeg -nostdin -hide_banner -loglevel error -y "${@:1:$#-1}" -fflags +bitexact "${@: -1}"; }
hush() { echo -f lavfi -t "$2" -i "anullsrc=r=$1:cl=stereo"; }
enc() {
    case $1 in
    flac) echo -c:a flac -flags:a +bitexact ;;
    m4a) echo -c:a aac -b:a 64k -flags:a +bitexact ;;
    esac
}
art() { magick -size "$1" gradient:"$2-$3" -strip -interlace none -quality 90 "$4"; }

art 600x600 '#3050a0' '#e0a030' img/cover600.jpg
art 200x200 '#c04040' '#40c0c0' img/cover200.jpg
art 900x500 '#4080c0' '#4080c0' img/wide.jpg

mkdir -p lib/fixtures/flac lib/fixtures/mp3 lib/fixtures/m4a lib/fixtures/wav lib/fixtures/folder lib/fixtures/long
fx=lib/fixtures
ff $(hush 44100 30) -i img/cover600.jpg -map 0:a -map 1:v $(enc flac) -c:v copy -disposition:v attached_pic \
    -metadata title='First Light' -metadata artist='Alpha / Beta' -metadata album='Fixture Album' \
    -metadata album_artist='Alpha' -metadata genre='Ambient' -metadata track='3/10' -metadata disc='2/2' \
    -metadata date='2019-05-01' -metadata REPLAYGAIN_TRACK_GAIN='-6.54 dB' -metadata REPLAYGAIN_TRACK_PEAK='0.988547' \
    -metadata REPLAYGAIN_ALBUM_GAIN='-7.10 dB' -metadata REPLAYGAIN_ALBUM_PEAK='1.000000' $fx/flac/01.flac
ff $(hush 96000 30) $(enc flac) -sample_fmt s32 -bits_per_raw_sample 24 \
    -metadata title='夢に見せる' -metadata artist='ヨミビト' -metadata album='テスト盤' -metadata genre='J-Pop' \
    -metadata track='1' -metadata date='2020' $fx/flac/cjk.flac
ff $(hush 44100 30) $(enc flac) -metadata title='Duet' -metadata artist='Gemma, Hal' -metadata album='Pair' $fx/flac/duo.flac
ff $(hush 44100 30) -i img/cover600.jpg -map 0:a -map 1:v -c:a libmp3lame -b:a 128k -c:v copy -id3v2_version 3 \
    -disposition:v attached_pic -metadata title='Version Three' -metadata artist='Gamma' -metadata album='Tags' \
    -metadata genre='Rock' -metadata track='7' -metadata date='2001' -metadata REPLAYGAIN_ALBUM_GAIN='-1.00 dB' \
    $fx/mp3/v23.mp3
ff $(hush 48000 30) -c:a libmp3lame -b:a 192k -id3v2_version 4 -metadata title='안녕 세계' -metadata artist='가수' \
    -metadata album='앨범' -metadata album_artist='가수' -metadata track='2/9' -metadata date='2022' \
    -metadata replaygain_track_gain='+2.10 dB' -metadata replaygain_track_peak='0.5' $fx/mp3/v24.mp3
ff $(hush 44100 30) -c:a libmp3lame -b:a 128k -id3v2_version 0 -map_metadata -1 $fx/mp3/v1.mp3
python3 -c 'import sys
f = lambda s, n: s.encode().ljust(n, b"\0")
sys.stdout.buffer.write(b"TAG" + f("Old Style", 30) + f("Delta", 30) + f("Legacy", 30) + b"1999" + f("", 28) + bytes([0, 5, 8]))' \
    >> $fx/mp3/v1.mp3
ff $(hush 44100 30) -i img/cover600.jpg -map 0:a -map 1:v $(enc m4a) -c:v copy -disposition:v attached_pic \
    -metadata title='Container' -metadata artist='Epsilon' -metadata album='Atoms' -metadata album_artist='Epsilon' \
    -metadata genre='Electronic' -metadata track='4/12' -metadata disc='1/1' -metadata date='2015' $fx/m4a/aac.m4a
ff $(hush 48000 10) -c:a pcm_s16le -metadata title='Riff' -metadata artist='Zeta' -metadata album='Chunks' \
    -metadata genre='Folk' -metadata date='2010' -metadata track='6' $fx/wav/info.wav
ff $(hush 44100 30) $(enc flac) -metadata title='Folder Art' -metadata artist='Eta' -metadata album='Dir' $fx/folder/a.flac
cp img/cover600.jpg $fx/folder/cover.jpg
cp img/wide.jpg $fx/folder/folder.jpg
ff $(hush 44100 30) $(enc flac) -metadata title='0 Long Title That Runs Past The Right Edge Of Its Row' \
    -metadata artist='An Artist Name Long Enough To Clip At The Right Edge' \
    -metadata album='0 Long Album Title Clipped At The Tile Width' $fx/long/long.flac
cp img/cover600.jpg $fx/long/cover.jpg

words=(Amber Brass Cedar Delta Ember Frost Glass Harbor Iris Jade Kestrel Lumen Meadow North Opal Pine Quartz River
    Slate Thistle Umber Violet Willow Yarrow Zephyr Atlas Beacon Comet Dusk Echo)
albums=(
    'Amber Fields|Morning Rail|flac|4|cover600|2014|Folk'
    'Amber Fields|Ghost Orchard|m4a|3|cover200|2016|Folk'
    'Bright Harbor|Night Ferry|m4a|4|embed200|2017|Pop'
    'Copper Moth|Kiln|flac|3|embed600|2011|Rock'
    'Fern Atlas|Lowland|m4a|3|folderwide|2019|Ambient'
    'Halcyon Drive|Quiet Engines|flac|24|cover600|2021|Electronic'
    'Halcyon Drive|Signal Fires|m4a|4|cover200|2023|Electronic'
    'Juniper Static|Relay|m4a|4|front600|2016|Electronic'
    'Moss Cartel|Undertow|flac|3|none|2009|Jazz'
    'Pale Signal|Vesper|m4a|3|cover600|2022|Pop'
    'Rook Garden|Xylem|flac|3|cover600|2013|Rock'
    'Tin Lantern|Yearling|m4a|3|embed600|2018|Folk'
    'Wren Theory|Oak Year|flac|3|cover200|2020|Ambient'
)
a=0
for row in "${albums[@]}"; do
    IFS='|' read -r artist album ext count kind year genre <<< "$row"
    a=$((a + 1))
    dir="lib/$artist/$album"
    mkdir -p "$dir"
    c1=$(printf '#%02x%02x%02x' $(((a * 53) % 200 + 30)) $(((a * 97) % 200 + 30)) $(((a * 151) % 200 + 30)))
    c2=$(printf '#%02x%02x%02x' $(((a * 71) % 200 + 40)) $(((a * 113) % 200 + 40)) $(((a * 37) % 200 + 40)))
    case $kind in
    cover600) art 600x600 "$c1" "$c2" "$dir/cover.jpg" ;;
    cover200) art 200x200 "$c1" "$c2" "$dir/cover.jpg" ;;
    front600) art 600x600 "$c1" "$c2" "$dir/front.jpg" ;;
    folderwide) art 900x500 "$c1" "$c2" "$dir/folder.jpg" ;;
    embed600) art 600x600 "$c1" "$c2" "img/a$a.jpg" ;;
    embed200) art 200x200 "$c1" "$c2" "img/a$a.jpg" ;;
    esac
    i=1
    while ((i <= count)); do
        title="${words[(a * 7 + i * 3) % ${#words[@]}]} ${words[(a * 5 + i * 11 + 1) % ${#words[@]}]}"
        secs=$((60 + (a * 17 + i * 29) % 120))
        f=$(printf '%s/%02d.%s' "$dir" "$i" "$ext")
        tags=(-metadata title="$title" -metadata artist="$artist" -metadata album="$album" -metadata album_artist="$artist"
            -metadata genre="$genre" -metadata track="$i/$count" -metadata date="$year")
        if [[ -e img/a$a.jpg ]]; then
            ff $(hush 44100 $secs) -i "img/a$a.jpg" -map 0:a -map 1:v $(enc "$ext") -c:v copy -disposition:v attached_pic \
                "${tags[@]}" "$f"
        else
            ff $(hush 44100 $secs) $(enc "$ext") "${tags[@]}" "$f"
        fi
        i=$((i + 1))
    done
done

rm -r img
(cd lib && find . -type f | LC_ALL=C sort | while IFS= read -r f; do md5sum "$f"; done) > manifest.md5
cd /
rm -rf "${out:?}"
mv "$out.part" "$out"
echo "pb-walklib.sh: $out: $(wc -l < "$out/manifest.md5") files, $(du -sk "$out/lib" | cut -f1) kB, manifest md5 $(md5sum < "$out/manifest.md5" | cut -d' ' -f1)"
