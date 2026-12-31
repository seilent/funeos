#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
unset FUNEOS_PLAYER_OUT

repo=$(cd "$(dirname "$0")/../.." && pwd)
here=$repo/build/release
base=https://funeos.com
. "$repo/build/sign/kinds.sh"
. "$repo/build/lib/kasset.sh"
. "$repo/build/lib/identity.sh"
die() {
    echo "site-publish: $*" >&2
    exit 1
}
say() { echo "site-publish: $*"; }
usage() {
    cat >&2 <<'EOF'
usage: site-publish.sh stage VERSION MIRROR_A SOURCE_DIR NOTES
       site-publish.sh stage-player VERSION MIRROR_A NOTES
       site-publish.sh stage-app ID VERSION DIR MIRROR_A
       site-publish.sh early VERSION
       site-publish.sh player VERSION
       site-publish.sh app ID VERSION
       site-publish.sh promote VERSION
       site-publish.sh notes PATH FILE
       site-publish.sh rebuild
       site-publish.sh restore
EOF
    exit 2
}

scratch=$(realpath -m "$repo/bench/out")
t=
if [[ -n ${FUNEOS_SITE_TEST:-} ]]; then
    t=$(realpath -m "$FUNEOS_SITE_TEST")
    [[ $t == "$scratch"/* && ${t#"$scratch"/} =~ ^sitepub\.[A-Za-z0-9]{6}/. ]] ||
        die "FUNEOS_SITE_TEST $FUNEOS_SITE_TEST is not under site-publish-test.sh's scratch dir $scratch/sitepub.*"
    conf=$t/site.conf sitetxt=$t/site.txt review=$t/review keys=$t/keystores
else
    conf=$HOME/.config/funeos/site.conf sitetxt=$here/site.txt review=$HOME/review/funeos/release keys=$HOME/keystores
fi
served= sstage= kept= work= bdir= lhost= ldir=
mutable=(pub/published pub/promoted pub/release-notes.md rec/placed rec/notes.log)
sitelogin= backlogin= gitco= run= tmpk=
listed=() keyids=()
declare -A lkd=() lsz=() lsh=() bman=() status=() since=() heading=()

sha() { sha256sum < "$1" | cut -c1-64; }
utc() { date -u +%Y-%m-%dT%H:%M:%SZ; }
fwseq() { "$repo/build/sign/fwseq.sh" "$1"; }
field() { awk -v k="$2" '$1 == k {print $2}' "$1/.funeos-release" 2> /dev/null; }
small() {
    case $1 in
        *.sig | *.sha256 | */published | */promoted | *.md | *.txt | */SHA256SUMS | */SHA256SUMS-* | *.html | fw/index.json | player/index.json | fw/assets/*) return 0 ;;
    esac
    return 1
}
listing() {
    local top p s h
    for top in fw apps player; do
        [[ ! -d $top ]] || find "$top" -mindepth 1 -print0
    done | LC_ALL=C sort -z | while IFS= read -r -d '' p; do
        [[ $p =~ ^[A-Za-z0-9._+/-]+$ ]] || { echo "site-publish: $what: the name $p is outside [A-Za-z0-9._+-]" >&2; return 1; }
        if [[ -L $p || ! ( -d $p || -f $p ) ]]; then
            echo "l - - $p"
        elif [[ -d $p ]]; then
            echo "d - - $p"
        else
            s=$(stat -c %s "$p")
            h=-
            ! small "$p" || h=$(sha256sum < "$p" | cut -c1-64)
            echo "f $s $h $p"
        fi
    done
}
kept_verify() {
    local d=$1 o re='^$' have want
    shift
    [[ -f $d/MANIFEST ]] || { echo "kept_verify: no $d/MANIFEST" >&2; return 1; }
    for o in "$@"; do
        re+="|  ${o//./\\.}\$"
    done
    (cd "$d" && grep -Ev "$re" MANIFEST | sha256sum -c --quiet --strict -) >&2 ||
        { echo "kept_verify: $d holds a file that is not its MANIFEST line" >&2; return 1; }
    have=$(cd "$d" && find pub rec -type f | LC_ALL=C sort)
    want=$({ sed 's/^[0-9a-f]\{64\}  //' "$d/MANIFEST"; for o in "$@"; do [[ ! -f $d/$o ]] || echo "$o"; done; } | LC_ALL=C sort -u)
    [[ $have == "$want" ]] || { echo "kept_verify: $d holds other files than its MANIFEST names" >&2; return 1; }
}
imageset() {
    (cd "$1" && find . -type f ! -name published ! -name promoted ! -name release-notes.md ! -name index.html -print0 |
        LC_ALL=C sort -z | xargs -0 -r sha256sum)
}
remote() {
    local remote_file=$run/$1.sh remote_var
    shift
    {
        printf 'set -euo pipefail\nexport LC_ALL=C\nwhat=%s\n' "${remote_file##*/}"
        for remote_var in "$@"; do
            printf '%s=%q\n' "$remote_var" "${!remote_var}"
        done
        printf 'die() {\n    echo "site-publish: $what: $*" >&2\n    exit 1\n}\n'
        declare -f small listing kept_verify imageset
        cat
    } > "$remote_file"
}
onsite() {
    local rc=0
    ssh -o BatchMode=yes "$sitelogin" "flock -n -E 75 $(printf %q "$sstage/lock") bash -s" < "$run/$1.sh" 8>&- || rc=$?
    ((rc != 75)) || die "another run holds the site lock $sstage/lock"
    return "$rc"
}
onstage() { ssh -o BatchMode=yes "$sitelogin" "bash -s" < "$run/$1.sh" 8>&-; }
onbackup() { ssh -o BatchMode=yes "$backlogin" "bash -s" < "$run/$1.sh" 8>&-; }
tosite() { rsync -a --chmod=D755,F644 "$@" 8>&-; }

