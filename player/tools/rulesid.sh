#!/usr/bin/env bash
set -euo pipefail

[[ $# == 1 ]] || { echo "usage: rulesid.sh PLAYER_DIR" >&2; exit 2; }
lib=$1/lib
[[ -d $lib ]] || { echo "rulesid.sh: no $lib" >&2; exit 2; }
in=(
    cue.cpp cue.h index.cpp index.h kana.h library.cpp library.h lrc.h m3u.cpp m3u.h ogg.cpp ogg.h playlists.cpp
    playlists.h scan.cpp scan.h section.cpp section.h tags.cpp tags.h treefs.h treepass.h util.cpp util.h
)
out=(
    arena.cpp arena.h art.cpp art.h artkeys.h artstore.cpp artstore.h bootlogo.cpp bootlogo.h cardlog.cpp cardlog.h cards.cpp
    cards.h folders.cpp folders.h hold.h jmemarena.c jpegio.h lrc.cpp lrcstore.cpp lrcstore.h md5.h persist.cpp persist.h
    playlog.cpp playlog.h remote.cpp remote.h render.cpp render.h rules.cpp search.cpp search.h sizeword.h svcplay.cpp
    svcplay.h watch.cpp watch.h
)
declare -A on
for f in "${in[@]}"; do on[$f]=in; done
for f in "${out[@]}"; do
    [[ -z ${on[$f]:-} ]] || { echo "rulesid.sh: lib/$f is on both lists" >&2; exit 1; }
    on[$f]=out
done
while IFS= read -r -d '' p; do
    f=${p#"$lib/"}
    [[ -n ${on[$f]:-} ]] || { echo "rulesid.sh: lib/$f is on neither list in tools/rulesid.sh" >&2; exit 1; }
done < <(find "$lib" -type f -print0)
for f in "${in[@]}" "${out[@]}"; do
    [[ -f $lib/$f ]] || { echo "rulesid.sh: lib/$f is listed but missing" >&2; exit 1; }
done
(cd "$lib" && md5sum "${in[@]}") | md5sum | cut -c1-16
