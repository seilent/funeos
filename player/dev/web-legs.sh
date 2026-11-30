#!/usr/bin/env bash
set -euo pipefail
umask 077

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
boot=0 check=0 cards= args=()
while (($#)); do
    case $1 in
        --boot) boot=1; shift ;;
        --check) check=1; shift ;;
        --card) (($# > 1)) || { echo "web-legs.sh: --card needs a list" >&2; exit 2; }; cards=$2; shift 2 ;;
        *) args+=("$1"); shift ;;
    esac
done
set -- "${args[@]}"
board=${1:-}
owner=${FUNEOS_DEVLOCK_OWNER:-web-legs}
nobt=${WEB_LEGS_NOBT:-}
lockcheck=${WEB_LEGS_LOCKCHECK:-}
sid=${WEB_LEGS_SESSION_ID:-}
lock=/tmp/funeos-devlock
user=webleg
usage="usage: WEB_LEGS_SESSION_ID=ID WEB_LEGS_NOBT='ADDR ..' WEB_LEGS_LOCKCHECK=CMD|none [FUNEOS_GIT_DIR=DIR] [WEB_LEGS_HEADS=FILE] [WEB_LEGS_FIXTURES=DIR] web-legs.sh BOARD [SERIAL] [--boot] [--check] [--card 3a,3b,3c,cap], BOARD a row of player/board/boards.txt with web peers (v1, r1, a105), CMD one executable run as CMD BOARD, no arguments of its own"
. "$here/boards.sh"

[[ -n $board ]] && board_facts "$board" || { echo "$usage" >&2; exit 2; }
board_facts "$board" "$(board_factspath)" || exit 1
[[ $owner =~ ^[A-Za-z0-9._-]+$ ]] || { echo "web-legs.sh: bad FUNEOS_DEVLOCK_OWNER '$owner'" >&2; exit 2; }
[[ $nobt =~ ^[0-9A-Fa-f:]+( [0-9A-Fa-f:]+)*$ ]] ||
    { echo "web-legs.sh: WEB_LEGS_NOBT names no phone address to keep out of companionPhone and btLastPhone" >&2; exit 2; }
[[ -n $lockcheck ]] ||
    { echo "web-legs.sh: WEB_LEGS_LOCKCHECK is not set: name the host lock check, one executable run as CMD BOARD, or none for the unit lock alone" >&2; exit 2; }
[[ $sid =~ ^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$ ]] ||
    { echo "web-legs.sh: WEB_LEGS_SESSION_ID is not set to the run owner's live session id, which a hold reports blocked with" >&2; exit 2; }
[[ $board_pick != - && $board_data != - ]] || { echo "web-legs.sh: the $board has no device pick" >&2; exit 2; }
peers=$("$repo/build/lib/trait.sh" "$board" kWebPeers) || exit 1
((peers > 0)) || { echo "web-legs.sh: the $board has no web peers (kWebPeers $peers)" >&2; exit 2; }
webid=$("$repo/build/lib/trait.sh" "$board" kWebId) || exit 1
[[ $webid =~ ^[1-9][0-9]*$ ]] || { echo "web-legs.sh: the $board has no web id (kWebId $webid)" >&2; exit 2; }
pcmjack=$("$repo/build/lib/trait.sh" "$board" kPcmNeedsJack) || exit 1
[[ $pcmjack == [01] ]] || { echo "web-legs.sh: the $board kPcmNeedsJack reads '$pcmjack', want 0 or 1" >&2; exit 2; }
((boot == 0)) || [[ $board == v1 || $board == r1 ]] ||
    { echo "web-legs.sh: --boot reboots the v1 and r1 only (sync; reboot)" >&2; exit 2; }
[[ -z $cards || $cards =~ ^(3a|3b|3c|cap)(,(3a|3b|3c|cap))*$ ]] ||
    { echo "web-legs.sh: --card takes 3a, 3b, 3c and cap, comma separated" >&2; exit 2; }
[[ -z $cards || $board == v1 || $board == r1 || $board == a105 ]] || { echo "web-legs.sh: --card runs on the v1, r1 and a105 only" >&2; exit 2; }
[[ -z $cards || (-d /srv/build/tmp && -w /srv/build/tmp) ]] ||
    { echo "web-legs.sh: --card runs on the build host only: its fixtures, pushes and uploads stay off the laptop" >&2; exit 2; }
fxsrc=${WEB_LEGS_FIXTURES:-$repo/player/audio/out/fixtures}/f96long.flac
if [[ -n $cards ]]; then
    [[ -f $fxsrc ]] || { echo "web-legs.sh: no $fxsrc: bash player/audio/tests/fixtures.sh \$PWD/player/audio/out/fixtures" >&2; exit 2; }
    command -v ffmpeg > /dev/null || { echo "web-legs.sh: the card legs make their tracks with ffmpeg" >&2; exit 2; }
fi
heads=${WEB_LEGS_HEADS:-}
[[ -z $heads || -r $heads ]] || { echo "web-legs.sh: WEB_LEGS_HEADS $heads is not a readable file" >&2; exit 2; }
gitdir=${FUNEOS_GIT_DIR:-$repo}
prune_commit=ce230f1067
git -C "$gitdir" rev-parse --git-dir > /dev/null 2>&1 ||
    { echo "web-legs.sh: $gitdir is no git tree: set FUNEOS_GIT_DIR to a funeOS clone" >&2; exit 2; }
claim="WEB_LEGS_LOCKCHECK=none, the unit lock alone"
if [[ $lockcheck != none ]]; then
    claim=$("$lockcheck" "$board" 2>&1) || { echo "web-legs.sh: $lockcheck $board refused the run: $claim" >&2; exit 75; }
fi
((check == 0)) || { echo "web-legs.sh: check $board: lock check $lockcheck: $claim"; exit 0; }
out=${FUNEOS_PLAYER_OUT:-$repo/$board_outdir}
bin=$out/$board_arch/funeos
helper=$out/$board_arch/funeos-web
[[ -f $bin ]] || { echo "web-legs.sh: no $bin: FUNEOS_WEB_HOOKS=1 BOARD=$board player/build.sh dev" >&2; exit 1; }
[[ -f $helper ]] || { echo "web-legs.sh: no $helper beside the dev build" >&2; exit 1; }
rc=0
grep -qaF 'FUNEOS_WEB_HOOKS 1' "$bin" || rc=$?
((rc != 1)) || { echo "web-legs.sh: $bin has no FUNEOS_WEB_HOOKS 1 marker: build it with FUNEOS_WEB_HOOKS=1" >&2; exit 1; }
((rc == 0)) || { echo "web-legs.sh: $bin not read, grep rc $rc" >&2; exit 1; }
tags=$(grep -aoE 'FUNEOS_VERSION [A-Za-z0-9._+-]+' "$bin" | sort -u) || true
[[ -n $tags && $tags != *$'\n'* ]] || { echo "web-legs.sh: $bin holds no single version tag: '${tags//$'\n'/, }'" >&2; exit 1; }
version=${tags#FUNEOS_VERSION }
[[ ! $version =~ ^v[0-9]+\.[0-9]+\.[0-9]+(\.[0-9]+)?$ ]] ||
    { echo "web-legs.sh: $bin is the release version $version" >&2; exit 1; }
want=$(md5sum < "$bin" | cut -c1-32)
hwant=$(md5sum < "$helper" | cut -c1-32)
bin_kib=$((($(wc -c < "$bin") + 1023) / 1024))
helper_kib=$((($(wc -c < "$helper") + 1023) / 1024))
gl= glwant=
if [[ $board == a105 ]]; then
    gl=$out/$board_arch/funeos-gl
    [[ -f $gl ]] || { echo "web-legs.sh: no $gl beside the dev build" >&2; exit 1; }
    glwant=$(md5sum < "$gl" | cut -c1-32)
    helper_kib=$((helper_kib + ($(wc -c < "$gl") + 1023) / 1024))
fi
wifidebug=${WEB_LEGS_WIFIDEBUG:-0}
[[ $wifidebug == 0 || $wifidebug == 1 ]] || { echo "web-legs.sh: WEB_LEGS_WIFIDEBUG $wifidebug, want 0 or 1" >&2; exit 2; }
rec=${FUNEOS_WEB_LEGS_OUT:-$repo/bench/out/weblegs/$board-$(date +%Y%m%d-%H%M%S)}
mkdir -p "$rec"
log=$rec/legs.txt
opens=$rec/opens.txt
refuse_n=$(awk '$1 == "const" && $2 == "refuseCount" { print $3 }' "$repo/player/link/proto.txt")
refuse_ms=$(awk '$1 == "const" && $2 == "refuseWindowMs" { print $3 }' "$repo/player/link/proto.txt")
[[ $refuse_n =~ ^[0-9]+$ && $refuse_ms =~ ^[0-9]+$ ]] && ((refuse_n >= 2)) ||
    { echo "web-legs.sh: no refuseCount of 2 or more and refuseWindowMs in $repo/player/link/proto.txt" >&2; exit 2; }
: > "$opens"
fb2png=${FUNEOS_FB2PNG:-$out/host/funeos-fb2png}

board_find "$board" "${2:-}" || exit 1
S=$board_unit
D=$board_data/funeos
V=$D/dev
W=$board_data/funeos-weblegs
beatw="read -r bu bx < /proc/uptime && echo \${bu%%.*} > $W/beat.\$\$ && mv $W/beat.\$\$ $W/beat"
T=/tmp/funeos
jr=funeos/devtest/webui
J=$board_mount/$jr
pw=$(python3 -c 'import secrets; print(secrets.token_urlsafe(18))')

say() {
    printf '%s %s\n' "$(date +%H:%M:%S)" "$*" | tee -a "$log"
}

a() {
    timeout 60 adb -s "$S" "$@" < /dev/null
}

sh1() {
    local b=
    ((!beat_on)) || b="[ ! -d $W ] || { $beatw; } 2> /dev/null; "
    a shell "umask 077; $b$1" | tr -d '\r'
}

now_ms() {
    date +%s%3N
}

opens_of() {
    case $1 in
        get) echo 0 ;;
        pair | account) echo 1 ;;
        *) echo 2 ;;
    esac
}

opens_in() {
    awk -v t="$1" -v w=$((refuse_ms + 1000)) '$1 == "P" { k[$2] = $3; p[$2] = 1 } $1 == "D" { d[$2] = $3; delete p[$2] }
        END { for (i in k) if (i in p || t - d[i] < w) n += k[i]; print n + 0 }' "$opens"
}

pace() {
    local t
    open_id=
    (($1)) || return 0
    while t=$(now_ms); (($(opens_in "$t") + $1 > refuse_n)); do
        sleep 1
    done
    open_id=$BASHPID.$((++open_seq))
    echo "P $open_id $1 $t" >> "$opens"
}

client_paced() {
    local id=$open_id rc=0
    FUNEOS_WEB_PASSWORD=$pw python3 "$here/webclient.py" "$@" || rc=$?
    [[ -z $id ]] || echo "D $id $(now_ms)" >> "$opens"
    return $rc
}

pwlogin() {
    local n
    n=$(grep -c . "$tok/pw" 2> /dev/null || true)
    if ((n >= 10)); then
        say "WEBLEG_STOP an 11th password login since the player start would meet the device cap of 10 guesses (webauth.h kWebCapGuesses, one back per 15 min), so it is not made" >&2
        [[ $BASHPID == "$$" ]] || kill -TERM $$
        exit 1
    fi
    date +%s >> "$tok/pw"
}
pwreset() {
    : > "$tok/pw"
}
tokargs() {
    targs=()
    case $1 in login | state | run) ;; *) return 0 ;; esac
    targs=(--token-file "$tok/token${2:+-$2}")
    [[ ! -e $tok/token${2:+-$2} ]] || return 0
    pwlogin
    targs+=(--remember)
}
client() {
    local v=$1
    shift
    tokargs "$v"
    pace "$(opens_of "$v")"
    client_paced "$v" "${targs[@]}" "$@"
}

back() {
    local i
    for ((i = 0; i < ${1:-90}; i++)); do
        [[ $(adb -s "$S" get-state < /dev/null 2> /dev/null) == device ]] && return 0
        sleep 1
    done
    return 1
}

bootid() {
    sh1 "cat /proc/sys/kernel/random/boot_id"
}

guard() {
    local b= o i
    for ((i = 0; i < 3; i++)); do
        b=$(bootid) || b=
        [[ -n $b ]] && break
        sleep 2
        back 30 || true
    done
    [[ -n $b ]] || { say "WEBLEG_STOP no boot_id read in 3 tries"; exit 1; }
    o=$(sh1 "cat $lock/owner 2> /dev/null; true") || o=
    [[ $b == "$b0" ]] || { rebooted; say "WEBLEG_STOP the unit rebooted (boot_id $b0 to ${b:-none})"; exit 1; }
    ! dm_fired || { dm_judge; exit 1; }
    [[ $o == "$owner" ]] || { say "WEBLEG_STOP the device lock reads '$o', not $owner"; hold=1; exit 1; }
}

mkenv() {
    env="WEBLEG_DATA=$board_data WEBLEG_MOUNT=$board_mount WEBLEG_BOARD=$board WEBLEG_NOBT='$nobt' WEBLEG_OWNER=$owner WEBLEG_MADE=$made WEBLEG_WEBID=$webid WEBLEG_PCMJACK=$pcmjack WEBLEG_PROOF=$proofid"
}

rebooted() {
    b0=$(bootid) || b0=
    locked=0 made=0 shared=0
    take_quiet || { hold=1; say "WEBLEG_STOP the lock after the reboot is held by '$lo'"; exit 1; }
    locked=1
    mkenv
    arm
    ln_start=$(sh1 "if [ -f $W/follow.log ]; then wc -l < $W/follow.log; else echo 0; fi") || ln_start=0
    [[ $ln_start =~ ^[0-9]+$ ]] || ln_start=0
    follow_up all || { say "WEBLEG_STOP the log follower did not start after the reboot"; exit 1; }
    pwreset
}