conf_read() {
    local k a b x v
    local -A seen=()
    [[ -f $conf ]] || die "no $conf (site, backup, git, served, stage, kept, work, backupdir and ledger lines)"
    [[ $(stat -c %a "$conf") == 600 ]] || die "$conf is not mode 600"
    while read -r k a b x || [[ -n $k ]]; do
        [[ -z $x ]] || die "$conf: the $k line has more fields"
        if [[ -n $k ]]; then
            [[ -z ${seen[$k]:-} ]] || die "$conf: two $k lines"
            seen[$k]=1
        fi
        case $k in
            site | backup)
                [[ -z $b && $a =~ ^[A-Za-z0-9][A-Za-z0-9._-]*(@[A-Za-z0-9][A-Za-z0-9._-]*)?$ ]] || die "$conf: $k $a, want one login"
                if [[ $k == site ]]; then sitelogin=$a; else backlogin=$a; fi
                ;;
            served | stage | kept | work | backupdir)
                [[ -z $b && $a =~ ^/[A-Za-z0-9._/-]+$ && $a/ != */../* ]] || die "$conf: $k $a, want one dir"
                [[ -z $t || $(realpath -m "$a") == "$t"/* ]] || die "$conf: $k $a is not under $t"
                case $k in
                    served) served=$a ;;
                    stage) sstage=$a ;;
                    kept) kept=$a ;;
                    work) work=$a ;;
                    backupdir) bdir=$a ;;
                esac
                ;;
            ledger)
                [[ $a =~ ^[A-Za-z0-9][A-Za-z0-9._-]*(@[A-Za-z0-9][A-Za-z0-9._-]*)?$ && $b =~ ^/[A-Za-z0-9._/-]+$ && $b/ != */../* ]] ||
                    die "$conf: ledger $a $b, want a login and the dir of the signing ledger copies"
                [[ -z $t || $(realpath -m "$b") == "$t"/* ]] || die "$conf: ledger $b is not under $t"
                lhost=$a ldir=$b
                ;;
            git)
                [[ -z $b && $a =~ ^/[A-Za-z0-9._/-]+$ && $a/ != */../* ]] || die "$conf: git $a, want the funeOS checkout"
                gitco=$a
                ;;
            '') ;;
            *) die "$conf: unknown line $k" ;;
        esac
    done < "$conf"
    for v in sitelogin:site backlogin:backup gitco:git served:served sstage:stage kept:kept work:work bdir:backupdir \
        ldir:ledger; do
        k=${v%%:*}
        [[ -n ${!k} ]] || die "$conf has no ${v#*:} line"
    done
}
site_read() {
    local a b c hre='^[A-Za-z0-9][A-Za-z0-9 ._-]*$'
    [[ -f $sitetxt ]] || die "no $sitetxt"
    while read -r a b c; do
        [[ -n $a && ( -z $c || $b == held || $b == listed && $c != *' '* ) ]] || die "$sitetxt: bad line $a $b $c"
        if [[ $a == key ]]; then
            [[ $b =~ ^[0-9a-f]{16}$ ]] || die "$sitetxt: key $b, want 16 hex digits"
            keyids+=("$b")
            continue
        fi
        if [[ $a == installer ]]; then
            [[ $b =~ ^[0-9]+\.[0-9]+\.[0-9]+$ && $(fwseq "v$b") != 0 ]] ||
                die "$sitetxt: installer $b, want a version of the installer, N.N.N with no v"
            continue
        fi
        [[ $a =~ ^[a-z0-9]+$ && -z ${status[$a]:-} ]] || die "$sitetxt: board $a"
        case $b in
            listed) listed+=("$a") ;;
            held)
                [[ $c =~ $hre ]] || die "$sitetxt: $a held '$c', want held and the heading of its release notes section"
                heading[$a]=$c
                ;;
            *) die "$sitetxt: $a $b, want listed or held" ;;
        esac
        status[$a]=$b since[$a]=0
        if [[ $b == listed && -n $c ]]; then
            since[$a]=$(fwseq "$c")
            [[ ${since[$a]} != 0 ]] || die "$sitetxt: $a listed from $c, outside fwseq.sh's rule or seq 0"
        fi
    done < "$sitetxt"
    ((${#listed[@]})) || die "$sitetxt lists no board"
}
boards_for() {
    local b
    for b in "${listed[@]}"; do
        ((since[$b] > $1)) || echo "$b"
    done
}
inkeys() {
    local k
    for k in "${keyids[@]}"; do
        [[ $k != "$1" ]] || return 0
    done
    return 1
}
held_notes() {
    local b
    for b in "${!heading[@]}"; do
        ! awk -v h="## ${heading[$b]}" 'index($0, h) == 1 {f = 1} END {exit !f}' "$1" ||
            die "$1 has a ## ${heading[$b]} section while the $b is held ($sitetxt)"
    done
}
cleanup() {
    local rc=$? ids
    trap - EXIT
    [[ -z $tmpk ]] || rm -rf "${tmpk:?}"
    ids=$(grep -E '^[0-9]{8}T[0-9]{6}Z-[0-9]+$' "$work/stages.txt" 2> /dev/null | LC_ALL=C sort -u | tr '\n' ' ' || true)
    if [[ -n $ids ]]; then
        remote clean sstage ids <<'EOF'
read -r -a all <<< "$ids"
for i in "${all[@]}"; do
    [[ $i =~ ^[0-9]{8}T[0-9]{6}Z-[0-9]+$ ]] || continue
    rm -rf "${sstage:?}/run-$i"
done
EOF
        if (onsite clean) > /dev/null 2>&1; then
            : > "$work/stages.txt"
        else
            echo "site-publish: the site stage dirs of $ids stay listed in $work/stages.txt for the next run" >&2
        fi
    fi
    rm -rf "${run:?}"
    exit "$rc"
}
start() {
    conf_read
    site_read
    mkdir -p "$work"
    exec 8>> "$work/lock"
    flock -n 8 || die "another run holds $work/lock"
    id=$(date -u +%Y%m%dT%H%M%SZ)-$$
    run=$work/run-$id
    mkdir "$run"
    echo "$id" >> "$work/stages.txt"
    trap cleanup EXIT
}

pull() {
    remote pull served sstage id <<'EOF'
r=$sstage/run-$id
mkdir -p "$r"
rm -rf "${r:?}/pull"
mkdir "$r/pull"
cd "$served"
listing > "$r/pull/list.txt"
awk '$1 == "f" && $3 != "-" && $4 !~ /(^|\/)index\.html$/ && $4 !~ /^fw\/(assets|release|early)\// &&
    ($4 ~ /^fw\/[^\/]+\/./ || $4 ~ /^apps\/[^\/]+\/[^\/]+\/./ || $4 ~ /^player\/[^\/]+\/./) {print $4}' "$r/pull/list.txt" | while read -r p; do
    cp --parents "$p" "$r/pull/"
done
tar -C "$r/pull" -cf - .
EOF
    onsite pull > "$run/pull.tar" || die "the site read failed"
    rm -rf "${run:?}/pull"
    mkdir "$run/pull"
    tar -x -C "$run/pull" -f "$run/pull.tar"
    rm -f "${run:?}/pull.tar"
    [[ -z $(find "$run/pull" ! -type f ! -type d -print -quit) ]] || die "the site read holds something other than files and dirs"
    [[ -z $(find "$run/pull" -type f -links +1 -print -quit) ]] || die "the site read holds a hard link"
    [[ -f $run/pull/list.txt ]] || die "the site read has no list"
    lkd=() lsz=() lsh=()
    local k s h p f
    while read -r k s h p; do
        [[ $k =~ ^[fdl]$ && $s =~ ^([0-9]+|-)$ && $h =~ ^([0-9a-f]{64}|-)$ && $p =~ ^(fw|apps|player)(/[A-Za-z0-9._+-]+)+$ &&
            /$p/ != */./* && /$p/ != */../* && -z ${lkd[$p]:-} ]] || die "the site list holds a bad line: $k $s $h $p"
        lkd[$p]=$k lsz[$p]=$s lsh[$p]=$h
    done < "$run/pull/list.txt"
    while IFS= read -r -d '' f; do
        [[ $f != list.txt ]] || continue
        [[ ${lkd[$f]:-} == f && ${lsh[$f]} != - && $(sha "$run/pull/$f") == "${lsh[$f]}" &&
            $(stat -c %s "$run/pull/$f") == "${lsz[$f]}" ]] || die "the site read's $f is not its list line"
    done < <(cd "$run/pull" && find . -type f -printf '%P\0')
    mkdir -p "$run/pull/fw" "$run/pull/apps" "$run/pull/player"
}
backups() {
    remote manifests bdir <<'EOF'
cd "$bdir"
for d in fw/* apps/*/* player/*; do
    [[ -d $d ]] || continue
    echo "== $d"
    if [[ -f $d/MANIFEST ]]; then
        cat "$d/MANIFEST"
    else
        echo none
    fi
done
EOF
    onbackup manifests > "$run/backups.txt" || die "the backup read failed"
    bman=()
    local line cur=
    while IFS= read -r line; do
        if [[ $line == "== "* ]]; then
            cur=${line#== }
            [[ $cur =~ ^((fw|player)/v[0-9.]+|apps/[a-z0-9]+/[0-9]+)$ ]] || die "the backup holds $cur"
            bman[$cur]=
            continue
        fi
        [[ -n $cur ]] || die "the backup read starts with $line"
        bman[$cur]+=$line$'\n'
    done < "$run/backups.txt"
}
vpaths() {
    local x
    {
        for x in "${!lkd[@]}"; do
            [[ ${lkd[$x]} == d ]] || continue
            if [[ $x =~ ^fw/[^/]+$ && ! $x =~ ^fw/(assets|release|early)$ ]] || [[ $x =~ ^(apps/[^/]+|player)/[^/]+$ ]]; then
                echo "$x"
            fi
        done
        [[ ! -d $kept/fw ]] || (cd "$kept" && find fw -mindepth 1 -maxdepth 1 -type d ! -name '.*')
        [[ ! -d $kept/apps ]] || (cd "$kept" && find apps -mindepth 2 -maxdepth 2 -type d ! -name '.*' ! -path 'apps/.*')
        [[ ! -d $kept/player ]] || (cd "$kept" && find player -mindepth 1 -maxdepth 1 -type d ! -name '.*')
    } | LC_ALL=C sort -u
}
kept_list() {
    local k=$1 p=$2 r h
    while IFS= read -r -d '' r; do
        h=-
        ! small "$p/$r" || h=$(sha "$k/pub/$r")
        echo "f $(stat -c %s "$k/pub/$r") $h $r"
    done < <(cd "$k/pub" && find . -type f -printf '%P\0' | LC_ALL=C sort -z)
}
kept_off() {
    local k=$1 f m x files man
    [[ -f $k/MANIFEST ]] || { echo other; return 0; }
    files=$(cd "$k" && find pub rec -type f | LC_ALL=C sort)
    man=$(sed 's/^[0-9a-f]\{64\}  //' "$k/MANIFEST" | LC_ALL=C sort)
    for f in $(comm -3 <(echo "$files") <(echo "$man") | tr -d '\t'); do
        x=other
        for m in "${mutable[@]}"; do
            [[ $f != "$m" ]] || x=$f
        done
        echo "$x"
    done
    for f in "${mutable[@]}"; do
        [[ -f $k/$f ]] || continue
        m=$(awk -v p="$f" '$2 == p {print $1}' "$k/MANIFEST")
        [[ -z $m || $m == "$(sha "$k/$f")" ]] || echo "$f"
    done
}
verb_for() {
    local p=$1 n c= v=${1##*/}
    shift
    for n in "$@"; do
        case $n in
            pub/published | rec/placed) n=place ;;
            pub/promoted) n=promote ;;
            pub/release-notes.md | rec/notes.log) n=notes ;;
            *) return 1 ;;
        esac
        [[ -z $c || $c == "$n" ]] || return 1
        c=$n
    done
    case $c in
        place)
            case $p in
                fw/*) echo "early $v" ;;
                player/*) echo "player $v" ;;
                *) echo "app $(appargs "$p")" ;;
            esac
            ;;
        promote) echo "promote $v" ;;
        notes) echo "notes $p FILE" ;;
        *) return 1 ;;
    esac
}
inman() { [[ $(awk -v p="$2" '$2 == p {print $1}' "$1/MANIFEST" 2> /dev/null) == "$(sha "$1/$2")" ]]; }
appargs() {
    local x=${1#apps/}
    echo "${x%/*} ${x#*/}"
}
pathstate() {
    local p=$1 k=$kept/$1 x r s h lacks= differs= extra= place off vcmd own b name jb= jf=
    local -A kf=() ks=() sf=() ss=()
    local -a ahead=() behind=() la ja
    ps= pv= pw= pj=
    case $p in
        fw/*) vcmd="early ${p#fw/}" ;;
        player/*) vcmd="player ${p#player/}" ;;
        *) vcmd="app $(appargs "$p")" ;;
    esac
    if [[ ${lkd[$p]:-} != d ]]; then
        if [[ -f $k/rec/placed ]]; then
            ps=behind pv=restore pw="placed in the kept copy, the site lacks $p"
        else
            ps=none
        fi
        return 0
    fi
    if [[ ! -d $k ]]; then
        ps=fault pw="$p is on the site with no kept dir $k (restore brings a lost kept dir back from the backup copy)"
        return 0
    fi
    while read -r _ s h r; do
        kf[$r]=$s ks[$r]=$h
    done < <(kept_list "$k" "$p")
    for x in "${!lkd[@]}"; do
        [[ $x == "$p"/* && ${lkd[$x]} != d ]] || continue
        [[ ${lkd[$x]} == f ]] || { ps=fault pw="$x on the site is not a regular file"; return 0; }
        r=${x#"$p"/}
        [[ $r != index.html && $r != */index.html ]] || continue
        sf[$r]=${lsz[$x]} ss[$r]=${lsh[$x]}
    done
    for r in "${!kf[@]}"; do
        case $r in published | promoted | release-notes.md) continue ;; esac
        if [[ -z ${sf[$r]+x} ]]; then
            lacks+=" $r"
        elif [[ ${sf[$r]} != "${kf[$r]}" || ${ss[$r]} != "${ks[$r]}" ]]; then
            differs+=" $r"
        fi
    done
    for r in "${!sf[@]}"; do
        case $r in published | promoted | release-notes.md) continue ;; esac
        [[ -n ${kf[$r]+x} ]] || extra+=" $r"
    done
    if [[ -n $differs || -n $extra ]]; then
        ps=fault pw="$p on the site and in the kept copy differ:${differs:+ differs$differs}${extra:+, the kept copy lacks$extra}"
        return 0
    fi
    if [[ ! -f $k/rec/placed ]]; then
        if [[ -n $lacks || -z ${sf[published]+x} || -n ${sf[promoted]+x} || -n ${kf[promoted]+x} ]] ||
            [[ ${ss[release-notes.md]-none} != "${ks[release-notes.md]-none}" ]]; then
            ps=fault pw="$p is on the site, not placed in the kept copy, and its files are not the kept ones"
            return 0
        fi
        ps=ahead pv=$vcmd pw="$p is on the site, the kept copy not placed"
        return 0
    fi
    if [[ -n $lacks ]]; then
        while read -r b name; do
            [[ -z ${sf[$name]+x} && -z ${sf[$name.sig]+x} && -z ${sf[$name.sha256]+x} ]] || continue
            jb+=" $b" jf+=" $name $name.sig $name.sha256"
            [[ ! -f $k/pub/source/SHA256SUMS-$b ]] ||
                jf+=" source/SHA256SUMS-$b$(sed 's/^[0-9a-f]\{64\}  / source\//' "$k/pub/source/SHA256SUMS-$b" | tr -d '\n')"
        done < <(case $p in fw/*) boards_of "$k" ;; player/*) players_of "$k" ;; esac)
        read -r -a la <<< "$lacks"
        read -r -a ja <<< "$jf"
        if [[ -n $jb && $(printf '%s\n' "${la[@]}" | LC_ALL=C sort) == "$(printf '%s\n' "${ja[@]}" | LC_ALL=C sort)" ]]; then
            ahead+=(join)
            pj=${jb# }
        else
            behind+=("the site lacks$lacks")
        fi
    fi
    for place in published promoted release-notes.md; do
        if [[ -n ${sf[$place]+x} && -n ${kf[$place]+x} ]]; then
            [[ ${ss[$place]} == "${ks[$place]}" ]] && continue
            case $place in
                release-notes.md) ahead+=(notes) ;;
                published | promoted)
                    if inman "$k" "pub/$place"; then
                        ps=fault pw="$p/$place on the site is not the kept one"
                        return 0
                    fi
                    if [[ $place == published ]]; then ahead+=(place); else ahead+=(promote); fi
                    ;;
            esac
        elif [[ -n ${sf[$place]+x} ]]; then
            case $place in
                promoted) ahead+=(promote) ;;
                release-notes.md) ahead+=(notes) ;;
                *) ps=fault pw="$p/published is on the site, not in the kept copy"; return 0 ;;
            esac
        elif [[ -n ${kf[$place]+x} ]]; then
            behind+=("the site lacks $place")
        fi
    done
    if ((${#ahead[@]} && ${#behind[@]})) || ((${#ahead[@]} > 1)); then
        ps=fault pw="$p is ahead of the kept copy (${ahead[*]}) and behind it (${behind[*]})"
        return 0
    fi
    if ((${#ahead[@]})); then
        case ${ahead[0]} in
            place) ps=ahead pv=$vcmd pw="$p published on the site is not yet the kept one" ;;
            promote) ps=ahead pv="promote ${p##*/}" pw="$p is promoted on the site, not in the kept copy" ;;
            notes) ps=ahead pv="notes $p FILE" pw="$p notes on the site are not the kept ones" ;;
            join) ps=ahead pv=$vcmd pw="$p in the kept copy holds $pj, joined and not on the site" ;;
        esac
        return 0
    fi
    if ((${#behind[@]})); then
        ps=behind pv=restore pw="$p: ${behind[*]}"
        return 0
    fi
    mapfile -t off < <(kept_off "$k" | LC_ALL=C sort -u)
    if ((${#off[@]})); then
        own=$(verb_for "$p" "${off[@]}") || { ps=fault pw="$k does not hold its MANIFEST (${off[*]})"; return 0; }
        ps=ahead pv=$own pw="$k stopped inside its step 3 (${off[*]} against its MANIFEST)"
        return 0
    fi
    if [[ ${bman[$p]-none} != "$(cat "$k/MANIFEST")"$'\n' ]]; then
        mapfile -t off < <(comm -3 <(printf '%s' "${bman[$p]-}" | LC_ALL=C sort) <(LC_ALL=C sort "$k/MANIFEST") |
            tr -d '\t' | sed 's/^[0-9a-f]\{64\}  //' | LC_ALL=C sort -u)
        own=$(verb_for "$p" "${off[@]}") || own=
        if [[ -z $own ]]; then
            if [[ -f $k/pub/promoted ]]; then own="promote ${p##*/}"; else own=$vcmd; fi
        fi
        ps=ahead pv=$own pw="the backup copy of $p is not the kept one"
        return 0
    fi
    ps=same
}
allstates() {
    local skip=$1 mode=$2 p bad=0
    behind_paths=()
    for p in $(vpaths); do
        [[ $p != "$skip" ]] || continue
        pathstate "$p"
        case $ps in
            none | same) ;;
            behind)
                if [[ $mode == restore ]]; then
                    behind_paths+=("$p")
                else
                    echo "site-publish: $pw: run restore" >&2
                    bad=1
                fi
                ;;
            ahead)
                echo "site-publish: $pw: run $pv again" >&2
                bad=1
                ;;
            *)
                echo "site-publish: $pw" >&2
                bad=1
                ;;
        esac
    done
    return "$bad"
}
above() {
    local kind=$1 me=$2 seq=$3 x n s
    for x in $(vpaths); do
        if [[ $kind == fw ]]; then
            [[ $x == fw/* || $x == player/* ]] || continue
        else
            [[ $x == "apps/$kind/"* ]] || continue
        fi
        n=${x##*/}
        [[ $n != "$me" ]] || continue
        [[ ${lkd[$x]:-} == d || -f $kept/$x/rec/placed ]] || continue
        if [[ $kind == fw ]]; then
            s=$(fwseq "$n")
            [[ $s != 0 ]] || continue
        else
            [[ $n =~ ^[0-9]+$ ]] || continue
            s=$((10#$n))
        fi
        ((seq > s)) || die "$x (seq $s) is placed or on the site, at or above seq $seq"
    done
}

backup_state() {
    local p=$1
    remote bstate bdir p <<'EOF'
d=$bdir/$p
if [[ ! -d $d ]]; then
    echo absent
    exit 0
fi
cd "$d"
echo "== manifest"
[[ ! -f MANIFEST ]] || cat MANIFEST
echo "== files"
find pub rec -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum
EOF
    onbackup bstate > "$run/bstate" || die "the backup read of $p failed"
}
backup_sync() {
    local p=$1 k=$kept/$1 man files line h f m
    kept_verify "$k" || die "the kept copy $k does not hold its MANIFEST, so nothing is copied to the backup"
    backup_state "$p"
    if [[ $(head -n 1 "$run/bstate") != absent ]]; then
        man=$(sed -n '/^== manifest$/,/^== files$/p' "$run/bstate" | sed '1d;$d')
        files=$(sed -n '/^== files$/,$p' "$run/bstate" | sed 1d)
        [[ $man != "$(cat "$k/MANIFEST")" || $files != "$(cat "$k/MANIFEST")" ]] || return 0
        while read -r h f; do
            [[ -n $f ]] || continue
            m=$(awk -v p="$f" '$2 == p {print $1}' "$k/MANIFEST")
            [[ $m == "$h" || $f == pub/release-notes.md || $f == rec/notes.log ]] ||
                die "the backup copy $backlogin:$bdir/$p holds $f other than the kept copy, not by being behind: read both"
        done <<< "$files"
    fi
    remote bmkdir bdir p <<'EOF'
mkdir -p "$bdir/$p"
EOF
    onbackup bmkdir || die "cannot make $bdir/$p on the backup"
    rsync -a --exclude='/.*' "$k/" "$backlogin:$bdir/$p/" 8>&- || die "the copy of $k to the backup failed"
    backup_state "$p"
    man=$(sed -n '/^== manifest$/,/^== files$/p' "$run/bstate" | sed '1d;$d')
    files=$(sed -n '/^== files$/,$p' "$run/bstate" | sed 1d)
    [[ $man == "$(cat "$k/MANIFEST")" && $files == "$(cat "$k/MANIFEST")" ]] ||
        die "the backup copy $backlogin:$bdir/$p does not read back as $k"
    say "backup copy of $p brought up"
}
backup_verify() {
    local p=$1
    shift
    local own="$*"
    remote bverify bdir p own <<'EOF'
read -r -a o <<< "$own"
kept_verify "$bdir/$p" "${o[@]}"
EOF
    onbackup bverify
}
manifest_write() {
    local k=$1
    (cd "$k" && find pub rec -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) > "$k/.MANIFEST.tmp" ||
        die "cannot write $k/MANIFEST"
    mv -f "$k/.MANIFEST.tmp" "$k/MANIFEST"
}
kept_start() {
    local p=$1 k=$kept/$1
    shift
    kept_verify "$k" "$@" || die "the kept copy $k does not hold its MANIFEST: a file changed since the last check, read it first"
    if kept_verify "$k" 2> /dev/null; then
        backup_sync "$p"
    fi
}
kept_pre() {
    local p=$1
    shift
    kept_verify "$kept/$p" "$@" ||
        die "the kept copy $kept/$p does not hold its old MANIFEST: a file changed since the last check, nothing is written"
    backup_verify "$p" "$@" ||
        die "the backup copy of $p does not hold its old MANIFEST: a file changed since the last check, nothing is written"
}
put() {
    cp "$1" "$2/.put.tmp"
    chmod 644 "$2/.put.tmp"
    mv -f "$2/.put.tmp" "$2/$3"
}
utcline() {
    [[ $(wc -l < "$1") == 1 && $(head -n 1 "$1") =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] ||
        die "$2 is not one UTC line"
}

expect() {
    local p=$1 b=${1##*/} e
    ecache= etype=
    e=${b##*.}
    [[ $b == *.* ]] || e=
    case $p in
        fw/*)
            case $e in
                html) etype=text/html ;;
                css) etype=text/css ;;
                js) etype=application/javascript ;;
                json) etype=application/json ;;
                md | sha256) etype=text/plain ;;
                upt | upg | sig) etype=application/octet-stream ;;
                ttf) etype=font/ttf ;;
                png) etype=image/png ;;
                *) etype=text/plain ;;
            esac
            if [[ $p == fw/index.json || $p == fw/assets/* || $p == */ || $e == html || $b == release-notes.md ]]; then
                ecache=no-cache
                [[ $p != */ ]] || etype=text/html
            elif [[ $p =~ ^fw/v[0-9][^/]*/source/[^/]+$ ]]; then
                ecache="public, max-age=604800"
                case $e in
                    gz) etype=application/gzip ;;
                    xz) etype=application/x-xz ;;
                    bz2) etype=application/x-bzip2 ;;
                    rpm) etype=application/x-rpm ;;
                    *) etype=application/octet-stream ;;
                esac
            elif [[ $p =~ ^fw/v[0-9][^/]*/[^/]+\.(upt|upg|sig|sha256)$ ]]; then
                ecache="public, max-age=604800"
            fi
            ;;
        apps/*)
            case $e in
                html) etype=text/html ;;
                md | sha256 | txt) etype=text/plain ;;
                gz) etype=application/gzip ;;
                xz) etype=application/x-xz ;;
                *) etype=application/octet-stream ;;
            esac
            if [[ $p == */ || $e == html || $b == release-notes.md ]]; then
                ecache=no-cache
                [[ $p != */ ]] || etype=text/html
            elif [[ $p =~ ^apps/[a-z0-9]+/[0-9]+/[^/]+$ ]]; then
                ecache="public, max-age=604800"
            fi
            ;;
        player/*)
            case $e in
                html) etype=text/html ;;
                json) etype=application/json ;;
                md | sha256) etype=text/plain ;;
                fnpl | sig) etype=application/octet-stream ;;
                *) etype=text/plain ;;
            esac
            if [[ $p == player/index.json || $p == player/index.json.sig || $p == */ || $e == html || $b == release-notes.md ]]; then
                ecache=no-cache
                [[ $p != */ ]] || etype=text/html
            elif [[ $p =~ ^player/v[0-9][^/]*/[^/]+\.(fnpl|sig|sha256)$ ]]; then
                ecache="public, max-age=604800"
            fi
            ;;
        *) die "no header rule for $p" ;;
    esac
}
hv() { tr -d '\r' < "$2" | awk -v k="$1" 'tolower(substr($0, 1, length(k) + 1)) == k ":" {v = substr($0, length(k) + 2); sub(/^ +/, "", v)} END {print v}'; }
fetch() {
    local u=$base/$1 h=$run/headers code got
    code=$(curl -sS --max-time 600 -D "$h" -o "$2" -w '%{http_code}' "$u") || die "the read back of $u failed"
    [[ $code == 200 ]] || die "$u answers $code"
    expect "$1"
    got=$(hv content-type "$h")
    [[ ${got%%;*} == "$etype" ]] || die "$u is served as ${got:-no type}, want $etype"
    [[ $(hv cache-control "$h") == "$ecache" ]] || die "$u Cache-Control is '$(hv cache-control "$h")', want '$ecache'"
    [[ $(hv x-content-type-options "$h") == nosniff && -n $(hv x-frame-options "$h") && -n $(hv x-xss-protection "$h") ]] ||
        die "$u lacks the headers of funeos-dl-headers.conf"
}
readback() {
    local p=$1 f
    shift
    while IFS= read -r -d '' f; do
        fetch "$p/$f" "$run/got"
        [[ $(sha "$run/got") == "$(sha "$kept/$p/pub/$f")" ]] || die "$base/$p/$f is not the kept file"
        rm -f "${run:?}/got"
    done < <(cd "$kept/$p/pub" && find . -type f "$@" -printf '%P\0' | LC_ALL=C sort -z)
}
channel() {
    python3 -c 'import json, sys
o = json.load(open(sys.argv[1]))
print(next((c for c in ("release", "early") for e in o[c] if e["version"] == sys.argv[2]), "none"))' "$1" "$2"
}
stage_dir() {
    local p=$1
    remote mkstage sstage id p <<'EOF'
mkdir -p "$sstage/run-$id/${p%/*}"
rm -rf "${sstage:?}/run-$id/$p"
EOF
    onstage mkstage || die "cannot make the site stage dir of $p"
}
public() {
    local v=$1 k=$2 tag want r b rec
    local -a refs=()
    while read -r b _; do
        refs+=("refs/board/$b/$v")
    done < <(if [[ $k == "$kept"/player/* ]]; then players_of "$k"; else boards_of "$k"; fi)
    kind_remote "$run" "refs/tags/$v^{}" "${refs[@]}" || die "$kr_err"
    tag=$(awk -v n="refs/tags/$v^{}" '$2 == n {print $1}' <<< "$kr_out")
    [[ -n $tag ]] || die "github.com/seilent/funeos has no public tag $v"
    while read -r b _; do
        rec=$k/rec/sums-$b.txt
        [[ $k != "$kept"/player/* ]] || rec=$k/rec/sums-$b-player.txt
        r=$(awk '$1 == "rev" {print $2}' "$rec")
        want=$(kind_public_rev "$kr_out" "$b" "$v")
        want=${want%% *}
        [[ $r == "$want" ]] || die "$rec names rev ${r:-none}, the public commit of $b $v is $want"
    done < <(if [[ $k == "$kept"/player/* ]]; then players_of "$k"; else boards_of "$k"; fi)
}
entry_boards() {
    python3 -c 'import json, sys
o = json.load(open(sys.argv[1]))
print(" ".join(sorted(next((e["boards"] for c in ("release", "early") for e in o[c] if e["version"] == sys.argv[2]), {}))))' "$1" "$2"
}
boards_of() { (cd "$1/rec" && for f in sums-*.txt; do [[ -f $f ]] && b=${f#sums-} && echo "${b%.txt} $(awk 'NR == 1 {print $2}' "$f")"; done); }
players_of() { (cd "$1/rec" && for f in sums-*-player.txt; do [[ -f $f ]] && b=${f#sums-} && b=${b%-player.txt} && echo "$b $b-player.fnpl"; done); }

feed_back() {
    remote feedread bdir <<'EOF'
if [[ -f $bdir/player/feed.txt ]]; then
    echo have
    cat "$bdir/player/feed.txt"
else
    echo absent
fi
EOF
    onbackup feedread > "$run/feedb" || die "the backup read of player/feed.txt failed"
    sed 1d "$run/feedb" > "$run/feedb.txt"
}
feed_sync() {
    local f=$kept/player/feed.txt
    feed_back
    if [[ $(head -n 1 "$run/feedb") == have ]]; then
        [[ -f $f ]] || die "no $f, and the backup holds $backlogin:$bdir/player/feed.txt: run restore"
        ! cmp -s "$run/feedb.txt" "$f" || return 0
        cmp -s "$run/feedb.txt" <(head -c "$(stat -c %s "$run/feedb.txt")" "$f") ||
            die "the backup copy $backlogin:$bdir/player/feed.txt is not $f or a start of it: read both"
    elif [[ ! -f $f ]]; then
        return 0
    fi
    remote bfeeddir bdir <<'EOF'
mkdir -p "$bdir/player"
EOF
    onbackup bfeeddir || die "cannot make $bdir/player on the backup"
    rsync -a "$f" "$backlogin:$bdir/player/feed.txt" 8>&- || die "the copy of $f to the backup failed"
    feed_back
    [[ $(head -n 1 "$run/feedb") == have ]] && cmp -s "$run/feedb.txt" "$f" ||
        die "the backup copy $backlogin:$bdir/player/feed.txt does not read back as $f"
    say "backup copy of player/feed.txt brought up"
}
feedform() { ! grep -qvE '^[0-9a-f]{64} [0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z [0-9a-f]{64}$' "$1"; }
feed_record() {
    local built f=$kept/player/feed.txt
    built=$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["built"])' "$1") || die "$1 has no built"
    {
        [[ ! -f $f ]] || cat "$f"
        printf '%s %s %s\n' "$(sha "$1")" "$built" "$(sha "$2")"
    } > "$f.tmp"
    feedform "$f.tmp" || die "$f.tmp holds a line other than LISTSHA BUILT SIGSHA"
    mv -f "$f.tmp" "$f"
    feed_sync
}
feed_published() {
    local f=$kept/player/feed.txt k=$kept/player/index.json s=${lsh[player/index.json]:-} last=
    [[ -z ${lkd[player/index.json]:-} || ${lkd[player/index.json]} == f && $s != - ]] ||
        die "player/index.json on the site is not a regular file"
    mkdir -p "$kept/player"
    feed_sync
    if [[ -f $f ]]; then
        feedform "$f" || die "$f holds a line other than LISTSHA BUILT SIGSHA"
        last=$(tail -n 1 "$f")
    fi
    if [[ -n $s && $s != "${last%% *}" ]]; then
        [[ -f $k && -f $k.sig && $s == "$(sha "$k")" && ${lsh[player/index.json.sig]:-} == "$(sha "$k.sig")" ]] ||
            die "the served player/index.json is not the last list of $f, nor the pair $k the last rebuild sent: read both"
        feed_record "$k" "$k.sig"
        last=$(tail -n 1 "$f")
        say "rebuild: the pair the last rebuild sent is on the site, its line added to $f"
    fi
    pub=1970-01-01T00:00:00Z
    [[ -z $last ]] || read -r _ pub _ <<< "$last"
}

rebuild() {
    local f x d built pub gl=$run/lists pem=$keys/funeos-feed-1/funeos-feed-1.pem
    backups
    pull
    allstates "" all || die "rebuild stops: a path above is ahead of or behind the kept copy, or a fault"
    rm -rf "${gl:?}"
    mkdir -p "$gl/fw"
    python3 "$here/fwlist.py" build --site "$sitetxt" --fw "$run/pull/fw" --list "$run/pull/list.txt" --out "$gl/fw/index.json" ||
        die "fwlist.py refuses the site's version dirs"
    feed_published
    for d in "$run"/pull/fw/* "$run"/pull/player/*; do
        [[ -d $d ]] || continue
        x=${d#"$run"/pull/}
        [[ ! -e $d/notes.txt ]] || die "the site read holds $x/notes.txt"
        [[ -f $kept/$x/rec/notes.txt ]] || die "no $kept/$x/rec/notes.txt for the feed entry of $x"
        inman "$kept/$x" rec/notes.txt || die "$kept/$x/rec/notes.txt is not its MANIFEST line"
        cp "$kept/$x/rec/notes.txt" "$d/notes.txt"
    done
    mkdir -p "$gl/player"
    built=$(utc)
    python3 "$here/fwlist.py" player --site "$sitetxt" --tree "$run/pull" --list "$run/pull/list.txt" --built "$built" \
        --out "$gl/player/index.json" || die "fwlist.py refuses the site's version dirs for the feed"
    [[ -f $pem && ! -L $pem ]] || die "no feed key $pem"
    python3 "$repo/build/sign/fwstate.py" feedsign ${t:+--test} --key "$pem" --list "$gl/player/index.json" --published "$pub" \
        --out "$gl/player/index.json.sig" || die "feedsign refuses the feed"
    put "$gl/player/index.json" "$kept/player" index.json
    put "$gl/player/index.json.sig" "$kept/player" index.json.sig
    remote rbstage sstage id <<'EOF'
rm -rf "${sstage:?}/run-$id/lists"
mkdir -p "$sstage/run-$id/lists"
EOF
    onstage rbstage || die "cannot make the site stage dir for the lists"
    tosite "$gl/" "$sitelogin:$sstage/run-$id/lists/" || die "the copy of the lists to the site stage failed"
    remote rebuild-move served sstage id <<'EOF'
r=$sstage/run-$id
cd "$served"
listing > "$r/now.txt"
cmp -s "$r/now.txt" "$r/pull/list.txt" || die "the site changed since the read: $(diff "$r/pull/list.txt" "$r/now.txt" | grep '^[<>]' | head -n 3 | tr '\n' ' ')"
for f in fw/index.json player/index.json.sig player/index.json; do
    mkdir -p "$served/$(dirname "$f")"
    mv -T "$r/lists/$f" "$served/$f"
done
EOF
    onsite rebuild-move || die "rebuild stopped before or while it moved the lists"
    for f in fw/index.json player/index.json.sig player/index.json; do
        fetch "$f" "$run/got"
        cmp -s "$run/got" "$gl/$f" || die "$base/$f is not the one rebuild wrote"
    done
    rm -f "${run:?}/got"
    feed_record "$gl/player/index.json" "$gl/player/index.json.sig"
    say "rebuild: fw/index.json, player/index.json.sig and player/index.json read back, the feed built $built"
}

kept_ledger() {
    klf= klk=
    if [[ -f $1/rec/ledger-$2.txt ]]; then
        klf=$1/rec/ledger-$2.txt
        [[ $1 != "$kept"/fw/* ]] || klk=$(cat "$1/rec/kind-$2.txt") || die "no $1/rec/kind-$2.txt beside $klf"
    elif [[ -f $1/rec/ledger.txt && ! -e $1/rec/kind-$2.txt ]]; then
        klf=$1/rec/ledger.txt
        [[ $1 != "$kept"/fw/* ]] || klk=V1Ota
    else
        die "$1 has no ledger record of $2"
    fi
}
refcheck() {
    local h
    h=$(awk '$1 == "rev" {print $2}' "$3" 2> /dev/null || true)
    [[ -z $h || $h == "$(kind_board_rev "$gitco" "$1" "$2")" ]] || git -C "$gitco" rev-parse --verify -q "refs/board/$1/$2^{commit}" > /dev/null ||
        die "$3 names rev $h for $1, and $gitco has no refs/board/$1/$2: fetch refs/board/$1/$2 into $gitco"
}
kept_rel() {
    local f=$2/rec/.funeos-release-$3
    [[ -f $f ]] || f=$2/rec/.funeos-release
    cmp -s "$1/.funeos-release" "$f" || die "$f is not $1's"
}
kept_join() {
    local k=$1 old=${1%/*}/.${1##*/}.$id.old
    chmod -R u=rwX,go=rX "$tmpk"
    manifest_write "$tmpk"
    kept_verify "$tmpk" || die "the joined copy $tmpk does not hold its MANIFEST"
    [[ -z $(grep -vxFf "$tmpk/MANIFEST" "$k/MANIFEST") ]] || die "the joined copy $tmpk changes a file of $k"
    mv -T "$k" "$old"
    if ! mv -T "$tmpk" "$k"; then
        mv -T "$old" "$k"
        die "the joined copy $tmpk did not move into $k, which is back as it was"
    fi
    tmpk=
    rm -rf "${old:?}"
}
stage() {
    [[ $# == 4 ]] || usage
    local v=$1 a s notes seq rev k b f bf name names kind r sumf h fs ss kid sb sv sseq ssize ssha rec iso line tree tr n pin pins bt nsrc mtp
    local cs kt
    local srcsum src join=0 kern=0 ups= e x
    local -a bs=() kb=() jadd=()
    local -A fname=() fdir=() fkind=() fsum=() ssum=() rsum=() jsum=()
    seq=$(fwseq "$v")
    [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
    a=$(cd "$2" && pwd) || die "no mirror $2"
    s=$(cd "$3" && pwd) || die "no source dir $3"
    notes=$(realpath -e "$4") && [[ -f $notes ]] || die "no notes $4"
    pull
    [[ $(field "$a" version) == "$v" ]] || die "$a/.funeos-release names $(field "$a" version), not $v"
    git -C "$gitco" rev-parse --verify -q "$v^{commit}" > /dev/null || die "no tag $v in $gitco"
    rev=$(field "$a" rev)
    [[ $rev =~ ^[0-9a-f]{40}$ ]] || die "$a/.funeos-release names no rev"
    tree=$run/tree-$v
    mkdir "$tree"
    kt=$(git -C "$gitco" ls-tree --name-only "$v" build/release/kinds.txt) || die "no git ls-tree $v in $gitco"
    git -C "$gitco" archive "$v" build/sign build/release/changes.txt ${kt:+"$kt"} | tar -x -C "$tree" ||
        die "no build/sign and build/release/changes.txt${kt:+ and $kt} in git archive $v"
    python3 "$tree/build/sign/fwstate.py" imgchanges --changes "$tree/build/release/changes.txt" --seq "$seq" --out "$run/changes" ||
        die "git archive $v's build/release/changes.txt does not pass fwstate.py's change line rules"
    awk -v v="$v" '$1 == v' "$run/changes" > "$run/notes.txt"
    [[ -s $run/notes.txt ]] || die "git archive $v's build/release/changes.txt has no $v line"
    ssh -o BatchMode=yes "$lhost" "cat $(printf %q "$ldir/signed.txt")" < /dev/null > "$run/ledger.txt" 8>&- ||
        die "cannot read the backup ledger $lhost:$ldir/signed.txt"
    . "$a/player/dev/boards.sh"
    for b in $(boards_for "$seq"); do
        refcheck "$b" "$v" "$review/$v/sums-$b.txt"
        [[ $(kind_board_rev "$gitco" "$b" "$v") == "$rev" ]] || continue
        if ! awk -v t="$v" -v b="$b" '$1 == t && $2 == b {f = 1} END {exit !f}' "$run/ledger.txt"; then
            names=$(board_names) || die "no board names in $a/player/board/boards.txt"
            grep -qxF "$b" <<< "$names" || continue
            board_facts "$b" || die "board $b is not in $a/player/board/boards.txt"
            bf=$(board_factspath)
            [[ -f $bf ]] || continue
            kind_file "$a" "$b" ||
                die "$b has $bf and no release file in it: no kSignFile, or kUpdateFile and kUpdateKind"
            name=$kf_name
            [[ -n $name ]] || continue
            [[ ! -e $a/$kf_dir/$name ]] ||
                die "$b is built in $a for $rev and $lhost:$ldir/signed.txt signs no $v $b: sign it or remove the file $a/$kf_dir/$name"
            [[ $kf_inside == 0 || ! -e $a/work/out/$name ]] ||
                die "$b is built in $a for $rev and $lhost:$ldir/signed.txt signs no $v $b: sign it or remove the file $a/work/out/$name"
            continue
        fi
        bs+=("$b")
    done
    ((${#bs[@]})) || die "no board listed at $v in $sitetxt builds from $a's rev $rev with a $v line in the ledger"
    k=$kept/fw/$v
    if [[ -d $k ]]; then
        mapfile -t kb < <(boards_of "$k" | awk '{print $1}')
        n=0
        for b in "${bs[@]}"; do
            [[ " ${kb[*]} " != *" $b "* ]] || n=$((n + 1))
        done
        ((n == 0 || n == ${#bs[@]})) || die "$k holds some of the boards of $rev (${bs[*]}), not all"
        ((n)) || join=1
    fi
    ((join)) || above fw "" "$seq"
    for b in "${bs[@]}"; do
        board_facts "$b" 2> /dev/null || die "board $b is not in $a/player/board/boards.txt"
        kind_file "$a" "$b" || die "no release file for $b in $a: no kSignFile, or kUpdateFile and kUpdateKind"
        name=$kf_name kind=$kf_kind
        [[ $name == "$b".up[tg] ]] || die "$b updates by $kind $name, the site takes $b.upt and $b.upg images"
        ups+=" $name"
        r=$a/$kf_dir sumf=$a/$name.sha256
        [[ " ${kf_parts[*]} " != *" .sha256 "* ]] || sumf=$r/$name.sha256
        for f in "$r/$name" "$r/$name.sig" "$sumf"; do
            [[ -f $f && ! -L $f ]] || die "no $f"
        done
        kind_devroot "$r/$name"
        [[ $name != *.upg || $(od -An -tu4 -j8 -N4 "$r/$name" | tr -d ' ') == 2 ]] ||
            die "$r/$name is packed: v0.6.2 refuses it, and the lists here would offer it to players on v0.6.2"
        fs=$(sha "$r/$name")
        ss=$(sha "$r/$name.sig")
        read -r h f < "$sumf" && [[ $(wc -l < "$sumf") == 1 && $h == "$fs" && ${f##*/} == "$name" ]] ||
            die "$sumf is not the sum of $r/$name"
        read -r kid sb sv sseq ssize ssha < <(python3 "$here/fwlist.py" show "$r/$name.sig") || die "$r/$name.sig does not read"
        rec=$review/$v/sums-$b.txt
        [[ -f $rec ]] || die "no signer record $rec"
        [[ $(awk -v n="$name" '$2 == n {print $1}' "$rec") == "$fs" && $(awk -v n="$name.sig" '$2 == n {print $1}' "$rec") == "$ss" &&
            $(awk '$1 == "rev" {print $2}' "$rec") == "$rev" && $(awk '$1 == "seq" {print $2}' "$rec") == "$seq" ]] ||
            die "$rec does not name $name and $name.sig by their sums with rev $rev and seq $seq"
        line=$(awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$run/ledger.txt" | tail -n 1)
        [[ $(awk '{print NF}' <<< "$line") == "$kf_fields" ]] || die "$lhost:$ldir/signed.txt has no $v $b line of $kf_fields fields"
        [[ $(awk '{print $5}' <<< "$line") == "$ss" && ( $kf_trailer == 0 || $(awk '{print $7}' <<< "$line") == "$fs" ) ]] ||
            die "the ledger line of $v $b names another SIGSHA or FILESHA than $name.sig and $name"
        python3 "$tree/build/sign/fwstate.py" check --image "$r/$name" --statement "$r/$name.sig" --board "$b" ||
            die "S2 of $b does not check against git archive $v's release tables"
        inkeys "$kid" || die "S2 of $b is key $kid, not a key line of $sitetxt"
        [[ $sb == "$b" && $sv == "$v" && $sseq == "$seq" && $ssize == $(stat -c %s "$r/$name") && $ssha == "$fs" ]] ||
            die "S2 of $b names $sb $sv seq $sseq, want $b $v seq $seq over $name"
        if ((kf_trailer)); then
            "$a/$board_outdir/host/funeos-fwsig" "$r/$name" /dev/null "$seq" ||
                die "$a/$board_outdir/host/funeos-fwsig refuses the trailer of $name"
            python3 "$here/fwlist.py" s1 --image "$r/$name" --out "$run/s1" && python3 "$repo/build/sign/fwstate.py" same "$run/s1" "$r/$name.sig" ||
                die "S1 and S2 of $b name another key, board, version or seq"
            python3 "$repo/build/sign/fwstate.py" strip --image "$r/$name" --out "$run/iso" > /dev/null || die "strip of $name failed"
            iso=$(sha "$run/iso")
            rm -f "${run:?}/iso" "${run:?}/s1"
            [[ $(awk '$1 == "iso" {print $2}' "$rec") == "$iso" ]] || die "strip of $name gives ISO $iso, $rec names another"
        else
            fa=()
            ((kf_inside == 0)) || fa=(--sidecar)
            "$a/$board_outdir/host/funeos-fwsig" "${fa[@]}" "$r/$name" "$r/$name.sig" "$seq" ||
                die "$a/$board_outdir/host/funeos-fwsig refuses $name.sig over $name"
        fi
        if ((kf_inside)); then
            python3 "$repo/build/sign/fwstate.py" outside --image "$r/$name" --out "$run/built" --statement "$run/s1" > /dev/null ||
                die "$r/$name does not give back its inner statement"
            iso=$(sha "$run/built")
            rm -rf "${run:?}/hs"
            mkdir "$run/hs"
            cp "$repo/build/sign/fwstate.py" "$run/hs/"
            cp -R "$tree/build/sign/fw-keys" "$run/hs/fw-keys"
            python3 "$run/hs/fwstate.py" check --head --image "$r/$name" --statement "$run/s1" --board "$b" ||
                die "the inner statement of $b does not check against git archive $v's release tables"
            python3 "$repo/build/sign/fwstate.py" same "$run/s1" "$r/$name.sig" ||
                die "the inner statement and $name.sig of $b name another key, board, version or seq"
            rm -rf "${run:?}/built" "${run:?}/s1" "${run:?}/hs"
            [[ $(awk '$1 == "built" {print $2}' "$rec") == "$iso" ]] || die "$name without its inner statement is $iso, $rec names another"
            [[ -f $a/$name.sha256 && $(cut -c1-64 "$a/$name.sha256") == "$iso" ]] ||
                die "$name without its inner statement is $iso, $a/$name.sha256 names another: release-build.sh did not build it"
        fi
        if ((kf_seq)); then
            cs=$("$a/$board_image/fw.sh" seq "$r/$name") || die "$a/$board_image/fw.sh seq refuses $r/$name"
            [[ $cs == none || $cs == "$seq" ]] || die "$r/$name carries seq $cs, not the seq $seq of $v"
        fi
        kind_prev "$a/$board_image/image.conf" "$b" "$v" "$seq" "$name" "$run/ledger.txt" "$kept" \
            "$a/$board_outdir/host/funeos-fwsig" "" "" "$gitco"
        [[ -z $kp_rec ]] || kind_prev_check "$r/$name.prev" "$r/$name"
        image_devctl_check "$kind" "$r/$name" "$a" "$a/$board_image/fw.sh" "$run" "$b" ||
            die "the dev control check of $r/$name failed"
        [[ ! -f $a/$board_image/image.conf ]] || ! awk '$1 == "kernel" {f = 1} END {exit !f}' "$a/$board_image/image.conf" ||
            kern=1
        fname[$b]=$name fdir[$b]=$r fkind[$b]=$kind fsum[$b]=$fs ssum[$b]=$ss rsum[$b]=$(sha "$rec")
    done
    [[ -f $s/SHA256SUMS ]] || die "no $s/SHA256SUMS: release-src.sh did not finish"
    (cd "$s" && sha256sum -c --quiet --strict SHA256SUMS) || die "$s/SHA256SUMS does not check"
    srcsum=$(sha "$s/SHA256SUMS")
    [[ $(sed 's/^[0-9a-f]\{64\}  //' "$s/SHA256SUMS" | LC_ALL=C sort) == "$(cd "$s" && find . -mindepth 1 ! -name SHA256SUMS -printf '%P\n' | LC_ALL=C sort)" ]] ||
        die "$s/SHA256SUMS does not list exactly the other files of $s"
    kcheck "$a/THIRD_PARTY.md" || die "$a/THIRD_PARTY.md has a Kernel section heading that names no update file"
    src=$s
    if ((join)); then
        kept_verify "$k" || die "$k does not hold its MANIFEST"
        src=$k/pub/source
        while IFS= read -r line; do
            n=${line#*  }
            e=$(kentry "$a/THIRD_PARTY.md" "$n")
            [[ ! -e $src/$n ]] && kasset "$a/THIRD_PARTY.md" "$e" "" && ! kasset "$a/THIRD_PARTY.md" "$e" "$ups" ||
                die "$s holds $n, which $src, the kept source of $v, lacks or holds otherwise, and which is no Kernel section asset of ${bs[*]}"
            jadd+=("$n")
            for b in "${bs[@]}"; do
                ! kasset "$a/THIRD_PARTY.md" "$e" "${fname[$b]}" || continue
                jsum[$b]+=$line$'\n'
                break
            done
        done < <(grep -vxFf <(cat "$src"/SHA256SUMS*) "$s/SHA256SUMS" || true)
    fi
    if ((kern)); then
        tr=$(awk '$1 == "tree" {print $2}' "$a-kernel-out/report.txt" 2> /dev/null || true)
        [[ $tr =~ ^[0-9a-f]{64}$ ]] || die "no kernel tree line in $a-kernel-out/report.txt"
        [[ $(cd "$s" && find . -maxdepth 1 -name 'funeos-kernel-*.tar.gz' -printf '%P\n') == "funeos-kernel-${tr:0:12}.tar.gz" ]] ||
            die "$s holds no one funeos-kernel-${tr:0:12}.tar.gz, the kernel built from tree $tr"
        [[ ! -f $k/rec/kernel.txt ]] || ((!join)) || cmp -s <(grep '^tree ' "$a-kernel-out/report.txt") "$k/rec/kernel.txt" ||
            die "$a's kernel is tree $tr, $k/rec/kernel.txt names another"
        if ((join)) && [[ ! -f $k/rec/kernel.txt ]]; then
            h=$(cd "$src" && find . -maxdepth 1 -name 'funeos-kernel-*.tar.gz' -printf '%P\n')
            [[ -z $h || $h == "funeos-kernel-${tr:0:12}.tar.gz" ]] ||
                die "$src holds $h, $a's kernel is funeos-kernel-${tr:0:12}.tar.gz"
        fi
    fi
    pins=$({ grep -oE '`[^`]+` \([^)]*sha256 `[0-9a-f]{64}`' "$a/THIRD_PARTY.md" || true; } |
        sed -E 's/^`([^`]+)`.*sha256 `([0-9a-f]{64})`$/\1 \2/')
    [[ -n $pins ]] || die "$a/THIRD_PARTY.md names no asset by its sha256"
    while read -r n pin; do
        ! kasset "$a/THIRD_PARTY.md" "$n" "$ups" || [[ -e $src/$n ]] || continue
        f=$src/$n
        [[ " ${jadd[*]} " != *" $n "* ]] || f=$s/$n
        [[ -f $f && $(sha "$f") == "$pin" ]] || die "$f is not sha256 $pin ($a/THIRD_PARTY.md)"
    done <<< "$pins"
    bt=$(awk -F= '/^(ldac_rev|libldac_rev|vela_rev)=[0-9a-f]{40}$/ {r[$1] = substr($2, 1, 8)}
        /^sources=\($/ {s = 1; next} s && /^\)$/ {s = 0} s {split($1, w, " "); m = split(w[1], p, "/"); sub(/^"/, "", p[m]); print p[m]}
        END {if (!(r["ldac_rev"] && r["libldac_rev"] && r["vela_rev"])) exit 1; print "ldacBT-" r["ldac_rev"] ".tar.gz\nlibldac-" r["libldac_rev"] ".tar.gz\nexternal_libldac-" r["vela_rev"] ".tar.gz"}' \
        "$a/player/bt/build.sh") || die "cannot read the three LDAC revs from $a/player/bt/build.sh"
    nsrc=$(sed -n '/^sources=($/,/^)$/p' "$a/player/bt/build.sh" | grep -c '^ *"' || true)
    ((nsrc > 0)) && [[ $(wc -l <<< "$bt") == $((nsrc + 3)) ]] || die "cannot read the $nsrc sources names of $a/player/bt/build.sh"
    for n in ldacBT libldac external_libldac; do
        grep -qx "$n-[0-9a-f]\{8\}\.tar\.gz" <<< "$bt" || die "no $n name from $a/player/bt/build.sh"
    done
    mtp=$(sed -n 's/^umtp=\(umtprd-[0-9.]*\)$/\1-funeos-src.tar.gz/p' "$a/player/mtp/build.sh")
    [[ -n $mtp ]] || die "cannot read the MTP source name from $a/player/mtp/build.sh"
    for n in $bt $mtp; do
        [[ -f $src/$n ]] || die "$src has no $n, which $a's build scripts write"
    done
    held_notes "$notes"
    if [[ -d $k ]] && ((!join)); then
        kept_verify "$k" || die "$k does not hold its MANIFEST"
        for b in "${bs[@]}"; do
            name=${fname[$b]}
            for f in "$name" "$name.sig"; do
                cmp -s "${fdir[$b]}/$f" "$k/pub/$f" || die "$k/pub/$f is not $a's"
            done
            cmp -s "$k/pub/$name.sha256" <(printf '%s  %s\n' "${fsum[$b]}" "$name") || die "$k/pub/$name.sha256 is not the sum of $a's $name"
            cmp -s "$review/$v/sums-$b.txt" "$k/rec/sums-$b.txt" || die "$k/rec/sums-$b.txt is not $review/$v/sums-$b.txt"
            kept_rel "$a" "$k" "$b"
        done
        cmp -s "$run/notes.txt" "$k/rec/notes.txt" || die "$k/rec/notes.txt is not the $v lines of git archive $v's build/release/changes.txt"
        x=$(cd "$k/pub/source" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum)
        if [[ $(cd "$s" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) != "$x" ]]; then
            [[ $x == *"  ./SHA256SUMS-"* && -z $(sed 's/  /  .\//' "$s/SHA256SUMS" | grep -vxFf <(echo "$x")) ]] ||
                die "$k/pub/source is not $s, nor a joined source that holds every file of $s"
            for b in "${bs[@]}"; do
                [[ ! -f $k/pub/source/SHA256SUMS-$b || -z $(grep -vxFf "$s/SHA256SUMS" "$k/pub/source/SHA256SUMS-$b") ]] ||
                    die "$s lacks a source asset that $k/pub/source/SHA256SUMS-$b names"
            done
        fi
        say "stage $v: $k is there and holds $a's files, on to the backup copy"
        backup_sync "fw/$v"
        say "stage $v: kept and backup copies equal"
        return 0
    fi
    mkdir -p "$kept/fw"
    tmpk=$kept/fw/.$v.$id
    if ((join)); then
        cmp -s "$run/notes.txt" "$k/rec/notes.txt" || die "$k/rec/notes.txt is not the $v lines of git archive $v's build/release/changes.txt"
        cmp -s "$notes" "$k/pub/release-notes.md" || die "$notes is not $k/pub/release-notes.md: a board joins with the version's notes, the notes verb changes them"
        cp -a "$k" "$tmpk"
        if ((${#jadd[@]})); then
            for n in "${jadd[@]}"; do
                cp "$s/$n" "$tmpk/pub/source/"
            done
            say "stage $v: ${bs[*]} add ${jadd[*]} to $k/pub/source"
        fi
        ((!kern)) || [[ -f $tmpk/rec/kernel.txt ]] || grep '^tree ' "$a-kernel-out/report.txt" > "$tmpk/rec/kernel.txt"
    else
        mkdir "$tmpk" "$tmpk/pub" "$tmpk/pub/source" "$tmpk/rec"
    fi
    for b in "${bs[@]}"; do
        name=${fname[$b]}
        for f in "pub/$name" "pub/$name.sig" "pub/$name.sha256" "pub/source/SHA256SUMS-$b" "rec/sums-$b.txt" "rec/ledger-$b.txt" "rec/kind-$b.txt" \
            "rec/.funeos-release-$b"; do
            [[ ! -e $tmpk/$f && ! -L $tmpk/$f ]] || die "$k holds $f, a file of $b"
        done
        cp "${fdir[$b]}/$name" "${fdir[$b]}/$name.sig" "$tmpk/pub/"
        printf '%s  %s\n' "${fsum[$b]}" "$name" > "$tmpk/pub/$name.sha256"
        cp "$review/$v/sums-$b.txt" "$tmpk/rec/"
        awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$run/ledger.txt" > "$tmpk/rec/ledger-$b.txt"
        echo "${fkind[$b]}" > "$tmpk/rec/kind-$b.txt"
        [[ $(sha "$tmpk/pub/$name") == "${fsum[$b]}" && $(sha "$tmpk/pub/$name.sig") == "${ssum[$b]}" &&
            $(sha "$tmpk/rec/sums-$b.txt") == "${rsum[$b]}" ]] || die "the copy of $b's release set and record is not what was checked"
    done
    if ((join)); then
        for b in "${bs[@]}"; do
            cp "$a/.funeos-release" "$tmpk/rec/.funeos-release-$b"
            [[ -n ${jsum[$b]:-} ]] || continue
            printf '%s' "${jsum[$b]}" > "$tmpk/pub/source/SHA256SUMS-$b"
            (cd "$tmpk/pub/source" && sha256sum -c --quiet --strict "SHA256SUMS-$b") ||
                die "the joined source $tmpk/pub/source does not check against SHA256SUMS-$b"
        done
        kept_join "$k"
        say "stage $v: ${bs[*]} joined $k"
    else
        cp -R "$s/." "$tmpk/pub/source/"
        [[ $(sha "$tmpk/pub/source/SHA256SUMS") == "$srcsum" ]] && (cd "$tmpk/pub/source" && sha256sum -c --quiet --strict SHA256SUMS) ||
            die "the copy of $s is not what was checked"
        cp "$notes" "$tmpk/pub/release-notes.md"
        held_notes "$tmpk/pub/release-notes.md"
        cp "$a/.funeos-release" "$tmpk/rec/.funeos-release"
        cp "$run/notes.txt" "$tmpk/rec/notes.txt"
        ((!kern)) || grep '^tree ' "$a-kernel-out/report.txt" > "$tmpk/rec/kernel.txt"
        chmod -R u=rwX,go=rX "$tmpk"
        manifest_write "$tmpk"
        [[ ! -e $k ]] || die "$k appeared while staging"
        mv -T "$tmpk" "$k"
        tmpk=
        say "stage $v: kept in $k"
    fi
    backup_sync "fw/$v"
    say "stage $v: kept and backup copies equal"
}

stage_player() {
    [[ $# == 3 ]] || usage
    local v=$1 a notes seq rev k b f name kind r fs ss kid sb sv sseq pin pv esize esha nsize hsize hsha rec line hot iname fid
    local ik isb isv isq isz ish tree
    local join=0 n
    local -a bs=() kb=() w st
    local -A fsum=() ssum=() rsum=()
    seq=$(fwseq "$v")
    [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
    [[ $v =~ ^(v[0-9]+\.[0-9]+\.[0-9]+)(\.[0-9]+)?$ ]] || die "$v is not vX.Y.Z or vX.Y.Z.N"
    hot=
    [[ -z ${BASH_REMATCH[2]} ]] || hot=${BASH_REMATCH[1]}
    a=$(cd "$2" && pwd) || die "no mirror $2"
    notes=$(realpath -e "$3") && [[ -f $notes ]] || die "no notes $3"
    pull
    [[ ! -d $kept/fw/$v ]] || die "$v is an image kept under fw/, stage takes it"
    if [[ -n $hot ]]; then
        [[ ! -d $kept/fw/$hot || ! -d $kept/player/$hot ]] || die "$hot is kept under both fw/ and player/"
        f=fw/$hot
        [[ ! -d $kept/player/$hot ]] || f=player/$hot
        [[ -f $kept/$f/rec/placed ]] || die "$hot, the release $v is a hotfix of, is not placed"
    fi
    [[ $(field "$a" version) == "$v" ]] || die "$a/.funeos-release names $(field "$a" version), not $v"
    git -C "$gitco" rev-parse --verify -q "$v^{commit}" > /dev/null || die "no tag $v in $gitco"
    rev=$(field "$a" rev)
    [[ $rev =~ ^[0-9a-f]{40}$ ]] || die "$a/.funeos-release names no rev"
    [[ -f $review/$v/notes.txt ]] || die "no signer notes $review/$v/notes.txt"
    cp "$review/$v/notes.txt" "$run/notes.txt"
    ssh -o BatchMode=yes "$lhost" "cat $(printf %q "$ldir/signed-player.txt")" < /dev/null > "$run/pledger.txt" 8>&- ||
        die "cannot read the backup ledger $lhost:$ldir/signed-player.txt"
    for b in $(boards_for "$seq"); do
        refcheck "$b" "$v" "$review/$v/sums-$b-player.txt"
        [[ $(kind_board_rev "$gitco" "$b" "$v") == "$rev" ]] || continue
        if ! awk -v t="$v" -v b="$b" '$1 == t && $2 == b {f = 1} END {exit !f}' "$run/pledger.txt"; then
            [[ ! -e $a/work/out/release/$b-player.fnpl ]] ||
                die "$b is built in $a for $rev and $lhost:$ldir/signed-player.txt signs no $v $b: sign it or remove the file $a/work/out/release/$b-player.fnpl"
            continue
        fi
        bs+=("$b")
    done
    ((${#bs[@]})) || die "no board listed at $v in $sitetxt builds from $a's rev $rev with a $v line in the ledger"
    k=$kept/player/$v
    if [[ -d $k ]]; then
        mapfile -t kb < <(players_of "$k" | awk '{print $1}')
        n=0
        for b in "${bs[@]}"; do
            [[ " ${kb[*]} " != *" $b "* ]] || n=$((n + 1))
        done
        ((n == 0 || n == ${#bs[@]})) || die "$k holds some of the boards of $rev (${bs[*]}), not all"
        ((n)) || join=1
    fi
    ((join)) || above fw "" "$seq"
    . "$a/player/dev/boards.sh"
    for b in "${bs[@]}"; do
        board_facts "$b" 2> /dev/null || die "board $b is not in $a/player/board/boards.txt"
        name=$b-player.fnpl
        [[ $("$a/build/lib/trait.sh" "$b" kPlayerPkg) == 1 && $("$a/build/lib/trait.sh" "$b" kPlayerFile) == "$name" ]] ||
            die "$b has no player package $name by kPlayerPkg and kPlayerFile in $a"
        kind_file "$a" "$b" || die "no release form for $b in $a: no kSignFile, or kUpdateFile and kUpdateKind"
        kind=$kf_kind
        r=$a/work/out/release
        for f in "$name" "$name.sig" "$name.sha256"; do
            [[ -f $r/$f && ! -L $r/$f ]] || die "no $r/$f"
        done
        fs=$(sha "$r/$name")
        ss=$(sha "$r/$name.sig")
        cmp -s "$r/$name.sha256" <(printf '%s  %s\n' "$fs" "$name") || die "$r/$name.sha256 is not the sum of $r/$name"
        read -r -a st < <(python3 "$repo/build/sign/fwstate.py" plshow "$r/$name.sig") && ((${#st[@]} == 10 || ${#st[@]} == 12)) ||
            die "$r/$name.sig does not read"
        kid=${st[0]} sb=${st[1]} sv=${st[2]} sseq=${st[3]} pin=${st[4]} pv=${st[5]} esize=${st[6]} esha=${st[7]} nsize=${st[8]}
        hsize=${st[10]:-0} hsha=${st[11]:--}
        [[ $sb == "$b" && $sv == "$v" && $sseq == "$seq" ]] || die "S of $b names $sb $sv seq $sseq, want $b $v seq $seq"
        (($(stat -c %s "$r/$name") == esize + nsize + hsize + $(stat -c %s "$r/$name.sig") + 12)) ||
            die "$r/$name is not the $esize ELF, $nsize notes and $hsize helper bytes its statement names, with the statement and trailer"
        inkeys "$kid" || die "S of $b is key $kid, not a key line of $sitetxt"
        rec=$review/$v/sums-$b-player.txt
        [[ -f $rec ]] || die "no signer record $rec"
        [[ $(awk -v n="$name" '$2 == n {print $1}' "$rec") == "$fs" && $(awk -v n="$name.sig" '$2 == n {print $1}' "$rec") == "$ss" &&
            $(awk '$1 == "rev" {print $2}' "$rec") == "$rev" && $(awk '$1 == "seq" {print $2}' "$rec") == "$seq" &&
            $(awk '$1 == "key" {print $2}' "$rec") == "$kid" && $(awk '$1 == "pin" {print $2, $3}' "$rec") == "$pv $pin" &&
            $(awk '$1 == "elf" {print $2}' "$rec") == "$esha" && $(awk '$1 == "helper" {print $2}' "$rec") == "${st[11]:-}" ]] ||
            die "$rec does not name $name and $name.sig by their sums with rev $rev, seq $seq, key $kid, pin $pv $pin and elf $esha${st[11]:+ and helper ${st[11]}}"
        line=$(awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$run/pledger.txt" | tail -n 1)
        read -r -a w <<< "$line"
        ((${#w[@]} == 11)) || die "$lhost:$ldir/signed-player.txt has no $v $b line"
        [[ ${w[2]} == "$seq" && ${w[3]} == "$kid" && ${w[4]} == "$ss" && ${w[6]} == "$fs" && ${w[7]} == "$esha" && ${w[8]} == "$hsha" &&
            ${w[9]} == "$pv" && ${w[10]} == "$pin" ]] ||
            die "the ledger line of $v $b names another SEQ, KEYID, SIGSHA, FILESHA, ELFSHA, GLSHA, PINTAG or PIN than $name and $name.sig"
        "$a/$board_outdir/host/funeos-plslot" check "$r/$name" --board "$b" --pin "$pin" > "$run/check" &&
            [[ $(head -n 1 "$run/check") == "ok "* ]] ||
            die "$a/$board_outdir/host/funeos-plslot check refuses $name for $b on pin $pin: $(head -n 1 "$run/check")"
        python3 "$repo/build/sign/fwstate.py" plstrip --file "$r/$name" --elf "$run/elf" --notes "$run/n" \
            ${st[11]:+--helper "$run/h"} > /dev/null || die "plstrip of $name failed"
        cmp -s <(awk -v v="$v" '$1 == v' "$run/n") "$run/notes.txt" || die "the $v lines of $name's notes are not $review/$v/notes.txt"
        devctl_check "$run/elf" "the ELF of $r/$name" 0
        rm -f "${run:?}/elf" "${run:?}/n" "${run:?}/h"
        [[ -f $kept/fw/$pv/rec/placed ]] || die "$pv, the image $name is pinned to, is not placed"
        iname=$(boards_of "$kept/fw/$pv" | awk -v b="$b" '$1 == b {print $2}')
        [[ -n $iname ]] || die "$kept/fw/$pv holds no $b image"
        kept_ledger "$kept/fw/$pv" "$b"
        [[ $klk == "$kind" ]] || die "$kept/fw/$pv records $b as $klk, $a's release form is $kind"
        kind_form "$klk"
        line=$(awk -v t="$pv" -v b="$b" '$1 == t && $2 == b' "$klf" | tail -n 1)
        case $klk in
            V1Ota)
                fid=$(python3 "$repo/build/sign/fwstate.py" id --image "$kept/fw/$pv/pub/$iname") ||
                    die "no funeos.id in $kept/fw/$pv/pub/$iname"
                [[ -n $line && $(awk '{print $7}' <<< "$line") == "$(sha "$kept/fw/$pv/pub/$iname")" ]] ||
                    die "$kept/fw/$pv/pub/$iname is not the FILESHA of its $pv $b ledger line"
                ;;
            A105Ab | Sidecar)
                tree=$run/tree-$b-$pv
                [[ -d $tree ]] || { mkdir "$tree" && git -C "$gitco" archive "$(kind_board_rev "$gitco" "$b" "$pv")" build |
                    tar -x -C "$tree"; } || die "no build in the git archive of $b $pv in $gitco"
                python3 "$tree/build/sign/fwstate.py" check --image "$kept/fw/$pv/pub/$iname" \
                    --statement "$kept/fw/$pv/pub/$iname.sig" --board "$b" > /dev/null ||
                    die "$kept/fw/$pv/pub/$iname.sig does not check against $b $pv's own tables"
                read -r ik isb isv isq isz ish < <(python3 "$here/fwlist.py" show "$kept/fw/$pv/pub/$iname.sig") ||
                    die "$kept/fw/$pv/pub/$iname.sig does not read"
                [[ $isb == "$b" && $isv == "$pv" && $isq == "$(fwseq "$pv")" && $isz == "$(stat -c %s "$kept/fw/$pv/pub/$iname")" &&
                    $ish == "$(sha "$kept/fw/$pv/pub/$iname")" ]] ||
                    die "$kept/fw/$pv/pub/$iname.sig names $isb $isv seq $isq, not a $b $pv statement over $iname"
                inkeys "$ik" || die "the $pv $b image statement is key $ik, not a key line of $sitetxt"
                [[ -n $line && $(awk '{print NF, $5}' <<< "$line") == "$kf_fields $(sha "$kept/fw/$pv/pub/$iname.sig")" ]] ||
                    die "$kept/fw/$pv/pub/$iname.sig is not the SIGSHA of its $pv $b ledger line"
                if [[ $klk == Sidecar ]]; then
                    fid=$(sidecar_id "$tree" "$b" "$kept/fw/$pv/pub/$iname" "$run" "$run/system-$b.img") ||
                        die "no id in the system entry of $kept/fw/$pv/pub/$iname"
                    rm -f "${run:?}/system-$b.img"
                else
                    fid=$(python3 "$repo/build/sign/fwstate.py" upt-id --image "$kept/fw/$pv/pub/$iname" --work "$run") ||
                        die "no system.img id in $kept/fw/$pv/pub/$iname"
                fi
                [[ $(awk '$1 == "seq" {print $2}' <<< "$fid") == "$(fwseq "$pv")" ]] ||
                    die "$kept/fw/$pv/pub/$iname system.img names seq $(awk '$1 == "seq" {print $2}' <<< "$fid"), not $pv's"
                ;;
            *) die "$b's image updates by $klk, which has no pin reader in site-publish.sh" ;;
        esac
        [[ $(awk '$1 == "board" {print $2}' <<< "$fid") == "$b" && $(awk '$1 == "version" {print $2}' <<< "$fid") == "$pv" &&
            $(awk '$1 == "build" {print $2}' <<< "$fid") == "$pin" ]] || die "$kept/fw/$pv/pub/$iname is not the $b $pv build $pin"
        fsum[$b]=$fs ssum[$b]=$ss rsum[$b]=$(sha "$rec")
    done
    held_notes "$notes"
    if [[ -d $k ]] && ((!join)); then
        kept_verify "$k" || die "$k does not hold its MANIFEST"
        for b in "${bs[@]}"; do
            name=$b-player.fnpl
            for f in "$name" "$name.sig" "$name.sha256"; do
                cmp -s "$a/work/out/release/$f" "$k/pub/$f" || die "$k/pub/$f is not $a's"
            done
            cmp -s "$review/$v/sums-$b-player.txt" "$k/rec/sums-$b-player.txt" ||
                die "$k/rec/sums-$b-player.txt is not $review/$v/sums-$b-player.txt"
            kept_rel "$a" "$k" "$b"
        done
        cmp -s "$run/notes.txt" "$k/rec/notes.txt" || die "$k/rec/notes.txt is not $review/$v/notes.txt"
        say "stage-player $v: $k is there and holds $a's files, on to the backup copy"
        backup_sync "player/$v"
        say "stage-player $v: kept and backup copies equal"
        return 0
    fi
    mkdir -p "$kept/player"
    tmpk=$kept/player/.$v.$id
    if ((join)); then
        kept_verify "$k" || die "$k does not hold its MANIFEST"
        cmp -s "$run/notes.txt" "$k/rec/notes.txt" || die "$k/rec/notes.txt is not $review/$v/notes.txt"
        cmp -s "$notes" "$k/pub/release-notes.md" || die "$notes is not $k/pub/release-notes.md: a board joins with the version's notes, the notes verb changes them"
        cp -a "$k" "$tmpk"
    else
        mkdir "$tmpk" "$tmpk/pub" "$tmpk/rec"
    fi
    for b in "${bs[@]}"; do
        name=$b-player.fnpl
        for f in "pub/$name" "pub/$name.sig" "pub/$name.sha256" "rec/sums-$b-player.txt" "rec/ledger-$b.txt" "rec/.funeos-release-$b"; do
            [[ ! -e $tmpk/$f && ! -L $tmpk/$f ]] || die "$k holds $f, a file of $b"
        done
        cp "$a/work/out/release/$name" "$a/work/out/release/$name.sig" "$a/work/out/release/$name.sha256" "$tmpk/pub/"
        cp "$review/$v/sums-$b-player.txt" "$tmpk/rec/"
        awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$run/pledger.txt" > "$tmpk/rec/ledger-$b.txt"
        [[ $(sha "$tmpk/pub/$name") == "${fsum[$b]}" && $(sha "$tmpk/pub/$name.sig") == "${ssum[$b]}" &&
            $(sha "$tmpk/rec/sums-$b-player.txt") == "${rsum[$b]}" ]] || die "the copy of $b's package set and record is not what was checked"
        cmp -s "$tmpk/pub/$name.sha256" <(printf '%s  %s\n' "${fsum[$b]}" "$name") || die "the copy of $name.sha256 is not what was checked"
    done
    if ((join)); then
        for b in "${bs[@]}"; do
            cp "$a/.funeos-release" "$tmpk/rec/.funeos-release-$b"
        done
        kept_join "$k"
        say "stage-player $v: ${bs[*]} joined $k"
    else
        cp "$notes" "$tmpk/pub/release-notes.md"
        held_notes "$tmpk/pub/release-notes.md"
        cp "$a/.funeos-release" "$tmpk/rec/.funeos-release"
        cp "$run/notes.txt" "$tmpk/rec/notes.txt"
        chmod -R u=rwX,go=rX "$tmpk"
        manifest_write "$tmpk"
        [[ ! -e $k ]] || die "$k appeared while staging"
        mv -T "$tmpk" "$k"
        tmpk=
        say "stage-player $v: kept in $k"
    fi
    backup_sync "player/$v"
    say "stage-player $v: kept and backup copies equal"
}

stage_app() {
    [[ $# == 4 ]] || usage
    local app=$1 v=$2 d a pkg p h k f b pk=() rest src
    local -A psum=()
    [[ $app =~ ^[a-z0-9]{1,12}$ && $v =~ ^[0-9]+$ ]] || die "app $app $v, want an id of 1 to 12 [a-z0-9] and a version of digits"
    d=$(cd "$3" && pwd) || die "no dir $3"
    a=$(cd "$4" && pwd) || die "no mirror $4"
    pull
    above "$app" "" "$((10#$v))"
    pkg=
    . "$a/player/dev/boards.sh"
    for b in $(board_names); do
        board_facts "$b" && [[ $("$a/build/lib/trait.sh" "$b" kUpdateKind 2> /dev/null) == V1Ota ]] || continue
        pkg=$a/$board_outdir/host/funeos-svcpkg
        break
    done
    [[ -n $pkg && -x $pkg && $(field "$a" rev) =~ ^[0-9a-f]{40}$ ]] ||
        die "$a is no funeOS mirror with the funeos-svcpkg host tool of its first V1Ota row"
    mapfile -t pk < <(cd "$d" && find . -maxdepth 1 -type f -name '*.fnapp' -printf '%P\n' | LC_ALL=C sort)
    ((${#pk[@]} == 2)) || die "$d holds ${#pk[@]} packages, want both architectures' two"
    ssh -o BatchMode=yes "$lhost" "cat $(printf %q "$ldir/signed-svc.txt")" < /dev/null > "$run/svc-ledger.txt" 8>&- ||
        die "cannot read the backup ledger $lhost:$ldir/signed-svc.txt"
    [[ -f $keys/ledger/signed-svc.txt ]] || die "no $keys/ledger/signed-svc.txt"
    for p in "${pk[@]}"; do
        "$pkg" check "$d/$p" > "$run/svcpkg" || die "funeos-svcpkg check refuses $p: $(tail -n 1 "$run/svcpkg")"
        "$pkg" print "$d/$p" > "$run/svcpkg" || die "funeos-svcpkg print refuses $p"
        grep -qx "app $app $v" "$run/svcpkg" || die "$p is not app $app $v"
        ! grep -q '^key [0-9a-f]* test$' "$run/svcpkg" || die "$p is signed with a test key"
        h=$(sha "$d/$p")
        psum[$p]=$h
        cmp -s "$d/$p.sha256" <(printf '%s  %s\n' "$h" "$p") || die "$d/$p.sha256 is not the sum of $p"
        for f in "$keys/ledger/signed-svc.txt" "$run/svc-ledger.txt"; do
            awk -v a="$app" -v v="$v" -v h="$h" '$1 == a && $2 == v && $4 == h {f = 1} END {exit !f}' "$f" ||
                die "no $app $v line with $p's sha256 in $f"
        done
    done
    [[ $(sed -n 's/^\([0-9a-f]\{64\}\)  .*/\1/p' "$d/${pk[0]}.sha256") != "$(sed -n 's/^\([0-9a-f]\{64\}\)  .*/\1/p' "$d/${pk[1]}.sha256")" ]] ||
        die "the two packages are one file"
    for f in THIRD_PARTY.md GPL-3.0.txt release-notes.md; do
        [[ -f $d/$f ]] || die "$d has no $f"
    done
    src=$(cd "$d" && find . -maxdepth 1 -type f -name "$app-*-src.tar.xz" -printf '%P\n')
    [[ -n $src && $src != *$'\n'* ]] || die "$d holds no one $app-*-src.tar.xz source archive"
    rest=$(cd "$d" && find . -mindepth 1 ! -name '*.fnapp' ! -name '*.fnapp.sha256' ! -name THIRD_PARTY.md ! -name GPL-3.0.txt \
        ! -name release-notes.md ! -name "$app-*-src.tar.xz" -printf '%P ')
    [[ -z $rest ]] || die "$d holds more: $rest"
    k=$kept/apps/$app/$v
    if [[ -d $k ]]; then
        kept_verify "$k" || die "$k does not hold its MANIFEST"
        for p in "${pk[@]}" "${pk[@]/%/.sha256}" THIRD_PARTY.md GPL-3.0.txt "$src"; do
            cmp -s "$d/$p" "$k/pub/$p" || die "$k/pub/$p is not $d's"
        done
        say "stage-app $app $v: $k is there and holds $d's files, on to the backup copy"
    else
        mkdir -p "$kept/apps/$app"
        tmpk=$kept/apps/$app/.$v.$id
        mkdir "$tmpk" "$tmpk/pub" "$tmpk/rec"
        cp "$d"/* "$tmpk/pub/"
        for p in "${pk[@]}"; do
            [[ $(sha "$tmpk/pub/$p") == "${psum[$p]}" ]] && cmp -s "$tmpk/pub/$p.sha256" <(printf '%s  %s\n' "${psum[$p]}" "$p") ||
                die "the copy of $p is not what was checked"
        done
        cp "$a/.funeos-release" "$tmpk/rec/.funeos-release"
        awk -v a="$app" -v v="$v" '$1 == a && $2 == v' "$run/svc-ledger.txt" > "$tmpk/rec/ledger.txt"
        chmod -R u=rwX,go=rX "$tmpk"
        manifest_write "$tmpk"
        [[ ! -e $k ]] || die "$k appeared while staging"
        mv -T "$tmpk" "$k"
        tmpk=
        say "stage-app $app $v: kept in $k"
    fi
    backup_sync "apps/$app/$v"
    say "stage-app $app $v: kept and backup copies equal"
}

place_move() {
    local p=$1 kind=$2 v=${1##*/} app= fwseq_src
    [[ $kind == fw || $kind == player ]] || app=$(appargs "$p") app=${app%% *}
    fwseq_src=$(cat "$repo/build/sign/fwseq.sh")
    remote place-move served sstage id p kind v app fwseq_src <<'EOF'
src=$sstage/run-$id/$p
dst=$served/$p
[[ -d $src ]] || die "no staged $src"
fwseq() { bash -c "$fwseq_src" fwseq "$1"; }
if [[ $kind == fw || $kind == player ]]; then
    seq=$(fwseq "$v")
    for d in "$served"/fw/v* "$served"/player/v*; do
        [[ -d $d ]] || continue
        n=${d##*/}
        [[ $n != "$v" ]] || continue
        s=$(fwseq "$n")
        ((seq > s)) || die "$n (seq $s) is on the site at or above $v (seq $seq)"
    done
else
    for d in "$served/apps/$app"/*; do
        [[ -d $d ]] || continue
        n=${d##*/}
        [[ $n != "$v" ]] || continue
        [[ $n =~ ^[0-9]+$ ]] || die "apps/$app/$n on the site"
        ((10#$v > 10#$n)) || die "apps/$app/$n is on the site at or above $v"
    done
fi
if [[ -d $dst && ! -L $dst && -n $(ls -A "$dst") ]]; then
    [[ $(imageset "$src") == "$(imageset "$dst")" ]] || die "$p is on the site with another image set"
    echo "reused $p"
    exit 0
fi
mkdir -p "${dst%/*}"
[[ ! -e $dst ]] || die "$dst exists"
mv -T "$src" "$dst"
echo "moved $p"
EOF
    onsite place-move || die "the move of $p into place stopped"
}

join_place() {
    local p=$1 k=$kept/$1 x b name n
    local -a files=()
    shift
    for b in "$@"; do
        name=$b-player.fnpl
        [[ $p == player/* ]] || name=$(awk 'NR == 1 {print $2}' "$k/rec/sums-$b.txt")
        files+=("$k/pub/./$name" "$k/pub/./$name.sig" "$k/pub/./$name.sha256")
        [[ -f $k/pub/source/SHA256SUMS-$b ]] || continue
        files+=("$k/pub/./source/SHA256SUMS-$b")
        while read -r _ n; do
            files+=("$k/pub/./source/$n")
        done < "$k/pub/source/SHA256SUMS-$b"
    done
    x=$(cd "$k/pub" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum)
    stage_dir "$p"
    tosite -R "${files[@]}" "$sitelogin:$sstage/run-$id/$p/" || die "the copy of the joined files of $p to the site stage failed"
    remote join-place served sstage id p x <<'EOF'
src=$sstage/run-$id/$p
dst=$served/$p
[[ -d $src && -d $dst && ! -L $dst ]] || die "no staged $src or no dir $dst on the site"
while IFS= read -r -d '' f; do
    r=${f#"$src"/}
    [[ ! -e $dst/$r && ! -L $dst/$r ]] || die "$p/$r is on the site already"
done < <(find "$src" -type f -print0)
while IFS= read -r -d '' f; do
    r=${f#"$src"/}
    mv -T "$f" "$dst/$r"
    echo "joined $p/$r"
done < <(find "$src" -type f -print0 | LC_ALL=C sort -z)
[[ $(cd "$dst" && find . -type f ! -name index.html -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) == "$x" ]] ||
    die "$p on the site is not the kept copy after the join"
EOF
    onsite join-place || die "the join of $p stopped"
}

publish() {
    local p=$1 k=$kept/$1 v=${1##*/} seq step r kid b name what join=0
    case $p in
        fw/*) what="early $v" ;;
        player/*) what="player $v" ;;
        *) what="app $(appargs "$p")" ;;
    esac
    [[ -d $k ]] || die "$p is not staged: no $k"
    backups
    pull
    allstates "$p" all || die "$what refused: a path above is ahead of or behind the kept copy"
    pathstate "$p"
    case $ps in
        none) step=1 ;;
        ahead)
            [[ $pv == "$what" ]] || die "$pw: run $pv first"
            step=2
            [[ -z $pj ]] || join=1
            ;;
        same) step=4 ;;
        behind) die "$pw: run restore" ;;
        *) die "$pw" ;;
    esac
    if ((join)); then
        kept_start "$p"
    else
        [[ ! -f $k/pub/promoted ]] || die "$p is promoted"
        kept_start "$p" pub/published rec/placed
    fi
    if [[ $p == fw/* ]]; then
        seq=$(fwseq "$v")
        [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
        ((join)) || above fw "$v" "$seq"
        while read -r b name; do
            [[ ${status[$b]:-} == listed ]] || die "$b is not listed in $sitetxt, $k holds it"
            ((since[$b] <= seq)) || die "$b is listed in $sitetxt only from seq ${since[$b]}, $k holds it"
            read -r kid r < <(python3 "$here/fwlist.py" show "$k/pub/$name.sig") || die "$k/pub/$name.sig does not read"
            inkeys "$kid" || die "S2 of $b is key $kid, no longer a key line of $sitetxt"
        done < <(boards_of "$k")
        [[ -n $(boards_of "$k") ]] || die "$k holds no board"
        public "$v" "$k"
    elif [[ $p == player/* ]]; then
        seq=$(fwseq "$v")
        [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
        ((join)) || above fw "$v" "$seq"
        while read -r b name; do
            [[ ${status[$b]:-} == listed ]] || die "$b is not listed in $sitetxt, $k holds it"
            ((since[$b] <= seq)) || die "$b is listed in $sitetxt only from seq ${since[$b]}, $k holds it"
            read -r kid r < <(python3 "$repo/build/sign/fwstate.py" plshow "$k/pub/$name.sig") || die "$k/pub/$name.sig does not read"
            inkeys "$kid" || die "S of $b is key $kid, no longer a key line of $sitetxt"
        done < <(players_of "$k")
        [[ -n $(players_of "$k") ]] || die "$k holds no board"
        public "$v" "$k"
    else
        r=${p#apps/}
        above "${r%/*}" "$v" "$((10#$v))"
    fi
    if ((join)); then
        say "$what: $pj joins $p"
        join_place "$p" $pj
        readback "$p"
        rebuild
        for r in fw/index.json player/index.json; do
            [[ $p == fw/* || $r == player/index.json ]] || continue
            fetch "$r" "$run/list.json"
            for b in $pj; do
                [[ " $(entry_boards "$run/list.json" "$v") " == *" $b "* ]] || die "$base/$r lists no $b under $v"
            done
        done
        rm -f "${run:?}/got"
        say "$what: $pj joined"
        return 0
    fi
    say "$what: on from step $step"
    if ((step == 1)); then
        stage_dir "$p"
        tosite --exclude=published --exclude=promoted "$k/pub/" "$sitelogin:$sstage/run-$id/$p/" || die "the copy of $p to the site stage failed"
        utc > "$run/published"
        tosite "$run/published" "$sitelogin:$sstage/run-$id/$p/published" || die "the copy of published to the site stage failed"
        place_move "$p" "${p%%/*}"
    fi
    if ((step <= 2)); then
        readback "$p" ! -name published
        fetch "$p/published" "$run/published"
        utcline "$run/published" "$base/$p/published"
    fi
    if ((step <= 3)); then
        kept_pre "$p" pub/published rec/placed
        put "$run/published" "$k" pub/published
        if [[ ! -f $k/rec/placed ]]; then
            utc > "$run/placed"
            put "$run/placed" "$k" rec/placed
        fi
        manifest_write "$k"
        backup_sync "$p"
    fi
    rebuild
    if [[ $p == fw/* ]]; then
        fetch fw/index.json "$run/list.json"
        [[ $(channel "$run/list.json" "$v") == early ]] || die "$base/fw/index.json does not list $v under early"
        for r in $(vpaths); do
            [[ $r == fw/* && $r != "$p" && -f $kept/$r/rec/placed && ! -f $kept/$r/pub/promoted ]] || continue
            readback "$r"
            [[ $(channel "$run/list.json" "${r#fw/}") == none ]] || die "$base/fw/index.json still lists ${r#fw/}, replaced by $v"
        done
    fi
    if [[ $p != apps/* ]]; then
        fetch player/index.json "$run/feed.json"
        [[ $(channel "$run/feed.json" "$v") == early ]] || die "$base/player/index.json does not list $v under early"
        for r in $(vpaths); do
            [[ $r == player/* && $r != "$p" && -f $kept/$r/rec/placed && ! -f $kept/$r/pub/promoted ]] || continue
            readback "$r"
            [[ $(channel "$run/feed.json" "${r#player/}") == none ]] || die "$base/player/index.json still lists ${r#player/}, replaced by $v"
        done
    fi
    rm -f "${run:?}/got"
    say "$what: published"
}

promote() {
    [[ $# == 1 ]] || usage
    local v=$1 p=fw/$1 k seq step x s tops=fw
    seq=$(fwseq "$v")
    [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
    [[ ! -d $kept/fw/$v || ! -d $kept/player/$v ]] || die "$v is kept under both fw/ and player/"
    [[ ! -d $kept/player/$v ]] || p=player/$v tops="fw player"
    k=$kept/$p
    [[ -f $k/rec/placed ]] || die "$v is not placed"
    backups
    pull
    allstates "$p" all || die "promote refused: a path above is ahead of or behind the kept copy"
    pathstate "$p"
    case $ps in
        same) if [[ -f $k/pub/promoted ]]; then step=4; else step=1; fi ;;
        ahead)
            [[ $pv == "promote $v" ]] || die "$pw: run $pv first"
            step=2
            ;;
        behind) die "$pw: run restore" ;;
        *) die "$pw" ;;
    esac
    if ((step == 1)); then
        for x in $(vpaths); do
            [[ " $tops " == *" ${x%%/*} "* && $x != "$p" && -f $kept/$x/rec/placed ]] || continue
            s=$(fwseq "${x##*/}")
            ((seq > s)) || die "$v is not the listed early release: ${x##*/} (seq $s) is placed at or above it"
        done
    fi
    kept_start "$p" pub/promoted
    say "promote $v: on from step $step"
    if ((step == 1)); then
        local fwseq_src now
        fwseq_src=$(cat "$repo/build/sign/fwseq.sh")
        now=$(utc)
        remote promote-write served p v tops now fwseq_src <<'EOF'
d=$served/$p
[[ -d $d ]] || die "no $d"
[[ ! -e $d/promoted ]] || die "$v is promoted on the site"
fwseq() { bash -c "$fwseq_src" fwseq "$1"; }
seq=$(fwseq "$v")
read -r -a top <<< "$tops"
for t in "${top[@]/#/$served/}"; do
    for x in "$t"/v*; do
        [[ -d $x && $x != "$d" ]] || continue
        s=$(fwseq "${x##*/}")
        if [[ -e $x/promoted ]]; then
            ((seq > s)) || die "${x##*/} is promoted at or above $v"
        else
            ((seq > s)) || die "${x##*/} is an unpromoted dir at or above $v, so $v is not the listed early release"
        fi
    done
done
printf '%s\n' "$now" > "$d/promoted.tmp"
chmod 644 "$d/promoted.tmp"
mv -f "$d/promoted.tmp" "$d/promoted"
EOF
        onsite promote-write || die "the promote of $v on the site stopped"
    fi
    if ((step <= 2)); then
        fetch "$p/promoted" "$run/promoted"
        utcline "$run/promoted" "$base/$p/promoted"
        readback "$p" ! -name published ! -name promoted ! -name release-notes.md
    fi
    if ((step <= 3)); then
        kept_pre "$p" pub/promoted
        put "$run/promoted" "$k" pub/promoted
        manifest_write "$k"
        backup_sync "$p"
    fi
    rebuild
    if [[ $p == fw/* ]]; then
        fetch fw/index.json "$run/list.json"
        [[ $(channel "$run/list.json" "$v") == release ]] || die "$base/fw/index.json does not list $v under release"
    fi
    fetch player/index.json "$run/feed.json"
    [[ $(channel "$run/feed.json" "$v") == release ]] || die "$base/player/index.json does not list $v under release"
    say "promote $v: promoted"
}

notes_log() {
    local last
    [[ $2 != "$3" ]] || return 0
    last=$(tail -n 1 "$1/rec/notes.log" 2> /dev/null || true)
    [[ $last == *" $2 $3" ]] || printf '%s %s %s\n' "$(utc)" "$2" "$3" >> "$1/rec/notes.log"
}
notes() {
    [[ $# == 2 ]] || usage
    local p=$1 file=$2 k new have step v
    if [[ $p =~ ^(fw|player)/([^/]+)$ ]]; then
        v=${BASH_REMATCH[2]}
        [[ $(fwseq "$v") != 0 ]] || die "$p: $v gives no seq by fwseq.sh"
    else
        [[ $p =~ ^apps/[a-z0-9]{1,12}/[0-9]+$ ]] || die "$p, want fw/VERSION, player/VERSION or apps/ID/VERSION"
    fi
    file=$(realpath -e "$file") && [[ -f $file ]] || die "no $2"
    [[ $p == apps/* ]] || held_notes "$file"
    k=$kept/$p
    [[ -d $k ]] || die "$p is not staged: no $k"
    new=$(sha "$file")
    backups
    pull
    allstates "$p" all || die "notes refused: a path above is ahead of or behind the kept copy"
    pathstate "$p"
    if [[ ! -f $k/rec/placed ]]; then
        [[ $ps == none ]] || die "$pw"
        kept_pre "$p" pub/release-notes.md rec/notes.log
        notes_log "$k" "$(sha "$k/pub/release-notes.md")" "$new"
        put "$file" "$k" pub/release-notes.md
        manifest_write "$k"
        backup_sync "$p"
        say "notes $p: the staged notes replaced in the kept and backup copies, nothing on the site"
        return 0
    fi
    have=${lsh[$p/release-notes.md]:-none}
    case $ps in
        same) if [[ $have == "$new" ]]; then step=4; else step=1; fi ;;
        ahead)
            [[ $pv == "notes $p FILE" && $have == "$new" ]] || die "$pw: run ${pv/FILE/the file on the site} first"
            step=2
            ;;
        behind) die "$pw: run restore" ;;
        *) die "$pw" ;;
    esac
    kept_start "$p" pub/release-notes.md rec/notes.log
    say "notes $p: on from step $step"
    if ((step == 1)); then
        tosite "$file" "$sitelogin:$sstage/run-$id/notes.md" || die "the copy of $file to the site stage failed"
        remote notes-write served sstage id p have new <<'EOF'
d=$served/$p
f=$sstage/run-$id/notes.md
[[ -d $d ]] || die "no $d"
[[ $(sha256sum < "$f" | cut -c1-64) == "$new" ]] || die "the staged notes are not the file"
now=none
[[ ! -f $d/release-notes.md ]] || now=$(sha256sum < "$d/release-notes.md" | cut -c1-64)
[[ $now == "$have" ]] || die "$p/release-notes.md changed on the site since the read"
cp "$f" "$d/release-notes.md.tmp"
chmod 644 "$d/release-notes.md.tmp"
mv -f "$d/release-notes.md.tmp" "$d/release-notes.md"
EOF
        onsite notes-write || die "the notes write on the site stopped"
    fi
    if ((step <= 2)); then
        fetch "$p/release-notes.md" "$run/notes"
        [[ $(sha "$run/notes") == "$new" ]] || die "$base/$p/release-notes.md is not $file"
    fi
    if ((step <= 3)); then
        kept_pre "$p" pub/release-notes.md rec/notes.log
        notes_log "$k" "$(sha "$k/pub/release-notes.md")" "$new"
        put "$run/notes" "$k" pub/release-notes.md
        manifest_write "$k"
        backup_sync "$p"
    fi
    rebuild
    say "notes $p: replaced"
}

recheck() {
    local p=$1 k=$kept/$1 v=${1##*/} b name fs ss line tree
    kept_verify "$k" || die "$k does not hold its MANIFEST"
    if [[ $p == fw/* ]]; then
        tree=$run/tree-$v
        if [[ ! -d $tree ]]; then
            mkdir "$tree"
            git -C "$gitco" archive "$v" build/sign | tar -x -C "$tree" || die "no build/sign in git archive $v"
        fi
        while read -r b name; do
            python3 "$tree/build/sign/fwstate.py" check --image "$k/pub/$name" --statement "$k/pub/$name.sig" --board "$b" > /dev/null ||
                die "S2 of $p $b does not check against git archive $v's tables"
            fs=$(sha "$k/pub/$name")
            ss=$(sha "$k/pub/$name.sig")
            [[ $(awk -v n="$name" '$2 == n {print $1}' "$k/rec/sums-$b.txt") == "$fs" &&
                $(awk -v n="$name.sig" '$2 == n {print $1}' "$k/rec/sums-$b.txt") == "$ss" ]] || die "$k/pub/$name is not its record"
            kept_ledger "$k" "$b"
            kind_form "$klk"
            line=$(awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$klf" | tail -n 1)
            [[ $(awk '{print NF}' <<< "$line") == "$kf_fields" && $(awk '{print $5}' <<< "$line") == "$ss" &&
                ( $kf_trailer == 0 || $(awk '{print $7}' <<< "$line") == "$fs" ) ]] || die "$k/pub/$name is not its ledger line"
        done < <(boards_of "$k")
    elif [[ $p == player/* ]]; then
        while read -r b name; do
            fs=$(sha "$k/pub/$name")
            ss=$(sha "$k/pub/$name.sig")
            [[ $(awk -v n="$name" '$2 == n {print $1}' "$k/rec/sums-$b-player.txt") == "$fs" &&
                $(awk -v n="$name.sig" '$2 == n {print $1}' "$k/rec/sums-$b-player.txt") == "$ss" ]] || die "$k/pub/$name is not its record"
            cmp -s "$k/pub/$name.sha256" <(printf '%s  %s\n' "$fs" "$name") || die "$k/pub/$name.sha256 is not the sum of $name"
            kept_ledger "$k" "$b"
            line=$(awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$klf" | tail -n 1)
            [[ $(awk '{print $5}' <<< "$line") == "$ss" && $(awk '{print $7}' <<< "$line") == "$fs" ]] || die "$k/pub/$name is not its ledger line"
        done < <(players_of "$k")
    else
        for name in "$k"/pub/*.fnapp; do
            fs=$(sha "$name")
            awk -v h="$fs" '{for (i = 3; i <= NF; i++) if ($i == h) f = 1} END {exit !f}' "$k/rec/ledger.txt" ||
                die "$name is not in its ledger lines"
        done
    fi
}
restore() {
    local p k x
    backups
    for p in "${!bman[@]}"; do
        k=$kept/$p
        [[ ! -e $k ]] || continue
        mkdir -p "${k%/*}"
        tmpk=${k%/*}/.restore.$id
        rsync -a "$backlogin:$bdir/$p/" "$tmpk/" 8>&- || die "the copy of $p back from the backup failed"
        if ! kept_verify "$tmpk"; then
            x=$tmpk tmpk=
            die "$p from the backup does not hold its MANIFEST, left in $x for a person"
        fi
        mv -T "$tmpk" "$k"
        tmpk=
        say "restore: $k back from the backup copy"
    done
    feed_back
    if [[ $(head -n 1 "$run/feedb") == have && ! -e $kept/player/feed.txt ]]; then
        mkdir -p "$kept/player"
        put "$run/feedb.txt" "$kept/player" feed.txt
        say "restore: $kept/player/feed.txt back from the backup copy"
    fi
    pull
    allstates "" restore || die "restore refused: a path above is ahead of the kept copy, or a fault; its verb first"
    for p in $(vpaths); do
        [[ -f $kept/$p/rec/placed ]] || continue
        recheck "$p"
    done
    for p in "${behind_paths[@]}"; do
        k=$kept/$p
        x=$(cd "$k/pub" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum)
        stage_dir "$p"
        tosite "$k/pub/" "$sitelogin:$sstage/run-$id/$p/" || die "the copy of $p to the site stage failed"
        remote restore-place served sstage id p x <<'EOF'
src=$sstage/run-$id/$p
dst=$served/$p
[[ -d $src ]] || die "no staged $src"
mkdir -p "${dst%/*}"
if [[ ! -e $dst && ! -L $dst ]]; then
    mv -T "$src" "$dst"
    echo "placed $p"
else
    [[ -d $dst && ! -L $dst ]] || die "$dst is not a dir"
    while IFS= read -r -d '' f; do
        r=${f#"$src"/}
        if [[ -e $dst/$r || -L $dst/$r ]]; then
            [[ -f $dst/$r && ! -L $dst/$r && $(sha256sum < "$f") == "$(sha256sum < "$dst/$r")" ]] ||
                die "$p/$r on the site differs from the kept copy, for a person to read"
        else
            mkdir -p "$(dirname "$dst/$r")"
            mv -T "$f" "$dst/$r"
            echo "copied $p/$r"
        fi
    done < <(find "$src" -type f -print0 | LC_ALL=C sort -z)
fi
[[ $(cd "$dst" && find . -type f ! -name index.html -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) == "$x" ]] ||
    die "$p on the site is not the kept copy after the restore"
EOF
        onsite restore-place || die "the restore of $p stopped"
        readback "$p"
    done
    rebuild
    for p in $(vpaths); do
        [[ -f $kept/$p/rec/placed || ! -d $kept/$p ]] || say "restore: skipped $p, staged and never placed"
    done
    say "restore: ${#behind_paths[@]} paths placed or filled"
}

behind_paths=()
case ${1:-} in
    stage) shift; (($# == 4)) || usage; start; stage "$@" ;;
    stage-player) shift; (($# == 3)) || usage; start; stage_player "$@" ;;
    stage-app) shift; (($# == 4)) || usage; start; stage_app "$@" ;;
    early)
        shift
        (($# == 1)) || usage
        [[ $(fwseq "$1") != 0 ]] || die "$1 gives no seq by fwseq.sh"
        start
        publish "fw/$1"
        ;;
    player)
        shift
        (($# == 1)) || usage
        [[ $(fwseq "$1") != 0 ]] || die "$1 gives no seq by fwseq.sh"
        start
        publish "player/$1"
        ;;
    app)
        shift
        (($# == 2)) || usage
        [[ $1 =~ ^[a-z0-9]{1,12}$ && $2 =~ ^[0-9]+$ ]] || die "app $1 $2, want an id of 1 to 12 [a-z0-9] and a version of digits"
        start
        publish "apps/$1/$2"
        ;;
    promote) shift; (($# == 1)) || usage; start; promote "$@" ;;
    notes) shift; (($# == 2)) || usage; start; notes "$@" ;;
    rebuild) shift; (($# == 0)) || usage; start; rebuild ;;
    restore) shift; (($# == 0)) || usage; start; restore ;;
    *) usage ;;
esac
