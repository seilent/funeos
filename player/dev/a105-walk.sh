#!/bin/sh
W=${WALK_DIR:-/data/local/tmp/funeos-walk}
D=/data/funeos
V=$D/dev
T=/tmp/funeos
G=$T/funeos.log
I=/etc/init.d/S92_03_start_music_player
O=${WALK_OWNER:-a105-walk}
LT=${WALK_LENT:-${FUNEOS_DEVLOCK_LENT:-}}
S=$W/save
R=$W/run
C=/mnt/sd_0/.funeos
B=${WALK_BIN:-}
GL=${WALK_GL:-}
HB=${WALK_BINMD5:-}
HG=${WALK_GLMD5:-}
BADC=${WALK_BADC:-$W-badcopy}
BR=/data/local/tmp/a105-walk-badc.rec
SIM=${WALK_SIM:-100}
K=${WALK_KEYS:-1}
RT=${WALK_ROUTE:-walk}
DP=${WALK_DEPTH2:-0}
PL=${WALK_PLAY:-null}
RP=${WALK_REPS:-1}
UP=${WALK_UPPROBE:-0}
KS=${WALK_KILLSIG:-9}
DU=${WALK_DUMP:-1}
AV=${WALK_ALBCOL:-1}
AL=${WALK_ALBLETTER:-a}
AS=${WALK_ALBSKIP:-0}
AT=${WALK_ALBTRY:-30}
BF=${WALK_BOOK:-}
BC=${WALK_BOOK_TRACKS:-}
BF2=${WALK_BOOK2:-}
BC2=${WALK_BOOK2_TRACKS:-}
ME=$0
FL="noaudio nullsink log frames stepclock motiondump gpusim nogpu depth2 upprobe saverorder noscrob"
BI=/proc/sys/kernel/random/boot_id
CH=/sys/class/power_supply/bq25898-charger/online
LK=/tmp/funeos-devlock
GID=1030
GR=/etc/group
UB=/usr/bin/funeos
WK=${WALK_KEEPS:-}
KC="5865862689db7ec206700d81c269c781b44feed5:50d1b1fae7a3d27fd884e70efb45f719595c52d7:e88ab8b40ad9da92e1b49a8dd5c0026ef327e501 ef70724edb4954a4653ae0203bee7862ecd3c66c:b7503b376ed742d622809d1495e0682112f01223:35575fa80979a400740d6d6c955ed7ce466da389"
PLD=/mnt/sd_0/Playlists
SL=/mnt/sd_0/.scrobbler.log
HS=/sys/devices/platform/hold_switch/state
PR=${WALK_PENDING_ROOT:-/data/local/tmp}
NOBT=${WALK_NOBT:-}
BX=${WALK_BTX:-/usr/libexec/funeos-bt/funeos-bt}
umask 077
LA=${WALK_LOGS_ASIDE_ROOT:-/data}
ka=""
mode=${1:-walk}
n=0
tid=100
own=0
fds=0
tripped=0
stopfail=0
saved=0
keep=0
copystuck=
pstarted=0
dend=0
cinfo=
srcaside=
sinfo=
tdown=0
held=""
wdn=0
fed=""
VR=""
WE=""
NAPFD=""
DONEFD=""
wtq=""
L=0
gl0=0
xi=""
xl=""
il=""
idn=""
dm=0
keepfb=1
mdmade=0
pivrow_key=13
cl0=
cl1=

say() {
    case $* in
    "WALK_STOP "*) VR="$VR stop" ;;
    "WALK_BADCOPY "*) VR="$VR badcopy" ;;
    WALK_URGENT*) VR="$VR urgent" ;;
    WALK_LOCKED*) VR="$VR locked" ;;
    "WALK_GPU CHANGED"*) VR="$VR gpu" ;;
    "WALK_PLAYLISTS CHANGED"*) VR="$VR playlists" ;;
    "WALK_BT companion left off"*) VR="$VR companion-off" ;;
    "WALK_BT "*" dropped, gone "*) VR="$VR token-dropped" ;;
    "WALK_BT companion token kept aside"*) VR="$VR token-kept" ;;
    "WALK_BT companionPhone back from the save"*) VR="$VR phone-back" ;;
    "WALK_SCROBBLE CHANGED"*) VR="$VR scrobble" ;;
    "WALK_BT scrobble login "*" wiped, gone "*) VR="$VR login-wiped" ;;
    "WALK_BT scrobble login kept aside"*) VR="$VR login-kept" ;;
    "WALK_BT scrobble login handed to the caller"*) VR="$VR login-handed" ;;
    "WALK_LOG KEPT-ASIDE"*) VR="$VR kept-aside" ;;
    WALK_LOG*MISMATCH*) VR="$VR log-mismatch" ;;
    WALK_TOUCH*) VR="$VR touch" ;;
    "WALK_CRASH "[1-9]*) VR="$VR crash" ;;
    "WALK_CARD CHANGED"*) VR="$VR card" ;;
    "WALK_DATA CHANGED"* | "WALK_DATA the after list"*) VR="$VR data" ;;
    "WALK_IDENT "*) VR="$VR ident" ;;
    "WALK_PLSLOT CHANGED"*) VR="$VR plslot" ;;
    "WALK_NOTE album-too-short"*) VR="$VR album-too-short" ;;
    WALK_END*) WE=1 ;;
    esac
    echo "$(cut -d' ' -f1 /proc/uptime) $*"
}

rcmd() { echo "WALK_DIR=$W WALK_BADC=$BADC WALK_OWNER=$O WALK_ROUTE=$RT WALK_NOBT='$NOBT' sh $ME restore"; }

verdict() {
    [ -s "$W/deadman.log" ] && grep -q "WALK_DEADMAN the walk" "$W/deadman.log" && VR="$VR deadman"
    [ "$mode" = walk ] && [ -z "$WE" ] && VR="$VR noend"
    vu=""
    for vw in $VR; do
        case " $vu " in *" $vw "*) ;; *) vu="$vu $vw" ;; esac
    done
    if [ -z "$vu" ]; then
        vline="WALK_VERDICT clean"
    else
        vline="WALK_VERDICT STOPRULE${vu}"
    fi
    say "$vline"
}

nap() {
    if [ -z "$NAPFD" ]; then
        usleep "$(($1 * 1000))"
        return 0
    fi
    nr=$(($1 % 1000))
    case $nr in
    ?) nr=00$nr ;;
    ??) nr=0$nr ;;
    esac
    read -t "$(($1 / 1000)).$nr" _ <&6 2> /dev/null
    return 0
}

upms() {
    read -r um _ < /proc/uptime
    um=$((${um%.*}${um#*.} * 10))
}

up_s() { cut -d. -f1 /proc/uptime; }

evdev() {
    grep -i -A6 "^N: Name=.*$1" /proc/bus/input/devices | grep -o 'event[0-9]*' | head -n 1
}

irq() {
    grep himax_tp /proc/interrupts | awk '{ s = 0; for (i = 2; i <= NF && $i ~ /^[0-9]+$/; i++) s += $i; print s; exit }'
}

feed() {
    [ -d "$T" ] || return 0
    wdn=$((wdn + 1))
    echo "walk $wdn" > "$T/funeos.wdfeed.tmp" && mv -f "$T/funeos.wdfeed.tmp" "$T/funeos.wdfeed" && fed=$(up_s)
}

quiet() {
    q0=$(irq)
    i=0
    while [ $i -lt "$1" ]; do
        nap 1000
        i=$((i + 1))
        [ "$(irq)" = "$q0" ] || return 1
    done
    return 0
}

hold_on() { [ "$(cat "$HS" 2> /dev/null)" = 1 ] && echo ", HOLD is on ($HS reads 1)"; }

hold_ok() {
    hv=$(cat "$HS" 2> /dev/null)
    [ "$hv" = 0 ] && return 0
    say "WALK_STOP $1: HOLD on or unreadable, $HS reads [$hv], injected touch is dropped under HOLD"
    exit 5
}

gpu_state() {
    for g in gpufail gpu.pend gpu.hang; do
        if [ -e "$D/$g" ]; then
            echo "$g [$(tr '\n' ' ' < "$D/$g")]"
        else
            echo "$g absent"
        fi
    done
    [ -e "$T/gpuhung" ] && echo "gpuhung set" || echo "gpuhung absent"
}

gfail() {
    c=$(sed -n '1s/^\([0-9]*\).*/\1/p' "$D/gpufail" 2> /dev/null)
    echo "${c:-0}"
}

gpu_back() {
    [ -d "$S/g" ] || return 0
    for g in gpufail gpu.hang; do
        if [ -e "$S/g/$g" ]; then
            cp -p "$S/g/$g" "$D/$g" || return 1
        else
            rm -f "${D:?}/$g"
        fi
    done
    if [ -e "$S/hung.absent" ] && [ -e "$T/gpuhung" ] && ! pidof funeos-gl > /dev/null; then
        rm -f "${T:?}/gpuhung"
        say "WALK_GPU_RESET gpuhung the walk's route set is removed, the helper is gone"
    fi
    grep -qx "gpu.pend absent" "$S/gpu.before" 2> /dev/null && rm -f "${D:?}/gpu.pend"
    say "WALK_GPU_RESET gpufail, gpu.hang and gpu.pend back to the save: $(gpu_state | tr '\n' ';')"
    return 0
}

files() {
    for f in settings.ini state.json playlog.bin cardlog.bin playlog.bin.svc cardlog.bin.svc playlog.bin.phone \
        phonetracks.bin; do
        echo "$f"
    done
    for f in history.bin pins.bin books.bin lyroff.bin; do
        echo "internal/marks/$f"
    done
    for cd in "$D"/cards/*/; do
        [ -d "$cd" ] || continue
        c=${cd#"$D"/cards/}
        c=${c%/}
        for f in queue.bin history.bin spot.json pins.bin books.bin lyroff.bin order.bin; do
            echo "cards/$c/$f"
        done
    done
}

snapshot() {
    [ -e "$S/done" ] && [ ! -e "$S/trip.done" ] || return 0
    rm -rf "${S:?}/trip"
    mkdir -p "$S/trip"
    true > "$S/trip.absent" || { say "WALK_SNAPSHOT the write of $S/trip.absent failed: no trip snapshot, the restore puts back the save"; return 1; }
    files | while read -r f; do
        if [ -e "$D/$f" ]; then
            case $f in */*) mkdir -p "$S/trip/${f%/*}" ;; esac
            cp -p "$D/$f" "$S/trip/$f"
        else
            echo "$f" >> "$S/trip.absent"
        fi
    done
    [ -e "$S/trip/state.json" ] && zero_keys "$S/trip/state.json"
    echo ok > "$S/trip.done"
    say "WALK_SNAPSHOT the save set as it was at the trip; settings, pins, history and queue changed after it stay"
}

pls() {
    for f in "$1"/*; do
        [ -f "$f" ] || continue
        case $f in *.[mM]3[uU] | *.[mM]3[uU]8) echo "${f##*/}" ;; esac
    done
}

pl_save() {
    mkdir -p "$S/pl" || return 1
    pls "$PLD" > "$S/pl.names"
    while IFS= read -r f; do
        cp -p "$PLD/$f" "$S/pl/$f" || return 1
    done < "$S/pl.names"
    return 0
}

pl_check() {
    [ -e "$S/pl.names" ] || return 0
    if [ -e "$S/pl.done" ]; then
        say "WALK_PLAYLISTS checked before this pass, the set from before the walk in $(cat "$S/pl.done")"
        return 0
    fi
    pe="" pn="" pr=""
    pls "$PLD" > "$S/pl.now"
    true > "$S/pl.odd" || return 1
    while IFS= read -r f; do
        if ! grep -Fqx -e "$f" "$S/pl.names"; then
            pn="$pn $f"
        elif ! cmp -s "$PLD/$f" "$S/pl/$f"; then
            pe="$pe $f"
            echo "$f" >> "$S/pl.odd"
        fi
    done < "$S/pl.now"
    while IFS= read -r f; do
        grep -Fqx -e "$f" "$S/pl.now" && continue
        pr="$pr $f"
        echo "$f" >> "$S/pl.odd"
    done < "$S/pl.names"
    if [ -z "$pe$pn$pr" ]; then
        say "WALK_PLAYLISTS unchanged: $(($(wc -l < "$S/pl.names"))) files in $PLD"
        return 0
    fi
    pkd=$W/kept/$(date +%Y%m%d-%H%M%S)/pl
    say "WALK_PLAYLISTS CHANGED edited [${pe# }] new [${pn# }] removed [${pr# }], the set from before the walk goes to $pkd"
    if ! { mkdir -p "${pkd%/pl}" && mv "$S/pl" "$pkd" && echo "$pkd" > "$S/pl.done"; }; then
        true > "$S/pl.keep"
        return 1
    fi
    while IFS= read -r f; do
        case $f in *.m3u8) ;; *) say "WALK_NOTE $f not taken by rb playlists" ;; esac
    done < "$S/pl.odd"
    return 0
}

slot_sum() {
    for f in funeos funeos-gl; do
        if [ -e "$D/player/$f" ]; then
            echo "$f $(md5sum "$D/player/$f" | cut -d' ' -f1)"
        else
            echo "$f absent"
        fi
    done
}

slot_check() {
    [ -e "$S/slot" ] || return 0
    slot_sum > "$S/slot.after"
    if cmp -s "$S/slot" "$S/slot.after"; then
        say "WALK_PLSLOT unchanged after the walk: $(tr '\n' ';' < "$S/slot")"
    else
        say "WALK_PLSLOT CHANGED during the walk: $D/player before $(tr '\n' ';' < "$S/slot") after $(tr '\n' ';' < "$S/slot.after")"
    fi
}

sl_sum() {
    if [ -e "$SL" ]; then
        echo "size $(($(wc -c < "$SL"))) md5 $(md5sum "$SL" | cut -d' ' -f1)"
    else
        echo absent
    fi
}

save() {
    [ -e "$S/done" ] && { keep=1; say "WALK_STOP a save from an earlier walk is in $S, run: $(rcmd)"; return 1; }
    rm -rf "${S:?}"
    mkdir -p "$S/f"
    true > "$S/absent" || return 1
    for f in settings.ini state.json; do
        if [ -e "$D/$f" ]; then
            cp -p "$D/$f" "$S/f/$f" || return 1
        else
            echo "$f" >> "$S/absent"
        fi
    done
    mkdir -p "$S/f/internal/marks"
    for f in history.bin pins.bin books.bin lyroff.bin; do
        if [ -e "$D/internal/marks/$f" ]; then
            cp -p "$D/internal/marks/$f" "$S/f/internal/marks/$f" || return 1
        else
            echo "internal/marks/$f" >> "$S/absent"
        fi
    done
    for cd in "$D"/cards/*/; do
        [ -d "$cd" ] || continue
        c=${cd#"$D"/cards/}
        c=${c%/}
        mkdir -p "$S/f/cards/$c"
        for f in queue.bin history.bin spot.json pins.bin books.bin lyroff.bin order.bin; do
            if [ -e "$cd$f" ]; then
                cp -p "$cd$f" "$S/f/cards/$c/$f" || return 1
            else
                echo "cards/$c/$f" >> "$S/absent"
            fi
        done
    done
    true > "$S/dev" || return 1
    for x in $FL; do
        [ -e "$V/$x" ] && echo "$x" >> "$S/dev"
    done
    [ -d "$V" ] || true > "$S/nodev" || return 1
    mkdir -p "$S/g"
    for g in gpufail gpu.hang; do
        [ -e "$D/$g" ] && { cp -p "$D/$g" "$S/g/$g" || return 1; }
    done
    [ -e "$T/gpuhung" ] || true > "$S/hung.absent" || return 1
    pl_save || return 1
    sl_sum > "$S/scrobble"
    gpu_state > "$S/gpu.before"
    true > "$S/cardmark" || return 1
    echo ok > "$S/done"
}

dmd5() {
    files > "$S/dset" || return 1
    feed
    (
        cd "$D" || exit 1
        dc=0
        big="
$(find . -xdev -type f ! -path './dev/*' -size +2048k | sed 's|^\./||')
"
        find . -xdev -type f ! -path './dev/*' | sed 's|^\./||' | grep -Fxv -f "$S/dset" | sort | while IFS= read -r r; do
            case $r in
            gpufail | gpu.hang | gpu.pend | crash.log* | hang.log* | runs | shutdown.id | tefail* | kcrash/* | *.tmp | .complete | */.complete | .carried | */.carried) continue ;;
            esac
            case $big in *"
$r
"*) feed ;; esac
            md5sum "$r"
            dc=$((dc + 1))
            if [ $((dc % 25)) = 0 ]; then
                feed
            fi
        done
    ) > "$1" 2> /dev/null || return 1
    chmod 600 "$1"
    feed
}

dtag() {
    case $1 in
    ident/unit | cards/*/chglog.seen) echo state ;;
    svc/*.store* | svc/*.format* | svc/*.floor | svc/apps/* | apps/floor.bin | bt/companion.token* | bt/lib/* | bt/funecon.bonds | bt/pairing.pending | bt/pairing.ask | scrob/auth* | web/* | wifi* | settings.ini.pin | bootlogo.* | dev/funecon* | ident/* | cards/*/chglog.* | cards/*/order.bin) echo secret ;;
    svc/uids.bin | cards/*/library.bin | cards/*/paths.bin | cards/*/playlists.bin) echo state ;;
    settings.ini | eqear.ini | eq/* | eq-* | state.json | cards/*/queue.bin | cards/*/spot.json | cards/*/history.bin | cards/*/pins.bin | cards/*/lyroff.bin | cards/*/books.bin | cards/*/through.txt | cards/*/reads.bin | internal/marks/* | playlog.bin | playlog.bin.svc | cardlog.bin | cardlog.bin.svc | art/* | svc/*.prefs | svc/events.bin) echo user ;;
    .funeos-dir | sdmnt-stray.* | setup/* | model) echo keep ;;
    *) echo state ;;
    esac
}

dmd5_cmp() {
    [ -e "$S/data.before" ] || return 0
    dmd5 "$S/data.after" || { say "WALK_DATA the after list of $D was not written"; return 0; }
    awk 'NR == FNR { b[substr($0, 35)] = substr($0, 1, 32); next }
        { p = substr($0, 35); if (!(p in b)) print "new " p; else if (b[p] != substr($0, 1, 32)) print "changed " p; delete b[p] }
        END { for (p in b) print "gone " p }' "$S/data.before" "$S/data.after" > "$S/data.diff"
    du="" ds=""
    while read -r dk dp; do
        case $(dtag "$dp") in
        user | secret) du="$du $dk:$dp" ;;
        *) ds="$ds $dk:$dp" ;;
        esac
    done < "$S/data.diff"
    if [ -z "$du$ds" ]; then
        say "WALK_DATA unchanged: $(($(wc -l < "$S/data.after"))) files under $D outside the saved set"
        return 0
    fi
    [ -z "$ds" ] || say "WALK_DATA state files moved by the walk:$ds"
    [ -z "$du" ] || say "WALK_DATA CHANGED user or secret files outside the saved set:$du"
    return 0
}

ini_ok() {
    case $1 in
    companion | screenLock | onlineLyrics | onlinePhotos | navBar) echo 'on|off' ;;
    btRole) echo 'receiver|headphones' ;;
    btLastPhone | companionPhone) echo '([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}' ;;
    saverMode) echo 'off|on|charge' ;;
    navOrder) echo 'backLeft|backRight' ;;
    navButton) echo 'play|np|bt|next|shuffle|search|settings' ;;
    hold) echo 'screen|keys|both' ;;
    fourthKey) echo 'play|previous' ;;
    *) echo '.*' ;;
    esac
}

ini_get() {
    tr '\000\001-\011\013-\037' ' ' 2> /dev/null < "$1" |
        LC_ALL=C sed -n -E "s/^[[:space:]]*$2[[:space:]]*=[[:space:]]*(.*[^[:space:]])?[[:space:]]*\$/\1/p" |
        LC_ALL=C grep -x -E "$(ini_ok "$2")" | tail -n 1
}

ini_n() {
    tr '\000\001-\011\013-\037' ' ' 2> /dev/null < "$1" | LC_ALL=C sed -n -E "/^[[:space:]]*$2[[:space:]]*=/p" | wc -l | tr -d ' '
}

bt_seen() {
    bv=$(ini_get "$D/settings.ini" "$1" | tr a-f A-F)
    for bm in $NOBT; do
        bm=$(echo "$bm" | tr a-f A-F)
        case $bv in *"$bm"*)
            echo match
            return 0
            ;;
        esac
    done
    echo "no match"
}

img_keep() {
    ik=0
    for ikx in "$D"/bt/companion.token*; do
        [ -e "$ikx" ] && ik=1
    done
    [ "$1" = match ] || [ "$2" = match ] || [ $ik = 1 ] || return 0
    ikt=""
    ikf=""
    ikm=""
    for ikd in "$PR"/*/save/madebin; do
        [ -s "$ikd" ] && [ -f "${ikd%/madebin}/done" ] && ikm="$ikm $(cat "$ikd")"
    done
    for ikb in "$UB" "$V/funeos"; do
        if [ "$ikb" != "$UB" ]; then
            [ -f "$ikb" ] || continue
            case " $ikm " in
            *" $(md5sum "$ikb" | cut -d' ' -f1) "*) continue ;;
            esac
        fi
        ikv=$(grep -ao 'FUNEOS_VERSION [A-Za-z0-9._+-]*' "$ikb" 2> /dev/null | sort -u | sed 's/^FUNEOS_VERSION //' | tr '\n' ' ')
        ikv=${ikv% }
        case $ikv in
        "" | *" "*)
            ikf="$ikf $ikb (no single FUNEOS_VERSION tag)"
            continue
            ;;
        esac
        ikt="$ikt $ikv"
        case " $WK " in
        *" $ikv "*) ;;
        *) ikf="$ikf $ikb ($ikv)" ;;
        esac
    done
    if [ -n "$ikf" ]; then
        say "WALK_STOP a companion phone or token is on the unit and WALK_KEEPS proves no compkeep for$ikf${ikt:+: run sh player/dev/a105-walk.sh keeps$ikt on a host with the repo and pass its output as WALK_KEEPS}"
        return 1
    fi
    say "WALK_BT the players keep the companion phone and token:$ikt"
}

keeps() {
    [ $# -gt 0 ] || { echo "usage: a105-walk.sh keeps TAG..." >&2; return 2; }
    kr=${WALK_REPO:-$(cd "$(dirname "$ME")/../.." && pwd)}
    krc=0
    kout=""
    for kt in "$@"; do
        kc=""
        case $kt in
        *-dirty) ;;
        *-[0-9]*-g*)
            kc=${kt##*-g}
            case $kc in *[!0-9a-f]*) kc="" ;; esac
            [ ${#kc} -ge 7 ] || kc=""
            ;;
        ?*) kc=refs/tags/$kt ;;
        esac
        kh=""
        [ -n "$kc" ] && kh=$(git -C "$kr" rev-parse -q --verify "$kc^{commit}" 2> /dev/null)
        if [ -z "$kh" ]; then
            echo "walk keeps: $kt names no commit of $kr" >&2
            krc=1
            continue
        fi
        kok=1
        for kg in $KC; do
            kg1=0
            for kk in $(printf '%s\n' "$kg" | tr ':' ' '); do
                ky=$(git -C "$kr" cherry "$kh" "$kk" "$kk^" 2> /dev/null) || continue
                case $ky in *+*) ;; *) kg1=1; break ;; esac
            done
            [ $kg1 = 1 ] || kok=0
        done
        if [ $kok = 0 ]; then
            echo "walk keeps: $kt ($kh) has no compkeep, $KC" >&2
            krc=1
            continue
        fi
        kout="$kout $kt"
    done
    echo "${kout# }"
    return $krc
}

pending() {
    pn=0
    pd=""
    for pf in "$PR"/*/save/done; do
        [ -f "$pf" ] || continue
        pn=$((pn + 1))
        pd=${pf%/done}
    done
    [ $pn = 0 ] && return 0
    if [ $pn != 1 ]; then
        say "WALK_STOP $pn saves left by cut walks: $(ls -d "$PR"/*/save | tr '\n' ' ')run WALK_DIR=<dir> WALK_OWNER=$O WALK_NOBT='$NOBT' sh $ME restore for each, the oldest last"
        keep=1
        exit 5
    fi
    if ! poweron_ok "$pd/f/settings.ini"; then
        keep=1
        say "WALK_STOP the save of $pd and the lock stay, nothing restored; run after the change:"
        say "WALK_STOP WALK_DIR=${pd%/save} WALK_OWNER=$O WALK_NOBT='$NOBT' sh $ME restore"
        exit 5
    fi
    S0=$S
    S=$pd
    logs_guard
    gr=$?
    S=$S0
    [ $gr = 0 ] || { keep=1; say "WALK_STOP the play logs of $pd could not be kept aside, nothing restored; the lock stays, run: WALK_DIR=${pd%/save} WALK_OWNER=$O WALK_NOBT='$NOBT' sh $ME restore"; exit 5; }
    say "WALK_PENDING $pd: a cut walk's save, restored before this walk"
    say "WALK_PENDING files [$(cd "$pd/f" && find . -type f | sed 's|^\./||' | tr '\n' ' ')] absent [$(tr '\n' ' ' < "$pd/absent")] flags kept [$(tr '\n' ' ' < "$pd/dev")] made [$([ -s "$pd/madebin" ] && echo dev/funeos)$([ -s "$pd/madegl" ] && echo ' dev/funeos-gl')] gpu before [$(tr '\n' ';' < "$pd/gpu.before")]"
    pvr=$W/pending.vr
    pcs=$W/pending.stuck
    rm -f "${pvr:?}" "${pcs:?}"
    pstarted=1
    (
        W=${pd%/save}
        S=$pd
        restore
        prc=$?
        echo "$VR" > "$pvr"
        [ -z "$copystuck" ] || echo "$copystuck" > "$pcs"
        exit $prc
    )
    prc=$?
    [ -s "$pvr" ] && VR="$VR $(cat "$pvr")"
    if [ -s "$pcs" ]; then
        for pst in $(cat "$pcs"); do
            [ -z "$(ls -d "$pst" 2> /dev/null)" ] || copy_stuck "$pst"
        done
    fi
    rm -f "${pvr:?}" "${pcs:?}"
    [ $prc = 0 ] || { keep=1; say "WALK_STOP the pending restore of $pd did not finish, its save and the lock stay; run: WALK_DIR=${pd%/save} WALK_OWNER=$O WALK_NOBT='$NOBT' sh $ME restore"; exit 5; }
    [ ! -e "$pd" ] || { keep=1; say "WALK_STOP the pending restore left $pd, the lock stays; run: WALK_DIR=${pd%/save} WALK_OWNER=$O WALK_NOBT='$NOBT' sh $ME restore"; exit 5; }
    say "WALK_PENDING done: dev [$(ls "$V" 2> /dev/null | tr '\n' ' ')] $(gpu_state | tr '\n' ';')"
}

memline() {
    hm=$(pidof funeos-gl)
    gm="not mounted"
    [ ! -e "$T/gpuhung" ] && grep -q " /sys/kernel/debug debugfs" /proc/mounts && gm=$(tr -s ' \t' ' ' < /sys/kernel/debug/gc/meminfo 2> /dev/null | tr '\n' ';')
    hv=""
    [ -n "$hm" ] && hv=$(grep -E "VmPeak|VmRSS" "/proc/$hm/status" 2> /dev/null | tr -s ' \t' ' ' | tr '\n' ' ')
    say "WALK_MEM $1: $(grep CmaFree /proc/meminfo | tr -s ' ') helper [$hm] ${hv}gc [$gm]"
}

LOGS="playlog.bin cardlog.bin playlog.bin.svc cardlog.bin.svc playlog.bin.phone phonetracks.bin"

logs_aside() {
    true > "$S/logmd5" || return 1
    true > "$S/logabsent" || return 1
    for f in $LOGS; do
        if [ -e "$D/$f" ]; then
            md5sum "$D/$f" | sed "s| .*| $f|" >> "$S/logmd5" || return 1
            mv "$D/$f" "$S/f/$f" || return 1
        else
            echo "$f" >> "$S/absent"
            echo "$f" >> "$S/logabsent"
        fi
    done
    true > "$S/logs.aside" || return 1
    say "WALK_LOG aside with funeOS stopped: [$(tr '\n' ' ' < "$S/logmd5")] absent [$(tr '\n' ' ' < "$S/logabsent")]"
}

