#!/bin/sh

repo=$(cd "$(dirname "$0")/../.." && pwd)
nostore() {
    echo "mapkeep: $*" >&2
    exit 3
}
conf=$HOME/.config/funeos/maps
store=${FUNEOS_MAPS:-$(head -n 1 "$conf" 2> /dev/null | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')}
[ -n "$store" ] || nostore "no map store: set FUNEOS_MAPS or write the store dir as the first line of $conf"
case $store in
    /*) ;;
    *) nostore "map store $store is not an absolute path (FUNEOS_MAPS or the first line of $conf)" ;;
esac
cap_kb=${FUNEOS_MAPS_CAP_KB:-5242880}
day=86400

say() { echo "mapkeep: $*"; }
quit() {
    say "$*"
    exit 0
}

rank() {
    case $1 in
        rest) echo 1 ;;
        push) echo 2 ;;
        image) echo 3 ;;
        *) echo 0 ;;
    esac
}

lock() {
    [ -w "$store" ] || return 0
    exec 9>> "$store/.lock"
    command -v flock > /dev/null 2>&1 && flock 9
    return 0
}

raise() {
    have=$(cat "$1/class" 2> /dev/null)
    want=$2
    [ "$(rank "$have")" -gt "$(rank "$want")" ] && want=$have
    echo "$want" > "$1/class.$$" && mv -f "$1/class.$$" "$1/class"
}

build_file() {
    v=$(grep -aoE 'FUNEOS_VERSION [[:graph:]]+' "$1/funeos" 2> /dev/null | head -n 1 | cut -d' ' -f2)
    g=$(git -C "$repo" describe --tags --always --dirty 2> /dev/null)
    echo "version ${v:-unknown}"
    echo "describe ${g:-unknown}"
    echo "date $(date -u +%Y-%m-%dT%H:%M:%SZ)"
}

prune() {
    now=$(date +%s)
    for x in "$store"/*/; do
        x=${x%/}
        [ -f "$x/class" ] || continue
        age=$((now - $(stat -c %Y "$x/class")))
        case $(cat "$x/class") in
            rest) [ $age -gt $((3 * day)) ] && rm -rf "${x:?}" ;;
            push) [ $age -gt $((30 * day)) ] && rm -rf "${x:?}" ;;
        esac
    done
    find "$store" -mindepth 1 -maxdepth 1 -name '.tmp.*' -mmin +1440 -exec rm -rf {} + 2> /dev/null
    while [ "$(du -sk --exclude="kernel-*" "$store" | cut -f1)" -gt "$cap_kb" ]; do
        v=
        for x in "$store"/*/; do
            x=${x%/}
            [ -f "$x/class" ] && [ "$x" != "$1" ] || continue
            echo "$(rank "$(cat "$x/class")") $(stat -c %Y "$x/class") $x"
        done > "$store/.order.$$"
        v=$(sort -n -k1,1 -k2,2 "$store/.order.$$" | head -n 1 | cut -d' ' -f3-)
        rm -f "$store/.order.$$"
        [ -n "$v" ] || break
        say "cap ${cap_kb} kB, removed $(cat "$v/class") key ${v##*/}"
        rm -rf "${v:?}"
    done
}

other_maps() {
    for m in "$1"/funeos-*.map; do
        [ -f "$m" ] || continue
        xz -T1 -c "$m" > "$2/${m##*/}.xz" || return 1
    done
}

keep() {
    case $1 in
        rest | push | image) ;;
        *) quit "class $1, want rest, push or image" ;;
    esac
    out=$2
    [ -f "$out/funeos" ] || quit "no $out/funeos, nothing kept"
    [ -f "$out/funeos.map" ] || quit "no $out/funeos.map, nothing kept"
    gl=$out
    [ -f "$out/funeos-gl" ] || [ ! -f "${out%/*}/a32g/funeos-gl" ] || gl=${out%/*}/a32g
    md5=$(md5sum < "$out/funeos" | cut -c1-32)
    mkdir -p "$store" || nostore "store $store not made"
    k=$store/$md5
    if [ ! -d "$k" ]; then
        t=$store/.tmp.$md5.$$
        rm -rf "${t:?}"
        if mkdir "$t" && xz -T1 -c "$out/funeos.map" > "$t/funeos.map.xz" &&
            { [ ! -f "$gl/funeos-gl" ] || cp "$gl/funeos-gl" "$t/funeos-gl"; } &&
            other_maps "$out" "$t" && { [ "$gl" = "$out" ] || other_maps "$gl" "$t"; } &&
            build_file "$out" > "$t/build" && echo "$1" > "$t/class"; then
            mv -T "$t" "$k" 2> /dev/null || rm -rf "${t:?}"
        else
            rm -rf "${t:?}"
            nostore "$md5 not written to $store"
        fi
    fi
    [ -d "$k" ] || nostore "$md5 not in $store"
    lock
    raise "$k" "$1"
    prune "$k"
    say "$md5 $(cat "$k/class") in $store"
}

promote() {
    [ "$1" = image ] || quit "--promote $1, want image"
    case $2 in
        '' | *[!0-9a-f]*) quit "md5 [$2], want 32 hex digits" ;;
    esac
    [ ${#2} = 32 ] || quit "md5 [$2], want 32 hex digits"
    [ -d "$store/$2" ] || quit "no key $2 in $store, the map of that binary is gone"
    lock
    raise "$store/$2" image
    say "$2 image in $store"
}

kernel() {
    [ -f "$1" ] || nostore "no kernel $1"
    mkdir -p "$store" || nostore "store $store not made"
    id=$(python3 -I "$repo/kernel/ktext.py" id "$1") || nostore "no build id in $1"
    case $id in
        '' | *[!0-9a-f]*) nostore "build id [$id] of $1" ;;
    esac
    k=$store/kernel-$id
    [ ! -d "$k" ] || xz -t "$k/vmlinux.xz" 2> /dev/null || rm -rf "${k:?}"
    if [ ! -d "$k" ]; then
        t=$store/.tmp.kernel-$id.$$
        rm -rf "${t:?}"
        if mkdir "$t" && xz -T1 -c "$1" > "$t/vmlinux.xz" && echo "version ${2:-unknown}" > "$t/build"; then
            mv -T "$t" "$k" 2> /dev/null || rm -rf "${t:?}"
        else
            rm -rf "${t:?}"
            nostore "kernel $id not written to $store"
        fi
    fi
    [ -f "$k/vmlinux.xz" ] || nostore "kernel $id not in $store"
    grep -q -x -F "version ${2:-unknown}" "$k/build" || echo "version ${2:-unknown}" >> "$k/build"
    say "kernel $id in $store"
}

case ${1:-} in
    --class) keep "${2:-}" "${3:-}" ;;
    --promote) promote "${2:-}" "${3:-}" ;;
    --kernel) kernel "${2:-}" "${3:-}" ;;
    --store)
        mkdir -p "$store" || nostore "store $store not made"
        p=$store/.tmp.probe.$$
        { mkdir "$p" && rmdir "$p"; } 2> /dev/null || nostore "store $store is not writable"
        echo "$store"
        ;;
    *) quit "usage: mapkeep.sh --class rest|push|image <out dir> | --promote image <md5> | --kernel <vmlinux> [version] | --store" ;;
esac
exit 0
