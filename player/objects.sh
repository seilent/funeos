. "$(dirname "${BASH_SOURCE[0]}")/jobs.sh"
slots=$(mktemp -d)
mkfifo "$slots/fifo"
exec {jobfd}<>"$slots/fifo"
rm -r "$slots"
printf "%${jobs}s" "" >&"$jobfd"
repro_epoch=1703156807

repro_check() {
    local paths=() day clock bad f s
    while [[ $1 != -- ]]; do
        [[ -n $1 ]] && paths+=(-e "$1")
        shift
    done
    shift
    (($#)) || { echo "build.sh: repro_check has no files" >&2; exit 1; }
    ((${#paths[@]})) || { echo "build.sh: repro_check has no paths" >&2; exit 1; }
    day=$(LC_ALL=C date -u -d "@$repro_epoch" '+%b %e %Y')
    clock=$(LC_ALL=C date -u -d "@$repro_epoch" '+%T')
    for f in "$@"; do
        s=$(strings -n 6 -- "$f" < /dev/null)
        bad=$(grep -E '^(Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec) [ 0-9][0-9] [0-9]{4}$|^[0-2][0-9]:[0-5][0-9]:[0-5][0-9]$' <<<"$s" |
            grep -vxF -e "$day" -e "$clock" || true)
        [[ -z $bad ]] || { echo "build.sh: $f has a build time: $bad" >&2; exit 1; }
        ! grep -qaF "${paths[@]}" -- "$f" || { echo "build.sh: $f has a build path" >&2; exit 1; }
    done
}

tc_vars() {
    case $1 in
        mips) tc_name=mips32el--musl--stable-2026.08-1 tc_host=mipsel-linux tc_reloc=R_MIPS_32 tc_long=4
            tc_sha=e8517d51ba86699d5efaac62fc50fd9267dbdbc8b2cd3eb5b658db3582286778 tc_cpu=(-march=mips32r2) ;;
        a64) tc_name=aarch64--musl--stable-2026.08-1 tc_host=aarch64-linux tc_reloc=R_AARCH64_ABS64 tc_long=8
            tc_sha=b388c480a48e8e9f9b99e3d14e69219c4d61e5a2424a82faecb88a015b781a60
            tc_cpu=(-mcpu=cortex-a53 -mfix-cortex-a53-835769 -mfix-cortex-a53-843419 -mno-outline-atomics) ;;
        *) echo "build.sh: arch $1, want mips or a64" >&2; exit 2 ;;
    esac
    tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/${tc_name%%--*}/tarballs/$tc_name.tar.xz
}

tc_unpack() {
    [[ -d $cache/$tc_name ]] && return
    rm -rf "$cache/$tc_name.part"
    mkdir "$cache/$tc_name.part"
    tar -C "$cache/$tc_name.part" --no-same-owner -xJf "$cache/$tc_name.tar.xz"
    mv "$cache/$tc_name.part/$tc_name" "$cache/$tc_name"
    rmdir "$cache/$tc_name.part"
}

ccache=$(command -v ccache || true)
export CCACHE_BASEDIR
CCACHE_BASEDIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
pooled=()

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

slot() {
    read -r -N 1 -u "$jobfd" _
    (trap 'printf " " >&"$jobfd"' EXIT; ("$@")) &
}

wait_one() {
    local pid p left=() rc=0
    wait -n -p pid "${pooled[@]}" || rc=$?
    if ((rc == 127)) && [[ -z ${pid-} ]]; then
        pid=${pooled[0]} rc=0
        wait "$pid" || rc=$?
    fi
    for p in "${pooled[@]}"; do
        [[ $p == "$pid" ]] || left+=("$p")
    done
    pooled=("${left[@]}")
    return "$rc"
}

pool() {
    ((${#pooled[@]} < jobs)) || wait_one
    slot "$@"
    pooled+=("$!")
}

drain() {
    while ((${#pooled[@]})); do
        wait_one
    done
}