logs_guard() {
    [ -e "$S/logs.aside" ] || return 0
    [ -e "$S/applied" ] && return 0
    if [ -e "$V/noaudio" ] && [ -e "$V/nullsink" ] && ! grep -qx noaudio "$S/dev" 2> /dev/null &&
        ! grep -qx nullsink "$S/dev" 2> /dev/null; then
        say "WALK_LOG the cut walk's dev/noaudio and dev/nullsink are still set: every play since the cut was silent, the logs in $D are the walk's"
        return 0
    fi
    real=""
    for f in $LOGS; do
        [ -e "$D/$f" ] || continue
        grep -qx "$(md5sum "$D/$f" | cut -d' ' -f1) $f" "$S/freshmd5" 2> /dev/null && continue
        case $f in playlog.bin | cardlog.bin) [ "$(($(wc -c < "$D/$f")))" = 37 ] && continue ;; esac
        real="$real $f"
    done
    [ -z "$real" ] && return 0
    ka=$LA/funeos-walk-logs-aside-$(date +%Y%m%d-%H%M%S)
    mkdir "$ka" || return 1
    for f in $LOGS; do
        [ -e "$S/f/$f" ] && { mv "$S/f/$f" "$ka/$f" || return 1; }
        sed -i "/^$f\$/d" "$S/absent" || return 1
    done
    cp -p "$S/logmd5" "$S/logabsent" "$ka/" || return 1
    rm -f "${S:?}/logs.aside"
    say "WALK_LOG KEPT-ASIDE the play logs in $D hold plays made after the cut walk ($(echo $real)); they stay, the cut walk's saved logs are in $ka"
    say "WALK_URGENT play logs kept aside in $ka, not restored: nothing in $D was replaced"
}

logs_back() {
    [ -e "$S/logs.aside" ] || return 0
    lb=0
    while read -r lm lf; do
        if [ "$(md5sum "$D/$lf" 2> /dev/null | cut -d' ' -f1)" = "$lm" ]; then
            say "WALK_LOG $lf back, md5 $lm as saved"
        else
            say "WALK_LOG $lf MISMATCH after the restore, want md5 $lm"
            lb=1
        fi
    done < "$S/logmd5"
    while read -r lf; do
        if [ -e "$D/$lf" ]; then
            say "WALK_LOG $lf MISMATCH after the restore, want absent"
            lb=1
        else
            say "WALK_LOG $lf absent as saved"
        fi
    done < "$S/logabsent"
    return $lb
}

tok_sum() {
    tksm=$(md5sum "$1" 2> /dev/null | cut -d' ' -f1)
    [ -n "$tksm" ] && echo "$tksm $(ls -ln "$1" | tr -s ' ' | cut -d' ' -f1,3,4)"
}

tok_aside() {
    tkc=0
    for tkx in "$D"/bt/companion.token*; do
        [ -e "$tkx" ] || continue
        if [ $tkc = 0 ]; then
            mkdir "$S/token" && chmod 700 "$S/token" && true > "$S/token.list" && chmod 600 "$S/token.list" || return 1
        fi
        tks=$(tok_sum "$tkx") || return 1
        echo "$tks ${tkx##*/}" >> "$S/token.list" || return 1
        mv "$tkx" "$S/token/${tkx##*/}" || return 1
        tkc=$((tkc + 1))
    done
    if [ $tkc = 0 ]; then
        say "WALK_BT companion.token none in $D/bt, nothing moved aside"
    else
        say "WALK_BT companion.token moved aside: $tkc files [$(cut -d' ' -f5 "$S/token.list" | tr '\n' ' ')] in $S/token"
    fi
}

tok_hold() {
    if ! mkdir -p "$KP" || ! chmod 700 "${KP%/*}" "$KP" || ! mv "$S/token" "$KP/token"; then
        say "WALK_BT companion token could not move to $KP, kept in $S/token"
        return 1
    fi
    if ! mv "$S/token.list" "$KP/token.list"; then
        tkw=$KP/token
        mv "$KP/token" "$S/token" 2> /dev/null && tkw=$S/token
        say "WALK_BT companion token list could not move to $KP: the token is in $tkw, its list in $S/token.list"
        return 1
    fi
    rm -f "${S:?}/token.hold"
    say "WALK_BT companion token kept aside in $KP/token: [$(cut -d' ' -f5 "$KP/token.list" | tr '\n' ' ')] the kept settings.ini does not name its phone as the save does, so a start would drop it; put it back in $D/bt with funeOS stopped and the Bluetooth stack down once its phone is the companion again"
}

tok_back() {
    tkb=""
    if [ ! -d "$S/token" ]; then
        [ -e "$S/token.list" ] || return 0
        say "WALK_BT $S/token.list names tokens no longer in $S/token: an earlier WALK_BT line names where they are; put them back or remove the list by hand, then run: $(rcmd)"
        return 1
    fi
    if [ "${tkh:-0}" = 1 ] || [ -e "$S/token.hold" ]; then
        tok_hold
        return $?
    fi
    tkf=0
    true > "$S/token.owe" && chmod 600 "$S/token.owe" || return 1
    while read -r tkm tkp tku tkg tkn; do
        tke=""
        if [ -e "$S/token/$tkn" ]; then
            if [ "$(tok_sum "$S/token/$tkn")" != "$tkm $tkp $tku $tkg" ]; then
                tke="MISMATCH in $S/token: md5, mode or owner differ from its list, kept there"
            elif [ -e "$D/bt/$tkn" ]; then
                tke="is in $D/bt with funeOS stopped and the saved one in $S/token: compare the two and keep one; to keep the saved one remove $D/bt/$tkn, to keep the other remove $S/token/$tkn and its $S/token.list line; then run: $(rcmd)"
            elif ! mv "$S/token/$tkn" "$D/bt/$tkn"; then
                tke="move back to $D/bt failed, kept in $S/token"
            fi
        elif [ ! -e "$D/bt/$tkn" ]; then
            tke="missing in both $S/token and $D/bt"
        fi
        if [ -z "$tke" ] && [ "$(tok_sum "$D/bt/$tkn")" != "$tkm $tkp $tku $tkg" ]; then
            tke="MISMATCH after the move back to $D/bt: md5, mode or owner differ from its list"
            mv "$D/bt/$tkn" "$S/token/$tkn" 2> /dev/null && tke="$tke, moved to $S/token again"
        fi
        if [ -n "$tke" ]; then
            say "WALK_BT $tkn $tke"
            echo "$tkm $tkp $tku $tkg $tkn" >> "$S/token.owe"
            tkf=1
        else
            say "WALK_BT $tkn back in $D/bt, md5, mode $tkp and owner $tku:$tkg as saved"
            tkb="$tkb $tkn"
        fi
    done < "$S/token.list"
    if [ $tkf = 0 ] && rmdir "$S/token"; then
        rm -f "${S:?}/token.list" "${S:?}/token.owe"
        return 0
    fi
    [ $tkf = 1 ] || say "WALK_BT $S/token holds files its list does not name, kept"
    mv "$S/token.owe" "$S/token.list"
    return 1
}

tok_kept() {
    [ -n "$tkb" ] || return 0
    tkv=$(ini_get "$D/settings.ini" companion)
    for tkn in $tkb; do
        if [ -e "$D/bt/$tkn" ]; then
            say "WALK_BT $tkn present $1 (companion ${tkv:-unset})"
        else
            say "WALK_BT $tkn dropped, gone $1 (companion ${tkv:-unset})"
        fi
    done
}

scrob_aside() {
    if [ "$(ini_get "$D/settings.ini" companion)" != on ]; then
        say "WALK_BT scrobble login stays in $D/scrob: companion is off before the walk, its start changes no companion"
        return 0
    fi
    scc=0
    for scx in "$D/scrob/auth.key" "$D/scrob/auth.bin"; do
        [ -e "$scx" ] || continue
        if [ $scc = 0 ]; then
            mkdir "$S/scrob" && chmod 700 "$S/scrob" && true > "$S/scrob.list" && chmod 600 "$S/scrob.list" || return 1
        fi
        scs=$(tok_sum "$scx") || return 1
        echo "$scs ${scx##*/}" >> "$S/scrob.list" || return 1
        mv "$scx" "$S/scrob/${scx##*/}" || return 1
        scc=$((scc + 1))
    done
    if [ $scc = 0 ]; then
        say "WALK_BT scrobble login none in $D/scrob, nothing moved aside"
    else
        say "WALK_BT scrobble login moved aside: $scc files [$(cut -d' ' -f5 "$S/scrob.list" | tr '\n' ' ')] in $S/scrob, the walk's start turns companion off"
    fi
}

scrob_away() {
    if ! mkdir -p "$KP" || ! chmod 700 "${KP%/*}" "$KP" || ! mv "$S/scrob" "$KP/scrob"; then
        say "WALK_BT scrobble login could not move to $KP, left in $S/scrob"
        return 1
    fi
    if ! mv "$S/scrob.list" "$KP/scrob.list"; then
        scw=$KP/scrob
        mv "$KP/scrob" "$S/scrob" 2> /dev/null && scw=$S/scrob
        say "WALK_BT scrobble login list could not move to $KP: the login is in $scw, its list in $S/scrob.list"
        return 1
    fi
    if [ -e "$S/scrob.hold" ]; then
        rm -f "${S:?}/scrob.hold"
        say "WALK_BT scrobble login kept aside in $KP/scrob: [$(cut -d' ' -f5 "$KP/scrob.list" | tr '\n' ' ')] the kept settings.ini does not name its phone as the save does, so the start would wipe it; put it back in $D/scrob with funeOS stopped once companion is on and companionPhone names the phone it was made with"
    else
        say "WALK_BT scrobble login handed to the caller in $KP/scrob, list $KP/scrob.list: the restore starts funeOS with companion off; put it back in $D/scrob by the list with funeOS stopped once companion is on and companionPhone names the phone it was made with, then check md5, mode and owner by the list"
    fi
}

scrob_back() {
    scb=""
    if [ ! -d "$S/scrob" ]; then
        [ -e "$S/scrob.list" ] || return 0
        say "WALK_BT scrobble $S/scrob.list names login files no longer in $S/scrob: an earlier WALK_BT scrobble line names where they are; put them back or remove the list by hand, then run: $(rcmd)"
        return 1
    fi
    if [ "${tkh:-0}" = 1 ] || [ -e "$S/token.hold" ]; then
        true > "$S/scrob.hold" || return 1
    fi
    if [ -e "$S/scrob.hold" ] || [ "$(ini_get "$D/settings.ini" companion)" != on ]; then
        scrob_away
        return $?
    fi
    scf=0
    true > "$S/scrob.owe" && chmod 600 "$S/scrob.owe" || return 1
    while read -r scm scp scu scg scn; do
        sce=""
        if [ -e "$S/scrob/$scn" ]; then
            if [ "$(tok_sum "$S/scrob/$scn")" != "$scm $scp $scu $scg" ]; then
                sce="MISMATCH in $S/scrob: md5, mode or owner differ from its list, kept there"
            elif [ -e "$D/scrob/$scn" ]; then
                sce="is in $D/scrob with funeOS stopped and the saved one in $S/scrob: compare the two and keep one; to keep the saved one remove $D/scrob/$scn, to keep the other remove $S/scrob/$scn and its $S/scrob.list line; then run: $(rcmd)"
            elif ! mv "$S/scrob/$scn" "$D/scrob/$scn"; then
                sce="move back to $D/scrob failed, kept in $S/scrob"
            fi
        elif [ ! -e "$D/scrob/$scn" ]; then
            sce="missing in both $S/scrob and $D/scrob"
        fi
        if [ -z "$sce" ] && [ "$(tok_sum "$D/scrob/$scn")" != "$scm $scp $scu $scg" ]; then
            sce="MISMATCH after the move back to $D/scrob: md5, mode or owner differ from its list"
            mv "$D/scrob/$scn" "$S/scrob/$scn" 2> /dev/null && sce="$sce, moved to $S/scrob again"
        fi
        if [ -n "$sce" ]; then
            say "WALK_BT scrobble login $scn $sce"
            echo "$scm $scp $scu $scg $scn" >> "$S/scrob.owe"
            scf=1
        else
            say "WALK_BT scrobble login $scn back in $D/scrob, md5, mode $scp and owner $scu:$scg as saved"
            scb="$scb $scn"
        fi
    done < "$S/scrob.list"
    if [ $scf = 0 ] && rmdir "$S/scrob"; then
        rm -f "${S:?}/scrob.list" "${S:?}/scrob.owe"
        return 0
    fi
    [ $scf = 1 ] || say "WALK_BT scrobble $S/scrob holds files its list does not name, left there"
    mv "$S/scrob.owe" "$S/scrob.list"
    return 1
}

scrob_kept() {
    [ -n "$scb" ] || return 0
    for scn in $scb; do
        if [ -e "$D/scrob/$scn" ]; then
            say "WALK_BT scrobble login $scn present $1"
        else
            say "WALK_BT scrobble login $scn wiped, gone $1"
        fi
    done
}

bt_left() {
    btl=""
    for btn in bluetoothd bluealsad dbus-daemon btattach; do
        pidof "$btn" > /dev/null && btl="$btl $btn"
    done
    [ -z "$btl" ]
}

bt_down() {
    rm -f "${W:?}/btstop.done"
    ( setsid sh -c 'sh "$1" stop && true > "$2"' sh "$BX" "$W/btstop.done" < /dev/null > /dev/null 2>&1 6>&- 8>&- & )
    btw=0
    until bt_left && [ -e "$W/btstop.done" ]; do
        if [ $btw -ge 30 ]; then
            [ -e "$W/btstop.done" ] || say "WALK_BT funeos-bt stop not done after 30 s"
            [ -z "$btl" ] || say "WALK_BT stack up after 30 s:$btl"
            return 1
        fi
        feed
        nap 1000
        btw=$((btw + 1))
    done
    feed
    say "WALK_BT stack down after funeos-bt stop, $btw s"
}

urgent() {
    say "WALK_URGENT $1; the watchdog may reset the unit from about uptime $((${fed:-${stop_at:-0}} + 70)) s (last feed plus 70 s)"
}

stop_player() {
    stop_at=$(up_s)
    "$I" stop 6>&- 8>&-
    i=0
    while pidof funeos > /dev/null && [ $i -lt 20 ]; do
        feed
        nap 1000
        i=$((i + 1))
    done
    feed
    ! pidof funeos > /dev/null
}

start_player() {
    "$I" start 6>&- 8>&-
    say "WALK_STOPSTART $(($(up_s) - stop_at)) s from stop to start"
    i=0
    while ! pidof funeos > /dev/null && [ $i -lt 10 ]; do
        feed
        nap 1000
        i=$((i + 1))
    done
    nap 5000
    pidof funeos > /dev/null
}

start_marks() {
    i=0
    while [ $i -lt 120 ]; do
        if pidof funeos > /dev/null && [ -e /tmp/funeos/funeos.home ] &&
            [ "$(cat /tmp/funeos/funeos.mode 2> /dev/null)" = normal ]; then
            return 0
        fi
        feed
        nap 1000
        i=$((i + 1))
    done
    say "WALK_PROOF no start marks after 120 s: pid '$(pidof funeos)', home $([ -e /tmp/funeos/funeos.home ] && echo yes || echo no), mode '$(cat /tmp/funeos/funeos.mode 2> /dev/null)'"
    return 1
}

kernel_ok() {
    kt=$(cat /proc/sys/kernel/tainted 2> /dev/null)
    kl=$(dmesg 2> /dev/null | tail -n +$((kd0 + 1)))
    oops=$(printf '%s\n' "$kl" | grep -c -E 'Oops|BUG:|Internal error')
    warn=$(printf '%s\n' "$kl" | grep -c 'cut here')
    kw=unread
    [ -n "$kt" ] && kw=$(((kt >> 9) & 1))
    say "WALK_KERNEL tainted ${kt0:-unread} to ${kt:-unread} (W $kw), $oops oops and $warn warnings since the start"
    [ -n "$kt" ] && [ -n "$kt0" ] || return 1
    [ "$oops" = 0 ] || return 1
    [ $((kt & 128)) = 0 ] || [ $((kt0 & 128)) != 0 ]
}

state_default() {
    rm -f "${D:?}/state.json"
    printf '{"index":0,"position":0,"shuffle":false,"repeat":"off",' > "$D/state.json" && \
        printf '"status":"paused","queueRev":0,"volume":0,"headsetVolume":0}\n' >> "$D/state.json"
}

md5_ok() {
    case $1 in
    *[!0-9a-f]*) return 1 ;;
    esac
    [ ${#1} = 32 ]
}

src_check() {
    sm=$(md5sum "$1" 2> /dev/null | cut -d' ' -f1)
    [ "$sm" = "$2" ] && return 0
    VR="$VR source-aside"
    sf=$1
    echo "$BADC" >> "$BR"
    if (umask 077 && mkdir -p "$BADC") && chmod 700 "$BADC" && mv "$1" "$BADC/${1##*/}"; then
        sf=$BADC/${1##*/}
        say "WALK_BADCOPY $sf md5 ${sm:-none} host md5 $2 source $1 before the copy"
    else
        echo "$1" >> "$BR"
        say "WALK_BADCOPY $1 md5 ${sm:-none} host md5 $2 source $1 before the copy, not moved"
    fi
    srcaside="${srcaside:+$srcaside }$sf"
    sinfo="${sinfo:+$sinfo; }$sf md5 ${sm:-none}, host md5 $2"
    say "WALK_STOP the source $1 reads md5 ${sm:-none}, not the host's $2: no copy, no start; the file $sf stays" \
        "on the unit under the lock until it is pulled and removed"
    return 1
}

aside_left() {
    (echo "$BADC"; cat "$BR" 2> /dev/null) | sort -u | while read -r ad; do
        if [ -d "$ad" ]; then
            al=$(ls -A "$ad" 2> /dev/null | tr '\n' ' ')
        else
            al=$(ls -d "$ad" 2> /dev/null)
        fi
        [ -z "$al" ] || printf ' %s [%s]' "$ad" "${al% }"
    done
}

aside_refuse() {
    ak=$(aside_left)
    [ -z "$ak" ] && return 0
    say "WALK_STOP files from an earlier walk are left on the unit:$ak; pull them, then remove them under the" \
        "lock, before any start"
    return 1
}

aside_clear() {
    [ -n "$(aside_left)" ] || rm -f "${BR:?}"
}

drop_caches() {
    sync
    { echo 3 > /proc/sys/vm/drop_caches; } 2> /dev/null ||
        say "WALK_NOTE the write to /proc/sys/vm/drop_caches failed, the md5 may read from the cache"
    return 0
}

copy_stuck() {
    keep=1
    case " $copystuck " in
    *" $1 "*) cnew=0 ;;
    *) cnew=1; copystuck="${copystuck:+$copystuck }$1" ;;
    esac
    VR="$VR copy-stuck"
    case $1 in
    */funeos-gl)
        cmode=$(ls -ln "$1" 2> /dev/null | cut -d' ' -f1)
        cstart="a launch sets the mode back to 750 root:gl and the player runs dev/funeos-gl whenever it exists,"
        cstart="$cstart so a start would run it, do not start"
        ;;
    *)
        chmod 600 "$1" 2> /dev/null
        cmode=$(ls -ln "$1" 2> /dev/null | cut -d' ' -f1)
        if [ "$cmode" = "-rw-------" ]; then
            cstart="a start does not run it, the installed player starts"
        else
            cstart="a start would run it, do not start"
        fi
        ;;
    esac
    [ $cnew = 0 ] || cinfo="${cinfo:+$cinfo; }$1 mode ${cmode:-unread}, $cstart"
    if pidof funeos > /dev/null; then
        fstate="funeOS still runs"
    else
        fstate="funeOS stays stopped"
    fi
    say "WALK_STOP the copy $1 could not be removed and is left in dev/, mode ${cmode:-unread}: $cstart;" \
        "no start of any kind, $fstate, the lock stays"
}

made_drop() {
    [ -z "$copystuck" ] && [ -z "$(ls -d "$V/$2" 2> /dev/null)" ] && rm -f "${S:?}/$1"
    return 0
}

wdt_close() {
    wp=$(cat "$T/funeos-wdt.pid" 2> /dev/null)
    [ -n "$wp" ] && [ "$(cat "/proc/$wp/comm" 2> /dev/null)" = funeos-wdt ] || return 3
    wl=$(wc -c < "$G" 2> /dev/null || echo 0)
    kill -TERM "$wp" 2> /dev/null
    wi=0
    while [ $wi -lt 25 ]; do
        read -r wa wb ws wx 2> /dev/null < "/proc/$wp/stat" || break
        [ "$ws" != Z ] || break
        nap 200
        wi=$((wi + 1))
    done
    [ $wi -lt 25 ] || return 1
    wz=$(wc -c < "$G" 2> /dev/null || echo 0)
    [ "$wz" -ge "$wl" ] || wl=0
    ! tail -c +$((wl + 1)) "$G" 2> /dev/null | grep -aq 'funeos-wdt: magic close' || return 2
    return 0
}

hold_reset() {
    [ -z "$copystuck" ] || printf 'boots a stuck copy (%s)' "$copystuck"
    [ -z "$copystuck" ] || [ -z "$srcaside" ] || printf ', and '
    [ -z "$srcaside" ] || printf 'drops the lock while the moved source (%s) stays on the unit' "$srcaside"
}

hold_left() {
    [ -z "$copystuck" ] || printf '%s stays in dev/, remove it by hand under the lock' "$copystuck"
    [ -z "$copystuck" ] || [ -z "$srcaside" ] || printf '; '
    [ -z "$srcaside" ] || printf 'the moved source %s stays, pull it and remove it under the lock' "$srcaside"
}

hold_wdt() {
    wdt_close
    case $? in
    0)
        if pidof funeos > /dev/null; then
            say "WALK_NOTE the watchdog petter is closed with funeOS still running, no launcher feeds it after the" \
                "init stop"
        else
            say "WALK_NOTE the watchdog petter is closed, the unit stays up with funeOS stopped"
        fi
        ;;
    1)
        urgent "the watchdog petter $wp did not close after the TERM: the unit resets about 70 s after the last feed" \
            "and $(hold_reset)"
        ;;
    3)
        say "WALK_NOTE no watchdog petter runs, so nothing was closed; $(hold_left) first"
        ;;
    *)
        urgent "the watchdog petter $wp closed with a failed magic close write (funeos-wdt: magic close in $G): the" \
            "watchdog stays armed, the unit resets within about 60 s and $(hold_reset)"
        ;;
    esac
}

copy_away() {
    feed
    if [ -n "$3" ] && [ -f "$3" ]; then
        if cmp -s "$1" "$3"; then
            cv=equal
        else
            cn=$(cmp -l "$1" "$3" 2> /dev/null | wc -l)
            co=$(cmp -l "$1" "$3" 2> /dev/null | sed 8q | tr '\n' ';')
            cv="differs $cn bytes [$co]"
        fi
    else
        cv="no source"
    fi
    feed
    say "WALK_BADCOPY $1 md5 $2 source ${3:-none} host md5 $4 cmp $cv"
    rm -f "${1:?}"
    [ -z "$(ls -d "$1" 2> /dev/null)" ] && return 0
    copy_stuck "$1"
    return 1
}

copy_check() {
    drop_caches
    cm=$(md5sum "$1" 2> /dev/null | cut -d' ' -f1)
    [ -n "$cm" ] && [ "$cm" = "$(cat "$2" 2> /dev/null)" ] && return 0
    copy_away "$1" "${cm:-none}" "$3" "$(cat "$2" 2> /dev/null)" || return 1
    say "WALK_STOP the copy $1 reads md5 ${cm:-none}, not the host md5 $(cat "$2" 2> /dev/null): $4"
    return 1
}

walk_copy() {
    [ -s "$1" ] && [ -f "$V/$2" ] || return 0
    if copy_check "$V/$2" "$1" "$3" "the walk ran on a binary whose copy reads wrong at its end"; then
        rm -f "${V:?}/$2"
        [ -z "$(ls -d "$V/$2" 2> /dev/null)" ] || copy_stuck "$V/$2"
    fi
    return 0
}

walk_flags() {
    nsq=0
    [ -e "$V/noscrob" ] && ! grep -Fqx noscrob "$S/dev" && nsq=1
    for x in $FL; do
        grep -Fqx -e "$x" "$S/dev" || rm -f "${V:?}/$x"
    done
    [ $nsq = 1 ] && pidof funeos > /dev/null && kill -HUP $(pidof funeos)
    walk_copy "$S/madebin" funeos "$B"
    walk_copy "$S/madegl" funeos-gl "$GL"
    [ -e "$S/nodev" ] && rmdir "$V" 2> /dev/null
    return 0
}

state_ok() {
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    for sk in index position queueRev shuffle repeat status; do
        [ "$(grep -o "\"$sk\":" "$1" | wc -l)" = 1 ] || return 1
    done
    for sk in index position queueRev; do
        grep -q "\"$sk\":[[:space:]]*[0-9]" "$1" || return 1
    done
    for sk in shuffle repeat status; do
        grep -q -E "\"$sk\":(\"[^\"]*\"|[^,}\"]*[,}])" "$1" || return 1
    done
    return 0
}

zero_keys() {
    for zk in volume headsetVolume; do
        if grep -q "\"$zk\":" "$1"; then
            sed -i "s/\"$zk\":[^,}]*/\"$zk\":0/" "$1"
        else
            sed -i "1s/^[[:space:]]*{/{\"$zk\":0,/" "$1"
        fi
    done
}

volume_read() {
    grep -q '"volume":0[,}]' "$D/state.json" && grep -q '"headsetVolume":0[,}]' "$D/state.json" && \
        state_ok "$D/state.json"
}

volume0() {
    state_ok "$D/state.json" || state_default
    zero_keys "$D/state.json"
    volume_read && return 0
    state_default
    volume_read
}

poweron_ok() {
    pwr='^[[:space:]]*(powerOn(Volume|Scale))[[:space:]]*=[[:space:]]*(.*[^[:space:]])[[:space:]]*$'
    pwt=$(tr '\000\001-\011\013-\037' ' ' 2> /dev/null < "$1") || {
        say "WALK_STOP $1 cannot be read, powerOnVolume and powerOnScale are not known to be 0"
        return 1
    }
    pwo=$(printf '%s\n' "$pwt" | LC_ALL=C sed -n -E "s/$pwr/\1=\3/p")
    while IFS= read -r pwl; do
        case ${pwl#*=} in
        *[!0]*)
            say "WALK_STOP $1 reads [$pwl], not 0 or empty: the player would start at it"
            return 1
            ;;
        esac
    done << EOF2
$pwo
EOF2
    return 0
}

ini_nl() {
    [ -z "$(tail -c 1 "$1" 2> /dev/null)" ] || echo >> "$1"
}

setkey() {
    sed -i "/^${1%%=*}=/d" "$D/settings.ini" 2> /dev/null
    ini_nl "$D/settings.ini"
    echo "$1" >> "$D/settings.ini"
}

walk_settings() {
    wk="saverMode=off screenOffSeconds=0 scrobble=off onlineLyrics=off onlinePhotos=off lyricsMode=off navBar=off navButton=search navOrder=backLeft gestures=on companion=off"
    case $RT in motion | npopen | pausehold | tiltprobe) wk="$wk saverLyricsScene=off saverBlur=off" ;; esac
    [ "$RT" = t3cold ] && wk="$wk accentOff=on"
    for kv in $wk; do
        setkey "$kv"
    done
}

changed() {
    f=$1
    if [ -e "$D/$f" ]; then
        [ -e "$S/trip/$f" ] || return 0
        cmp -s "$D/$f" "$S/trip/$f" && return 1
        return 0
    fi
    grep -Fqx -e "$f" "$S/trip.absent" && return 1
    return 0
}

person() {
    case $1 in */history.bin) [ -e "$S/real" ] && return 1 ;; esac
    case $1 in settings.ini | */pins.bin | */history.bin | */queue.bin | */books.bin | */lyroff.bin | */order.bin) return 0 ;; esac
    return 1
}

stash() {
    mkdir -p "${2%/*}" || return 1
    if [ "$3" = mv ]; then
        mv "$1" "$2" || return 1
    else
        cp -p "$1" "$2" || return 1
    fi
    case $2 in */state.json) zero_keys "$2" ;; esac
    return 0
}

