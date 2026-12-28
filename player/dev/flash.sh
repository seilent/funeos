#!/usr/bin/env bash
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
. "$here/boards.sh"
adb_bin=${FUNEOS_ADB:-adb}
sadb=${FUNEOS_FLASH_HOST_ADB:-adb}
conf=${FUNEOS_FLASH_CONF:-$HOME/.config/funeos/flash.conf}
flash_cmd= flash_host= flash_data= flash_tmp= flash_tree= flash_stock=
flash_flock= flash_flock_md5= flash_plslot= flash_plslot_md5= flash_fatck= flash_fatck_md5=
[[ ! -f $conf || -L $conf || ! -O $conf ]] || . "$conf"
read -r -a bh <<< "${FUNEOS_FLASH_CMD:-$flash_cmd}"
shost=${FUNEOS_FLASH_HOST-$flash_host}
tree=${FUNEOS_FLASH_TREE:-$flash_tree}
stock=${FUNEOS_FLASH_STOCK:-$flash_stock}
store=${FUNEOS_FLASH_DATA:-$flash_data}
owner=${FUNEOS_DEVLOCK_OWNER:-flash.sh.$$}
gone_s=${FUNEOS_FLASH_GONE_S:-120}
back_s=${FUNEOS_FLASH_BACK_S:-300}
settle_s=${FUNEOS_FLASH_SETTLE_S:-600}
grace_s=${FUNEOS_FLASH_GRACE_S:-30}
job_s=${FUNEOS_FLASH_JOB_S:-900}
poll=${FUNEOS_FLASH_POLL:-2}
home_s=${FUNEOS_FLASH_HOME_S:-11}
late_s=${FUNEOS_FLASH_LATE_S:-90}
adb_s=${FUNEOS_FLASH_ADB_S:-300}
stmp=${FUNEOS_FLASH_TMP:-$flash_tmp}
hflock=${FUNEOS_FLASH_FLOCK:-$flash_flock}
hflock_md5=${FUNEOS_FLASH_FLOCK_MD5:-$flash_flock_md5}
hplslot=${FUNEOS_FLASH_PLSLOT:-$flash_plslot}
hplslot_md5=${FUNEOS_FLASH_PLSLOT_MD5:-$flash_plslot_md5}
hfatck=${FUNEOS_FLASH_FATCK:-$flash_fatck}
hfatck_md5=${FUNEOS_FLASH_FATCK_MD5:-$flash_fatck_md5}
src=$repo/build/x1600/rootfs/usr/libexec/funeos-cardfw
bsrc=$repo/build/rootfs/usr/libexec/funeos-bounded.sh
R='${FUNEOS_ROOT:-}'
lite='systemd-run --user --scope -q -p MemoryMax=2G -p CPUWeight=50'
card=/usr/data/mnt/sd_0
lock=/tmp/funeos-devlock
rd=/data/funeos-flash
board= ser= where= H= HE= T= tabled= locked=0 flagged=0 facts= x_twin= x_md5= x_build= x_size= x_testkey= x_trailer= k_line= x_left= parked=
x_fwsig= xj= judged= held= tlpid= tlw= tlr= pinned= pinrc= quiet= pf= rdm= jw= jout= xl=X rmode= rwt=-1

usage() {
    cat >&2 << EOF
usage: player/dev/flash.sh plan BOARD
       player/dev/flash.sh flash BOARD IMG DESCRIBE
       player/dev/flash.sh promote BOARD IMG DESCRIBE
       player/dev/flash.sh place-k BOARD
       player/dev/flash.sh first BOARD TWIN IMG DESCRIBE
       player/dev/flash.sh reflash-k BOARD IMG DESCRIBE
       player/dev/flash.sh tar BOARD DESCRIBE
       player/dev/flash.sh pindrop BOARD
BOARD is a row of player/board/boards.txt with a flash_rest. IMG is a path on the build host, DESCRIBE the version it carries.
The build host, its tmp dir, the data store, the build host tree this tree is synced to before fw.sh info and the stock
unpack linked as its work/ come from ~/.config/funeos/flash.conf (flash_cmd, flash_host, flash_tmp, flash_data,
flash_tree, flash_stock; FUNEOS_FLASH_CONF names another file) or the FUNEOS_FLASH_* variables. flash_flock,
flash_plslot and flash_fatck name a funeos-flock, a funeos-plslot and a funeos-fatck on the build host by absolute
path, each pinned by its md5 in flash_flock_md5, flash_plslot_md5 and flash_fatck_md5. One is pushed, with the unit on
the build host's adb, only to a unit whose image lacks it (for funeos-plslot, one that removes every go back record;
for funeos-fatck, one that reads the card layout and closes the check record) and only when this tree's player/out
(or FUNEOS_PLAYER_OUT) holds no build of it. A unit whose funeos-cardfw differs from this tree's gets this tree's
funeos-cardfw and funeos-bounded.sh pushed together.
EOF
    exit 2
}

say() { echo "$(date '+%H:%M:%S') flash.sh $board: $*"; }
die() {
    say "$*" >&2
    exit 1
}

