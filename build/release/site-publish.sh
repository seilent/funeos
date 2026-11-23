#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

repo=$(cd "$(dirname "$0")/../.." && pwd)
here=$repo/build/release
base=https://funeos.com
die() {
    echo "site-publish: $*" >&2
    exit 1
}
say() { echo "site-publish: $*"; }
usage() {
    cat >&2 <<'EOF'
usage: site-publish.sh stage VERSION MIRROR_A SOURCE_DIR NOTES
       site-publish.sh stage-app ID VERSION DIR MIRROR_A
       site-publish.sh early VERSION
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
sitelogin= backlogin= genrepo= gencommit= gitco= run= tmpk=
listed=() keyids=()
declare -A lkd=() lsz=() lsh=() bman=() status=() since=()

sha() { sha256sum < "$1" | cut -c1-64; }
utc() { date -u +%Y-%m-%dT%H:%M:%SZ; }
fwseq() { "$repo/build/sign/fwseq.sh" "$1"; }
field() { awk -v k="$2" '$1 == k {print $2}' "$1/.funeos-release" 2> /dev/null; }
small() {
    case $1 in
        *.sig | *.sha256 | */published | */promoted | *.md | *.txt | */SHA256SUMS | *.html | fw/index.json | fw/assets/*) return 0 ;;
    esac
    return 1
}
listing() {
    local top p s h
    for top in fw apps; do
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
    [[ -f $conf ]] || die "no $conf (site, backup, gen, git, served, stage, kept, work, backupdir and ledger lines)"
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
            gen)
                [[ $a =~ ^/[A-Za-z0-9._/-]+$ && $a/ != */../* && $b =~ ^[0-9a-f]{40}$ ]] ||
                    die "$conf: gen $a $b, want a funesite repo and a commit"
                genrepo=$a gencommit=$b
                ;;
            git)
                [[ -z $b && $a =~ ^/[A-Za-z0-9._/-]+$ && $a/ != */../* ]] || die "$conf: git $a, want the funeOS checkout"
                gitco=$a
                ;;
            '') ;;
            *) die "$conf: unknown line $k" ;;
        esac
    done < "$conf"
    for v in sitelogin:site backlogin:backup genrepo:gen gitco:git served:served sstage:stage kept:kept work:work bdir:backupdir \
        ldir:ledger; do
        k=${v%%:*}
        [[ -n ${!k} ]] || die "$conf has no ${v#*:} line"
    done
}
site_read() {
    local a b c x
    [[ -f $sitetxt ]] || die "no $sitetxt"
    while read -r a b c x; do
        [[ -n $a && -z $x && ( -z $c || $b == listed ) ]] || die "$sitetxt: bad line $a $b $c $x"
        if [[ $a == key ]]; then
            [[ $b =~ ^[0-9a-f]{16}$ ]] || die "$sitetxt: key $b, want 16 hex digits"
            keyids+=("$b")
            continue
        fi
        [[ $a =~ ^[a-z0-9]+$ && -z ${status[$a]:-} ]] || die "$sitetxt: board $a"
        case $b in
            listed) listed+=("$a") ;;
            held) ;;
            *) die "$sitetxt: $a $b, want listed or held" ;;
        esac
        status[$a]=$b since[$a]=0
        if [[ -n $c ]]; then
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
    [[ ${status[a105]:-} != held ]] || ! grep -q '^## Sony NW-A105' "$1" ||
        die "$1 has a ## Sony NW-A105 section while the A105 is held ($sitetxt)"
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
    ($4 ~ /^fw\/[^\/]+\/./ || $4 ~ /^apps\/[^\/]+\/[^\/]+\/./) {print $4}' "$r/pull/list.txt" | while read -r p; do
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
        [[ $k =~ ^[fdl]$ && $s =~ ^([0-9]+|-)$ && $h =~ ^([0-9a-f]{64}|-)$ && $p =~ ^(fw|apps)(/[A-Za-z0-9._+-]+)+$ &&
            /$p/ != */./* && /$p/ != */../* && -z ${lkd[$p]:-} ]] || die "the site list holds a bad line: $k $s $h $p"
        lkd[$p]=$k lsz[$p]=$s lsh[$p]=$h
    done < "$run/pull/list.txt"
    while IFS= read -r -d '' f; do
        [[ $f != list.txt ]] || continue
        [[ ${lkd[$f]:-} == f && ${lsh[$f]} != - && $(sha "$run/pull/$f") == "${lsh[$f]}" &&
            $(stat -c %s "$run/pull/$f") == "${lsz[$f]}" ]] || die "the site read's $f is not its list line"
    done < <(cd "$run/pull" && find . -type f -printf '%P\0')
    mkdir -p "$run/pull/fw" "$run/pull/apps"
}
backups() {
    remote manifests bdir <<'EOF'
cd "$bdir"
for d in fw/* apps/*/*; do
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
            [[ $cur =~ ^(fw/v[0-9.]+|apps/[a-z0-9]+/[0-9]+)$ ]] || die "the backup holds $cur"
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
            if [[ $x =~ ^fw/[^/]+$ && ! $x =~ ^fw/(assets|release|early)$ ]] || [[ $x =~ ^apps/[^/]+/[^/]+$ ]]; then
                echo "$x"
            fi
        done
        [[ ! -d $kept/fw ]] || (cd "$kept" && find fw -mindepth 1 -maxdepth 1 -type d ! -name '.*')
        [[ ! -d $kept/apps ]] || (cd "$kept" && find apps -mindepth 2 -maxdepth 2 -type d ! -name '.*' ! -path 'apps/.*')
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
        place) if [[ $p == fw/* ]]; then echo "early $v"; else echo "app $(appargs "$p")"; fi ;;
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
    local p=$1 k=$kept/$1 x r s h lacks= differs= extra= place off vcmd own
    local -A kf=() ks=() sf=() ss=()
    local -a ahead=() behind=()
    ps= pv= pw=
    if [[ $p == fw/* ]]; then vcmd="early ${p#fw/}"; else vcmd="app $(appargs "$p")"; fi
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
    [[ -z $lacks ]] || behind+=("the site lacks$lacks")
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
            promote) ps=ahead pv="promote ${p#fw/}" pw="$p is promoted on the site, not in the kept copy" ;;
            notes) ps=ahead pv="notes $p FILE" pw="$p notes on the site are not the kept ones" ;;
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
            if [[ -f $k/pub/promoted ]]; then own="promote ${p#fw/}"; else own=$vcmd; fi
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
            [[ $x == fw/* ]] || continue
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
                upt | sig) etype=application/octet-stream ;;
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
            elif [[ $p =~ ^fw/v[0-9][^/]*/[^/]+\.(upt|sig|sha256)$ ]]; then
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
    local out got e=$run/public
    rm -rf "${e:?}"
    mkdir "$e"
    out=$(cd "$e" && env -u GIT_ASKPASS -u SSH_ASKPASS -u NETRC -u GIT_CONFIG_COUNT -u GIT_CONFIG_PARAMETERS -u GIT_DIR \
        -u GIT_WORK_TREE -u GIT_CONFIG_SYSTEM HOME="$e" \
        XDG_CONFIG_HOME="$e" GIT_CEILING_DIRECTORIES="$run" GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null \
        GIT_TERMINAL_PROMPT=0 git -c credential.helper= -c credential.https://github.com.helper= -c core.askPass= \
        -c protocol.allow=never -c protocol.https.allow=always ls-remote https://github.com/seilent/funeos \
        "refs/tags/$1^{}" 2> "$run/lsremote.err") ||
        die "ls-remote of github.com/seilent/funeos with no credential helper and no prompt failed (private or offline): $(tail -n 1 "$run/lsremote.err")"
    [[ -n $out ]] || die "github.com/seilent/funeos has no public tag $1"
    got=$(awk 'NR == 1 {print $1}' <<< "$out")
    [[ $got == "$2" ]] || die "the public tag $1 is $got, the kept rev is $2"
}
boards_of() { (cd "$1/rec" && for f in sums-*.txt; do [[ -f $f ]] && b=${f#sums-} && echo "${b%.txt} $(awk 'NR == 1 {print $2}' "$f")"; done); }

rebuild() {
    local f x n gl=$run/gen pages=0
    backups
    pull
    allstates "" all || die "rebuild stops: a path above is ahead of or behind the kept copy, or a fault"
    rm -rf "${gl:?}" "${run:?}/funesite"
    mkdir -p "$gl/fw" "$run/funesite"
    python3 "$here/fwlist.py" build --site "$sitetxt" --fw "$run/pull/fw" --list "$run/pull/list.txt" --out "$gl/fw/index.json" ||
        die "fwlist.py refuses the site's version dirs"
    n=$(sha "$gl/fw/index.json")
    git -C "$genrepo" archive "$gencommit" | tar -x -C "$run/funesite" || die "no funesite $gencommit in $genrepo"
    python3 "$run/funesite/gen.py" fw "$gl/fw/index.json" "$run/pull/fw" "$gl" || die "gen.py fw failed"
    python3 "$run/funesite/gen.py" apps "$run/pull/apps" "$gl" || die "gen.py apps failed"
    [[ $(sha "$gl/fw/index.json") == "$n" ]] || die "gen.py changed fw/index.json"
    [[ -z $(cd "$gl" && find . ! -type f ! -type d) ]] || die "gen.py wrote something other than files and dirs"
    while IFS= read -r f; do
        [[ $f =~ ^[A-Za-z0-9._/+-]+$ && $f != *..* ]] || die "gen.py wrote $f"
        case $f in
            fw/index.json | fw/index.html | fw/release/index.html | fw/early/index.html | apps/index.html | fw/assets/*) ;;
            fw/*/source/index.html)
                x=${f%/index.html}
                [[ ${lkd[$x]:-} == d && ${lkd[${x%/source}]:-} == d && ${x%/source} != fw/*/* ]] || die "gen.py wrote $f for no version on the site"
                ;;
            fw/*/index.html | apps/*/index.html)
                x=${f%/index.html}
                [[ ${lkd[$x]:-} == d ]] || die "gen.py wrote $f for nothing on the site"
                [[ $x != fw/*/* && $x != apps/*/*/* ]] || die "gen.py wrote $f"
                ;;
            *) die "gen.py wrote $f, outside the pages and fw/assets/" ;;
        esac
        pages=$((pages + 1))
    done < <(cd "$gl" && find . -type f -printf '%P\n' | LC_ALL=C sort)
    remote rbstage sstage id <<'EOF'
rm -rf "${sstage:?}/run-$id/gen"
mkdir -p "$sstage/run-$id/gen"
EOF
    onstage rbstage || die "cannot make the site stage dir for the pages"
    tosite "$gl/" "$sitelogin:$sstage/run-$id/gen/" || die "the copy of the pages to the site stage failed"
    remote rebuild-move served sstage id <<'EOF'
r=$sstage/run-$id
cd "$served"
listing > "$r/now.txt"
cmp -s "$r/now.txt" "$r/pull/list.txt" || die "the site changed since the read: $(diff "$r/pull/list.txt" "$r/now.txt" | grep '^[<>]' | head -n 3 | tr '\n' ' ')"
cd "$r/gen"
{
    find . -type f ! -path ./fw/index.json -printf '%P\n' | LC_ALL=C sort
    [[ ! -f fw/index.json ]] || echo fw/index.json
} > "$r/moves"
while read -r f; do
    mkdir -p "$served/$(dirname "$f")"
    mv -T "$r/gen/$f" "$served/$f"
done < "$r/moves"
EOF
    onsite rebuild-move || die "rebuild stopped before or while it moved the pages"
    while IFS= read -r f; do
        x=$f
        [[ $f != index.html && $f != */index.html ]] || x=${f%index.html}
        fetch "$x" "$run/got"
        [[ $(sha "$run/got") == "$(sha "$gl/$f")" ]] || die "$base/$x is not the page rebuild wrote"
    done < <(cd "$gl" && find . -type f ! -path ./fw/index.json -printf '%P\n' | LC_ALL=C sort)
    fetch fw/index.json "$run/got"
    cmp -s "$run/got" "$gl/fw/index.json" || die "$base/fw/index.json is not the list rebuild wrote"
    rm -f "${run:?}/got"
    say "rebuild: $pages files read back, fw/index.json last, pages from funesite $gencommit"
}

stage() {
    [[ $# == 4 ]] || usage
    local v=$1 a s notes seq rev k b f name kind r fs ss kid sb sv sseq ssize ssha rec iso line tree tr n pin pins bt nsrc mtp srcsum
    local -a bs
    local -A fname=() fsum=() ssum=() rsum=()
    seq=$(fwseq "$v")
    [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
    a=$(cd "$2" && pwd) || die "no mirror $2"
    s=$(cd "$3" && pwd) || die "no source dir $3"
    notes=$(realpath -e "$4") && [[ -f $notes ]] || die "no notes $4"
    mapfile -t bs < <(boards_for "$seq")
    ((${#bs[@]})) || die "$sitetxt lists no board for $v"
    pull
    above fw "" "$seq"
    [[ $(field "$a" version) == "$v" ]] || die "$a/.funeos-release names $(field "$a" version), not $v"
    rev=$(git -C "$gitco" rev-parse --verify -q "$v^{commit}") || die "no tag $v in $gitco"
    [[ $(field "$a" rev) == "$rev" ]] || die "$a holds rev $(field "$a" rev), the tag $v in $gitco is $rev"
    tree=$run/tree-$v
    mkdir "$tree"
    git -C "$gitco" archive "$v" build/sign | tar -x -C "$tree" || die "no build/sign in git archive $v"
    ssh -o BatchMode=yes "$lhost" "cat $(printf %q "$ldir/signed.txt")" < /dev/null > "$run/ledger.txt" 8>&- ||
        die "cannot read the backup ledger $lhost:$ldir/signed.txt"
    . "$a/player/dev/boards.sh"
    for b in "${bs[@]}"; do
        board_facts "$b" 2> /dev/null || die "board $b is not in $a/player/board/boards.txt"
        name=$("$a/build/lib/trait.sh" "$b" kUpdateFile) && kind=$("$a/build/lib/trait.sh" "$b" kUpdateKind) ||
            die "no kUpdateFile and kUpdateKind for $b in $a"
        [[ $kind == V1Ota && $name =~ ^[a-z0-9]+\.upt$ ]] || die "$b updates by $kind $name, the site takes V1Ota release files"
        r=$a/work/out/release
        for f in "$name" "$name.sig" "$name.sha256"; do
            [[ -f $r/$f && ! -L $r/$f ]] || die "no $r/$f"
        done
        fs=$(sha "$r/$name")
        ss=$(sha "$r/$name.sig")
        cmp -s "$r/$name.sha256" <(printf '%s  %s\n' "$fs" "$name") || die "$r/$name.sha256 is not the sum of $r/$name"
        read -r kid sb sv sseq ssize ssha < <(python3 "$here/fwlist.py" show "$r/$name.sig") || die "$r/$name.sig does not read"
        rec=$review/$v/sums-$b.txt
        [[ -f $rec ]] || die "no signer record $rec"
        [[ $(awk -v n="$name" '$2 == n {print $1}' "$rec") == "$fs" && $(awk -v n="$name.sig" '$2 == n {print $1}' "$rec") == "$ss" &&
            $(awk '$1 == "rev" {print $2}' "$rec") == "$rev" && $(awk '$1 == "seq" {print $2}' "$rec") == "$seq" ]] ||
            die "$rec does not name $name and $name.sig by their sums with rev $rev and seq $seq"
        line=$(awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$run/ledger.txt")
        [[ -n $line && $line != *$'\n'* && $(awk '{print NF}' <<< "$line") == 8 ]] || die "$lhost:$ldir/signed.txt has no one $v $b line"
        [[ $(awk '{print $5}' <<< "$line") == "$ss" && $(awk '{print $7}' <<< "$line") == "$fs" ]] ||
            die "the ledger line of $v $b names another SIGSHA or FILESHA than $name.sig and $name"
        python3 "$tree/build/sign/fwstate.py" check --image "$r/$name" --statement "$r/$name.sig" --board "$b" ||
            die "S2 of $b does not check against git archive $v's release tables"
        inkeys "$kid" || die "S2 of $b is key $kid, not a key line of $sitetxt"
        [[ $sb == "$b" && $sv == "$v" && $sseq == "$seq" && $ssize == $(stat -c %s "$r/$name") && $ssha == "$fs" ]] ||
            die "S2 of $b names $sb $sv seq $sseq, want $b $v seq $seq over $name"
        "$a/$board_outdir/host/funeos-fwsig" "$r/$name" /dev/null "$seq" || die "$a/$board_outdir/host/funeos-fwsig refuses the trailer of $name"
        python3 "$here/fwlist.py" s1 --image "$r/$name" --out "$run/s1" && python3 "$repo/build/sign/fwstate.py" same "$run/s1" "$r/$name.sig" ||
            die "S1 and S2 of $b name another key, board, version or seq"
        python3 "$repo/build/sign/fwstate.py" strip --image "$r/$name" --out "$run/iso" > /dev/null || die "strip of $name failed"
        iso=$(sha "$run/iso")
        rm -f "${run:?}/iso" "${run:?}/s1"
        [[ $(awk '$1 == "iso" {print $2}' "$rec") == "$iso" ]] || die "strip of $name gives ISO $iso, $rec names another"
        fname[$b]=$name fsum[$b]=$fs ssum[$b]=$ss rsum[$b]=$(sha "$rec")
    done
    [[ -f $s/SHA256SUMS ]] || die "no $s/SHA256SUMS: release-src.sh did not finish"
    (cd "$s" && sha256sum -c --quiet --strict SHA256SUMS) || die "$s/SHA256SUMS does not check"
    srcsum=$(sha "$s/SHA256SUMS")
    [[ $(sed 's/^[0-9a-f]\{64\}  //' "$s/SHA256SUMS" | LC_ALL=C sort) == "$(cd "$s" && find . -mindepth 1 ! -name SHA256SUMS -printf '%P\n' | LC_ALL=C sort)" ]] ||
        die "$s/SHA256SUMS does not list exactly the other files of $s"
    tr=$(awk '$1 == "tree" {print $2}' "$a-kernel-out/report.txt" 2> /dev/null || true)
    [[ $tr =~ ^[0-9a-f]{64}$ ]] || die "no kernel tree line in $a-kernel-out/report.txt"
    [[ $(cd "$s" && find . -maxdepth 1 -name 'funeos-kernel-*.tar.gz' -printf '%P\n') == "funeos-kernel-${tr:0:12}.tar.gz" ]] ||
        die "$s holds no one funeos-kernel-${tr:0:12}.tar.gz, the kernel built from tree $tr"
    pins=$({ grep -oE '`[^`]+` \([^)]*sha256 `[0-9a-f]{64}`' "$a/THIRD_PARTY.md" || true; } |
        sed -E 's/^`([^`]+)`.*sha256 `([0-9a-f]{64})`$/\1 \2/')
    [[ -n $pins ]] || die "$a/THIRD_PARTY.md names no asset by its sha256"
    while read -r n pin; do
        [[ -f $s/$n && $(sha "$s/$n") == "$pin" ]] || die "$s/$n is not sha256 $pin ($a/THIRD_PARTY.md)"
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
        [[ -f $s/$n ]] || die "$s has no $n, which $a's build scripts write"
    done
    held_notes "$notes"
    k=$kept/fw/$v
    if [[ -d $k ]]; then
        kept_verify "$k" || die "$k does not hold its MANIFEST"
        for b in "${bs[@]}"; do
            name=$(awk 'NR == 1 {print $2}' "$k/rec/sums-$b.txt" 2> /dev/null || true)
            [[ -n $name ]] || die "$k has no record of $b"
            for f in "$name" "$name.sig" "$name.sha256"; do
                cmp -s "$a/work/out/release/$f" "$k/pub/$f" || die "$k/pub/$f is not $a's"
            done
            cmp -s "$review/$v/sums-$b.txt" "$k/rec/sums-$b.txt" || die "$k/rec/sums-$b.txt is not $review/$v/sums-$b.txt"
        done
        cmp -s "$a/.funeos-release" "$k/rec/.funeos-release" || die "$k/rec/.funeos-release is not $a's"
        [[ $(cd "$s" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) == "$(cd "$k/pub/source" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum)" ]] ||
            die "$k/pub/source is not $s"
        say "stage $v: $k is there and holds $a's files, on to the backup copy"
    else
        mkdir -p "$kept/fw"
        tmpk=$kept/fw/.$v.$id
        mkdir "$tmpk"
        mkdir "$tmpk/pub" "$tmpk/pub/source" "$tmpk/rec"
        for b in "${bs[@]}"; do
            name=${fname[$b]}
            cp "$a/work/out/release/$name" "$a/work/out/release/$name.sig" "$a/work/out/release/$name.sha256" "$tmpk/pub/"
            cp "$review/$v/sums-$b.txt" "$tmpk/rec/"
            [[ $(sha "$tmpk/pub/$name") == "${fsum[$b]}" && $(sha "$tmpk/pub/$name.sig") == "${ssum[$b]}" &&
                $(sha "$tmpk/rec/sums-$b.txt") == "${rsum[$b]}" ]] || die "the copy of $b's release set and record is not what was checked"
            cmp -s "$tmpk/pub/$name.sha256" <(printf '%s  %s\n' "${fsum[$b]}" "$name") || die "the copy of $name.sha256 is not what was checked"
        done
        cp -R "$s/." "$tmpk/pub/source/"
        [[ $(sha "$tmpk/pub/source/SHA256SUMS") == "$srcsum" ]] && (cd "$tmpk/pub/source" && sha256sum -c --quiet --strict SHA256SUMS) ||
            die "the copy of $s is not what was checked"
        cp "$notes" "$tmpk/pub/release-notes.md"
        held_notes "$tmpk/pub/release-notes.md"
        cp "$a/.funeos-release" "$tmpk/rec/.funeos-release"
        grep '^tree ' "$a-kernel-out/report.txt" > "$tmpk/rec/kernel.txt"
        awk -v t="$v" '$1 == t' "$run/ledger.txt" > "$tmpk/rec/ledger.txt"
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

stage_app() {
    [[ $# == 4 ]] || usage
    local app=$1 v=$2 d a pkg p h k f pk=() rest src
    local -A psum=()
    [[ $app =~ ^[a-z0-9]{1,12}$ && $v =~ ^[0-9]+$ ]] || die "app $app $v, want an id of 1 to 12 [a-z0-9] and a version of digits"
    d=$(cd "$3" && pwd) || die "no dir $3"
    a=$(cd "$4" && pwd) || die "no mirror $4"
    pull
    above "$app" "" "$((10#$v))"
    pkg=$a/player/out/v1/host/funeos-svcpkg
    [[ -x $pkg && $(field "$a" rev) =~ ^[0-9a-f]{40}$ ]] || die "$a is no funeOS mirror with player/out/v1/host/funeos-svcpkg"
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
    [[ $kind == fw ]] || app=$(appargs "$p") app=${app%% *}
    fwseq_src=$(cat "$repo/build/sign/fwseq.sh")
    remote place-move served sstage id p kind v app fwseq_src <<'EOF'
src=$sstage/run-$id/$p
dst=$served/$p
[[ -d $src ]] || die "no staged $src"
fwseq() { bash -c "$fwseq_src" fwseq "$1"; }
if [[ $kind == fw ]]; then
    seq=$(fwseq "$v")
    for d in "$served"/fw/v*; do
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

publish() {
    local p=$1 k=$kept/$1 v=${1##*/} seq step r kid b name what
    if [[ $p == fw/* ]]; then what="early $v"; else what="app $(appargs "$p")"; fi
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
            ;;
        same) step=4 ;;
        behind) die "$pw: run restore" ;;
        *) die "$pw" ;;
    esac
    [[ ! -f $k/pub/promoted ]] || die "$p is promoted"
    kept_start "$p" pub/published rec/placed
    if [[ $p == fw/* ]]; then
        seq=$(fwseq "$v")
        [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
        above fw "$v" "$seq"
        while read -r b name; do
            [[ ${status[$b]:-} == listed ]] || die "$b is not listed in $sitetxt, $k holds it"
            read -r kid r < <(python3 "$here/fwlist.py" show "$k/pub/$name.sig") || die "$k/pub/$name.sig does not read"
            inkeys "$kid" || die "S2 of $b is key $kid, no longer a key line of $sitetxt"
        done < <(boards_of "$k")
        for b in $(boards_for "$seq"); do
            [[ -f $k/rec/sums-$b.txt ]] || die "$k holds no $b, listed in $sitetxt"
        done
        public "$v" "$(field "$k/rec" rev)"
    else
        r=${p#apps/}
        above "${r%/*}" "$v" "$((10#$v))"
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
            fetch "$r/" "$run/got"
            readback "$r"
            [[ $(channel "$run/list.json" "${r#fw/}") == none ]] || die "$base/fw/index.json still lists ${r#fw/}, replaced by $v"
        done
    else
        fetch "${p%/*}/" "$run/got"
    fi
    rm -f "${run:?}/got"
    say "$what: published"
}

promote() {
    [[ $# == 1 ]] || usage
    local v=$1 p=fw/$1 k=$kept/fw/$1 seq step x s
    seq=$(fwseq "$v")
    [[ $seq != 0 ]] || die "$v gives no seq by fwseq.sh"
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
            [[ $x == fw/* && $x != "$p" && -f $kept/$x/rec/placed ]] || continue
            s=$(fwseq "${x#fw/}")
            ((seq > s)) || die "$v is not the listed early release: ${x#fw/} (seq $s) is placed at or above it"
        done
    fi
    kept_start "$p" pub/promoted
    say "promote $v: on from step $step"
    if ((step == 1)); then
        local fwseq_src now
        fwseq_src=$(cat "$repo/build/sign/fwseq.sh")
        now=$(utc)
        remote promote-write served v now fwseq_src <<'EOF'
d=$served/fw/$v
[[ -d $d ]] || die "no $d"
[[ ! -e $d/promoted ]] || die "$v is promoted on the site"
fwseq() { bash -c "$fwseq_src" fwseq "$1"; }
seq=$(fwseq "$v")
for x in "$served"/fw/v*; do
    [[ -d $x && ${x##*/} != "$v" ]] || continue
    s=$(fwseq "${x##*/}")
    if [[ -e $x/promoted ]]; then
        ((seq > s)) || die "${x##*/} is promoted at or above $v"
    else
        ((seq > s)) || die "${x##*/} is an unpromoted dir at or above $v, so $v is not the listed early release"
    fi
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
    fetch fw/index.json "$run/list.json"
    [[ $(channel "$run/list.json" "$v") == release ]] || die "$base/fw/index.json does not list $v under release"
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
    if [[ $p =~ ^fw/([^/]+)$ ]]; then
        v=${BASH_REMATCH[1]}
        [[ $(fwseq "$v") != 0 ]] || die "$p: $v gives no seq by fwseq.sh"
    else
        [[ $p =~ ^apps/[a-z0-9]{1,12}/[0-9]+$ ]] || die "$p, want fw/VERSION or apps/ID/VERSION"
    fi
    file=$(realpath -e "$file") && [[ -f $file ]] || die "no $2"
    [[ $p != fw/* ]] || held_notes "$file"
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
            line=$(awk -v t="$v" -v b="$b" '$1 == t && $2 == b' "$k/rec/ledger.txt")
            [[ $(awk '{print $5}' <<< "$line") == "$ss" && $(awk '{print $7}' <<< "$line") == "$fs" ]] || die "$k/pub/$name is not its ledger line"
        done < <(boards_of "$k")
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
    stage-app) shift; (($# == 4)) || usage; start; stage_app "$@" ;;
    early)
        shift
        (($# == 1)) || usage
        [[ $(fwseq "$1") != 0 ]] || die "$1 gives no seq by fwseq.sh"
        start
        publish "fw/$1"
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
