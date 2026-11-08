#!/usr/bin/env bash
set -euo pipefail

[[ $# == 1 && -f $1 ]] || { echo "usage: hwname.sh FILE" >&2; exit 2; }
find_hw() {
    awk -v first="$1" '
        NF > 1 && $1 ~ /^[0-9]+$/ {
            frame = 1
            for (i = 2; i <= NF; i++)
                if ($i !~ /^[0-9]+$/ && $i !~ /^(<unknown>|[A-Za-z_.$][A-Za-z0-9_.$]*(#[0-9]+)?(:[0-9]+)?)$/)
                    frame = 0
            if (frame)
                next
        }
        !hit && ($0 ~ /^(plug)?hw:[A-Za-z0-9%]/ || $0 ~ /[^A-Za-z0-9_](plug)?hw:[A-Za-z0-9%]/) {
            print
            hit = 1
        }
        END {
            if (first && NR == 0)
                exit 3
            exit !hit
        }
    '
}
rc=0
find_hw 1 < <(strings -d "$1") || rc=$?
if ((rc == 3)); then
    rc=0
    find_hw 0 < <(strings -a "$1") || rc=$?
fi
exit "$rc"
