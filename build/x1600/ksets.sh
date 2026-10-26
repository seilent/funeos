ksets_norm() {
    printf '%s\n' "$1" | tr ' ,' '\n\n' | awk 'NF && !seen[$0]++' | paste -sd,
}

ksets_check() {
    local table=$1 need=$2 sets=$3 s n list
    IFS=, read -ra list <<< "$sets"
    for s in "${list[@]}"; do
        awk -F'\t' -v s="$s" 'NR > 1 && $1 == s {f = 1} END {exit !f}' "$table" || die "set $s is not in $table"
    done
    [[ -f $need ]] || die "no $need"
    while IFS=$'\t' read -r s n; do
        [[ ,$sets, != *,"$s",* || ,$sets, == *,"$n",* ]] || die "set $s needs set $n"
    done < "$need"
}

ksets_rows() {
    local table=$1 sets=$2 s list
    IFS=, read -ra list <<< "$sets"
    for s in "${list[@]}"; do
        awk -F'\t' -v s="$s" 'NR > 1 && $1 == s' "$table"
    done
}