unit() {
    local v=$1 secs=$2 i last=
    shift 2
    inflight=$v
    inflight_s=$secs
    sh1 "cd $W && { [ ! -e $v.log ] || cat $v.log >> $v.log.old; } && $env sh -c 'nohup setsid sh web-legs-unit.sh $v $* > $v.log 2>&1 < /dev/null &'; sleep 1" > /dev/null || true
    last=$(wait_end "$v" "$secs") || last=
    inflight=
    { sh1 "cat $W/$v.log 2> /dev/null; true" || true; } | sed "s/^/  $v: /" | tee -a "$log"
    urc=${last#WEBLEG_END $v rc }
    [[ $last == "WEBLEG_END $v rc 0" ]]
}

head_of() {
    local v=${1%-dirty} h
    [[ -n $v && $v != dev ]] || return 1
    git -C "$gitdir" rev-parse --verify -q "refs/tags/$v^{commit}" 2> /dev/null && return 0
    [[ $v =~ -g([0-9a-f]{7,40})$ || $v =~ \.([0-9a-f]{7,40})$ || $v =~ -([0-9a-f]{7,40})$ ]] || return 1
    h=${BASH_REMATCH[1]}
    git -C "$gitdir" rev-parse --verify -q "$h^{commit}" 2> /dev/null || echo "$h"
}

has_prune() {
    local v=$1 h=$2 l y c
    if [[ -n $heads ]]; then
        while read -r l y; do
            [[ -n $v && $l == "$v" ]] || [[ $h =~ ^[0-9a-f]{7,40}$ && $l =~ ^[0-9a-f]{7,40}$ && ($l == "$h"* || $h == "$l"*) ]] ||
                continue
            [[ $y == yes ]] && return 0
            return 1
        done < "$heads"
        return 1
    fi
    [[ $h =~ ^[0-9a-f]{7,40}$ ]] || return 1
    c=$(git -C "$gitdir" cherry "$h" "$prune_commit" "$prune_commit^" 2> /dev/null) || return 1
    [[ -z $c || $c == -* ]]
}

restore_done() {
    [[ $urc == 0 && $(sh1 "[ -e $W/save ] && echo held || echo gone") == gone &&
        $(sh1 "p=$W/proven; { [ \"\$(grep -c '' \$p)\" = 1 ] && grep -qx 'WEBLEG_MARKS .*, proof $proofid' \$p && { grep -qxF -f \$p $W/restore.log || { grep -q '^WEBLEG_RESTORE nothing saved in ' $W/restore.log && { grep -qxF -f \$p $W/restore.log.old || grep -qxF -f \$p $W/save.log; }; }; }; } 2> /dev/null && echo mine; true") == mine ]]
}

held() {
    local why="$board restore not proven, held: claim and devlock kept by $owner"
    if command -v devlock > /dev/null && devlock report --session "$sid" blocked weblegs "$why" > /dev/null 2>&1; then
        say "WEBLEG_HOLD devlock report blocked weblegs: $why"
    else
        say "WEBLEG_HOLD devlock report blocked weblegs did not go: report it by hand ($why)"
    fi
    say "WEBLEG_HOLD for the run's owner: the $board keeps its claim and device lock and funeOS as the restore left it; check the unit and $log, then release both"
}

wait_end() {
    local v=$1 secs=$2 i last=
    for ((i = 0; i < secs; i++)); do
        sleep 1
        back 30 || continue
        last=$(sh1 "tail -n 1 $W/$v.log 2> /dev/null; true") || last=
        [[ $last == "WEBLEG_END $v rc "* ]] && { echo "$last"; return 0; }
    done
    echo "$last"
    return 1
}

arm() {
    sh1 "cd $W && $env sh web-legs-unit.sh arm" > /dev/null
    say "dead man armed: restore on the unit after 300 s with no beat from this host"
}

deadman_off() {
    local i p
    [[ $(sh1 "[ -e $W/deadman.pid ] && echo yes || echo no") == no ]] && return 0
    p=$(sh1 "cat $W/deadman.pid") || return 1
    [[ $p =~ ^[0-9]+$ ]] || return 1
    sh1 "touch $W/deadman.stop" > /dev/null || return 1
    for ((i = 0; i < 15; i++)); do
        [[ $(sh1 "kill -0 $p 2> /dev/null && echo alive; true") != alive ]] && return 0
        sleep 1
    done
    return 1
}

dm_fired() {
    local o i
    for ((i = 0; i < 3; i++)); do
        o=$(sh1 "if [ -e $W/deadman.fired ]; then echo fired; cat $W/deadman.fired; else echo none; fi") || o=
        [[ $o != none ]] || return 1
        [[ $o != fired* ]] || { dm_mark=${o#fired}; dm_mark=${dm_mark#$'\n'}; dm_mark=${dm_mark//$'\n'/; }; return 0; }
        sleep 2
    done
    return 2
}

dm_pull() {
    local f o r=0 c=()
    for f in deadman.log proven; do
        o=$(sh1 "if [ -f $W/$f ]; then cat $W/$f && echo webleg read; else echo webleg absent; fi") || o=
        case $o in
            *'webleg read') printf '%s' "${o%webleg read}" | grep -v -i -E "$logdrop" > "$rec/$f" || true ;;
            'webleg absent') ;;
            *) r=1 ;;
        esac
    done
    for f in deadman.log proven; do
        o=no
        [[ ! -f $rec/$f ]] || o=$(grep -c . "$rec/$f" || true)
        c+=("$o")
    done
    say "dead man record: ${c[0]} lines in $rec/deadman.log, ${c[1]} in $rec/proven$( ((r == 0)) || echo "; $W/deadman.log or $W/proven not read, the record keeps its last copy")"
    return $r
}

dm_judge() {
    local i p
    say "WEBLEG_STOP the unit's dead man fired ($dm_mark): it restores the unit itself, so the run stops here"
    p=$(sh1 "cat $W/deadman.pid 2> /dev/null; true") || p=
    for ((i = 0; i < rtime; i += 5)); do
        [[ $p =~ ^[0-9]+$ && $(sh1 "kill -0 $p 2> /dev/null && echo alive; true") == alive ]] || break
        sleep 5
    done
    ((i < rtime)) || { hold=1; say "WEBLEG_HOLD the dead man $p still runs $rtime s after its mark: its restore is not judged"; return 0; }
    dm_pull || { hold=1; say "WEBLEG_HOLD the dead man's log and proof were not read: its restore is not judged"; return 0; }
    { grep '^WEBLEG_' "$rec/deadman.log" 2> /dev/null || true; } | sed 's/^/  deadman: /' | tee -a "$log"
    { grep '^WEBLEG_' "$rec/proven" 2> /dev/null || true; } | sed 's/^/  proven: /' | tee -a "$log"
    if grep -q '^WEBLEG_DEADMAN restore proven' "$rec/deadman.log" 2> /dev/null && [[ $(grep -c '' "$rec/proven" 2> /dev/null) == 1 ]] &&
        grep -q '^WEBLEG_MARKS ' "$rec/proven" && grep -qxF -f "$rec/proven" "$rec/deadman.log"; then
        restored=1
        ! grep -q '^WEBLEG_DEADMAN restore proven, the \(device lock\|busy mark\) freed$' "$rec/deadman.log" || locked=0
        say "WEBLEG_NOTE the dead man's restore is proven by its own marks line, so the unit is back as found and the claim is released$( ((locked)) || echo ", the dead man freed the device lock")"
    else
        hold=1
        say "WEBLEG_HOLD the dead man's restore is not proven (no restore proven line with its own marks line in $rec/proven): the unit holds"
    fi
}

dm_unfired() {
    local f=0
    [[ -z $inflight ]] || wait_end "$inflight" "$inflight_s" > /dev/null || say "the unit's $inflight did not end"
    deadman_off || say "dead man not confirmed stopped"
    dm_fired || f=$?
    ((f != 0)) || dm_judge
    ((f != 2)) || say "the dead man's mark not read: no restore from the host"
    ((f == 1))
}

beat_loop() {
    local t0 ms o rc fails=0 good=none at
    beat_on=0
    while kill -0 $$ 2> /dev/null; do
        t0=$(now_ms) rc=0
        o=$(sh1 "$beatw && echo beat ok" 2>&1) || rc=$?
        ms=$(($(now_ms) - t0)) at=$(date +%H:%M:%S)
        if [[ $o == "beat ok" ]]; then
            ((fails == 0)) || echo "$at beat back after $fails failed, rc $rc in $ms ms" >> "$rec/beat.txt"
            ((ms <= 5000)) || echo "$at beat slow, rc $rc in $ms ms" >> "$rec/beat.txt"
            fails=0 good=$at
        else
            o=${o//$'\n'/; }
            echo "$at beat failed, rc $rc in $ms ms: ${o:0:200}" >> "$rec/beat.txt"
            ((fails++)) ||
                say "WEBLEG_NOTE the host beat failed at $at, rc $rc in $ms ms, the last good one at $good (the unit's dead man restores 300 s after it); every failed or slow beat in $rec/beat.txt"
        fi
        sleep 20
    done
}

take_quiet() {
    lo=$(sh1 "mkdir $lock 2> /dev/null && echo $owner > $lock/owner && echo ok || cat $lock/owner 2> /dev/null; true")
    [[ $lo == ok ]] && { locked=1 made=1; return 0; }
    [[ -n ${FUNEOS_DEVLOCK_OWNER:-} && $lo == "$FUNEOS_DEVLOCK_OWNER" ]] || return 1
    [[ $(sh1 "[ -e $lock/busy ] && cat $lock/busy; true") == "" ]] || { lo="$lo with a busy mark"; return 1; }
    sh1 "echo $owner > $lock/busy" > /dev/null && shared=1
}

take() {
    take_quiet && return 0
    echo "web-legs.sh: device lock held by '$lo'" >&2
    exit 75
}

hook() {
    sh1 "cat /proc/uptime; printf '%s\n' '$1' > $V/web && kill -HUP \$(pidof funeos) && echo hooked"
}

followed() {
    local o
    o=$(sh1 "cd $W && $env sh web-legs-unit.sh followed $1; echo \"followed rc \$?\"") || o=
    if [[ $o != "followed rc 0" && $o != *$'\n'"followed rc 0" ]]; then
        say "WEBLEG_STOP the log follower: $(grep -m 1 '^WEBLEG_FOLLOW ' <<< "$o" || echo "no answer to followed $1"), so the log window is not read" >&2
        [[ $BASHPID == "$$" ]] || kill -TERM $$
        exit 1
    fi
    [[ $o == "followed rc 0" ]] || printf '%s\n' "${o%$'\n'followed rc 0}"
}

follow_up() {
    local l
    l=$(sh1 "cd $W && $env sh web-legs-unit.sh follow $1; echo \"follow rc \$?\"") || l=
    say "${l//$'\n'/; }"
    [[ $l == *"follow rc 0" ]]
}

loglines() {
    followed count
}

loginode() {
    sh1 "ls -i $T/funeos.log 2> /dev/null | awk '{print \$1}'; true"
}

keep_wifi() {
    local ctrl v drop=$logdrop
    local mac='MACEVENT|connect failed event|during connecting|Connecting with|connect result|wlan|dhd|cfg80211|wl_'
    ctrl=$(sh1 "sed -n 's/^ctrl_interface=//p' $D/wifi/wpa_supplicant.conf 2> /dev/null | tail -n 1; true") || ctrl=
    ctrl=${ctrl#DIR=}
    ctrl=${ctrl%% *}
    {
        echo "== every block below through grep -v -i -E '$drop'"
        echo "== $T/funeos.log since the dev start | grep -E 'funeos: (wifi|web)'"
        since "$ln_start" | grep -E 'funeos: (wifi|web)'
        for v in status list_networks scan_results; do
            echo "== wpa_cli -p ${ctrl:-?} -i wlan0 $v"
            if [[ -z $ctrl ]]; then
                echo "no ctrl_interface line in $D/wifi/wpa_supplicant.conf"
            else
                sh1 "w=\$(command -v wpa_cli || echo /usr/sbin/wpa_cli); if [ ! -x \"\$w\" ]; then echo 'no wpa_cli'; elif [ ! -S $ctrl/wlan0 ]; then echo 'no socket $ctrl/wlan0'; else \"\$w\" -p $ctrl -i wlan0 $v 2>&1; fi; true"
            fi
        done
        if [[ -z $ctrl ]]; then
            echo "== wpa_supplicant.log"
            echo "no ctrl_interface line, no run dir"
        else
            echo "== tail -n 200 ${ctrl%/*}/wpa_supplicant.log$( ((wifidebug)) && echo ", log_level DEBUG from the page open")"
            sh1 "if [ -f ${ctrl%/*}/wpa_supplicant.log ]; then tail -n 200 ${ctrl%/*}/wpa_supplicant.log; else echo 'no ${ctrl%/*}/wpa_supplicant.log'; fi; true"
        fi
        echo "== dmesg | grep -E '$mac' | tail -n 120"
        sh1 "dmesg | grep -E '$mac' | tail -n 120; true"
    } | grep -v -i -E "$drop" > "$rec/wifi.log" || true
    ((wifidebug == 0)) || sh1 "cd $W && $env sh web-legs-unit.sh loglevel INFO 0" | tee -a "$log"
    say "wifi.log: $(grep -c 'funeos: ' "$rec/wifi.log") funeos: wifi and funeos: web lines since the dev start, wpa_cli status, list_networks and scan_results on ${ctrl:-no ctrl path}, the helper's wpa_supplicant.log tail and the join lines of dmesg in $rec/wifi.log, no line naming a psk, a passphrase, the conf or a key"
}

since() {
    followed "$1"
}

helper_up() {
    local n=$1 i l
    for ((i = 0; i < 90; i++)); do
        l=$(since "$n" | grep -oE 'funeos: web helper [0-9]+ on [0-9.]+:80' | tail -n 1) || true
        [[ -n $l ]] && { hpid=${l#funeos: web helper }; hpid=${hpid%% *}; ip=${l##* on }; ip=${ip%:80}; return 0; }
        ((i != 15)) || { guard; say "no helper 15 s after open, hook open again: $(hook open | tr '\n' ' ')"; }
        sleep 1
    done
    return 1
}

open_page() {
    sleep 2
    dump "$1"
    [[ " $dstate " == *" overlay none "* && " $dstate " == *" screen on "* ]] ||
        { say "WEBLEG_STOP the open hook needs a page with no overlay and the screen on, the unit shows: $dstate"; exit 1; }
    ln0=$(loglines)
    guard
    say "hook open: $(hook open | tr '\n' ' ')"
    ((wifidebug == 0)) || sh1 "cd $W && $env sh web-legs-unit.sh loglevel DEBUG 15" | tee -a "$log"
    helper_up "$ln0" || return 1
    gl_check "$1"
}

gl_check() {
    local l
    [[ -n $gl ]] || return 0
    l=$(since "$ln_start" | grep 'funeos: gl off' | tail -n 3) || l=
    [[ -z $l ]] || { say "WEBLEG_STOP $1: funeos: gl off since the dev start: ${l//$'\n'/;}"; exit 1; }
}

snap() {
    dstate=$(sh1 "rm -f $T/funeos.state; kill -USR1 \$(pidof funeos); i=0; while [ ! -s $T/funeos.state ] && [ \$i -lt 10 ]; do sleep 1; i=\$((i + 1)); done; cat $T/funeos.state") || dstate=
}

dump() {
    snap
    say "state $1: $dstate"
    a pull "$T/funeos.fb" "$rec/$1.fb" > /dev/null || { say "frame $1 not pulled"; return 0; }
    if [[ -x $fb2png ]]; then
        "$fb2png" "$board" "$rec/$1.fb" "$rec/$1.png" && rm -f "${rec:?}/$1.fb" && say "frame $1: $rec/$1.png"
    else
        say "frame $1: $rec/$1.fb (no $fb2png for a png)"
    fi
}

pairing() {
    local v=$1 ans=$2 o=$3 i j code title="set up login"
    shift 3
    guard
    say "hook press pair: $(hook 'press pair' | tr '\n' ' ')"
    pace "$(opens_of "$v")"
    client_paced "$v" "$ip" "$@" > "$o" 2>&1 &
    client_pid=$!
    for ((i = 0; i < 30; i++)); do
        grep -q '^sas ' "$o" && break
        kill -0 "$client_pid" 2> /dev/null || break
        sleep 1
    done
    grep -q '^hello .* web account yes$' "$o" && title="reset login"
    code=$(sed -n 's/^sas //p' "$o")
    if [[ -n $code ]]; then
        for ((i = 0; i < 20; i++)); do
            snap
            [[ " $dstate " == *" overlay dialog "* ]] && break
            sleep 1
        done
        sleep 2
        dump "webpair-$ans"
        for ((i = 0; i < 2; i++)); do
            guard
            say "hook press $ans on '$title $code': $(hook "press $ans" | tr '\n' ' ')"
            for ((j = 0; j < 10; j++)); do
                kill -0 "$client_pid" 2> /dev/null || break 2
                grep -q '^paired ' "$o" && break 2
                sleep 1
            done
        done
    fi
    rc=0
    wait "$client_pid" || rc=$?
    client_pid=
    pout=$(cat "$o")
    sed "s/^/  $v: /" <<< "$pout" | tee -a "$log"
    rm -f "${o:?}"
    sh1 "rm -f $V/web" > /dev/null
}

uids() {
    sh1 "cd $W && $env sh web-legs-unit.sh uids"
}

reap() {
    sh1 "cd $W && $env sh web-legs-unit.sh reap; echo rc \$?" | sed 's/^/  reap: /' | tee -a "$log"
}

port80() {
    local t0 s e l lo= hi=
    t0=$(now_ms)
    while (($(now_ms) - t0 < 5000)); do
        s=$(now_ms)
        l=$(sh1 "grep -c ':0050 00000000:0000 0A' /proc/net/tcp; true") || l=
        e=$(now_ms)
        [[ $l != 0 ]] || { hi=$((e - t0)); break; }
        [[ ! $l =~ ^[1-9][0-9]*$ ]] || lo=$((s - t0))
        sleep 0.25
    done
    case $(bracket "${lo:--1}" "${hi:-1000000000}" 3000) in
        ok) say "WEBLEG_OK no port 80 listener in /proc/net/tcp $hi ms after the close hook (bound 3000), the last read with one $([[ -n $lo ]] && echo "at $lo ms" || echo none)" ;;
        bad) say "WEBLEG_BAD port 80 listener in /proc/net/tcp at $lo ms after the close hook (bound 3000), $([[ -n $hi ]] && echo "gone by $hi ms" || echo "still there 5 s after it"): $(sh1 "grep ':0050 ' /proc/net/tcp | tr '\n' ';'; true")" ;;
        *) say "WEBLEG_STOP the port 80 listener's close after the close hook lies in (${lo:-before the first read}, ${hi:-past 5000}] ms: the reads, 250 ms apart and each an adb round trip, leave the 3000 ms bound undecided" ;;
    esac
}

ff() {
    ffmpeg -nostdin -hide_banner -loglevel error -y "$@"
}

res() {
    if (($1 == 0)); then say "WEBLEG_OK $2"; else say "WEBLEG_BAD $2"; fi
}

keep_log() {
    local f o r=0 c=()
    for f in log rot gap; do
        o=$(sh1 "if [ -f $W/follow.$f ]; then cat $W/follow.$f && echo webleg read; else echo webleg absent; fi") || o=
        case $o in
            *'webleg read')
                if [[ $f == log ]]; then
                    printf '%s' "${o%webleg read}" | grep -v -i -E "$logdrop" > "$rec/unit-log.txt" || true
                else
                    printf '%s' "${o%webleg read}" > "$rec/unit-log-$f.txt"
                fi
                ;;
            'webleg absent') ;;
            *) r=1 ;;
        esac
    done
    for f in unit-log.txt unit-log-rot.txt unit-log-gap.txt; do
        o=0
        [[ ! -f $rec/$f ]] || o=$(grep -c . "$rec/$f" || true)
        c+=("$o")
    done
    say "unit log: ${c[0]} lines of the follower's window since the run start in $rec/unit-log.txt, no line naming a psk, a passphrase, a password or a key; ${c[1]} rotations in unit-log-rot.txt, ${c[2]} gap lines in unit-log-gap.txt$( ((r == 0)) || echo "; $W/follow.log, follow.rot or follow.gap not read, the record keeps its last copy")"
    return $r
}

