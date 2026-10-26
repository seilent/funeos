#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "release-mirror: $*" >&2
    exit 1
}
[[ $# == 2 && $2 == *:/* ]] || { echo "usage: release-mirror.sh REV HOST:/ABS/DIR" >&2; exit 2; }
rev=$1 host=${2%%:*} dir=${2#*:}
sha=$(git -C "$repo" rev-parse --verify "$rev^{commit}") || die "no commit $rev"
utc=$(git -C "$repo" log -1 --format=%ct "$sha")
tag=$(git -C "$repo" describe --tags --exact-match "$sha" 2> /dev/null || true)
version=${tag:-$(git -C "$repo" describe --tags --always "$sha")}
ssh "$host" "test ! -e '$dir' && mkdir -p '$dir'" || die "$host:$dir exists or cannot be made"
git -C "$repo" archive --format=tar "$sha" | ssh "$host" "tar -x -C '$dir'"
printf 'rev %s\nversion %s\nutc %s\n' "$sha" "$version" "$utc" | ssh "$host" "cat > '$dir/.funeos-release'"
echo "release-mirror: $host:$dir rev $sha version $version utc $utc"