lp() {
    case $1 in
        "$HOME" | "$HOME"/*) echo "~${1#"$HOME"}" ;;
        *) echo "$1" ;;
    esac
}

need() {
    local v
    for v in "$@"; do
        case $v in
            host) ((${#bh[@]})) || die "$what needs the build host: set flash_cmd and flash_host in $(lp "$conf") (or FUNEOS_FLASH_CMD)" ;;
            tmp) [[ -n $stmp ]] || die "$what needs a tmp dir on the build host: set flash_tmp in $(lp "$conf") (or FUNEOS_FLASH_TMP)" ;;
            data) [[ -n $store ]] || die "$what needs the data store: set flash_data in $(lp "$conf") (or FUNEOS_FLASH_DATA)" ;;
            tree) [[ -n $tree ]] || die "$what needs a tree of this branch on the build host: set flash_tree in $(lp "$conf") (or FUNEOS_FLASH_TREE)" ;;
        esac
    done
}

A() {
    if [[ $where == laptop ]]; then
        timeout "$adb_s" "$adb_bin" -s "$ser" "$@" < /dev/null
    else
        "${bh[@]}" "timeout $adb_s $sadb -s $ser $(printf '%q ' "$@")" < /dev/null
    fi
}
D() {
    local out i=0
    until out=$(A shell "umask 077; $1" 2> /dev/null); do
        ((++i < 5)) || return 1
        sleep "$poll"
    done
    [[ -z $out ]] || printf '%s\n' "$out" | tr -d '\r'
}
up() { [[ $(A get-state 2> /dev/null | tr -d '\r') == device ]]; }
S() {
    if [[ -n $tlpid ]]; then
        "${bh[@]}" "$1" < /dev/null {tlw}>&- {tlr}<&-
    else
        "${bh[@]}" "$1" < /dev/null
    fi
}

devices() {
    if [[ $1 == laptop ]]; then
        "$adb_bin" devices -l < /dev/null 2> /dev/null
    else
        "${bh[@]}" "$sadb devices -l" < /dev/null 2> /dev/null
    fi | tr -d '\r' | awk '$2 == "device" {u = ""; for (i = 3; i <= NF; i++) if ($i ~ /^usb:/) u = $i; print $1, u}'
}

find_unit() {
    local w l n
    for w in laptop "build host"; do
        [[ $w == laptop ]] || ((${#bh[@]})) || continue
        l=$(devices "$w" || true)
        if [[ -n ${ANDROID_SERIAL:-} ]]; then
            n=$(awk -v s="$ANDROID_SERIAL" '$1 == s || $2 == s {print; exit}' <<< "$l")
        else
            n=$(grep -E "^(fune|funeos)_${board}_" <<< "$l" || true)
            [[ $n != *$'\n'* ]] || die "more than one ${board} unit on the $w adb: ${n//$'\n'/ }"
        fi
        [[ -n $n ]] || continue
        where=$w ser=${n%% *}
        [[ $board != r1 || -z ${n#* } || $n != *" usb:"* ]] || ser=${n##* }
        return 0
    done
    local h
    h=$(board_noadb "$board") && die "$h"
    die "no $board unit on this host's adb${bh[*]:+ or the build host adb}"
}

ident() {
    local id
    id=$(D "$boardid" | head -n 1)
    [[ $id == "$board" ]] || die "$ser on the $where adb is board '$id', not the $board"
}

lock_try() {
    local w a
    w=$(D "mkdir $R$lock 2> /dev/null && { echo $owner 2> /dev/null > $R$lock/owner || rm -rf $R$lock 2> /dev/null; }; cat $R$lock/owner 2> /dev/null; true") || w=
    if [[ $w == "$owner" ]]; then
        locked=1
        return 0
    fi
    a=$(D "[ \"\$(cat $R$lock/owner 2> /dev/null)\" = $owner ] && rm -rf $R$lock 2> /dev/null && echo removed; true") || a=
    if [[ $a == removed && -z $w ]]; then
        say "device lock owner not read back: $owner's own lock removed" >&2
    elif [[ $a == removed ]]; then
        say "device lock owner read back as '$w': $owner's own lock removed" >&2
    elif [[ -n $w ]]; then
        say "device lock held by '$w'" >&2
        return 1
    else
        say "device lock owner not read back, nothing removed" >&2
    fi
    return 2
}

lock_take() {
    lock_try || exit 75
}

lock_free() {
    local a
    ((locked)) || return 0
    if ! a=$(D "w=\$(cat $R$lock/owner 2> /dev/null); if [ ! -e $R$lock ]; then echo gone; elif [ \"\$w\" = $owner ]; then rm -rf $R$lock 2> /dev/null; [ -e $R$lock ] && echo kept || echo ok; else echo \"owner \$w\"; fi; true"); then
        say "device lock not released: no read, adb gone" >&2
    elif [[ $a == kept ]]; then
        say "device lock not released: $owner's own lock did not remove" >&2
    elif [[ $a == gone ]]; then
        say "device lock already gone, not released by $owner" >&2
    elif [[ $a == "owner "* ]]; then
        say "device lock not released, its owner is '${a#owner }', not $owner" >&2
    elif [[ $a != ok ]]; then
        say "device lock not released: no read, the answer '$a'" >&2
    fi
    locked=0
}

put_file() {
    local f=$1 dst=$2 t
    if [[ $where == laptop ]]; then
        A push "$f" "$dst" > /dev/null
        return
    fi
    [[ -n $stmp ]] || die "$what with the unit on the build host needs flash_tmp in $(lp "$conf") (or FUNEOS_FLASH_TMP)"
    t=$(S "mktemp $stmp/flashsh.put.XXXXXX") && [[ -n $t ]] || die "no tmp file in $stmp on the build host"
    if ! rsync -a "$f" "${shost:+$shost:}$t" || ! S "timeout $adb_s $sadb -s $ser push $t $dst > /dev/null"; then
        S "rm -f $t" || true
        die "$(lp "$f") not pushed through the build host"
    fi
    S "rm -f $t"
}

pair_check() {
    local k=$1 p=$2 m=$3 e=${1^^}
    [[ -z $p$m || (-n $p && -n $m) ]] || die "flash_$k and flash_${k}_md5 go together: set both or neither in" \
        "$(lp "$conf") (or FUNEOS_FLASH_$e and FUNEOS_FLASH_${e}_MD5)"
    [[ -z $p || $p == /* ]] || die "flash_$k $p is not an absolute path on the build host"
    [[ -z $m || $m =~ ^[0-9a-f]{32}$ ]] || die "flash_${k}_md5 $m is not an md5"
}

host_md5() {
    local n=$1 p=$2 m=$3 have
    have=$(S "md5sum < $(printf '%q' "$p") 2> /dev/null; true" | cut -c1-32) ||
        die "$n $p: its md5 not read on the build host"
    [[ $have == "$m" ]] || die "$n $p on the build host has md5 ${have:-none}, flash_${n#funeos-}_md5 is $m"
}

tool_put() {
    local n=$1 dst=$2 k=${1#funeos-} src p= m= have from
    src=$(dirname "$(board_factspath)")/$board_arch/$n
    case $n in
        funeos-flock) p=$hflock m=$hflock_md5 ;;
        funeos-plslot) p=$hplslot m=$hplslot_md5 ;;
        funeos-fatck) p=$hfatck m=$hfatck_md5 ;;
    esac
    if [[ -f $src ]]; then
        m=$(md5sum < "$src" | cut -c1-32) from="the tree has"
        put_file "$src" "$dst"
    else
        [[ -n $p ]] || die "$3, and no $(lp "$src"): set flash_$k and flash_${k}_md5 in $(lp "$conf")" \
            "(or FUNEOS_FLASH_${k^^} and FUNEOS_FLASH_${k^^}_MD5)"
        if [[ $where == laptop ]]; then
            ((${#bh[@]})) || die "$n comes from $p on the build host and no build host is set: set flash_cmd and" \
                "flash_host in $(lp "$conf") (or FUNEOS_FLASH_CMD)"
            die "$ser is on the laptop adb: $n comes from $p on the build host, plug the unit into the build host's USB"
        fi
        host_md5 "$n" "$p" "$m"
        from="flash_${k}_md5 is"
        S "timeout $adb_s $sadb -s $ser push $(printf '%q' "$p") $dst > /dev/null" ||
            die "$n $p not pushed from the build host"
    fi
    have=$(D "chmod 700 $R$dst && md5sum < $R$dst; true" | cut -c1-32)
    [[ $have == "$m" ]] || die "pushed $n md5 ${have:-none}, $from $m${4:-}"
    [[ -f $src ]] || say "$n from $p on the build host, md5 $m"
}

rundir() {
    [[ -z $rdm ]] || return 0
    [[ $(D "rm -rf $R$rd; mkdir -m 700 $R$rd && echo ok; true") == ok ]] || return 1
    rdm=1
}

helper() {
    local want have
    want=$(md5sum < "$src" | cut -c1-32)
    have=$(D "md5sum < $R/usr/libexec/funeos-cardfw 2> /dev/null; true" | cut -c1-32)
    T= HE=
    if [[ $have == "$want" ]]; then
        H=$R/usr/libexec/funeos-cardfw
        return 0
    fi
    rundir || die "the unit's $rd not made fresh"
    put_file "$src" $rd/funeos-cardfw
    have=$(D "chmod 600 $R$rd/funeos-cardfw && md5sum < $R$rd/funeos-cardfw; true" | cut -c1-32)
    [[ $have == "$want" ]] || die "pushed funeos-cardfw md5 ${have:-none}, the tree has $want"
    H=$R$rd/funeos-cardfw
    want=$(md5sum < "$bsrc" | cut -c1-32)
    put_file "$bsrc" $rd/funeos-bounded.sh
    have=$(D "chmod 600 $R$rd/funeos-bounded.sh && md5sum < $R$rd/funeos-bounded.sh; true" | cut -c1-32)
    [[ $have == "$want" ]] || die "pushed funeos-bounded.sh md5 ${have:-none}, the tree has $want"
    HE="FUNEOS_BOUNDED=$R$rd/funeos-bounded.sh "
    have=$(D "[ -x $R/usr/bin/funeos-flock ] && echo yes; true") || die "the unit's funeos-flock not looked for over adb"
    if [[ $have != yes ]]; then
        tool_put funeos-flock $rd/funeos-flock "no funeos-flock on the unit for the pushed funeos-cardfw"
        HE="${HE}FUNEOS_FLOCK=$R$rd/funeos-flock "
    fi
    have=$(D "tr '\000' '\n' < $R/usr/bin/funeos-fatck | grep -q -F -e 'funeos-fatck --close PATH' && echo yes; true") ||
        die "the unit's funeos-fatck not read over adb"
    [[ $have != yes ]] || return 0
    tool_put funeos-fatck $rd/funeos-fatck \
        "the unit's funeos-fatck reads no card layout or closes no check record for the pushed funeos-cardfw"
    HE="${HE}FUNEOS_FATCK=$R$rd/funeos-fatck "
}

slot_off() {
    local f=$R/usr/bin/funeos-plslot w=$R/data/funeos out found left
    local why="no funeos-plslot on the unit to remove its player package or go back records"
    found=$(D "for p in $w/player $w/player.new $w/player.gone; do [ -e \$p ] || [ -L \$p ] && echo slot; done; for p in $w/player.prev $w/player.prev.next $w/player.allow $w/player.back; do [ -e \$p ] || [ -L \$p ] && echo rec; done; true") ||
        die "the unit's player package not looked for over adb, not flashed"
    [[ -n $found ]] || return 0
    out=$(D "[ -f $f ] && echo yes; true") || die "the unit's funeos-plslot not looked for over adb, not flashed"
    if [[ $out == yes && $found == *rec* ]]; then
        out=$(D "tr '\000' '\n' < $f | grep -q -F 'go back records left' && echo yes; true") || die "the unit's funeos-plslot not read over adb, not flashed"
        why="the unit's funeos-plslot does not remove every go back record"
    fi
    if [[ $out != yes ]]; then
        rundir || die "the unit's $rd not made fresh"
        tool_put funeos-plslot $rd/funeos-plslot "$why" ", not flashed"
        f=$R$rd/funeos-plslot
    fi
    out=$(D "$f remove flash 2>&1; echo rc \$?") || die "funeos-plslot remove flash got no answer over adb, not flashed"
    sed '/^rc [0-9]*$/d; s/^/  /' <<< "$out"
    [[ $(sed -n 's/^rc \([0-9]*\)$/\1/p' <<< "$out" | tail -n 1) == 0 ]] ||
        die "the player package was not removed, not flashed"
    left=$(D "for p in $w/player.prev $w/player.prev.next $w/player.allow $w/player.back; do [ -e \$p ] || [ -L \$p ] && echo \${p##*/}; done; true") ||
        die "the unit's go back records not looked for over adb, not flashed"
    [[ -z $left ]] || die "funeos-plslot remove flash left ${left//$'\n'/ } on the unit (the reason is in its" \
        "/tmp/funeos/funeos.log), not flashed"
    if [[ $found == *slot* && $found == *rec* ]]; then
        say "player package and go back records removed before the flash"
    elif [[ $found == *slot* ]]; then
        say "player package removed before the flash"
    else
        say "go back records removed before the flash"
    fi
}

