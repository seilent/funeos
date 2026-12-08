kcheck() {
    awk '/^## / && / Kernel \(/ && !/`[^`]+\.up[tg]`/ {
            print "THIRD_PARTY.md:" NR ": a Kernel section heading with no backticked .upt or .upg name" > "/dev/stderr"
            f = 1
        }
        END {exit f}' "$1"
}

kasset() {
    awk -v n="\`$2\`" -v ups=" $3 " '
        /^## / {
            k = / Kernel \(/
            w = 0
            h = k ? $0 : ""
            while (match(h, /`[^`]+\.up[tg]`/)) {
                if (index(ups, " " substr(h, RSTART + 1, RLENGTH - 2) " "))
                    w = 1
                h = substr(h, RSTART + RLENGTH)
            }
        }
        index($0, n) {if (k && !w) y = 1; else o = 1}
        END {exit !(y && !o)}' "$1"
}

kentry() {
    local t
    while IFS= read -r t; do
        [[ $2 != ${t/<*>/*} ]] || { echo "$t"; return 0; }
    done < <(grep -o '`[^`]*<[^`]*>[^`]*`' "$1" | tr -d '`' | LC_ALL=C sort -u)
    echo "$2"
}