librev_past() {
    local lr t0 i
    t0=$(now_ms)
    for ((i = 0; i < 12; i++)); do
        cl 3a-rev "state 1" > /dev/null || true
        lr=$(sv "$rec/3a-rev.out" 1 libRev)
        [[ $lr =~ ^[0-9]+$ && $1 =~ ^[0-9]+$ ]] && ((lr > $1)) && {
            say "3a libRev ${1} to $lr $(($(now_ms) - t0)) ms after the delete's STATE"
            return 0
        }
        sleep 5
    done
    say "WEBLEG_BAD 3a libRev stayed ${lr:-unread} (the delete's ${1:-unread}) for 60 s after the LIB_DELETE, so no rescan search ran"
    return 1
}

leave_prompt() {
    snap
    if [[ " $dstate " == *" phase nowplaying "* ]]; then
        say "the DAP shows ${dstate} before Back, hook press back leaves Now Playing: $(hook 'press back' | tr '\n' ' ')"
        sleep 2
        snap
        [[ " $dstate " == *" page webui "* ]] ||
            { say "WEBLEG_STOP 3a press back on Now Playing needs the WEB UI page under it, the unit shows: ${dstate:-no state}"; exit 1; }
    elif [[ " $dstate " != *" page webui "* ]]; then
        say "the DAP shows ${dstate:-no state} before Back, hook open brings the WEB UI page up: $(hook open | tr '\n' ' ')"
        sleep 2
        snap
        [[ " $dstate " == *" page webui "* ]] ||
            { say "WEBLEG_STOP 3a EMPTY TRASH needs the WEB UI page before Back, the unit shows: ${dstate:-no state}"; exit 1; }
    fi
    say "hook press back: $(hook 'press back' | tr '\n' ' ')"
    sleep 2
    dump 3a-leave
    [[ " $dstate " == *" overlay dialog "* ]] ||
        { say "WEBLEG_STOP 3a press empty needs the leave prompt after Back, the unit shows: ${dstate:-no state}"; exit 1; }
}

le() {
    awk -v a="$1" -v b="$2" 'BEGIN { exit !(a != "" && a != "none" && a + 0 <= b + 0) }'
}

sv() {
    awk -v n="$2" -v k="$3" '$1 == "step" && ($2 == n || $3 == n) {
        x = ""
        if (k == "code") x = $4
        else if (k == "ms") x = $6
        else for (i = 7; i < NF; i += 2) if ($i == k) x = $(i + 1)
        if (x != "") y = x
    } END { print y }' "$1"
}

had_session() {
    grep -q '^login ' "$rec/$1.out" && return 0
    say "WEBLEG_STOP $1: no web session, so no op ran: $(grep -m 1 '^webclient.py: ' "$rec/$1.out" || tail -n 1 "$rec/$1.out")"
    exit 1
}

cl() {
    local n=$1 rc=0
    shift
    client run "$ip" --user "$user" --label "web-legs-$n" "$@" > "$rec/$n.out" 2>&1 || rc=$?
    sed "s/^/  $n: /" "$rec/$n.out" | tee -a "$log"
    had_session "$n"
    return $rc
}

cl_bg() {
    local n=$1
    shift
    tokargs run bg
    pace 2
    client_paced run "${targs[@]}" "$ip" --user "$user" --label "web-legs-$n" "$@" > "$rec/$n.out" 2>&1 &
    client_pid=$!
}

cl_wait() {
    local rc=0
    wait "$client_pid" || rc=$?
    client_pid=
    sed "s/^/  $1: /" "$rec/$1.out" | tee -a "$log"
    had_session "$1"
    return $rc
}

xr() {
    since "$1" | grep -c 'funeos: xruns ' || true
}

xrok() {
    local leg=$1 n
    shift
    if ((pcmjack)); then
        say "WEBLEG_NOTE $leg xruns not read on $board: null sink"
        return 0
    fi
    for n; do
        ((n == 0)) || return 1
    done
}

paused_line() {
    since "$1" | grep -c 'funeos: web card work paused the card player' || true
}

uoff() {
    local h0 h1 u
    h0=$(date +%s.%N)
    u=$(sh1 'cut -d" " -f1 /proc/uptime')
    h1=$(date +%s.%N)
    off=$(awk -v a="$h0" -v b="$h1" -v u="$u" 'BEGIN { printf "%.3f", (a + b) / 2 - u }')
    offe=$(awk -v a="$h0" -v b="$h1" 'BEGIN { printf "%.3f", (b - a) / 2 }')
    say "clock: unit uptime $u at host $(awk -v a="$h0" -v b="$h1" 'BEGIN { printf "%.3f, read in %.0f ms", (a + b) / 2, (b - a) * 1000 }')"
}

before() {
    since "$1" | awk -v a="$2" -v b="$3" 'index($0, a) && !x { x = NR } index($0, b) && !y { y = NR } END { exit !(x && y && x < y) }'
}

sampler() {
    sh1 "cd $W && $env sh -c 'nohup setsid sh web-legs-unit.sh sample $1 $2 \$(pidof funeos) ${3:-} > /dev/null 2>&1 < /dev/null &'; sleep 1" > /dev/null
}

sampled() {
    sh1 "touch $W/sample.stop; sleep 1; cd $W && $env sh web-legs-unit.sh samplestop; cat $W/$1; rm -f $W/$1 $W/sample.stop" > "$rec/$1.txt" || true
    awk '!/^#/ && NF >= 3 {
        if (idle == "") idle = $2
        if (a == "" || $2 > a) a = $2
        if (m == "" || $3 < m) m = $3
        n++
    } END { printf "anon_peak_kib %d anon_idle_kib %d anon_rise_kib %d memavail_min_kib %d samples %d\n", a, idle, a - idle, m, n }' "$rec/$1.txt"
}

memok() {
    local a b r
    read -r a b < <(awk '!/^#/ && NF >= 3 { if (i == "") i = $2; if ($2 > p) p = $2; if (m == "" || $3 < m) m = $3 } END { if (i != "") print p - i, m }' "$rec/$1.txt") || true
    r=1
    [[ -n $a && -n $b ]] && le "$a" 4096 && awk -v m="$b" 'BEGIN { exit !(m >= 8192) }' && r=0
    res $r "$2: player anon rise ${a:-none} KiB over idle (B4 bound 4096), MemAvailable min ${b:-none} KiB (bound 8192), sampled every 500 ms"
}

partmax() {
    partlist | awk '$2 > m { m = $2 } END { print m + 0 }'
}

partlist() {
    sh1 "ls -l $J/.web 2> /dev/null | grep '\\.part\$'; true" | awk '{ print $NF, $5 }' | sort
}

routed() {
    [[ $(sv "$1" require code) == mismatch ]] || return 0
    cl 3x-route-pause "transport pause" || true
    say "WEBLEG_STOP the output is $(sv "$1" require output) (the DAP paused: $(sv "$rec/3x-route-pause.out" 1 code)): the play legs run on the wired or speaker route only, so no Bluetooth headphone or receiver is paged"
    exit 1
}

playing() {
    cl "$1" "find searchSongs webleg9624a webleg9624b parent=webleg9624" "$route" "dap @webleg9624a,@webleg9624b" \
        "until playing true 15" "sleep 2" "$route" || true
    routed "$rec/$1.out"
    [[ $(sv "$rec/$1.out" 4 code) == ok ]]
}

resume() {
    cl "$1" "sleep 3" "$route" "transport play" "until playing true 10" "sleep 2" "$route" || true
    routed "$rec/$1.out"
    [[ $(sv "$rec/$1.out" 4 code) == ok ]]
}

open_quiet() {
    ln0=$(loglines)
    guard
    say "hook open: $(hook open | tr '\n' ' ')"
    helper_up "$ln0" || return 1
    sh1 "rm -f $V/web" > /dev/null
    gl_check "$1"
}

player_back() {
    local m=$1 p1= i e
    for ((i = 0; i < 120; i++)); do
        p1=$(sh1 "pidof funeos; true")
        [[ -n $p1 && $p1 != "$2" && $(since "$m" | grep -c '^funeos: start ' || true) != 0 ]] && break
        p1=
        sleep 1
    done
    [[ -n $p1 ]] || return 1
    e=$(sh1 "readlink /proc/$p1/exe; true")
    [[ $e == "$V/funeos" || $e == "$(sh1 "readlink -f $V/funeos")" ]] ||
        { say "WEBLEG_STOP the player $p1 runs ${e:-nothing}, not $V/funeos"; exit 1; }
    pwreset
    say "player back: pid $p1 exe $e, $(since "$m" | grep -m 1 '^funeos: start ')"
    sleep 3
}

killed() {
    sh1 "kill -9 $1; sleep 1; rm -f $D/runs" > /dev/null
}

