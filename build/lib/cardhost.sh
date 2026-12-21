host_check() {
    local run=() h k got
    [[ ${2:-} != sudo ]] || run=(sudo -n)
    h=$("$repo/build/lib/trait.sh" "$b" kCardHost) || die "no kCardHost in the $b board facts"
    k=$("$repo/build/lib/trait.sh" "$b" kBlockDir) || die "no kBlockDir in the $b board facts"
    got=$("${run[@]}" cat "$1/usr/libexec/funeos-bounded.sh" |
        sh -c '. /dev/stdin && card_host "$1" && printf "%s %s\n" "$chost" "$blk"' sh "$b") ||
        die "card_host of usr/libexec/funeos-bounded.sh did not run"
    [[ $got == "$h $k" ]] || die "card_host gives $b the card host and block dir [$got], the board facts [$h $k]"
    echo "fw-$b: card_host gives the card host ${h:-none} under $k, as kCardHost and kBlockDir"
}
