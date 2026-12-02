#!/usr/bin/env bash
set -euo pipefail

[[ $# == 1 ]] || { echo "usage: fwseq.sh VERSION" >&2; exit 2; }
n='(0|[1-9][0-9]{0,2})'
if [[ $1 =~ ^v(0|[1-9][0-9]{0,3})\.$n\.$n(\.([1-9][0-9]{0,2}))?$ ]]; then
    b=$((BASH_REMATCH[1] * 1000000 + BASH_REMATCH[2] * 1000 + BASH_REMATCH[3]))
    if [[ -z ${BASH_REMATCH[4]} ]]; then
        seq=$((b <= 4005 ? b : 1000 * b))
    else
        seq=$((b >= 4006 || (b == 4005 && BASH_REMATCH[5] == 1) ? 1000 * b + BASH_REMATCH[5] : 0))
    fi
    ((seq <= 4294967295)) && { echo "$seq"; exit 0; }
fi
echo 0
