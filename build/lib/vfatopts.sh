#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
[[ ${1:-} =~ ^[a-z0-9]+$ ]] && [[ ${2:-vfat} == vfat || ${2:-} == group ]] ||
    { echo "usage: vfatopts.sh BOARD [vfat|group]" >&2; exit 2; }
"$repo/build/lib/facts.sh" "$1" >&2
if [[ ${2:-vfat} == group ]]; then
    "$repo/build/lib/trait.sh" "$1" kCardGroup || { echo "vfatopts: no kCardGroup for $1" >&2; exit 1; }
    exit 0
fi
o=$("$repo/build/lib/trait.sh" "$1" kVfatData) && [[ -n $o ]] || { echo "vfatopts: no kVfatData for $1" >&2; exit 1; }
echo "$o"
