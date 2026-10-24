#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
[[ ${1:-} == ap80 || ${1:-} == v1 || ${1:-} == r1 || ${1:-} == a105 ]] && [[ ${2:-vfat} == vfat || ${2:-} == group ]] ||
    { echo "usage: vfatopts.sh ap80|v1|r1|a105 [vfat|group]" >&2; exit 2; }
if [[ ${2:-vfat} == group ]]; then
    grep -q '^constexpr const char\* kCardGroup = "' "$repo/player/board/$1.h" ||
        { echo "vfatopts: no kCardGroup in player/board/$1.h" >&2; exit 1; }
    sed -n 's/^constexpr const char\* kCardGroup = "\(.*\)";$/\1/p' "$repo/player/board/$1.h"
    exit 0
fi
o=$(sed -n 's/^constexpr const char\* kVfatData = "\(.*\)";$/\1/p' "$repo/player/board/$1.h")
[[ -n $o ]] || { echo "vfatopts: no kVfatData in player/board/$1.h" >&2; exit 1; }
echo "$o"
