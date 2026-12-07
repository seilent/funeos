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
    [[ -z $s || -z $kf_name ]] || die "board $2 sets both kSignFile $s and kUpdateFile $kf_name"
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
