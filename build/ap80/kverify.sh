#!/usr/bin/env bash
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${FUNEOS_WORK:-$repo/work}
image=funeos-fw:$(cat "$repo/build/lib/container/Containerfile" "$repo/build/lib/container/ubi-requirements.txt" "$repo/build/lib/container/sortdir.c" | sha256sum | cut -c1-12)
out=$work/kverify
cid=$work/kverify.cid
state=/tmp/funeos-kverify.state
pm=(podman)
read -r -a sglob <<< "${FUNEOS_PODMAN_SUDO:-}"
spm=(sudo -n podman "${sglob[@]}")
read -r -a ctr <<< "${FUNEOS_PODMAN_RUN:-}"
if [[ -n ${FUNEOS_PODMAN_ROOT:-} ]]; then
    pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
    spm+=(--root "$FUNEOS_PODMAN_ROOT/root" --runroot "$FUNEOS_PODMAN_ROOT/root-run")
fi
owned='^(nandsim|ubifs|ubi|mtd|nand|nandcore|nand_ecc|nand_bch|bch|mtd_blkdevs|mtdblock)$'

die() {
    echo "kverify: $*" >&2
    exit 1
}

unload() {
    local pass m new
    if [[ -f $1 ]]; then
        "${spm[@]}" rm -f -t 0 --cidfile "$1" > /dev/null 2>&1 || true
        sudo -n rm -f "$1"
    fi
    for pass in 1 2 3 4; do
        new=$(comm -13 <(echo "$2") <(ls /sys/module) | grep -E "$owned" || true)
        [[ -n $new ]] || break
        for m in ubifs ubi nandsim nand nandcore bch mtd $new; do
            grep -qx "$m" <<< "$new" || continue
            [[ -e /sys/module/$m ]] && sudo -n rmmod "$m" 2>/dev/null || true
        done
    done
    new=$(comm -13 <(echo "$2") <(ls /sys/module) | grep -E "$owned" || true)
    [[ -z $new ]] || { echo "kverify: modules still loaded: $(echo $new)" >&2; return 1; }
}

exec 9>> /tmp/funeos-kverify.lock
flock -n 9 || die "another kverify is running"
if [[ -f $state ]]; then
    echo "kverify: removing what the kverify of $(head -n 1 "$state") left" >&2
    unload "$(head -n 1 "$state")" "$(tail -n +2 "$state")" || die "cannot remove it, see $state"
    rm -f "$state"
fi
for m in nandsim ubi ubifs; do
    [[ ! -e /sys/module/$m ]] || die "$m already loaded or built in, refusing to touch it"
done
before=$(ls /sys/module)
printf '%s\n%s\n' "$cid" "$before" > "$state"

cleanup() {
    trap '' TERM INT HUP
    unload "$cid" "$before" && rm -f "$state"
    if [[ -d $out ]]; then
        sudo -n chown -R "$(id -u):$(id -g)" "$out"
    fi
    "${spm[@]}" rmi -f "$image" > /dev/null 2>&1 || true
}
trap cleanup EXIT
trap 'exit 143' TERM INT HUP

staged=$(sed -n 's/^sources=(\(.*\))$/\1/p' "$repo/build/ap80/fw.sh" | tr ' ' '\n' | cut -d: -f1 | LC_ALL=C sort -u)
[[ -n $staged ]] || die "no source table in build/ap80/fw.sh"
for v in $staged; do
    [[ -d $work/overlay/$v ]] || die "no staged overlay $work/overlay/$v, run fw.sh all"
done
sudo -n modprobe nandsim first_id_byte=0x20 second_id_byte=0xaa third_id_byte=0x00 fourth_id_byte=0x15
mtd=$(awk -F: '/NAND simulator/ {sub("mtd", "", $1); print $1}' /proc/mtd)
[[ -n $mtd ]] || die "nandsim mtd not found"
sudo -n modprobe ubi
sudo -n modprobe ubifs

variants=(stock $staged)
specs=(orig=/work/stock/iso/SYSTEM.UBI)
for v in "${variants[@]}"; do
    [[ -f $work/stock/$v.overlay ]] || die "no pack manifest for $v, run fw.sh all first"
    specs+=("$v=/work/stock/iso-$v/system.ubi")
