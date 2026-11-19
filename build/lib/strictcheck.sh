#!/usr/bin/env bash
set -uo pipefail
export LC_ALL=C

(($# >= 2)) || { echo "usage: strictcheck.sh ROOT|FILE REMOTE_SW [CONTROL...]" >&2; exit 2; }
root=$1 sw=$2
shift 2
files=("$root"/module_driver/*.ko)
[[ ! -f $root ]] || files=("$root")
bad=0
for c in "$@"; do
    hit=0
    for k in "${files[@]}"; do
        [[ -f $k ]] && strings -a "$k" | awk -v c="$c" '$0 == c {n = 1} END {exit !n}' && { hit=1; break; }
    done
    ((hit)) || { echo "strictcheck: nothing in $root holds the mixer control $c" >&2; bad=1; }
done
if [[ -n $sw ]]; then
    [[ -f $root/module_driver/sa_earpods_adc.ko && -f $root/module_driver/sa_earpods_adc.sh ]] ||
        { echo "strictcheck: remote switch $sw with no module_driver/sa_earpods_adc.ko and its loader" >&2; bad=1; }
    awk '$1 == "boot" && $2 == "sa_earpods_adc.sh" {n = 1} END {exit !n}' "$root/etc/funeos/modules.order" 2> /dev/null ||
        { echo "strictcheck: remote switch $sw with no boot sa_earpods_adc.sh row in etc/funeos/modules.order" >&2; bad=1; }
fi
exit "$bad"