mkfx() {
    local i d
    mkdir -p "$fx/card/play" "$fx/card/lib200" "$fx/card/big1000" "$fx/card/big1000b" "$fx/card/mv" "$fx/card/mv2" \
        "$fx/card/rn" "$fx/batch"
    ff -i "$fxsrc" -map 0:a -c copy -map_metadata -1 -metadata title=webleg9624a -metadata artist=webleg \
        -metadata album=weblegplay -metadata track=1 "$fx/card/play/a.flac"
    ff -i "$fxsrc" -map 0:a -t 330 -c copy -map_metadata -1 -metadata title=webleg9624b -metadata artist=webleg \
        -metadata album=weblegplay -metadata track=2 "$fx/card/play/b.flac"
    ff -f lavfi -i anullsrc=r=8000:cl=mono -t 1 -c:a flac "$fx/base.flac"
    for ((i = 1; i <= 200; i++)); do
        ff -i "$fx/base.flac" -c copy -metadata title="webleg$(printf %03d $i)" -metadata artist=webleg \
            -metadata album=webleg200 -metadata track=$i "$fx/card/lib200/$(printf %03d $i).flac"
    done
    ff -i "$fx/base.flac" -c copy -metadata title=webleg1up -metadata artist=webleg -metadata album=weblegup "$fx/one.flac"
    for d in big1000 big1000b; do
        for ((i = 1; i <= 1000; i++)); do
            head -c 1024 /dev/urandom > "$fx/card/$d/f$(printf %04d $i).bin"
        done
    done
    head -c 4096 /dev/urandom > "$fx/card/mv/a.bin"
    head -c 4096 /dev/urandom > "$fx/card/mv2/k.bin"
    head -c 4096 /dev/urandom > "$fx/card/rn/b.bin"
    head -c $((200 << 20)) /dev/urandom > "$fx/up200.bin"
    head -c $((200 << 20)) /dev/urandom > "$fx/up200s.bin"
    head -c $((50 << 20)) /dev/urandom > "$fx/up50.bin"
    head -c $((8 << 20)) /dev/urandom > "$fx/mk8b.bin"
    head -c $((12 << 20)) /dev/urandom > "$fx/mk12before.bin"
    head -c $((12 << 20)) /dev/urandom > "$fx/mk12sync.bin"
    for ((d = 1; d <= 20; d++)); do
        mkdir -p "$fx/batch/d$(printf %02d $d)"
        for ((i = 1; i <= 10; i++)); do
            head -c 262144 /dev/urandom > "$fx/batch/d$(printf %02d $d)/f$(printf %02d $i).bin"
        done
    done
    say "fixtures in $fx: $(du -sh "$fx" | cut -f1), play tracks from $fxsrc (24/96 FLAC, a whole, b cut to 330 s)"
}

card_place() {
    local free need d placed
    free=$(sh1 "df -Pk $board_mount | awk 'NR == 2 {print \$4}'")
    placed="play lib200 big1000 big1000b mv mv2 rn"
    [[ $board != a105 ]] || placed="play lib200"
    need=$(($(cd "$fx/card" && du -sk $placed | awk '{ s += $1 } END { print s }') + $(du -sk "$fx" --exclude=card | cut -f1) + 262144 + loopcap / 1024))
    [[ $free =~ ^[0-9]+$ ]] && ((free >= need)) ||
        { say "WEBLEG_STOP $board_mount has ${free:-?} KiB free, the card legs need $need KiB (their files, 256 MiB, the stream leg's upload cap $((loopcap >> 20)) MiB)"; exit 1; }
    unit cardprep 60 || { say "WEBLEG_STOP card prep rc ${urc:-none}"; exit 1; }
    for d in $placed; do
        timeout 900 adb -s "$S" push "$fx/card/$d" "$J/" < /dev/null > /dev/null ||
            { say "WEBLEG_STOP push of $d to $J failed"; exit 1; }
    done
    unit cardlists 60 || { say "WEBLEG_STOP card playlists rc ${urc:-none}"; exit 1; }
    say "card placed: $(sh1 "du -sk $J | cut -f1") KiB under $J, $(sh1 "ls $J/lib200 | wc -l") library tracks, 2 x 1000 file folders"
}

want_code() {
    local f=$1 n=$2 want=$3 code
    code=$(sv "$f" "$n" code)
    if [[ $code == $want ]]; then
        say "WEBLEG_OK $4: $code"
    else
        say "WEBLEG_BAD $4: $code, want $want ($(grep -m 1 "^step $n " "$f" | cut -d' ' -f7-))"
    fi
}

leg3a() {
    local f n m t e r a b fs code job bad
    fs=$(sh1 "grep ' $board_mount ' /proc/mounts | cut -d' ' -f3")
    say "3a on $board_mount ($fs)"
    cl 3a-list "list '' $rec/3a-root-a.txt" "list $jr/big1000" "list $jr/big1000" "storage" || true
    f=$rec/3a-list.out
    t=$(sv "$f" 3 ms) e=$(sv "$f" 3 entries)
    r=1
    [[ $e == 1000 ]] && le "$t" 2000 && r=0
    res $r "3a B3 CARD_LIST of $jr/big1000 warm (the second listing): $e entries, all pages in $t ms (bound 2000; cold $(sv "$f" 2 ms) ms)"
    read -r a b <<< "$(sh1 "df -Pk $board_mount | awk 'NR == 2 {print \$2, \$4}'")"
    r=1
    awk -v st="$(sv "$f" 4 totalMiB)" -v sf="$(sv "$f" 4 freeMiB)" -v a="$a" -v b="$b" \
        'BEGIN { d1 = st * 1024 - a; d2 = sf * 1024 - b; exit !(st != "" && d1 * d1 <= 1048576 && d2 * d2 <= 67108864) }' && r=0
    res $r "3a STORAGE_GET totalMiB $(sv "$f" 4 totalMiB) freeMiB $(sv "$f" 4 freeMiB) fs $(sv "$f" 4 fs) against df $a KiB total, $b KiB free (1 MiB and 8 MiB slack)"

    cl 3a-locks "op rename .FUNEOS to=x" "op rename V1.UPT to=x" "op rename R1.UPT to=x" "op trash FUNEOS~1" \
        "op trash PLAYLI~1" "op mkdir ABC~1.TXT" "op rename $jr/locks/.hidden to=x" "op trash $jr/locks/HIDDEN~1" \
        "op rename $jr/locks/LONGNA~1 to=y" "op mkdir '$jr/locks/long name folder'" "op mkdir $jr/locks/ABC~1.TXT" \
        "list '' $rec/3a-root-b.txt" || true
    f=$rec/3a-locks.out
    [[ -s $rec/3a-root-a.txt && -s $rec/3a-root-b.txt ]] ||
        { say "WEBLEG_STOP the card root was not listed before and after the lock ops: $(tail -n 1 "$f")"; exit 1; }
    if ! cmp -s "$rec/3a-root-a.txt" "$rec/3a-root-b.txt"; then
        say "WEBLEG_URGENT the card root changed across the refused lock ops: $(diff "$rec/3a-root-a.txt" "$rec/3a-root-b.txt" | tr '\n' ';')"
        exit 1
    fi
    for n in 1 2 3 4 5 6; do
        want_code "$f" $n 'refused:outside_devtest' "3a root lock step $n under dev/webparts"
    done
    want_code "$f" 7 'refused:locked' "3a $jr/locks/.hidden renamed"
    code=$(sv "$f" 8 code)
    r=1
    [[ $code == ok && $(sv "$f" 8 done) == 0 && $(sv "$f" 8 failedPath) == *:notFound ]] && r=0
    res $r "3a a trash of $jr/locks/HIDDEN~1 on $fs moves nothing: $code, done $(sv "$f" 8 done), failedPath $(sv "$f" 8 failedPath) (want notFound: the walk reads the listing, never the kernel alias)"
    want_code "$f" 9 'notFound:not_found' "3a a rename of $jr/locks/LONGNA~1 on $fs"
    want_code "$f" 10 'exists:exists' "3a a mkdir of a case variant of $jr/locks/Long Name Folder"
    if [[ $fs == vfat ]]; then
        want_code "$f" 11 'badValue:bad_name' "3a an alias shaped mkdir $jr/locks/ABC~1.TXT on vfat"
    else
        want_code "$f" 11 'ok' "3a a mkdir $jr/locks/ABC~1.TXT on $fs (no aliases)"
    fi
    r=1
    [[ $(sh1 "[ -d $J/locks/.hidden ] && [ -d '$J/locks/Long Name Folder' ] && echo ok; true") == ok ]] && r=0
    res $r "3a the card root lists the same before and after the refused ops, $jr/locks/.hidden and Long Name Folder kept"

    m=$(loglines)
    cl 3a-ops1 "op mkdir $jr/ops" || true
    dump 3a-toast
    cl 3a-ops "op mkdir $jr/ops/New" "op rename $jr/ops/New to=Old" "op mkdir $jr/ops2" "op move $jr/ops/Old to=$jr/ops2" \
        "op trash $jr/ops2/Old" "trash" "op restore all" "sleep 3" || true
    f=$rec/3a-ops.out
    bad=0
    [[ $(sv "$rec/3a-ops1.out" 1 code) == ok ]] || bad=$((bad + 1))
    for n in 1 2 3 4 5 6 7; do
        [[ $(sv "$f" $n code) == ok ]] || bad=$((bad + 1))
    done
    r=1
    ((bad == 0)) && [[ $(sh1 "[ -d $J/ops2/Old ] && echo ok; true") == ok ]] && r=0
    res $r "3a mkdir, rename, mkdir, move, trash, TRASH_LIST and restore in $jr with no press ($bad failed), $jr/ops2/Old back after the restore"
    dump 3a-changes
    say "WEBLEG_REC 3a the session toast in $rec/3a-toast.png, the CARD CHANGES row in $rec/3a-changes.png; run lines: $(since "$m" | grep -E 'funeos: web write run' | tr '\n' ';')"
    say "WEBLEG_NOTE 3a EMPTY TRASH has no wire op (CARD_OP_KIND has none; plan 6.4: empty only by the DAP press), so the no press list stops at restore and the empty runs by press empty below"

    playing 3a-play || { say "WEBLEG_BAD 3a the DAP did not start webleg9624a"; return 0; }
    cl 3a-busy "op trash $jr/play/a.flac" "op rename $jr/play/a.flac to=a2.flac" || true
    f=$rec/3a-busy.out
    r=1
    [[ $(sv "$f" 1 code) == ok && $(sv "$f" 1 done) == 0 && $(sv "$f" 1 failedPath) == "$jr/play/a.flac:busy" ]] && r=0
    res $r "3a a trash of the playing file moves nothing: $(sv "$f" 1 code), done $(sv "$f" 1 done), failedPath $(sv "$f" 1 failedPath) (want its path with failedWhy busy)"
    want_code "$f" 2 'busy:in_use' "3a a rename of the playing file (busy 3)"
    for job in "op trash $jr/big1000" "op move $jr/mv/a.bin to=$jr/mv2" "op rename $jr/rn/b.bin to=c.bin"; do
        resume 3a-resume || say "WEBLEG_BAD 3a the DAP did not start again before '$job'"
        m=$(loglines)
        cl 3a-b5 "$job" "state 2" "sleep 3" "state 2" || true
        f=$rec/3a-b5.out
        t=$(sv "$f" 1 ms)
        r=1
        [[ $(sv "$f" 1 code) == ok && $(sv "$f" 2 playing) == false && $(sv "$f" 4 playing) == false ]] &&
            before "$m" 'funeos: web card work paused the card player' 'funeos: web write run from session' && r=0
        res $r "3a B5 '$job' while playing: $(sv "$f" 1 code) in $t ms, the pause line before the run's start line: $(before "$m" 'funeos: web card work paused the card player' 'funeos: web write run from session' && echo yes || echo no), STATE playing $(sv "$f" 2 playing) after it and $(sv "$f" 4 playing) 3 s later"
        if [[ $job == *big1000 ]]; then
            r=1
            le "$t" 10000 && r=0
            res $r "3a B3 CARD_OP trash of a 1000 file folder in $t ms (bound 10000)"
        fi
    done
    resume 3a-resume || true
    m=$(loglines)
    cl 3a-del "find searchAlbums webleg200 parent=webleg200" "libdel album=@webleg200 count=200" "state 2" "sleep 3" \
        "state 2" || true
    f=$rec/3a-del.out
    a=$(sh1 "pl=\$(cat $W/save/lists.dir); for x in a b; do f=\"\$pl/webleg-\$x.m3u8\"; if [ -f \"\$f\" ]; then echo \"\$(grep -vc '^#' \"\$f\")\$(head -n 1 \"\$f\" | tr -d '\r')\"; else echo absent; fi; done; true" | tr '\n' ' ')
    r=1
    [[ $(sv "$f" 2 code) == ok && $(sv "$f" 2 deleted) == 200 && $(sv "$f" 3 playing) == false &&
        $(sv "$f" 5 playing) == false && $a == "200#EXTM3U 200#EXTM3U " ]] &&
        before "$m" 'funeos: web card work paused the card player' 'funeos: web write run from session' && r=0
    res $r "3a B5 LIB_DELETE of the 200 track album while playing: $(sv "$f" 2 code), deleted $(sv "$f" 2 deleted) in $(sv "$f" 2 ms) ms, the pause line before the run's start line: $(before "$m" 'funeos: web card work paused the card player' 'funeos: web write run from session' && echo yes || echo no), STATE playing $(sv "$f" 3 playing) then $(sv "$f" 5 playing), webleg-a and webleg-b.m3u8 (entries left and first line, want all 200 kept: a web delete trashes, so the lists keep them restorable): $a"
    if [[ $(sv "$f" 5 libRev) =~ ^[0-9]+$ && $(sv "$f" 3 libRev) =~ ^[0-9]+$ ]] && (($(sv "$f" 5 libRev) > $(sv "$f" 3 libRev))) ||
        librev_past "$(sv "$f" 3 libRev)"; then
        cl 3a-scan "find searchAlbums webleg200 parent=webleg200" || true
        want_code "$rec/3a-scan.out" 1 'missing' "3a the rescan sees the delete, a search for webleg200"
    fi

    resume 3a-resume || true
    m=$(loglines)
    cl 3a-play2 "$route" "bg op trash $jr/big1000b" "sleep 0.3" "transport play" "op mkdir $jr/after" "sleep 2" "$route" \
        "join" "sleep 30" "state 2" "$route" || true
    f=$rec/3a-play2.out
    routed "$f"
    code=$(sv "$f" 5 code)
    r=1
    xrok 3a-play2 "$(xr "$m")" && [[ $(sv "$f" 2 code) == ok && $code == busy:playing* ]] && r=0
    res $r "3a B5 a play start during the trash of a 1000 file folder: the trash $(sv "$f" 2 code) in $(sv "$f" 2 ms) ms, the next CARD_OP $code, $(xr "$m") xrun lines over the next 30 s"

    m=$(loglines)
    cl 3a-storage "storage" "state 2" || true
    f=$rec/3a-storage.out
    r=1
    xrok 3a-storage "$(xr "$m")" && [[ $(sv "$f" 1 code) == ok && $(sv "$f" 2 playing) == true ]] && (($(paused_line "$m") == 0)) && r=0
    res $r "3a B5 STORAGE_GET walk while playing in $(sv "$f" 1 ms) ms pauses nothing (STATE playing $(sv "$f" 2 playing), $(paused_line "$m") pause lines), $(xr "$m") xrun lines; $(grep -m 1 '^step 1 storage' "$f" | cut -d' ' -f7-)"
    say "WEBLEG_NOTE 3a the STORAGE_GET walk runs over the art store the card has, not a full one: no leg fills it"

    uoff
    sampler 3a-gone 100 "$J/.web/gone"
    guard
    leave_prompt
    m=$(loglines)
    say "hook press empty: $(hook 'press empty' | tr '\n' ' ')"
    sleep 12
    a=$(xr "$m")
    sh1 "rm -f $V/web" > /dev/null
    open_quiet 3a-after-empty || { say "WEBLEG_STOP no web helper after the empty"; exit 1; }
    m=$(loglines)
    cl 3a-drain "$route" "transport pause" "sleep 2" "transport play" "sleep 2" "$route" "sleep 28" "$route" || true
    f=$rec/3a-drain.out
    routed "$f"
    b=$(xr "$m")
    sampled 3a-gone | sed 's/^/  sampler: /' | tee -a "$log"
    drained "$a" "$b" "$f"
}

