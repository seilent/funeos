kind_board_rev() {
    local g=$1 b=$2 v=$3
    if [[ -n $b ]] && git -C "$g" rev-parse --verify -q "refs/board/$b/$v^{commit}" 2> /dev/null; then
        return 0
    fi
    git -C "$g" rev-parse --verify -q "$v^{commit}"
}
kind_form() {
    case $1 in
        V1Ota) kf_dir=work/out/release kf_parts=("" .sig .sha256) kf_trailer=1 kf_id=1 kf_fields=8 ;;
        A105Ab) kf_dir=work/out kf_parts=("" .sig) kf_trailer=0 kf_id=0 kf_fields=6 ;;
        *) die "update kind $1 has no signed file set" ;;
    esac
}
