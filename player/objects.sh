jobs=$(nproc 2>/dev/null || echo 4)
ccache=$(command -v ccache || true)
running=0

sums() {
    local deps
    deps=$(sed -e ':a' -e '/\\$/{N;s/\\\n//;ba' -e '}' -e q "$1")
    read -r -a deps <<<"${deps#*:}"
    md5sum "${deps[@]}" 2>/dev/null
}

object() {
    local o=$1
    shift
    local key="$ver $*" t=$o.$BASHPID.tmp pre post files
    if [[ -f $o.d ]]; then
        pre=$(sums "$o.d" || true)
    else
        pre=$(md5sum "${!#}")
    fi
    [[ -f $o && $(cat "$o.key" 2>/dev/null) == "$key"$'\n'"$pre" ]] && return 0
    rm -f "$o.key"
    touch "$t.start"
    if ! $ccache "$@" -MMD -MP -MF "$t.d" -MT "$o" -o "$t" 2> "$t.log"; then
        cat "$t.log" >&2
        rm -f "$t" "$t.d" "$t.log" "$t.start"
        return 1
    fi
    cat "$t.log" >&2
    post=$(sums "$t.d") || post=
    mapfile -t files < <(cut -c35- <<<"$post")
    mv "$t.d" "$o.d"
    mv "$t" "$o"
    if awk 'NR == FNR { h[$2] = $1; next } $2 in h && h[$2] != $1 { exit 1 }' <(echo "$pre") <(echo "$post") &&
        [[ -n $post && -z $(find "${files[@]}" -newer "$t.start" 2>&1) ]]; then
        echo "$key"$'\n'"$post" > "$t.key"
        mv "$t.key" "$o.key"
    fi
    rm -f "$t.log" "$t.start"
}

pool() {
    if ((running >= jobs)); then
        wait -n
        running=$((running - 1))
    fi
    "$@" &
    running=$((running + 1))
}

drain() {
    while ((running > 0)); do
        wait -n
        running=$((running - 1))
    done
}