bracket() {
    awk -v lo="$1" -v hi="$2" -v b="$3" 'BEGIN { print (hi <= b ? "ok" : lo > b ? "bad" : "undecided") }'
}

drained() {
    local a=$1 b=$2 f=$3 d_seen d_early d_unsure d_n d_slo d_shi d_elo d_ehi d_left d_mean d_max vs ve vb und= r=0 e t
    read -r d_seen d_early d_unsure d_n d_slo d_shi d_elo d_ehi d_left d_mean d_max < <(awk -v off="$off" -v e="$offe" \
        -v tp="$(sv "$f" 2 at)" -v pm="$(sv "$f" 2 ms)" -v tq="$(sv "$f" 4 at)" -v qm="$(sv "$f" 4 ms)" '
        BEGIN {
            p = tp - pm / 1000
            q = tq - qm / 1000
        }
        !/^#/ && NF >= 4 && $4 != "-" {
            a = $1 + off
            z = (NF >= 5 && $5 != "-" ? $5 : $1) + off
            if (n) {
                g = a - pa
                s += g
                if (g > mx) mx = g
                if ($4 < prev) {
                    lo = pa - e
                    hi = z + e
                    if (fl == "") { fl = lo; fh = hi }
                    ll = lo
                    lh = hi
                    if (hi < p) early++
                    else if (lo < p) unsure++
                }
            }
            prev = $4
            pa = a
            n++
        } END {
            if (fl == "") { printf "none 0 0 %d - - - - %d - -\n", n, prev; exit }
            printf "seen %d %d %d %.0f %.0f %.0f %.0f %d %.0f %.0f\n", early, unsure, n, (fl - p) * 1000, (fh - p) * 1000,
                (ll - q) * 1000, (lh - q) * 1000, prev, s / (n - 1) * 1000, mx * 1000
        }' "$rec/3a-gone.txt") || true
    xrok 3a-empty "$a" "$b" && [[ $d_seen == seen ]] && ((${d_left:-0} > 0)) || r=1
    vs=bad ve=bad vb=bad
    if [[ $d_seen == seen ]]; then
        vs=$(bracket "$d_slo" "$d_shi" 1000)
        ve=$(bracket "$d_elo" "$d_ehi" 350)
        vb=ok
        ((d_early == 0)) || vb=bad
        ((d_early > 0 || d_unsure == 0)) || vb=undecided
    fi
    [[ $vb != bad && $vs != bad && $ve != bad ]] || r=1
    [[ $vb != undecided ]] || und+=", never before the pause"
    [[ $vs != undecided ]] || und+=", the start within 1000 ms"
    [[ $ve != undecided ]] || und+=", the stop within one step"
    e=$(awk -v e="$offe" 'BEGIN { printf "%.0f", e * 1000 }')
    t="3a B5 EMPTY TRASH by press empty while playing: $a xrun lines over its renames into gone, $d_early drops in gone surely before the pause command and $d_unsure across it, the drain's first step in (${d_slo}, ${d_shi}] ms after the pause command (bound 1000, never before), its last step in (${d_elo}, ${d_ehi}] ms after the play command (bound 350: one 250 ms step and 100 ms for its fsync), $d_left entries left in gone, $b xrun lines from the pause to 30 s after the play; $d_n samples of gone by a glob count asked every 100 ms, $d_mean ms apart on average and $d_max ms at most, each bracket the gap between two samples and the clock read's $e ms either side; the leave prompt in $rec/3a-leave.png, taken before the window"
    if ((r)); then
        say "WEBLEG_BAD $t"
    elif [[ -n $und ]]; then
        say "WEBLEG_STOP $t: the sampler leaves ${und#, } undecided"
    else
        say "WEBLEG_OK $t"
    fi
}

leg3b_up() {
    local f t r m p0 a b u2 u3 u4 s1 s2 i0 i1 n0 n1 w=$1 file=$2 big
    big=$(basename "$file")
    playing 3b-$w-play || { say "WEBLEG_BAD 3b the DAP did not start before the $big upload"; return 0; }
    sampler 3b-$w-mem 500
    sleep 2
    m=$(loglines)
    cl 3b-$w-pre "state 1" || true
    [[ $(sv "$rec/3b-$w-pre.out" 1 playing) == true ]] || {
        say "WEBLEG_STOP 3b B5 needs a playing DAP right before the first put: STATE playing $(sv "$rec/3b-$w-pre.out" 1 playing), track $(sv "$rec/3b-$w-pre.out" 1 track), positionMs $(sv "$rec/3b-$w-pre.out" 1 positionMs); $(since "$ln_start" | grep 'funeos: output lost' | tail -n 1)"
        exit 1
    }
    i0=$(loginode) n0=$(followed rots)
    if [[ $w == v1 ]]; then
        cl 3b-up1 "put $file $jr/up/$big cut=52428800" || true
        cl 3b-up1s "state 2" "sleep 3" "state 2" || true
        f=$rec/3b-up1s.out s1=1 s2=3
    else
        cl 3b-up4 "put $file $jr/up/$big" "state 2" "sleep 3" "state 2" || true
        f=$rec/3b-up4.out s1=2 s2=4
    fi
    i1=$(loginode) n1=$(followed rots)
    [[ $i0 == "$i1" && $n0 == "$n1" ]] ||
        say "WEBLEG_NOTE 3b funeos.log rotated $((n1 - n0)) time(s) during the upload (inode ${i0:-none} before the put, ${i1:-none} after)"
    sampled 3b-$w-mem | sed 's/^/  sampler: /' | tee -a "$log"
    memok 3b-$w-mem "3b B4 the $big upload over its first $( [[ $w == v1 ]] && echo '50 MiB' || echo 'whole file')"
    r=1
    before "$m" 'funeos: web card work paused the card player' 'funeos: web append ' &&
        [[ $(sv "$f" $s1 playing) == false && $(sv "$f" $s2 playing) == false ]] && r=0
    res $r "3b B5 the pause line before the first append: $(before "$m" 'funeos: web card work paused the card player' 'funeos: web append ' && echo yes || echo no), the DAP still paused after the upload ended (STATE playing $(sv "$f" $s1 playing), then $(sv "$f" $s2 playing)); $(since "$m" | grep -E 'funeos: web upload .* ended' | tail -n 1)"
    if [[ $w == v1 ]]; then
        cl_bg 3b-up2 "put $file $jr/up/$big"
        for ((t = 0; t < 600; t++)); do
            (($(partmax) >= 104857600)) && break
            kill -0 "$client_pid" 2> /dev/null || break
            sleep 1
        done
        p0=$(sh1 "pidof funeos")
        guard
        m=$(loglines)
        say "kill -9 of the player $p0 with the part at $(partmax) bytes, then rm $D/runs"
        killed "$p0"
        cl_wait 3b-up2 || true
        player_back "$m" "$p0" || { say "WEBLEG_STOP the player did not come back after the kill"; exit 1; }
        open_page 3b-after-kill || { say "WEBLEG_STOP no web helper after the kill"; exit 1; }
        sh1 "rm -f $V/web" > /dev/null
        cl_bg 3b-up3 "put $file $jr/up/$big"
        for ((t = 0; t < 600; t++)); do
            (($(partmax) >= 157286400)) && break
            kill -0 "$client_pid" 2> /dev/null || break
            sleep 1
        done
        guard
        say "sync; reboot with the part at $(partmax) bytes"
        a shell 'sync; reboot' > /dev/null 2>&1 || true
        cl_wait 3b-up3 || true
        for ((t = 0; t < 60; t++)); do
            [[ $(adb -s "$S" get-state < /dev/null 2> /dev/null) == device ]] || break
            sleep 1
        done
        back 180 || { hold=1; say "WEBLEG_STOP no adb 180 s after the reboot, the save stays on the unit"; exit 1; }
        [[ $(bootid) != "$b0" ]] || { say "WEBLEG_STOP boot_id unchanged, no reboot"; exit 1; }
        rebooted
        player_back "$ln_start" "" || { say "WEBLEG_STOP the player did not start after the reboot"; exit 1; }
        sh1 "rm -f $D/runs" > /dev/null
        open_page 3b-after-boot || { say "WEBLEG_STOP no web helper after the reboot"; exit 1; }
        sh1 "rm -f $V/web" > /dev/null
        cl 3b-up4 "put $file $jr/up/$big" || true
        a=$(md5sum < "$file" | cut -c1-32)
        b=$(sh1 "md5sum $J/up/$big 2> /dev/null | cut -c1-32; true")
        u2=$(sv "$rec/3b-up2.out" put.open from) u3=$(sv "$rec/3b-up3.out" put.open from) u4=$(sv "$rec/3b-up4.out" put.open from)
        r=1
        ((${u2:-0} > 0 && ${u3:-0} > 0 && ${u4:-0} > 0)) && [[ $(sv "$rec/3b-up4.out" put code) == ok && -n $b && $a == "$b" ]] && r=0
        res $r "3b the 200 MiB upload resumed at ${u2:-none} after the client kill, at ${u3:-none} after the player kill ($(sv "$rec/3b-up2.out" put code)), at ${u4:-none} after the reboot ($(sv "$rec/3b-up3.out" put code)), $(sv "$rec/3b-up4.out" put code), md5 ${b:-none} (want $a)"
        r=1
        le 1 "$(sv "$rec/3b-up4.out" put MBps)" && r=0
        res $r "3b B4 the $big upload at $(sv "$rec/3b-up4.out" put MBps) MB/s over its last leg (bound 1 MB/s on the V1)"
    else
        say "WEBLEG_REC 3b B4 the $big upload at $(sv "$rec/3b-up4.out" put MBps) MB/s on the $board (the 1 MB/s bound is the V1's)"
    fi
    leg3b_one
    [[ $board != r1 ]] || say "WEBLEG_NOTE 3b B8 late % per window for the R1 upload leg is the webui-r1walk harness's, against a no session leg; step 4's B7, B10 and the SPA UI review are the SPA's legs, not here"
}

leg3b_mark() {
    local f m w n code wrote part pre r p late e gap
    for w in before sync during; do
        playing 3b-mark-play || { say "WEBLEG_BAD 3b the DAP did not start before the play $w a mark"; continue; }
        pre=$(partlist)
        m=$(loglines)
        n=mk12$w
        [[ $w != during ]] || n=mk8$w
        if [[ $w == during ]]; then
            cl 3b-mark-$w "put $fx/mk8b.bin $jr/up/$n.bin play=$w" "$route" "sleep 30" "state 2" "$route" || true
        else
            cl 3b-mark-$w "put $fx/$n.bin $jr/up/$n.bin play=$w pmark=2" "$route" "sleep 30" "state 2" "$route" || true
        fi
        f=$rec/3b-mark-$w.out
        routed "$f"
        code=$(sv "$f" put code)
        wrote=$(since "$m" | grep -E "funeos: web append .*$n.bin at [0-9]+, [0-9]+ bytes" |
            sed -E 's/.* at ([0-9]+), ([0-9]+) bytes.*/\1 \2/' | awk '{ e = $1 + $2; if (e > m) m = e } END { print m + 0 }') || true
        late=$(since "$m" | awk -v f="$n.bin" '/funeos: companion TRANSPORT seq/ { t = 1 } t && index($0, "funeos: web append") && index($0, f) && / bytes$/ { c++ } END { print c + 0 }') || true
        part=$(join -v 2 <(echo "$pre") <(partlist) | awk '{ print $2 + 0; exit }')
        [[ $w != before ]] ||
            say "WEBLEG_NOTE 3b the play before a mark on the $board: TRANSPORT play answered in $(sv "$f" put play_ms) ms, STATE playing at $(sv "$f" put play_to_state_ms) ms and the upload's abort at $(sv "$f" put play_to_abort_ms) ms after the command, $(sv "$f" put abort_at) bytes sent and $(sv "$f" put durable) durable at the abort, the append lines wrote to $wrote; the last durable CARD_ACK after the command (the in-flight writeback's end) at $(sv "$f" put play_to_durable_ms) ms, to $(sv "$f" put late_durable) bytes; the device's append lines carry no time, so the in-flight write's start is not in the record"
        r=1
        xrok "3b-mark-$w" "$(xr "$m")" && [[ $code == aborted:busy:playing && $(sv "$f" 4 playing) == true ]] &&
            le "$(sv "$f" put play_to_state_ms)" 500 && ((wrote > 0 && ${part:-0} == wrote)) && r=0
        if [[ $w != during ]]; then
            gap=$(awk -v a="$(sv "$f" put play_to_abort_ms)" -v b="$(sv "$f" put play_ms)" \
                'BEGIN { if (a != "" && b != "") printf "%.1f", a - b }')
            if [[ -n $passms ]]; then
                awk -v g="$gap" -v d="$passms" 'BEGIN { exit !(g != "" && g <= d) }' || r=1
            else
                say "WEBLEG_NOTE 3b B5 $w on the $board: play to abort ${gap:-unread} ms past the TRANSPORT reply, a reading until a $board pass figure is recorded"
            fi
            [[ -n $gap ]] && le "$(sv "$f" put play_ms)" 500 && ((late <= 1)) || r=1
            cl 3b-mark-$w-end "transport pause" "sleep 2" "put $fx/$n.bin $jr/up/$n.bin" || true
            e=$(sh1 "ls -l $J/up/$n.bin 2> /dev/null; true" | awk '{ print $5 }')
            [[ $(sv "$rec/3b-mark-$w-end.out" put.open from) == "$markb" && $(sv "$rec/3b-mark-$w-end.out" put code) == ok &&
                $e == $((12 << 20)) ]] || r=1
            res $r "3b B5 a play $w the second mark of a 12 MiB upload: the upload $code, the TRANSPORT reply $(sv "$f" put play_ms) ms (bound 500), the abort $(sv "$f" put play_to_abort_ms) ms (gap ${gap:-unread} ms, bound ${passms:-none on the $board}), $late appends written after the TRANSPORT line (bound 1, the one in flight), the part ${part:-absent} bytes, $(xr "$m") xrun lines over 30 s; after a pause the CARD_PUT resumed at $(sv "$rec/3b-mark-$w-end.out" put.open from) (want $markb), CARD_END $(sv "$rec/3b-mark-$w-end.out" put code) (its full SHA-256), the card file ${e:-absent} bytes"
            continue
        fi
        if [[ $w == during ]]; then
            cl 3b-mark-probe "put $fx/mk8b.bin $jr/up/mk8during.bin probe" || true
            p=$(sv "$rec/3b-mark-probe.out" put.open from)
            [[ $(sv "$f" put mark) == ok && $(sv "$f" put mark_good) == "$markb" && $part == "$markb" && $p == "$markb" ]] || r=1
        fi
        res $r "3b B5 a play start $w a mark: the upload $code with $(sv "$f" put abort_at) bytes sent, durable $(sv "$f" put durable)$( [[ $w == during ]] && echo ", CARD_MARK $(sv "$f" put mark) good $(sv "$f" put mark_good), a later CARD_PUT resumes at ${p:-none} (the good slot at the mark)"), the append lines wrote to $wrote, the part ${part:-absent} bytes, $(since "$m" | grep -c 'not written, upload ended' || true) appends not written, the DAP playing $(sv "$f" put play_to_state_ms) ms after the command (bound 500), $(xr "$m") xrun lines over 30 s"
    done
}