walk_keys() {
    wkl="saverMode saverSeconds screenOffSeconds saverLyricsScene saverBlur saverFps scrobble onlineLyrics onlinePhotos
        lyricsMode navBar navButton navOrder gestures accentOff background backgroundDefault companion"
    for k in $wkl; do
        wkr=$(grep -c "^$k=" "$S/f/settings.ini" 2> /dev/null)
        [ "$(ini_n "$S/f/settings.ini" "$k")" = "${wkr:-0}" ] || {
            wkcount=1
            [ -e "$S/wkcount.hold" ] || echo "$KP/save/settings.ini" > "$S/wkcount.hold"
            say "WALK_STOP the save holds $k in a form a raw copy loses: the walk keys not copied back, the save and lock stay"
            return 1
        }
    done
    ini_nl "$D/settings.ini"
    for k in $wkl; do
        sed -i "/^$k=/d" "$D/settings.ini" || return 1
        grep "^$k=" "$S/f/settings.ini" 2> /dev/null >> "$D/settings.ini"
    done
    wkp=$(ini_get "$D/settings.ini" companionPhone)
    wkt=$(ini_get "$S/trip/settings.ini" companionPhone)
    wks=$(ini_get "$S/f/settings.ini" companionPhone)
    if [ -z "$wkp" ] && [ -z "$wkt" ] && [ -n "$wks" ]; then
        setkey "companionPhone=$wks" || return 1
        say "WALK_BT companionPhone back from the save in the kept settings.ini: the walk's own start left none and none was set after the trip"
    elif [ "$wkp" != "$wks" ]; then
        tkh=1
        true > "$S/token.hold" || return 1
        say "WALK_BT companionPhone in the kept settings.ini differs from the save's, kept as set$([ -d "$S/token" ] && echo ", the companion token stays aside")"
    fi
    return 0
}

kept_text() {
    [ -d "$S/token" ] && printf ', the companion token in %s' "$S/token"
    [ -d "$S/scrob" ] && printf ', the scrobble login in %s' "$S/scrob"
    return 0
}

restore() {
    [ -e "$S/done" ] || { say "WALK_RESTORE nothing saved in $S"; return 0; }
    if [ $stopfail = 1 ]; then
        urgent "funeos did not stop"
        walk_flags
        say "WALK_STOP the walk's stop failed after its noscrob write and before any other change: the walk's flags are removed with a HUP to the running player, no second stop; the fresh save is dropped"
        rm -rf "${S:?}"
        return 0
    fi
    [ -n "$NOBT" ] || { say "WALK_STOP WALK_NOBT names no phone: nothing restored, the save and the lock stay; run: $(rcmd)"; return 1; }
    if ! stop_player; then
        urgent "funeos did not stop"
        snapshot
        walk_flags
        made_drop madebin funeos
        made_drop madegl funeos-gl
        rm -f "${S:?}/nodev"
        [ -z "$copystuck" ] || say "WALK_STOP stuck in dev/: $cinfo; the" \
            "save and the lock stay, a rerun of the restore reads the copies again and holds while one is there"
        echo "$FL" | tr ' ' '\n' > "$S/dev"
        if pidof funeos > /dev/null; then
            urgent "state.json not zeroed, funeOS still runs"
        else
            volume0 || urgent "state.json did not read back volume and headsetVolume 0"
        fi
        if [ -z "$copystuck" ]; then
            rtext="the walk's dev binary, helper and flags are removed so a reset boots the image pair"
        else
            rtext="the walk's flags are removed and stuck in dev/: $cinfo"
        fi
        rtail="after the reset run: $(rcmd)"
        [ -z "$copystuck" ] || rtail="remove $copystuck by hand under the lock, then run: $(rcmd)"
        say "WALK_URGENT restore stop failed: $rtext, state.json zeroed when no funeOS runs, nothing else copied;" \
            "the save and the lock stay, the play logs in $S/f$(kept_text) and the walk keys in settings.ini;" \
            "$rtail"
        return 2
    fi
    if ! bt_down; then
        urgent "the Bluetooth stack is up with funeOS stopped"
        say "WALK_STOP restore: nothing copied with the Bluetooth stack up, the save and the lock stay$([ -d "$S/token" ] && echo ", the companion token in $S/token")$([ -d "$S/scrob" ] && echo ", the scrobble login in $S/scrob"); run: $(rcmd)"
        return 1
    fi
    ok=1
    rk=""
    tkh=0
    wkcount=0
    if grep -qx "gpu.pend absent" "$S/gpu.before" 2> /dev/null && [ -e "$D/gpu.pend" ]; then
        say "WALK_GPU CHANGED after the stop: gpu.pend [$(tr '\n' ' ' < "$D/gpu.pend")] left by the stopped player, absent in the save"
    fi
    KP=$W/kept/$(date +%Y%m%d-%H%M%S)
    if [ -e "$S/applied" ]; then
        say "WALK_RESTORE an earlier incomplete restore applied this save: no copies, only the flags, the binary and the volume"
    else
        files > "$S/set"
        qkept=0
        if [ -e "$S/trip.done" ]; then
            while read -r f; do
                case $f in */queue.bin) changed "$f" && qkept=1 ;; esac
            done < "$S/set"
        fi
        while read -r f; do
            case $f in
            phonetracks.bin | playlog.bin.phone)
                if [ $qkept = 1 ]; then
                    if [ -e "$S/f/$f" ]; then
                        stash "$S/f/$f" "$KP/save/$f" mv || ok=0
                    fi
                    if [ -e "$S/logs.aside" ]; then
                        sed -i "/ $f\$/d" "$S/logmd5" || ok=0
                        sed -i "/^$f\$/d" "$S/logabsent" || ok=0
                    fi
                    say "WALK_KEPT $f kept as it is beside a kept queue"
                    continue
                fi
                ;;
            esac
            if [ -e "$S/trip.done" ] && changed "$f"; then
                if person "$f"; then
                    [ "$f" = settings.ini ] && rk=kept
                    [ "$f" = settings.ini ] && [ -e "$D/settings.ini" ] && { walk_keys || { ok=0; tkh=1; true > "$S/token.hold"; }; }
                    if [ -e "$S/f/$f" ]; then
                        stash "$S/f/$f" "$KP/save/$f" mv || ok=0
                        say "WALK_KEPT $f changed after the trip, kept as it is; its copy from before the walk is in $KP/save/$f"
                    else
                        say "WALK_KEPT $f changed after the trip, kept as it is"
                    fi
                    continue
                fi
                if [ -e "$D/$f" ]; then
                    stash "$D/$f" "$KP/after/$f" cp || ok=0
                    say "WALK_KEPT $f changed after the trip and comes back from the save; its copy from after the trip is in $KP/after/$f"
                fi
            fi
            if [ -e "$S/f/$f" ]; then
                [ -d "$D/${f%/*}" ] || [ "${f%/*}" = "$f" ] || continue
                cp -p "$S/f/$f" "$D/$f" || ok=0
                [ "$f" = settings.ini ] && rk=copy
            elif grep -Fqx -e "$f" "$S/absent"; then
                if [ "$f" = state.json ]; then
                    state_default || ok=0
                else
                    rm -f "${D:?}/$f"
                fi
            fi
        done < "$S/set"
    fi
    [ -e "$S/applied" ] || logs_back || ok=0
    walk_flags
    slot_check
    gpu_back || ok=0
    case $RT in
    kill | sim)
        if [ -e "$S/gpu.before" ]; then
            ! gpu_moved || say "WALK_GPU CHANGED after the restore: before $(tr '\n' ';' < "$S/gpu.before") after $(tr '\n' ';' < "$S/gpu.after")"
        fi
        ;;
    esac
    dmd5_cmp
    if [ -n "$copystuck" ]; then
        urgent "restore: $copystuck could not be removed, funeos stays stopped"
        snapshot
        echo ok > "$S/applied"
        say "WALK_STOP restore: $copystuck could not be removed and stays in dev/: $cinfo; funeOS stays stopped," \
            "save and lock stay$(kept_text); remove $copystuck by hand under the lock, then run: $(rcmd)"
        return 1
    fi
    if [ -n "$srcaside" ]; then
        urgent "restore: the source moved aside ($srcaside) is left on the unit, funeos stays stopped"
        snapshot
        echo ok > "$S/applied"
        say "WALK_STOP restore: $sinfo stays on the unit, funeOS stays stopped, save and lock stay$(kept_text);" \
            "pull $srcaside, then remove it under the lock, then run: $(rcmd)"
        return 1
    fi
    if ! volume0; then
        urgent "state.json did not read back volume and headsetVolume 0, funeos stays stopped"
        snapshot
        echo ok > "$S/applied"
        say "WALK_STOP restore: state.json not zero, funeos stays stopped, save and lock stay$(kept_text); run: $(rcmd)"
        return 1
    fi
    if ! poweron_ok "$D/settings.ini"; then
        urgent "restore: powerOn value [$pwl] in $D/settings.ini, funeos stays stopped"
        snapshot
        echo ok > "$S/applied"
        say "WALK_STOP restore: powerOn above 0, funeOS stays stopped, save and lock stay$(kept_text); run: $(rcmd)"
        return 1
    fi
    if [ "$wkcount" = 1 ] || [ -e "$S/wkcount.hold" ]; then
        [ -e "$S/wkcount.hold" ] || echo "$KP/save/settings.ini" > "$S/wkcount.hold"
        urgent "restore: the walk keys not copied back, settings.ini is not as found, funeos stays stopped"
        snapshot
        echo ok > "$S/applied"
        say "WALK_STOP restore: the walk keys not copied back, funeOS stays stopped, save and lock stay$(kept_text)"
        wkp=$(cat "$S/wkcount.hold"); [ -e "$wkp" ] || wkp="$S/f/settings.ini"
        say "WALK_STOP with funeOS stopped put the walk keys back from $wkp, remove $S/wkcount.hold, run: $(rcmd)"
        return 1
    fi
    rb=$(bt_seen companionPhone)
    rl=$(bt_seen btLastPhone)
    rn=""
    if [ "$rb" = match ] || [ "$rl" = match ]; then
        rs=$S/f/settings.ini
        [ "$rk" = kept ] && rs=$KP/save/settings.ini
        [ "$(ini_get "$D/settings.ini" companion)" = off ] || setkey companion=off || ok=0
        if [ "$rk" = kept ]; then
            rn="settings.ini kept as left after the trip, companion=off "
        elif [ "$rk" = copy ] && [ "$(grep -v '^companion=' "$rs" 2> /dev/null | md5sum)" != "$(grep -v '^companion=' "$D/settings.ini" 2> /dev/null | md5sum)" ]; then
            ok=0
            say "WALK_BT settings.ini MISMATCH after the restore, want $rs outside companion="
        elif [ "$rk" = copy ]; then
            rn="settings.ini changed only in companion=off "
        fi
        if [ "$(ini_get "$rs" companion)" = off ]; then
            rn=""
            say "WALK_NOTE companion already off in the saved settings.ini: companionPhone $rb, btLastPhone $rl"
        else
            say "WALK_BT companion left off: companionPhone $rb, btLastPhone $rl${rn:+, ${rn% }}"
        fi
    fi
    scrob_back || ok=0
    tok_back || ok=0
    start_player || ok=0
    tok_kept "5 s after the start"
    scrob_kept "5 s after the start"
    if [ $ok = 1 ] && [ -e "$S/applied" ]; then
        if stash "$S/f" "$KP/save" mv; then
            say "WALK_KEPT the save the incomplete restore applied is in $KP/save"
        else
            ok=0
        fi
    fi
    if [ $ok = 1 ] && [ -e "$S/pl.keep" ] && [ -d "$S/pl" ]; then
        echo ok > "$S/applied"
        say "WALK_STOP the playlists set from before the walk is still in $S/pl: the save stays, marked applied; move the set out by hand, then run: $(rcmd)"
        return 1
    fi
    if [ $ok = 1 ]; then
        rm -rf "${S:?}"
        tok_kept "at WALK_RESTORED"
        scrob_kept "at WALK_RESTORED"
        say "WALK_RESTORED player $(pidof funeos) ${rn}$(grep -oE '"(status|position|volume|headsetVolume)":("[a-z]*"|[0-9]*)' "$D/state.json" 2> /dev/null | tr '\n' ' ')dev [$(ls "$V" 2>&1)]"
        return 0
    fi
    snapshot
    echo ok > "$S/applied"
    pidof funeos > /dev/null || urgent "funeos is not running after the restore"
    say "WALK_STOP restore incomplete (a copy or the start failed): the save is marked applied, so a later restore copies nothing and only puts back the flags, the binary and the volume; the save and the lock stay in $S"
    return 1
}

card_note() {
    case $1 in art/* | lyrics/* | a105-gpt/*/gpt-primary-34.img | a105-gpt/*/gpt-backup-33.img | a105-gpt/*/record.img) return 0 ;; esac
    return 1
}

card_check() {
    if [ ! -d "$C" ]; then
        say "WALK_CARD no $C"
        return 0
    fi
    find "$C" -type f -newer "$S/cardmark" > "$S/card.changed" 2> /dev/null
    cn=0
    ca=0
    while IFS= read -r cf; do
        if card_note "${cf#"$C"/}"; then
            ca=$((ca + 1))
            say "WALK_CARD cache $cf"
        else
            cn=$((cn + 1))
            say "WALK_CARD newer $cf"
        fi
    done < "$S/card.changed"
    [ $ca = 0 ] || say "WALK_CARD player caches and records: $ca files under $C/art, $C/lyrics and $C/a105-gpt newer than the save, a note"
    if [ $cn = 0 ]; then
        say "WALK_CARD unchanged under $C outside the player caches and records"
    else
        say "WALK_CARD CHANGED: $cn files under $C newer than the save outside the player caches and records"
    fi
}

gpu_moved() {
    gpu_state > "$S/gpu.after"
    grep -v '^gpu.pend ' "$S/gpu.before" > "$S/gpu.before.np"
    grep -v '^gpu.pend ' "$S/gpu.after" > "$S/gpu.after.np"
    ! cmp -s "$S/gpu.before.np" "$S/gpu.after.np"
}

changes() {
    [ -e "$S/gpu.before" ] || return 0
    if ! gpu_moved; then
        say "WALK_GPU unchanged: $(tr '\n' ';' < "$S/gpu.after") (gpu.pend is checked after the stop)"
    else
        case $RT in
        kill | sim) say "WALK_GPU moved by the $RT route: before $(tr '\n' ';' < "$S/gpu.before") after $(tr '\n' ';' < "$S/gpu.after"), checked again after the restore" ;;
        *) say "WALK_GPU CHANGED: before $(tr '\n' ';' < "$S/gpu.before") after $(tr '\n' ';' < "$S/gpu.after")" ;;
        esac
    fi
    if [ -e "$S/logs.aside" ]; then
        for f in $LOGS; do
            if [ -e "$D/$f" ]; then
                say "WALK_LOG $f written during the walk: $(($(wc -c < "$D/$f"))) bytes, the restore replaces it with the saved one"
            else
                say "WALK_LOG $f none written during the walk"
            fi
        done
    fi
    card_check
    if [ -e "$S/scrobble" ]; then
        sa=$(sl_sum)
        if [ "$sa" = "$(cat "$S/scrobble")" ]; then
            say "WALK_SCROBBLE unchanged: $SL $sa"
        else
            say "WALK_SCROBBLE CHANGED: $SL before [$(cat "$S/scrobble")] after [$sa]"
        fi
    fi
    pl_check || say "WALK_PLAYLISTS the move of the saved set to $W/kept failed, it stays in $S/pl"
}

release() {
    [ $fds = 1 ] || return 0
    if [ $tdown = 1 ]; then
        printf "$GU" >&3
        tdown=0
    fi
    for h in $held; do
        E=""
        rec 1 "${h#*:}" 0
        rec 0 0 0
        printf "$E" >&"${h%%:*}"
    done
    held=""
}

wait_quiet() {
    wp=""
    while ! quiet 60; do
        if [ -z "$wp" ] || [ $(($(up_s) - wp)) -ge 60 ]; then
            say "WALK_WAIT the touch IRQ moved in the last 60 s, someone is on the unit; the lock stays, noaudio and nullsink stay on so no PCM can open; waiting for 60 quiet seconds"
            wp=$(up_s)
        fi
    done
    say "WALK_QUIET 60 s without a touch"
    return 0
}

walk_alive() {
    [ "$1" != $$ ] && [ -r "/proc/$1/cmdline" ] && tr '\0' ' ' < "/proc/$1/cmdline" | grep -q 'a105-walk\.sh'
}

pid_start() {
    read -r pa pb pc pd pe pf pg ph pi pj pk pl pm pn po pp pq pr ps pt pu pv pw \
        2> /dev/null < "/proc/$1/stat" || return 1
    echo "$pv"
}

busy_gone() {
    read -r bp bs 2> /dev/null < "$LK/busypid"
    case $bp in
    '')
        [ ! -e "$LK/busy" ] || [ -e "$LK/held" ]
        return $?
        ;;
    *[!0-9]*)
        return 1
        ;;
    esac
    if [ -z "$bs" ]; then
        ! walk_alive "$bp"
        return $?
    fi
    if [ "$(pid_start "$bp")" = "$bs" ] && walk_alive "$bp"; then
        return 1
    fi
    return 0
}

rlock_take() {
    rv="$$ $(pid_start $$)"
    if [ -d "$LK/rlock" ] && [ ! -L "$LK/rlock" ]; then
        return 1
    fi
    rm -f "${LK:?}/rlock.$$"
    ln -s "$rv" "$LK/rlock.$$" 2> /dev/null || return 1
    for rx in "$LK/rlock" "$LK"/rlock.*; do
        [ -L "$rx" ] && [ "$rx" != "$LK/rlock.$$" ] || continue
        ro=$(readlink "$rx" 2> /dev/null)
        rp=${ro%% *}
        rs=${ro#* }
        case $rp in
        '' | *[!0-9]*)
            rm -f "${LK:?}/rlock.$$"
            return 1
            ;;
        esac
        if [ "$(pid_start "$rp")" = "$rs" ] && walk_alive "$rp"; then
            rm -f "${LK:?}/rlock.$$"
            return 1
        fi
        rm -f "${rx:?}"
    done
    return 0
}

take_lock() {
    shared=0
    mkdir "$LK" 2> /dev/null && return 0
    lo=$(cat "$LK/owner" 2> /dev/null)
    lp=$(cat "$LK/pid" 2> /dev/null)
    ll=$(cat "$LK/lent" 2> /dev/null)
    if [ "$mode" != restore ] && [ "$lo" = "$O" ] && [ -z "$lp" ] && { [ -e "$LK/held" ] || [ -e "$LK/busy" ]; }; then
        say "WALK_LOCK_HELD $O: another walk's state or run is marked in $LK"
        echo WALKDONE
        return 75
    elif [ "$mode" != restore ] && [ "$lo" = "$O" ] && [ -z "$lp" ] && [ -n "$LT" ] && [ "$ll" = "$LT" ]; then
        shared=1
        say "WALK_LOCK_SHARED $LK is lent to $O, the walk leaves it held"
    elif [ "$mode" != restore ] && [ "$lo" = "$O" ] && [ -z "$lp" ]; then
        say "WALK_LOCK_HELD $O: $LK is not lent to this walk"
        echo WALKDONE
        return 75
    elif [ "$mode" = restore ] && [ "$lo" = "$O" ] && [ -z "$lp" ] && { [ -e "$LK/held" ] || [ -e "$LK/busy" ]; }; then
        if ! rlock_take; then
            if [ -d "$LK/rlock" ] && [ ! -L "$LK/rlock" ]; then
                say "WALK_LOCK_HELD $LK/rlock is a directory an older restore left: remove it once no restore runs"
            else
                say "WALK_LOCK_HELD $O: another restore holds $LK/rlock"
            fi
            echo WALKDONE
            return 75
        fi
        if ! busy_gone; then
            rm -f "${LK:?}/rlock.$$"
            say "WALK_LOCK_HELD $O: the walk ${bp:-with no recorded pid} marked $LK/busy and is not known to be gone"
            echo WALKDONE
            return 75
        fi
        shared=1
        say "WALK_RESTORE in the shared lock $LK its walk held"
    else
        if [ "$mode" != restore ] || [ "$lo" != "$O" ]; then
            say "WALK_LOCK_HELD $lo"
            echo WALKDONE
            return 75
        fi
        case $lp in
        '' | *[!0-9]*)
            say "WALK_LOCK_HELD $O with no walk pid in $LK"
            echo WALKDONE
            return 75
            ;;
        esac
        if walk_alive "$lp"; then
            say "WALK_LOCK_HELD $O: the walk $lp is alive and restores by itself"
            echo WALKDONE
            return 75
        fi
        say "WALK_RESTORE takes over the lock its walk left, pid $lp is gone"
    fi
    return 0
}

deadman() {
    while walk_alive "$1" && [ ! -e "$S/deadman.off" ]; do
        nap 1000
    done
    [ -e "$S/real" ] && [ ! -e "$S/deadman.off" ] || return 0
    say "WALK_DEADMAN the walk $1 is gone with real output on: player stop, noaudio and nullsink, volume 0, player start"
    if ! stop_player; then
        if pidof funeos > /dev/null; then
            urgent "the dead man's state.json not zeroed, funeOS still runs"
        else
            volume0 || urgent "the dead man's state.json did not read back volume and headsetVolume 0"
        fi
        urgent "the dead man's stop failed, real output may still play"
        return 0
    fi
    true > "$V/noaudio" || urgent "the dead man's write of $V/noaudio failed, the player starts on real output at volume 0"
    true > "$V/nullsink" || urgent "the dead man's write of $V/nullsink failed, the player starts on real output at volume 0"
    volume0 || { urgent "the dead man's state.json not zero, funeos stays stopped"; return 0; }
    start_player
    say "WALK_DEADMAN done: player $(pidof funeos) $(grep -oE '"(volume|headsetVolume)":[[:space:]]*[0-9]*' "$D/state.json" 2> /dev/null | tr '\n' ' ')dev [$(ls "$V" | tr '\n' ' ')]$([ -d "$S/token" ] && echo ", the companion token stays in $S/token")$([ -d "$S/scrob" ] && echo ", the scrobble login stays in $S/scrob"); run: $(rcmd)"
}

dm_off() {
    [ -d "$S" ] && [ -s "$S/deadman.pid" ] || return 0
    true > "$S/deadman.off"
    dp=$(cat "$S/deadman.pid")
    if [ -r "/proc/$dp/cmdline" ] && tr '\0' ' ' < "/proc/$dp/cmdline" | grep -q ' deadman '; then
        kill "$dp" 2> /dev/null
        say "WALK_DEADMAN $dp stopped, the walk restores by itself"
    fi
    rm -f "${S:?}/deadman.pid"
}

csize() { [ -f "$1" ] && wc -c < "$1" || echo 0; }

crash_new() {
    [ -n "$cl0" ] && [ -d "$W" ] || return 0
    true > "$W/crash.new" && chmod 600 "$W/crash.new" || return 0
    if [ "$(csize "$D/crash.log.1")" = "$cl1" ] && [ "$(csize "$D/crash.log")" -ge "$cl0" ]; then
        tail -c +$((cl0 + 1)) "$D/crash.log" >> "$W/crash.new" 2> /dev/null
    else
        tail -c +$((cl0 + 1)) "$D/crash.log.1" >> "$W/crash.new" 2> /dev/null
        cat "$D/crash.log" >> "$W/crash.new" 2> /dev/null
    fi
    nb=$(grep -cE '^(exit|hang|stopkill) [0-9a-z]+ at ' "$W/crash.new")
    lb=$(awk '/^(exit|hang|stopkill) [0-9a-z]+ at / { s = "none"; p = "none"; pl = 0 } /^crash 1 / { pl = ($0 == "crash 1 funeos") }
        pl && $1 == "sig" { s = $2 } pl && $1 == "pc" { p = $2 } END { if (s != "") print "sig " s " pc " p }' "$W/crash.new")
    say "WALK_CRASH ${nb:-0}${lb:+ $lb}"
}

launcher_state() {
    lcp=$(cat "$T/funeos.launcher.lock/pid" 2> /dev/null)
    case $lcp in
    '' | *[!0-9]*)
        echo none
        return 0
        ;;
    esac
    if [ ! -d "/proc/$lcp" ]; then
        echo none
        return 0
    fi
    if ! { [ -r "/proc/$lcp/cmdline" ] && tr '\0' ' ' < "/proc/$lcp/cmdline" | grep -q 'funeos\.sh $'; }; then
        echo foreign
        return 0
    fi
    lcw=$(cat "$T/funeos-wdt.pid" 2> /dev/null)
    if [ -n "$lcw" ] && [ "$(cat "/proc/$lcw/comm" 2> /dev/null)" = funeos-wdt ]; then
        echo countdown
    else
        echo deadend
    fi
    return 0
}

dend_for() {
    case $1 in
    none) ;;
    foreign) dend=2 ;;
    *) dend=1 ;;
    esac
}

fin() {
    rc0=$?
    trap ':' INT TERM HUP
    release
    wt_flush
    case " $VR " in *" stop "*) parts_end ;; esac
    if [ "$mode" = walk ] && [ -n "$il" ] && [ -z "$WE" ]; then
        idscan end
        [ "$idn" = 1 ] &&
            say "WALK_IDENT a new unit id came up in the walk's log window"
    fi
    [ "$mode" = walk ] && [ $saved = 1 ] && pidof funeos > /dev/null && memline end
    dm_off
    [ $dm = 1 ] && umount /sys/kernel/debug && dm=0
    exec 3>&- 4>&- 5>&-
    fds=0
    hold_lock=0
    proof=0
    unmarked=0
    if [ $own = 1 ]; then
        [ "$mode" = walk ] && [ -d "$R" ] && frames "" "$R/zz-end.log" > /dev/null
        crash_new
        changes
        if [ -n "$I0" ] && [ "$(irq)" != "$I0" ] && [ $tripped = 0 ]; then
            tripped=1
            say "WALK_TOUCH the touch IRQ moved since the baseline ($I0 to $(irq))"
        fi
        if [ $saved = 1 ]; then
            if [ $stopfail = 1 ] || ! pidof funeos > /dev/null; then
                [ $tripped = 1 ] && say "WALK_NOTE funeos is down or did not stop: no trip snapshot and no touch wait, the restore runs now"
            elif [ $tripped = 1 ]; then
                snapshot
                if [ -e "$S/real" ]; then
                    say "WALK_TOUCH real output: no wait for quiet, the restore stops the player now"
                else
                    wait_quiet
                fi
            fi
            if ! restore; then
                hold_lock=1
                VR="$VR restore"
            fi
            [ $mdmade = 1 ] && rm -rf "${T:?}/motiondump"
        elif [ $keep = 1 ]; then
            hold_lock=1
        fi
        [ -z "$srcaside" ] || hold_lock=1
        proof=0
        if [ $hold_lock = 0 ]; then
            if [ $saved = 1 ] || [ "$mode" = restore ] || [ $pstarted = 1 ]; then
                start_marks || proof=1
            elif ! pidof funeos > /dev/null; then
                proof=1
                VR="$VR found-stopped"
                for hcf in hang.log crash.log; do
                    say "WALK_READ $D/$hcf last lines: $(tail -n 5 "$D/$hcf" 2> /dev/null | tr '\n' '|')"
                done
                fst=$(launcher_state)
                lcn=$(cat "$T/funeos.launcher.lock/pid" 2> /dev/null)
                if [ "$fst" = deadend ]; then
                    nap 6000
                    [ "$(launcher_state)" = deadend ] || fst=unclear
                fi
                dend_for "$fst"
                if ! poweron_ok "$D/settings.ini"; then
                    say "WALK_STOP funeOS was found stopped and settings.ini has powerOnVolume or powerOnScale above" \
                        "0: it stays stopped and the lock held, the hold runs funeos.sh stop if the launcher is" \
                        "proven and sets volume and headsetVolume to 0 in state.json; the owner sets the two to 0," \
                        "starts funeOS, then runs: $(rcmd)"
                elif [ "$fst" = none ]; then
                    say "WALK_NOTE funeOS was found stopped, no launcher runs and the lock is this walk's: the walk" \
                        "runs funeos.sh restart, as found"
                    stop_at=$(up_s)
                    if sh /usr/bin/funeos.sh restart < /dev/null 6>&- 8>&- && start_marks; then
                        proof=0
                    else
                        VR="$VR restart"
                        dend_for "$(launcher_state)"
                        say "WALK_STOP funeOS did not come up after funeos.sh restart: the lock and funeOS stay held"
                    fi
                elif [ "$fst" = foreign ]; then
                    say "WALK_STOP funeOS was found stopped and pid $lcn in the launcher lock is a live process" \
                        "not shown to be the launcher: no stop and no signal go to it, the lock stays; the owner" \
                        "reads the WALK_READ lines above, starts funeOS, then runs: $(rcmd)"
                elif [ "$fst" = deadend ]; then
                    say "WALK_STOP funeOS was found stopped with launcher $lcn alive and no watchdog petter in two" \
                        "reads 6 s apart, a dead end hold: the walk runs funeos.sh stop detached and holds, the lock" \
                        "stays; the owner reads the WALK_READ lines above, starts funeOS, then runs: $(rcmd)"
                else
                    say "WALK_STOP funeOS was found stopped with launcher $lcn alive: two reads do not agree on a" \
                        "dead end hold, and none tells a recovery countdown from a start in progress; the walk runs" \
                        "funeos.sh stop detached and holds, the lock stays; the owner reads the WALK_READ lines" \
                        "above, starts funeOS, then runs: $(rcmd)"
                fi
            fi
            [ $proof = 1 ] || kernel_ok || proof=1
            if [ $proof = 1 ]; then
                hold_lock=1
                VR="$VR proof"
            fi
        fi
        if [ $hold_lock = 1 ]; then
            say "WALK_LOCKED $LK stays with owner $O while walk state is on the unit"
            [ $shared = 0 ] || echo "$O" > "$LK/held" || { say "WALK_LOCKED cannot mark $LK/held"; unmarked=1; }
        elif [ $shared = 1 ]; then
            rm -f "$LK/busy" "$LK/busypid" "$LK/held"
        elif [ "$(cat "$LK/owner" 2> /dev/null)" = "$O" ] && [ "$(cat "$LK/pid" 2> /dev/null)" = $$ ]; then
            rm -rf "${LK:?}"
        fi
    fi
    [ -n "$ka" ] && say "WALK_LOG KEPT-ASIDE the cut walk's saved play logs are in $ka, the logs in $D were left as they are"
    if [ $hold_lock = 1 ]; then
        if [ $dend = 1 ]; then
            ( setsid sh /usr/bin/funeos.sh stop < /dev/null > /dev/null 2>&1 6>&- 8>&- & )
            di=0
            while [ "$(launcher_state)" != none ] && [ $di -lt 20 ]; do
                nap 1000
                di=$((di + 1))
            done
            hs=0
            [ "$(launcher_state)" = none ] || hs=1
        elif [ $dend = 2 ]; then
            hs=0
        else
            "$I" stop 6>&- 8>&-
            hs=$?
        fi
        [ -z "$copystuck$srcaside" ] || hold_wdt
        hct=${copystuck:+, stuck in dev/: $cinfo}
        [ -z "$srcaside" ] || hct="$hct, source moved aside: pull $srcaside ($sinfo), then remove it under the lock,"
        [ -z "$srcaside" ] || hct="$hct before any start"
        if [ $hs = 0 ]; then
            say "WALK_HOLD funeos stopped and the lock kept for the owner$hct:$VR"
        elif fp=$(pidof funeos); then
            urgent "funeos did not stop for the hold, pid $fp, the lock kept for the owner$hct"
        else
            say "WALK_HOLD the stop failed with funeos not running, the lock kept for the owner$hct:$VR"
        fi
        if pidof funeos > /dev/null; then
            urgent "state.json not zeroed, funeOS still runs"
        else
            volume0 || urgent "state.json not zero after the hold stop"
        fi
    fi
    verdict
    echo WALKDONE
    [ -n "$DONEFD" ] && { echo "$vline" >&8; echo WALKDONE >&8; }
    [ $hold_lock = 0 ] && return 0
    [ $unmarked = 0 ] || exit 75
    [ $rc0 = 0 ] || exit $rc0
    exit 3
}