done

"${pm[@]}" save "$image" | "${spm[@]}" load -q > /dev/null
sudo -n rm -rf "$out" "$cid"
"${spm[@]}" run --rm "${ctr[@]}" --cidfile "$cid" --privileged -v /dev:/dev -v /run/udev:/run/udev:ro -v "$repo:/src:ro" -v "$work:/work" "$image" \
    bash /src/build/ap80/kverify-in.sh "$mtd" /work/kverify "${specs[@]}"
sudo -n chown -R "$(id -u):$(id -g)" "$out"

lines() {
    { diff "$1" "$2" || true; } | { grep -E '^[<>]' || true; }
}

fail=0
for v in "${variants[@]}"; do
    manifest=$work/stock/$v.overlay
    deleted=$work/stock/$v.deleted
    [[ -f $deleted ]] || die "no delete manifest for $v, run fw.sh all first"
    awk '{print $1}' "$manifest" "$deleted" > "$out/$v.files"
    while IFS= read -r p; do
        d=$p
        while [[ $d != . ]]; do
            d=$(dirname "$d")
            echo "$d"
        done
    done < "$out/$v.files" | LC_ALL=C sort -u > "$out/$v.parents"

    owner="1001 1001"
    [[ $v != player ]] || owner="0 0"
    mask() {
        awk -F'\t' -v OFS='\t' -v owner="${2:-}" 'FILENAME == ARGV[1] {p[$0] = 1; next} owner != "" {split(owner, o, " "); $4 = o[1]; $5 = o[2]} ($1 in p) {$6 = "*"; $7 = "*"} {print}' "$out/$v.parents" "$1"
    }
    unexpected() {
        lines "$1" "$2" | awk -v col="$3" '
            FILENAME == ARGV[1] {f[$0] = 1; next}
            {line = substr($0, 3); split(line, a, col == "sha" ? " " : "\t"); path = col == "sha" ? a[2] : a[1]}
            !(path in f) {print}' "$out/$v.files" -
    }

    bad=$(
        unexpected <(mask "$out/orig.list" "$owner") <(mask "$out/$v.list") list
        unexpected "$out/orig.sha" "$out/$v.sha" sha
        lines "$out/orig.links" "$out/$v.links"
        lines "$out/orig.xattr" "$out/$v.xattr"
        while read -r p type mode from; do
            got=$(awk -F'\t' -v p="$p" '$1 == p {print $2, $3, $4, $5}' "$out/$v.list")
            [[ $got == "$type $mode $owner" ]] || echo "overlay $p: image has '$got', expected '$type $mode $owner'"
            if [[ $type == f ]]; then
                want=$(sha256sum < "$work/overlay/$from/${p#./}" | cut -c1-64)
                have=$(awk -v p="$p" '$2 == p {print $1}' "$out/$v.sha")
                [[ $have == "$want" ]] || echo "overlay $p: image sha256 '$have', source '$want'"
            fi
        done < "$manifest"
        while read -r p type; do
            awk -F'\t' -v p="$p" -v t="$type" '$1 == p && $2 == t {f = 1} END {exit !f}' "$out/orig.list" ||
                echo "deleted $p: not a $type in stock"
            ! awk -F'\t' -v p="$p" '$1 == p {f = 1} END {exit !f}' "$out/$v.list" || echo "deleted $p: still in the image"
        done < "$deleted"
    )
    if [[ -n $bad ]]; then
        echo "kverify: $v differs from stock beyond its overlay:" >&2
        echo "$bad" | head -20 >&2
        fail=1
    fi
    changed=$(lines "$out/orig.list" "$out/$v.list" | { grep -c '^>' || true; })
    echo "kverify: $v vs stock: $(wc -l < "$out/$v.list") entries, $changed lines changed or added," \
        "$(wc -l < "$manifest") overlay files present, $(wc -l < "$deleted") deleted"
    if [[ $v != stock ]]; then
        python3 "$repo/build/lib/rootset.py" "$work/stock/rootfs" "$out" "$v" "$deleted" "$manifest" || fail=1
    fi
done
((fail == 0)) || die "mismatch"
echo "kverify: ok"