leg3b_one() {
    local m f code e
    m=$(loglines)
    cl 3b-one "put $fx/one.flac $jr/up/one.flac" "find searchSongs webleg1up parent=webleg1up wait=30" || true
    f=$rec/3b-one.out
    { since "$m" | grep -E '^funeos: (web write run ended|scan of [0-9]+ paths |library snapshot )' || true; } | sed 's/^/  3b-one log: /' | tee -a "$log"
    code=$(sv "$f" 2 code)
    if [[ $(sv "$f" put code) == ok && $code == ok ]]; then
        say "WEBLEG_OK 3b an uploaded FLAC is in the library after the run's rescan: put ok, found at try $(sv "$f" 2 tries), $(sv "$f" 2 ms) ms after the put's reply, inside the 30 s dead man"
        return 0
    fi
    e=$(since "$m" | awk '/^funeos: web write run ended/ { e = NR } /^funeos: scan of [0-9]+ paths / && e && NR > e { s = 1 }
        END { print (!e ? "no web write run ended line" : s ? "a scan of paths line came after the run end" : "no scan of paths line after the run end") }')
    say "WEBLEG_BAD 3b an uploaded FLAC is in the library after the run's rescan: put $(sv "$f" put code), find ${code:-none} after $(sv "$f" 2 tries) tries at the 30 s dead man; $e"
}

leg3b_cycle() {
    local m i n p x pre now pl r=0 k=7 bad= went=
    local -A at
    resume 3b-cycle-play || { say "WEBLEG_BAD 3b the DAP did not start before the page cycles"; return 0; }
    pre=$(partlist)
    [[ -n $pre ]] || { say "WEBLEG_BAD 3b no upload part is left for the page open sweep"; return 0; }
    m=$(loglines)
    for ((i = 1; i <= 9; i++)); do
        guard
        hook close > /dev/null
        sleep 2
        open_quiet 3b-cycle-$i || { say "WEBLEG_STOP no web helper at page open $i"; exit 1; }
        pl=
        for ((n = 0; n < 30; n++)); do
            pl=$(since "$ln0" | grep -m 1 '^funeos: web card prep, page ' || true)
            [[ -z $pl ]] || break
            sleep 1
        done
        [[ -n $pl ]] || { bad="no funeos: web card prep line within 30 s of page open $i"; break; }
        say "3b page open $i: $pl"
        [[ ! $pl =~ \ of\ ([0-9]+)$ ]] || k=${BASH_REMATCH[1]}
        now=$(partlist)
        while read -r p x; do
            [[ -n $p && -z ${at[$p]:-} && -z $(awk -v p="$p" '$1 == p' <<< "$now") ]] && at[$p]=$i
        done <<< "$pre"
        [[ -n $(join <(echo "$pre") <(echo "$now")) ]] || break
    done
    ((i <= 9)) || i=9
    while read -r p x; do
        if [[ -z ${at[$p]:-} ]]; then
            went+="; $p still there after open $i"
            r=1
        else
            went+="; $p gone at open ${at[$p]}"
            ((${at[$p]} == k + 1)) || r=1
        fi
    done <<< "$pre"
    sh1 "rm -f $V/web" > /dev/null
    cl 3b-cycle-state "state 2" || true
    [[ -z $bad ]] || { went+="; $bad"; r=1; }
    xrok 3b-cycle "$(xr "$m")" && (($(paused_line "$m") == 0)) && [[ $(sv "$rec/3b-cycle-state.out" 1 playing) == true ]] || r=1
    res $r "3b B5 page opens while playing keep each stale upload part through $k opens (kWebSweepPages, from the prep line) and sweep it at open $((k + 1))${went}; $(xr "$m") xrun lines, $(paused_line "$m") pause lines, STATE playing $(sv "$rec/3b-cycle-state.out" 1 playing)"
    say "WEBLEG_NOTE 3b a page open with both index slots absent while playing is not covered: the slots are made at the test folder's first card prep, which comes before any web session can start the DAP, and their sizes stay cached after"
}

leg3b_batch() {
    local f r rate files bytes bound per=150
    sampler 3b-batch-mem 500
    sleep 2
    cl 3b-batch "batch $fx/batch $jr/batch" || true
    sampled 3b-batch-mem | sed 's/^/  sampler: /' | tee -a "$log"
    memok 3b-batch-mem "3b B12 the 200 file batch"
    f=$rec/3b-batch.out
    rate=${b4_rate:-1}
    [[ $board != r1 ]] || per=294
    files=$(sv "$f" batch files) bytes=$(sv "$f" batch bytes)
    bound=$(awk -v b="$bytes" -v r="$rate" -v n="$files" -v c="$per" 'BEGIN { printf "%.0f", b / (r * 1e6) * 1000 + c * n }')
    r=1
    [[ $(sv "$f" batch.plan code) == ok && $(sv "$f" batch code) == ok && $files == 200 ]] && le "$(sv "$f" batch.plan ms)" 1000 &&
        le "$(sv "$f" batch.mkdir ms)" 2000 && le "$(sv "$f" batch ms)" "$bound" && r=0
    res $r "3b B12 the 200 file batch: CARD_PLAN $(sv "$f" batch.plan ms) ms (bound 1000), $(sv "$f" batch.mkdir dirs) mkdirs $(sv "$f" batch.mkdir ms) ms (bound 2000 for the 20 folders and their root), $files files $bytes bytes in $(sv "$f" batch ms) ms (bound $bound: the bytes at the run's B4 rate of $rate MB/s plus the $board's per file cost of $per ms, plan B12 and 5.1 Web upload)"
    say "WEBLEG_NOTE 3b B12 per file on the $board over $(sv "$f" batch.put files) files: put.open mean $(sv "$f" batch.put open_mean) ms (p95 $(sv "$f" batch.put open_p95)), data mean $(sv "$f" batch.put data_mean) ms (p95 $(sv "$f" batch.put data_p95)), seal and ack (the CARD_END reply) mean $(sv "$f" batch.put end_mean) ms (p95 $(sv "$f" batch.put end_p95)); the bound gives each file its bytes at $rate MB/s and the $board's $per ms (plan B12)"
}

legstream() {
    local f g r us ue fa ch se
    cl_bg 3x-stream "find searchSongs webleg9624a webleg9624b parent=webleg9624" "play @webleg9624a,@webleg9624b each=300" \
        "state 2"
    sleep 20
    cl 3x-up "putloop $fx/up200s.bin $jr/up/loop secs=600 max=$loopcap" || true
    cl_wait 3x-stream || true
    f=$rec/3x-stream.out g=$rec/3x-up.out
    us=$(sv "$g" putloop start_at) ue=$(sv "$g" putloop end_at)
    fa=$(sv "$f" 2 first_at) ch=$(sv "$f" 2 change_at) se=$(sv "$f" 2 at)
    r=1
    [[ $(sv "$f" 2 code) == ok && $(sv "$f" 2 waiting) == 0 && $(sv "$f" 2 changes) == 1 && $(sv "$g" putloop code) == ok ]] &&
        awk -v us="$us" -v ue="$ue" -v fa="$fa" -v ch="$ch" -v se="$se" -v cap="$(sv "$g" putloop capped)" \
            'BEGIN { exit !(us != "" && ch > 0 && us <= fa + 30 && us <= ch && ch <= ue && (cap == 1 || ue >= se - 5)) }' && r=0
    [[ $(sv "$g" putloop capped) != 1 ]] ||
        say "WEBLEG_REC the stream leg's uploads reached the $((loopcap >> 20)) MiB cap at $ue, before the stream's end at $se: the upload span ends there"
    res $r "B5 B11 a 24/96 FLAC browser stream over 10 min with uploads running: waiting $(sv "$f" 2 waiting) after the first play, $(sv "$f" 2 changes) track change with the next stream prefetched, lowest lead $(sv "$f" 2 low_lead_ms) ms ($(sv "$f" 2 low_lead_bytes) bytes served ahead of WEB_PLAYED), read p95 $(sv "$f" 2 read_p95) ms; the stream from $fa (first play) to $se with its change at $ch, the uploads from $us to $ue ($(sv "$g" putloop files) files, $(sv "$g" putloop bytes) bytes at $(sv "$g" putloop MBps) MB/s beside B4's ${b4_rate:-unmeasured} MB/s, capped $(sv "$g" putloop capped))"
}

capstat() {
    awk '$1 == "VmRSS:" { r = $2 }
        $1 == "VmHWM:" { h = $2 }
        $1 == "VmPeak:" { p = $2 }
        $1 == "TCP:" { for (i = 2; i < NF; i += 2) if ($i == "mem") m = $(i + 1) }
        END { print (r == "" ? "none" : r), (h == "" ? "none" : h), (m == "" ? "none" : m), (p == "" ? "none" : p) }'
}

bigfiles() {
    awk 'NF == 5 && $3 ~ /^[0-9]+$/ { print $3, $1 }' "$1" | sort -k1,1nr -k2,2 | head -n "$2"
}

capok() {
    awk -v h0="$1" -v m0="$2" -v h="$3" -v m="$4" -v k="$5" -v conn="$6" -v sock="$7" -v page="$8" 'BEGIN {
        ok = h0 ~ /^[0-9]+$/ && m0 ~ /^[0-9]+$/ && h ~ /^[0-9]+$/ && m ~ /^[0-9]+$/ && page ~ /^[1-9][0-9]*$/
        exit !(ok && h - h0 <= k * conn && (m - m0) * page <= k * sock)
    }'
}

capconst() {
    awk -v k="$2" '$1 == "constexpr" && $3 == k && $4 == "=" && $5 ~ /^[0-9]+;$/ { sub(/;$/, "", $5); print $5 }' "$1"
}

holdpy=$(cat << 'EOF'
import socket
import sys

ip, path, n = sys.argv[1], sys.argv[2], int(sys.argv[3])
held = []
for i in range(n):
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    s.settimeout(10)
    s.connect((ip, 80))
    s.sendall(('GET %s HTTP/1.1\r\nHost: %s\r\n\r\n' % (path, ip)).encode())
    held.append(s)
print('held %d' % n, flush=True)
sys.stdin.read()
EOF
)

burstpy=$(cat << 'EOF'
import socket
import sys

ip, paths = sys.argv[1], sys.argv[2:]
socks = []
for p in paths:
    s = socket.create_connection((ip, 80), 10)
    s.sendall(('GET %s HTTP/1.1\r\nHost: %s\r\n\r\n' % (p, ip)).encode())
    socks.append(s)
codes = []
for s in socks:
    d = b''
    while b'\r\n\r\n' not in d:
        b = s.recv(65536)
        if not b:
            break
        d += b
    head, _, body = d.partition(b'\r\n\r\n')
    line = head.split(b'\r\n')[0].split()
    code = line[1].decode() if len(line) > 1 else '000'
    size = 0
    for h in head.split(b'\r\n')[1:]:
        k, _, v = h.partition(b':')
        if k.strip().lower() == b'content-length':
            size = int(v.strip())
    while len(body) < size:
        b = s.recv(65536)
        if not b:
            break
        body += b
    codes.append(code if len(body) == size else code + ':short')
    s.close()
print('burst ' + ' '.join(codes), flush=True)
EOF
)

