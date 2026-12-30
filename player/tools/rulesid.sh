#!/usr/bin/env bash
set -euo pipefail

usage() { echo "usage: rulesid.sh PLAYER_DIR [art]" >&2; exit 2; }
[[ $# == 1 || ($# == 2 && $2 == art) ]] || usage
lib=$1/lib
[[ -d $lib ]] || { echo "rulesid.sh: no $lib" >&2; exit 2; }
for list in rules.txt artrules.txt; do
    [[ -f $lib/$list ]] || { echo "rulesid.sh: no lib/$list" >&2; exit 1; }
    n=0
    while IFS= read -r f || [[ -n $f ]]; do
        n=$((n + 1))
        [[ -n $f ]] || { echo "rulesid.sh: lib/$list line $n is empty" >&2; exit 1; }
    done < "$lib/$list"
done
mapfile -t in < "$lib/rules.txt"
mapfile -t art < "$lib/artrules.txt"
((${#in[@]})) || { echo "rulesid.sh: lib/rules.txt is empty" >&2; exit 1; }
((${#art[@]})) || { echo "rulesid.sh: lib/artrules.txt is empty" >&2; exit 1; }
out=(
    arena.cpp arena.h art.cpp art.h artfs.cpp artfs.h artkeys.h artrules.txt artstore.cpp artstore.h bootlogo.cpp
    bootlogo.h cardlog.cpp cardlog.h cards.cpp cards.h chglog.cpp chglog.h feedlist.cpp feedlist.h fetchtab.cpp
    fetchtab.h fileframe.h folders.cpp folders.h
    hex.h hidden.h hold.h ident.cpp ident.h inflate.cpp inflate.h instwords.h jmemarena.c jpegio.h
    listenlog.cpp listenlog.h listensum.cpp listensum.h logseam.h lrc.cpp lrc.h
    lrcform.cpp lrcform.h
    lrcstore.cpp lrcstore.h lyricfind.h md5.h memres.cpp memres.h nwa.h nwaset.h persist.cpp persist.h playlog.cpp
    playlog.h
    remote.cpp remote.h render.cpp render.h rkboot.h rksha1.h rules.cpp rules.txt seal.cpp seal.h search.cpp search.h
    shelf.cpp shelf.h sizeword.h stations.cpp stations.h svcplay.cpp svcplay.h tagfind.h tagjob.cpp tagjob.h updview.h
    arttake.cpp arttake.h taken.cpp taken.h took.h tagsave.cpp tagsave.h tagwrite.cpp tagwrite.h thumbs.h tz.cpp tz.h tzdata.h updrec.h upt.h
    uptdata.cpp uptdata.h watch.cpp watch.h
)
declare -A on
for f in "${in[@]}"; do on[$f]=in; done
for f in "${out[@]}"; do
    [[ -z ${on[$f]:-} ]] || { echo "rulesid.sh: lib/$f is on both lists" >&2; exit 1; }
    on[$f]=out
done
while IFS= read -r -d '' p; do
    f=${p#"$lib/"}
    [[ -n ${on[$f]:-} ]] ||
        { echo "rulesid.sh: lib/$f is on neither lib/rules.txt nor the out list of tools/rulesid.sh" >&2; exit 1; }
done < <(find "$lib" -type f -print0)
for f in "${in[@]}" "${out[@]}"; do
    [[ -f $lib/$f ]] || { echo "rulesid.sh: lib/$f is listed but missing" >&2; exit 1; }
done
for f in "${art[@]}"; do
    [[ -f $lib/$f ]] || { echo "rulesid.sh: lib/$f is in lib/artrules.txt but missing" >&2; exit 1; }
done
if [[ $# == 2 ]]; then
    (cd "$lib" && md5sum "${art[@]}") | md5sum | cut -c1-16
else
    (cd "$lib" && md5sum "${in[@]}") | md5sum | cut -c1-16
fi