Z='\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000'

ob() { E="$E\\$((($1 >> 6) & 3))$((($1 >> 3) & 7))$(($1 & 7))"; }

rec() {
    E="$E$Z"
    ob $(($1 & 255))
    ob $((($1 >> 8) & 255))
    ob $(($2 & 255))
    ob $((($2 >> 8) & 255))
    v=$(($3 & 0xffffffff))
    ob $((v & 255))
    ob $(((v >> 8) & 255))
    ob $(((v >> 16) & 255))
    ob $(((v >> 24) & 255))
}

cs() { echo "${1%.*}${1#*.}"; }

guard() {
    [ "$(irq)" = "$I0" ] && return 0
    say "WALK_STOP human touch, irq $I0 to $(irq), injection stopped"
    tripped=1
    snapshot
    exit 3
}

start_at() {
    tid=$((tid + 1))
    [ -n "$3" ] && tid=$3
    E=""
    rec 3 47 0
    rec 3 57 $tid
    rec 3 53 "$1"
    rec 3 54 "$2"
    rec 1 330 1
    rec 0 0 0
    GD=$E
    GM=""
}

move_to() {
    E=""
    rec 3 53 "$1"
    [ -n "$2" ] && rec 3 54 "$2"
    rec 0 0 0
    GM="$GM $E"
}

send() {
    g=$1
    nm=0
    tdown=1
    printf "$GD" >&3
    read -r t0 rest < /proc/uptime
    [ -n "${5:-}" ] && t0=$5
    for m in $GM; do
        nap "$((g))"
        printf "$m" >&3
        nm=$((nm + 1))
        [ $nm = 1 ] && read -r t1 rest < /proc/uptime
        g=$2
    done
    nap "$((g))"
    printf "${4:-$GU}" >&3
    read -r t2 rest < /proc/uptime
    xi=$t2
    tdown=0
    wtq="$wtq|s;$3;$1;$2;$nm;$t0;${t1:-0};$t2"
}

wt_flush() {
    [ -n "$wtq" ] || return 0
    wq=$wtq
    wtq=""
    echo "$wq" | tr '|' '\n' | while IFS=';' read -r wk wl ww wg wn w0 w1 w2; do
        case $wk in
        s)
            if [ "$wn" = 0 ]; then
                echo "$w2 WALK_TIME $wl: down to up $((($(cs "$w2") - $(cs "$w0")) * 10)) ms, want $ww"
            else
                echo "$w2 WALK_TIME $wl: down to first move $((($(cs "$w1") - $(cs "$w0")) * 10)) ms, want $ww; down to up $((($(cs "$w2") - $(cs "$w0")) * 10)) ms, want $((ww + wn * wg)); $wn moves"
            fi
            ;;
        k) echo "$w2 WALK_TIME $wl: press to release $((($(cs "$w2") - $(cs "$w0")) * 10)) ms, want $ww" ;;
        g) echo "$w2 WALK_TIME $wl $((($(cs "$w2") - $(cs "$w0")) * 10)) ms, want under $ww" ;;
        t) echo "$w2 WALK_TILT $wl: dump sent $((($(cs "$w2") - $(cs "$w0")) * 10)) ms after the down, $R/$wl.fb [$(cat "$R/$wl.state" 2> /dev/null)]" ;;
        esac
    done
}

row() {
    case $1 in
    music) echo 301 ;;
    bluetooth) echo 466 ;;
    playlists) echo 631 ;;
    history) echo 796 ;;
    apps) echo 961 ;;
    settings) echo 961 ;;
    esac
}

peek() { echo 685 692; }

home_at() {
    hf=""
    case $2 in
    top) swipe 90 400 90 1100 12 35 ;;
    end)
        swipe 90 1100 90 400 12 35
        hf=$1
        ;;
    esac
    kf=$keepfb
    keepfb=0
    shot "$1-home$2" home
    keepfb=$kf
    cp "$T/funeos.fb" "$R/home-last.fb" 2> /dev/null
    qp_is "$1-home$2" rest
}

home_few() { [ -n "$hf" ] && [ "$hf" = "$1" ] && echo ", Home shows five rows (home_view is five homePitch rows) and Settings is the last item in kHomeOrder, so after the swipe to the end it sits at 961 with five or more items and at 796 with four (no bluetooth, books, streaming or apps item)"; }

tap() {
    start_at "$1" "$2"
    move_to $(($1 + 1)) "$2"
    move_to "$1" "$2"
    send 14 14 "tap $1 $2"
}

cancel() {
    start_at "$1" "$2"
    move_to $(($1 + 90)) "$2"
    send 300 16 "cancel $1 $2"
}

hold() {
    start_at "$1" "$2"
    send "$3" 0 "hold $1 $2"
}

swipe() {
    x0=$1 y0=$2 x1=$3 y1=$4 k=$5 ms=${6:-14}
    start_at "$x0" "$y0"
    i=1
    while [ $i -le "$k" ]; do
        move_to $((x0 + (x1 - x0) * i / k)) $((y0 + (y1 - y0) * i / k))
        i=$((i + 1))
    done
    send "$ms" "$ms" "swipe $x0 $y0 $x1 $y1"
}

slide() {
    x0=$1 y0=$2 y1=$3 k=$4 ms=${5:-14}
    start_at "$x0" "$y0"
    i=1
    while [ $i -le "$k" ]; do
        move_to "$x0" $((y0 + (y1 - y0) * i / k))
        i=$((i + 1))
    done
    i=1
    while [ $i -le "$k" ]; do
        move_to "$x0" $((y1 + (y0 - y1) * i / k))
        i=$((i + 1))
    done
    send "$ms" "$ms" "slide $x0 $y0 $y1 and back"
}

key() {
    E=""
    rec 1 "$2" 1
    rec 0 0 0
    kp=$E
    E=""
    rec 1 "$2" 0
    rec 0 0 0
    kr=$E
    held="$1:$2"
    printf "$kp" >&"$1"
    read -r t0 rest < /proc/uptime
    nap "$((${3:-60}))"
    printf "$kr" >&"$1"
    read -r t2 rest < /proc/uptime
    xi=$t2
    held=""
    wtq="$wtq|k;key $2;${3:-60};0;0;$t0;0;$t2"
}

frames() {
    fl=${2:-$R/.slice}
    fe=$(logsize)
    fz=${fe##* }
    fa=${L%% *}
    fo=${L##* }
    if [ "$fa" = "${fe%% *}" ] && [ "$fz" -ge "$fo" ]; then
        tail -c +$((fo + 1)) "$G" | head -c $((fz - fo))
    else
        set -- "$1" $(ls -i "$G.1" 2> /dev/null)
        if [ "$fa" != 0 ] && [ "${2:-}" = "$fa" ]; then
            tail -c +$((fo + 1)) "$G.1" 2> /dev/null
        elif [ "$fa" != 0 ]; then
            if [ ! -e "$W/rot.$fa.$fo" ]; then
                true > "$W/rot.$fa.$fo"
                say "WALK_NOTE log rotated more than once since the mark, the read may miss lines" >&2
            fi
            cat "$G.1" 2> /dev/null
        fi
        head -c "$fz" "$G"
    fi > "$fl"
    grep -a "funeos: frames " "$fl"
    [ -n "$1" ] && grep -aE "funeos: prof(-frame)? " "$fl" > "$1"
    [ "$fl" = "$R/.slice" ] && rm -f "${R:?}/.slice"
    L=$fe
}

fault() {
    ev=$(grep -ac "funeos: pivot strip .* evicts " "$3")
    sed -n 's/^.*funeos: frames \([a-z0-9-]*\) run \([0-9]*\):.* held \([0-9]*\),.* begin50 \([0-9]*\),.*$/\1 \2 \3 \4/p' "$2" |
        while read -r lb rn hd b5; do
            case $lb in t5 | move | move-*) ;; *) continue ;; esac
            hl=$(grep -ac "funeos: gl cpu ${lb%%-*}: hold" "$3")
            say "WALK_FAULT $1 $lb run $rn: begin50 $b5, gl cpu hold lines $hl, strip evict $ev, held $hd"
        done
}

cpusnap() {
    {
        cg=$(pidof funeos-gl)
        read -r su _ < /proc/uptime
        echo "== uptime $su"
        echo "== stat"
        grep '^cpu' /proc/stat
        echo "== tasks $P"
        cat /proc/"$P"/task/*/stat
        if [ -n "$cg" ]; then
            echo "== gltasks $cg"
            cat /proc/"$cg"/task/*/stat
        fi
        if [ "$2" != idle ]; then
            for cq in 0 1 2 3; do
                cf=/sys/devices/system/cpu/cpu$cq/cpufreq
                echo "== cpu$cq cur"
                cat "$cf/scaling_cur_freq"
                echo "== cpu$cq rel"
                cat "$cf/related_cpus"
                echo "== cpu$cq tis"
                cat "$cf/stats/time_in_state"
                echo "== cpu$cq trans"
                cat "$cf/stats/total_trans"
            done
            for cz in /sys/class/thermal/thermal_zone0 /sys/class/thermal/thermal_zone1; do
                echo "== ${cz##*/} temp"
                cat "$cz/temp"
            done
            for cz in /sys/class/thermal/cooling_device*; do
                echo "== ${cz##*/} cur"
                cat "$cz/cur_state"
            done
            echo "== loadavg"
            cat /proc/loadavg
            echo "== status"
            grep -E '^(VmRSS|VmHWM)' "/proc/$P/status"
        fi
    } > "$1" 2> /dev/null
}

stnow() {
    rm -f "${T:?}/funeos.state"
    kill -USR1 "$(pidof funeos)"
    i=0
    while [ ! -s "$T/funeos.state" ] && [ $i -lt 30 ]; do
        nap 100
        i=$((i + 1))
    done
    st=$(cat "$T/funeos.state" 2> /dev/null)
}

parts_read() {
    awk '
    /funeos: gl frame / && / parts, / && / target [0-9]+$/ {
        t = $NF
        p = $0
        sub(/ parts, .*$/, "", p)
        sub(/^.* /, "", p)
        all++
        if (p + 0 >= 2) {
            n++
            cov[t]++
        }
    }
    END {
        s = ""
        for (i = 0; i < 64; i++)
            if ((i "") in cov)
                s = s " " i ":" cov[i ""]
        print n + 0 "|" all + 0 "|" s
    }'
}

parts_wait() {
    if [ "$xb" = 0 ]; then
        xv=skipped
        return 0
    fi
    while :; do
        xr=$(since "$xw" | parts_read)
        xn=${xr%%|*}
        xp=${xr#*|}
        xp=${xp%%|*}
        upms
        if [ "$xn" -gt 0 ]; then
            xv="met, $xn split posts, $((um - xa)) ms after the input"
            return 0
        fi
        if [ "$xp" -ge "$xb" ] || [ $((um - xa)) -ge 15000 ]; then
            xv=none
            [ "$xp" -gt 0 ] && xv="short, $xp posts, none split"
            return 0
        fi
        nap 250
    done
}

parts_end() {
    [ -n "$xl" ] || return 0
    xr=$(since "$xl" | parts_read)
    xs=${xr##*|}
    xl=""
    say "WALK_PARTS targets:${xs:- none}"
    return 0
}

shot() {
    name=$1 page=$2 over=${3:-none} pivot=${4:--} screen=${5:-on} settle=${6:-${WALK_SETTLE_MS:-2000}} saver=${7:-off}
    xb=${8:-10}
    n=$((n + 1))
    k=$n
    [ $n -lt 10 ] && k=0$n
    upms
    xa=$um
    [ -n "$xi" ] && xa=$((${xi%.*}${xi#*.} * 10))
    xi=""
    nap "$((settle))"
    xw=$(logsize)
    parts_wait
    cpusnap "$R/$k-$name.cpu"
    guard
    wt_flush
    stnow
    [ "$keepfb" = 1 ] && cp "$T/funeos.fb" "$R/$k-$name.fb" 2> /dev/null
    echo "$st" > "$R/$k-$name.state"
    frames "$R/$k-$name.prof" "$R/$k-$name.log" > "$R/$k-$name.frames"
    say "STEP $k $name: $st"
    say "WALK_PARTS $k $name: parts wait: $xv"
    sed 's/^/  /' "$R/$k-$name.frames"
    fault "$k-$name" "$R/$k-$name.frames" "$R/$k-$name.log"
    pid_is "$name"
    if [ "$settle" -ge 2000 ]; then
        cpusnap "$R/$k-$name.idle0" idle
        nap 1000
        cpusnap "$R/$k-$name.idle" idle
    fi
    for want in "page $page" "overlay $over" "screen $screen" "saver $saver"; do
        case " $st " in *" $want "*) ;; *) say "WALK_STOP $name: want $want$(hold_on)$(home_few "$name")"; exit 4 ;; esac
    done
    [ "$pivot" = - ] && return 0
    case " $st " in *" pivot $pivot "*) ;; *) say "WALK_STOP $name: want pivot $pivot$(hold_on)"; exit 4 ;; esac
}

pid_is() {
    pn=$(pidof funeos)
    [ "$pn" = "$P" ] && return 0
    say "WALK_STOP $1: player $P gone, now [$pn]"
    since "$gl0" | grep -a "funeos.sh\[[0-9]*\]: exit " | tail -n 1 | sed 's/^/  /'
    exit 4
}

np_home() {
    tap 78 73
    nap "$((${WALK_SETTLE_MS:-2000}))"
    stnow
    case " $st " in
    *" page queue "*)
        say "WALK_NOTE $1: the back from Now Playing landed on the queue, which the idle return left under Now Playing; back to Now Playing, then back to Home"
        swipe 14 700 434 700 12 35
        shot "$1-q" nowplaying
        tap 78 73
        ;;
    esac
}

pcm_closed() {
    np=0
    for f in /proc/asound/card1/pcm*p/sub0/status; do
        [ -e "$f" ] || continue
        np=$((np + 1))
        [ "$(cat "$f")" = closed ] || { say "WALK_STOP PCM open: $f reads $(head -n 1 "$f")"; exit 4; }
    done
    [ $np -gt 0 ] || { say "WALK_STOP no /proc/asound/card1/pcm*p/sub0/status to check"; exit 4; }
    return 0
}

noplay() {
    since "$lg" | grep -aq "funeos: playing$" || { win_ok "$lg" "$1"; return 0; }
    say "WALK_STOP $1: a 'funeos: playing' line since the step's mark, playback started"
    exit 4
}

played() {
    since "$lg" | grep -aq "funeos: playing$" || return 0
    say "WALK_NOTE $1: playback started (silent: noaudio and nullsink)"
}

upnote() {
    [ -e "$V/upprobe" ] || return 0
    since "$lg" | grep -aq "funeos: upprobe " || say "WALK_NOTE no upprobe line after $1"
}

pcm_state() {
    for f in /proc/asound/card1/pcm*p/sub0/status; do
        [ -e "$f" ] && echo "${f#/proc/asound/card1/} $(head -n 1 "$f")"
    done | tr '\n' ';'
}

isnum() {
    case $1 in '' | *[!0-9]*) return 1 ;; esac
    return 0
}

path_ok() {
    case $2 in
    *.m4a | *.M4A | *.flac | *.FLAC) ;;
    *) say "WALK_STOP $1: $2 is not m4a or FLAC, real output plays only those"; exit 4 ;;
    esac
}

queue_parse() {
    od -A n -t u1 -v "$1" | LC_ALL=C awk '
    function u(p) { return b[p] + 256 * b[p + 1] + 65536 * b[p + 2] + 16777216 * b[p + 3] }
    { for (i = 1; i <= NF; i++) b[nb++] = $i }
    END {
        m = sprintf("%c%c%c%c", b[0], b[1], b[2], b[3])
        if (m == "FDQ1") sp = 0
        else if (m == "FDQ2" || m == "FDQ3") sp = 8
        else { print "error magic [" m "]"; exit 1 }
        e = nb - 4
        if (e < 16) { print "error short"; exit 1 }
        c = u(12)
        p = 16
        print "count " c
        for (k = 0; k < c; k++) {
            if (p + 4 > e) { print "error short at entry " k; exit 1 }
            l = u(p)
            p += 4
            if (p + l + sp > e) { print "error short at entry " k; exit 1 }
            t = ""
            for (j = 0; j < l; j++) t = t sprintf("%c", b[p + j])
            print "path " t
            p += l + sp
        }
    }'
}

queue_ok() {
    qw=$1
    qf=""
    qc=0
    for f in "$D"/cards/*/queue.bin; do
        [ -s "$f" ] || continue
        qf=$f
        qc=$((qc + 1))
    done
    [ $qc = 1 ] || { say "WALK_STOP $qw: want one card's queue.bin, have $qc"; exit 4; }
    queue_parse "$qf" > "$R/queue.txt" || { say "WALK_STOP $qw: $qf does not read as a queue: $(tail -n 1 "$R/queue.txt")"; exit 4; }
    qn=$(sed -n 's/^count //p' "$R/queue.txt")
    sed -n 's/^path //p' "$R/queue.txt" > "$R/queue.paths"
    if ! isnum "$qn" || [ "$qn" -le 0 ] || [ "$(wc -l < "$R/queue.paths")" -ne "$qn" ]; then
        say "WALK_STOP $qw: $qf holds [$qn] tracks, $(wc -l < "$R/queue.paths") paths read"
        exit 4
    fi
    while IFS= read -r qp; do
        path_ok "$qw" "$qp"
    done < "$R/queue.paths"
    say "WALK_PLAY $qw queue: $qn tracks, every one m4a or FLAC ($qf)"
}

wait_log() {
    nap 2000
    wl=2
    while ! since "$1" | grep -aq "$2" && [ $wl -lt "$3" ]; do
        nap 1000
        guard
        wl=$((wl + 1))
    done
    since "$1" | grep -aq "$2"
}

vol_live() {
    wait_log "$gl0" "funeos: volume [0-9]* (" 10
    vl=$(since "$gl0" | grep -a "funeos: volume [0-9]* (" | tail -n 1)
    case $vl in
    *"funeos: volume 0 ("*) say "WALK_PLAY $1: the player's start line [${vl#*funeos: }]" ;;
    *) say "WALK_STOP $1: want the player's start line 'funeos: volume 0 (', have [${vl#*funeos: }]"; exit 4 ;;
    esac
}

real_on() {
    queue_ok real-queue
    true > "$S/real" || { say "WALK_STOP the write of $S/real failed"; exit 5; }
    setsid sh "$ME" deadman $$ > "$W/deadman.log" 2>&1 < /dev/null 6>&- 8>&- &
    echo $! > "$S/deadman.pid"
    say "WALK_PLAY real output: the dead man $(cat "$S/deadman.pid") stops playback if the walk $$ dies"
    stop_player || { say "WALK_STOP funeos did not stop for real output"; exit 5; }
    rm -f "${V:?}/noaudio" "${V:?}/nullsink"
    volume0 || { say "WALK_STOP $D/state.json does not read as zero before real output"; exit 5; }
    idscan
    gl0=$(logsize)
    start_player || { say "WALK_STOP funeos not up for real output"; exit 5; }
    P=$(pidof funeos)
    X=$(readlink "/proc/$P/exe")
    if [ -n "$B" ]; then
        case $X in */dev/funeos) ;; *) say "WALK_STOP WALK_BIN installed but funeos runs $X for real output"; exit 5 ;; esac
    fi
    quiet 15 || { tripped=1; say "WALK_STOP the touch IRQ moved in the 15 s after the real output start"; exit 3; }
    I0=$(irq)
    vol_live real-start
    wait_log "$gl0" "funeos: restored [0-9]* tracks" 15 ||
        { say "WALK_STOP real-start: no 'funeos: restored' line, the queue did not come back"; exit 4; }
    queue_ok real-start
    gpu_wait
    wake
    home_from_np real-start
    shot real-start home
    pcm_closed
    lg=$(logsize)
    key 4 164 60
    wait_log "$lg" "funeos: playing$" 10 || { say "WALK_STOP real-play: no 'funeos: playing' line after the play key"; exit 4; }
    nap 2000
    since "$lg" | grep -a "funeos: track " | tail -n 1 | sed 's/^/  /'
    say "WALK_PLAY real output playing: $(pcm_state)"
}

cable() {
    [ "$(cat "$CH" 2> /dev/null)" = 1 ] || { say "WALK_STOP charger offline ($CH reads $(cat "$CH" 2> /dev/null)), no power tap"; exit 4; }
}

outside() {
    set -- $(sed -n 's/.* rect \([0-9]*\) \([0-9]*\) \([0-9]*\) \([0-9]*\)$/\1 \2 \3 \4/p' "$R/$(printf '%02d' $n)-$1.state")
    [ $# = 4 ] || { say "WALK_STOP no overlay rect in the state line"; exit 4; }
    ox=360
    if [ "$2" -gt 240 ]; then
        oy=$(($2 / 2))
    elif [ "$4" -lt 1040 ]; then
        oy=$((($4 + 1238) / 2))
    else
        say "WALK_STOP no safe point outside the overlay rect $1 $2 $3 $4"
        exit 4
    fi
}

pivot_now() { sed -n 's/.* pivot \([0-9]*\) .*/\1/p' "$R/$(printf '%02d' $n)-$1.state"; }

qp_is() {
    case " $(cat "$R/$(printf '%02d' $n)-$1.state" 2> /dev/null) " in
    *" qp $2 "*) ;;
    *) say "WALK_STOP $1: want qp $2"; exit 4 ;;
    esac
}

wake() {
    rm -f "${T:?}/funeos.state"
    kill -USR1 "$(pidof funeos)"
    nap 1000
    case " $(cat "$T/funeos.state" 2> /dev/null) " in
    *" screen off "*)
        cable
        key 5 116 80
        nap 2000
        I0=$(irq)
        say "WALK_WAKE power tap, the screen was off"
        ;;
    esac
}

np_settle() {
    case " $st " in *" phase nowplaying-in "*) ;; *) return 0 ;; esac
    upms
    ns0=$um
    while :; do
        nap 100
        stnow
        upms
        case $st in *" phase nowplaying-in "* | "") ;; *) say "WALK_NOTE $1: Now Playing's enter settled $((um - ns0)) ms after the first read: $st"; return 0 ;; esac
        [ $((um - ns0)) -lt 3000 ] || break
    done
    say "WALK_STOP $1: Now Playing's enter still moving 3 s after the first read, have [$st]$(hold_on)"
    exit 4
}

home_from_np() {
    stnow
    np_settle "$1"
    for want in "page nowplaying" "overlay none" "screen on" "saver off"; do
        case " $st " in *" $want "*) ;; *) return 0 ;; esac
    done
    say "WALK_NOTE $1: the player opened on Now Playing, back at 78 73"
    bk=1
    while [ $bk -le 3 ]; do
        [ $bk -gt 1 ] && say "WALK_NOTE $1: still on Now Playing after back $((bk - 1)) (the lyrics view takes one back of its own), back $bk at 78 73"
        tap 78 73
        nap 1000
        nb=0
        while [ $nb -lt 5 ]; do
            nap 1000
            guard
            stnow
            case " $st " in *" page home "*) return 0 ;; esac
            nb=$((nb + 1))
        done
        case " $st " in *" page nowplaying "*" overlay none "*) ;; *) break ;; esac
        bk=$((bk + 1))
    done
    [ $bk -gt 3 ] && bk=3
    say "WALK_STOP $1: want page home after $bk backs, have [$st]$(hold_on)"
    exit 4
}

walk() {
    wake
    home_from_np start
    shot start home
    gpu_wait
    swipe 360 900 360 600 6
    shot home-drag home
    swipe 150 1000 600 1000 16
    shot t6-open home
    qp_is t6-open front
    swipe 660 700 210 700 16
    shot t6-close home
    qp_is t6-close rest
    home_at t2-hub top
    tap 400 "$(row music)"
    shot t2-hub hub
    p=$(pivot_now t2-hub)
    [ "$p" -lt 5 ] || { say "WALK_STOP hub on pivot $p, the walk wants one to its right"; exit 4; }
    swipe 560 700 160 700 12 35
    shot t5-left hub none $((p + 1))
    swipe 160 700 560 700 12 35
    shot t5-right hub none "$p"
    while [ "$p" -lt 3 ]; do
        swipe 560 700 160 700 12 35
        p=$((p + 1))
        shot "t5-to-$p" hub none "$p"
    done
    while [ "$p" -gt 3 ]; do
        swipe 160 700 560 700 12 35
        p=$((p - 1))
        shot "t5-to-$p" hub none "$p"
    done
    tap 360 540
    shot t7-song nowplaying
    pcm_closed
    swipe 570 450 210 450 4 16
    shot t9 nowplaying
    tap 360 1160
    shot f4 nowplaying
    nap 6000
    shot f5 nowplaying
    tap 180 1034
    shot t11 queue
    swipe 14 700 434 700 12 35
    shot t11-back nowplaying
    swipe 360 8 360 300 4 20
    shot pulldown-open nowplaying pulldown
    swipe 360 300 360 8 4 20
    shot pulldown-close nowplaying
    if [ "$K" = 1 ]; then
        pcm_closed
        key 4 115
        key 4 115
        shot f10-up nowplaying volume - on 700
        pcm_closed
        nap 3000
        shot f10-gone nowplaying
    fi
    tap 78 73
    shot t8 hub
    swipe 360 1100 360 500 8 10
    shot fling hub none 3
    cancel 300 700
    shot f3-cancel hub none 3
    hold 360 700 900
    shot t12-open hub sheet
    swipe 14 700 434 700 12 35
    shot t12-close hub none 3
    lg=$(logsize)
    swipe 14 700 434 700 12 35
    shot t4-home home
    upnote t4-home
    home_at t3-settings end
    tap 300 "$(row settings)"
    shot t3-settings settings
    swipe 560 700 160 700 12 35
    shot t5-settings settings
    swipe 14 700 434 700 12 35
    shot t4-settings home
    if [ "$K" = 1 ]; then
        cable
        key 5 116 2300
        shot t13-open home dialog
        outside t13-open
        say "WALK_TAP t13 close at $ox $oy, outside the dialog rect"
        tap "$ox" "$oy"
        shot t13-close home
        cable
        key 5 116 80
        shot t19-off home none - off
        I0=$(irq)
        cable
        key 5 116 80
        nap 2000
        I0=$(irq)
        shot t19-on home
    fi
}