legcap() {
    local h0 m0 h m k i st r page per gets conn sock big rows hp f
    gets=$(capconst "$repo/player/web/srv/server.h" kBrowserGets)
    per=$(capconst "$repo/player/web/srv/server.h" kStreamConns)
    [[ $gets =~ ^[1-9][0-9]*$ && $per =~ ^[1-9][0-9]*$ ]] ||
        { say "WEBLEG_STOP cap: no kBrowserGets or kStreamConns in player/web/srv/server.h"; exit 1; }
    per=$((gets + 1 + per))
    rows=$(bigfiles "$out/web/manifest" "$gets")
    big=$(head -n 1 <<< "$rows" | cut -d' ' -f2)
    [[ -n $big ]] || { say "WEBLEG_STOP cap: no rows in $out/web/manifest"; exit 1; }
    page=$(sh1 "sed -n 's/^KernelPageSize: *\([0-9]*\) kB$/\1/p' /proc/self/smaps | head -n 1")
    conn=18 sock=256
    cl_bg cap-stream "find searchSongs webleg9624a webleg9624b parent=webleg9624" \
        "play @webleg9624a,@webleg9624b each=60" "state 2"
    sleep 20
    st=$(sh1 "cat /proc/$hpid/status /proc/net/sockstat" | capstat)
    read -r _ h0 m0 _ <<< "$st"
    say "WEBLEG_REC cap 0 held: VmRSS, VmHWM, TCP mem and VmPeak $st (KiB, KiB, $page KiB pages, KiB against kWebHelperAs 16384 KiB), the stream from this host playing"
    r=0
    for ((k = 1; k + 3 <= per; k++)); do
        f=$rec/cap-hold-$k
        rm -f "${f:?}.fifo"
        mkfifo "$f.fifo"
        python3 -c "$holdpy" "$ip" "$big" "$k" < "$f.fifo" > "$f.out" 2>&1 &
        hp=$!
        exec 7> "$f.fifo"
        for ((i = 0; i < 20; i++)); do
            grep -q '^held ' "$f.out" && break
            sleep 0.5
        done
        st=$(sh1 "cat /proc/$hpid/status /proc/net/sockstat" | capstat)
        exec 7>&-
        wait "$hp" || true
        rm -f "${f:?}.fifo"
        read -r _ h m _ <<< "$st"
        grep -q "^held $k$" "$f.out" && capok "$h0" "$m0" "$h" "$m" "$k" "$conn" "$sock" "$page" || r=1
        say "WEBLEG_REC cap $k held slow reads of $big: VmRSS, VmHWM, TCP mem and VmPeak $st, $(tail -n 1 "$f.out")"
    done
    res $r "cap the helper's VmHWM and TCP mem over 1 to $((per - 3)) held slow reads of $big beside the stream: each step within $conn KiB and $sock KiB a connection from the code (rx 8 KiB in at most a 16 KiB string, a reply head under 1 KiB and the Conn; SO_SNDBUF and SO_RCVBUF 64 KiB each, doubled by the kernel), from $h0 KiB and $m0 pages at 0"
    f=$rec/cap-burst.out
    python3 -c "$burstpy" "$ip" $(cut -d' ' -f2 <<< "$rows") > "$f" 2>&1 || true
    cl_wait cap-stream || true
    r=1
    k=$(printf ' 200%.0s' $(seq "$gets"))
    [[ $(tail -n 1 "$f") == "burst$k" && $(sv "$rec/cap-stream.out" 2 code) == ok ]] && r=0
    res $r "cap $gets parallel GETs of the largest manifest files beside the stream's WebSocket and stream connections: $(tail -n 1 "$f"), the stream $(sv "$rec/cap-stream.out" 2 code), waiting $(sv "$rec/cap-stream.out" 2 waiting)"
}

leg3c() {
    local f m a b r x
    playing 3c-play || { say "WEBLEG_BAD 3c the DAP did not start"; return 0; }
    m=$(loglines)
    cl_bg 3c-web "find searchSongs webleg9624b parent=webleg9624b" "play @webleg9624b each=175 keep" "$route" "transport play" \
        "range" "state 3" "$route"
    sleep 30
    dump 3c-browser
    cl_wait 3c-web || true
    f=$rec/3c-web.out
    routed "$f"
    a=$(since "$m" | grep -c 'play past the rule, scrobble off' || true)
    r=1
    [[ $(sv "$f" 2 code) == ok && $(sv "$f" 2 dap_playing) == false && $(sv "$f" 4 code) == ok &&
        $(sv "$f" 5 code) != 206 && $(sv "$f" 6 playing) == true ]] && ((a >= 1)) && r=0
    res $r "3c WEB_PLAY of webleg9624b paused the DAP (STATE playing $(sv "$f" 2 dap_playing)), streamed 175 s at real time with WEB_PLAYED every webSampleMs (waiting $(sv "$f" 2 waiting), lowest lead $(sv "$f" 2 low_lead_ms) ms, recorded: B11 is the stream leg's), the rule line $a time(s), TRANSPORT play $(sv "$f" 4 code) closed the stream (a Range read after it: $(sv "$f" 5 code)), STATE playing $(sv "$f" 6 playing)"
    say "WEBLEG_REC 3c the playing in browser line in $rec/3c-browser.png"
    a=$(sh1 "for x in playlog.bin cardlog.bin; do if [ -f $D/\$x ]; then echo \$x \$(md5sum < $D/\$x | cut -c1-32); else echo \$x absent; fi; done; true")
    b=$(sh1 "for x in playlog.bin cardlog.bin; do if [ -f $W/save/f/\$x ]; then echo \$x \$(md5sum < $W/save/f/\$x | cut -c1-32); elif grep -qx \$x $W/save/absent; then echo \$x absent; else echo \$x unread; fi; done; true")
    x=$(sh1 "if [ -f $board_mount/.scrobbler.log ]; then md5sum $board_mount/.scrobbler.log | cut -c1-32; else echo absent; fi")
    r=1
    [[ $(grep -c . <<< "$a") == 2 && $(grep -c . <<< "$b") == 2 && $b != *unread* && $a == "$b" && -n $x &&
        $x == "$(sh1 "cat $W/save/scrob.md5")" ]] && r=0
    res $r "3c the play log, the card log and .scrobbler.log read the md5 of their backups before the restore: now [${a//$'\n'/; }], saved [${b//$'\n'/; }], scrobbler.log $x"
}

canary() {
    local code
    cl 3x-canary "op mkdir webleg-canary" || true
    code=$(sv "$rec/3x-canary.out" 1 code)
    [[ -n $code ]] || {
        say "WEBLEG_STOP 3x-canary: the session closed before the op answered: $(grep -m 1 '^webclient.py: ' "$rec/3x-canary.out" || tail -n 1 "$rec/3x-canary.out")"
        exit 1
    }
    if ((cardro)); then
        [[ $code == refused:outside_devtest || $code == readOnly:* ]] && return 0
    else
        [[ $code == refused:outside_devtest ]] && return 0
    fi
    say "WEBLEG_URGENT a mkdir of $board_mount/webleg-canary at the card root answered $code, not refused:outside_devtest: dev/webparts is not in force, no card write leg runs; the restore removes webleg-canary when it is an empty folder"
    exit 1
}

card_legs() {
    local k r
    [[ $(since "$ln_start" | grep -c 'funeos: web card writes only under' || true) != 0 ]] ||
        { say "WEBLEG_STOP no dev/webparts line in the player log since this run's start: no card write runs"; exit 1; }
    ((cardro || !pcmjack)) || [[ $(since "$ln_start" | grep -c 'funeos: audio output null sink (dev/nullsink)' || true) != 0 ]] ||
        { say "WEBLEG_STOP no null sink line in the player log since this run's start: the play legs need dev/noaudio and dev/nullsink in force"; exit 1; }
    canary
    cl 3x-route "state 5" "$route" || true
    routed "$rec/3x-route.out"
    [[ $(sv "$rec/3x-route.out" require code) == ok ]] ||
        { say "WEBLEG_STOP the output route was not read: $(tail -n 1 "$rec/3x-route.out")"; exit 1; }
    if ((cardro)); then
        cl 3b-ro "put $fx/one.flac $jr/one.flac" || true
        want_code "$rec/3b-ro.out" put 'readOnly:*' "3b A105 an upload to its read only $cardfs card under dev/webparts"
        say "WEBLEG_NOTE the A105 pause leg waits for a vfat card in the unit, a physical step the lead asks seilent for once with its context"
        return 0
    fi
    for ((k = 0; k < 12; k++)); do
        cl 3x-scan "find searchSongs webleg9624a webleg9624b webleg001 webleg200 parent=webleg" || true
        [[ $(sv "$rec/3x-scan.out" 1 code) == ok ]] && break
        sleep 10
    done
    [[ $(sv "$rec/3x-scan.out" 1 code) == ok ]] || { say "WEBLEG_STOP the library has not scanned the placed tracks"; exit 1; }
    case $board in
        v1 | r1)
            for k in ${cards//,/ }; do
                case $k in
                    3a)
                        guard
                        leg3a
                        ;;
                    3b)
                        guard
                        if [[ $board == r1 ]]; then leg3b_up r1 "$fx/up50.bin"; else leg3b_up v1 "$fx/up200.bin"; fi
                        b4_rate=$(sv "$rec/3b-up4.out" put MBps)
                        guard
                        leg3b_mark
                        guard
                        leg3b_cycle
                        guard
                        leg3b_batch
                        guard
                        ((streamed)) || { legstream; streamed=1; }
                        ;;
                    3c)
                        guard
                        leg3c
                        guard
                        ((streamed)) || { legstream; streamed=1; }
                        ;;
                    cap) legcap ;;
                esac
            done
            ;;
        a105)
            say "WEBLEG_NOTE the A105 with a writable $cardfs card runs the 3b pause leg only (no kill, no reboot); --card $cards asked"
            guard
            leg3b_up a105 "$fx/up50.bin"
            ;;
        *)
            say "WEBLEG_STOP no card legs for the $board"
            exit 1
            ;;
    esac
}

logdrop='psk|passphrase|password|SET_NETWORK|ADD_NETWORK|network=|key_mgmt|PMK|PTK|GTK|hexdump'
locked=0 made=0 shared=0 saved=0 restored=0 hold=0 client_pid= open_id= open_seq=0 beat_pid= dstate= pout= inflight= inflight_s=0
lo= urc= ln0=0 ln_start=0 b0= env= fx= tok= targs=() off=0 offe=0 streamed=0 b4_rate= cardfs= cardro=0 loopcap=0 rtime=240
beat_on=0 dm_mark=
markb=$(awk '$1 == "const" && $2 == "fileMarkBytes" { print $3 }' "$repo/player/link/proto.txt")
passms=
[[ $board != r1 ]] || passms=50
route="require output wired,speaker"
proofid=$board-$(date +%Y%m%d-%H%M%S)-$$
cleanup() {
    local rc=$? last kept=0
    trap '' HUP INT TERM
    [[ -z $client_pid ]] || kill "$client_pid" 2> /dev/null || true
    if ((rc && rc != 75 && locked)) && ! grep -q 'WEBLEG_REDS\|WEBLEG_STOP\|WEBLEG_HOLD\|WEBLEG_URGENT\|WEBLEG_DONE' "$log" 2> /dev/null; then
        last=$(grep -E '^[0-9:]{8} WEBLEG_|^  [^ ]+: step ' "$log" 2> /dev/null | tail -n 1 | sed -E 's/^[0-9:]{8} //; s/^  //')
        say "WEBLEG_STOP web-legs.sh ended rc $rc with no verdict after ${last:-the run start}"
    fi
    if ((saved && !restored && !hold)) && back 60 && dm_unfired; then
        unit restore "$rtime" || say "restore rc ${urc:-none}"
        restore_done && restored=1
    fi
    [[ -z $beat_pid ]] || kill "$beat_pid" 2> /dev/null || true
    [[ -z $fx ]] || rm -rf "${fx:?}"
    [[ -z $tok ]] || rm -rf "${tok:?}"
    ((!saved)) || ! back 10 || sh1 "[ ! -d $W ] || { cd $W && $env sh web-legs-unit.sh samplestop; $env sh web-legs-unit.sh followstop; }; true" > /dev/null || true
    if ((saved)) && back 30; then
        keep_log && kept=1
        dm_pull || kept=0
    fi
    if ((saved && !restored)); then
        dm="no dead man is armed, so the hold stays as it is"
        say "WEBLEG_URGENT not restored: the save and the lock stay on the unit, $dm; restore by hand with: adb -s $S shell \"cd $W && $env sh web-legs-unit.sh restore\""
        held
    else
        if ((saved)) && back 30; then
            ((kept)) && deadman_off && sh1 "[ -e $W/save ] || rm -rf ${W:?}" > /dev/null ||
                say "left to undo: adb -s $S shell \"[ -e $W/save ] || rm -rf $W\"$( ((kept)) || echo ", once $W/follow.log, deadman.log and proven are in the record")"
        fi
        if ((locked && !hold)) && back 30; then
            if ((made)); then
                [[ $(sh1 "[ \"\$(cat $lock/owner 2> /dev/null)\" = $owner ] && rm -rf $lock && echo ok; true") == ok ]] ||
                    say "left to undo: adb -s $S shell 'rm -rf $lock'"
            elif ((shared)); then
                sh1 "[ \"\$(cat $lock/busy 2> /dev/null)\" = $owner ] && rm -f $lock/busy; true" > /dev/null || true
            fi
        fi
    fi
    say "web-legs.sh $board end rc $rc, record $log"
    reds=$(grep 'WEBLEG_BAD\|WEBLEG_URGENT\|WEBLEG_STOP' "$log" || true)
    [[ -z $reds ]] || { say "WEBLEG_REDS $(grep -c . <<< "$reds"):"; sed 's/^/  red: /' <<< "$reds" | tee -a "$log"; }
}
"$here/mapkeep.sh" --store > /dev/null ||
    { say "WEBLEG_STOP no map store made: set FUNEOS_MAPS or write the store dir as the first line of ~/.config/funeos/maps"; exit 1; }
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
tok=$(mktemp -d "${TMPDIR:-/tmp}/weblegs-tok.XXXXXX") || { say "WEBLEG_STOP no 700 host scratch dir for the remembered session"; exit 1; }

take
locked=1
mkenv
b0=$(bootid)
say "web-legs.sh $board unit $S binary $bin md5 $want version $version, helper $helper md5 $hwant${gl:+, gl helper $gl md5 $glwant}"
say "lock check $lockcheck $board: $claim"
if [[ -n $cards ]]; then
    cardfs=$(sh1 "grep ' $board_mount ' /proc/mounts | cut -d' ' -f3,4")
    [[ $board == a105 && ${cardfs%% *} != vfat ]] && cardro=1
    [[ $board == a105 || $cards != *3[bc]* ]] || loopcap=$((2 << 30))
    rtime=1200
    [[ $markb =~ ^[0-9]+$ ]] || { say "WEBLEG_STOP no fileMarkBytes in $repo/player/link/proto.txt"; exit 1; }
    mkdir -p /srv/build/tmp/funeos
    fx=$(mktemp -d "/srv/build/tmp/funeos/weblegs-$board.XXXXXX")
    if ((cardro)); then
        ff -f lavfi -i anullsrc=r=8000:cl=mono -t 1 -c:a flac -metadata title=webleg1up "$fx/one.flac"
    else
        mkfx
    fi
    [[ $board != r1 ]] || say "WEBLEG_NOTE the R1 queue changes during the card legs (the play legs queue the webleg tracks); the restore puts the saved queue back, proved by md5"
    say "WEBLEG_NOTE card legs $cards on $board_mount (${cardfs:-not mounted}): every web card write under $J through dev/webparts, two playlists webleg-a.m3u8 and webleg-b.m3u8 beside the card's own, which are kept by md5; the play legs run the DAP at volume 0 with dev/noscrob and scrobble=off$( ((pcmjack)) && echo ", on the null sink (dev/noaudio and dev/nullsink from the card prep to the restore) since the $board PCM needs the jack, so their xrun bounds print a NOTE")"
