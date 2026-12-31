kind_git() {
    env -u GIT_DIR -u GIT_WORK_TREE -u GIT_COMMON_DIR -u GIT_OBJECT_DIRECTORY -u GIT_ALTERNATE_OBJECT_DIRECTORIES \
        GIT_NO_REPLACE_OBJECTS=1 git -C "$@"
}
kind_ref() {
    local kr kc=0
    kind_git "$1" show-ref --verify -q "$2" || kc=$?
    ((kc == 0)) || return "$kc"
    kr=$(kind_git "$1" show-ref --verify -s "$2") && kind_git "$1" rev-parse --verify -q "$kr^{commit}" || return 2
}
kind_board_rev() {
    local g=$1 b=$2 v=$3
    if [[ -n $b ]] && kind_ref "$g" "refs/board/$b/$v" 2> /dev/null; then
        return 0
    fi
    kind_git "$g" rev-parse --verify -q "$v^{commit}"
}
kind_form() {
    case $1 in
        V1Ota) kf_dir=work/out/release kf_parts=("" .sig .sha256) kf_trailer=1 kf_id=1 kf_seq=0 kf_fields=8 ;;
        A105Ab) kf_dir=work/out kf_parts=("" .sig) kf_trailer=0 kf_id=0 kf_seq=0 kf_fields=6 ;;
        Sidecar) kf_dir=work/out kf_parts=("" .sig) kf_trailer=0 kf_id=0 kf_seq=1 kf_fields=6 ;;
        *) die "update kind $1 has no signed file set" ;;
    esac
    kf_inside=0
}
kind_file() {
    local t=$1/build/lib/trait.sh s u
    kf_name=$("$t" "$2" kUpdateFile) || return 1
    s=$("$t" "$2" kSignFile 2> /dev/null) || s=
    kf_kind=
    u=$("$t" "$2" kUpdateKind) || return 1
    if [[ -n $s ]]; then
        kf_name=$s kf_kind=Sidecar
    elif [[ -n $kf_name ]]; then
        kf_kind=$u
    else
        return 0
    fi
    kind_form "$kf_kind"
    case $u in
        A105Ab | NwRec | InitUpt | RkRec) kf_dir=work/out/release kf_parts=("" .sig .sha256) kf_inside=1 ;;
    esac
}
kr_read=0
kind_remote() {
    local kd=$1 ke=$1/public kc=0
    shift
    rm -rf "${kd:?}/public"
    mkdir "$ke" || { kr_err="cannot make $ke for the read of github.com/seilent/funeos"; return 1; }
    kr_out=$(cd "$ke" && timeout 120 env -i PATH="$PATH" HOME="$ke" \
        XDG_CONFIG_HOME="$ke" GIT_CEILING_DIRECTORIES="$kd" GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null \
        GIT_TERMINAL_PROMPT=0 LC_ALL=C git -c credential.helper= -c credential.https://github.com.helper= \
        -c core.askPass= -c protocol.allow=never -c protocol.https.allow=always -c http.sslVerify=true \
        -c http.followRedirects=false ls-remote https://github.com/seilent/funeos "$@" 2> "$kd/lsremote.err") || kc=$?
    if ((kc == 124)); then
        kr_err="ls-remote of github.com/seilent/funeos gave no answer in 120 s"
    elif ((kc)); then
        kr_err="ls-remote of github.com/seilent/funeos with no credential helper and no prompt failed (private or offline): $(tail -n 1 "$kd/lsremote.err")"
    fi
    return "$kc"
}
kind_tags() {
    local kd kl kh=0 ka=0 kx='^[0-9a-f]{40}'$'\t''[[:graph:]]+$'
    ((!kr_read)) || return 0
    kd=$(mktemp -d) || die "cannot make a dir for the read of github.com/seilent/funeos"
    kind_remote "$kd" HEAD 'refs/tags/*' 'refs/board/*' || { rm -rf "${kd:?}"; die "$kr_err"; }
    rm -rf "${kd:?}"
    [[ -n $kr_out ]] || die "ls-remote of github.com/seilent/funeos answers no HEAD"
    while IFS= read -r kl; do
        [[ $kl =~ $kx ]] || die "ls-remote of github.com/seilent/funeos answers '$kl', not an object id and a ref"
        [[ ${kl#*$'\t'} != HEAD ]] || kh=1
        [[ ${kl#*$'\t'} != refs/tags/*'^{}' ]] || ka=1
    done <<< "$kr_out"
    ((kh)) || die "ls-remote of github.com/seilent/funeos answers no HEAD"
    ((ka)) || die "ls-remote of github.com/seilent/funeos answers no annotated tag: not the funeOS tag list"
    kr_tags=$kr_out kr_read=1
}
kind_public_rev() {
    awk -v t="refs/tags/$3^{}" -v r="refs/board/$2/$3" '$2 == r {b = $1} $2 == t {c = $1}
        END {if (b != "") print b, "board"; else if (c != "") print c, "tag"}' <<< "$1"
}
kind_published() {
    local kn=$1 kg=$2 kv kw kc kl ku
    shift 2
    kr_pub=" "
    [[ $kn =~ ^[a-z0-9]+$ ]] || die "board $kn, github.com/seilent/funeos is not read for it"
    for kv in "$@"; do
        [[ $kv =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] ||
            die "$kv is not a version vX.Y.Z or vX.Y.Z.N, github.com/seilent/funeos is not read for it"
    done
    (($#)) || return 0
    kind_tags
    for kv in "$@"; do
        kw=$(kind_public_rev "$kr_tags" "$kn" "$kv")
        case ${kw#* } in
            board) kr_pub+="$kv " ;;
            tag)
                [[ -n $kg ]] || die "github.com/seilent/funeos carries $kv and no refs/board/$kn/$kv; set" \
                    "FUNEOS_SIGN_GIT to the checkout that tells whether $kn builds $kv from a refs/board ref"
                kc=0
                ku=$(kind_ref "$kg" "refs/tags/$kv") || kc=$?
                ((kc == 0)) || die "git -C $kg holds no tag $kv (rc $kc): not a funeOS checkout that tells whether" \
                    "$kn builds $kv from a refs/board ref"
                [[ $ku == "${kw%% *}" ]] ||
                    die "git -C $kg holds tag $kv at $ku, github.com/seilent/funeos at ${kw%% *}: fetch the tags first"
                kc=0 kl=
                kl=$(kind_ref "$kg" "refs/board/$kn/$kv") || kc=$?
                ((kc == 0 || kc == 1)) || die "git -C $kg cannot read refs/board/$kn/$kv, rc $kc"
                if ((kc == 1)) || [[ $kl == "${kw%% *}" ]]; then
                    kr_pub+="$kv "
                fi
                ;;
        esac
    done
}
kind_prev() {
    local recipe=$1 b=$2 v=$3 seq=$4 file=$5 ledger=$6 kept=$7 fwsig=$8 nt=${9:-} nd=${10:-} g=${11:-}
    local pl l pv ps sig f vb x rc=0
    local -a lt=()
    kp_env= kp_rec=
    [[ -f $recipe ]] || return 0
    pl=$(awk '$1 == "prev" {$1 = ""; print substr($0, 2)}' "$recipe")
    [[ -n $pl ]] || return 0
    [[ $pl =~ ^[A-Z][A-Z0-9_]*\ [A-Z][A-Z0-9_]*$ ]] || die "$recipe has a prev line other than one FIRSTVAR PREVVAR"
    [[ -z $nt && -z $nd ]] || [[ $nt =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ && $nd =~ ^/[A-Za-z0-9._/-]+$ ]] ||
        die "FUNEOS_RELEASE_PREV_TAG '$nt' and FUNEOS_RELEASE_PREV_DIR '$nd': want both or neither, a version and a dir"
    if [[ $seq == 0 ]]; then
        [[ -z $nt ]] || die "FUNEOS_RELEASE_PREV_TAG $nt is set and $v gives no seq"
        kp_rec="seq 0"
        return 0
    fi
    [[ $seq =~ ^[1-9][0-9]*$ ]] || die "$b's prev inputs need the seq of $v, not $seq"
    [[ -f $ledger ]] || die "no signing ledger $ledger, $b's prev inputs come from it"
    l=$(awk -v b="$b" '$2 == b && ($3 !~ /^[1-9][0-9]*$/ || $1 !~ /^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$/) {
        print; exit}' "$ledger") || die "cannot read $ledger"
    [[ -z $l ]] || die "$ledger: bad $b line $l"
    if [[ -n $nt ]]; then
        [[ $v =~ ^v[0-9]+\.[0-9]+\.[0-9]+ ]] || die "$v is not a version vX.Y.Z or vX.Y.Z.N"
        vb=${BASH_REMATCH[0]}
        [[ $nt == "$vb" || $nt == "$vb".* ]] || { kind_published "$b" "$g" "$nt" && [[ $kr_pub == *" $nt "* ]]; } ||
            die "FUNEOS_RELEASE_PREV_TAG $nt is not on $v's line $vb and github.com/seilent/funeos does not carry it" \
                "for $b"
        l=$(awk -v b="$b" -v t="$nt" -v s="$seq" '$1 == t && $2 == b && $3 + 0 < s + 0 {l = $0} END {print l}' \
            "$ledger")
        [[ -n $l ]] || die "FUNEOS_RELEASE_PREV_TAG $nt names no $b line of $ledger below seq $seq"
    else
        x=$(awk -v b="$b" -v s="$seq" '$2 == b && $3 + 0 < s + 0 {print $1}' "$ledger" | LC_ALL=C sort -u) ||
            die "cannot read $ledger"
        [[ -z $x ]] || mapfile -t lt <<< "$x"
        kind_published "$b" "$g" "${lt[@]}"
        l=$(awk -v b="$b" -v s="$seq" -v p="$kr_pub" '$2 == b && $3 + 0 < s + 0 && index(p, " " $1 " ") && $3 + 0 >= m {
            m = $3 + 0; l = $0} END {print l}' "$ledger") || die "cannot read $ledger"
    fi
    if [[ -z $l ]]; then
        kp_env=${pl%% *}=$v kp_rec="first $v"
        return 0
    fi
    read -r pv _ ps _ sig _ <<< "$l"
    [[ $pv =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ && $sig =~ ^[0-9a-f]{64}$ ]] || die "$ledger: bad $b line $l"
    if [[ -n $nt ]]; then
        f=$nd/$file
        [[ -f $f && -f $f.sig ]] || die "no $f and $f.sig, the $b $pv files that FUNEOS_RELEASE_PREV_DIR holds"
    else
        [[ $kept =~ ^/[A-Za-z0-9._/-]+$ ]] || die "no kept set dir, $b's previous release file is in it"
        f=$kept/fw/$pv/pub/$file
        [[ -f $f && -f $f.sig ]] ||
            die "no $f and $f.sig, the kept copy of $b's newest published version below seq $seq ($pv)"
    fi
    [[ $(sha256sum < "$f.sig" | cut -c1-64) == "$sig" ]] || die "$f.sig is not the SIGSHA of $pv $b in $ledger"
    "$fwsig" --sidecar "$f" "$f.sig" "$ps" > /dev/null || rc=$?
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
