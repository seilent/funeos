#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
[[ ${1:-} == ap80 || ${1:-} == v1 || ${1:-} == r1 ]] || { echo "usage: vfatopts.sh ap80|v1|r1" >&2; exit 2; }
o=$(sed -n 's/^constexpr const char\* kVfatData = "\(.*\)";$/\1/p' "$repo/player/board/$1.h")
[[ -n $o ]] || { echo "vfatopts: no kVfatData in player/board/$1.h" >&2; exit 1; }
echo "$o"
