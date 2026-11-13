#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

(($# == 1)) || { echo "usage: npsites.sh PLAYER_DIR" >&2; exit 2; }
[[ -d $1/ui ]] || { echo "npsites.sh: $1/ui is not a dir" >&2; exit 2; }
ui=$(cd "$1/ui" && pwd)
for f in nowplaying.h nowplaying.cpp; do
    [[ -f $ui/$f ]] || { echo "npsites.sh: no ui/$f" >&2; exit 2; }
done
fail=0
awk '
    FNR == 1 { inside = 0 }
    /^    (void (mark|unmark|put_marks)|MarkKeep hold_marks)\(/ { inside = 1 }
    inside && /^    }$/ { inside = 0; next }
    !inside && (/(^|[^A-Za-z0-9_])dirty_[ \t]*[|&]?=([^=]|$)/ || /(exchange|swap)\([ \t]*dirty_[ \t]*[,)]/) &&
        $0 != "    bool dirty_ = true;" {
        n = split(FILENAME, p, "/")
        printf "npsites.sh: ui/%s:%d dirty_ set outside mark\n", p[n], FNR
        bad = 1
    }
    END { exit bad }
' "$ui/nowplaying.h" "$ui/nowplaying.cpp" >&2 || fail=1
files=()
for f in "$ui"/*.cpp "$ui"/*.h; do
    case ${f##*/} in
    backend.h | glbackend.h | bootlogo.cpp) ;;
    *) files+=("$f") ;;
    esac
done
awk '
    /(^|[^A-Za-z0-9_.>])full_redraw\([ \t]*\)/ || /(^|[^A-Za-z0-9_])np_(\.|->)invalidate\([ \t]*\)/ ||
        /(^|[^A-Za-z0-9_])np\(\)\.invalidate\([ \t]*\)/ {
        n = split(FILENAME, p, "/")
        printf "npsites.sh: ui/%s:%d no site id\n", p[n], FNR
        bad = 1
    }
    END { exit bad }
' "${files[@]}" >&2 || fail=1
exit "$fail"