num() { echo "$1" | sed -n 's/[^0-9]*\([0-9][0-9]*\).*/\1/p'; }

snap() {
    sp=$(pidof funeos)
    sg=$(pidof funeos-gl)
    grep -q " /sys/kernel/debug debugfs" /proc/mounts || { mount -t debugfs none /sys/kernel/debug && dm=1; }
    gc=$({ tr -s ' \t' ' ' < /sys/kernel/debug/gc/meminfo; } 2> /dev/null | grep -m1 Used | tr -d '\n')
    [ $dm = 1 ] && umount /sys/kernel/debug && dm=0
    pz=""
    [ -e "$D/gpu.pend" ] && pz=$(wc -c < "$D/gpu.pend")
    v_pfd=$(ls "/proc/$sp/fd" 2> /dev/null | wc -l)
    v_hfd=$(ls "/proc/$sg/fd" 2> /dev/null | wc -l)
    v_anon=$(grep RssAnon "/proc/$sp/status" 2> /dev/null | tr -s ' \t' ' ' | cut -d' ' -f2)
    v_hrss=$(grep VmRSS "/proc/$sg/status" 2> /dev/null | tr -s ' \t' ' ' | cut -d' ' -f2)
    v_hpeak=$(grep VmPeak "/proc/$sg/status" 2> /dev/null | tr -s ' \t' ' ' | cut -d' ' -f2)
    v_cma=$(grep CmaFree /proc/meminfo | tr -s ' ' | cut -d' ' -f2)
    v_gc=$(num "$gc")
    echo "SNAP $1 $(cut -d' ' -f1 /proc/uptime) p $sp h $sg pfd $v_pfd hfd $v_hfd statm [$(cut -d' ' -f2,3 "/proc/$sp/statm" 2> /dev/null)] anon $v_anon hrss $v_hrss cma $v_cma gc [$gc] pend [$(cat "$D/gpu.pend" 2> /dev/null)] pendsize $pz hpeak $v_hpeak"
    if [ "$1" = start ]; then
        d_pfd=$v_pfd d_hfd=$v_hfd d_anon=$v_anon d_hrss=$v_hrss d_cma=$v_cma d_gc=$v_gc
    fi
}

dlt() {
    if [ -n "$2" ] && [ -n "$3" ]; then
        echo "$1 $2 to $3 ($(($3 - $2)))"
    else
        echo "$1 $2 to $3"
    fi
}

drift() {
    say "WALK_DRIFT $(dlt pfd "$d_pfd" "$v_pfd"), $(dlt hfd "$d_hfd" "$v_hfd"), $(dlt anon "$d_anon" "$v_anon") kB, $(dlt hrss "$d_hrss" "$v_hrss") kB, $(dlt cma "$d_cma" "$v_cma") kB, $(dlt gc "$d_gc" "$v_gc") B; helper VmPeak $v_hpeak kB"
}

since() {
    mi=${1%% *}
    mo=${1##* }
    if [ "$mi" = 0 ]; then
        cat "$G" 2> /dev/null
        return 0
    fi
    set -- $(ls -i "$G" 2> /dev/null)
    if [ "${1:-}" = "$mi" ]; then
        tail -c +$((mo + 1)) "$G"
        return 0
    fi
    set -- $(ls -i "$G.1" 2> /dev/null)
    if [ "${1:-}" = "$mi" ]; then
        tail -c +$((mo + 1)) "$G.1"
    else
        if [ ! -e "$W/rot.$mi.$mo" ]; then
            true > "$W/rot.$mi.$mo"
            say "WALK_NOTE log rotated more than once since the mark, the read may miss lines" >&2
        fi
        cat "$G.1" 2> /dev/null
    fi
    cat "$G"
}

idscan() {
    [ -n "$il" ] || return 0
    if since "$il" | grep -aq "funeos: ident: .*a new unit id"; then
        idn=1
    elif [ "${1:-}" = end ]; then
        [ ! -e "$W/rot.${il%% *}.${il##* }" ] ||
            say "WALK_IDENT unknown: the log rotated more than once since its mark, a new unit id line may be in the lost part"
    else
        win_ok "$il" ident
    fi
    il=$(logsize)
    return 0
}

logsize() {
    set -- $(ls -i "$G" 2> /dev/null)
    li=${1:-0}
    lz=$(wc -c < "$G" 2> /dev/null || echo 0)
    set -- $(ls -i "$G" 2> /dev/null)
    if [ "${1:-0}" != "$li" ]; then
        li=${1:-0}
        lz=$(wc -c < "$G" 2> /dev/null || echo 0)
    fi
    echo "$li $lz"
}

win_ok() {
    [ -e "$W/rot.${1%% *}.${1##* }" ] || return 0
    say "WALK_STOP $2: the log rotated more than once since its mark, a line this check wants absent may be in the lost part"
    exit 4
}

gl_up() {
    gh=$(pidof funeos-gl)
    [ -n "$gh" ] || return 1
    since "$gl0" | grep -aqE "funeos: gl (init failed|off)" && return 1
    win_ok "$gl0" gl-up
    since "$gl0" | grep -aq "funeos: gl up" && return 0
    [ "$gh" = "$gh0" ] && [ $(($(up_s) - gh0at)) -ge 3 ] && return 0
    [ "$gh" = "$gh0" ] || { gh0=$gh; gh0at=$(up_s); }
    return 1
}

gl_mode() {
    set -- $(ls -ln "$V/funeos-gl" 2> /dev/null)
    [ "$1 $3 $4" = "-rwxr-x--- 0 $GID" ]
}

gl_check() {
    if [ -e "$V/funeos-gl" ] && ! gl_mode; then
        say "WALK_STOP $1: $V/funeos-gl reads [$(ls -ln "$V/funeos-gl" 2>&1)], want -rwxr-x--- 0 $GID"
        exit 5
    fi
    go=$(since "$gl0" | grep -a "funeos: gl off" | head -n 1)
    [ -z "$go" ] && { win_ok "$gl0" "$1"; return 0; }
    say "WALK_STOP $1: a gl off line since this start [$go]"
    exit 5
}

gpu_wait() {
    i=0
    gh0=
    gh0at=0
    while ! gl_up && [ $i -lt 10 ]; do
        nap 1000
        i=$((i + 1))
    done
    hg=$(pidof funeos-gl)
    if ! gl_up; then
        say "WALK_STOP no funeos-gl helper up since the start, the $RT route needs the GPU: $(gpu_state | tr '\n' ';')"
        since "$gl0" | grep -a "funeos: gl " | sed 's/^/  /'
        [ -z "$GL" ] || say "  $(ls -ln "$V/funeos-gl" 2>&1)"
        exit 4
    fi
    case $hg in *" "*) say "WALK_STOP more than one funeos-gl: $hg"; exit 4 ;; esac
    hx=$(readlink "/proc/$hg/exe")
    wx=$(readlink -f /usr/bin/funeos-gl)
    [ -z "$GL" ] || wx=$(readlink -f "$V/funeos-gl")
    [ -n "$hx" ] && [ "$hx" = "$wx" ] || { say "WALK_STOP the helper $hg runs [$hx], want $wx"; exit 4; }
    if [ -n "$GL" ] && [ "$(md5sum "$wx" | cut -d' ' -f1)" != "$(cat "$S/madegl")" ]; then
        say "WALK_STOP $wx is not the WALK_GL copy"
        exit 4
    fi
    gl_check gpu-up
    say "WALK_GPU_UP helper $hg exe $hx"
}

restart() {
    stop_player || { say "WALK_STOP funeos did not stop for the restart"; exit 5; }
    bt_down || { say "WALK_STOP the Bluetooth stack is up after the restart's stop, nothing else changed"; exit 5; }
    [ -z "$1" ] || true > "$V/$1" || { say "WALK_STOP the write of $V/$1 failed"; exit 5; }
    [ -n "$2" ] && setkey "$2"
    [ -n "$3" ] && setkey "$3"
    volume0 || { say "WALK_STOP $D/state.json does not read as zero after the restart write"; exit 5; }
    idscan
    gl0=$(logsize)
    start_player || { say "WALK_STOP funeos not up after the restart"; exit 5; }
    P=$(pidof funeos)
    X=$(readlink "/proc/$P/exe")
    if [ -n "$B" ]; then
        case $X in */dev/funeos) ;; *) say "WALK_STOP WALK_BIN installed but funeos runs $X after the restart"; exit 5 ;; esac
    fi
    quiet 15 || { tripped=1; say "WALK_STOP the touch IRQ moved in the 15 s after the restart, someone is on the unit"; exit 3; }
    hold_ok restart
    I0=$(irq)
    say "WALK_RESTART player $P exe $X helper $(pidof funeos-gl)"
}

want() {
    [ "$1" = "$2" ] && return 0
    say "WALK_STOP $3: want $2, have $1"
    exit 4
}

lost_check() {
    nap 3000
    want "$(pidof funeos)" "$pp" "$1 player pid"
    [ -z "$(pidof funeos-gl)" ] || { say "WALK_STOP $1: a helper $(pidof funeos-gl) runs after the $2"; exit 4; }
    since "$lg" | grep -a "funeos: gl " > "$R/$1.gl"
    sed 's/^/  /' "$R/$1.gl"
    grep -aq "$3" "$R/$1.gl" || { say "WALK_STOP $1: no '$3' in the log"; exit 4; }
    want "$(gfail)" "$4" "$1 gpufail count"
    say "WALK_KILL $1: $(gpu_state | tr '\n' ';')"
}

soak() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    gpu_wait
    [ "$PL" = real ] && real_on
    snap start
    j=0
    while [ $j -lt 100 ]; do
        kit swrfd14 quick
        if [ $((j % 5)) = 4 ]; then
            kit swlfd14
        else
            kit swlfd14 quick
        fi
        swipe 360 900 360 600 6
        look home-up
        swipe 360 600 360 900 6
        look home-down
        j=$((j + 1))
        [ $((j % 10)) = 0 ] && snap "pans$((j * 2))"
    done
    snap end
    drift
}

pans() {
    wake
    home_from_np start
    shot start home
    gpu_wait
    [ "$PL" = real ] && real_on
    snap start
    j=0
    while [ $j -lt 10 ]; do
        kit swrfd14
        kit swlfd14
        j=$((j + 1))
    done
    swipe 360 900 360 600 6
    shot home-scroll home
    swipe 360 600 360 900 6
    shot home-back home
    snap end
    drift
}

kill_route() {
    wake
    home_from_np start
    shot start home
    gpu_wait
    snap start
    kit swrfd14
    ref=$R/$(printf '%02d' $n)-swrfd14.fb
    kit swlfd14
    pp=$(pidof funeos)
    f0=$(gfail)
    lg=$(logsize)
    say "WALK_KILL at rest: kill -$KS the helper $(pidof funeos-gl), gpufail $f0"
    kill -"$KS" "$(pidof funeos-gl)"
    lost_check kill-rest kill "gl helper exit" "$f0"
    [ -e "$T/gpuhung" ] || { say "WALK_STOP kill-rest: no gpuhung after the helper exit"; exit 4; }
    home_at kill-hub top
    tap 400 "$(row music)"
    shot kill-hub hub
    p=$(pivot_now kill-hub)
    [ "$p" -lt 5 ] || { say "WALK_STOP hub on pivot $p, the kill route wants one to its right"; exit 4; }
    swipe 560 700 160 700 12 35
    shot kill-pivot hub none $((p + 1))
    swipe 14 700 434 700 12 35
    shot kill-home home
    if [ -e "$S/hung.absent" ] && ! pidof funeos-gl > /dev/null; then
        rm -f "${T:?}/gpuhung"
        say "WALK_GPU_RESET gpuhung the kill set is removed before the restart, the helper is gone"
    fi
    say "WALK_KILL restart, the boot's fresh start"
    f1=$(gfail)
    lg=$(logsize)
    restart
    gpu_wait
    want "$(gfail)" "$f1" "restart gpufail count"
    since "$lg" | grep -a "funeos: gl " | sed 's/^/  /'
    wake
    home_from_np kill-restart
    shot kill-restart home
    pp=$(pidof funeos)
    f2=$(gfail)
    lg=$(logsize)
    say "WALK_KILL mid pan: kill -9 the helper $(pidof funeos-gl) 100 ms into swrfd14, gpufail $f2"
    hk=$(pidof funeos-gl)
    (
        nap 100
        kill -9 "$hk"
    ) &
    kp=$!
    kit swrfd14
    wait $kp
    lost_check kill-pan kill "gl helper exit" "$f2"
    [ -e "$T/gpuhung" ] || { say "WALK_STOP kill-pan: no gpuhung after the helper exit"; exit 4; }
    grep -Eq ', lost [1-9]|, lost,|, fault [1-9]' "$R/$(printf '%02d' $n)-swrfd14.frames" || say "WALK_NOTE kill-pan: no lost mark on the pan's frames line"
    if [ -f "$ref" ] && [ -f "$R/$(printf '%02d' $n)-swrfd14.fb" ]; then
        dif=$(cmp -l "$ref" "$R/$(printf '%02d' $n)-swrfd14.fb" 2> /dev/null | wc -l)
        tot=$(wc -c < "$ref")
        say "WALK_KILL kill-pan dump: $dif of $tot bytes differ from the Quickplay front before the kills"
        [ $((dif * 20)) -le "$tot" ] || { say "WALK_STOP kill-pan: the screen after the pan is not the Quickplay front, stale"; exit 4; }
    else
        say "WALK_STOP kill-pan: no frame dump to compare"
        exit 4
    fi
    kit swlfd14
    snap end
}

sim_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    gpu_wait
    snap start
    pp=$(pidof funeos)
    f0=$(gfail)
    lg=$(logsize)
    true > "$S/simmark" || { say "WALK_STOP the write of $S/simmark failed"; exit 5; }
    say "WALK_SIM dev/gpusim [$(cat "$V/gpusim")], gpufail $f0"
    hp=""
    j=1
    while [ $j -le 6 ] && [ -z "$hp" ]; do
        for d in in out; do
            [ -z "$hp" ] || break
            [ "$(pidof funeos-gl)" = "$hg" ] || { say "WALK_STOP sim: helper gone before pan $j $d"; exit 4; }
            if [ $d = in ]; then
                kit swrfd14
            else
                kit swlfd14
            fi
            i=0
            while [ "$(pidof funeos-gl)" = "$hg" ] && [ $i -lt 8 ]; do
                nap 500
                i=$((i + 1))
            done
            hn=$(pidof funeos-gl)
            if [ -z "$hn" ]; then
                hp="$j $d"
            elif [ "$hn" != "$hg" ]; then
                say "WALK_STOP sim: helper $hn replaced $hg after pan $j $d"
                exit 4
            fi
        done
        j=$((j + 1))
    done
    [ -n "$hp" ] || { say "WALK_STOP sim: no hang in 6 pan pairs at WALK_SIM $SIM"; exit 4; }
    say "WALK_SIM hang in pan $hp: $(since "$lg" | grep -a "gl hung: frame" | tail -n 1)"
    lost_check sim-hang hang "gl hung" "$f0"
    [ -e "$T/gpuhung" ] || { say "WALK_STOP sim-hang: no gpuhung after the hang"; exit 4; }
    [ "${hp#* }" = in ] && kit swlfd14
    say "WALK_SIM 70 s for the launcher"
    i=0
    while [ $i -lt 70 ]; do
        nap 1000
        guard
        i=$((i + 1))
    done
    want "$(pidof funeos)" "$pp" "sim player pid 70 s after the hang"
    [ ! "$D/hang.log" -nt "$S/simmark" ] || { say "WALK_STOP sim: hang.log written after the hang"; exit 4; }
    kit swrfd14
    kit swlfd14
    snap end
}

motion_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    gpu_wait
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP motion: no 'funeos: restored' line with tracks, Now Playing and the saver want a queue"; exit 4; }
    lg=$gl0
    noplay start
    j=0
    while [ $j -lt "$RP" ]; do
        home_at t2-hub top
        lg=$(logsize)
        tap 400 "$(row music)"
        shot t2-hub hub none 0
        upnote t2-hub
        tap 118 458
        shot t14-open hub jump 0
        tap 444 136
        nap "$((${WALK_SETTLE_MS:-2000}))"
        stnow
        case " $st " in
        *" overlay jump "*)
            say "WALK_NOTE t14-pick: the grid is still open after the pick, EXIT at 70 75"
            tap 70 75
            ;;
        esac
        shot t14-pick albcol
        lg=$(logsize)
        tap 360 831
        shot t3m album
        swipe 14 700 434 700 12 35
        shot t4m-col albcol
        swipe 14 700 434 700 12 35
        shot t4m hub none 0
        upnote t4m
        lg=$(logsize)
        key 4 164 60
        r1=$t2
        key 4 164 60
        wtq="$wtq|g;double gap;350;0;0;$r1;0;$t0"
        shot t7-page nowplaying
        played t7-page
        pcm_closed
        tap 78 73
        shot t8-page hub none 0
        lg=$(logsize)
        swipe 14 700 434 700 12 35
        shot t4h home
        qp_is t4h rest
        upnote t4h
        home_at t7-home top
        lg=$(logsize)
        tap 77 275
        shot t7-home nowplaying
        played t7-home
        pcm_closed
        tap 271 651
        shot f10-open nowplaying volume - on 700 off 0
        slide 120 450 30 8
        shot f10-slide nowplaying volume - on 700 off 0
        pcm_closed
        nap 3000
        shot f10-gone nowplaying
        tap 78 73
        shot t8-home home
        qp_is t8-home rest
        played t8-home
        kit swrfd14
        lg=$(logsize)
        tap 326 529
        shot t7-qp nowplaying
        noplay t7-qp
        pcm_closed
        tap 360 998
        upms
        ta=$um
        shot t7-back queue
        noplay t7-back
        pcm_closed
        upms
        [ $((ta + 10000 - um)) -gt 0 ] && nap "$((ta + 10000 - um))"
        shot t7-back-idle queue none - on "" off 0
        noplay t7-back-idle
        upms
        [ $((ta + 21000 - um)) -gt 0 ] && nap "$((ta + 21000 - um))"
        shot t7-back-np nowplaying none - on "" off 0
        noplay t7-back-np
        pcm_closed
        np_home t8-qp
        shot t8-qp home
        qp_is t8-qp front
        kit swlfd14
        noplay t8-qp
        home_at t2-songrow top
        tap 400 "$(row music)"
        shot t2-songrow hub none 0
        for p in 1 2 3; do
            swipe 560 700 160 700 12 35
            shot "t5-songrow-$p" hub none "$p"
        done
        lg=$(logsize)
        tap 360 540
        shot t7-songrow nowplaying
        upnote t7-songrow
        pcm_closed
        wait_log "$lg" "funeos: track [0-9]* of [0-9]*: " 10 || { say "WALK_STOP t7-songrow: no 'funeos: track' line after the song tap"; exit 4; }
        since "$lg" | grep -a "funeos: track [0-9]* of [0-9]*: " | tail -n 1 | sed 's/^/  /'
        played t7-songrow
        lg=$(logsize)
        key 4 164 60
        wait_log "$lg" "funeos: paused$" 10 || { say "WALK_STOP t7-songrow: no 'funeos: paused' line after the play key"; exit 4; }
        tap 78 73
        shot t8-songrow hub none 3
        swipe 160 700 560 700 12 35
        shot t5-lists hub none 2
        lg=$(logsize)
        tap 360 442
        shot t7-listrow nowplaying
        noplay t7-listrow
        pcm_closed
        tap 78 73
        shot t8-listrow hub none 2
        swipe 560 700 160 700 12 35
        shot t5-songs hub none 3
        swipe 14 700 434 700 12 35
        shot t4h-songrow home
        qp_is t4h-songrow rest
        home_at t3m-settings end
        tap 300 "$(row settings)"
        shot t3m-settings settings
        swipe 560 700 160 700 12 35
        shot t4m-output settings
        case " $st " in *" settings 1 "*) ;; *) say "WALK_STOP t4m-output: want the output pivot, settings 1$(hold_on)"; exit 4 ;; esac
        swipe 360 1000 360 500 12 35
        shot t5m-settings settings
        swipe 14 700 434 700 12 35
        shot t4m-settings home
        j=$((j + 1))
    done
    say "WALK_MOTION saver: restart with dev/saverorder and saverMode=on"
    restart saverorder saverMode=on
    say "WALK_MOTION settings at the saver start [$(for mk in saverMode saverSeconds lyricsMode screenOffSeconds screenLock navBar navButton navOrder; do echo "$mk=$(ini_get "$D/settings.ini" "$mk")"; done | tr '\n' ' ')]"
    gpu_wait
    wake
    home_from_np saver-start
    shot saver-start home none - on "" off 0
    lg=$(logsize)
    key 4 164 60
    wait_log "$lg" "funeos: playing$" 10 || { say "WALK_STOP saver-play: no 'funeos: playing' line after the play key"; exit 4; }
    pcm_closed
    np_open_qp saver-np
    sv_due=10000
    sv_a=70600
    j=0
    while [ $j -lt "$RP" ]; do
        wt_flush
        sl=$(logsize)
        upms
        [ $((sq + sv_due + 4000 - um)) -gt 0 ] && nap "$((sq + sv_due + 4000 - um))"
        mark saver-in "4 s after the scene due time, scene lines checked after the wake"
        upms
        [ $((sq + sv_due + 4000 + sv_a + 4400 - um)) -gt 0 ] && nap "$((sq + sv_due + 4000 + sv_a + 4400 - um))"
        mark saver-scene "8.4 s past the end of scene A, scene lines checked after the wake"
        tap 90 420
        upms
        sw=$um
        nap "$((${WALK_SETTLE_MS:-2000}))"
        stnow
        wp=home
        case " $st " in *" page nowplaying "*) wp=nowplaying ;; esac
        shot saver-wake $wp none - on 0 off 0
        sn=$(since "$sl" | grep -ac "funeos: saver scene ")
        since "$sl" | grep -a "funeos: saver scene " | sed 's/^/  /'
        if [ "$sn" = 0 ]; then
            say "WALK_STOP saver-in: no 'funeos: saver scene' line in the $(((sv_due + sv_a + 8400) / 1000)) s before the wake tap, state [$st]; the scene is due about 10 s after the latest saver idle line [$(saver_due)]"
            since "$gl0" | grep -aE "funeos: (companion session|bluetooth|playing$|paused$|np open|saver)" | tail -n 8 | sed 's/^/  /'
            exit 4
        fi
        if [ "$sn" -lt 2 ]; then
            if since "$sl" | grep -aq "funeos: stopped$"; then
                say "WALK_STOP saver-scene: no scene change before the wake tap, playback stopped (funeos: stopped in this rep)"
            else
                say "WALK_STOP saver-scene: no scene change before the wake tap"
            fi
            exit 4
        fi
        j=$((j + 1))
        [ $wp = home ] && [ $j -lt "$RP" ] && np_open_qp "saver-np-$((j + 1))"
        [ $wp = nowplaying ] && [ $j -lt "$RP" ] && sq=$sw
    done
}

look_flag() {
    echo "$1" > "$V/motiondump" || { say "WALK_STOP the write of $V/motiondump failed"; exit 5; }
}

look_md() {
    lp="funeos: motiondump $T/motiondump/[^ ]*: [0-9]* frames"
    if ! wait_log "$lg" "$lp" 30; then
        rm -f "$V/motiondump"
        say "WALK_NOTE $1: no motiondump line in 30 s, no landed frame for this step"
        return 0
    fi
    ml=$(since "$lg" | grep -a "$lp" | tail -n 1)
    rm -f "$V/motiondump"
    md=${ml#*funeos: motiondump }
    md=${md%%: *}
    mn=${ml##*: }
    mn=${mn%% frames*}
    case $md in "$T"/motiondump/?*) ;; *) say "WALK_STOP $1: the motiondump dir $md is outside $T/motiondump"; exit 5 ;; esac
    case $mn in [1-9] | [1-9][0-9]) ;; *) say "WALK_NOTE $1: $md holds $mn frames, none kept"; rm -rf "${md:?}"; return 0 ;; esac
    mkdir -p "$R/look/$1" || { say "WALK_STOP $1: $R/look/$1 was not made"; exit 5; }
    cp "$md/anim.json" "$md/f0000.raw" "$md/$(printf 'f%04d.raw' $((mn - 1)))" "$R/look/$1/" ||
        { say "WALK_STOP $1: the motiondump frames of $md were not copied"; exit 5; }
    rm -rf "${md:?}"
    say "WALK_LOOK $1: ${md##*/}, $mn frames, the first and the last kept, $(cat "$R/look/$1/anim.json" | cut -c1-20)"
}

look_pick() {
    tap 118 458
    shot "$1-jump" hub jump 0
    tap 444 136
    nap "$((${WALK_SETTLE_MS:-2000}))"
    stnow
    case " $st " in
    *" overlay jump "*)
        say "WALK_NOTE $1-pick: the grid is still open after the pick, EXIT at 70 75"
        tap 70 75
        ;;
    esac
    shot "$1-pick" albcol none - on 3000
}

look_route() {
    wake
    keepfb=1
    home_from_np start
    shot start home
    gpu_wait
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP look: no 'funeos: restored' line with tracks, the queue page wants a queue"; exit 4; }
    lg=$gl0
    noplay start
    for sc in gray black; do
        for pg in hub albcol queue settings; do
            restart "" "background=$sc" "backgroundDefault=black"
            say "WALK_LOOK $sc-$pg: background=$sc"
            gpu_wait
            wake
            home_from_np "$sc-$pg"
            home_at "$sc-$pg-start" top
            shot "$sc-$pg-start" home
            case $pg in
            hub)
                home_at "$sc-hub-open" top
                tap 400 "$(row music)"
                shot "$sc-hub-open" hub none 0 on 3000
                for s in 0 1300 1600 1750 1900; do
                    look_pick "$sc-hub-$s"
                    lg=$(logsize)
                    [ $s = 0 ] && look_flag move-pop
                    swipe 14 700 434 700 12 35
                    if [ $s = 0 ]; then
                        shot "$sc-hub-land" hub none 0 on 3000
                        look_md "$sc-hub"
                    else
                        shot "$sc-hub-$s" hub none 0 on "$s"
                    fi
                done
                tap 118 458
                shot "$sc-hub-over" hub jump 0
                tap 70 75
                shot "$sc-hub-overland" hub none 0 on 600
                swipe 14 700 434 700 12 35
                shot "$sc-hub-home" home
                ;;
            albcol)
                home_at "$sc-albcol-hub" top
                tap 400 "$(row music)"
                shot "$sc-albcol-hub" hub none 0 on 3000
                look_pick "$sc-albcol"
                for s in 0 1300 1600 1750 1900; do
                    tap 360 831
                    shot "$sc-albcol-album-$s" album
                    lg=$(logsize)
                    [ $s = 0 ] && look_flag move-pop
                    swipe 14 700 434 700 12 35
                    if [ $s = 0 ]; then
                        shot "$sc-albcol-land" albcol none - on 3000
                        look_md "$sc-albcol"
                    else
                        shot "$sc-albcol-$s" albcol none - on "$s"
                    fi
                done
                swipe 14 700 434 700 12 35
                shot "$sc-albcol-back" hub none 0
                swipe 14 700 434 700 12 35
                shot "$sc-albcol-home" home
                ;;
            queue)
                kit swrfd14
                lg=$(logsize)
                tap 326 529
                shot "$sc-queue-np" nowplaying
                played "$sc-queue-np"
                pcm_closed
                for s in 0 1300 1600 1750 1900; do
                    lg=$(logsize)
                    [ $s = 0 ] && look_flag "move-push t8"
                    tap 360 998
                    upms
                    ta=$um
                    if [ $s = 0 ]; then
                        shot "$sc-queue-land" queue none - on 3000
                        look_md "$sc-queue"
                    else
                        shot "$sc-queue-$s" queue none - on "$s"
                    fi
                    noplay "$sc-queue-$s"
                    upms
                    [ $((ta + 21000 - um)) -gt 0 ] && nap "$((ta + 21000 - um))"
                    shot "$sc-queue-np-$s" nowplaying
                    noplay "$sc-queue-np-$s"
                    pcm_closed
                done
                np_home "$sc-queue-home"
                shot "$sc-queue-home" home
                ;;
            settings)
                for s in 0 1300 1600 1750 1900; do
                    home_at "$sc-settings-open-$s" end
                    tap 300 "$(row settings)"
                    shot "$sc-settings-open-$s" settings
                    swipe 560 700 160 700 12 35
                    shot "$sc-settings-output-$s" settings
                    case " $st " in *" settings 1 "*) ;; *) say "WALK_STOP $sc-settings-output-$s: want the output pivot, settings 1$(hold_on)"; exit 4 ;; esac
                    if [ $s = 0 ]; then
                        swipe 360 1000 360 500 12 35
                        shot "$sc-settings-flick" settings none - on 3000
                    fi
                    swipe 560 700 160 700 12 35
                    shot "$sc-settings-effects-$s" settings
                    case " $st " in *" settings 2 "*) ;; *) say "WALK_STOP $sc-settings-effects-$s: want the effects pivot, settings 2$(hold_on)"; exit 4 ;; esac
                    tap 300 420
                    shot "$sc-settings-eq-$s" eq
                    lg=$(logsize)
                    [ $s = 0 ] && look_flag move-pop
                    swipe 14 700 434 700 12 35
                    if [ $s = 0 ]; then
                        shot "$sc-settings-land" settings none - on 3000
                        look_md "$sc-settings"
                    else
                        shot "$sc-settings-$s" settings none - on "$s"
                    fi
                    swipe 14 700 434 700 12 35
                    shot "$sc-settings-home-$s" home
                done
                ;;
            esac
        done
    done
}

