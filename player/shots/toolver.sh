#!/usr/bin/env bash
set -uo pipefail
export LC_ALL=C

for t in "magick -version" "ffmpeg -version" "jpegtran -version" "cc --version" "gcc --version" "g++ --version" \
    "python3 --version" "mcopy --version" "mkfs.fat" "fsck.fat"; do
    read -r -a a <<< "$t"
    p=$(command -v "${a[0]}") || { echo "${a[0]} none"; continue; }
    v=
    ((${#a[@]} > 1)) && v=$(timeout 10 "${a[@]}" < /dev/null 2>&1 | head -n 1)
    echo "${a[0]} $(md5sum < "$p" | cut -c1-32) $v"
done
