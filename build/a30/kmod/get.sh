gpl=${FUNEOS_A30_GPL:-$cache/sony/linux-kernel-3.10.26.tar.gz}
gpl_url=https://prodgpl.blob.core.windows.net/download/Audio/NW-A57/linux-kernel-3.10.26.tar.gz
gpl_sha=3aef2bdcc4ecd43ab9fed0f038fa384e2515c58851573908dc8b1743febb1609
tc=$cache/arm-eabi-4.8
tc_rev=26e93f6af47f7bd3a9beb5c102a5f45e19bfa38a
tc_url=https://android.googlesource.com/platform/prebuilts/gcc/linux-x86/arm/arm-eabi-4.8/+archive/$tc_rev.tar.gz
tc_sum=8f1c04726c628172380b7fe9fc423f1c5e4eb3fe87d85f0e3dd85cdc699c6f19

die() {
    echo "$me: $*" >&2
    exit 1
}

content_sum() {
    (
        cd "$1"
        find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum
        find . -type l -printf '%p -> %l\n' | LC_ALL=C sort
        find . -type f -perm -u+x | LC_ALL=C sort
    ) | sha256sum | cut -c1-64
}

fetch() {
    local url=$1 dst=$2
    mkdir -p "$(dirname "$dst")"
    curl -sSfL --retry 4 --connect-timeout 30 --max-time 1800 -o "$dst.part.$$" "$url" ||
        { rm -f "$dst.part.$$"; die "$url not fetched"; }
    mv "$dst.part.$$" "$dst"
}

gpl_source() {
    local id
    [[ -f $gpl ]] || fetch "$gpl_url" "$gpl"
    id=$(stat -c '%s %Y' "$gpl")
    if [[ $1 == source ]]; then
        echo "$gpl_sha  $gpl" | sha256sum -c --status || die "sha256 mismatch for $gpl"
    elif [[ $(cat "$out/.gpl" 2> /dev/null) != "$id $gpl_sha" ]]; then
        echo "$gpl_sha  $gpl" | sha256sum -c --status || die "sha256 mismatch for $gpl"
        mkdir -p "$out"
        echo "$id $gpl_sha" > "$out/.gpl"
    fi
}

toolchain() {
    local a x got
    tcd=$tc/$tc_rev
    mkdir -p "$tc"
    exec 7> "$tc/.lock"
    flock 7
    if [[ ! -d $tcd || $(content_sum "$tcd") != "$tc_sum" ]]; then
        a=$tc/arm-eabi-4.8-$tc_rev.tar.gz
        [[ -f $a ]] || fetch "$tc_url" "$a"
        x=$(mktemp -d "$tc/x.XXXXXX")
        tar -C "$x" -xzf "$a"
        got=$(content_sum "$x")
        [[ $got == "$tc_sum" ]] || { rm -rf "${x:?}"; die "$a holds content $got, want $tc_sum; remove it to fetch it again"; }
        rm -rf "${tcd:?}"
        mv "$x" "$tcd"
    fi
    exec 7>&-
    echo "$me: toolchain $tcd content $tc_sum"
}

container() {
    local ctx=$1
    image=$2:$(sha256sum < "$ctx/Containerfile" | cut -c1-12)
    pm=(podman)
    [[ -z ${FUNEOS_PODMAN_ROOT:-} ]] || pm+=(--root "$FUNEOS_PODMAN_ROOT/user" --runroot "$FUNEOS_PODMAN_ROOT/user-run")
    if ! "${pm[@]}" image exists "$image" 2> /dev/null; then
        "${pm[@]}" build -q -t "$image" -f "$ctx/Containerfile" "$ctx" > "$out/image.log" 2>&1 ||
            { tail -n 30 "$out/image.log"; die "podman build failed, log $out/image.log"; }
    fi
}