saver_due() { since "$gl0" | grep -a "funeos: saver idle" | tail -n 1; }

np_open_qp() {
    kit swrfd14
    tap 326 529
    upms
    sq=$um
    shot "$1" nowplaying
    say "WALK_MOTION $1: Now Playing by the Quickplay Playing tile at 326 529, the saver is due 10 s after this tap"
}

npopen_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP npopen: no 'funeos: restored' line with tracks, Now Playing wants a queue"; exit 4; }
    lg=$gl0
    noplay start
    home_at t7-home top
    lg=$(logsize)
    tap 77 275
    shot t7-home nowplaying
    played t7-home
    pcm_closed
    tap 78 73
    shot t8-home home
    qp_is t8-home rest
    played t8-home
    cancel 400 "$(row music)"
    shot home-press home
    qp_is home-press rest
    home_at t2-hub top
    lg=$(logsize)
    tap 400 "$(row music)"
    shot t2-hub hub none 0
    noplay t2-hub
    key 4 164 60
    r1=$t2
    key 4 164 60
    wtq="$wtq|g;double gap;350;0;0;$r1;0;$t0"
    shot t7-page nowplaying
    played t7-page
    pcm_closed
    tap 78 73
    shot t8-page hub none 0
    lg=$(logsize)
    swipe 14 700 434 700 12 35
    shot t4h home
    qp_is t4h rest
    noplay t4h
    kit swrfd14
    noplay swrfd14
    lg=$(logsize)
    tap 326 529
    shot t7-qp nowplaying
    played t7-qp
    pcm_closed
    tap 360 998
    upms
    ta=$um
    shot t7-back queue
    played t7-back
    pcm_closed
    upms
    [ $((ta + 10000 - um)) -gt 0 ] && nap "$((ta + 10000 - um))"
    shot t7-back-idle queue none - on "" off 0
    played t7-back-idle
    upms
    [ $((ta + 21000 - um)) -gt 0 ] && nap "$((ta + 21000 - um))"
    shot t7-back-np nowplaying none - on "" off 0
    played t7-back-np
    pcm_closed
    np_home t8-qp
    shot t8-qp home
    qp_is t8-qp front
    kit swlfd14
    played t8-qp
}

volfade_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    say "WALK_GPU helper [$(pidof funeos-gl)] binary $X"
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP volfade: no 'funeos: restored' line with tracks, the Playing tile wants a queue"; exit 4; }
    lg=$gl0
    noplay start
    kit swrfd14
    lg=$(logsize)
    tap 326 529
    shot vol-np nowplaying
    played vol-np
    pcm_closed
    j=1
    while [ $j -le 5 ]; do
        lg=$(logsize)
        tap 271 651
        nap 700
        hold 625 619 600
        nap 4000
        guard
        say "WALK_VOL rep $j: 4 s after the release (volumeRestHold 2027 ms, volumeRestSlow 650 ms, volumeScrimOut 267 ms), no dump from the cover tap to here"
        shot "vol-$j" nowplaying none - on 500
        say "WALK_VOL rep $j: $(grep -ac "funeos: frames " "$R/$k-vol-$j.log") frames lines, $(grep -ac "prof-frame" "$R/$k-vol-$j.log") prof-frame lines in $R/$k-vol-$j.log"
        played "vol-$j"
        pcm_closed
        j=$((j + 1))
    done
    case $(since "$gl0" | grep -aE "funeos: (playing|paused|stopped)$" | tail -n 1) in
    *"funeos: playing")
        lg=$(logsize)
        tap 271 651
        nap 700
        tap 360 619
        nap 4000
        guard
        since "$lg" | grep -aq "funeos: paused$" || { say "WALK_STOP vol-pause: no 'funeos: paused' line in the 4 s after the ring tap at 360 619"; exit 4; }
        say "WALK_VOL paused with the volume overlay's ring at 360 619"
        ;;
    "") win_ok "$gl0" vol-pause ;;
    esac
    shot vol-paused nowplaying none - on 500
    pcm_closed
}

albcol_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    say "WALK_GPU helper [$(pidof funeos-gl)] binary $X player $P reps $RP albcol $AV dump $DU"
    lg=$gl0
    noplay start
    j=1
    while [ $j -le "$RP" ]; do
        home_at t2-hub top
        lg=$(logsize)
        tap 400 "$(row music)"
        shot t2-hub hub none 0
        if [ "$AV" = 1 ]; then
            tap 118 458
            shot t14-open hub jump 0
            tap 444 136
            nap "$((${WALK_SETTLE_MS:-2000}))"
            stnow
            case " $st " in
            *" overlay jump "*)
                say "WALK_NOTE t14-pick: the grid is still open after the pick, EXIT at 70 75"
                tap 70 75
                ;;
            esac
            shot t14-pick albcol
            tap 360 831
            shot t3m album
            played t3m
            swipe 14 700 434 700 12 35
            shot t4m-col albcol
            swipe 14 700 434 700 12 35
            shot t4m hub none 0
        fi
        swipe 560 700 160 700 12 35
        nap 4000
        pn=$(pidof funeos)
        if [ "$pn" != "$P" ]; then
            say "WALK_STOP albcol: player $P gone, now [$pn], rep $j"
            since "$gl0" | grep -a "funeos.sh\[[0-9]*\]: exit " | tail -n 1 | sed 's/^/  /'
            exit 4
        fi
        say "WALK_ALBCOL rep $j: player $P alive 4 s after the pivot swipe"
        if [ "$DU" = 1 ]; then
            shot "t5-pivot-$j" hub none 1
            played "t5-pivot-$j"
        fi
        swipe 14 700 434 700 12 35
        shot "t4h-$j" home
        qp_is "t4h-$j" rest
        j=$((j + 1))
    done
}

js_get() {
    sed -n "s/.*\"$1\":\(\"[a-z]*\"\|[0-9]*\).*/\1/p" "$2" 2> /dev/null | tr -d '"' | head -n 1
}

ph_read() {
    upms
    say "WALK_PAUSEHOLD $1 t=$(((um - $2) / 1000)) status=$(js_get status "$D/state.json") index=$(js_get index "$D/state.json") position=$(js_get position "$D/state.json")"
    since "$3" | grep -aE "funeos: (playing|paused|stopped|track [0-9]+ of [0-9]+:|np open)" | tail -n 4 | sed 's/^/  /'
}

ph_wait() {
    upms
    [ $(($1 + $2 * 1000 - um)) -gt 0 ] && nap "$(($1 + $2 * 1000 - um))"
    guard
}

ph_toggle() {
    tap 271 651
    nap 700
    tap 360 619
    nap 4000
    guard
    since "$lg" | grep -aq "funeos: $1$" || { say "WALK_STOP $2: no 'funeos: $1' line in the 4 s after the ring tap at 360 619"; exit 4; }
    say "WALK_PAUSEHOLD $2: $1 by the volume overlay's ring"
}

pausehold_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP pausehold: no 'funeos: restored' line with tracks, the legs want a queue"; exit 4; }
    lg=$gl0
    noplay start
    stop_player || { say "WALK_STOP funeos did not stop for leg a"; exit 5; }
    for sf in "$D/state.json" "$D"/cards/*/spot.json; do
        [ -e "$sf" ] || continue
        sv=$(js_get status "$sf")
        say "WALK_PAUSEHOLD a: $sf status=$sv index=$(js_get index "$sf") position=$(js_get position "$sf")"
        [ "$sv" = paused ] || { say "WALK_STOP pausehold: $sf status [$sv], want paused"; exit 4; }
    done
    volume0 || { say "WALK_STOP $D/state.json does not read as zero before leg a"; exit 5; }
    idscan
    gl0=$(logsize)
    lg=$gl0
    upms
    ts=$um
    start_player || { say "WALK_STOP funeos not up for leg a"; exit 5; }
    P=$(pidof funeos)
    X=$(readlink "/proc/$P/exe")
    if [ -n "$B" ]; then
        case $X in */dev/funeos) ;; *) say "WALK_STOP WALK_BIN installed but funeos runs $X for leg a"; exit 5 ;; esac
    fi
    for at in 5 15 30; do
        ph_wait "$ts" "$at"
        ph_read a "$ts" "$lg"
    done
    hold_ok pausehold
    I0=$(irq)
    pid_is pausehold-a
    played pausehold-a
    stnow
    case " $st " in
    *" page nowplaying "*) ;;
    *)
        shot pa-home home
        kit swrfd14
        lg=$(logsize)
        tap 326 529
        ;;
    esac
    shot pa-np nowplaying
    lg=$(logsize)
    case $(since "$gl0" | grep -aE "funeos: (playing|paused|stopped)$" | tail -n 1) in
    *"funeos: playing") ;;
    "") win_ok "$gl0" b-play; ph_toggle playing b-play ;;
    *) ph_toggle playing b-play ;;
    esac
    ph_toggle paused b-pause
    upms
    ts=$um
    ph_wait "$ts" 25
    ph_read b "$ts" "$lg"
    mark pb-end "after leg b"
    stnow
    say "WALK_PAUSEHOLD b: state after the wait [$st]"
    case " $st " in *" page nowplaying "*" overlay none "*) ;; *) say "WALK_STOP pausehold: leg c wants Now Playing with no overlay"; exit 4 ;; esac
    lg=$(logsize)
    ph_toggle playing c-play
    ph_toggle paused c-pause
    tap 78 73
    upms
    ts=$um
    ph_wait "$ts" 25
    ph_read c "$ts" "$lg"
    mark pc-end "after leg c"
    stnow
    say "WALK_PAUSEHOLD c: state after the wait [$st]"
    pcm_closed
}

tilt_dumps() {
    nap 300
    for at in 300 550; do
        rm -f "${T:?}/funeos.state"
        read -r ta rest < /proc/uptime
        kill -USR1 "$(pidof funeos)"
        i=0
        while [ ! -s "$T/funeos.state" ] && [ $i -lt 100 ]; do
            nap 10
            i=$((i + 1))
        done
        cp "$T/funeos.fb" "$R/$1-$at.fb" 2> /dev/null
        cp "$T/funeos.state" "$R/$1-$at.state" 2> /dev/null
        echo "$at $ta" >> "$R/$1.times"
        if [ $at = 300 ]; then
            read -r tb rest < /proc/uptime
            w=$((250 - ($(cs "$tb") - $(cs "$ta")) * 10))
            [ $w -gt 0 ] && nap "$((w))"
        fi
    done
}

tilt_hold() {
    rm -f "${R:?}/$1.times"
    start_at 625 619
    tilt_dumps "$1" &
    tp=$!
    send 600 0 "hold 625 619 $1"
    wait $tp
    while read -r at ta; do
        wtq="$wtq|t;$1-$at;0;0;0;$t0;0;$ta"
    done < "$R/$1.times"
}

tiltprobe_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP tiltprobe: no 'funeos: restored' line with tracks, the Playing tile wants a queue"; exit 4; }
    lg=$gl0
    noplay start
    kit swrfd14
    lg=$(logsize)
    tap 326 529
    shot tilt-np nowplaying
    played tilt-np
    pcm_closed
    tap 271 651
    nap 1000
    tilt_hold tilt-np
    nap 3000
    guard
    shot tilt-np-after nowplaying
    pcm_closed
    tap 78 73
    shot tilt-home home
    key 4 115
    nap 1000
    tilt_hold tilt-home
    nap 3000
    guard
    shot tilt-home-after home
    key 4 114
    nap 3000
    guard
    case $(since "$gl0" | grep -aE "funeos: (playing|paused|stopped)$" | tail -n 1) in
    *"funeos: playing")
        lg=$(logsize)
        key 4 164 60
        wait_log "$lg" "funeos: paused$" 10 || { say "WALK_STOP tilt-pause: no 'funeos: paused' line after the play key"; exit 4; }
        say "WALK_TILT paused by the play key"
        ;;
    "") win_ok "$gl0" tilt-pause ;;
    esac
    shot tilt-end home
    pcm_closed
}

t6_keep() {
    mkdir -p "$R/t6"
    cp "$R/$k-$name.fb" "$R/t6/$1-$2.fb" 2> /dev/null
    cp "$R/$k-$name.state" "$R/t6/$1-$2.state" 2> /dev/null
}

t6_unmoved() {
    rm -f "${T:?}/funeos.state" "${T:?}/funeos.fb"
    read -r tu rest < /proc/uptime
    kill -USR1 "$P"
    i=0
    while [ ! -s "$T/funeos.state" ] && [ $i -lt 100 ]; do
        nap 10
        i=$((i + 1))
    done
    [ -s "$T/funeos.state" ] && [ -s "$T/funeos.fb" ] || { say "WALK_STOP $1: no frame dump within 1 s of the SIGUSR1 at the unmoved frame"; exit 4; }
    mkdir -p "$R/t6"
    cp "$T/funeos.fb" "$R/t6/$1-unmoved.fb" 2> /dev/null
    cp "$T/funeos.state" "$R/t6/$1-unmoved.state" 2> /dev/null
    echo "$td $tu" > "$R/t6/$1-unmoved.times"
}

t6_drag() {
    x0=$1 y0=$2 x1=$3 y1=$4 kk=$5
    start_at "$x0" "$y0"
    i=1
    while [ $i -le "$kk" ]; do
        move_to $((x0 + (x1 - x0) * i / kk)) $((y0 + (y1 - y0) * i / kk))
        i=$((i + 1))
    done
    tdown=1
    printf "$GD" >&3
    read -r td rest < /proc/uptime
    nap 150
    t6_unmoved "$6"
    GD=""
    send 14 14 "$6 drag $x0 $y0 $x1 $y1, from the down through the unmoved dump" "" "$td"
}

t6_cmp() {
    a=$(md5sum < "$R/t6/$1.fb" 2> /dev/null | cut -c1-32)
    b=$(md5sum < "$R/t6/$2.fb" 2> /dev/null | cut -c1-32)
    if [ ! -s "$R/t6/$1.fb" ] || [ ! -s "$R/t6/$2.fb" ]; then
        say "WALK_T6 $1 against $2: a dump is missing"
    elif [ "$a" = "$b" ]; then
        say "WALK_T6 $1 equals $2 ($a)"
    else
        say "WALK_T6 $1 $a differs from $2 $b"
    fi
}

t6_route() {
    wake
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    t6_keep t6-open before
    t6_drag 150 90 600 90 16 t6-open
    shot t6-open-rest home
    qp_is t6-open-rest front
    t6_keep t6-open rest
    t6_keep t6-close before
    t6_drag 650 560 200 560 16 t6-close
    shot t6-close-rest home
    qp_is t6-close-rest rest
    t6_keep t6-close rest
    swipe 150 90 600 90 16
    shot t6-reopen home
    qp_is t6-reopen front
    t6_keep t6-reopen rest
    swipe 360 1000 360 500 12
    shot t6-scroll home
    qp_is t6-scroll front
    t6_keep t6-close-scrolled before
    t6_cmp t6-close-scrolled-before t6-reopen-rest
    t6_drag 650 560 200 560 16 t6-close-scrolled
    shot t6-close-scrolled-rest home
    qp_is t6-close-scrolled-rest rest
    t6_keep t6-close-scrolled rest
    swipe 150 90 600 90 16
    shot t6-reopen-scrolled home
    qp_is t6-reopen-scrolled front
    t6_keep t6-reopen-scrolled rest
    tap 650 560
    shot t6-tapclose-scrolled home
    qp_is t6-tapclose-scrolled rest
    t6_keep t6-tapclose-scrolled rest
    for c in t6-open t6-close t6-close-scrolled; do
        if cmp -s "$R/t6/$c-unmoved.state" "$R/t6/$c-before.state"; then
            say "WALK_T6 $c-unmoved state equals $c-before"
        else
            say "WALK_T6 $c-unmoved state [$(tr -d '\n' < "$R/t6/$c-unmoved.state" 2> /dev/null)] differs from $c-before [$(tr -d '\n' < "$R/t6/$c-before.state" 2> /dev/null)]"
        fi
        t6_cmp "$c-unmoved" "$c-before"
    done
    t6_cmp t6-close-rest t6-open-before
    t6_cmp t6-reopen-scrolled-rest t6-close-scrolled-before
    t6_cmp t6-close-scrolled-rest t6-tapclose-scrolled-rest
}

alb_keep() {
    mkdir -p "$R/album"
    mv "$R/$k-$name.fb" "$R/album/$1.fb" 2> /dev/null
    cp "$R/$k-$name.state" "$R/album/$1.state" 2> /dev/null
}

alb_dump() {
    rm -f "${T:?}/funeos.state" "${T:?}/funeos.fb"
    upms
    echo "$1 $um" >> "$R/album/times"
    kill -USR1 "$P"
    i=0
    while [ ! -s "$T/funeos.state" ] && [ $i -lt 100 ]; do
        nap 10
        i=$((i + 1))
    done
    [ -s "$T/funeos.state" ] && [ -s "$T/funeos.fb" ] || { say "WALK_STOP $1: no frame dump within 1 s of the SIGUSR1"; exit 4; }
    cp "$T/funeos.fb" "$R/album/$1.fb"
    cp "$T/funeos.state" "$R/album/$1.state"
}

alb_down() {
    start_at "$1" "$2"
    tdown=1
    printf "$GD" >&3
    hy=$2
}

alb_to() {
    GM=""
    i=1
    while [ $i -le "$3" ]; do
        move_to "$1" $((hy + ($2 - hy) * i / $3))
        i=$((i + 1))
    done
    for m in $GM; do
        nap 16
        printf "$m" >&3
    done
    hy=$2
}

alb_up() {
    printf "$GU" >&3
    read -r xi rest < /proc/uptime
    tdown=0
}

alb_collapse() {
    ct=$1
    shift
    alb_down 360 1180
    alb_to 360 1102 4
    yc=1102
    for off in "$@"; do
        ty=$((yc - off * 3))
        ns=$(((hy - ty) / 6))
        [ $ns -lt 1 ] && ns=1
        alb_to 360 "$ty" "$ns"
        shot "alb-$ct-$off" album none - on 600
        alb_keep "$ct-$off"
    done
    alb_up
}

alb_back() {
    bl=$2
    [ "$bl" -gt 115 ] && bl=115
    by=$(((252 - bl) * 3 + 60))
    alb_down 360 "$by"
    alb_to 360 $((by + 78)) 4
    ns=$(($2 / 2))
    [ $ns -lt 1 ] && ns=1
    alb_to 360 $((by + 78 + $2 * 3)) "$ns"
    shot "alb-$1" album none - on 600
    alb_keep "$1"
    alb_up
}

alb_rel() {
    dq=$um
    upms
    echo "$1 asked +$((dq - pa)) written +$((um - pa)) ms from the down" >> "$R/album/times"
}

alb_tick() {
    upms
    if [ $((um - pa)) -gt 130 ]; then
        say "WALK_ALBUM $1 skipped: +$((um - pa)) ms from the down, a dump there would hold the up past +300 ms"
        return 0
    fi
    alb_dump "$1"
    alb_rel "$1"
}

alb_press() {
    start_at "$2" "$3"
    tdown=1
    printf "$GD" >&3
    upms
    pa=$um
    alb_dump "$1-down"
    alb_rel "$1-down"
    nap 33
    alb_tick "$1-tick2"
    nap 33
    alb_tick "$1-tick4"
    upms
    [ $((pa + 300 - um)) -gt 0 ] && nap "$((pa + 300 - um))"
    printf "$GU" >&3
    read -r xi rest < /proc/uptime
    tdown=0
    upms
    pu=$((um - pa))
    echo "$1 up +$pu ms from the down" >> "$R/album/times"
    alb_dump "$1-up"
    alb_rel "$1-up"
    echo "$1 down $pa" >> "$R/album/times"
    nap "$((${WALK_SETTLE_MS:-2000}))"
    stnow
    case " $st " in
    *" overlay sheet "*)
        alb_dump "$1-sheet"
        say "WALK_STOP alb-$1-after: a sheet opened ($(sed -n 's/.* rect \(.*\)/rect \1/p' "$R/album/$1-sheet.state")), the up came +$pu ms after the down, a hold on whatever list row lies under $2 $3 (AlbumPage takes a touch at or below its rows top as a list touch); album/$1-sheet.fb shows which sheet"
        exit 4
        ;;
    esac
    wp=album
    case " $st " in *" page nowplaying "*) wp=nowplaying ;; esac
    shot "alb-$1-after" "$wp"
    if [ $wp = nowplaying ]; then
        played "alb-$1-after"
        tap 78 73
        shot "alb-$1-back" album
    fi
}

alb_letter() {
    ap=1
    for l in '#' a b c d e f g h i j k l m n o p q r s t u v w x y z; do
        [ "$l" = "$AL" ] && break
        ap=$((ap + 1))
    done
    ajx=$((((3591 + ap % 4 * 5603) * 3 + 50) / 100))
    ajy=$((((4544 + ap / 4 * 5603) * 3 + 50) / 100))
}

alb_skip() {
    sf=$1
    while [ "$sf" -lt "$2" ]; do
        sn=$((sf + 2))
        [ $sn -gt "$2" ] && sn=$2
        sd=$((717 * sn / 2 - 717 * sf / 2))
        alb_down 360 1100
        alb_to 360 1022 4
        alb_to 360 $((1022 - sd)) $((sd / 6))
        nap 300
        alb_up
        nap 600
        sf=$sn
    done
}

alb_open() {
    alb_letter
    home_at "$1-hub" top
    tap 400 "$(row music)"
    shot "$1-hub" hub none 0
    tap 118 458
    shot "$1-jump" hub jump 0
    tap "$ajx" "$ajy"
    nap "$((${WALK_SETTLE_MS:-2000}))"
    stnow
    while :; do
        case " $st " in *" overlay jump "*) ;; *) break ;; esac
        if [ "$AL" = z ]; then
            say "WALK_NOTE $1-pick: the grid is still open after z, EXIT at 70 75"
            tap 70 75
            break
        fi
        an=$AL
        for l in a b c d e f g h i j k l m n o p q r s t u v w x y z; do
            case $an in '#') an=$l && break ;; "$l") an=next ;; next) an=$l && break ;; esac
        done
        say "WALK_NOTE $1-pick: letter $AL has no albums, the grid is still open, letter $an"
        AL=$an
        alb_letter
        tap "$ajx" "$ajy"
        nap "$((${WALK_SETTLE_MS:-2000}))"
        stnow
    done
    shot "$1-pick" albcol
    alb_skip 0 "$AS"
    [ "$AS" = 0 ] || shot "$1-skip" albcol
}

alb_find() {
    ft=1
    while :; do
        tap 360 831
        nap "$((${WALK_SETTLE_MS:-2000}))"
        stnow
        case " $st " in
        *" overlay jump "*)
            say "WALK_ALBUM row $AS from letter $AL is a letter tile, EXIT at 70 75"
            tap 70 75
            shot "alb-letter-$AS" albcol
            ;;
        *" page album "*)
            shot alb-open album
            alb_keep alb-open
            alb_range && return 0
            swipe 14 700 434 700 12 35
            shot "alb-short-$AS" albcol
            ;;
        *)
            say "WALK_STOP alb-open: want page album or the jump grid after the tap at 360 831, have $st"
            exit 4
            ;;
        esac
        if [ $ft -ge "$AT" ]; then
            say "WALK_NOTE album-too-short: none of the $AT rows from letter $AL scrolls 215 u; set WALK_ALBLETTER, WALK_ALBSKIP or WALK_ALBTRY"
            exit 4
        fi
        alb_skip "$AS" $((AS + 1))
        AS=$((AS + 1))
        ft=$((ft + 1))
    done
}

alb_cmp() {
    if [ ! -s "$R/album/$1.fb" ] || [ ! -s "$R/album/$2.fb" ]; then
        say "WALK_ALBUM $1 against $2: a dump is missing"
    elif cmp -s "$R/album/$1.fb" "$R/album/$2.fb"; then
        say "WALK_ALBUM $1 equals $2"
    else
        say "WALK_ALBUM $1 differs from $2"
    fi
}

alb_range() {
    alb_down 360 1180
    alb_to 360 1102 4
    alb_to 360 457 107
    nap 600
    alb_dump probe-215
    alb_to 360 412 8
    nap 600
    alb_dump probe-230
    alb_up
    if cmp -s "$R/album/probe-215.fb" "$R/album/probe-230.fb"; then
        say "WALK_ALBUM row $AS from letter $AL: probe-215 equals probe-230, under 215 u of scroll"
        nap 1000
        return 1
    fi
    say "WALK_ALBUM range: probe-230 differs from probe-215, the album scrolls past 215 u"
    nap 1000
    alb_back probe-back 230
    nap 1500
    rr=1
    while :; do
        alb_dump probe-rest
        [ "$(head -c 2160000 "$R/album/probe-rest.fb" | md5sum)" = "$(head -c 2160000 "$R/album/alb-open.fb" | md5sum)" ] && break
        if [ $rr -ge 5 ]; then
            say "WALK_STOP album: probe-rest still differs from alb-open above the ring row 5 s after the drag back, the page is not at rest"
            exit 4
        fi
        rr=$((rr + 1))
        nap 1000
    done
    say "WALK_ALBUM probe-rest equals alb-open above the ring row (rows 0 to 749), the page is back at rest"
    return 0
}

t5p_rep() {
    lg=$(logsize)
    start_at "$2" "$3"
    j=1
    while [ $j -le 12 ]; do
        move_to $(($2 + ($4 - $2) * j / 12)) "$3"
        j=$((j + 1))
    done
    send 120 35 "$1 down at $2 $3 held 120 ms, then the pivot swipe to x $4"
    shot "$1" hub none "$5"
    since "$lg" | grep -aE "funeos: twin (keep|unpress) hub|twin unpress wait|pivot lock hub rule" > "$R/$k-$1.t5"
    win_ok "$lg" "$1"
    say "WALK_T5 $1: $(wc -l < "$R/$k-$1.t5") twin and pivot lock lines"
    sed 's/^/  /' "$R/$k-$1.t5"
    noplay "$1"
}

t5p_hub() {
    home_at "$1-hub" top
    tap 400 "$(row music)"
    shot "$1-hub" hub none 0
    swipe 560 700 160 700 12 35
    shot "$1-pivot1" hub none 1
}