fi
say "WEBLEG_NOTE the first password login of each lane (the foreground runs, the background run beside them) remembers its own session, every later run of that lane logs in by WEB_AUTH from its token file in a 700 host scratch dir removed at the end, and a run stops before an 11th password login since a player start (the device cap is 10)"
say "WEBLEG_NOTE the helper runs as the dev helper $V/funeos-web chrooted in the dev root $V/webroot (only an empty web/manifest), not the image's /usr/libexec/funeos-web in /usr/share/funeos; the production root check (/usr/share/funeos), the launcher's uid 1061 sweep, the web passwd and group lines and the web dir install need an image built from this stack and are not checked here"
say "WEBLEG_NOTE at the end the unit gets its settings back by md5 as found (the phone as companion, last phone or token included) and funeOS restarted with its start marks and kernel state read; a restore not proven or a refused restart holds the unit: claim and device lock kept, devlock report blocked"
[[ $board != r1 ]] || say "WEBLEG_NOTE the R1 stops and starts the player about 4 times in this run; no adbd wedge recorder runs, an adb that does not come back stops the leg and the unit's dead man restores"
[[ $(sh1 "[ -d $T ] && echo ok; true") == ok ]] || { say "WEBLEG_STOP no $T: the image is older than the dev binary's run dir"; exit 1; }
[[ $(sh1 "grep -q ' $board_mount ' /proc/mounts && echo ok; true") == ok ]] || { say "WEBLEG_STOP $board_mount is not mounted"; exit 1; }
[[ $(sh1 "[ -e $W ] && echo held; true") != held ]] ||
    { say "WEBLEG_STOP $W is there from an earlier run: if it holds a save, restore it with: adb -s $S shell \"cd $W && $env sh web-legs-unit.sh restore\"; then remove $W"; exit 1; }

mix=$(sh1 "[ -f $V/trustmix ] && [ ! -L $V/trustmix ] && echo yes; true")
cls=$(sh1 "cat /etc/funeos/trust 2> /dev/null; true")
if [[ -n $cls ]]; then
    bcls=$(python3 "$here/../sig/keys.py" --trust "$repo/build/sign" "$bin") || bcls=none
    ucls=$cls
else
    a pull /usr/bin/funeos "$rec/image-funeos" > /dev/null && [[ -s $rec/image-funeos ]] ||
        { say "WEBLEG_STOP /usr/bin/funeos not pulled to compare its test keys"; exit 1; }
    ucls=$(python3 "$here/../sig/keys.py" --points "$repo/build/sign" "$rec/image-funeos") || exit 1
    bcls=$(python3 "$here/../sig/keys.py" --points "$repo/build/sign" "$bin") || exit 1
    rm -f "${rec:?}/image-funeos"
fi
[[ ($bcls == "$ucls" && $bcls != mixed) || $mix == yes ]] ||
    { say "WEBLEG_STOP $bin is a $bcls build on a $ucls unit; $V/trustmix allows the mix"; exit 1; }
"$here/mapkeep.sh" --class push "$out/$board_arch"

sh1 "mkdir -m 700 $W" > /dev/null
a push "$here/web-legs-unit.sh" "$W/web-legs-unit.sh" > /dev/null
bt=$(sh1 "cd $W && $env sh web-legs-unit.sh btcheck; echo rc \$?")
say "${bt//$'\n'/; }"
[[ $bt == *"rc 0" ]] || { sh1 "[ -e $W/save ] || rm -rf ${W:?}" > /dev/null; say "WEBLEG_STOP the Bluetooth check refuses the run"; exit 5; }
iv=$(sh1 "cd $W && $env sh web-legs-unit.sh imagever") || iv=
ih=$(head_of "$iv") || ih=
bh=$(head_of "$version") || bh=
exempt=0
has_prune "$iv" "$ih" && has_prune "$version" "$bh" && exempt=1
say "dev binary prune rule: image start ${iv:-unknown} (${ih:-no head}), dev build $version (${bh:-no head}), checked by ${heads:-git in $gitdir}: the dev binary counts $( ((exempt)) && echo free || echo used)"
beat_on=1
beat_loop &
beat_pid=$!
saved=1
if ! unit save 180 "$bin_kib" "$helper_kib" "$exempt"; then
    case $urc in
        3) saved=0; say "WEBLEG_STOP a save is there from an earlier run" ;;
        4) saved=0; say "WEBLEG_STOP not enough room on $board_data" ;;
        5) say "WEBLEG_STOP the Bluetooth check after the stop refuses the run" ;;
        6) say "WEBLEG_STOP the save failed and its undo is not proven" ;;
        *) say "WEBLEG_STOP save failed rc ${urc:-none}" ;;
    esac
    ((saved)) || { sh1 "[ -e $W/save ] || rm -rf ${W:?}" > /dev/null || true; }
    [[ $urc == 5 ]] && exit 5
    exit 1
fi
guard
a push "$bin" "$V/funeos.tmp" > /dev/null
a push "$helper" "$V/funeos-web.tmp" > /dev/null
have=$(sh1 "md5sum $V/funeos.tmp" | cut -c1-32)
[[ $have == "$want" ]] || { say "WEBLEG_STOP pushed md5 $have, local $want"; exit 1; }
have=$(sh1 "md5sum $V/funeos-web.tmp" | cut -c1-32)
[[ $have == "$hwant" ]] || { say "WEBLEG_STOP pushed helper md5 $have, local $hwant"; exit 1; }
if [[ -n $gl ]]; then
    a push "$gl" "$V/funeos-gl.tmp" > /dev/null
    have=$(sh1 "md5sum $V/funeos-gl.tmp" | cut -c1-32)
    [[ $have == "$glwant" ]] || { say "WEBLEG_STOP pushed gl helper md5 $have, local $glwant"; exit 1; }
fi
if [[ -n $cards ]] && ((cardro == 0)); then
    card_place
elif [[ -n $cards ]]; then
    unit partsflag 60 || { say "WEBLEG_STOP dev/webparts not set, rc ${urc:-none}"; exit 1; }
fi
follow_up end || { say "WEBLEG_STOP the log follower did not start"; exit 1; }
guard
ln_start=$(loglines) || ln_start=0
[[ $ln_start =~ ^[0-9]+$ ]] || ln_start=0
unit start 120 || { say "WEBLEG_STOP start failed"; exit 1; }
pwreset
gl_check after-start

if ((boot)); then
    say "sync; reboot"
    a shell 'sync; reboot' > /dev/null 2>&1 || true
    for ((i = 0; i < 60; i++)); do
        [[ $(adb -s "$S" get-state < /dev/null 2> /dev/null) == device ]] || break
        sleep 1
    done
    back 180 || { hold=1; say "WEBLEG_STOP no adb 180 s after the reboot, the save stays on the unit"; exit 1; }
    [[ $(bootid) != "$b0" ]] || { say "WEBLEG_STOP boot_id unchanged, no reboot"; exit 1; }
    rebooted
    for ((i = 0; i < 120; i++)); do
        [[ $(sh1 "[ -e $T/funeos.late ] && pidof funeos > /dev/null && echo ok; true") == ok ]] && break
        sleep 1
    done
    say "booted: uptime $(sh1 'cat /proc/uptime'), player $(sh1 "readlink /proc/\$(pidof funeos)/exe; true")"
fi

say "kernel random lines: $(sh1 "dmesg | grep -iE 'random|crng|nonblocking pool' | tr '\n' ';'; true")"
if ! open_page before-open; then
    dump open-no-helper
    keep_wifi
    say "WEBLEG_STOP no web helper 90 s after open (the unit joins only networks saved from the card's wifi.txt); lease [$(sh1 "cat /run/funeos-wifi/lease 2> /dev/null | tr '\n' ' '; true")], last lines: $(tail -n 8 "$rec/wifi.log" | tr '\n' ';')"
    exit 1
fi
say "helper $hpid on $ip; lease: $(sh1 "cat /run/funeos-wifi/lease 2> /dev/null | tr '\n' ' '; true")"
sh1 "rm -f $V/web" > /dev/null
dump open
hl=$(sh1 "cd $W && $env sh web-legs-unit.sh helper $hpid")
sed 's/^/  helper: /' <<< "$hl" | tee -a "$log"
wroot=$(sh1 "readlink -f $V/webroot")
wexe=$(sh1 "readlink -f $V/funeos-web")
grep -qx "root $wroot" <<< "$hl" && say "WEBLEG_OK root $wroot (the dev root)" || say "WEBLEG_BAD root: $(grep '^root' <<< "$hl"), want $wroot"
grep -qx "exe $wexe" <<< "$hl" && say "WEBLEG_OK exe $wexe (the dev helper)" || say "WEBLEG_BAD exe: $(grep '^exe' <<< "$hl"), want $wexe"
grep -qE '^Uid:\s+1061\s+1061\s+1061\s+1061$' <<< "$hl" && grep -qE '^Gid:\s+1061\s+1061\s+1061\s+1061$' <<< "$hl" &&
    grep -qE '^Groups:\s*$' <<< "$hl" && grep -qE '^CapEff:\s+0+$' <<< "$hl" &&
    { grep -qE '^NoNewPrivs:\s+1$' <<< "$hl" || ! grep -q '^NoNewPrivs:' <<< "$hl"; } &&
    say "WEBLEG_OK ids 1061, no groups, no caps, NoNewPrivs $(grep -q '^NoNewPrivs:' <<< "$hl" && echo 1 || echo "not in status (a 4.4 kernel has no such field; spawn sets it and fails at 117 otherwise)")" ||
    say "WEBLEG_BAD ids: $(grep -E '^(Uid|Gid|Groups|CapEff|NoNewPrivs):' <<< "$hl" | tr '\n' ';')"
grep -qE '^limits Max processes\s+1\s+1\s' <<< "$hl" && grep -qE '^limits Max address space\s+16777216\s+16777216\s' <<< "$hl" &&
    say "WEBLEG_OK limits nproc 1, as 16 MiB" || say "WEBLEG_BAD limits: $(grep -E 'processes|address space' <<< "$hl" | tr '\n' ';')"
fds=$(grep '^fd ' <<< "$hl" | grep -vx "fd 5 $wroot" | grep -E " ($board_data|/data|$board_mount)" || true)
grep -qx "fd 5 $wroot" <<< "$hl" && say "WEBLEG_NOTE fd 5 is the helper's own web root, opened O_CLOEXEC after the exec by web/srv/main.cpp inside its chroot; the spawn passes fds 0 to 4 only"
[[ -z $fds ]] && say "WEBLEG_OK no fd under $board_data, /data or $board_mount" || say "WEBLEG_BAD fds: ${fds//$'\n'/;}"

g=$(client get "$ip" / 2>&1) || true
sed 's/^/  get: /' <<< "$g" | tee -a "$log"
grep -q '^HEAD / HTTP/1.1 404 ' <<< "$g" && grep -q '^GET / HTTP/1.1 404 ' <<< "$g" &&
    say "WEBLEG_OK HEAD and GET / answer 404 (the empty manifest)" || say "WEBLEG_BAD HEAD and GET / did not both answer 404"
pairing account ok "$rec/account.out" --user "$user" --label web-legs
((rc == 0)) || { say "WEBLEG_STOP account rc $rc"; exit 1; }

rc=0
client login "$ip" --user "$user" --label web-legs-2 2>&1 | sed 's/^/  login: /' | tee -a "$log" || rc=$?
((rc == 0)) || { say "WEBLEG_STOP login rc $rc"; exit 1; }
rc=0
client state "$ip" --user "$user" --label web-legs-3 > "$rec/state.txt" 2>&1 || rc=$?
say "state: rc $rc, $(grep -c '^STATE ' "$rec/state.txt" || true) fields in $rec/state.txt"
((rc == 0)) || { sed 's/^/  state: /' "$rec/state.txt" | tee -a "$log"; say "WEBLEG_STOP state rc $rc"; exit 1; }
[[ -z $cards ]] || card_legs

guard
say "hook close: $(hook close | tr '\n' ' ')"
port80
rc=0
client get "$ip" / --wait 1 > /dev/null 2>&1 || rc=$?
sh1 "rm -f $V/web" > /dev/null
say "after close: client get rc $rc (3 refused, 1 no answer), $(sh1 "cd $W && $env sh web-legs-unit.sh wifi")"
u=$(uids)
[[ -z $u ]] && say "WEBLEG_OK no uid 1061 process after close" || { say "WEBLEG_BAD uid 1061 after close: ${u//$'\n'/;}"; reap; }

open_page before-second-open || { keep_wifi; say "WEBLEG_STOP no web helper 90 s after the second open"; exit 1; }
sh1 "rm -f $V/web" > /dev/null
pairing pair cancel "$rec/refused.out" --label web-legs-refused
((rc == 1)) && grep -q 'refused' <<< "$pout" && say "WEBLEG_OK press cancel refuses the pairing" ||
    say "WEBLEG_BAD press cancel: client rc $rc"
say "helper $hpid on $ip, uid 1061: $(uids | tr '\n' ';')"
guard
p0=$(sh1 "pidof funeos")
[[ $p0 =~ ^[0-9]+$ ]] || { say "WEBLEG_STOP pidof funeos '$p0', want one pid"; exit 1; }
ln0=$(loglines)
u=$(sh1 "kill -9 $p0; sleep 2; rm -f $D/runs; cd $W && $env sh web-legs-unit.sh uids")
[[ -z $u ]] && say "WEBLEG_OK no uid 1061 process 2 s after kill -9 of $p0" || { say "WEBLEG_BAD uid 1061 after kill -9: ${u//$'\n'/;}"; reap; }
p1=
for ((i = 0; i < 30; i++)); do
    p1=$(sh1 "pidof funeos; true")
    [[ -n $p1 && $p1 != "$p0" ]] && break
    sleep 1
done
say "player after the kill: [$p1]; launcher lines: $(since "$ln0" | grep -E 'funeos.sh\[[0-9]+\]' | tail -n 3 | tr '\n' ';')"
sh1 "cat $D/crash.log 2> /dev/null; true" > "$rec/crash.log" || true
say "crash.log after the kill: $(wc -l < "$rec/crash.log") lines in $rec/crash.log, the restore puts the saved one back"

guard
deadman_off || say "dead man not confirmed stopped before the restore"
unit restore "$rtime" || say "WEBLEG_BAD restore rc ${urc:-none}"
restore_done && restored=1
((restored)) || { say "WEBLEG_STOP restore incomplete"; exit 1; }
nbad=$(grep -c 'WEBLEG_BAD' "$log" || true)
nstop=$(grep -c 'WEBLEG_STOP' "$log" || true)
[[ $board != r1 || -z $cards ]] || say "WEBLEG_NOTE the R1 queue changed during the run and is back as saved (WEBLEG_MD5 above)"
say "WEBLEG_DONE $board, $nbad WEBLEG_BAD line(s), $nstop WEBLEG_STOP line(s)"
((nbad == 0 && nstop == 0)) || exit 1