table_put() {
    local t=$tree/player/out/$board/datatable b="nice -n 10 env BOARD=$board player/build.sh table" want have
    ((${#bh[@]})) && [[ -n $tree ]] || die "the unit has no /etc/funeos/datatable and its tar needs this tree's, built in the" \
        "build host tree: set flash_cmd and flash_tree in $(lp "$conf"); no tar taken"
    tree_lock
    if [[ -z $tabled ]]; then
        S "cd $tree && { if command -v systemd-run > /dev/null 2>&1; then $lite $b; else $b; fi; } > /dev/null" ||
            die "BOARD=$board player/build.sh table failed in the build host tree $tree"
        tabled=1
    fi
    want=$(S "md5sum < $t" | cut -c1-32)
    [[ $want =~ ^[0-9a-f]{32}$ ]] || die "no data table $t on the build host"
    rundir || die "the unit's $rd not made fresh"
    T=$R$rd/funeos-datatable
    S "timeout $adb_s $sadb -s $ser push $t $rd/funeos-datatable > /dev/null" || die "the data table of $tree not pushed"
    tree_free
    have=$(D "chmod 600 $R$rd/funeos-datatable && md5sum < $R$rd/funeos-datatable; true" | cut -c1-32)
    [[ $have == "$want" ]] || die "pushed data table md5 ${have:-none}, the tree's has $want"
}

judge_drop() {
    [[ -z $judged ]] || D "rm -f $R/tmp/funeos-xfwsig; true" > /dev/null
    [[ -z $xj ]] || S "rm -f $xj" > /dev/null
    judged= xj=
}

judge_sigs() {
    local desc=$1 utk=$2 sigs n out rc
    [[ $x_testkey != "$utk" ]] || return 0
    sigs=$(D "for f in $R$card/$board.upt*.sig; do [ -e \"\$f\" ] || [ -L \"\$f\" ] && echo \"\${f##*/}\"; done; true") ||
        die "the card's .sig files not listed over adb, not flashed"
    [[ -n $sigs ]] || return 0
    while IFS= read -r n; do
        [[ $n =~ ^$board\.upt[A-Za-z0-9._+-]*\.sig$ ]] || die "the card holds '$n', not a $board.upt .sig name flash.sh takes, not flashed"
    done <<< "$sigs"
    say "$xl marker $x_testkey on a marker $utk unit:" \
        "$xl's funeos-fwsig judges $(tr '\n' ' ' <<< "$sigs")before the flash"
    [[ $x_fwsig =~ ^[0-9a-f]{32}$ ]] || die "$desc carries no funeos-fwsig to judge the card's .sig files, not flashed"
    [[ $(S "md5sum < $xj" | cut -c1-32) == "$x_fwsig" ]] || die "the copy of $desc's funeos-fwsig is not $x_fwsig, not flashed"
    judged=1
    D "rm -f $R/tmp/funeos-xfwsig; true" > /dev/null || die "the unit's /tmp/funeos-xfwsig not cleared over adb, not flashed"
    S "timeout $adb_s $sadb -s $ser push $xj /tmp/funeos-xfwsig > /dev/null" || die "$desc's funeos-fwsig not pushed, not flashed"
    [[ $(D "chmod 700 $R/tmp/funeos-xfwsig && md5sum < $R/tmp/funeos-xfwsig; true" | cut -c1-32) == "$x_fwsig" ]] ||
        die "$desc's funeos-fwsig on the unit is not $x_fwsig, not flashed"
    while IFS= read -r n; do
        out=$(D "${HE}sh $H dropsig $board $n $R/tmp/funeos-xfwsig; echo rc \$?") || die "dropsig $n got no answer over adb, not flashed"
        rc=$(sed -n 's/^rc \([0-9]*\)$/\1/p' <<< "$out" | tail -n 1)
        sed '/^rc [0-9]*$/d; s/^/  /' <<< "$out"
        if [[ $rc == 0 ]]; then
            held+=${held:+ }$n
        elif [[ $rc != 1 || $out != *"cardfw: $n checks, kept"* ]]; then
            [[ $(D "[ -e $R$card/$n.bad ] && [ ! -e $R$card/$n ] && echo held; true") != held ]] || held+=${held:+ }$n
            die "$desc's funeos-fwsig gave no verdict on $n, not flashed"
        fi
    done <<< "$sigs"
}

sig_held() {
    local out n=$held
    held=
    out=$(D "${HE}sh $H dropsig $1 $board $n; echo rc \$?") || return 1
    sed '/^rc [0-9]*$/d; s/^/  /' <<< "$out"
    [[ $(sed -n 's/^rc \([0-9]*\)$/\1/p' <<< "$out" | tail -n 1) == 0 ]]
}

sig_back() {
    local n=$held u=0 b=
    [[ -n $n ]] || return 0
    up && u=1 && b=$(D "md5sum < $R/usr/bin/funeos 2> /dev/null; true" | cut -c1-32)
    if [[ $b == "$x_build" ]]; then
        held=
        if [[ $xl == K ]]; then
            say "the unit runs K $x_build, whose funeos-fwsig refuses $n: kept as .bad on the card;" \
                "funeos-cardfw dropsig back $board $n once X runs again," \
                "funeos-cardfw dropsig gone $board $n to keep K" >&2
        else
            say "the unit runs X $x_build, whose funeos-fwsig refuses $n: kept as .bad on the card;" \
                "funeos-cardfw dropsig back $board $n once K runs again," \
                "funeos-cardfw dropsig gone $board $n to keep X" >&2
        fi
        return 0
    fi
    if ((locked && u)) && sig_held back; then
        return 0
    fi
    held=
    say "$n held as .bad on the card, not all put back: funeos-cardfw dropsig back $board $n" >&2
}

helper_drop() {
    [[ -z $pf && -z $jw ]] || return 0
    T=
    [[ -n $rdm ]] || return 0
    D "rm -rf $R$rd; true" > /dev/null
    rdm=
}

unit() {
    local f
    f=$(D "${HE}sh $H unit ${1:-}") && [[ -n $f ]] || return 1
    [[ ${f##*$'\n'} == "cardlock "* ]] ||
        { say "a unit read of $(printf %s "$f" | wc -c) bytes ends at '${f##*$'\n'}', not its cardlock line: not taken"; return 1; }
    facts=$f
}
fact() { awk -v k="$1" '$1 == k {sub(/^[^ ]+ ?/, ""); print; exit}' <<< "$facts"; }

job() {
    local t0 out rc v=$1
    jout=
    rundir || { say "funeos-cardfw $*: the unit's $rd not made fresh" >&2; return 1; }
    D "rm -f $R$rd/cardfw-job.log; true" > /dev/null
    jw=$*
    A shell "umask 077; cd / && sh -c '${HE}nohup setsid sh ${pf:-$H} $* > $R$rd/cardfw-job.log 2>&1 < /dev/null &'; sleep 1" > /dev/null 2>&1 || true
    t0=$SECONDS
    until out=$(D "[ -e $R$rd/cardfw-job.log ] && echo started; true"); do
        ((SECONDS - t0 < job_s)) || { say "funeos-cardfw $*: its start not read in $job_s s, adb gone" >&2; exit 1; }
        sleep "$poll"
    done
    [[ $out == started ]] || { say "funeos-cardfw $* did not start" >&2; jw=; return 1; }
    t0=$SECONDS
    while ((SECONDS - t0 < job_s)); do
        out=$(D "cat $R$rd/cardfw-job.log 2> /dev/null; true") || out=
        if [[ $out == *"cardfw: end $v rc "* ]]; then
            jout=$(sed '/^cardfw: end /d; s/^/  /' <<< "$out")
            [[ -z $jout ]] || printf '%s\n' "$jout"
            rc=$(sed -n "s/^cardfw: end $v rc \([0-9]*\)\$/\1/p" <<< "$out" | tail -n 1)
            D "rm -f $R$rd/cardfw-job.log; true" > /dev/null
            jw=
            return "${rc:-1}"
        fi
        sleep "$poll"
    done
    say "funeos-cardfw $* gave no end line in $job_s s" >&2
    exit 1
}

tree_lock() {
    local d l who= waited=0 lk
    [[ -n $shost || $(realpath -m "$tree") != "$repo" ]] || return 0
    need tmp
    lk=$stmp/$(basename "$tree")/tree.lock
    d=$(mktemp -d "${TMPDIR:-/tmp}/flashtree.XXXXXX") && mkfifo "$d/i" "$d/o" || die "no lock fifos in ${TMPDIR:-/tmp}"
    "${bh[@]}" "mkdir -p -m 700 ${lk%/*} && exec 9>> $lk || exit 1; if ! flock -n 9; then echo \"wait \$(head -n 1 $lk)\"; flock -w $job_s 9 || exit 1; fi; echo '$owner $board pid $$' > $lk; echo locked; exec timeout $job_s cat > /dev/null" \
        < "$d/i" > "$d/o" 2>&1 &
    tlpid=$!
    exec {tlw}> "$d/i" {tlr}< "$d/o"
    rm -rf "${d:?}"
    while IFS= read -r l <&"$tlr"; do
        [[ $l == "wait "* ]] || break
        who=${l#wait } waited=1
        say "the build host tree $tree is held by ${who:-another run}: waiting"
    done
    [[ $l == locked ]] || ((waited == 0)) || die "the build host tree $tree still held by ${who:-another run} after $job_s s"
    [[ $l == locked ]] || die "the build host tree $tree not locked${l:+: $l}"
    sync_tree
}

tree_free() {
    [[ -n $tlpid ]] || return 0
    exec {tlw}>&- {tlr}<&-
    wait "$tlpid" || true
    tlpid=
}

sync_tree() {
    S "[ ! -e $tree ] || [ -f $tree/player/dev/flash.sh ] || [ -z \"\$(ls -A $tree 2> /dev/null)\" ]" ||
        die "the build host tree $tree is neither empty nor a funeos tree, not synced: set flash_tree in $(lp "$conf")"
    S "mkdir -p $tree" || die "the build host tree $tree not made"
    local ex
    ex=$(git -C "$repo" rev-parse --path-format=absolute --git-path info/exclude 2> /dev/null) && [[ -f $ex ]] || ex=/dev/null
    rsync -a --delete --exclude .git --exclude-from="$ex" \
        --exclude bench/out --exclude player/out --exclude player/bt/out --exclude player/bt/out-a64 --exclude player/audio/out \
        --exclude player/mtp/out --exclude build/pkg/out --exclude build/pkg/out-a64 --exclude work \
        "$repo/" "${shost:+$shost:}$tree/" {tlw}>&- {tlr}<&- || die "the tree $(lp "$repo") not synced to the build host tree $tree"
    if ! S "[ -e $tree/work ] || [ -L $tree/work ]"; then
        [[ -n $stock ]] || die "the build host tree $tree has no work/: set flash_stock in $(lp "$conf") (or FUNEOS_FLASH_STOCK) to the stock unpack dir"
        S "ln -s $stock $tree/work" || die "work/ of $tree not linked to $stock"
    fi
    S "test -x $tree/build/$board/fw.sh" || die "the build host tree $tree has no build/$board/fw.sh after the sync"
    say "build host tree $tree synced from $(lp "$repo")"
}

info() {
    local out
    tree_lock
    out=$(S "cd $tree && t=\$(mktemp -d $stmp/flashinfo.XXXXXX) && { TMPDIR=\$t${xj:+ FUNEOS_INFO_FWSIG=$xj} build/$board/fw.sh info $(printf '%q' "$1") $(printf '%q' "$2"); rc=\$?; rmdir \$t; exit \$rc; }") ||
        die "fw.sh info $1 $2 failed"
    tree_free
    [[ $(awk '$1 == "board" {print $2}' <<< "$out") == "$board" ]] || die "$1 is not a $board image"
    [[ $(awk '$1 == "version" {print $2}' <<< "$out") == "$2" ]] || die "$1 does not carry $2"
    if [[ $(awk '$1 == "tag" {print $2}' <<< "$out") != yes ]]; then
        [[ ${3:-} == untagged ]] || die "$1 carries no version tag, so its version is not known"
        say "$1 carries no version tag: $2 is one of its strings, not checked as its version"
    fi
    x_md5=$(awk '$1 == "md5" {print $2}' <<< "$out")
    x_build=$(awk '$1 == "build" {print $2}' <<< "$out")
    x_size=$(awk '$1 == "size" {print $2}' <<< "$out")
    x_testkey=$(awk '$1 == "testkey" {print $2}' <<< "$out")
    x_trailer=$(awk '$1 == "trailer" {print $2}' <<< "$out")
    x_fwsig=$(awk '$1 == "fwsig" {print $2}' <<< "$out")
    [[ $x_md5 =~ ^[0-9a-f]{32}$ && $x_build =~ ^[0-9a-f]{32}$ && $x_size =~ ^[0-9]+$ ]] || die "fw.sh info $1: $out"
    x_twin=$board.upt.$2-${x_md5:0:8}.bak
    [[ $x_twin =~ ^$board\.upt\.[A-Za-z0-9._+-]+\.bak$ ]] || die "twin name $x_twin"
    say "$1: board $board, version $2, build $x_build, md5 $x_md5, $x_size bytes"
}

push_twin() {
    local img=$1 twin=$2 md5=$3 have dst=$card/$2.push
    have=$(D "md5sum < $R$card/$twin 2> /dev/null; true" | cut -c1-32)
    if [[ $have == "$md5" ]]; then
        say "$twin on the card, md5 $md5"
        return 0
    fi
    S "$sadb -s $ser push $(printf '%q' "$img") $dst > /dev/null"
    if S "test -f $(printf '%q' "$img.sig")"; then
        S "$sadb -s $ser push $(printf '%q' "$img.sig") $card/$twin.sig.push > /dev/null"
    fi
    job twin "$board" "$twin" "$md5" || die "twin $twin not placed"
}

others() {
    local b l=$board
    for b in $(fact records); do
        [[ $b == "$board" || $b == none ]] || l="$l $b"
    done
    echo "$l"
}

ago() {
    local s
    s=$(fact start_at)
    s=${s%%.*}
    [[ $s =~ ^[0-9]+$ && $(fact uptime) =~ ^[0-9]+$ ]] || { echo 0; return; }
    echo $(($(fact uptime) - s))
}

promo() {
    local bad=0 st rest f x fl
    st=$(fact start)
    if [[ ${st%% *} == */usr/bin/funeos && $st != *--safe* && $(fact healthy) == yes && $(ago) -gt 600 ]]; then
        say "promote: last start $st, healthy, up $(ago) s: ok"
    else
        say "promote: last start '$st', healthy $(fact healthy), up $(ago) s: no"
        bad=1
    fi
    rest=$board_flash_rest
    read -r -a fl <<< "$(fact devflags)"
    f=
    for x in "${fl[@]}"; do
        if [[ $x == nowarmtrim ]]; then
            say "promote: dev/ holds 'nowarmtrim', the trim off switch: ok"
        else
            f+=${f:+ }$x
        fi
    done
    if [[ $(fact devbin) == no && ( -z $f || $f == "$rest" ) ]]; then
        say "promote: no dev binary, dev/ holds '${f}': ok"
    else
        say "promote: dev binary $(fact devbin), dev/ holds '$f': no"
        bad=1
    fi
    [[ $(fact crashnet) == no ]] && say "promote: no crash net record: ok" || { say "promote: a crash net record: no"; bad=1; }
    x=$(fact modules)
    if [[ $x == ok ]]; then
        say "promote: every modules.order row and the sound card ended 0: ok"
    else
        say "promote: modules ${x:-none}: no"
        bad=1
    fi
    if [[ -n $(fact flashed) ]]; then
        say "promote: cardfw.flashed $(fact flashed): no"
        bad=1
    elif [[ -z $(fact flashed_twin) ]]; then
        say "promote: no cardfw.flashed, flashed before flash.sh: no"
        bad=1
    else
        if [[ $(fact flashed_hang) == "$(fact hang)" && $(fact flashed_kcrash) == "$(fact kcrash)" ]]; then
            say "promote: hang.log and kcrash/ as at the flash: ok"
        else
            say "promote: hang.log '$(fact hang)' kcrash '$(fact kcrash)', at the flash '$(fact flashed_hang)' '$(fact flashed_kcrash)': no"
            bad=1
        fi
        local rtwin rmd5 rbuild
        read -r rtwin rmd5 rbuild <<< "$(fact flashed_twin)"
        if [[ $(D "md5sum < $R$card/$rtwin 2> /dev/null; true" | cut -c1-32) == "$rmd5" && $(fact bin) == "$rbuild" ]]; then
            say "promote: $rtwin on the card, md5 $rmd5, /usr/bin/funeos is its build: ok"
        else
            say "promote: $rtwin md5 or /usr/bin/funeos differs from the flash: no"
            bad=1
        fi
    fi
    return $bad
}

distance() {
    local k=${1#"$board".upt.} x=$2 ks xs n
    k=${k%-*.bak}
    ks=$(sed -n 's/.*-g\([0-9a-f]\{7,\}\)$/\1/p' <<< "$k")
    xs=$(sed -n 's/.*-g\([0-9a-f]\{7,\}\)\(-dirty\)\{0,1\}$/\1/p' <<< "$x")
    [[ -n $ks ]] || ks=$k
    [[ -n $xs ]] || xs=$x
    if n=$(git -C "$repo" rev-list --count "$ks..$xs" 2> /dev/null); then
        say "K $k to X $x: $n commits"
    else
        say "K $k to X $x: commits not counted, $ks or $xs is not in the git tree $(lp "$repo")"
    fi
}

mode_check() {
    local m
    m=$(fact usb)
    [[ $m == charge ]] && return 0
    say "usb mode $m"
    return 1
}

stale_flag() {
    [[ $(fact charge) == mine ]] || return 0
    say "a charge flag from an earlier run, removed"
    D "${HE}sh $H charge off" > /dev/null
}

flag_on() {
    local t0
    mode_check && return 0
    D "${HE}sh $H charge on $owner" | sed 's/^/  /'
    flagged=1
    t0=$SECONDS
    while ((SECONDS - t0 < 60)); do
        sleep "$poll"
        up && unit light || continue
        mode_check > /dev/null && { say "usb mode charge"; return 0; }
    done
    die "usb mode $(fact usb) 60 s after the charge flag"
}

flag_off() {
    local t0=$SECONDS
    ((flagged)) || return 0
    if ((!locked)); then
        flagged=0
        say "the charge flag stays on the unit, written only under the device lock: flash.sh plan $board removes it" >&2
        return 0
    fi
    while ((SECONDS - t0 < 60)); do
        if up && [[ $(D "${HE}sh $H charge off >/dev/null && echo ok; true") == ok ]]; then
            flagged=0
            sleep "$poll"
            t0=$SECONDS
            until up || ((SECONDS - t0 >= 60)); do
                sleep "$poll"
            done
            return 0
        fi
        sleep "$poll"
    done
    # TODO: dev/dock goes once no dev unit runs a pre-rename player
    say "charge flag not removed: adb -s $ser shell 'rm /data/funeos/dev/charge /data/funeos/dev/dock /data/funeos/cardfw.charge'" >&2
}

upt_now() {
    local m
    m=$(D "md5sum < $R$card/$board.upt 2> /dev/null; true" | cut -c1-32)
    if [[ -n $m && $m == "$(awk '{print $4}' <<< "$k_line")" ]]; then
        echo K
    elif [[ -n $m && $m == "$x_md5" ]]; then
        echo X
    else
        echo "md5 ${m:-none}"
    fi
}

finish() {
    local rc=$? w=
    set +e
    tree_free
    [[ -z $rmode ]] ||
        say "mtd5 may still read ota:kernel2, the recovery boot next: funeos-cardfw boot Normal resets it" >&2
    if [[ -n $pf || -n $jw ]]; then
        w="the device lock"
        ((!flagged)) || w+=", the charge flag"
        if [[ -n $pf ]]; then
            say "the pause may still run on the unit: $w and $rd stay with $owner" >&2
        else
            say "funeos-cardfw $jw may still run on the unit: $w and $rd stay with $owner" >&2
        fi
        locked=0 flagged=0
    fi
    [[ -z $x_left ]] ||
        say "$board.upt reads $(upt_now), not read back from the card: run flash.sh place-k $board${w:+ once the job has ended and $owner has released the device lock}" >&2
    [[ -z $pinned ]] || ! pin_kept ||
        say "the usbDebug pin stays on the unit: settings.ini keeps usbDebug=on, settings.ini.pin and cardfw.pin kept: flash.sh place-k $board settles it" >&2
    sig_back
    flag_off
    judge_drop
    helper_drop
    lock_free
    return $rc
}

pre() {
    find_unit
    [[ ${1:-} != copy || $where != laptop ]] ||
        die "$ser is on the laptop adb: no image or /data tar goes through the laptop, plug it into the build host's USB"
    say "unit $ser on the $where adb"
    ident
    lock_take
    trap finish EXIT
    trap 'exit 1' HUP INT TERM
    helper
    unit || die "no complete unit read, stopped"
    poweron_gate
    k_line=$(D "cat $R$card/$board.upt.k 2> /dev/null; true")
}

poweron_gate() {
    local p
    p=$(fact poweron)
    [[ $p != none ]] || return 0
    if [[ -z $p ]]; then
        p="no poweron line in the unit read"
    else
        p="settings.ini $p above 0 overrides the start volume"
    fi
    if [[ $(fact player) == none && $(fact launcher) == no ]]; then
        say "$p, funeOS found stopped: nothing changed, funeOS left stopped, the device lock stays with $owner" >&2
        locked=0
        exit 1
    fi
    die "$p: nothing changed, not run"
}

stopped_hold() {
    say "$1: state.json volume and headsetVolume 0 not read back or funeOS not restarted, funeOS left stopped, the device lock stays with $owner" >&2
    locked=0
    exit 1
}

zeroed() {
    [[ $(fact state) == ok && $(fact volume) == 0 && $(fact status) != playing ]] &&
        [[ $(fact headset) == 0 || ( -z $(fact headset) && $(fact headsetkey) == no ) ]]
}

state_line() {
    echo "$(fact state), volume '$(fact volume)', headsetVolume '$(fact headset)' (player key $(fact headsetkey)), status '$(fact status)'"
}

plan_checks() {
    local bad=0 x
    say "battery $(fact battery) %, usb power $(fact usbpower), uptime $(fact uptime) s"
    say "running $(fact version), build $(fact build), /usr/bin/funeos $(fact bin), seq $(fact seq)"
    say "usb debugging $(fact usbdebug), image marker $(fact testkey)"
    zeroed ||
        say "state.json $(state_line): flash.sh flash pauses the player and writes volume and headsetVolume 0 under its claim"
    say "card $(fact card), free $(fact cardfree) KB, busy $(fact busy), usb $(fact usb), charge flag $(fact charge)"
    x=0
    rundir || die "the unit's $rd not made fresh"
    job check $(others) || x=1
    ((x == 0)) || bad=1
    [[ $jout != *"  cardfw: $board.upt md5 "* ]] || say "$board.upt is not K: run flash.sh place-k $board"
    [[ -n $k_line ]] && say "record $k_line" || { say "no K record for $board, run flash.sh first"; bad=1; }
    [[ $(fact marker) == none ]] || say "restore marker $(fact marker)"
    if [[ $(fact pin) == lone ]]; then
        say "settings.ini.pin is on the unit with no cardfw.pin (pin lone): check it against settings.ini, then flash.sh pindrop $board removes it"
        bad=1
    elif [[ $(fact pin) != none ]]; then
        say "a usbDebug pin from an earlier run is on the unit (pin $(fact pin)): flash.sh place-k $board puts settings.ini back, flash.sh pindrop $board keeps the current one"
        bad=1
    fi
    return $bad
}

cmd_plan() {
    pre
    stale_flag
    D "${HE}sh $H unmark stale" | sed 's/^/  /'
    pin_left || true
    unit
    local rc=0
    plan_checks || rc=1
    [[ -z $k_line ]] || distance "$(awk '{print $3}' <<< "$k_line")" "$(fact version)"
    promo || true
    ((rc == 0)) && say "plan: ready to flash" || say "plan: not ready"
    return $rc
}

boot_mode() {
    local m
    m=$(D "${HE}sh $H boot $1")
    sed 's/^/  /' <<< "$m"
    grep -qx "cardfw: bootmode.sh $1 rc 0, mtd5 reads $2" <<< "$m"
}

pin_kept() {
    local a=
    [[ -n $quiet ]] || a=$(D "[ -e $R/data/funeos/cardfw.pin ] && echo kept || echo none; true") || a=
    [[ -n $a ]] || { [[ $pinrc == 0 ]] && a=kept; }
    [[ $a == kept ]]
}

pin_left() {
    local rc=0
    [[ $(fact pin) != none && $(fact pin) != lone ]] || return 0
    say "a usbDebug pin from an earlier run is on the unit (pin $(fact pin))"
    job usbdebug undo settle || rc=$?
    ((rc != 5)) || stopped_hold "the usbDebug pin undo"
    ((rc != 0 && rc != 4)) || return 0
    say "the usbDebug pin kept, see above: flash.sh pindrop $board keeps the current settings.ini" >&2
    return 1
}

revert() {
    local why=$1 ok=1 rc kp=
    say "flash failed: $why, putting K back"
    if ! up; then
        say "unit not on adb, K not put back: run flash.sh place-k $board when it is" >&2
        x_left=
        exit 1
    fi
    helper
    if ! boot_mode Normal ota:kernel && ! boot_mode Normal ota:kernel; then
        say "mtd5 does not read back ota:kernel after a second try" >&2
        ok=0
    else
        rmode=
    fi
    if job place "$board" K; then
        D "${HE}sh $H unmark" > /dev/null
        x_left=
        say "K back as $board.upt"
    else
        say "place K failed: $board.upt reads $(upt_now), not read back from the card: run flash.sh place-k $board" >&2
        x_left=
        ok=0
    fi
    if [[ -n $pinned ]]; then
        rc=0
        job usbdebug undo || rc=$?
        if ((rc == 4)); then
            kp="unit runs $xl $x_build with usbDebug=on kept (pin), settings.ini not restored"
            pinned=
        elif ((rc == 0)); then
            pinned=
        elif ((rc == 5)); then
            say "the usbDebug pin undo: state.json volume and headsetVolume 0 not read back or funeOS not restarted, funeOS left stopped, the device lock stays with $owner" >&2
            locked=0
            ok=0
        else
            say "settings.ini not put back from its usbDebug pin backup, see above" >&2
            ok=0
        fi
    fi
    ((ok)) || say "revert incomplete, see above" >&2
    [[ -z $kp ]] || say "$kp" >&2
    exit 1
}

card_up() {
    if [[ $(fact card) == rw ]]; then
        ((rwt >= 0)) || rwt=$SECONDS
    else
        rwt=-1
    fi
    [[ $(fact restoring) == none && $(fact cardlock) != [0-9]* ]] || return 1
    [[ $(fact card) == rw ]] || return 2
    ((SECONDS - rwt >= grace_s))
}

scan_end() {
    D "for f in funeos.scanned funeos.healthy; do [ -e $R/tmp/funeos/\$f ] && { echo \$f; break; }; done; true" |
        head -n 1
}

restore_wait() {
    local t0=$SECONDS c g= hs
    hs=$(D "cat $R/data/funeos/dev/healthy_s 2> /dev/null; true" | head -n 1) || hs=
    [[ $hs =~ ^[1-9][0-9]{0,5}$ ]] || hs=600
    rwt=-1
    while ((SECONDS - t0 < settle_s + hs)); do
        if up && unit light; then
            if [[ $(fact marker) == none ]]; then
                say "the launcher restore put K back"
                return 0
            fi
            c=0
            card_up || c=$?
            if ((c == 0)) && g=$(scan_end) && [[ -n $g ]]; then
                if [[ $(fact busy) == *lun* || $(fact usb) == *storage* || $(fact usb) == *umtprd* ]]; then
                    blocked "usb $(fact usb), busy $(fact busy)"
                fi
                job place "$board" K || blocked "place K on the rw card failed"
                D "${HE}sh $H unmark" > /dev/null
                say "K back by place K on the rw card after $g"
                return 0
            fi
            if ((c == 2)) && [[ $(fact launcher) == no && $(fact player) == none ]]; then
                stopped_place
                return 0
            fi
        fi
        sleep "$poll"
    done
    g=$(scan_end) || g=
    blocked "K not back $((settle_s + hs)) s after the boot: card $(fact card), busy $(fact busy), scan mark ${g:-none}"
}

card_wait() {
    local t0=$SECONDS
    rwt=-1
    while ((SECONDS - t0 < settle_s)); do
        if up && unit light && card_up && [[ $(fact busy) == none ]]; then
            return 0
        fi
        sleep "$poll"
    done
    say "K booted, card $(fact card), busy $(fact busy) $settle_s s after the boot:" \
        "not checked, run flash.sh plan $board" >&2
    exit 1
}

blocked() {
    local k
    k=$(awk '{print $3}' <<< "$k_line")
    say "blocked: $1. K is ${k:-named by the record on the card}, $board.upt is not K; the device lock stays with $owner" >&2
    locked=0
    exit 1
}

stopped_place() {
    local b rc=0
    b=$(fact busy)
    [[ $b == none ]] || blocked "card busy: $b"
    [[ $(fact usb) != *storage* && $(fact usb) != *umtprd* ]] || blocked "usb $(fact usb)"
    job stopped "$board" || rc=$?
    parked=1
    ((rc != 3)) || blocked "the card check or a repair blocks the write"
    ((rc == 0)) || blocked "place K with funeOS stopped failed"
    D "${HE}sh $H unmark" > /dev/null
    say "K back by place K with funeOS stopped"
}

after() {
    local m
    unit || die "no complete unit read after the flash: not checked, no tar taken"
    if [[ -n $parked && $(fact card) == none ]]; then
        say "card not mounted with funeOS stopped: checked on the private mount of the stopped place K"
    else
        job check --drop $(others) || die "check after the flash failed"
        m=$(D "cat $R$card/$board.upt.k 2> /dev/null; true")
        [[ $m == "$k_line" ]] || die "the record changed in the flash: $m"
    fi
    [[ $(fact marker) == none ]] || die "the restore marker is still there"
}

tar_pull() {
    local desc=$1 dir=$store/$board name f p x
    [[ $desc =~ ^[A-Za-z0-9._+-]+$ ]] || die "describe $desc, want [A-Za-z0-9._+-]"
    T=
    x=$(D "[ -f $R/etc/funeos/datatable ] && echo yes; true") ||
        die "the unit's /etc/funeos/datatable not read over adb; no tar taken"
    [[ $x == yes ]] || table_put
    name=$(date -u +%Y%m%dT%H%M%SZ)-$desc.tar
    p=$dir/$name
    S "umask 077 && mkdir -p $dir && chmod 700 $dir"
    S "umask 077 && $sadb -s $ser shell 'umask 077; ${HE}sh $H tar${T:+ $T}' | tr -d '\\r' > $p.b64" ||
        { S "rm -f $p.b64"; die "the /data tar did not come over adb"; }
    S "t=\$(sed -n 's/^cardfw: tar //p' $p.b64) && grep -E '^[A-Za-z0-9+/=]+\$' $p.b64 | base64 -d > $p.part &&
        [ \"\$(wc -c < $p.part | tr -d ' ')\" = \"\${t% *}\" ] && [ \"\$(md5sum < $p.part | cut -c1-32)\" = \"\${t#* }\" ] &&
        tar -tf $p.part > /dev/null && chmod 600 $p.part && mv $p.part $p && rm -f $p.b64" ||
        { S "rm -f $p.part $p.b64"; die "the /data tar does not check against the unit's size and md5, removed"; }
    for f in $(S "ls -1 $dir" | grep -E '^[0-9]{8}T[0-9]{6}Z-.*\.tar$' | LC_ALL=C sort -r | tail -n +3); do
        S "rm $(printf '%q' "$dir/${f:?}")"
        say "older tar $f removed"
    done
    say "/data/funeos tar $p, $(S "wc -c < $p" | tr -d ' ') bytes"
}

map_image() {
    (tree_lock && S "[ ! -x $tree/player/dev/mapkeep.sh ] || $tree/player/dev/mapkeep.sh --promote image $1" | sed 's/^/  /') ||
        say "the map of $1 not kept"
}

usbdebug_pin() {
    local w t0 rc
    say "$x_build is not a test image (marker ${x_testkey:-none}): usbDebug=on pinned before the reboot"
    pinned=1
    rc=0
    job usbdebug pin "$x_build" || rc=$?
    pinrc=$rc
    ((rc != 5)) || stopped_hold "the usbDebug pin"
    if ((rc == 3)); then
        pinned=
        revert "an earlier usbDebug pin is on the unit, not pinned"
    fi
    t0=$SECONDS
    until up; do
        ((SECONDS - t0 < back_s)) || revert "adb not back $back_s s after the usbDebug pin"
        sleep "$poll"
    done
    w=$(D "cat $R/data/funeos/dev/usbdebug.pin 2> /dev/null; rm -f $R/data/funeos/dev/usbdebug.pin; true") || w=
    say "usbDebug pin ${w:-none}"
    [[ $w == on ]] || revert "usbDebug pin ${w:-none}"
    ((rc == 0)) || revert "usbDebug pin on, but the pin step ended rc $rc, see above"
}

pause_player() {
    local v=$1 s=$2 l a w want rc=0 hold=
    ! zeroed || return 0
    l=$(fact launcher)
    if ((!flagged)) && [[ $(fact charge) == none ]]; then
        a=$(D "${HE}sh $H charge on $owner") || a=
        [[ -z $a ]] || sed 's/^/  /' <<< "$a"
        flagged=1
        [[ $a == *"cardfw: charge flag set"* ]] || die "the charge flag not set before the pause, not flashed"
    fi
    want=$(md5sum < "$here/flash-pause.sh" | cut -c1-32)
    rundir || die "the unit's $rd not made fresh"
    put_file "$here/flash-pause.sh" $rd/funeos-flashpause
    a=$(D "chmod 600 $R$rd/funeos-flashpause && md5sum < $R$rd/funeos-flashpause; true" | cut -c1-32)
    [[ $a == "$want" ]] || die "pushed flash-pause.sh md5 ${a:-none}, the tree has $want"
    pf=$R$rd/funeos-flashpause
    job pause "$H" || rc=$?
    if ((rc == 3)) || { ((rc != 0)) && { ! unit || [[ $l == yes && $(fact launcher) == no ]]; }; }; then
        locked=0
        hold=1
    fi
    D "rm -f $pf; true" > /dev/null
    pf=
    if [[ -n $hold ]]; then
        say "funeOS not proven running again after the pause, see above: the device lock stays with $owner" >&2
        exit 1
    fi
    ((rc == 0)) || die "the pause failed, see above, not flashed"
    unit || die "no complete unit read after the pause, not flashed"
    zeroed || die "state.json $(state_line) after the pause, not flashed"
    [[ $s == playing ]] && w="paused, volume and headsetVolume 0" || w="volume and headsetVolume 0"
    say "the player was ${s:-none} at volume ${v:-none}: $w under the claim"
}

flash_start() {
    trap judge_drop EXIT
    trap 'exit 1' HUP INT TERM
    xj=$(S "mktemp $stmp/flashjudge.XXXXXX") && [[ -n $xj ]] || die "no tmp file in $stmp on the build host"
    info "$@"
    pre copy
    stale_flag
    D "${HE}sh $H unmark stale" | sed 's/^/  /'
    unit || die "no complete unit read, not flashed"
    plan_checks || die "plan checks failed, not flashed"
}

card_idle() {
    [[ $(fact marker) == none && $(fact restoring) == none && $(fact cardlock) != [0-9]* ]] ||
        die "a restore marker, a running restore or a card writer on the unit (marker $(fact marker)," \
            "restore $(fact restoring), card lock $(fact cardlock)), $1"
}

flash_ready() {
    local img=$1 desc=$2 utk pv ps
    [[ $(fact card) == rw && $(fact busy) == none ]] || die "card $(fact card), busy $(fact busy), not flashed"
    [[ $(fact devbin) == no ]] || die "a dev binary in /data/funeos/dev, removed under the lock first, not flashed"
    utk=$(fact testkey) pv=$(fact volume) ps=$(fact status)
    [[ -z $hplslot || -f $(dirname "$(board_factspath)")/$board_arch/funeos-plslot ]] ||
        host_md5 funeos-plslot "$hplslot" "$hplslot_md5"
    flag_on
    pause_player "$pv" "$ps"
    judge_sigs "$desc" "$utk"
    judge_drop
    slot_off
    push_twin "$img" "$x_twin" "$x_md5"
}

home_rest() {
    local p
    p=$(D "[ -e $R/tmp/funeos/funeos.home ] && pidof funeos | cut -d ' ' -f 1; true") || p=
    if [[ -z $p ]]; then
        hpid=
        ((SECONDS - first >= late_s))
        return
    fi
    [[ $p == "$hpid" ]] || hpid=$p hat=$SECONDS
    ((SECONDS - hat >= home_s))
}

recovery_boot() {
    local desc=$1 nb=$2 nn=$3 kept=$4 b0 t0 w rb= ok= lr hpid= hat=0 first=
    unit || revert "no complete unit read before the reboot"
    b0=$(fact bootid)
    [[ $x_testkey == 1 ]] || usbdebug_pin
    rmode=1
    boot_mode Recovery ota:kernel2 || revert "mtd5 not set to ota:kernel2"
    helper_drop
    say "sync; reboot"
    A shell 'sync; reboot' > /dev/null 2>&1 || true
    rmode=
    t0=$SECONDS
    while up; do
        ((SECONDS - t0 < gone_s)) || revert "adb did not leave $gone_s s after the reboot"
        sleep "$poll"
    done
    say "adb gone after $((SECONDS - t0)) s"
    t0=$SECONDS
    until up; do
        ((SECONDS - t0 < back_s)) || { say "no adb $back_s s after the reboot: $nb, $nn" >&2; x_left=; exit 1; }
        sleep "$poll"
    done
    say "adb back after $((SECONDS - t0)) s"
    locked=0
    t0=$SECONDS
    while :; do
        w=$(D "cat $R/etc/funeos/board 2> /dev/null || echo none" | head -n 1) || w=
        if [[ -n $w && $w != "$board" ]]; then
            [[ -n $rb ]] || say "adb answers in a boot whose /etc/funeos/board reads $w, the recovery boot: nothing written until funeOS boots"
            rb=1
        elif [[ -n $w ]]; then
            rb=
            [[ -n $first ]] || first=$SECONDS
            if ((!locked)); then
                lr=0
                lock_try || lr=$?
                ((lr != 1)) || { say "$nb: $nn once the lock is free" >&2; x_left=; exit 75; }
                ((lr != 0)) || helper
            fi
            ((locked)) && home_rest && unit && ok=1 && [[ $(fact version) != none ]] && break
        fi
        ((SECONDS - t0 < back_s || (${#first} && SECONDS - first < late_s + 2 * home_s))) || break
        sleep "$poll"
    done
    if [[ -n $rb ]]; then
        say "still in the recovery boot $back_s s after adb came back: nothing written, $kept:" \
            "run flash.sh plan $board once funeOS boots" >&2
        flagged=0 x_left= quiet=1
        exit 1
    fi
    if [[ -z $ok ]]; then
        say "no complete unit read from funeOS $back_s s after adb came back: $nb, $nn" >&2
        x_left=
        exit 1
    fi
    [[ $(fact bootid) != "$b0" && $(fact bootid) != none ]] || revert "boot_id unchanged, no reboot"
    [[ $(fact mtd5) == ota:kernel ]] || revert "mtd5 reads $(fact mtd5) after the boot"
    [[ $(fact bin) == "$x_build" ]] || revert "/usr/bin/funeos $(fact bin) is not $xl's build $x_build"
    [[ $(fact version) == "$desc" ]] || revert "the last funeos start names $(fact version), not $desc"
    [[ $(fact crashnet) == no ]] || revert "$xl reached the crash net after the boot"
    say "booted $desc, mtd5 ota:kernel, /usr/bin/funeos $x_build"
}

pin_drop() {
    local a
    [[ -n $pinned ]] || return 0
    a=$(D "${HE}sh $H usbdebug drop") || a=
    [[ -z $a ]] || sed 's/^/  /' <<< "$a"
    if [[ $a == *"cardfw: end usbdebug rc 0"* ]]; then
        pinned=
    elif [[ -n $a ]]; then
        say "the usbDebug pin backup not dropped, see above: $xl keeps usbDebug=on" >&2
    else
        say "the usbDebug pin backup not dropped, no read: $xl keeps usbDebug=on" >&2
    fi
}

held_drop() {
    if [[ -n $held && $(fact card) != rw ]]; then
        say "card $(fact card) after the flash: $held kept as .bad on the card, funeos-cardfw dropsig gone $board $held removes them" >&2
        held=
    elif [[ -n $held ]] && ! sig_held gone; then
        die "the .sig files held as .bad not all removed after the flash, see above"
    fi
}

cmd_flash() {
    local img=$1 desc=$2
    flash_start "$img" "$desc"
    distance "$(awk '{print $3}' <<< "$k_line")" "$desc"
    promo || true
    [[ $x_build != "$(fact bin)" && $x_build != "$(fact build)" ]] || die "$desc is the running build, nothing to flash"
    [[ $x_twin != "$(awk '{print $3}' <<< "$k_line")" ]] ||
        die "$desc is K: flash.sh reflash-k $board $img $desc flashes it"
    (($(fact cardfree) * 1024 >= 2 * x_size + 67108864)) ||
        die "card free $(fact cardfree) KB, want two images and 64 MB"
    flash_ready "$img" "$desc"
    D "${HE}sh $H mark $board $x_build" | sed 's/^/  /'
    [[ $(D "${HE}sh $H unit" | awk '$1 == "marker" {print $NF}') == "$x_build" ]] || die "restore marker not written"
    say "do not pull the card until this run ends"
    x_left=1
    job place "$board" X "$x_twin" "$x_md5" || revert "place X failed"
    recovery_boot "$desc" "K is not back" "run flash.sh place-k $board" \
        "$board.upt is X and the restore marker stays"
    map_image "$x_build"
    D "${HE}sh $H flashed $x_twin $x_md5 $x_build" | sed 's/^/  /'
    pin_drop
    restore_wait
    x_left=
    after
    held_drop
    tar_pull "$desc"
    say "flashed $desc, K $(awk '{print $3}' <<< "$k_line") on the card"
}

cmd_reflash_k() {
    local img=$1 desc=$2
    xl=K
    flash_start "$img" "$desc" untagged
    promo || true
    [[ $(awk '{print $3, $4, $5}' <<< "$k_line") == "$x_twin $x_md5 $x_build" ]] ||
        die "$img $desc is not K: the record reads ${k_line:-none}, not flashed"
    [[ $x_build != "$(fact bin)" && $x_build != "$(fact build)" ]] ||
        die "K $desc is the running build, nothing to flash"
    card_idle "not flashed"
    (($(fact cardfree) * 1024 >= 67108864)) || die "card free $(fact cardfree) KB, want 64 MB"
    flash_ready "$img" "$desc"
    say "do not pull the card until this run ends"
    job place "$board" K || revert "place K failed"
    recovery_boot "$desc" "K's boot is not checked" "run flash.sh plan $board" \
        "$board.upt is K and no restore marker is set"
    map_image "$x_build"
    D "${HE}sh $H flashed $x_twin $x_md5 $x_build" | sed 's/^/  /'
    pin_drop
    card_wait
    after
    held_drop
    tar_pull "$desc"
    say "flashed K $desc, $x_twin"
}

cmd_promote() {
    local img=$1 desc=$2 rc
    info "$img" "$desc"
    pre
    D "${HE}sh $H unmark stale" | sed 's/^/  /'
    unit
    promo || die "promotion checks failed"
    card_idle "not promoted"
    [[ $(fact flashed_twin) == "$x_twin $x_md5 $x_build" ]] || die "cardfw.flashed names $(fact flashed_twin), not $x_twin"
    if [[ $x_trailer == yes ]]; then
        [[ $(D "[ -f $R$card/$x_twin.sig ] && echo yes; true") == yes ]] ||
            die "$x_twin carries its statement in the file and the card has no $x_twin.sig, not promoted: K keeps S2 beside it"
        rc=$(D "f=$R$card/$x_twin s=$R/usr/bin/funeos-fwsig; \$s --sidecar \$f \$f.sig 0 > /dev/null 2>&1; r=\$?; [ \$r != 64 ] || { \$s \$f \$f.sig 0 > /dev/null 2>&1; r=\$?; }; echo \$r")
        [[ $rc == 0 ]] ||
            die "$x_twin.sig on the card does not verify over $x_twin (funeos-fwsig --sidecar ${rc:-none}), not promoted: K keeps a good S2 beside it"
    fi
    job place "$board" K "$x_twin" "$x_md5" "$x_build" || die "place K of $x_twin failed, see the lines above for where $board.upt and its record stand"
    map_image "$x_build"
    say "K is $x_twin"
}

cmd_place_k() {
    pre
    unit
    if [[ $(fact card) == rw ]]; then
        [[ -n $k_line ]] || die "no K record for $board"
        [[ $(fact restoring) == none ]] || die "a launcher restore is running"
        [[ $(fact busy) != *lun* && $(fact usb) != *storage* && $(fact usb) != *umtprd* ]] ||
            blocked "usb $(fact usb), busy $(fact busy)"
        job place "$board" K || die "place K failed"
        D "${HE}sh $H unmark" > /dev/null
    elif [[ $(fact launcher) == no && $(fact player) == none ]]; then
        stopped_place
    else
        blocked "card $(fact card) with funeOS running"
    fi
    say "$board.upt is K"
    pin_left
}

cmd_first() {
    local twin=$1 img=$2 desc=$3 tk=
    info "$img" "$desc" untagged
    [[ $twin =~ ^$board\.upt\.[A-Za-z0-9._+-]+-${x_md5:0:8}\.bak$ ]] || die "$twin does not end in $img's md5 ${x_md5:0:8}"
    pre copy
    [[ -z $k_line ]] || die "the card has a $board record: $k_line"
    [[ $(fact card) == rw ]] || die "card $(fact card), want rw"
    [[ $x_testkey == 1 ]] && tk=1
    if [[ $x_trailer == yes ]]; then
        S "test -f $(printf '%q' "$img.sig")" || die "$img carries its statement in the file and has no $img.sig: K keeps S2 beside it"
        tree_lock
        S "cd $tree && python3 build/sign/fwstate.py check --image $(printf '%q' "$img") --statement $(printf '%q' "$img.sig") --board $board${tk:+ --testkey}" ||
            die "$img.sig does not verify over $img as a whole file statement: K keeps a good S2 beside it"
        tree_free
    fi
    push_twin "$img" "$twin" "$x_md5"
    job place "$board" K --first "$twin" "$x_md5" "$x_build" || die "first record not written"
    say "first record $(D "cat $R$card/$board.upt.k")"
}

cmd_pindrop() {
    local a
    pre
    a=$(D "${HE}sh $H usbdebug drop") || a=
    [[ -z $a ]] || sed 's/^/  /' <<< "$a"
    [[ $a == *"cardfw: end usbdebug rc 0"* ]] || die "the usbDebug pin backup not dropped${a:+, see above}"
    say "settings.ini kept as it is, its usbDebug pin backup and record removed"
}

cmd_tar() {
    need tmp
    pre copy
    tar_pull "$1"
}

v=${1:-}
board=${2:-}
what="flash.sh $v"
[[ -n $board ]] && board_facts "$board" 2> /dev/null && [[ $board_flash_rest != - ]] || usage
[[ $owner =~ ^[A-Za-z0-9._-]+$ ]] || { echo "flash.sh: bad FUNEOS_DEVLOCK_OWNER '$owner'" >&2; exit 2; }
pair_check flock "$hflock" "$hflock_md5"
pair_check plslot "$hplslot" "$hplslot_md5"
pair_check fatck "$hfatck" "$hfatck_md5"
case $v in
    plan) (($# == 2)) || usage; cmd_plan ;;
    flash)
        (($# == 4)) || usage
        need host tmp data tree
        cmd_flash "$3" "$4"
        ;;
    promote) (($# == 4)) || usage; need host tmp tree; cmd_promote "$3" "$4" ;;
    place-k) (($# == 2)) || usage; cmd_place_k ;;
    first) (($# == 5)) || usage; need host tmp tree; cmd_first "$3" "$4" "$5" ;;
    reflash-k) (($# == 4)) || usage; need host tmp data tree; cmd_reflash_k "$3" "$4" ;;
    tar) (($# == 3)) || usage; need host data; cmd_tar "$3" ;;
    pindrop) (($# == 2)) || usage; cmd_pindrop ;;
    *) usage ;;
esac
