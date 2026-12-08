kind_board_rev() {
    local g=$1 b=$2 v=$3
    if [[ -n $b ]] && git -C "$g" rev-parse --verify -q "refs/board/$b/$v^{commit}" 2> /dev/null; then
        return 0
    fi
    git -C "$g" rev-parse --verify -q "$v^{commit}"
}
kind_form() {
    case $1 in
        V1Ota) kf_dir=work/out/release kf_parts=("" .sig .sha256) kf_trailer=1 kf_id=1 kf_seq=0 kf_fields=8 ;;
        A105Ab) kf_dir=work/out kf_parts=("" .sig) kf_trailer=0 kf_id=0 kf_seq=0 kf_fields=6 ;;
        Sidecar) kf_dir=work/out kf_parts=("" .sig) kf_trailer=0 kf_id=0 kf_seq=1 kf_fields=6 ;;
        *) die "update kind $1 has no signed file set" ;;
    esac
}
kind_file() {
    local t=$1/build/lib/trait.sh s
    kf_name=$("$t" "$2" kUpdateFile) || return 1
    s=$("$t" "$2" kSignFile 2> /dev/null) || s=
    kf_kind=
    if [[ -n $s ]]; then
        kf_name=$s kf_kind=Sidecar
    elif [[ -n $kf_name ]]; then
        kf_kind=$("$t" "$2" kUpdateKind) || return 1
    else
        return 0
    fi
    kind_form "$kf_kind"
}
kind_prev() {
    local recipe=$1 b=$2 v=$3 seq=$4 file=$5 ledger=$6 kept=$7 fwsig=$8 pl l pv ps sig f rc=0
    kp_env= kp_rec=
    [[ -f $recipe ]] || return 0
    pl=$(awk '$1 == "prev" {$1 = ""; print substr($0, 2)}' "$recipe")
    [[ -n $pl ]] || return 0
    [[ $pl =~ ^[A-Z][A-Z0-9_]*\ [A-Z][A-Z0-9_]*$ ]] || die "$recipe has a prev line other than one FIRSTVAR PREVVAR"
    if [[ $seq == 0 ]]; then
        kp_rec="seq 0"
        return 0
    fi
    [[ $seq =~ ^[1-9][0-9]*$ ]] || die "$b's prev inputs need the seq of $v, not $seq"
    [[ -f $ledger ]] || die "no signing ledger $ledger, $b's prev inputs come from it"
    l=$(awk -v b="$b" '$2 == b && $3 !~ /^[1-9][0-9]*$/ {print; exit}' "$ledger")
    [[ -z $l ]] || die "$ledger: bad $b line $l"
    l=$(awk -v b="$b" -v s="$seq" '$2 == b && $3 + 0 < s + 0 && $3 + 0 >= m {m = $3 + 0; l = $0}
        END {print l}' "$ledger")
    if [[ -z $l ]]; then
        kp_env=${pl%% *}=$v kp_rec="first $v"
        return 0
    fi
    read -r pv _ ps _ sig _ <<< "$l"
    [[ $pv =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ && $sig =~ ^[0-9a-f]{64}$ ]] || die "$ledger: bad $b line $l"
    [[ $kept =~ ^/[A-Za-z0-9._/-]+$ ]] || die "no kept set dir, $b's previous release file is in it"
    f=$kept/fw/$pv/pub/$file
    [[ -f $f && -f $f.sig ]] || die "no $f and $f.sig, the kept copy of $b's newest signed version below seq $seq ($pv)"
    [[ $(sha256sum < "$f.sig" | cut -c1-64) == "$sig" ]] || die "$f.sig is not the SIGSHA of $pv $b in $ledger"
    "$fwsig" "$f" "$f.sig" "$ps" > /dev/null || rc=$?
    ((rc == 0)) || die "$fwsig refuses $f at seq $ps, rc $rc"
    kp_env=${pl#* }=$f kp_rec="prev $f $(sha256sum < "$f" | cut -c1-64)"
}
kind_devroot() {
    local rc=0
    [[ -f $1 ]] || return 0
    LC_ALL=C grep -q -a -F funeos-devroot-image "$1" || rc=$?
    ((rc != 0)) || die "$1 carries the dev root mark funeos-devroot-image: a dev root image is never staged or released"
    ((rc == 1)) || die "$1 not read for the dev root mark, grep exit $rc"
}
kind_prev_check() {
    local r=$1 img=$2 want have
    [[ -f $r && ! -L $r ]] || die "no $r, the record of the prev input $img was built from (release-build.sh writes it)"
    want="$(sha256sum < "$img" | cut -c1-64) $kp_rec"
    have=$(cat "$r")
    [[ $have == "$want" ]] ||
        die "$r reads '$have', not '$want': $img was not built from the prev input of the ledger and the kept set"
}
