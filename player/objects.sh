. "$(dirname "${BASH_SOURCE[0]}")/jobs.sh"
slots=$(mktemp -d)
mkfifo "$slots/fifo"
exec {jobfd}<>"$slots/fifo"
rm -r "$slots"
printf "%${jobs}s" "" >&"$jobfd"
repro_epoch=1703156807
fun_repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ar_out=$fun_repo/build/pkg/out-a64/audioreach
ar_link=(-Wl,--start-group "$ar_out"/lib/{libagm,libsndcardparser,libar-gsl,libar-acdb,libar-ats,libar-gpr,libar-osal,libar-util}.a
    "$ar_out"/lib/{libar-spfhdrs,libtinyalsa,libexpat}.a -Wl,--end-group)

ar_check() {
    if ((lsmode)) || [[ -f $ar_out/lib/libagm.a ]]; then
        return 0
    fi
    echo "build.sh: no libagm.a in $ar_out, building it with build/m500/audioreach.sh" >&2
    bash "$fun_repo/build/m500/audioreach.sh" >&2 || { echo "build.sh: build/m500/audioreach.sh failed" >&2; exit 1; }
    [[ -f $ar_out/lib/libagm.a ]] || { echo "build.sh: build/m500/audioreach.sh left no libagm.a in $ar_out" >&2; exit 1; }
}

repro_check() {
    local paths=() day clock bad f s
    while [[ $1 != -- ]]; do
        [[ -n $1 ]] && paths+=(-e "$1")
        shift
    done
    shift
    (($#)) || { echo "build.sh: repro_check has no files" >&2; exit 1; }
    ((${#paths[@]})) || { echo "build.sh: repro_check has no paths" >&2; exit 1; }
    [[ -n ${sysroot:-} ]] && paths+=(-e "$sysroot")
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
        a64g) tc_name=aarch64--glibc--stable-2025.08-1 tc_host=aarch64-linux tc_reloc=R_AARCH64_ABS64 tc_long=8
            tc_sha=dfb47eee874eef9e8a7fc042eee4e0a183f444b6bcde6a82fef8f009918389c9
            tc_cpu=(-mcpu=cortex-a53 -mfix-cortex-a53-835769 -mfix-cortex-a53-843419 -mno-outline-atomics) ;;
        a32) tc_name=armv7-eabihf--musl--stable-2026.08-1 tc_host=arm-linux tc_reloc=R_ARM_ABS32 tc_long=4
            tc_sha=9147bafae4aa272321a3c6440d04d83b7e23411b2d344f875541d84c4444ba9b
            tc_cpu=(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard) ;;
        a32g) tc_name=armv7-eabihf--glibc--stable-2026.08-1 tc_host=arm-linux tc_reloc=R_ARM_ABS32 tc_long=4
            tc_sha=9b7e25a74e87dac1e05d399444295e254a3073a056101e3197a859490e5701cd
            tc_cpu=(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard) ;;
        a32r) tc_name=a32g-gcc-15.3.0-glibc-2.23 tc_host=arm-linux-gnueabihf tc_reloc=R_ARM_ABS32 tc_long=4
            tc_sha=839e51831baeffb75fdac4d2e3802e26fb101af64559f978896b93836b5d6c87
            tc_cpu=(-mcpu=cortex-a7 -mfpu=neon-vfpv4 -mfloat-abi=hard) ;;
        *) echo "build.sh: arch $1, want mips, a64, a64g, a32, a32g or a32r" >&2; exit 2 ;;
    esac
    tc_url=https://toolchains.bootlin.com/downloads/releases/toolchains/${tc_name%%--*}/tarballs/$tc_name.tar.xz
    [[ $1 != a32r ]] || tc_url=
}

tc_unpack() {
    [[ -d $cache/$tc_name ]] && return
    rm -rf "$cache/$tc_name.part"
    mkdir "$cache/$tc_name.part"
    tar -C "$cache/$tc_name.part" --no-same-owner -xJf "$cache/$tc_name.tar.xz"
    mv "$cache/$tc_name.part/$tc_name" "$cache/$tc_name"
    rmdir "$cache/$tc_name.part"
}

