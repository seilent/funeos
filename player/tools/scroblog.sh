#!/usr/bin/env bash
set -euo pipefail
here=${1:-$(cd "$(dirname "$0")/.." && pwd)}
bad=$(awk '/(^|[^a-z_])(log_info|log_event|fprintf|printf)\(/ { s = ""; on = 1 }
    on { s = s $0 }
    on && /;[[:space:]]*$/ { t = s; sub(/"([^"\\]|\\.)*"/, "\"\"", t); gsub(/[?:][[:space:]]*"([^"\\]|\\.)*"/, "?", t); if (tolower(t) ~ /secret|token|[^a-z_]sk[^a-z_]|[^a-z_:]key[^a-z_]|apikey|[^a-z_]session[^a-z_]|api_sig|user\.c_str|\.user/) print FILENAME ": " s; on = 0 }' \
    "$here"/app/scrob*.cpp "$here"/net/scrob*.cpp "$here"/link/svclink.cpp "$here"/link/server.cpp \
    "$here"/link/weblink.cpp)
if [[ -n $bad ]]; then
    echo "scroblog.sh: a log line names a scrobble login field:" >&2
    echo "$bad" >&2
    exit 1
fi
