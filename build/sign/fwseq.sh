#!/usr/bin/env bash
set -euo pipefail

[[ $# == 1 ]] || { echo "usage: fwseq.sh VERSION" >&2; exit 2; }
n='(0|[1-9][0-9]{0,2})'
if [[ $1 =~ ^v(0|[1-9][0-9]{0,3})\.$n\.$n$ ]]; then
    seq=$((BASH_REMATCH[1] * 1000000 + BASH_REMATCH[2] * 1000 + BASH_REMATCH[3]))
    ((seq <= 4294967295)) && { echo "$seq"; exit 0; }
fi
echo 0
