release_keys() {
    [[ $(cat "$1/seq") == 0 ]] && return 0
    [[ -f $1/con && $(cat "$1/con") == 1 ]] && die "release version (seq $(cat "$1/seq")) built with FUNEOS_CON=1"
    [[ -e $1/$arch/funeos-con ]] && die "release version (seq $(cat "$1/seq")) with funeos-con in the player out"
    compgen -G "$repo/build/sign/fw-keys/*.pub" > /dev/null || die "release version (seq $(cat "$1/seq")) with no build/sign/fw-keys key"
    local bins=("$1/$arch/funeos" "$1/$arch/funeos-fwsig")
    [[ " ${tools[*]} " == *" funeos-plslot "* ]] && bins+=("$1/$arch/funeos-plslot")
    python3 "$repo/player/sig/keys.py" --absent "$repo/build/sign" "${bins[@]}" ||
        die "release version (seq $(cat "$1/seq")) with a test key in ${bins[*]##*/}"
}

trust_class() {
    local c
    c=$(python3 "$repo/player/sig/keys.py" --trust "$repo/build/sign" "$1/$arch/funeos") || die "keys.py --trust refuses $1/$arch/funeos"
    [[ -f $1/trust && $(< "$1/trust") == "$c" ]] ||
        die "$1/$arch/funeos is a $c build, $1/trust says $(cat "$1/trust" 2> /dev/null || echo nothing)"
    echo "$c"
}

testkey_mark() {
    local c
    c=$(trust_class "$1") || exit 1
    [[ $c == release ]] && echo 0 || echo 1
}

tag_of() {
    strings -n 8 "$1" | sed -n 's/^FUNEOS_VERSION //p' | LC_ALL=C sort -u
}

version_of() {
    local v
    v=$(tag_of "$1")
    [[ $v =~ ^[A-Za-z0-9._+-]+$ ]] || die "$1 carries no single FUNEOS_VERSION tag"
    [[ -z ${FUNEOS_VERSION:-} || $v == "$FUNEOS_VERSION" ]] || die "$1 carries the FUNEOS_VERSION tag $v, not $FUNEOS_VERSION"
    echo "$v"
}

changes_cut() {
    local s
    s=$(cat "$1/seq")
    [[ $s != 0 ]] || s=$("$repo/build/sign/fwseq.sh" "${2%%-*}")
    python3 "$repo/build/sign/fwstate.py" imgchanges --changes "$repo/build/release/changes.txt" --seq "$s" \
        --out "$3" > /dev/null || die "no changes cut for $2 (seq $s) from build/release/changes.txt"
}

hooks_check() {
    local rc=0
    grep -qaF 'FUNEOS_WEB_HOOKS 1' "$1" || rc=$?
    ((rc != 0)) || die "$2 carries the web dev hooks (FUNEOS_WEB_HOOKS 1)"
    ((rc == 1)) || die "$2: read failed"
}

size_check() {
    local rc=0
    grep -qaF 'FUNEOS_FATCK_SIZE 1' "$1" || rc=$?
    ((rc != 0)) || die "$1 carries the fatck test size seam (FUNEOS_FATCK_SIZE 1)"
    ((rc == 1)) || die "$1: read failed"
}

face_set() {
    fonts=("$1/selawkl.ttf" "$1/selawk.ttf" "$1/selawkb.ttf" "$1/selawksl.ttf" "$1/selawksb.ttf" "$1/OFL.txt"
        "$1"/NotoSansArabic-*.ttf "$1"/NotoSansHebrew-*.ttf "$1/NotoSansArabic-OFL.txt" "$1/NotoSansHebrew-OFL.txt"
        "$1"/NotoSerifJP-*.otf "$1/NotoSerifJP-OFL.txt")
}

face_files() {
    local prim rtl serif f lic=()
    prim=$(sed -n 's/^const char\* kFaceFiles\[Fonts::kPrimFaces\] = {\(.*\)};$/\1/p' "$repo/player/gfx/font.cpp" | tr -d '",')
    [[ -n $prim ]] || die "no kFaceFiles list in player/gfx/font.cpp"
    rtl=$(sed -n '/^std::vector<RangedFace> rtl_faces(/,/^}/s|.*dir + "/\([^"]*\)".*|\1|p' "$repo/player/gfx/shape.cpp" | paste -sd' ')
    [[ -n $rtl ]] || die "no rtl_faces list in player/gfx/shape.cpp"
    serif=$(sed -n 's/^const char\* kSerifFace = "\([^"]*\)";$/\1/p' "$repo/player/gfx/font.cpp")
    [[ -n $serif ]] || die "no kSerifFace in player/gfx/font.cpp"
    [[ ${1:-} != ramdisk ]] || serif=
    for f in $rtl $serif; do
        lic+=("${f%-*}-OFL.txt")
    done
    echo "$prim $rtl${serif:+ $serif} ${lic[*]}"
}

player_faces() {
    local run=() faces f
    [[ ${3:-} == sudo ]] && run=(sudo -n)
    faces=$(face_files) || exit 1
    for f in $faces; do
        "${run[@]}" test -s "$1/usr/share/funeos/fonts/$f" ||
            die "usr/share/funeos/fonts/$f, a font file Fonts::open needs, is not in $2"
    done
    echo "fw-$b: usr/share/funeos/fonts in $2 holds the player's faces $faces"
}

font_check() {
    local root=$1 run=() p face lic hit
    [[ ${3:-} == sudo ]] && run=(sudo -n)
    while IFS= read -r p; do
        hit=
        while read -r face lic; do
            [[ $p == $face ]] || continue
            "${run[@]}" test -s "$root/$lic" || die "$p is in $2 with no $lic"
            hit=1
            break
        done < "$repo/build/lib/fontlic.txt"
        [[ -n $hit ]] || die "$p is in $2 with no row in build/lib/fontlic.txt"
    done < <("${run[@]}" find "$root" -type f \( -iname '*.ttf' -o -iname '*.otf' -o -iname '*.ttc' \) -printf '%P\n' | LC_ALL=C sort)
    echo "fw-$b: every face in $2 has its license text"
}

stock_font_texts() {
    local fl face lic p
    fl=$("$repo/build/pkg/fontlic.sh" | tail -n 1) || die "build/pkg/fontlic.sh failed"
    while read -r face lic; do
        for p in $(cd "$1" && compgen -G "$face" || true); do
            awk -v p="$p" '$0 == p || index(p, $0 "/") == 1 {f = 1} END {exit !f}' "$2" && continue
            [[ -f $fl/licenses/${lic##*/} ]] || die "stock $p ships with no ${lic##*/} from build/pkg/fontlic.sh"
            install -D -m 664 "$fl/licenses/${lic##*/}" "$3/$lic"
        done
    done < "$repo/build/lib/fontlic.txt"
}

alsa_tree() {
    local rows k p
    rows=$(python3 "$repo/build/lib/alsalist.py" "$1/usr/share/alsa" "$2/alsa") || die "build/lib/alsalist.py failed"
    [[ $(grep -v '^delete ' <<< "$rows") == "$(cat "$repo/$3")" ]] ||
        die "$3 is not what build/lib/alsalist.py lists for the stock and the bt out usr/share/alsa"
    [[ $(sed -n 's/^delete //p' <<< "$rows") == "$(grep '^usr/share/alsa/' "$repo/$4")" ]] ||
        die "$4 does not delete the usr/share/alsa paths build/lib/alsalist.py lists"
    while read -r k p; do
        install -D -m 664 "$2/alsa/${p#usr/share/alsa/}" "$5/$p"
    done < "$repo/$3"
}
