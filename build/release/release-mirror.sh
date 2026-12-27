#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
die() {
    echo "release-mirror: $*" >&2
    exit 1
}
[[ ($# == 2 || $# == 3) && $2 == *:/* && ${3-v1 r1} =~ ^[a-z0-9]+(\ [a-z0-9]+)+$ ]] ||
    { echo "usage: release-mirror.sh REV HOST:/ABS/DIR ['BOARD BOARD...']" >&2; exit 2; }
rev=$1 host=${2%%:*} dir=${2#*:} board=${3:-}
sha=$(git -C "$repo" rev-parse --verify "$rev^{commit}") || die "no commit $rev"
utc=$(git -C "$repo" log -1 --format=%ct "$sha")
if [[ $rev =~ ^refs/board/([a-z0-9]+)/([^/]+)$ ]]; then
    [[ -z $board ]] || die "$rev names its board"
    board=${BASH_REMATCH[1]} version=${BASH_REMATCH[2]}
    git -C "$repo" rev-parse --verify -q "refs/tags/$version" > /dev/null || die "$rev names $version, which has no tag"
    seq=$("$repo/build/sign/fwseq.sh" "$version") && [[ $seq =~ ^[0-9]+$ && $seq != 0 ]] ||
        die "$rev names $version, which fwseq.sh gives no seq"
else
    tag=$(git -C "$repo" describe --tags --exact-match "$sha" 2> /dev/null || true)
    version=${tag:-$(git -C "$repo" describe --tags --always "$sha")}
fi
ssh "$host" "test ! -e '$dir' && mkdir -p '$dir'" || die "$host:$dir exists or cannot be made"
git -C "$repo" archive --format=tar "$sha" | ssh "$host" "tar -x -C '$dir'"
{
    printf 'rev %s\nversion %s\n' "$sha" "$version"
    [[ -z $board ]] || printf 'board %s\n' "$board"
    printf 'utc %s\n' "$utc"
} | ssh "$host" "cat > '$dir/.funeos-release'"
echo "release-mirror: $host:$dir rev $sha version $version${board:+ board $board} utc $utc"