sysroot_unpack() {
    local f name= rel= arc= rpms=0 key w p v r sha t m l lk
    case $arch in
        a64g) sysroot_txt=build/pb/sysroot.txt ;;
        a32g) sysroot_txt=build/a30/sysroot.txt ;;
        *) echo "build.sh: arch $arch has no sysroot" >&2; exit 1 ;;
    esac
    f=$fun_repo/$sysroot_txt
    [[ -f $f ]] || { echo "build.sh: no $f" >&2; exit 1; }
    while read -r w p v r sha; do
        case $w in
            name) name=$p ;;
            releases) rel=$p ;;
            archives) arc=$p ;;
            rpm) rpms=1 ;;
        esac
    done < "$f"
    [[ -n $name && -n $rel && -n $arc ]] || { echo "build.sh: $f wants name, releases and archives lines" >&2; exit 1; }
    key=$(sha256sum < "$f" | cut -c1-16)
    sysroot=$cache/$name-$key
    ((${lsmode:-0} == 0)) || return 0
    mkdir -p "$cache/rpm" "$cache/deb"
    exec {lk}> "$sysroot.lock"
    flock "$lk"
    if [[ ! -f $sysroot/.key || $(cat "$sysroot/.key") != "$key" ]]; then
        rm -rf "${sysroot:?}.part"
        mkdir -p "$sysroot.part"
        if ((rpms)); then
            mkdir -p "$sysroot.part/usr/lib" "$sysroot.part/usr/lib64"
            ln -s usr/lib "$sysroot.part/lib"
            ln -s usr/lib64 "$sysroot.part/lib64"
        fi
        while read -r w p v r sha; do
            [[ $w == rpm || $w == deb ]] || continue
            t=$cache/$w/${r##*/}
            if [[ ! -f $t ]] || ! echo "$sha  $t" | sha256sum -c --status; then
                curl -sSfL --retry 4 --retry-all-errors -o "$t.part" "$rel/$r" ||
                    curl -sSfL --retry 4 --retry-all-errors -o "$t.part" "$arc/$r" ||
                    { echo "build.sh: download failed for $r" >&2; exit 1; }
                echo "$sha  $t.part" | sha256sum -c --status || { echo "build.sh: sha256 mismatch for $r" >&2; exit 1; }
                mv "$t.part" "$t"
            fi
            if [[ $w == rpm ]]; then
                (cd "$sysroot.part" && rpm2cpio "$t" | cpio -idm --quiet --no-absolute-filenames) ||
                    { echo "build.sh: $r does not unpack" >&2; exit 1; }
                continue
            fi
            m=$(ar t "$t" | grep -x 'data\.tar\..*') &&
                (cd "$sysroot.part" && ar x "$t" "$m" && tar --no-same-owner -xf "$m" && rm "$m") ||
                { echo "build.sh: $r does not unpack" >&2; exit 1; }
            while read -r l; do
                ln -sfn "$(realpath -sm --relative-to="${l%/*}" "$sysroot.part$(readlink "$l")")" "$l"
            done < <(find "$sysroot.part" -type l -lname '/*')
        done < "$f"
        [[ -z $(find "$sysroot.part" -type l -lname '/*' -print -quit) ]] ||
            { echo "build.sh: an absolute link in $sysroot.part" >&2; exit 1; }
        echo "$key" > "$sysroot.part/.key"
        rm -rf "${sysroot:?}"
        mv "$sysroot.part" "$sysroot"
    fi
    exec {lk}>&-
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

lsput() {
    local k=$1 a
    shift
    case $k in
        object | compile) k=o ;;
        binary) k=l ;;
        *) return 0 ;;
    esac
    for a in "$@"; do
        [[ $a =~ ^[^[:space:]]+$ ]] || { echo "build.sh: lists: '$a' is empty or holds a space" >&2; exit 1; }
    done
    printf '%s %s %s\n' "$lconf" "$k" "$*" >&"${lsfd:-1}"
}

lsnorm() {
    local e=() p
    while (($#)); do
        p=$(sed 's/[][\/.^$*]/\\&/g' <<< "$1")
        e+=(-e "s/$p/$2/g")
        shift 2
    done
    sed "${e[@]}"
}

lsfold() {
    awk '
        function pre(  i, p) {
            p = ""
            for (i = 4; i <= NF && $i != "-c"; i++) p = p " " $i
            return i <= NF ? substr(p, 2) : ""
        }
        NR == FNR {
            if ($2 == "o" && (k = pre()) != "") {
                n[$1, k]++
                if (n[$1, k] > best[$1] || !($1 in best)) { best[$1] = n[$1, k]; bk[$1] = k }
            }
            next
        }
        !($1 in done) && ($1 in bk) { print $1, "f", bk[$1]; done[$1] = 1 }
        $2 == "o" && ($1 in bk) && index(pre() " ", bk[$1] " ") == 1 {
            r = $0
            sub("^[^ ]+ o [^ ]+ ", "", r)
            print $1, "o", $3, "=" substr(r, length(bk[$1]) + 1)
            next
        }
        { print }
    ' "$1" "$1"
}

object() {
    ((${lsmode:-0} == 0)) || { lsput object "$@"; return 0; }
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
    ((${lsmode:-0} == 0)) || { lsput "$@"; return 0; }
    ((${#pooled[@]} < jobs)) || wait_one
    slot "$@"
    pooled+=("$!")
}

drain() {
    while ((${#pooled[@]})); do
        wait_one
    done
}
