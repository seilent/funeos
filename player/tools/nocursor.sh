#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

(($# >= 1)) || { echo "usage: nocursor.sh PLAYER_DIR [DIR ...]" >&2; exit 2; }
for d in "$@"; do
    [[ -d $d ]] || { echo "nocursor.sh: $d is not a dir" >&2; exit 2; }
done
top=$(cd "$1" && pwd)
base=$(dirname "$top")
dirs=()
for d in "$@"; do
    dirs+=("$(cd "$d" && pwd)")
done
names=(DRM_IOCTL_MODE_CURSOR DRM_IOCTL_MODE_CURSOR2 drm_mode_cursor drmModeSetCursor drmModeMoveCursor
    DRM_PLANE_TYPE_CURSOR DRM_IOCTL_MODE_SETPLANE DRM_IOCTL_MODE_ATOMIC DRM_IOCTL_SET_CLIENT_CAP DRM_CLIENT_CAP_
    wl_seat_get_pointer wl_pointer_set_cursor 0xC01C64A3 0xC02464BB)
declare -A skip
pats=()
for n in "${names[@]}"; do
    pats+=(-e "$n")
done
skip[$top/tools/nocursor.sh]=1
skip[$top/tests/nocursor.sh]=1
skip[$top/tests/nocursor.h]=1
files=()
while IFS= read -r -d '' f; do
    [[ -n ${skip[$f]:-} ]] || files+=("$f")
done < <(find "${dirs[@]}" \( -name out -o -name 'out-*' -o -name work -o -name cache -o -name .git \) -prune -o \
    -type f \( -name '*.c' -o -name '*.cpp' -o -name '*.h' -o -name '*.S' -o -name '*.sh' -o -name '*.py' \) -print0)
((${#files[@]})) || exit 0
t=$(mktemp "${TMPDIR:-/tmp}/nocursor.XXXXXX")
trap 'rm -f "${t:?}"' EXIT
rc=0
grep -aHniFZ "${pats[@]}" -- "${files[@]}" > "$t" || rc=$?
((rc <= 1)) || { echo "nocursor.sh: grep failed" >&2; exit 2; }
fail=0
while IFS= read -r -d '' f && IFS= read -r rest; do
    line=${rest%%:*}
    text=${rest#*:}
    for n in "${names[@]}"; do
        [[ ${text^^} != *"${n^^}"* ]] || { echo "nocursor.sh: ${f#"$base"/}:$line $n" >&2; fail=1; }
    done
done < "$t"
exit "$fail"
