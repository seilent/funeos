. "$repo/build/sign/signhost.sh"
. "$repo/build/sign/kinds.sh"
scratch=$(realpath -m "$repo/bench/out")
gitdir=${FUNEOS_SIGN_GIT:-$repo}
first=${FUNEOS_SIGN_FIRST:-}
rot=${FUNEOS_SIGN_ROTATION:-}
firstsig=0 have= new= now= board= sc_dir= sc_file=
sign_copy() {
    [[ -n $sc_dir ]] || sc_dir=$(mktemp -d "$2/.sign-copy.XXXXXX") || die "cannot make a dir under $2"
    sc_file=$sc_dir/${1##*/}
    [[ ! -e $sc_file && ! -L $sc_file ]] || die "$sc_file is there already"
    cp -- "$1" "$sc_file" || die "cannot copy $1 into $sc_dir"
}
inscratch() {
    local p
    p=$(realpath -m "$1")
    [[ $p == "$scratch"/* && ${p#"$scratch"/} =~ ^fwsign\.[A-Za-z0-9]{6}/. ]]
}
signer_paths() {
    local v
    for v in FUNEOS_SIGN_LEDGER FUNEOS_SIGN_HOST FUNEOS_SIGN_REVIEW FUNEOS_FWSIG FUNEOS_SVCPKG; do
        [[ -z ${!v:-} ]] || inscratch "$key" ||
            die "$v is set and the key $key is not under fw-sign-test.sh's scratch dir $scratch/fwsign.*"
    done
    lname=$1
    ledger=$HOME/keystores/ledger/$lname
    if [[ -n ${FUNEOS_SIGN_LEDGER:-} ]]; then
        inscratch "$FUNEOS_SIGN_LEDGER" ||
            die "FUNEOS_SIGN_LEDGER $FUNEOS_SIGN_LEDGER is not under fw-sign-test.sh's scratch dir $scratch/fwsign.*"
        ledger=$(realpath -m "$FUNEOS_SIGN_LEDGER")
    fi
    if [[ -n ${FUNEOS_SIGN_HOST:-} ]]; then
        [[ $FUNEOS_SIGN_HOST == local:* ]] && inscratch "${FUNEOS_SIGN_HOST#local:}" ||
            die "FUNEOS_SIGN_HOST $FUNEOS_SIGN_HOST is not local:DIR under fw-sign-test.sh's scratch dir $scratch/fwsign.*"
        host=local:$(realpath -m "${FUNEOS_SIGN_HOST#local:}")
    else
        backup_dest
        host=$dest/ledger
    fi
    [[ ${host#*:} =~ ^/[A-Za-z0-9._/-]+$ ]] || die "backup host ledger dir ${host#*:}"
    if [[ $host == local:* ]]; then
        restore="cp ${host#local:}/$lname $ledger" push="cp $ledger ${host#local:}/$lname"
    else
        restore="scp $host/$lname $ledger" push="scp $ledger $host/$lname"
    fi
}
backup_host() {
    if [[ $host == local:* ]]; then
        bash -c "$1" 8>&- 9>&-
    else
        ssh "${host%%:*}" "$1" 8>&- 9>&-
    fi
}
copy_sum() {
    local d=${host#*:} got
    got=$(backup_host "if [ -e '$d/$lname' ]; then sha256sum < '$d/$lname'; elif ls '${d%/*}'/*-key-*.tar > /dev/null 2>&1; then echo none; else echo nokeys; fi" < /dev/null) || return 1
    [[ $got == none || $got =~ ^[0-9a-f]{64}[[:space:]]+-$ ]] || return 1
    echo "${got:0:64}"
}
copy_put() {
    local d=${host#*:}
    backup_host "umask 077; mkdir -p '$d' && chmod 700 '$d' || exit 1; if [ -e '$d/$lname' ]; then c=\$(sha256sum < '$d/$lname' | cut -c1-64); else c=none; fi; [ \"\$c\" = '$1' ] || exit 3; cat > '$d/$lname.part' && mv '$d/$lname.part' '$d/$lname'" < "$ledger"
}
field() { awk -v k="$2" '$1 == k {print $2}' "$1/.funeos-release" 2> /dev/null; }
mirrors() {
    local m bl
    [[ $a != "$b" ]] || die "the two mirrors are one dir"
    for m in "$a" "$b"; do
        [[ $(field "$m" version) == "$tag" ]] || die "$m was not built from git archive $tag (.funeos-release)"
        bl=$(awk '$1 == "board" {$1 = ""; print substr($0, 2)}' "$m/.funeos-release") || die "cannot read $m/.funeos-release"
        [[ -z $bl || " $bl " == *" ${board:-} "* ]] ||
            die "$m was built for board $bl (.funeos-release), this signing is for ${board:-no board}"
        [[ -z $bl || $bl == *" "* ]] ||
            git -C "$gitdir" rev-parse -q --verify "refs/board/$board/$tag^{commit}" > /dev/null ||
            die "fetch refs/board/$board/$tag into $gitdir"
    done
    [[ $(field "$a" rev) =~ ^[0-9a-f]{40}$ && $(field "$a" rev) == "$(field "$b" rev)" ]] || die "the mirrors hold other revs"
    tagrev=$(kind_board_rev "$gitdir" "${board:-}" "$tag") ||
        die "no refs/board/${board:-<board>}/$tag and no tag $tag in $gitdir (FUNEOS_SIGN_GIT)"
    [[ $(field "$a" rev) == "$tagrev" ]] ||
        die "the mirrors hold rev $(field "$a" rev), ${board:+refs/board/$board/$tag or }the tag $tag is $tagrev"
}
tag_kind() {
    local f=$a/build/release/kinds.txt k
    if [[ ! -e $f ]]; then
        (($("$repo/build/sign/fwseq.sh" "$tag") <= $("$repo/build/sign/fwseq.sh" v0.5.3.1))) ||
            die "$f is missing: every tag after v0.5.3.1 names its kind there"
        return 0
    fi
    k=$(awk -v t="$tag " 'index($0, t) == 1 {print substr($0, length(t) + 1)}' "$f") || die "cannot read $f"
    [[ -n $k ]] || die "$f has no line for $tag"
    [[ $k == "$1" || -z ${2:-} || ($k != image && $k != player) ]] || die "$f names $tag: $2"
    [[ $k == "$1" ]] || die "$f names $tag kind ${k//$'\n'/ }, want $1"
}
pubs() {
    [[ -d $1/build/sign/$2 ]] || return 0
    (cd "$1/build/sign" && find "$2" -maxdepth 1 -name '*.pub' -type f | LC_ALL=C sort)
}
tables() {
    local d
    {
        for d in fw-keys svc-keys feed-keys; do
            pubs "$1" "$d" | (cd "$1/build/sign" && xargs -r sha256sum)
        done
        (cd "$1/build/sign" && sha256sum keys.txt)
    } | sha256sum | cut -c1-64
}
ids() {
    local d l p=${0##*/} n=${2:-$1}
    p=${p%.sh}
    for d in fw-keys svc-keys feed-keys; do
        l=$(pubs "$1" "$d" | sed 's|^.*/||; s|\.pub$||' | tr '\n' ' ')
        l=${l% }
        echo "$p: $n $d: ${l:-none}" >&2
    done
    echo "$p: $n keys.txt: $(paste -sd , "$1/build/sign/keys.txt" 2> /dev/null)" >&2
}
keytables() {
    local g=${1:-$gitdir} r=${2:-$tagrev} n=${3:-$tag} m d x t tt who="the mirrors'" ms=("${@:4}")
    ((${#ms[@]})) || ms=("$a" "$b")
    ktree=${ms[0]}
    ((${#ms[@]} == 2)) || who="the funeOS tree's"
    for m in "${ms[@]}"; do
        for d in fw-keys svc-keys feed-keys; do
            [[ ! -L $m/build/sign/$d ]] || die "$m/build/sign/$d is a symlink, want a directory"
            [[ -d $m/build/sign/$d ]] || continue
            x=$(cd "$m/build/sign" && find "$d" -maxdepth 1 -name '*.pub' ! -type f | LC_ALL=C sort | tr '\n' ' ')
            [[ -z $x ]] || die "$m/build/sign/$d holds a .pub that is not a regular file: ${x% }"
        done
        [[ -f $m/build/sign/keys.txt && ! -L $m/build/sign/keys.txt ]] || die "no $m/build/sign/keys.txt, want a regular file"
    done
    if ((${#ms[@]} == 2)); then
        cmp -s "${ms[0]}/build/sign/keys.txt" "${ms[1]}/build/sign/keys.txt" || { ids "${ms[0]}"; ids "${ms[1]}"; die "the mirrors' keys.txt differ"; }
    fi
    kt=$(tables "${ms[0]}")
    [[ ${#ms[@]} == 1 || $kt == "$(tables "${ms[1]}")" ]] || { ids "${ms[0]}"; ids "${ms[1]}"; die "the mirrors' key tables differ"; }
    [[ -z $rot || $rot == "$kt" ]] ||
        { ids "${ms[0]}"; die "FUNEOS_SIGN_ROTATION $rot is not the key table hash of $who"; }
    t=$(mktemp -d)
    if ! git -C "$g" archive "$r" build/sign 2> /dev/null | tar -x -C "$t" || [[ ! -f $t/build/sign/keys.txt ]]; then
        rm -rf "${t:?}"
        die "the tag $n has no build/sign/keys.txt in $g"
    fi
    tt=$(tables "$t") || { rm -rf "${t:?}"; die "cannot hash the tag's build/sign"; }
    [[ $tt == "$kt" ]] || { ids "${ms[0]}"; ids "$t" "tag $n"; rm -rf "${t:?}"; die "$who key tables or keys.txt are not the tag's"; }
    rm -rf "${t:?}"
}
key_row() {
    local r name purpose role
    r=$(awk -v k="$kid" '$2 == k' "$ktree/build/sign/keys.txt")
    [[ -n $r && $r != *$'\n'* ]] || die "the key $kid has no row in $ktree/build/sign/keys.txt"
    read -r name _ purpose role <<< "$r"
    [[ $purpose == "$1" && $role == sign ]] ||
        die "the key $kid is $name, $purpose $role in $ktree/build/sign/keys.txt, not $1 sign"
}
ledger_open() {
    local mine bad
    (umask 077 && mkdir -p "${ledger%/*}") && chmod 700 "${ledger%/*}" || die "cannot make ${ledger%/*} (700)"
    exec 9>> "$ledger.lock"
    flock -n 9 || die "another signing holds $ledger.lock"
    have=$(copy_sum) ||
        die "the backup host ledger copy $host/$lname could not be read, or ${host%/*} holds no key backup tars; no signing without it"
    if [[ -e $ledger ]]; then
        [[ -z $first ]] || die "FUNEOS_SIGN_FIRST is set and $ledger exists; it only starts a ledger"
        [[ -s $ledger ]] ||
            die "$ledger is empty; a ledger holds a line per signing: if the backup host copy is empty too, remove both and start with FUNEOS_SIGN_FIRST"
        bad=$(awk -v n=" $1 " 'index(n, " " NF " ") == 0 || $0 !~ /^[!-~]+( [!-~]+)*$/ {print NR; exit}' "$ledger")
        [[ -z $bad ]] || die "$ledger line $bad is not a signing (want ${1// / or } fields)"
        mine=$(sha256sum < "$ledger" | cut -c1-64)
        [[ $have == "$mine" ]] ||
            die "the backup host copy $host/$lname (sha256 $have) is not $ledger ($mine); compare them and copy the one that holds every signing over the other"
        return 0
    fi
    [[ $have == none ]] ||
        die "no $ledger, the backup host holds a copy (sha256 $have): restore it ($restore), check its sha256, then sign again"
    [[ $first == "$tag" && -n $rot ]] ||
        die "no $ledger and no backup host copy $host/$lname: a first signing sets FUNEOS_SIGN_FIRST=$tag and FUNEOS_SIGN_ROTATION to the reviewed table hash"
    firstsig=1
}
ledger_hold() {
    exec 8>> "${ledger%/*}/$1.lock"
    flock -n 8 || die "another signing holds ${ledger%/*}/$1.lock"
}
ledger_newest() {
    local newest lkid lkt
    newest=$(tail -n 1 "$ledger")
    lkid=$(awk -v c="$1" '{print $c}' <<< "$newest")
    lkt=$(awk -v c="$2" '{print $c}' <<< "$newest")
    [[ $lkid =~ ^[0-9a-f]{16}$ && $lkt =~ ^[0-9a-f]{64}$ ]] || die "the newest line of $ledger is not a signing: $newest"
    [[ $lkid == "$kid" || -n $rot ]] || {
        ids "$ktree"
        die "the signing key changed since $(awk '{print $1, $2}' <<< "$newest") ($lkid to $kid); a planned rotation sets FUNEOS_SIGN_ROTATION to the reviewed table hash"
    }
    [[ $lkt == "$kt" || -n $rot ]] || {
        ids "$ktree"
        die "key tables changed since $(awk '{print $1, $2}' <<< "$newest"); a planned rotation sets FUNEOS_SIGN_ROTATION to the reviewed table hash"
    }
}
ledger_back() {
    if ((firstsig)); then
        rm -f "$ledger"
    else
        truncate -s "$1" "$ledger"
    fi
}
ledger_add() {
    local size=0 rc=0
    if [[ -e $ledger ]]; then
        size=$(stat -c %s "$ledger") || return 1
    fi
    if ! printf '%s\n' "$1" >> "$ledger" || ! chmod 600 "$ledger" ||
        [[ $(stat -c %s "$ledger") != $((size + ${#1} + 1)) || $(tail -n 1 "$ledger") != "$1" ]]; then
        ledger_back "$size"
        return 1
    fi
    new=$(sha256sum < "$ledger" | cut -c1-64)
    [[ $new =~ ^[0-9a-f]{64}$ ]] || { ledger_back "$size"; return 1; }
    copy_put "$have" || rc=$?
    if ((rc == 0)) && now=$(copy_sum) && [[ $now == "$new" ]]; then
        return 0
    fi
    now=$(copy_sum) || now=
    [[ $now != "$new" ]] || return 4
    if ((rc == 3)) || [[ $now == "$have" ]]; then
        ledger_back "$size"
        return 3
    fi
    return 2
}
ledger_again() {
    if ((firstsig)); then
        echo "run the same command again without FUNEOS_SIGN_FIRST"
    else
        echo "run the same command again"
    fi
}
ledger_why() {
    case $1 in
        1) echo "the line could not be written to $ledger: it is as it was and nothing leaves the signer" ;;
        3) echo "the backup host did not take the line (it reads ${now:-nothing}, $have at the start): $ledger is as it was and nothing leaves the signer" ;;
        4) echo "the line is in $ledger and its backup host copy, both sha256 $new, though the put or its first readback failed" ;;
        *) echo "the line stays in $ledger (sha256 $new) and the backup host reads ${now:-nothing}: once the backup host reads $new (if it still reads $have: $push)" ;;
    esac
}
ledger_line() {
    [[ -n $hl ]] || return 0
    ltag=$(awk '{print $1}' <<< "$hl")
    lseq=$(awk '{print $3}' <<< "$hl")
    [[ $lseq =~ ^[0-9]+$ && $("$repo/build/sign/fwseq.sh" "$ltag") == "$lseq" &&
        $ltag =~ ^v(0|[1-9][0-9]{0,3})\. ]] || die "bad $board line in $ledger"
    lx=${BASH_REMATCH[1]}
}
ledger_order() {
    local own=$1 what=$2 bl bs hl ltag lseq lx lw=signed x
    local -a bt=()
    bl=$(awk -v b="$board" '$2 == b && ($3 !~ /^[1-9][0-9]*$/ || length($3) > 10 ||
        $1 !~ /^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$/) {print; exit}' "$ledger") || die "cannot read $ledger"
    [[ -z $bl ]] || die "bad $board line in $ledger: $bl"
    hl=$(awk -v b="$board" '$2 == b && $3 + 0 >= m {m = $3 + 0; l = $0} END {print l}' "$ledger") ||
        die "cannot read $ledger"
    [[ -z $resign || (-n $own && $(awk '{print $5}' <<< "$own") == "$resign") ]] ||
        die "FUNEOS_SIGN_RESIGN $resign is not the .sig sha256 of the newest $tag $board signing in $ledger"
    ledger_line
    lo_high=$hl
    if [[ -n $resign ]] || { [[ -n $hl ]] && ((seq <= lseq)); }; then
        bs=$(awk -v b="$board" '$2 == b {print $1}' "$ledger" | LC_ALL=C sort -u) || die "cannot read $ledger"
        [[ -z $bs ]] || mapfile -t bt <<< "$bs"
        kind_published "$board" "$gitdir" "$tag" "${bt[@]}"
        [[ $kr_pub != *" $tag "* ]] ||
            die "github.com/seilent/funeos carries $tag for $board: a published version is never signed again" \
                "or out of order"
        hl=$(awk -v b="$board" -v p="$kr_pub" '$2 == b && index(p, " " $1 " ") && $3 + 0 >= m {m = $3 + 0; l = $0}
            END {print l}' "$ledger") || die "cannot read $ledger"
        lw=published
        ledger_line
    fi
    [[ -n $hl ]] || return 0
    x=${tag%%.*}
    ((seq > lseq)) || die "seq $seq is not above the highest $lw $board ${what}seq $lseq"
    [[ -n $what ]] || ((${x#v} <= lx + 1)) ||
        die "$tag jumps more than one major above the highest $lw $board tag $ltag"
}