t3c_open() {
    while [ $(($1 / 3 - t3top)) -gt 2 ]; do
        alb_down 360 1100
        alb_to 360 1022 4
        alb_to 360 719 50
        nap 300
        alb_up
        nap 600
        t3top=$((t3top + 1))
        shot "t3c-scroll-$t3top" hub none 0
    done
    cx=$(((3950 + ($1 % 3) * 8050) * 3 / 100))
    cy=$((457 + ($1 / 3 - t3top) * 303))
    lg=$(logsize)
    hold "$cx" "$cy" "$2"
    nap 1200
    stnow
    case " $st " in
    *" overlay jump "*)
        say "WALK_T3C cell $1 at $cx $cy is a letter tile, EXIT at 70 75"
        tap 70 75
        shot "t3c-letter-$1" hub none 0
        return 1
        ;;
    *" overlay sheet "*)
        say "WALK_STOP t3c cell $1: a sheet opened after the $2 ms hold"
        exit 4
        ;;
    *" page album "*) ;;
    *)
        say "WALK_STOP t3c cell $1: want page album or the jump grid after the $2 ms hold at $cx $cy, have $st"
        exit 4
        ;;
    esac
    tn="t3c-$2-c$1"
    shot "$tn-land" album none - on 0
    mv "$R/$k-$tn-land.fb" "$R/t3c/$tn-land.fb" 2> /dev/null
    shot "$tn-rest" album none - on 1500
    mv "$R/$k-$tn-rest.fb" "$R/t3c/$tn-rest.fb" 2> /dev/null
    since "$lg" | grep -a "funeos: tile quiet album" > "$R/t3c/$tn.quiet"
    win_ok "$lg" "$tn"
    say "WALK_T3C $tn: $(wc -l < "$R/t3c/$tn.quiet") tile quiet lines"
    sed 's/^/  /' "$R/t3c/$tn.quiet"
    noplay "$tn"
    swipe 14 700 434 700 12 35
    shot "$tn-back" hub none 0
    return 0
}

tg_report() {
    tgg=0
    tgc=0
    tgl=
    sed -n 's/^.*funeos: frames \([a-z0-9-]*\): [0-9]* frames, .* gpuf \([0-9]*\), cpuf \([0-9]*\).*$/\1 \2 \3/p' "$R/$k-$1.frames" > "$R/$k-$1.gc"
    while read -r tglb tggn tgcn; do
        tgg=$((tgg + tggn))
        tgc=$((tgc + tgcn))
        [ "$tgcn" -gt 0 ] && tgl="$tgl $tglb:$tgcn"
    done < "$R/$k-$1.gc"
    tgw=$(grep -ac "funeos: gl cpu" "$R/$k-$1.log")
    say "WALK_TILEGLOW $1: cpu frames $tgc (gl cpu lines $tgw${tgl:+, by label$tgl}), gpu frames $tgg"
}

tg_press() {
    cancel "$2" "$3"
    shot "$1" "$4" none "$5"
    [ "$4" = home ] && qp_is "$1" front
    tg_report "$1"
}

tileglow_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    lg=$gl0
    noplay start
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP tileglow: no 'funeos: restored' line with tracks, the Playing tile wants a queue"; exit 4; }
    kit swrfd14
    tgp=$(since "$gl0" | sed -n 's/^.*funeos: qp lists .* \([0-9][0-9]*\) pins .*$/\1/p' | tail -n 1)
    tg_press tg-playing 326 529 home -
    if [ -z "$tgp" ]; then
        win_ok "$gl0" tg-pin
        say "WALK_TILEGLOW tg-pin: skipped, no 'funeos: qp lists' line since the start gives the pins"
    elif [ "$tgp" -gt 0 ]; then
        tg_press tg-pin 212 1038 home -
    else
        say "WALK_TILEGLOW tg-pin: skipped, the pins list is empty"
    fi
    kit swlfd14
    home_at tg-hub top
    ry=$(row music)
    tap 400 "$ry"
    keepfb=1
    shot tg-hub hub none 0
    keepfb=0
    say "WALK_TILEGLOW tg-hub: cell 1 at 360 457 can be a letter tile (a cancel acts on neither kind); its kind reads from $R/$k-tg-hub.fb"
    tg_press tg-hubtile 360 457 hub 0
    noplay tg-hubtile
    say "WALK_TILEGLOW done: a CPU frame is the defect on every step; the hub tile's are owed to the G5 rest conversion"
}

t3cold_route() {
    wake
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    lg=$gl0
    noplay start
    mkdir -p "$R/t3c"
    home_at t3c-hub top
    tap 400 "$(row music)"
    shot t3c-hub hub none 0
    tc=1
    t3top=0
    for dw in 300 42; do
        tf=0
        while [ $tf -lt 3 ]; do
            [ $tc -ge 24 ] && { say "WALK_STOP t3c: the first 24 grid cells hold no more albums for the $dw ms leg ($tf of 3)"; exit 4; }
            t3c_open "$tc" "$dw" && tf=$((tf + 1))
            tc=$((tc + 1))
        done
    done
    say "WALK_T3C done: cells 1 to $((tc - 1)) used, each album opened once since the player start"
}

t5press_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    lg=$gl0
    noplay start
    t5p_hub t5
    t5p_rep t5-r2a 560 772 160 2
    t5p_rep t5-r4 160 1102 560 1
    t5p_rep t5-r2b 560 772 160 2
}

chain_case() {
    chn=$1 cht=$2 chg=$3
    shift 3
    chi=0
    for chd in "$@"; do
        chi=$((chi + 1))
        case $chd in
        L) chs=-1 ;;
        R) chs=1 ;;
        esac
        start_at 200 233
        chj=1
        while [ $chj -le 6 ]; do
            move_to $((200 + chs * 140 * chj / 7))
            chj=$((chj + 1))
        done
        chm=$GM
        E=""
        rec 3 53 $((200 + chs * 150))
        rec 0 0 0
        eval "CHD$chi=\$GD CHM$chi=\$chm CHU$chi=\$E\$GU"
    done
    chj=1
    while [ $chj -le $chi ]; do
        [ $chj -gt 1 ] && nap "$chg"
        eval "GD=\$CHD$chj GM=\$CHM$chj chup=\$CHU$chj"
        send 16 16 "$chn flick $chj of $chi" "$chup"
        [ $chj -gt 1 ] && wtq="$wtq|g;$chn gap $((chj - 1));$chg;0;0;$chu;0;$t0"
        chu=$t2
        chj=$((chj + 1))
    done
    shot "$chn" hub none "$cht"
}

chain_back() {
    while [ "$1" -gt "$2" ]; do
        swipe 160 700 560 700 12 35
        set -- $(($1 - 1)) "$2"
        shot "chain-back$1" hub none "$1"
    done
}

chain_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    lg=$gl0
    noplay start
    home_at chain-hub top
    tap 400 "$(row music)"
    shot chain-hub hub none 0
    chain_case chain01 2 32 L L
    chain_back 2 1
    chain_case chain3 4 48 L L L
    chain_back 4 1
    chain_case backforth 1 32 L R
    noplay chain
    pcm_closed
}

album_route() {
    wake
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    lg=$gl0
    noplay start
    mkdir -p "$R/album"
    true > "$R/album/times"
    alb_open alb
    alb_find
    say "WALK_ALBUM pick: letter $AL row $AS, rerun with WALK_ALBLETTER=$AL WALK_ALBSKIP=$AS"
    alb_collapse c 0 12 32 63 89 115 146 177 215
    if cmp -s "$R/album/c-146.fb" "$R/album/c-215.fb"; then
        say "WALK_NOTE album-too-short: c-146 equals c-215, the collapse leg reached the end before 215 u"
        exit 4
    fi
    alb_back c-back 215
    swipe 360 1100 360 300 8 14
    shot alb-fling album
    alb_keep fling
    swipe 360 500 360 1200 8 14
    shot alb-fling-back album
    alb_keep fling-back
    alb_press p0 89 831
    alb_collapse p32 32
    alb_press p32 89 735
    alb_back p32-back 32
    alb_cmp c-back c-0
    alb_cmp fling-back c-0
    for fb in "$R"/album/*.fb; do
        [ -s "$fb" ] || continue
        nm=${fb##*/}
        nm=${nm%.fb}
        say "WALK_ALBUM $nm md5 $(md5sum < "$fb" | cut -c1-32) [$(tr -d '\n' < "${fb%.fb}.state" 2> /dev/null)]"
    done
    sed 's/^/  /' "$R/album/times"
}

slots() {
    since "$sm" | grep -a "slot overflow" > "$R/$k-$1.slots"
    win_ok "$sm" "$1"
    say "WALK_SLOTS $1: $(wc -l < "$R/$k-$1.slots") gl slot overflow lines"
    sed 's/^/  /' "$R/$k-$1.slots"
}

artist_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    qp_is start rest
    gpu_wait
    say "WALK_GPU helper [$(pidof funeos-gl)] binary $X player $P reps $RP"
    lg=$gl0
    noplay start
    j=1
    while [ $j -le "$RP" ]; do
        home_at "t2-hub-$j" top
        lg=$(logsize)
        sm=$lg
        tap 400 "$(row music)"
        shot "t2-hub-$j" hub none 0
        slots "t2-hub-$j"
        sm=$(logsize)
        swipe 560 700 160 700 12 35
        shot "t3-artists-$j" hub none 1
        slots "t3-artists-$j"
        sm=$(logsize)
        tap 360 607
        shot "c06-hub-artist-$j" artist
        slots "c06-hub-artist-$j"
        say "WALK_ARTIST rep $j: c06-hub-artist-$j opened the artist page from the artists pivot's first artist row at 360 607"
        noplay "c06-hub-artist-$j"
        pcm_closed
        sm=$(logsize)
        swipe 14 700 434 700 12 35
        shot "c07-artist-back-$j" hub none 1
        slots "c07-artist-back-$j"
        sm=$(logsize)
        swipe 14 700 434 700 12 35
        shot "t4h-$j" home
        qp_is "t4h-$j" rest
        slots "t4h-$j"
        noplay "t4h-$j"
        j=$((j + 1))
    done
    ss=$(find "$D/svc" -name session.bin 2> /dev/null | head -n 1)
    if [ -z "$ss" ]; then
        say "WALK_NOTE artist: no service session.bin under $D/svc, the service artist leg is skipped"
    else
        say "WALK_NOTE artist: a service session is on the unit ($ss), the service artist leg has no tap path in this route and is skipped"
    fi
    say "WALK_ARTIST $(since "$gl0" | grep -ac "funeos: gl slot overflow, key $pivrow_key ") 'gl slot overflow, key $pivrow_key' (PivRow) lines and $(since "$gl0" | grep -ac "funeos: gl slot overflow") slot overflow lines in all since the start"
    win_ok "$gl0" artist
}

logged() {
    i=0
    while ! since "$lg" | grep -aq "$1" && [ $i -lt 20 ]; do
        nap 1000
        guard
        i=$((i + 1))
    done
    since "$lg" | grep -aq "$1" || { say "WALK_STOP match: no '$1' in the log"; exit 4; }
}

match_pans() {
    lg=$(logsize)
    kit swrs
    kit swlfd14
    tap 96 582
    nap "$((${WALK_SETTLE_MS:-2000}))"
    logged "funeos: motiondump .*/qp-pan-in-$1: "
    shot "match-in-$1" home
    qp_is "match-in-$1" front
    tap 684 564
    nap "$((${WALK_SETTLE_MS:-2000}))"
    logged "funeos: motiondump .*/qp-pan-out-$1: "
    shot "match-out-$1" home
    qp_is "match-out-$1" rest
    logged "funeos: motiondump done"
    since "$lg" | grep -a "funeos: motiondump" | sed 's/^/  /'
    mkdir -p "$R/match"
    for d in "$T/motiondump/qp-pan-in-$1" "$T/motiondump/qp-pan-out-$1"; do
        [ -d "$d" ] || { say "WALK_STOP match: no $d"; exit 4; }
        cp -r "$d" "$R/match/" || { say "WALK_STOP match: copy of $d failed"; exit 4; }
        say "WALK_MATCH ${d##*/}: $(ls "$d" | grep -c '^f.*\.raw$') frames copied"
    done
    rm -rf "${T:?}/motiondump"
}

match_route() {
    wake
    home_from_np start
    shot start home
    gpu_wait
    match_pans gpu
    say "WALK_MATCH dev/nogpu restart for the CPU run"
    restart nogpu
    [ -z "$(pidof funeos-gl)" ] || { say "WALK_STOP match: a helper runs with dev/nogpu"; exit 4; }
    wake
    home_from_np match-cpu
    shot match-cpu home
    match_pans cpu
    ls "$R/match" | sed 's/^/  /'
}

pan() {
    x0=$1 y0=$2 x1=$3 k=$4
    start_at "$x0" "$y0" "$5"
    i=1
    while [ $i -le "$k" ]; do
        if [ "$6" = x ]; then
            move_to $((x0 + (x1 - x0) * i / k))
        else
            move_to $((x0 + (x1 - x0) * i / k)) "$y0"
        fi
        i=$((i + 1))
    done
    send 14 14 "$7" "$GK"
}

kit() {
    q=front
    case $1 in
    swrfd14) pan 150 1000 600 15 7 xy "$1" ;;
    swlfd14)
        pan $(peek) 150 15 7 xy "$1"
        q=rest
        ;;
    swrh) pan 300 "$(row bluetooth)" 690 13 11 x "$1" ;;
    swrs) pan 300 "$(row settings)" 690 13 12 x "$1" ;;
    esac
    if [ "${2:-}" = quick ]; then
        look "$1"
    else
        shot "$1" home
    fi
    qp_is "$1" $q
}

look() {
    n=$((n + 1))
    nap 1500
    guard
    wt_flush
    stnow
    echo "$st" > "$R/$(printf '%02d' $n)-$1.state"
    pid_is "$1"
    for want in "page home" "overlay none" "screen on" "saver off"; do
        case " $st " in *" $want "*) ;; *) say "WALK_STOP $1: want $want, have [$st]"; exit 4 ;; esac
    done
}

mark() {
    n=$((n + 1))
    k=$n
    [ $n -lt 10 ] && k=0$n
    read -r mu _ < /proc/uptime
    echo "$mu STEP $k $1: no dump, $2; its frame lines are in the next shot's file"
}

g16() {
    wake
    home_from_np start
    shot start home
    gpu_wait
    snap start
    say "WALK_G16 plain"
    kit swrfd14
    kit swlfd14
    kit swrfd14
    kit swlfd14
    say "WALK_G16 probe a bluetooth cold"
    kit swrh
    kit swlfd14
    say "WALK_G16 probe b settings"
    kit swrs
    kit swlfd14
    say "WALK_G16 probe c settings again"
    kit swrs
    kit swlfd14
    snap end
    i=0
    while [ $i -lt 63 ]; do
        nap 1000
        guard
        i=$((i + 1))
    done
    snap quiet63
}

bk_scan() {
    since "$gl0" | grep -a -e "funeos: scan[^:]*: [0-9][0-9]* tracks, " -e "funeos: library snapshot [0-9]" > "$R/.bkscan"
    bksl=$(grep -a "funeos: scan[^:]*: [0-9][0-9]* tracks, " "$R/.bkscan" | tail -n 1)
    bkst=$(tail -n 1 "$R/.bkscan")
    rm -f "${R:?}/.bkscan"
    bkn=$(echo "$bksl" | sed -n 's/.*, \([0-9][0-9]*\) books, \([0-9][0-9]*\) to split, .*/\1/p')
    bkp=$(echo "$bksl" | sed -n 's/.*, \([0-9][0-9]*\) books, \([0-9][0-9]*\) to split, .*/\2/p')
    [ -n "$bkn" ] && [ -n "$bkp" ] || return 1
    case $bksl in
    *"funeos: scan"*" done: "*) case $bkst in *"funeos: library snapshot "[0-9]*) return 0 ;; esac ;;
    *"funeos: scan"*" unchanged"*) since "$gl0" | grep -aq "funeos: library snapshot [0-9]" && return 0 ;;
    esac
    return 1
}

bk_wait() {
    bkw=0
    until bk_scan; do
        [ $bkw -lt "$2" ] || { say "WALK_STOP $1: no finished scan line with its library snapshot in $2 s since the start: [${bksl#*funeos: }]"; exit 4; }
        nap 1000
        bkw=$((bkw + 1))
        [ $((bkw % 10)) = 0 ] && guard
    done
    say "WALK_BOOKS $1: ${bksl#*funeos: }"
    [ "$bkn" -ge 2 ] || { say "WALK_STOP $1: the scan lists $bkn books, the route wants 2 or more; no tap at the books item"; exit 4; }
    [ "$bkp" = 0 ] && bkok=1
    return 0
}

bk_healthy() {
    bkh=0
    while [ ! -e "$T/funeos.healthy" ]; do
        [ $bkh -lt "${WALK_HEALTHY_S:-660}" ] || { say "WALK_STOP healthy: no $T/funeos.healthy ${WALK_HEALTHY_S:-660} s into the wait, player $(pidof funeos)"; exit 4; }
        nap 1000
        bkh=$((bkh + 1))
        [ $((bkh % 10)) = 0 ] && guard
    done
    pid_is healthy
    say "WALK_BOOKS healthy after $bkh s of the wait, player $P"
}

bk_gpu() {
    bkgs=0
    bkcs=0
    { cat "$R"/*.frames 2> /dev/null; since "$L"; } | grep -a "funeos: frames [a-z0-9-]* run [0-9]*: " | sed -n 's/.* gpuf \([0-9][0-9]*\), cpuf \([0-9][0-9]*\) .*/\1 \2/p' > "$R/.bkgpu"
    while read -r bkg bkc; do
        bkgs=$((bkgs + bkg))
        bkcs=$((bkcs + bkc))
    done < "$R/.bkgpu"
    rm -f "${R:?}/.bkgpu"
    say "WALK_BOOKS gpu frames $bkgs, cpu frames $bkcs in the walk's frames lines so far, helper $(pidof funeos-gl)"
    [ "$bkgs" -gt 0 ] || { say "WALK_STOP gpu: no GPU frame since the start ($bkcs CPU frames), the looks want the GPU path"; exit 4; }
}

bk_settings() {
    for bkv in scrobble=off onlineLyrics=off onlinePhotos=off companion=off; do
        bkr=${bkv%%=*}=$(ini_get "$D/settings.ini" "${bkv%%=*}")
        [ "$bkr" = "$bkv" ] || { say "WALK_STOP settings: $D/settings.ini reads [$bkr], want $bkv"; exit 4; }
    done
    grep -q '"volume":0[,}]' "$D/state.json" && grep -q '"headsetVolume":0[,}]' "$D/state.json" || { say "WALK_STOP settings: $D/state.json does not read volume and headsetVolume 0"; exit 4; }
    say "WALK_BOOKS settings read back: scrobble=off onlineLyrics=off onlinePhotos=off companion=off, state.json volume and headsetVolume 0, dev [$(for bkd in "$V"/*; do [ -e "$bkd" ] && printf '%s ' "${bkd##*/}"; done)]"
}

bk_close() {
    bkry=$(sed -n 's/.* rect [0-9][0-9]* \([0-9][0-9]*\) [0-9][0-9]* [0-9][0-9]*$/\1/p' "$R/$(printf '%02d' $n)-$1.state")
    { [ -n "$bkry" ] && [ "$bkry" -ge 120 ]; } || { say "WALK_STOP $1: no sheet rect with room above it in the state line"; exit 4; }
    tap 360 $((bkry / 2))
    if [ "$2" = nowplaying ]; then
        bknp=$t2
        nap 2000
        bkcs=$((${WALK_SETTLE_MS:-2000} - 2000))
        [ "$bkcs" -ge 0 ] || bkcs=0
        bk_np "$1-off" "$bkcs"
        shot "$1-off" "$2" none - on "$bkns"
    else
        shot "$1-off" "$2"
    fi
}

bk_np() {
    upms
    if [ "${3:-}" != after ] && [ -n "$bknp" ] && [ $((um + $2 - $(cs "$bknp") * 10)) -lt 4700 ]; then
        bkns=$2
        say "WALK_BOOKS $1: the Now Playing dump comes $((um + bkns - $(cs "$bknp") * 10)) ms after its last tap or open, settle $bkns ms, before the F5 fade"
        return 0
    fi
    [ "${3:-}" != before ] || { say "WALK_STOP $1: the Now Playing dump comes $((um + $2 - $(cs "$bknp") * 10)) ms after its last tap or open, past 4700, no dump before the F5 fade"; exit 4; }
    bkns=$(($(cs "$t2") * 10 + 7000 - um))
    [ "$bkns" -ge "$2" ] || bkns=$2
    say "WALK_BOOKS $1: the Now Playing dump comes $((um + bkns - $(cs "$t2") * 10)) ms after the last input, settle $bkns ms, after the F5 fade"
}

bk_bd() {
    bkbd=
    until since "$lg" | grep -aqE "funeos: frames nowplaying-t10 run [0-9]+: [0-9]+ frames,"; do
        upms
        if [ $((um + 1300 - $(cs "$bknp") * 10)) -ge 4700 ]; then
            bkbd=after
            say "WALK_BOOKS $1: no 'nowplaying-t10' run line (the backdrop fade's) $((um - $(cs "$bknp") * 10)) ms after the tap, the dump goes after the F5 fade"
            return 0
        fi
        nap 1000
    done
    upms
    say "WALK_BOOKS $1: the backdrop fade's 'nowplaying-t10' run ended $((um - $(cs "$bknp") * 10)) ms after the tap or sooner"
}

bk_cell() {
    case $((($1 - 1) % 3)) in
    0) bkx=118 ;;
    1) bkx=360 ;;
    *) bkx=601 ;;
    esac
    bky=$((457 + 303 * (($1 - 1) / 3)))
}

bk_find() {
    bki=2
    while [ $bki -le 9 ]; do
        bk_cell $bki
        lg=$(logsize)
        tap $bkx $bky
        bk_end "$3-cell-$bki" 'page-in|t14' 'album|t14-settled'
        guard
        stnow
        case " $st " in
        *" page books "*" overlay jump "*)
            say "WALK_NOTE $3-cell-$bki: a letter tile, EXIT at 70 75"
            tap 70 75
            shot "$3-letter-$bki" books none 0
            bki=$((bki + 1))
            continue
            ;;
        *" page album "*" overlay none "*) ;;
        *) say "WALK_STOP $3-cell-$bki: want the book page or the jump grid, have [$st]"; exit 4 ;;
        esac
        shot "$3-page-$bki" album none - on 0
        noplay "$3-page-$bki"
        lg=$(logsize)
        tap 89 831
        bknp=$t2
        bk_end "$3-np-$bki" nowplaying-in 'nowplaying|nowplaying-tick'
        bk_bd "$3-np-$bki"
        bk_np "$3-np-$bki" 300 "$bkbd"
        shot "$3-np-$bki" nowplaying none - on "$bkns"
        pcm_closed
        wait_log "$lg" "funeos: track [0-9]* of [0-9]*: " 10 || { say "WALK_STOP $3-np-$bki: no 'funeos: track' line after the play ring"; exit 4; }
        bktl=$(since "$lg" | grep -a "funeos: track [0-9]* of [0-9]*: " | tail -n 1)
        played "$3-np-$bki"
        lg=$(logsize)
        key 4 164 60
        wait_log "$lg" "funeos: paused$" 10 || { say "WALK_STOP $3-np-$bki: no 'funeos: paused' line after the play key"; exit 4; }
        case $bktl in
        *"funeos: track "[0-9]*" of $2: "*/"$1")
            say "WALK_BOOKS $1 at cell $bki: ${bktl#*funeos: }"
            return 0
            ;;
        esac
        say "WALK_NOTE $3-cell-$bki plays [${bktl#*funeos: }], not the $2 chapters of $1: back to the hub, the next cell"
        tap 78 73
        shot "$3-back-$bki" album
        swipe 14 700 434 700 12 35
        shot "$3-hub-$bki" books none 0
        bki=$((bki + 1))
    done
    say "WALK_STOP $3-find: no cell 2 to 9 of the Books hub opens $1"
    exit 4
}

bk_right() {
    dd if="$1" bs=2880 skip="$2" count=$(($3 - $2 + 1)) 2> /dev/null | od -A n -t u1 -v | LC_ALL=C awk '
    { for (j = 1; j <= NF; j++) { c = i % 4; if (c < 3) s += $j; if (c == 3) { x = int(i / 4) % 720; if (s > 300 && x > m) m = x; s = 0 } i++ } }
    END { print m + 0 }'
}

bk_item() {
    { [ "$bkok" = 1 ] && [ "$bkn" -ge 2 ]; } || { say "WALK_STOP $1: no scan since the start listed the books with 0 to split [${bksl#*funeos: }], no tap at 400 466 (the Bluetooth item's place without the books item)"; exit 4; }
    case " $(cat "$R/$(printf '%02d' $n)-$1.state" 2> /dev/null) " in
    *" page home phase home overlay none "*" qp rest "*) ;;
    *) say "WALK_STOP $1: want Home at rest before the books tap, have [$(cat "$R/$(printf '%02d' $n)-$1.state" 2> /dev/null)]"; exit 4 ;;
    esac
    bkf=$R/$(printf '%02d' $n)-$1.fb
    [ "$(wc -c < "$bkf" 2> /dev/null)" = 3686400 ] || { say "WALK_STOP $1: no 720x1280 frame dump at $bkf to read the Home items from, no tap at 400 466"; exit 4; }
    bkx0=$(bk_right "$bkf" 240 310)
    bkx1=$(bk_right "$bkf" 385 465)
    { [ "$bkx0" -ge 420 ] && [ "$bkx0" -le 460 ]; } || { say "WALK_STOP $1: Home's item 0 name band (rows 240 to 310) ends at x $bkx0, music at Home's top (scroll 0) ends at 420 to 460; no tap at 400 466"; exit 4; }
    { [ "$bkx1" -ge 433 ] && [ "$bkx1" -le 473 ]; } || { say "WALK_STOP $1: Home's item 1 name band (rows 385 to 465) ends at x $bkx1, books ends at 433 to 473 (on a Home without it item 1 ends near 634 with bluetooth, or near 643 with streaming on); no tap at 400 466"; exit 4; }
    say "WALK_BOOKS $1: Home item 0 ends at x $bkx0 (music, scroll 0), item 1 at x $bkx1 (books), the tap at 400 466 goes to it"
}

bk_pair() {
    lg=$(logsize)
    tap 120 978
    bk_end "np-title$1" page-in queue
    guard
    stnow
    case " $st " in *" page queue "*) ;; *) say "WALK_STOP np-title$1: the title tap wants the queue page, have [$st]"; exit 4 ;; esac
    lg=$(logsize)
    tap 78 73
    bknp=$t2
    bk_end "np-back$1" page-out 'nowplaying|nowplaying-tick'
    bk_np "np-book$1" 0 before
    shot "np-book$1" nowplaying none - on "$bkns"
    bk_np "np-faded$1" 1000 after
    shot "np-faded$1" nowplaying none - on "$bkns"
    say "WALK_BOOKS pair np-book$1 np-faded$1: np-book$1 before and np-faded$1 after the F5 fade, the title holds the focus from its tap"
}

bk_plain() {
    lg=$(logsize)
    tap 78 73
    bk_end plain-back nowplaying-out album
    lg=$(logsize)
    bk_double
    bknp=$t2
    bk_end plain-open nowplaying-in 'nowplaying|nowplaying-tick'
    bk_np np-plain 0 before
    shot np-plain nowplaying none - on "$bkns"
    bk_np np-plain-faded 1000 after
    shot np-plain-faded nowplaying none - on "$bkns"
    noplay np-plain-faded
    say "WALK_BOOKS pair np-plain np-plain-faded: np-plain before and np-plain-faded after the F5 fade, the open's own ring focus, no knob"
}

bk_double() {
    key 4 164 60
    bkr=$t2
    key 4 164 60
    wtq="$wtq|g;double gap;350;0;0;$bkr;0;$t0"
}

bk_end() {
    nap 2000
    bke=2
    until since "$lg" | grep -aqE "funeos: frames ($2) run [0-9]+: "; do
        [ $bke -lt 10 ] || { say "WALK_STOP $1: no '$2' frames line in 10 s after the press, the motion's end not read, no dump"; exit 4; }
        nap 1000
        bke=$((bke + 1))
    done
    bkm=$(since "$lg" | grep -acE "funeos: frames ($2) run [0-9]+: ")
    bkq=0
    while ! since "$lg" | grep -aqE "funeos: frames ($3) run [0-9]+: "; do
        [ $bke -lt 20 ] || { say "WALK_STOP $1: '$2' run lines still coming 20 s after the press, no rest read, no dump"; exit 4; }
        nap 1000
        bke=$((bke + 1))
        since "$lg" | grep -aqE "funeos: frames ($3) run [0-9]+: " && break
        bkmc=$(since "$lg" | grep -acE "funeos: frames ($2) run [0-9]+: ")
        if [ "$bkmc" = "$bkm" ]; then bkq=$((bkq + 1)); else bkm=$bkmc; bkq=0; fi
        if [ $bkq -ge 2 ]; then
            win_ok "$lg" "$1"
            say "WALK_BOOKS $1: a '$2' run line and 2 s with no further one, no '$3' frame since (the screen at rest), the motion ended before the dump"
            return 0
        fi
    done
    say "WALK_BOOKS $1: a '$2' run and a '$3' run after it are in the log since the press, the motion ended before the dump"
}

