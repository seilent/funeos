#!/usr/bin/env bash
set -euo pipefail

(($# == 2)) || { echo "usage: photofix.sh OUT_DIR CACHE_DIR" >&2; exit 2; }
out=$1 cache=$2
for t in magick jpegtran cjpeg python3; do
    command -v "$t" > /dev/null || { echo "photofix.sh: needs $t" >&2; exit 1; }
done

photos=(
    "as11-40-5903 e34e716f1dd66040e9fd89454f3a390b11ecd9619321b963b0b7631dffe32021"
    "as15-88-11866 4e1aa41d370f03679c5fea06e3bd4a31bf8e847dd64260cb6c35a0f5394b0939"
    "PIA23122 e50893809e50b57196c88ae7da7ae1fbce1e13306806cd62efe029b5061d93f0"
)
mkdir -p "$cache/photos"
for p in "${photos[@]}"; do
    read -r id sha <<< "$p"
    dst=$cache/photos/$id.jpg
    if [[ -f $dst ]] && echo "$sha  $dst" | sha256sum -c --status; then
        continue
    fi
    url=https://images-assets.nasa.gov/image/$id/$id~orig.jpg
    curl -sSfL --http1.1 --retry 4 --retry-all-errors -o "$dst.part" "$url" ||
        { echo "photofix.sh: download failed for $url" >&2; exit 1; }
    echo "$sha  $dst.part" | sha256sum -c --status || { echo "photofix.sh: sha256 mismatch for $url" >&2; exit 1; }
    mv "$dst.part" "$dst"
done
a=$cache/photos/as11-40-5903.jpg
b=$cache/photos/as15-88-11866.jpg
c=$cache/photos/PIA23122.jpg

rm -rf "${out:?}.part"
mkdir -p "$out.part"
o=$out.part

fit() {
    local src=$1 geo=$2 max=$3 dst=$4 q
    for q in 95 92 90 88 85 82 80 75 70 65 60 55 50 45 40 35 30; do
        magick "$src" -strip -resize "$geo" -sampling-factor 4:2:0 -interlace none -quality "$q" "$dst"
        (($(stat -c %s "$dst") <= max)) && return 0
    done
    echo "photofix.sh: $dst does not fit $max bytes" >&2
    exit 1
}

fit "$a" 2600x2600 1048576 "$o/p1m.jpg"
fit "$a" 3800x3800 2097152 "$o/p2m.jpg"
cp "$b" "$o/p4m.jpg"
fit "$c" '8192x4608!' 4194304 "$o/side8192.jpg"
magick "$c" -strip -resize 8192x -gravity center -crop 8192x800+0+0 +repage -sampling-factor 4:2:0 -interlace none \
    -quality 85 "$o/pano.jpg"
magick "$a" -strip -resize x4000 -gravity center -crop 1200x3000+0+0 +repage -sampling-factor 4:2:0 -interlace none \
    -quality 90 "$o/tall.jpg"
magick "$a" -strip -resize '1x8192!' -interlace none -quality 90 "$o/d1x8192.jpg"
magick "$a" -strip -resize '8192x1!' -interlace none -quality 90 "$o/d8192x1.jpg"
magick "$a" -strip -resize '1x1!' -interlace none -quality 90 "$o/d1x1.jpg"
magick "$a" -strip -resize '240x320!' -sampling-factor 4:2:0 -interlace none -quality 90 "$o/small.jpg"
magick "$a" -strip -resize 800x800 -sampling-factor 1x1 -interlace none -quality 90 "$o/s444.jpg"
magick "$a" -strip -resize 800x800 -colorspace Gray -interlace none -quality 90 "$o/gray.jpg"
magick "$a" -strip -resize 800x800 "$o/rgb.ppm"
cjpeg -rgb -quality 90 -outfile "$o/rgb.jpg" "$o/rgb.ppm"
rm -f "$o/rgb.ppm"
magick "$a" -strip -resize 800x800 -sampling-factor 4:2:0 -interlace none -quality 90 "$o/base.jpg"
jpegtran -progressive -outfile "$o/prog.jpg" "$o/base.jpg"
jpegtran -arithmetic -outfile "$o/arith.jpg" "$o/base.jpg"
printf '0;\n1;\n2;\n' > "$o/scans.txt"
jpegtran -scans "$o/scans.txt" -outfile "$o/scans3.jpg" "$o/base.jpg"
rm -f "$o/scans.txt"
magick "$a" -strip -resize 800x800 -colorspace CMYK -quality 90 "$o/cmyk.jpg"
magick "$a" -strip -resize 800x800 "$o/s4x4.ppm"
printf '0;\n1;\n2;\n' > "$o/scans.txt"
cjpeg -sample 4x4 -scans "$o/scans.txt" -quality 90 -outfile "$o/s4x4.jpg" "$o/s4x4.ppm"
rm -f "$o/s4x4.ppm" "$o/scans.txt"
magick -size '8193x16' xc:gray50 -quality 90 "$o/over.jpg"
head -c "$(($(stat -c %s "$o/p1m.jpg") * 6 / 10))" "$o/p1m.jpg" > "$o/trunc.jpg"
magick -seed 27 -size 4000x4000 xc:gray +noise Random -sampling-factor 4:4:4 -interlace JPEG -quality 100 "$o/progbig.jpg"

python3 - "$o" <<'PY'
import struct, sys
o = sys.argv[1]
base = open(f"{o}/base.jpg", "rb").read()

def sof(data):
    i = 2
    while i < len(data):
        m = data[i + 1]
        n = struct.unpack(">H", data[i + 2:i + 4])[0]
        if m in (0xC0, 0xC1, 0xC2, 0xC3):
            return i
        i += 2 + n
    raise SystemExit("photofix.sh: no SOF")

def patched(name, at, val):
    d = bytearray(base)
    d[at] = val
    open(f"{o}/{name}", "wb").write(bytes(d))

s = sof(base)
patched("sof1.jpg", s + 1, 0xC1)
patched("sof3.jpg", s + 1, 0xC3)
patched("p12.jpg", s + 4, 12)

exif = b"Exif\0\0" + b"II*\0" + struct.pack("<I", 8) + struct.pack("<H", 1) + struct.pack("<HHII", 0x0112, 3, 1, 6) + \
    struct.pack("<I", 0)
seg = b"\xff\xe1" + struct.pack(">H", len(exif) + 2) + exif
open(f"{o}/exif6.jpg", "wb").write(base[:2] + seg + base[2:])

cmyk = bytearray(open(f"{o}/cmyk.jpg", "rb").read())
i = cmyk.find(b"Adobe")
if i < 0:
    raise SystemExit("photofix.sh: no Adobe segment in cmyk.jpg")
cmyk[i + 11] = 0
open(f"{o}/cmyk.jpg", "wb").write(bytes(cmyk))
cmyk[i + 11] = 2
open(f"{o}/ycck.jpg", "wb").write(bytes(cmyk))
PY

crop() {
    awk -v iw="$1" -v ih="$2" -v w="$3" -v h="$4" -v fx="$5" -v fy="$6" 'BEGIN {
        cw = iw; ch = ih
        if (iw * h > ih * w) { cw = int((ih * w + int(h / 2)) / h); if (cw < 1) cw = 1 }
        else { ch = int((iw * h + int(w / 2)) / w); if (ch < 1) ch = 1 }
        cx = fx == "none" ? iw / 2 : fx * iw / 1000
        cy = fy == "none" ? ih / 3 : fy * ih / 1000
        x = cx - cw / 2; y = cy - ch / 2
        x = x < 0 ? int(x - 0.5) : int(x + 0.5); y = y < 0 ? int(y - 0.5) : int(y + 0.5)
        if (x > iw - cw) x = iw - cw; if (x < 0) x = 0
        if (y > ih - ch) y = ih - ch; if (y < 0) y = 0
        printf "%dx%d+%d+%d\n", cw, ch, x, y }'
}

: > "$o/cases.txt"
ref() {
    local src=$1 w=$2 h=$3 fx=$4 fy=$5 iw ih geo filt name
    read -r iw ih <<< "$(magick identify -format '%w %h' "$o/$src")"
    geo=$(crop "$iw" "$ih" "$w" "$h" "$fx" "$fy")
    filt=Box
    ((${geo%%x*} < w)) && filt=Triangle
    name=ref-${src%.jpg}-${w}x$h-$fx-$fy.ppm
    magick "$o/$src" -crop "$geo" +repage -filter "$filt" -resize "${w}x$h!" "$o/$name"
    echo "$src $w $h $fx $fy $name" >> "$o/cases.txt"
}

for src in p1m.jpg p2m.jpg p4m.jpg side8192.jpg pano.jpg; do
    for size in "240 320" "480 800"; do
        ref "$src" $size none none
    done
done
for f in "0 none" "1000 none" "none 0" "none 1000" "0 0" "1000 1000"; do
    ref p4m.jpg 240 320 $f
    ref pano.jpg 480 800 $f
    ref tall.jpg 240 320 $f
done
for src in p4m.jpg pano.jpg; do
    for size in "240 320" "480 800"; do
        for x in 0 500 1000; do
            ref "$src" $size $x 500
        done
    done
done
ref tall.jpg 240 320 none none
ref tall.jpg 480 800 none none
ref tall.jpg 240 320 none 500
ref tall.jpg 240 320 0 500
ref small.jpg 480 800 none none
for src in s444.jpg gray.jpg rgb.jpg sof1.jpg; do
    ref "$src" 240 320 none none
done

mv "$o" "$out.new"
rm -rf "${out:?}"
mv "$out.new" "$out"
echo "photofix.sh: $(ls "$out" | wc -l) files in $out"