bk_still() {
    since "$lg" | grep -aq -e "funeos: paused$" -e "funeos: stopped$" || { win_ok "$lg" "$1"; return 0; }
    say "WALK_STOP $1: a 'funeos: paused' or 'funeos: stopped' line since the step's mark, $BF no longer plays"
    exit 4
}

bk_live() {
    lg=$(logsize)
    key 4 164 60
    wait_log "$lg" "funeos: playing$" 10 || { say "WALK_STOP book-play: no 'funeos: playing' line after the play key on the book page"; exit 4; }
    pcm_closed
    say "WALK_BOOKS book-play: $BF plays on its page (silent: noaudio and nullsink), the T7 press 4 s or more later"
    nap 3000
    shot t7-before album none - on 1000
    bk_still t7-before
    lg=$(logsize)
    bk_double
    bknp=$t2
    bk_end t7-open nowplaying-in 'nowplaying|nowplaying-tick'
    bk_np t7-open 1000
    shot t7-open nowplaying none - on "$bkns"
    bk_still t7-open
    pcm_closed
    lg=$(logsize)
    tap 78 73
    bk_end t8-return nowplaying-out album
    upms
    bk8=$um
    shot t8-return album none - on 1900
    upms
    bk8=$((bk8 + 2900 - um))
    [ "$bk8" -gt 0 ] || bk8=0
    shot t8-later album none - on "$bk8"
    bk_still t8-later
}

bk_dumps() {
    shot t7d-before album none - on 3000
    lg=$(logsize)
    look_flag t7
    bk_double
    bknp=$t2
    look_md t7d
    bk_np t7d-open 3000
    shot t7d-open nowplaying none - on "$bkns"
    bk_still t7d-open
    lg=$(logsize)
    look_flag t8
    tap 78 73
    look_md t8d
    shot t8d-return album none - on 3000
    bk_still t8d-return
    lg=$(logsize)
    key 4 164 60
    wait_log "$lg" "funeos: paused$" 10 || { say "WALK_STOP book-pause: no 'funeos: paused' line after the play key on the book page"; exit 4; }
    say "WALK_BOOKS book-pause: $BF paused on its page by the play key"
}

books_route() {
    bkok=0
    bknp=
    bkn=0
    bksl=
    wake
    keepfb=1
    home_from_np start
    shot start home
    gpu_wait
    bk_settings
    bk_wait start 900
    if [ "$bkp" != 0 ]; then
        say "WALK_BOOKS $bkp files to split after the first scan, a restart for the second"
        restart
        gpu_wait
        wake
        home_from_np restart
        shot restart home
        bk_wait restart 300
    fi
    [ "$bkp" = 0 ] || { say "WALK_STOP books: $bkp files still to split after the second scan"; exit 4; }
    bk_healthy
    gpu_wait
    bk_gpu
    wake
    home_from_np healthy
    shot home-books home none - on 2000
    bk_item home-books
    lg=$(logsize)
    tap 400 466
    bk_end n2-cold page-in books
    shot n2-cold books none 0 on 3000
    swipe 14 700 434 700 12 35
    shot n2-home home none - on 3000
    bk_item n2-home
    lg=$(logsize)
    tap 400 466
    bk_end n2-warm page-in books
    shot n2-warm books none 0 on 3000
    bk_find "$BF" "$BC" book
    bk_plain
    bk_pair ""
    tap 360 1195
    bknp=$t2
    nap 2000
    bk_np speed-sheet 0
    shot speed-sheet nowplaying sheet - on "$bkns"
    bk_close speed-sheet nowplaying
    tap 78 73
    shot book-spot album none - on 3000
    alb_down 360 1180
    alb_to 360 1102 4
    alb_to 360 502 100
    shot book-scroll album none - on 600
    alb_up
    shot book-last album none - on 3000
    alb_down 360 600
    alb_to 360 678 4
    alb_to 360 1250 96
    shot book-pull album none - on 600
    alb_up
    shot book-top album none - on 3000
    hold 360 300 800
    shot book-sheet album sheet - on 2000
    bk_close book-sheet album
    hold 360 1000 800
    shot chapter-sheet album sheet - on 2000
    bk_close chapter-sheet album
    bk_live
    bk_dumps
    swipe 14 700 434 700 12 35
    shot back-books books none 0
    bk_find "$BF2" "$BC2" book2
    bk_pair 2
    lg=$(logsize)
    tap 78 73
    bk_end book2-return nowplaying-out album
    shot book2-return album none - on 2000
    swipe 14 700 434 700 12 35
    shot back-books2 books none 0
    swipe 14 700 434 700 12 35
    shot back-home home
    qp_is back-home rest
    say "WALK_BOOKS done: $n steps, looks in $R"
}

sim_ok() {
    case $1 in
    [0-9] | [0-9][0-9] | [0-9][0-9][0-9] | [0-9]\ fence | [0-9][0-9]\ fence | [0-9][0-9][0-9]\ fence) return 0 ;;
    esac
    say "WALK_STOP WALK_SIM $1, want a frame count of 1 to 3 digits, then fence or nothing"
    return 1
}

ups() {
    E=""
    rec 3 47 0
    rec 3 57 -1
    rec 1 330 0
    rec 0 0 0
    GU=$E
    E=""
    rec 3 57 -1
    rec 1 330 0
    rec 0 0 0
    GK=$E
}

[ -n "${WALK_LIB:-}" ] && return 0
if [ "$mode" = keeps ]; then
    shift
    keeps "$@"
    exit $?
fi
wok=0
case $W in
*..* | *[[:space:]]* | *//* | */./* | */. | */) ;;
/data/local/tmp/?*) wok=1 ;;
esac
[ $wok = 1 ] || { say "WALK_STOP WALK_DIR $W is not a plain path under /data/local/tmp/"; echo WALKDONE; exit 2; }
if [ "$mode" = deadman ]; then
    deadman "$2"
    exit 0
fi
bok=0
case $BADC in
*..* | *[[:space:]]* | *//* | */./* | */. | */) ;;
/data/local/tmp/?*)
    case "$BADC/" in
    "$S/"* | "$W/"*) ;;
    *) bok=1 ;;
    esac
    ;;
esac
[ $bok = 1 ] || {
    say "WALK_STOP WALK_BADC $BADC is not a plain path under /data/local/tmp/ outside $W"
    echo WALKDONE
    exit 2
}
aside_refuse || { echo WALKDONE; exit 5; }
take_lock || exit $?
if [ $shared = 0 ]; then
    echo $$ > "$LK/pid"
    echo "$O" > "$LK/owner"
else
    bpre=0
    [ ! -e "$LK/busy" ] || bpre=1
    echo "$O" > "$LK/busy" || {
        rm -f "${LK:?}/rlock.$$"
        say "WALK_LOCKED cannot mark $LK/busy"
        echo WALKDONE
        exit 75
    }
    echo "$$ $(pid_start $$)" > "$LK/busypid" || {
        rm -f "${LK:?}/rlock.$$"
        [ $bpre = 1 ] || rm -f "${LK:?}/busy"
        say "WALK_LOCKED cannot mark $LK/busypid"
        echo WALKDONE
        exit 75
    }
    rm -f "${LK:?}/rlock.$$"
fi
own=1
kt0=$(cat /proc/sys/kernel/tainted 2> /dev/null)
kd0=$(dmesg 2> /dev/null | wc -l)
trap fin EXIT
trap 'exit 130' INT TERM HUP
aside_clear
mkdir -p "$W"
rm -f "$W/nap.fifo"
mkfifo "$W/nap.fifo" 2> /dev/null && command exec 6<> "$W/nap.fifo" && NAPFD=1
if [ "$mode" = restore ]; then
    logs_guard || { keep=1; say "WALK_STOP the play logs of $S could not be kept aside, nothing restored"; exit 5; }
    say "WALK_RESTORE mode, save in $S: $(ls "$S" 2> /dev/null | tr '\n' ' ')"
    [ -e "$S/done" ] && saved=1
    I0=$(irq)
    tripped=1
    exit 0
fi
[ "$mode" = walk ] || { say "WALK_STOP mode $mode, want walk or restore"; exit 2; }
case $RT in
walk | g16 | soak | pans | kill | sim | match | look | motion | npopen | volfade | albcol | pausehold | tiltprobe | artist | t6 | album | t5press | t3cold | chain | tileglow | books) ;;
*) say "WALK_STOP WALK_ROUTE $RT, want walk, g16, soak, pans, kill, sim, match, look, motion, npopen, volfade, albcol, pausehold, tiltprobe, artist, t6, album, t5press, t3cold, chain, tileglow or books"; exit 2 ;;
esac
if [ "$RT" = books ]; then
    case $BC in [1-9] | [1-9][0-9]) ;; *) BF= ;; esac
    case $BC2 in [1-9] | [1-9][0-9]) ;; *) BF2= ;; esac
    [ -n "$BF" ] || { say "WALK_STOP the books route wants WALK_BOOK, the file name of the book it opens, and WALK_BOOK_TRACKS, its chapter count: have [${WALK_BOOK:-}] [$BC]"; exit 2; }
    { [ -n "$BF2" ] && [ "$BF2" != "$BF" ]; } || { say "WALK_STOP the books route wants WALK_BOOK2, a second book with no stretch, and WALK_BOOK2_TRACKS, its chapter count: have [${WALK_BOOK2:-}] [$BC2]"; exit 2; }
fi
case $PL:$RT in
null:* | real:soak | real:pans) ;;
*) say "WALK_STOP WALK_PLAY $PL with route $RT, want null, or real with the soak or pans route"; exit 2 ;;
esac
case $RT in
soak | pans | kill | sim | match | look | motion | npopen | pausehold | tiltprobe | t6 | album | t5press | t3cold | chain | tileglow | books)
    [ ! -e "$T/gpuhung" ] || { say "WALK_STOP $T/gpuhung is set, the GPU is off for this boot"; exit 5; }
    ;;
esac
sim_ok "$SIM" || exit 2
[ "$RT" = albcol ] && [ -z "${WALK_REPS:-}" ] && RP=3
case $RT:$RP in
albcol:[1-9] | *:1 | *:2) ;;
*) say "WALK_STOP WALK_REPS $RP, want 1 or 2, or 1 to 9 with route albcol"; exit 2 ;;
esac
case $AL:$AS:$AT in
[a-z#]:[0-9]:[1-9] | [a-z#]:[1-9][0-9]:[1-9] | [a-z#]:[0-9]:[1-9][0-9] | [a-z#]:[1-9][0-9]:[1-9][0-9]) ;;
*) say "WALK_STOP WALK_ALBLETTER $AL WALK_ALBSKIP $AS WALK_ALBTRY $AT, want a to z or #, 0 to 99 and 1 to 99"; exit 2 ;;
esac
[ "$RT" = npopen ] && [ "$RP" != 1 ] && { say "WALK_STOP WALK_REPS $RP with route npopen, want 1"; exit 2; }
case $UP:$RT in
0:* | 1:walk | 1:motion) ;;
*) say "WALK_STOP WALK_UPPROBE $UP with route $RT, want 0, or 1 with the walk or motion route"; exit 2 ;;
esac
case $DU$AV:$RT in
11:* | 0[01]:albcol | 10:albcol) ;;
*) say "WALK_STOP WALK_DUMP $DU WALK_ALBCOL $AV with route $RT, want 1 and 1, or 0 or 1 each with the albcol route"; exit 2 ;;
esac
case $DP:$RT in
0:* | 1:g16) ;;
*) say "WALK_STOP WALK_DEPTH2 $DP with route $RT, want 0, or 1 with the g16 route"; exit 2 ;;
esac
case $KS in
[0-9]* | [A-Z]*) ;;
*) say "WALK_STOP WALK_KILLSIG $KS, want a signal number or name"; exit 2 ;;
esac
rm -f "$W/done.fifo"
mkfifo "$W/done.fifo" 2> /dev/null && command exec 8<> "$W/done.fifo" && DONEFD=1
I0=$(irq)
[ -n "$I0" ] || { say "WALK_STOP no himax_tp line in /proc/interrupts"; exit 5; }
hold_ok watch
say "WALK_WATCH 60 s of the touch IRQ before any change"
quiet 60 || { say "WALK_STOP the touch IRQ moved in the 60 s watch, someone is on the unit"; exit 5; }
[ -n "$NOBT" ] || { say "WALK_STOP WALK_NOBT names no phone to keep the receiver and the companion off"; exit 2; }
bc=$(bt_seen companionPhone)
bl=$(bt_seen btLastPhone)
say "WALK_BT companionPhone $bc, btLastPhone $bl"
skd=""
for skx in "$W"/kept/*/scrob; do
    [ -d "$skx" ] && skd="$skd $skx"
done
[ -z "$skd" ] || say "WALK_BT scrobble login left in kept dirs by earlier walks:$skd; put each back in $D/scrob by its list with funeOS stopped once companion is on and companionPhone names the phone it was made with"
img_keep "$bc" "$bl" || exit 5
[ "$bc" = match ] && say "WALK_NOTE companionPhone is a WALK_NOBT phone: the walk runs with companion=off and the restore starts funeOS with companion=off, the one change to settings.ini"
[ "$bl" = "no match" ] || { say "WALK_STOP btLastPhone is a WALK_NOBT phone: set it to the run's peer with funeOS stopped first"; exit 5; }
poweron_ok "$D/settings.ini" || exit 5
pending
rm -f "${W:?}/deadman.log"
cl0=$(csize "$D/crash.log")
cl1=$(csize "$D/crash.log.1")
need=400000
[ "$RT" = match ] && need=1200000
[ "$RT" = look ] && need=1200000
[ "$RT" = album ] && need=560000
free=$(df -k /data | tail -n 1 | tr -s ' ' | cut -d' ' -f4)
[ "${free:-0}" -gt $need ] || { say "WALK_STOP /data has ${free} kB free, want $need"; exit 5; }
if [ "$RT" = match ] || [ "$RT" = look ]; then
    tf=$(df -k "$T" | tail -n 1 | tr -s ' ' | cut -d' ' -f4)
    [ "${tf:-0}" -gt 400000 ] || { say "WALK_STOP $T has ${tf} kB free, the pan dumps want 400000"; exit 5; }
fi
[ "$RT" = books ] && { tf=$(df -k "$T" | tail -n 1 | tr -s ' ' | cut -d' ' -f4); [ "${tf:-0}" -gt 200000 ] || { say "WALK_STOP $T has ${tf} kB free, the books route's motion dumps want 200000"; exit 5; }; }
ts=${WALK_TOUCH:-$(evdev himax)}
ks=${WALK_KEYDEV:-$(evdev gpio-keys)}
ps=${WALK_POWERDEV:-$(evdev snvs-powerkey)}
[ -n "$ts" ] && [ -n "$ps" ] || { say "WALK_STOP input devices touch [$ts] power [$ps]"; exit 5; }
if [ "$K" = 1 ] && [ -z "$B" ]; then
    say "WALK_NOTE the key steps run only on a dev binary with noaudio and nullsink: no WALK_BIN, keys off"
    K=0
fi
[ "$K" = 1 ] && [ -z "$ks" ] && { say "WALK_STOP WALK_KEYS=1 and no keys device"; exit 5; }
{ [ "$RT" = motion ] || [ "$RT" = npopen ] || [ "$RT" = pausehold ] || [ "$RT" = tiltprobe ] || [ "$RT" = books ]; } && [ "$K" != 1 ] && { say "WALK_STOP the $RT route needs the keys: WALK_BIN and WALK_KEYS 1"; exit 5; }
if [ "$PL" = real ]; then
    [ -n "$ks" ] || { say "WALK_STOP WALK_PLAY=real needs the keys device for the play key"; exit 5; }
    if [ -e "$V/noaudio" ] || [ -e "$V/nullsink" ]; then
        say "WALK_STOP WALK_PLAY=real with dev/noaudio or dev/nullsink on the unit before the walk"
        exit 5
    fi
fi
[ -z "$B" ] || [ -f "$B" ] || { say "WALK_STOP WALK_BIN $B is not a file"; exit 5; }
[ -z "$B" ] || [ ! -e "$V/funeos" ] || { say "WALK_STOP WALK_BIN given and $V/funeos is already there"; exit 5; }
[ -z "$B" ] || md5_ok "$HB" || {
    say "WALK_STOP WALK_BINMD5 [$HB] is not 32 lowercase hex digits, the md5 of WALK_BIN"
    exit 5
}
[ -z "$GL" ] || md5_ok "$HG" || {
    say "WALK_STOP WALK_GLMD5 [$HG] is not 32 lowercase hex digits, the md5 of WALK_GL"
    exit 5
}
[ -z "$GL" ] || [ -f "$GL" ] || { say "WALK_STOP WALK_GL $GL is not a file"; exit 5; }
[ -z "$GL" ] || [ ! -e "$V/funeos-gl" ] || { say "WALK_STOP WALK_GL given and $V/funeos-gl is already there"; exit 5; }
[ -z "$GL" ] || [ -n "$B" ] || { [ ! -e "$D/player" ] && [ ! -L "$D/player" ]; } || { say "WALK_STOP WALK_GL given without WALK_BIN and a player update is in $D/player, whose player runs only its own helper"; exit 5; }
if [ -n "$GL" ] && [ "$(sed -n 's/^gl:x:\([0-9][0-9]*\):.*/\1/p' "$GR")" != "$GID" ]; then
    say "WALK_STOP WALK_GL needs group gl $GID in /etc/group, the helper runs as $GID"
    exit 5
fi
case $W in "$PR"/*/*) say "WALK_STOP WALK_DIR $W is more than one level under $PR, where no later walk sees its save"; exit 2 ;; esac
save || { say "WALK_STOP save failed"; exit 5; }
saved=1
if [ -n "$B" ] && { [ -e "$D/player" ] || [ -L "$D/player" ]; }; then
    slot_sum > "$S/slot" || { say "WALK_STOP the write of $S/slot failed"; exit 5; }
    say "WALK_PLSLOT a player update is in $D/player [$(tr '\n' ';' < "$S/slot")], WALK_BIN runs beside it: an AUTO UPDATE install during the walk is refused while $V/funeos or $V/funeos-gl exists (funeos-plslot install refuses dev)"
fi
rm -rf "${R:?}"
mkdir -p "$R"
say "WALK_GPU before: $(tr '\n' ';' < "$S/gpu.before")"
if [ ! -e "$V/noscrob" ]; then
    if [ ! -d "$V" ]; then
        mkdir "$V" && chmod 755 "$V"
    fi
    true > "$V/noscrob" || { say "WALK_STOP the write of $V/noscrob failed"; exit 5; }
    pidof funeos > /dev/null && kill -HUP $(pidof funeos)
fi
stop_player || { stopfail=1; say "WALK_STOP funeos still running after the stop"; exit 5; }
bt_down || { say "WALK_STOP the Bluetooth stack is up after the walk's stop, nothing else changed"; exit 5; }
logs_aside || { say "WALK_STOP the play log aside failed, the restore puts back what moved"; exit 5; }
tok_aside || { say "WALK_STOP the companion token move aside failed, the restore puts back what moved"; exit 5; }
scrob_aside || { say "WALK_STOP the scrobble login move aside failed, the restore puts back what moved"; exit 5; }
if [ ! -d "$V" ]; then
    mkdir "$V" && chmod 755 "$V"
fi
true > "$V/noaudio" || { say "WALK_STOP the write of $V/noaudio failed"; exit 5; }
true > "$V/nullsink" || { say "WALK_STOP the write of $V/nullsink failed"; exit 5; }
true > "$V/log" || { say "WALK_STOP the write of $V/log failed"; exit 5; }
true > "$V/frames" || { say "WALK_STOP the write of $V/frames failed"; exit 5; }
[ "$UP" != 1 ] || true > "$V/upprobe" || { say "WALK_STOP the write of $V/upprobe failed"; exit 5; }
[ "${WALK_STEP:-0}" != 1 ] || true > "$V/stepclock" || { say "WALK_STOP the write of $V/stepclock failed"; exit 5; }
if [ -n "$B" ] && [ $(($(up_s) - stop_at)) -gt 30 ]; then
    say "WALK_NOTE $(($(up_s) - stop_at)) s since the stop, no time for the install under the 35 s cap: image binary, keys off"
    K=0
    B=""
elif [ -n "$B" ]; then
    src_check "$B" "$HB" || exit 5
    echo "$HB" > "$S/madebin"
    feed
    cp "$B" "$V/funeos" && chown 0:0 "$V/funeos" && chmod 755 "$V/funeos" || {
        rm -f "${V:?}/funeos"
        say "WALK_STOP the copy of $B to $V/funeos failed"
        exit 5
    }
    copy_check "$V/funeos" "$S/madebin" "$B" "no start" || exit 5
    feed
    if [ $(($(up_s) - stop_at)) -gt 30 ]; then
        rm -f "${V:?}/funeos"
        [ -z "$(ls -d "$V/funeos" 2> /dev/null)" ] || { copy_stuck "$V/funeos"; exit 5; }
        say "WALK_NOTE $(($(up_s) - stop_at)) s since the stop after the copy, past 30 s: the copy is removed, image binary, keys off"
        K=0
        B=""
    fi
fi
if [ -n "$GL" ] && [ $(($(up_s) - stop_at)) -gt 30 ]; then
    say "WALK_NOTE $(($(up_s) - stop_at)) s since the stop, no time for the helper install under the 35 s cap: image helper"
    GL=""
elif [ -n "$GL" ]; then
    src_check "$GL" "$HG" || exit 5
    echo "$HG" > "$S/madegl"
    feed
    cp "$GL" "$V/funeos-gl" && chown "0:$GID" "$V/funeos-gl" && chmod 750 "$V/funeos-gl" && gl_mode || {
        rm -f "${V:?}/funeos-gl"
        say "WALK_STOP the copy of $GL to $V/funeos-gl failed (root:gl 750)"
        exit 5
    }
    copy_check "$V/funeos-gl" "$S/madegl" "$GL" "no start" || exit 5
    feed
    if [ $(($(up_s) - stop_at)) -gt 30 ]; then
        rm -f "${V:?}/funeos-gl"
        [ -z "$(ls -d "$V/funeos-gl" 2> /dev/null)" ] || { copy_stuck "$V/funeos-gl"; exit 5; }
        say "WALK_NOTE $(($(up_s) - stop_at)) s since the stop after the helper copy, past 30 s: the copy is removed, image helper"
        GL=""
    fi
fi
if [ -n "${WALK_GL:-}" ] && [ -n "${WALK_BIN:-}" ] && { [ -z "$GL" ] || [ -z "$B" ]; }; then
    say "WALK_STOP WALK_BIN and WALK_GL ship together, one was dropped by the install cap (player ${B:-image}, helper ${GL:-image})"
    exit 5
fi
[ -n "$B" ] || [ ! -e "$S/slot" ] || { say "WALK_STOP WALK_BIN dropped by the install cap with a player update in $D/player, whose player would run instead"; exit 5; }
if [ -n "${WALK_GL:-}" ] && [ -z "$GL" ]; then
    case $RT in
    g16 | soak | pans | kill | sim | match | look | motion | npopen | pausehold | tiltprobe | chain | books)
        say "WALK_STOP WALK_GL dropped, the $RT route needs the dev helper"
        exit 5
        ;;
    esac
fi
{ [ "$RT" = motion ] || [ "$RT" = npopen ] || [ "$RT" = pausehold ] || [ "$RT" = tiltprobe ] || [ "$RT" = books ]; } && [ "$K" != 1 ] && { say "WALK_STOP keys dropped by the install cap, the $RT route needs them"; exit 5; }
dmd5 "$S/data.before" || { say "WALK_STOP the data list of $D was not written"; exit 5; }
case $RT in
kill | sim)
    echo "0 walk" > "$D/gpufail"
    rm -f "${D:?}/gpu.hang"
    ;;
esac
[ "$RT" = sim ] && echo "$SIM" > "$V/gpusim"
if [ "$RT" = match ]; then
    [ -e "$T/motiondump" ] || mdmade=1
    echo "qp-pan-in qp-pan-out" > "$V/motiondump"
fi
if [ "$RT" = look ]; then
    [ ! -e "$T/motiondump" ] || { say "WALK_STOP $T/motiondump is there before the look walk"; exit 5; }
    mdmade=1
fi
[ "$RT" = books ] && { [ ! -e "$T/motiondump" ] || { say "WALK_STOP $T/motiondump is there before the books walk"; exit 5; }; mdmade=1; }
[ "$DP" != 1 ] || true > "$V/depth2" || { say "WALK_STOP the write of $V/depth2 failed"; exit 5; }
volume0 || { say "WALK_STOP $D/state.json does not read as zero after the write"; exit 5; }
walk_settings
gl0=$(logsize)
il=$gl0
xl=$gl0
start_player || {
    [ -z "$B" ] || say "WALK_NOTE the copy $V/funeos reads md5 $(md5sum "$V/funeos" 2> /dev/null | cut -d' ' -f1)" \
        "after the failed start, the host md5 $(cat "$S/madebin" 2> /dev/null)"
    [ -z "$GL" ] ||
        say "WALK_NOTE the copy $V/funeos-gl reads md5 $(md5sum "$V/funeos-gl" 2> /dev/null | cut -d' ' -f1)" \
            "after the failed start, the host md5 $(cat "$S/madegl" 2> /dev/null)"
    say "WALK_STOP funeos not up after the start"
    exit 5
}
for f in $LOGS; do
    [ -e "$D/$f" ] && md5sum "$D/$f" | sed "s| .*| $f|" >> "$S/freshmd5"
done
P=$(pidof funeos)
X=$(readlink "/proc/$P/exe")
if [ -n "$B" ]; then
    case $X in */dev/funeos) ;; *) say "WALK_STOP WALK_BIN installed but funeos runs $X"; exit 5 ;; esac
fi
L=$(logsize)
quiet 15 || { tripped=1; say "WALK_STOP the touch IRQ moved in the 15 s after the start, someone is on the unit"; exit 3; }
hold_ok start
I0=$(irq)
gl_check start
say "WALK_BEGIN player $P exe $X helper $(pidof funeos-gl) gl ${GL:-image} touch $ts keys ${ks:-none} power $ps irq $I0 keys $K step ${WALK_STEP:-0} route $RT play $PL reps $RP upprobe $([ -e "$V/upprobe" ] && echo on || echo off) settings [$wk]"
[ "$RT" = g16 ] && say "WALK_GPU dev/depth2 $([ -e "$V/depth2" ] && echo on || echo off) at the start"
[ "$RT" = sim ] && say "WALK_SIM dev/gpusim [$(cat "$V/gpusim")] at the start"
[ "$RT" = match ] && say "WALK_MATCH dev/motiondump [$(cat "$V/motiondump")] at the start"
ups
command exec 3> "/dev/input/$ts" 5> "/dev/input/$ps" || { say "WALK_STOP the touch or power device would not open for writing"; exit 5; }
{ [ "$K" != 1 ] && [ "$PL" != real ]; } || command exec 4> "/dev/input/$ks" || { say "WALK_STOP the keys device would not open for writing"; exit 5; }
fds=1
memline start
case $RT in
g16) g16 ;;
soak) soak ;;
pans) pans ;;
kill) kill_route ;;
sim) sim_route ;;
match) match_route ;;
look) look_route ;;
motion) motion_route ;;
npopen) npopen_route ;;
volfade) volfade_route ;;
albcol) albcol_route ;;
pausehold) pausehold_route ;;
tiltprobe) tiltprobe_route ;;
artist) artist_route ;;
t6) t6_route ;;
album) album_route ;;
t5press) t5press_route ;;
chain) chain_route ;;
t3cold) t3cold_route ;;
tileglow) tileglow_route ;;
books) books_route ;;
*) walk ;;
esac
parts_end
idscan
[ "$idn" = 1 ] &&
    say "WALK_IDENT a new unit id came up in the walk's log window"
say "WALK_END $n steps"
