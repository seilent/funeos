#!/bin/sh
W=${WALK_DIR:-/var/tmp/funeos-walk}
U=${WALK_USER:-blockie}
UI=${WALK_UID:-1000}
XR=/run/user/$UI
D=${WALK_DATA:-/var/home/$U/.local/share/funeos}
T=$XR/funeos
O=${WALK_OWNER:-}
S=$W/save
R=$W/run
MR=/var/lib/blockie/data
M=$MR/music
LW=$MR/funeos-walk
LL=$LW/lib
LD=$LW/data
V=$LD/dev
WS=${WALK_SET:-/var/tmp/funeos-walk-set}
C=$D/card
PLD=$M/Playlists
SL=$M/.scrobbler.log
UNIT=blockie-funeos.service
DI=$XR/systemd/user/$UNIT.d
DF=$DI/zz-funeos-walk.conf
SC=/run/blockie-session/session-current
BL=/sys/class/leds/lcd-backlight/brightness
BS=$XR/blockie-backlight
TI=${WALK_TOUCHIRQ:-hyn}
RT=${WALK_ROUTE:-walk}
RP=${WALK_REPS:-1}
FL="noaudio nullsink log frames stepclock saverorder"
LK=/tmp/funeos-devlock
VMAX=0.10
MP=${WALK_MOVE_US:-7870}
SY=${WALK_SYS:-/sys}
PC=${WALK_PROC:-/proc}
OW=960
OH=720
TK=${WALK_TOKENS:-$W/tokens-pb.txt}
TN="u canvasW canvasH homeTextX homeBarX homeBarTop homeFirstBaseline homePitch homeWatermarkBaseline homeWatermarkGap
homeRingHitBottom qpPeekX qpPeekY qpPeekScale qpEdge qpTile qpGutter qpBaseline qpPlayTop motion.quickplayMenuX
motion.quickplayMenuY motion.quickplayScale page.contentTop rowHeight gridX gridTile gridGap jumpLeft jumpTop
jumpPitch jumpGap jumpExitCx jumpExitTop npBackRing npBackRingX npBackRingY npRingCx1 npRingY npTitleY npNextDrop
npNextCount npNextLinePitch capHeight type.npViewTitle.size npTextX npArtX npArtTop npArt npSeekBandX0 statusTop
vol.ringY vol.hit"
HI=6
mode=${1:-walk}
n=0
ns=0
tid=100
own=0
fds=0
tripped=0
stopfail=0
fresh=0
saved=0
keep=0
tdown=0
realbad=0
L=""
gl0=""
lg=""
keepfb=1
XM=0
XW=$OW
YM=0
YW=$OH
UG=""

say() {
    read -r su _ < /proc/uptime
    echo "$su $*"
}

up_s() { cut -d. -f1 /proc/uptime; }

upnow() {
    read -r UP _ < /proc/uptime
    UP=${UP%%.*}
}

msl() {
    mz=$(($1 / 1000)).$(($1 % 1000 / 100))$(($1 % 100 / 10))$(($1 % 10))
    if [ -p "${WF:-}" ]; then
        read -r -t "$mz" _ <> "$WF"
        return 0
    fi
    sleep "$mz"
}

pad2() {
    K=$1
    [ "$1" -lt 10 ] && K=0$1
    return 0
}

isnum() {
    case $1 in '' | *[!0-9]*) return 1 ;; esac
    return 0
}

evdev() {
    grep -i -A6 "^N: Name=.*$1" /proc/bus/input/devices | grep -o 'event[0-9]*' | head -n 1
}

irq() {
    grep -i -e "$TI" /proc/interrupts | awk '{ s = 0; for (i = 2; i <= NF && $i ~ /^[0-9]+$/; i++) s += $i; print s; exit }'
}

uw() { runuser -u "$U" -- env XDG_RUNTIME_DIR="$XR" DBUS_SESSION_BUS_ADDRESS="unix:path=$XR/bus" "$@"; }

owned() { chown "$UG" "$1" && chmod "$2" "$1"; }

flag() { : > "$V/$1" && owned "$V/$1" 644; }

same() { [ "$(md5sum < "$1")" = "$(md5sum < "$2")" ]; }

lit() {
    bl=$(cat "$BL" 2> /dev/null)
    isnum "$bl" && [ "$bl" -gt 0 ] && [ ! -e "$BS" ]
}

dark() {
    echo "the panel is blanked ($BL reads [$(cat "$BL" 2> /dev/null)]$([ -e "$BS" ] && echo ", $BS is set")), no pad key is sent to wake it"
}

dim() { lit || echo ", $(dark)"; }

quiet() {
    q0=$(irq)
    i=0
    while [ $i -lt "$1" ]; do
        sleep 1
        i=$((i + 1))
        [ "$(irq)" = "$q0" ] || return 1
    done
    return 0
}

absread() {
    python3 -c 'import fcntl, struct, sys; f = open(sys.argv[1], "rb"); print(*[" ".join(map(str, struct.unpack("6i", fcntl.ioctl(f, 0x80184540 + a, bytes(24)))[1:3])) for a in (0x35, 0x36)])' "/dev/input/$1" 2> /dev/null
}

absset() {
    set -- $1
    [ $# = 4 ] && isnum "$1" && isnum "$2" && isnum "$3" && isnum "$4" && [ "$2" -gt "$1" ] && [ "$4" -gt "$3" ] || return 1
    XM=$1
    XW=$(($2 - $1 + 1))
    YM=$3
    YW=$(($4 - $3 + 1))
}

tk_load() {
    if [ ! -r "$TK" ]; then
        say "WALK_STOP no token file $TK: push tokens-pb.txt from the commit the installed pb set was built from (WALK_TOKENS overrides)"
        return 1
    fi
    tv=$(WANT=$TN awk '
BEGIN { n = split(ENVIRON["WANT"], w) }
{ for (i = 1; i <= n; i++) if ($1 == w[i] && !(w[i] in v)) v[w[i]] = $2 }
END {
    for (i = 1; i <= n; i++) {
        k = w[i]
        if (!(k in v)) { print "no token " k; exit 1 }
        if (v[k] !~ /^-?[0-9]+(\.[0-9]+)?$/) { print "token " k " reads [" v[k] "]"; exit 1 }
    }
    for (i = 1; i <= n; i++) {
        s = w[i]
        gsub(/\./, "_", s)
        printf "T_%s=%.0f\n", s, v[w[i]] * 1000
    }
}' "$TK")
    case $tv in
    T_*) ;;
    *) say "WALK_STOP $TK: ${tv:-no output from awk}"; return 1 ;;
    esac
    eval "$tv"
}

rd() { echo $((($1 + 500) / 1000)); }

points() {
    CW=$((T_canvasW * T_u / 1000000))
    CH=$((T_canvasH * T_u / 1000000))
    if [ $CW -le 0 ] || [ $CW -gt $OW ] || [ $CH -le 0 ] || [ $CH -gt $OH ]; then
        say "WALK_STOP $TK: canvas $CW x $CH px does not fit the $OW x $OH output"
        return 1
    fi
    OX=$(((OW - CW) / 2))
    PU=$((T_u / 10))
    cx=$(rd $((T_canvasW / 2)))
    cy=$(rd $((T_canvasH / 2)))
    sy=$((cy + 73))
    hx=$(rd $((T_homeTextX + 48000)))
    ht=$((T_homeFirstBaseline - T_homeBarTop + 15000))
    hl=$((HI * T_homePitch - (T_homeWatermarkBaseline - T_homeWatermarkGap - T_homeFirstBaseline + T_homePitch)))
    [ $hl -ge 1000 ] || hl=0
    hmu=$(rd $ht)
    hs=$(rd $((ht + (HI - 1) * T_homePitch - hl)))
    gx=$T_homeBarX
    gy=$T_homeRingHitBottom
    qox=$(rd $((T_homeBarX + 6000)))
    qoy=$(rd $((T_qpPeekY + T_canvasH * T_qpPeekScale / 1000 + 19000)))
    mx=$((T_motion_quickplayMenuX + T_canvasW * T_motion_quickplayScale / 1000))
    my=$((T_motion_quickplayMenuY + T_canvasH * T_motion_quickplayScale / 1000))
    qcx=$(rd $((mx - 51000)))
    qcy=$(rd $((my - 43000)))
    pkx=$(rd $((mx - 43000)))
    pky=$(rd $((my - 45000)))
    qtx=$(rd $((T_qpEdge + T_qpTile + T_qpGutter / 2)))
    qty=$(rd $((T_qpBaseline + T_qpPlayTop + T_qpTile + T_qpGutter / 2)))
    hr2=$(rd $((T_page_contentTop + 2 * T_rowHeight + 2000)))
    hr3=$(rd $((T_page_contentTop + 3 * T_rowHeight + 15000)))
    t0x=$(rd $((T_gridX + 32000)))
    t1x=$(rd $((T_gridX + T_gridTile + T_gridGap + 32000)))
    tty=$(rd $((T_page_contentTop + T_gridTile / 2)))
    jpx=$(rd $((T_jumpLeft + 2 * T_jumpPitch + (T_jumpPitch - T_jumpGap) / 2)))
    jpy=$(rd $((T_jumpTop + (T_jumpPitch - T_jumpGap) / 2)))
    jex=$(rd "$T_jumpExitCx")
    jey=$(rd $((T_jumpExitTop + 4000)))
    nbx=$(rd $((T_npBackRingX + T_npBackRing / 2 - 4000)))
    nby=$(rd $((T_npBackRingY + T_npBackRing / 2 + 4000)))
    nrx=$(rd "$T_npRingCx1")
    nry=$(rd $((T_npRingY - 6000)))
    nn=$((T_npNextCount / 1000))
    [ $nn -ge 1 ] || nn=1
    nqy=$(rd $(((T_npTitleY - T_capHeight * T_type_npViewTitle_size / 1000 + T_npTitleY + T_npNextDrop + (nn - 1) * T_npNextLinePitch) / 2)))
    nqx=$(rd $((T_npTextX + 46000)))
    nqw=$(rd $((T_npTextX + 106000)))
    nax=$(rd $((T_npArtX + T_npArt / 2)))
    nay=$(rd $((T_npArtTop + T_npArt / 2)))
    bx=$(rd $((T_npSeekBandX0 - 1000)))
    pdy=$(rd $((T_statusTop - 7000)))
    vx=$(rd $((T_canvasW / 2 - 80000)))
    vy=$(rd $((T_vol_ringY - T_vol_hit / 2 - 11000)))
}

raw() {
    px=$(($1 * PU / 100))
    py=$(($2 * PU / 100))
    [ $px -ge 0 ] || px=0
    [ $px -lt "$CW" ] || px=$((CW - 1))
    [ $py -ge 0 ] || py=0
    [ $py -lt "$CH" ] || py=$((CH - 1))
    RX=$((XM + (px + OX) * XW / OW))
    RY=$((YM + py * YW / OH))
}

jr() { journalctl -q --no-pager -o cat "$@" "_SYSTEMD_USER_UNIT=$UNIT"; }

logmark() { journalctl -q --no-pager -n 1 -o cat --show-cursor 2> /dev/null | sed -n 's/^-- cursor: //p' | tail -n 1; }

since() {
    sc=$1
    shift
    jr --after-cursor="$sc" "$@"
}

cur() { sed -n '1s/^\([^ ]*\).*/\1/p' "$SC" 2> /dev/null; }

front() { [ "$(cur)" = funeos ]; }

hv_read() { uw wpctl get-volume "$1" 2> /dev/null; }

isvol() {
    case $1 in '' | *[!0-9.]* | *.*.* | .*) return 1 ;; esac
    return 0
}

over() { awk -v v="$1" -v m="$VMAX" 'BEGIN { exit !(v + 0 > m + 0) }'; }

vol_save() {
    hid=$(uw wpctl inspect @DEFAULT_AUDIO_SINK@ 2> /dev/null | sed -n '1s/^id \([0-9][0-9]*\),.*/\1/p')
    isnum "$hid" || return 1
    set -- $(hv_read "$hid")
    [ "$1" = Volume: ] && isvol "$2" || return 1
    hm=0
    [ "$3" = "[MUTED]" ] && hm=1
    echo "$hid $2 $hm" > "$S/hostvol"
}

vol_now() {
    set -- $(hv_read "$1")
    [ "$1" = Volume: ] && echo "$2"
}

vol_ok() {
    [ -e "$S/hostvol" ] || return 0
    set -- $(cat "$S/hostvol")
    hv=$(vol_now "$1")
    isvol "$hv" && ! over "$hv"
}

vol_cap() {
    set -- $(cat "$S/hostvol")
    if over "$2"; then
        uw wpctl set-volume "$1" "$VMAX" || return 1
        say "WALK_HOSTVOL sink $1 from $2 to $VMAX for the walk"
    else
        say "WALK_HOSTVOL sink $1 at $2, at or under $VMAX"
    fi
    vol_ok
}

vol_back() {
    [ -e "$S/hostvol" ] || return 0
    set -- $(cat "$S/hostvol")
    if uw wpctl set-volume "$1" "$2" && uw wpctl set-mute "$1" "$3"; then
        say "WALK_HOSTVOL sink $1 back to $2 mute $3: [$(hv_read "$1")]"
        return 0
    fi
    say "WALK_STOP the host volume of sink $1 did not go back to $2 mute $3: [$(hv_read "$1")]"
    return 1
}

queues() {
    qn=0
    for q in "$LD"/cards/*/queue.bin; do
        [ -e "$q" ] || continue
        qn=$((qn + 1))
        say "WALK_QUEUE ${q#"$LD"/} $(wc -c < "$q") bytes"
    done
    [ $qn -gt 0 ] || say "WALK_QUEUE none: no current track, so Home never returns to Now Playing"
}

files() {
    for f in settings.ini state.json playlog.bin cardlog.bin playlog.bin.svc cardlog.bin.svc playlog.bin.phone \
        phonetracks.bin; do
        echo "$f"
    done
    for cd in "$D"/cards/*/; do
        [ -d "$cd" ] || continue
        c=${cd#"$D"/cards/}
        c=${c%/}
        for f in queue.bin history.bin spot.json pins.bin; do
            echo "cards/$c/$f"
        done
    done
}

snapshot() {
    [ -e "$S/done" ] && [ ! -e "$S/trip.done" ] || return 0
    rm -rf "${S:?}/trip"
    mkdir -p "$S/trip"
    : > "$S/trip.absent"
    files | while read -r f; do
        if [ -e "$D/$f" ]; then
            case $f in */*) mkdir -p "$S/trip/${f%/*}" ;; esac
            cp -p "$D/$f" "$S/trip/$f"
        else
            echo "$f" >> "$S/trip.absent"
        fi
    done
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
    : > "$S/pl.odd"
    while IFS= read -r f; do
        if ! grep -Fqx -e "$f" "$S/pl.names"; then
            pn="$pn $f"
        elif ! same "$PLD/$f" "$S/pl/$f"; then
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
    mkdir -p "${pkd%/pl}" && mv "$S/pl" "$pkd" && echo "$pkd" > "$S/pl.done" || return 1
    say "WALK_PLAYLISTS CHANGED edited [${pe# }] new [${pn# }] removed [${pr# }], the set from before the walk in $pkd"
    while IFS= read -r f; do
        case $f in *.m3u8) ;; *) say "WALK_NOTE $f not taken by rb playlists" ;; esac
    done < "$S/pl.odd"
    return 0
}

sl_sum() {
    if [ -e "$SL" ]; then
        echo "size $(($(wc -c < "$SL"))) md5 $(md5sum "$SL" | cut -d' ' -f1)"
    else
        echo absent
    fi
}

save() {
    [ -e "$S/done" ] && { keep=1; say "WALK_STOP a save from an earlier walk is in $S, run: sh $0 restore"; return 1; }
    rm -rf "${S:?}"
    mkdir -p "$S/f"
    : > "$S/absent"
    for f in settings.ini state.json playlog.bin cardlog.bin playlog.bin.svc cardlog.bin.svc playlog.bin.phone \
        phonetracks.bin; do
        if [ -e "$D/$f" ]; then
            cp -p "$D/$f" "$S/f/$f" || return 1
        else
            echo "$f" >> "$S/absent"
        fi
    done
    for cd in "$D"/cards/*/; do
        [ -d "$cd" ] || continue
        c=${cd#"$D"/cards/}
        c=${c%/}
        mkdir -p "$S/f/cards/$c"
        for f in queue.bin history.bin spot.json pins.bin; do
            if [ -e "$cd$f" ]; then
                cp -p "$cd$f" "$S/f/cards/$c/$f" || return 1
            else
                echo "cards/$c/$f" >> "$S/absent"
            fi
        done
    done
    : > "$S/dev"
    for x in $FL; do
        [ -e "$D/dev/$x" ] && echo "$x" >> "$S/dev"
    done
    [ -d "$D/dev" ] || : > "$S/nodev"
    pl_save || return 1
    sl_sum > "$S/scrobble"
    vol_save || { say "WALK_STOP the host volume does not read: [$(uw wpctl get-volume @DEFAULT_AUDIO_SINK@ 2>&1)]"; return 1; }
    echo "$s0" > "$S/s0"
    echo "$p0" > "$S/p0"
    : > "$S/cardmark"
    echo ok > "$S/done"
}

stop_player() {
    stop_at=$(up_s)
    blockie-session request emulation app > /dev/null 2>&1
    uw systemctl --user stop "$UNIT" > /dev/null 2>&1
    i=0
    while pidof funeos > /dev/null && [ $i -lt 20 ]; do
        sleep 1
        i=$((i + 1))
    done
    ! pidof funeos > /dev/null
}

start_player() {
    blockie-session request funeos requested > /dev/null 2>&1
    i=0
    while ! front && [ $i -lt 20 ]; do
        sleep 1
        i=$((i + 1))
    done
    say "WALK_STOPSTART $(($(up_s) - ${stop_at:-$(up_s)})) s from stop to start, $SC reads [$(head -n 1 "$SC" 2> /dev/null)]"
    front || return 1
    i=0
    while ! pidof funeos > /dev/null && [ $i -lt 10 ]; do
        sleep 1
        i=$((i + 1))
    done
    sleep 5
    pidof funeos > /dev/null
}

front_check() {
    s0=$(cur)
    say "WALK_FRONT $SC reads [$(head -n 1 "$SC" 2> /dev/null)]; the last switches:"
    journalctl -q --no-pager -n 2000 -t blockie-session 2> /dev/null | grep switched | tail -n 3 | sed 's/^/  /'
    case $s0 in funeos | emulation | '') return 0 ;; esac
    say "WALK_NOTE [$s0] is in front: the walk brings it back at the end"
}

refront() {
    s0=$(cat "$S/s0" 2> /dev/null)
    case $s0 in
    '') return 0 ;;
    funeos)
        pidof funeos > /dev/null || return 1
        front && return 0
        blockie-session request funeos requested > /dev/null 2>&1
        ;;
    *)
        [ "$(cur)" = "$s0" ] && return 0
        blockie-session request "$s0" app > /dev/null 2>&1
        ;;
    esac
    i=0
    while [ "$(cur)" != "$s0" ] && [ $i -lt 20 ]; do
        sleep 1
        i=$((i + 1))
    done
    if [ "$(cur)" = "$s0" ]; then
        say "WALK_FRONT $s0 is in front again"
        return 0
    fi
    say "WALK_STOP $s0 is not in front again, $SC reads [$(head -n 1 "$SC" 2> /dev/null)]"
    return 1
}

found() {
    if [ "$(cat "$S/s0" 2> /dev/null)" = funeos ] || [ "$(cat "$S/p0" 2> /dev/null)" = 1 ]; then
        start_player || return 1
    fi
    refront
}

bye() {
    echo WALKDONE
    echo "__rc=$1"
    exit "$1"
}

state_default() {
    printf '{"index":0,"position":0,"shuffle":false,"repeat":"off","status":"paused","queueRev":0,"volume":0}\n' > "$LD/state.json"
}

volume0() {
    if [ ! -e "$LD/state.json" ] || grep -q '^[[:space:]]*{[[:space:]]*}[[:space:]]*$' "$LD/state.json"; then
        state_default
    elif grep -q '"volume":' "$LD/state.json"; then
        sed -i 's/"volume":[[:space:]]*[0-9]*/"volume":0/' "$LD/state.json"
    else
        sed -i '1s/^[[:space:]]*{/{"volume":0,/' "$LD/state.json"
    fi
    owned "$LD/state.json" 644
    grep -q '"volume":0[,}]' "$LD/state.json"
}

setkey() {
    sed -i "/^${1%%=*}=/d" "$LD/settings.ini" 2> /dev/null
    echo "$1" >> "$LD/settings.ini"
}

walk_settings() {
    wk="saverMode=off screenOffSeconds=0 scrobble=off gestures=on"
    [ "$RT" = motion ] && wk="$wk saverLyricsScene=off saverBlur=off"
    for kv in $wk; do
        setkey "$kv"
    done
    owned "$LD/settings.ini" 644
}

changed() {
    f=$1
    if [ -e "$D/$f" ]; then
        [ -e "$S/trip/$f" ] || return 0
        same "$D/$f" "$S/trip/$f" && return 1
        return 0
    fi
    grep -Fqx -e "$f" "$S/trip.absent" && return 1
    return 0
}

person() {
    case $1 in settings.ini | */pins.bin | */history.bin | */queue.bin) return 0 ;; esac
    return 1
}

stash() {
    mkdir -p "${2%/*}" || return 1
    if [ "$3" = mv ]; then
        mv "$1" "$2" || return 1
    else
        cp -p "$1" "$2" || return 1
    fi
    case $2 in */state.json) sed -i 's/"volume":[[:space:]]*[0-9]*/"volume":0/' "$2" ;; esac
    return 0
}

keeplog() {
    [ -n "$gl0" ] && [ -d "$R" ] || return 0
    ns=$((ns + 1))
    since "$gl0" > "$R/start-$ns.log" 2> /dev/null
    say "WALK_LOG player start $ns: $(($(wc -l < "$R/start-$ns.log"))) lines in $R/start-$ns.log"
    gl0=""
}

set_ok() {
    if [ ! -d "$1" ] || [ ! -s "$2" ]; then
        say "WALK_STOP no walk library set: want $1 and $2 from pb-walklib.sh (WALK_SET is the push dir, WALK_ROUTE=empty runs without one)"
        return 1
    fi
    if ! (cd "$1" && md5sum -c "$2") > "$W/set.check" 2>&1; then
        say "WALK_STOP $1 does not match $2: $(grep -v ': OK$' "$W/set.check" | head -n 3 | tr '\n' ' ')"
        return 1
    fi
    (cd "$1" && find . -type f) | LC_ALL=C sort > "$W/set.have"
    sed 's/^[0-9a-f]*  //' "$2" | LC_ALL=C sort > "$W/set.want"
    if ! same "$W/set.have" "$W/set.want"; then
        say "WALK_STOP $1 holds $(($(wc -l < "$W/set.have"))) files, $2 lists $(($(wc -l < "$W/set.want")))"
        return 1
    fi
    return 0
}

unit_show() { uw systemctl --user show -p DropInPaths -p Environment "$UNIT" 2> /dev/null; }

lib_up() {
    mountpoint -q "$MR" || { say "WALK_STOP $MR is not a mount point"; return 1; }
    rm -rf "${LW:?}"
    mkdir -p "$LL" "$V" || return 1
    if [ "$RT" = empty ]; then
        say "WALK_LIB route empty: $LL stays empty"
    else
        cp -R "$WS/lib/." "$LL/" || return 1
        set_ok "$LL" "$WS/manifest.md5" || return 1
        say "WALK_LIB $(($(wc -l < "$WS/manifest.md5"))) files from $WS in $LL, manifest md5 $(md5sum < "$WS/manifest.md5" | cut -d' ' -f1)"
    fi
    chown -R "$UG" "$LW" || return 1
    mkdir -p "$DI" && chown "$UG" "$XR/systemd" "$XR/systemd/user" "$DI" || return 1
    printf '[Service]\nEnvironment=FUNEOS_LIBRARY_ROOT=%s\nEnvironment=FUNEOS_DATA_DIR=%s\n' "$LL" "$LD" > "$DF" || return 1
    owned "$DF" 644 || return 1
    uw systemctl --user daemon-reload || { say "WALK_STOP the user manager reload after writing $DF failed"; return 1; }
    us=$(unit_show)
    case $us in
    *"$DF"*"FUNEOS_LIBRARY_ROOT=$LL"*"FUNEOS_DATA_DIR=$LD"* | *"$DF"*"FUNEOS_DATA_DIR=$LD"*"FUNEOS_LIBRARY_ROOT=$LL"*) ;;
    *) say "WALK_STOP $UNIT does not take $DF after the reload: [$us]"; return 1 ;;
    esac
    say "WALK_LIB $DF points $UNIT at library $LL and data $LD"
}

unlib() {
    ul=0
    if [ -e "$DF" ]; then
        rm -f "${DF:?}"
        rmdir "$DI" 2> /dev/null
        if ! uw systemctl --user daemon-reload; then
            say "WALK_STOP $DF is removed, the user manager reload failed"
            ul=1
        else
            case $(unit_show) in
            *"$DF"*) say "WALK_STOP $UNIT still lists $DF after the reload"; ul=1 ;;
            *) say "WALK_LIB $DF removed, the user manager reloaded" ;;
            esac
        fi
    fi
    [ "${1:-}" = keep ] && return $ul
    if [ -e "$LW" ]; then
        rm -rf "${LW:?}"
        if [ -e "$LW" ]; then
            say "WALK_STOP $LW is not removed"
            ul=1
        else
            say "WALK_LIB $LW removed"
        fi
    fi
    return $ul
}

real_ok() {
    rb=""
    { files; (cd "$S/f" 2> /dev/null && find . -type f | sed 's|^\./||'); cat "$S/absent"; } | LC_ALL=C sort -u > "$S/real"
    while read -r f; do
        if [ -e "$S/f/$f" ]; then
            if [ ! -e "$D/$f" ] || ! same "$D/$f" "$S/f/$f"; then
                rb="$rb $f"
            fi
        elif [ -e "$D/$f" ]; then
            rb="$rb $f"
        fi
    done < "$S/real"
    for x in $FL; do
        if [ -e "$D/dev/$x" ]; then
            grep -Fqx -e "$x" "$S/dev" || rb="$rb dev/$x"
        else
            grep -Fqx -e "$x" "$S/dev" && rb="$rb dev/$x"
        fi
    done
    if [ -e "$S/nodev" ]; then
        [ -d "$D/dev" ] && rb="$rb dev"
    else
        [ -d "$D/dev" ] || rb="$rb dev"
    fi
    [ -e "$S/pl.done" ] && rb="$rb $PLD"
    [ -e "$S/scrobble" ] && [ "$(sl_sum)" != "$(cat "$S/scrobble")" ] && rb="$rb $SL"
    if [ -n "$rb" ]; then
        realbad=1
        say "WALK_REAL CHANGED [${rb# }]: the real data differs from before the walk"
        return 1
    fi
    say "WALK_REAL $D unchanged: settings, state, logs, cards, spot, dev flags, playlists and the scrobbler log as before the walk"
    return 0
}

restore() {
    [ -e "$S/done" ] || { say "WALK_RESTORE nothing saved in $S"; return 0; }
    if [ $stopfail = 1 ]; then
        vol_back
        refront
        say "WALK_STOP the walk stopped before any change to funeOS, no second stop; the fresh save is dropped"
        rm -rf "${S:?}"
        return 0
    fi
    keeplog
    if ! stop_player; then
        snapshot
        unlib keep
        vol_back
        refront
        say "WALK_STOP restore stop failed: the drop-in is removed, the host volume back, nothing copied; the save, $LW and the lock stay; run: sh $0 restore"
        return 2
    fi
    ok=1
    lf=0
    unlib || { ok=0; lf=1; }
    KP=$W/kept/$(date +%Y%m%d-%H%M%S)
    if [ -e "$S/applied" ]; then
        say "WALK_RESTORE an earlier incomplete restore applied this save: no copies, only the walk library, the start and the volume"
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
                    say "WALK_KEPT $f kept as it is beside a kept queue"
                    continue
                fi
                ;;
            esac
            if [ -e "$S/trip.done" ] && changed "$f"; then
                if person "$f"; then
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
            elif grep -Fqx -e "$f" "$S/absent"; then
                rm -f "${D:?}/$f"
            fi
        done < "$S/set"
    fi
    real_ok
    if [ $lf = 0 ]; then
        found || ok=0
    fi
    vol_back || ok=0
    if [ $ok = 1 ] && [ -e "$S/applied" ]; then
        if stash "$S/f" "$KP/save" mv; then
            say "WALK_KEPT the save the incomplete restore applied is in $KP/save"
        else
            ok=0
        fi
    fi
    if [ $ok = 1 ] && [ $realbad = 1 ] && [ -d "$S/f" ]; then
        if stash "$S/f" "$KP/before" mv; then
            say "WALK_KEPT the save from before the walk is in $KP/before"
        else
            ok=0
        fi
    fi
    if [ $ok = 1 ]; then
        rm -rf "${S:?}"
        say "WALK_RESTORED player [$(pidof funeos)] session [$(head -n 1 "$SC" 2> /dev/null)] $(grep -oE '"(status|position|volume)":("[a-z]*"|[0-9]*)' "$D/state.json" 2> /dev/null | tr '\n' ' ')dev [$(ls "$D/dev" 2>&1)]"
        return 0
    fi
    snapshot
    echo ok > "$S/applied"
    say "WALK_STOP restore incomplete (a copy, the walk library removal, the start or the host volume failed): the save is marked applied, so a later restore copies nothing and only removes the walk library, starts the player and puts back the volume; the save and the lock stay in $S"
    return 1
}

changes() {
    [ -e "$S/done" ] || return 0
    for f in playlog.bin cardlog.bin playlog.bin.svc cardlog.bin.svc playlog.bin.phone phonetracks.bin; do
        if [ -e "$S/f/$f" ] && [ -e "$D/$f" ] && same "$D/$f" "$S/f/$f"; then
            say "WALK_LOG $f unchanged"
        elif [ ! -e "$S/f/$f" ] && [ ! -e "$D/$f" ]; then
            say "WALK_LOG $f absent"
        else
            say "WALK_LOG $f CHANGED, the restore puts back the copy from before the walk"
        fi
    done
    if [ -d "$C" ]; then
        find "$C" -type f -newer "$S/cardmark" > "$S/card.changed" 2> /dev/null
        if [ -s "$S/card.changed" ]; then
            say "WALK_CARD CHANGED: $(wc -l < "$S/card.changed") files under $C newer than the save: $(head -n 5 "$S/card.changed" | tr '\n' ' ')"
        else
            say "WALK_CARD unchanged under $C"
        fi
    else
        say "WALK_CARD no $C"
    fi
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
}

wait_quiet() {
    wp=""
    while ! quiet 60; do
        if [ -z "$wp" ] || [ $(($(up_s) - wp)) -ge 60 ]; then
            say "WALK_WAIT the touch IRQ moved in the last 60 s, someone is on the unit; the lock stays, noaudio and nullsink stay on; waiting for 60 quiet seconds"
            wp=$(up_s)
        fi
    done
    say "WALK_QUIET 60 s without a touch"
    return 0
}

walk_alive() {
    [ "$1" != $$ ] && [ -r "/proc/$1/cmdline" ] && tr '\0' ' ' < "/proc/$1/cmdline" | grep -q 'pb-walk\.sh'
}

fin() {
    rc=$?
    trap ':' INT TERM HUP
    release
    exec 3>&-
    fds=0
    hold_lock=0
    if [ $own = 1 ]; then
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
                wait_quiet
            fi
            restore || hold_lock=1
        elif [ $keep = 1 ]; then
            hold_lock=1
        fi
        if [ $hold_lock = 1 ]; then
            say "WALK_LOCKED $LK stays with owner $O while walk state is on the unit"
        elif [ "$(cat "$LK/owner" 2> /dev/null)" = "$O" ] && [ "$(cat "$LK/pid" 2> /dev/null)" = $$ ]; then
            rm -rf "${LK:?}"
        fi
    fi
    [ $rc = 0 ] && [ $hold_lock = 1 ] && rc=6
    [ $realbad = 1 ] && rc=7
    echo WALKDONE
    echo "__rc=$rc"
    exit $rc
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

SA='
function add(v, i) {
    for (i = 1; i <= ns; i++)
        if (ts[i] == v)
            return
    ts[++ns] = v
}
function turn(a, b, c) { return a != "-" && b != "-" && c != "-" && (b - a) * (c - b) < 0 }
function rnd(v) { return sprintf("%.0f", v) + 0 }
function out(t, a, b, c) { printf "%.3f %d %d %d\n", t, a, b, c }
{
    m = mp / 1000
    n = 0
    for (i = 4; i <= NF; i++) {
        split($i, q, ",")
        n++
        wx[n] = q[1]
        wy[n] = q[2]
    }
    out(0, 3, 47, 0)
    out(0, 3, 57, $1)
    out(0, 3, 53, $2)
    out(0, 3, 54, $3)
    out(0, 1, 330, 1)
    out(0, 0, 0, 0)
    tu = g1
    if (n) {
        for (i = 1; i <= n; i++)
            tw[i] = g1 + (i - 1) * g2
        ns = 0
        if (g2 >= m) {
            add(tw[1])
            add(tw[n])
            t = tw[1] + m
            while (t < tw[n] - 1e-6) {
                add(sprintf("%.3f", t) + 0)
                t += m
            }
            for (i = 2; i < n; i++) {
                if (turn(wx[i - 1], wx[i], wx[i + 1]))
                    add(tw[i])
                if (turn(wy[i - 1], wy[i], wy[i + 1]))
                    add(tw[i])
            }
        } else {
            for (i = 1; i <= n; i++)
                add(tw[i])
        }
        for (i = 2; i <= ns; i++) {
            v = ts[i]
            for (k = i - 1; k >= 1 && ts[k] > v; k--)
                ts[k + 1] = ts[k]
            ts[k + 1] = v
        }
        j = 1
        for (k = 1; k <= ns; k++) {
            t = ts[k]
            while (j + 1 <= n && tw[j + 1] <= t + 1e-6)
                j++
            bj = j + 1 <= n ? j + 1 : j
            f = bj != j && tw[bj] > tw[j] ? (t - tw[j]) / (tw[bj] - tw[j]) : 0
            out(t, 3, 53, rnd(wx[j] + (wx[bj] - wx[j]) * f))
            if (wy[j] != "-") {
                by = wy[bj] != "-" ? wy[bj] : wy[j]
                out(t, 3, 54, rnd(wy[j] + (by - wy[j]) * f))
            }
            out(t, 0, 0, 0)
        }
        tu = tw[n] + g2
    }
    if (up == "u")
        out(tu, 3, 47, 0)
    out(tu, 3, 57, -1)
    out(tu, 1, 330, 0)
    out(tu, 0, 0, 0)
}'

WA='
function tk(s,   i, n, a) {
    i = index(s, ")")
    while (index(substr(s, i + 1), ")"))
        i = i + index(substr(s, i + 1), ")")
    n = split(substr(s, i + 2), a, " ")
    return n >= 13 ? a[12] + a[13] : 0
}
function cm(s,   i, j) {
    i = index(s, "(")
    j = i
    while (index(substr(s, j + 1), ")"))
        j = j + index(substr(s, j + 1), ")")
    return substr(s, i + 1, j - i - 1)
}
function sh(x, c) { return c > 0 ? sprintf("%.1f%%", x * 100 / c) : "-" }
function add(l, x) { return l == "" ? x : l " " x }
FILENAME == ff && index($0, "funeos: frames ") {
    r = substr($0, index($0, "funeos: frames ") + 15)
    c = index(r, ": ")
    if (!c)
        next
    lb = substr(r, 1, c - 1)
    if (lb ~ / /)
        next
    n = split(substr(r, c + 2), a, " ")
    if (a[2] != "frames,")
        next
    nl++
    lab[nl] = lb
    fr[nl] = a[1]
    for (i = 3; i < n; i++) {
        if (a[i] == "fps,")
            fps[nl] = a[i - 1]
        if (a[i] == "late,")
            lt[nl] = a[i - 1]
        if (a[i] == "avg" && a[i - 1] == "work")
            wa[nl] = a[i + 1]
        if (a[i] == "p50" && !(nl in p5))
            p5[nl] = a[i + 1]
        if (a[i] == "p95" && !(nl in p9))
            p9[nl] = a[i + 1]
    }
    next
}
FILENAME == ff && index($0, "funeos: prof-frame ") {
    r = substr($0, index($0, "funeos: prof-frame ") + 19)
    c = index(r, ": ")
    if (!c)
        next
    split(substr(r, 1, c - 1), h, " ")
    np++
    pl[np] = h[1]
    pq[np] = h[2]
    pd[np] = substr(r, c + 2)
    n = split(pd[np], a, " ")
    pw[np] = 0
    pu[np] = -1
    for (i = 1; i < n; i++) {
        if (a[i] == "work")
            pw[np] = a[i + 1] + 0
        if (a[i] == "cpu")
            pu[np] = a[i + 1] + 0
    }
    next
}
FILENAME == ff { next }
{
    s = FILENAME == pf ? "a" : "b"
    if (s == "a")
        ha = 1
    f = $1
    v = substr($0, length(f) + 2)
    if (index(f, sy "/devices/system/cpu/cpufreq/policy") == 1) {
        q = substr(f, length(sy "/devices/system/cpu/cpufreq/policy") + 1)
        q = substr(q, 1, index(q, "/") - 1)
        if (s == "b" && !(q in qs)) {
            qs[q] = 1
            ql[++nq] = q
        }
        if (f ~ /\/scaling_governor$/)
            gv[s, q] = v
        else if (f ~ /\/scaling_cur_freq$/)
            cu[s, q] = v
        else if (f ~ /\/stats\/total_trans$/)
            tt[s, q] = v
        else if (f ~ /\/stats\/time_in_state$/) {
            split(v, a, " ")
            ti[s, q, a[1]] = a[2]
            if (s == "b" && !((q, a[1]) in fs)) {
                fs[q, a[1]] = 1
                fq[q] = add(fq[q], a[1])
            }
        }
        next
    }
    if (index(f, sy "/class/thermal/thermal_zone") == 1) {
        z = substr(f, length(sy "/class/thermal/thermal_zone") + 1)
        z = substr(z, 1, index(z, "/") - 1)
        if (s == "b" && !(z in zs)) {
            zs[z] = 1
            zl[++nz] = z
        }
        if (f ~ /\/type$/)
            zt[s, z] = v
        else
            zv[s, z] = v
        next
    }
    if (index(f, sy "/class/devfreq/") == 1) {
        g = substr(f, length(sy "/class/devfreq/") + 1)
        g = substr(g, 1, index(g, "/") - 1)
        if (s == "b" && !(g in gs)) {
            gs[g] = 1
            gl[++ng] = g
        }
        gf[s, g] = v
        next
    }
    if (f == pc "/stat") {
        n = split(v, a, " ")
        if (a[1] == "cpu") {
            for (i = 2; i <= n; i++)
                to[s] += a[i]
            id[s] = a[5] + a[6]
        } else if (a[1] ~ /^cpu[0-9]/)
            nc[s]++
        next
    }
    if (f == pc "/loadavg") {
        split(v, a, " ")
        la[s] = a[1] " " a[2] " " a[3]
        next
    }
    if (fp != "" && f == pc "/" fp "/status") {
        split(v, a, " ")
        if (a[1] == "VmRSS:")
            rs[s] = a[2]
        if (a[1] == "VmHWM:")
            hw[s] = a[2]
        next
    }
    if (fp != "" && index(f, pc "/" fp "/task/") == 1 && f ~ /\/stat$/) {
        t = substr(f, length(pc "/" fp "/task/") + 1)
        t = substr(t, 1, index(t, "/") - 1)
        w = t == fp ? "ui" : cm(v)
        th[s, w] += tk(v)
        if (s == "b" && !(w in ws)) {
            ws[w] = 1
            wl[++nw] = w
        }
        next
    }
    if (lp != "" && f == pc "/" lp "/stat")
        co[s] = tk(v)
}
END {
    dt = to["b"] - to["a"]
    core = ha && dt > 0 ? dt / (nc["b"] ? nc["b"] : 1) : 0
    ui = th["b", "ui"] - th["a", "ui"]
    tn = "-"
    tv = -1
    for (i = 1; i <= nw; i++) {
        w = wl[i]
        if (w == "ui")
            continue
        x = th["b", w] - th["a", w]
        if (x > tv) {
            tv = x
            tn = w
        }
    }
    top = tn " " (tv >= 0 ? sh(tv, core) : "-")
    cpu = "ui " sh(ui, core) " top " top " comp " (lp != "" ? sh(co["b"] - co["a"], core) : "-") " idle " (core > 0 ? sprintf("%.1f%%", (id["b"] - id["a"]) * 100 / dt) : "-")
    if (mode == "idle") {
        print up " WALK_IDLE " k " " nm " " ms " ms " cpu
        exit
    }
    cl = ""
    re = ""
    tr = ""
    cb = ""
    for (i = 1; i <= nq; i++) {
        q = ql[i]
        cl = cl " p" q " " gv["b", q] " " int(cu["b", q] / 1000)
        cb = cb " p" q " " ((("a", q) in cu) ? int(cu["a", q] / 1000) : "-")
        tr = tr " p" q " " (ha ? tt["b", q] - tt["a", q] : "-")
        m = split(fq[q], a, " ")
        x = ""
        for (j = 1; j <= m; j++) {
            y = (ti["b", q, a[j]] - ti["a", q, a[j]]) * 10
            if (ha && y > 0)
                x = (x == "" ? "" : x ",") int(a[j] / 1000) ":" y
        }
        re = re " p" q " [" (x == "" ? "-" : x) "]"
    }
    gp = ""
    for (i = 1; i <= ng; i++)
        gp = gp " " gl[i] " " int(gf["b", gl[i]] / 1000000)
    tz = ""
    for (i = 1; i <= nz; i++) {
        z = zl[i]
        v = zv["b", z]
        if (v == "" || v + 0 <= -100000)
            continue
        tz = tz " " zt["b", z] " " sprintf("%.1f", v / 1000)
    }
    print up " WALK_CLK " k " " nm cl " gpu" (gp == "" ? " -" : gp) " temp" (tz == "" ? " -" : tz) " load " (la["b"] == "" ? "-" : la["b"]) " rss " (rs["b"] == "" ? "-" : rs["b"]) " hwm " (hw["b"] == "" ? "-" : hw["b"])
    if (nl == 0) {
        nl = 1
        lab[1] = "-"
    }
    for (i = 1; i <= nl; i++) {
        sp = 0
        m2 = p5[i] + 0
        for (j = 1; j <= np; j++)
            if (pl[j] == lab[i] && (pw[j] > 2 * m2 && m2 > 0 || pw[j] > 16 || pu[j] > 16)) {
                sp++
                sl[++ns] = up " WALK_SPIKE " k " " nm " " lab[i] " " pq[j] " " pd[j] " | res" re " top " top
            }
        l = up " WALK_WIN " k " " nm " " lab[i] " fps " (i in fps ? fps[i] : "-") " late " (fr[i] > 0 ? sprintf("%.1f%%", lt[i] * 100 / fr[i]) : "-") " work avg " (i in wa ? wa[i] : "-") " p95 " (i in p9 ? p9[i] : "-") " spikes " sp " res" re " trans" tr " clock" cb " " cpu
        print l
        if (wf != "")
            print l >> wf
    }
    for (i = 1; i <= ns; i++)
        print sl[i]
}'

PW='import os, struct, sys, time
mp = int(sys.argv[1]) / 1000.0
ev = []
for l in sys.stdin:
    f = l.split()
    t, e = float(f[0]), (int(f[1]), int(f[2]), int(f[3]))
    if ev and ev[-1][0] == t:
        ev[-1][1].append(e)
    else:
        ev.append((t, [e]))
at = []
t0 = time.monotonic()
for t, r in ev:
    d = t0 + t / 1000.0 - time.monotonic()
    if d > 0:
        time.sleep(d)
    os.write(3, b"".join(struct.pack("<qqHHi", 0, 0, *e) for e in r))
    at.append((time.monotonic() - t0) * 1000.0)
mv = at[1:-1]
p = (mv[-1] - mv[0]) / (len(mv) - 1) if len(mv) > 1 else 0.0
print("%.1f %.1f %d %.2f %.2f" % (mv[0] if mv else at[-1], at[-1], len(mv), p, mp))'

guard() {
    if [ "$(irq)" != "$I0" ]; then
        say "WALK_STOP human touch, irq $I0 to $(irq), injection stopped"
        tripped=1
        snapshot
        exit 3
    fi
    lit && return 0
    say "WALK_STOP $(dark)"
    tripped=1
    snapshot
    exit 5
}

start_at() {
    tid=$((tid + 1))
    [ -n "$3" ] && tid=$3
    raw "$1" "$2"
    GS="$tid $RX $RY"
    GM=""
}

move_to() {
    raw "$1" "${2:-0}"
    if [ -n "$2" ]; then
        GM="$GM $RX,$RY"
    else
        GM="$GM $RX,-"
    fi
}

sched() { echo $GS $GM | awk -v mp="$MP" -v g1="$1" -v g2="$2" -v up="$3" "$SA"; }

inject() { python3 -c "$PW" "$MP"; }

gest() {
    m=$1
    shift
    if [ "$m" = plan ]; then
        sched "$@"
    else
        sched "$@" | inject
    fi
}

send() {
    guard
    np=$(echo $GM | wc -w)
    tdown=1
    o=$(gest write "$1" "$2" "${4:-u}") || { say "WALK_STOP the gesture writer failed on $3"; exit 5; }
    tdown=0
    set -- "$1" "$2" "$3" $o
    if [ $np = 0 ]; then
        say "WALK_TIME $3: down to up $5 ms, want $1"
    else
        say "WALK_TIME $3: down to first move $4 ms, want $1; down to up $5 ms, want $(($1 + np * $2)); $np points, $6 moves every $7 ms, want $8"
    fi
}

tap() {
    start_at "$1" "$2"
    move_to $(($1 + 1)) "$2"
    move_to "$1" "$2"
    send 14 14 "tap $1 $2"
}

cancel() {
    start_at "$1" "$2"
    move_to $(($1 + 30)) "$2"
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

back() { swipe "$bx" "$sy" $((bx + 140)) "$sy" 12 35; }

frames() {
    since "$L" --show-cursor > "$R/jr.tmp" 2> /dev/null
    c=$(sed -n 's/^-- cursor: //p' "$R/jr.tmp" | tail -n 1)
    [ -n "$c" ] && L=$c
    grep -a -e "funeos: frames " -e "funeos: prof-frame " "$R/jr.tmp"
}

stnow() {
    rm -f "${T:?}/funeos.state"
    kill -USR1 "$P"
    i=0
    while [ ! -s "$T/funeos.state" ] && [ $i -lt 30 ]; do
        msl 100
        i=$((i + 1))
    done
    st=$(cat "$T/funeos.state" 2> /dev/null)
}

topleft() { [ "$1" = home ] && [ $(($2 * 1000)) -lt "$gx" ] && [ $(($3 * 1000)) -lt "$gy" ]; }

onpage() {
    stnow
    case " $st " in *" page $1 "*) ;; *) say "WALK_STOP $2: want page $1 before the gesture, have [$st]$(dim)"; exit 4 ;; esac
    topleft "$1" "$3" "$4" || return 0
    say "WALK_STOP $2: $3 $4 is the top left of Home, the play ring there shuffles"
    exit 4
}

ptap() {
    onpage "$1" "tap $2 $3" "$2" "$3"
    tap "$2" "$3"
}

phold() {
    onpage "$1" "hold $2 $3" "$2" "$3"
    hold "$2" "$3" "$4"
}

shot() {
    name=$1 page=$2 over=${3:-none} pivot=${4:--} screen=${5:-on} settle=${6:-${WALK_SETTLE_MS:-2000}} saver=${7:-off}
    n=$((n + 1))
    pad2 $n
    k=$K
    msl "$settle"
    stnow
    [ "$keepfb" = 1 ] && cp "$T/funeos.fb" "$R/$k-$name.fb" 2> /dev/null
    echo "$st" > "$R/$k-$name.state"
    frames > "$R/$k-$name.frames"
    say "STEP $k $name: $st"
    sed 's/^/  /' "$R/$k-$name.frames"
    vol_ok || { say "WALK_STOP $name: the host volume is above $VMAX"; exit 4; }
    for want in "page $page" "overlay $over" "screen $screen" "saver $saver"; do
        case " $st " in *" $want "*) ;; *) say "WALK_STOP $name: want $want$(dim)"; exit 4 ;; esac
    done
    clk_mark "$k" "$name"
    [ "$pivot" = - ] && return 0
    case " $st " in *" pivot $pivot "*) ;; *) say "WALK_STOP $name: want pivot $pivot$(dim)"; exit 4 ;; esac
}

snd_open() {
    for f in "$1"/*; do
        case $(readlink "$f" 2> /dev/null) in /dev/snd/*) return 0 ;; esac
    done
    return 1
}

pcm_closed() {
    pp=$(pidof funeos)
    [ -d "/proc/$pp/fd" ] || { say "WALK_STOP no /proc/$pp/fd to check"; exit 4; }
    snd_open "/proc/$pp/fd" || return 0
    say "WALK_STOP funeOS $pp holds a /dev/snd fd: $(ls -l "/proc/$pp/fd" 2> /dev/null | grep /dev/snd | head -n 3 | tr '\n' ' ')"
    exit 4
}

noplay() {
    since "$lg" | grep -aq "funeos: playing$" || return 0
    say "WALK_STOP $1: a 'funeos: playing' line since the step's mark, playback started"
    exit 4
}

qp_is() {
    case " $(cat "$R/$(printf '%02d' $n)-$1.state" 2> /dev/null) " in
    *" qp $2 "*) ;;
    *) say "WALK_STOP $1: want qp $2"; exit 4 ;;
    esac
}

pivot_now() { sed -n 's/.* pivot \([0-9]*\) .*/\1/p' "$R/$(printf '%02d' $n)-$1.state"; }

wake() {
    stnow
    case " $st " in
    *" screen off "*)
        say "WALK_STOP funeOS reads screen off, $(dark)"
        exit 5
        ;;
    esac
    lit && return 0
    say "WALK_STOP $(dark)"
    exit 5
}

home_from_np() {
    stnow
    for want in "page nowplaying" "overlay none" "screen on" "saver off"; do
        case " $st " in *" $want "*) ;; *) return 0 ;; esac
    done
    say "WALK_NOTE $1: the player opened on Now Playing, back at $nbx $nby"
    tap "$nbx" "$nby"
    nb=0
    while [ $nb -lt 10 ]; do
        msl 1000
        guard
        stnow
        case " $st " in *" page home "*) return 0 ;; esac
        nb=$((nb + 1))
    done
    say "WALK_STOP $1: want page home after the back, have [$st]$(dim)"
    exit 4
}

wait_log() {
    wl=0
    msl "${WALK_SETTLE_MS:-2000}"
    while ! since "$1" | grep -aq "$2" && [ $wl -lt "$3" ]; do
        msl 1000
        guard
        wl=$((wl + 1))
    done
    since "$1" | grep -aq "$2"
}

waitfor() {
    while [ $(($(up_s) - $1)) -lt "$2" ]; do
        sleep 1
        guard
    done
}

walk() {
    wake
    home_from_np start
    shot start home
    swipe "$cx" $((cy + 100)) "$cx" "$cy" 6
    shot home-drag home
    swipe "$cx" $((cy - 60)) "$cx" $((cy + 140)) 10 16
    shot home-top home
    swipe "$qox" "$qoy" $((qox + 150)) "$qoy" 16
    shot t6-open home
    qp_is t6-open front
    swipe "$qcx" "$qcy" $((qcx - 150)) "$qcy" 16
    shot t6-close home
    qp_is t6-close rest
    ptap home "$hx" "$hmu"
    shot t2-hub hub
    p=$(pivot_now t2-hub)
    [ "$p" -lt 5 ] || { say "WALK_STOP hub on pivot $p, the walk wants one to its right"; exit 4; }
    swipe $((cx + 67)) "$sy" $((cx - 67)) "$sy" 12 35
    shot t5-left hub none $((p + 1))
    swipe $((cx - 67)) "$sy" $((cx + 67)) "$sy" 12 35
    shot t5-right hub none "$p"
    while [ "$p" -lt 3 ]; do
        swipe $((cx + 67)) "$sy" $((cx - 67)) "$sy" 12 35
        p=$((p + 1))
        shot "t5-to-$p" hub none "$p"
    done
    while [ "$p" -gt 3 ]; do
        swipe $((cx - 67)) "$sy" $((cx + 67)) "$sy" 12 35
        p=$((p - 1))
        shot "t5-to-$p" hub none "$p"
    done
    ptap hub "$cx" "$hr2"
    shot t7-song nowplaying
    pcm_closed
    swipe $((cx + 70)) $((cy - 10)) $((cx - 50)) $((cy - 10)) 4 16
    shot t9 nowplaying
    ptap nowplaying "$nrx" "$nry"
    shot f4 nowplaying
    sleep 6
    shot f5 nowplaying
    ptap nowplaying "$nqx" "$nqy"
    shot t11 queue
    back
    shot t11-back nowplaying
    swipe "$cx" "$pdy" "$cx" $((pdy + 97)) 4 20
    shot pulldown-open nowplaying pulldown
    swipe "$cx" $((pdy + 97)) "$cx" "$pdy" 4 20
    shot pulldown-close nowplaying
    ptap nowplaying "$nbx" "$nby"
    shot t8 hub
    swipe "$cx" $((cy + 110)) "$cx" $((cy - 57)) 8 10
    shot fling hub none 3
    onpage hub "cancel $((cx - 20)) $hr3" $((cx - 20)) "$hr3"
    cancel $((cx - 20)) "$hr3"
    shot f3-cancel hub none 3
    phold hub "$cx" "$hr3" 900
    shot t12-open hub sheet
    back
    shot t12-close hub none 3
    back
    shot t4-home home
    swipe "$cx" $((cy + 100)) "$cx" $((cy - 120)) 8 10
    shot home-end home
    ptap home "$hx" "$hs"
    shot t3-settings settings
    swipe $((cx + 67)) "$sy" $((cx - 67)) "$sy" 12 35
    shot t5-settings settings
    back
    shot t4-settings home
    swipe "$cx" $((cy - 60)) "$cx" $((cy + 140)) 10 16
    shot home-back home
}

pivot_to() {
    while [ "$p" -lt "$1" ]; do
        swipe $((cx + 67)) "$sy" $((cx - 67)) "$sy" 12 35
        p=$((p + 1))
        shot "$2-to-$p" hub none "$p"
    done
    while [ "$p" -gt "$1" ]; do
        swipe $((cx - 67)) "$sy" $((cx + 67)) "$sy" 12 35
        p=$((p - 1))
        shot "$2-to-$p" hub none "$p"
    done
}

empty_route() {
    wake
    home_from_np start
    shot start home
    swipe "$cx" $((cy + 100)) "$cx" "$cy" 6
    shot home-drag home
    swipe "$cx" $((cy - 60)) "$cx" $((cy + 140)) 10 16
    shot home-top home
    swipe "$qox" "$qoy" $((qox + 150)) "$qoy" 16
    shot t6-open home
    qp_is t6-open front
    swipe "$qcx" "$qcy" $((qcx - 150)) "$qcy" 16
    shot t6-close home
    qp_is t6-close rest
    ptap home "$hx" "$hmu"
    shot t2-hub hub
    p=$(pivot_now t2-hub)
    [ "$p" -lt 5 ] || { say "WALK_STOP hub on pivot $p, the walk wants one to its right"; exit 4; }
    swipe $((cx + 67)) "$sy" $((cx - 67)) "$sy" 12 35
    shot t5-left hub none $((p + 1))
    swipe $((cx - 67)) "$sy" $((cx + 67)) "$sy" 12 35
    shot t5-right hub none "$p"
    pivot_to 5 t5
    pivot_to 0 t5
    back
    shot t4-home home
    swipe "$cx" $((cy + 100)) "$cx" $((cy - 120)) 8 10
    shot home-end home
    ptap home "$hx" "$hs"
    shot t3-settings settings
    swipe $((cx + 67)) "$sy" $((cx - 67)) "$sy" 12 35
    shot t5-settings settings
    back
    shot t4-settings home
    swipe "$cx" $((cy - 60)) "$cx" $((cy + 140)) 10 16
    shot home-back home
}

seed() {
    say "WALK_MOTION seed: a queue from a song on hub pivot 3, paused, then a restart so the route starts on a restored queue"
    ptap home "$hx" "$hmu"
    shot seed-hub hub
    p=$(pivot_now seed-hub)
    pivot_to 3 seed
    lg=$(logmark)
    ptap hub "$cx" "$hr2"
    shot seed-song nowplaying
    pcm_closed
    wait_log "$lg" "funeos: playing$" 10 || { say "WALK_STOP seed: no 'funeos: playing' line after the song tap"; exit 4; }
    lg=$(logmark)
    ptap nowplaying "$nrx" "$nry"
    wait_log "$lg" "funeos: paused$" 10 || { say "WALK_STOP seed: no 'funeos: paused' line after the ring tap"; exit 4; }
    ptap nowplaying "$nbx" "$nby"
    shot seed-back hub none 3
    pivot_to 0 seed
    back
    shot seed-home home
    restart
    wake
    home_from_np seed-start
}

clk_read() {
    co=$1
    cf=$P
    [ -n "$cf" ] && [ -d "$PC/$cf" ] || cf=""
    cl=$LP
    [ -n "$cl" ] && [ -d "$PC/$cl" ] || cl=""
    set --
    for f in "$SY"/devices/system/cpu/cpufreq/policy*/scaling_governor "$SY"/devices/system/cpu/cpufreq/policy*/scaling_cur_freq \
        "$SY"/devices/system/cpu/cpufreq/policy*/stats/time_in_state "$SY"/devices/system/cpu/cpufreq/policy*/stats/total_trans \
        "$SY"/class/thermal/thermal_zone*/type "$SY"/class/thermal/thermal_zone*/temp "$SY"/class/devfreq/*/cur_freq \
        "$PC/stat" "$PC/loadavg"; do
        [ -r "$f" ] && set -- "$@" "$f"
    done
    if [ -n "$cf" ]; then
        for f in "$PC/$cf/status" "$PC/$cf"/task/*/stat; do
            [ -r "$f" ] && set -- "$@" "$f"
        done
    fi
    [ -n "$cl" ] && [ -r "$PC/$cl/stat" ] && set -- "$@" "$PC/$cl/stat"
    : > "$co"
    [ $# -gt 0 ] && awk '{ print FILENAME " " $0 }' "$@" > "$co"
    echo "$cf $cl" > "$co.pid"
}

clk_win() {
    awk -v up="$(cut -d' ' -f1 /proc/uptime)" -v k="$1" -v nm="$2" -v mode="$3" -v pf="$4" -v ms="${6:-0}" -v ff="${7:-/dev/null}" \
        -v wf="${8:-}" -v sy="$SY" -v pc="$PC" -v fp="$(cut -d' ' -f1 "$5.pid")" -v lp="$(cut -d' ' -f2 "$5.pid")" \
        "$WA" "$4" "$5" "${7:-/dev/null}"
}

clk_mark() {
    clk_read "$R/$1-$2.clk"
    clk_win "$1" "$2" win "${ck:-/dev/null}" "$R/$1-$2.clk" 0 "$R/$1-$2.frames" "$R/win.txt"
    if [ "$fresh" = 1 ]; then
        fresh=0
        ck=$R/$1-$2.clk
        return 0
    fi
    clk_read "$R/$1-$2.ia"
    msl 1000
    clk_read "$R/$1-$2.ib"
    clk_win "$1" "$2" idle "$R/$1-$2.ia" "$R/$1-$2.ib" 1000
    ck=$R/$1-$2.ib
}

snap() {
    sp=$(pidof funeos)
    v_pfd=$(ls "/proc/$sp/fd" 2> /dev/null | wc -l)
    v_anon=$(grep RssAnon "/proc/$sp/status" 2> /dev/null | tr -s ' \t' ' ' | cut -d' ' -f2)
    v_rss=$(grep VmRSS "/proc/$sp/status" 2> /dev/null | tr -s ' \t' ' ' | cut -d' ' -f2)
    v_avail=$(grep MemAvailable /proc/meminfo | tr -s ' ' | cut -d' ' -f2)
    echo "SNAP $1 $(cut -d' ' -f1 /proc/uptime) p $sp pfd $v_pfd statm [$(cut -d' ' -f2,3 "/proc/$sp/statm" 2> /dev/null)] anon $v_anon rss $v_rss avail $v_avail"
    if [ "$1" = start ]; then
        d_pfd=$v_pfd d_anon=$v_anon d_rss=$v_rss d_avail=$v_avail
        clk_read "$R/00-start.clk"
        ck=$R/00-start.clk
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
    say "WALK_DRIFT $(dlt pfd "$d_pfd" "$v_pfd"), $(dlt anon "$d_anon" "$v_anon") kB, $(dlt rss "$d_rss" "$v_rss") kB, $(dlt avail "$d_avail" "$v_avail") kB"
}

restart() {
    keeplog
    stop_player || { say "WALK_STOP funeos did not stop for the restart"; exit 5; }
    [ -n "$1" ] && flag "$1"
    [ -n "$2" ] && setkey "$2" && owned "$LD/settings.ini" 644
    volume0 || { say "WALK_STOP $LD/state.json does not hold volume 0 after the restart write"; exit 5; }
    gl0=$(logmark)
    start_player || { say "WALK_STOP funeos not up after the restart"; exit 5; }
    L=$gl0
    P=$(pidof funeos)
    X=$(readlink "/proc/$P/exe")
    quiet 15 || { tripped=1; say "WALK_STOP the touch IRQ moved in the 15 s after the restart, someone is on the unit"; exit 3; }
    lit || { say "WALK_STOP $(dark) after the restart"; exit 5; }
    I0=$(irq)
    fresh=1
    say "WALK_RESTART player $P exe $X"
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
    send 14 14 "$7" k
}

kit() {
    q=front
    case $1 in
    swrfd14) pan "$qox" "$qoy" $((qox + 150)) 15 7 xy "$1" ;;
    swlfd14)
        pan "$pkx" "$pky" "$qox" 15 7 xy "$1"
        q=rest
        ;;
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
    msl 1500
    stnow
    pad2 $n
    echo "$st" > "$R/$K-$1.state"
    for want in "page home" "overlay none" "screen on" "saver off"; do
        case " $st " in *" $want "*) ;; *) say "WALK_STOP $1: want $want, have [$st]$(dim)"; exit 4 ;; esac
    done
}

soak() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    snap start
    j=0
    while [ $j -lt 100 ]; do
        kit swrfd14 quick
        if [ $((j % 5)) = 4 ]; then
            kit swlfd14
        else
            kit swlfd14 quick
        fi
        swipe "$cx" $((cy + 100)) "$cx" "$cy" 6
        look home-up
        swipe "$cx" "$cy" "$cx" $((cy + 100)) 6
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
    snap start
    j=0
    while [ $j -lt 10 ]; do
        kit swrfd14
        kit swlfd14
        j=$((j + 1))
    done
    swipe "$cx" $((cy + 100)) "$cx" "$cy" 6
    shot home-scroll home
    swipe "$cx" "$cy" "$cx" $((cy + 100)) 6
    shot home-back home
    snap end
    drift
}

motion_route() {
    wake
    keepfb=0
    home_from_np start
    shot start home
    seed
    shot seed-start home none - on 500
    wait_log "$gl0" "funeos: restored [1-9][0-9]* tracks" 15 ||
        { say "WALK_STOP motion: no 'funeos: restored' line with tracks, Now Playing and the saver want a queue"; exit 4; }
    lg=$gl0
    noplay start
    j=0
    while [ $j -lt "$RP" ]; do
        lg=$(logmark)
        ptap home "$hx" "$hmu"
        shot t2-hub hub none 0
        ptap hub "$t0x" "$tty"
        shot t14-open hub jump 0
        ptap hub "$jpx" "$jpy"
        msl "${WALK_SETTLE_MS:-2000}"
        stnow
        case " $st " in
        *" overlay jump "*)
            say "WALK_NOTE t14-pick: the grid is still open after the pick, EXIT at $jex $jey"
            tap "$jex" "$jey"
            ;;
        esac
        shot t14-pick hub none 0
        ptap hub "$t1x" "$tty"
        shot t3m album
        back
        shot t4m hub none 0
        back
        shot t4h home
        qp_is t4h rest
        noplay t4h
        kit swrfd14
        lg=$(logmark)
        ptap home "$qtx" "$qty"
        shot t7-qp nowplaying
        noplay t7-qp
        pcm_closed
        ptap nowplaying "$nax" "$nay"
        shot f10-open nowplaying volume - on 1000
        slide "$vx" "$vy" $((vy - 104)) 8 8
        shot f10-slide nowplaying volume - on 1000
        pcm_closed
        sleep 3
        shot f10-gone nowplaying
        ptap nowplaying "$nqw" "$nqy"
        upnow
        ta=$UP
        shot t7-back queue
        noplay t7-back
        pcm_closed
        waitfor "$ta" 10
        shot t7-back-idle queue
        noplay t7-back-idle
        waitfor "$ta" 21
        shot t7-back-np nowplaying
        noplay t7-back-np
        pcm_closed
        ptap nowplaying "$nbx" "$nby"
        shot t8-qp home
        qp_is t8-qp front
        kit swlfd14
        noplay t8-qp
        ptap home "$hx" "$hmu"
        shot t2-songrow hub none 0
        for p in 1 2 3; do
            swipe $((cx + 67)) "$sy" $((cx - 67)) "$sy" 12 35
            shot "t5-songrow-$p" hub none "$p"
        done
        lg=$(logmark)
        ptap hub "$cx" "$hr2"
        shot t7-songrow nowplaying
        pcm_closed
        wait_log "$lg" "funeos: playing$" 10 || { say "WALK_STOP t7-songrow: no 'funeos: playing' line after the song tap"; exit 4; }
        lg=$(logmark)
        ptap nowplaying "$nrx" "$nry"
        wait_log "$lg" "funeos: paused$" 10 || { say "WALK_STOP t7-songrow: no 'funeos: paused' line after the ring tap"; exit 4; }
        ptap nowplaying "$nbx" "$nby"
        shot t8-songrow hub none 3
        back
        shot t4h-songrow home
        qp_is t4h-songrow rest
        j=$((j + 1))
    done
    say "WALK_MOTION saver: restart with dev/saverorder and saverMode=on"
    restart saverorder saverMode=on
    wake
    home_from_np saver-start
    shot saver-start home none - on 500
    kit swrfd14
    ptap home "$qtx" "$qty"
    shot saver-np nowplaying
    lg=$(logmark)
    ptap nowplaying "$nrx" "$nry"
    wait_log "$lg" "funeos: playing$" 10 || { say "WALK_STOP saver-play: no 'funeos: playing' line after the ring tap"; exit 4; }
    pcm_closed
    ptap nowplaying "$nbx" "$nby"
    shot saver-home home
    qp_is saver-home front
    kit swlfd14
    j=0
    while [ $j -lt "$RP" ]; do
        wait_log "$lg" "funeos: saver scene " 20 || { say "WALK_STOP saver-in: no 'funeos: saver scene' line in 20 s"; exit 4; }
        since "$lg" | grep -a "funeos: saver scene " | tail -n 1 | sed 's/^/  /'
        shot saver-in home none - on "" on
        lg=$(logmark)
        if ! wait_log "$lg" "funeos: saver scene " 100; then
            if since "$lg" | grep -aq "funeos: stopped$"; then
                say "WALK_STOP saver-scene: no scene change in 100 s, playback stopped (funeos: stopped since the mark)"
            else
                say "WALK_STOP saver-scene: no scene change in 100 s"
            fi
            exit 4
        fi
        since "$lg" | grep -a "funeos: saver scene " | tail -n 1 | sed 's/^/  /'
        shot saver-scene home none - on "" on
        lg=$(logmark)
        tap "$cx" "$cy"
        shot saver-wake home
        j=$((j + 1))
    done
}

ups() {
    E=""
    rec 3 47 0
    rec 3 57 -1
    rec 1 330 0
    rec 0 0 0
    GU=$E
}

need() {
    for x in "$@"; do
        command -v "$x" > /dev/null 2>&1 || { say "WALK_STOP no $x on the unit"; exit 5; }
    done
}

[ -n "${WALK_LIB:-}" ] && return 0
umask 022
front_check
if [ "${WALK_LOCKED:-}" != 1 ] || [ -z "$O" ]; then
    say "WALK_STOP no blockie-lock: the caller holds blockie-lock and sets WALK_LOCKED=1 and WALK_OWNER to its session"
    bye 2
fi
wok=0
case $W in
*..*) ;;
/var/tmp/?*) wok=1 ;;
esac
[ $wok = 1 ] || { say "WALK_STOP WALK_DIR $W is not under /var/tmp/"; bye 2; }
if ! mkdir "$LK" 2> /dev/null; then
    lo=$(cat "$LK/owner" 2> /dev/null)
    lp=$(cat "$LK/pid" 2> /dev/null)
    if [ "$mode" != restore ] || [ "$lo" != "$O" ]; then
        say "WALK_LOCK_HELD $lo"
        bye 75
    fi
    case $lp in
    '' | *[!0-9]*)
        say "WALK_LOCK_HELD $O with no walk pid in $LK"
        bye 75
        ;;
    esac
    if walk_alive "$lp"; then
        say "WALK_LOCK_HELD $O: the walk $lp is alive and restores by itself"
        bye 75
    fi
    say "WALK_RESTORE takes over the lock its walk left, pid $lp is gone"
fi
chmod 755 "$LK"
echo $$ > "$LK/pid"
echo "$O" > "$LK/owner"
own=1
trap fin EXIT
trap 'exit 130' INT TERM HUP
need journalctl runuser wpctl blockie-session pidof systemctl md5sum
[ "$(id -u "$U" 2> /dev/null)" = "$UI" ] || { say "WALK_STOP user $U is not uid $UI"; exit 5; }
UG=$UI:$(id -g "$U")
if [ "$mode" = restore ]; then
    say "WALK_RESTORE mode, save in $S: $(ls "$S" 2> /dev/null | tr '\n' ' ')"
    [ -e "$S/done" ] && saved=1
    I0=$(irq)
    tripped=1
    exit 0
fi
[ "$mode" = walk ] || { say "WALK_STOP mode $mode, want walk or restore"; exit 2; }
case $RT in
walk | motion | pans | soak | empty) ;;
*) say "WALK_STOP WALK_ROUTE $RT, want walk, motion, pans, soak or empty"; exit 2 ;;
esac
case $RP in
1 | 2) ;;
*) say "WALK_STOP WALK_REPS $RP, want 1 or 2"; exit 2 ;;
esac
need python3 mountpoint find sort awk mkfifo
tk_load && points || exit 2
[ -d "$D" ] || { say "WALK_STOP no data dir $D"; exit 5; }
p0=0
pidof funeos > /dev/null && p0=1
mkdir -p "$W" && chmod 700 "$W" || { say "WALK_STOP $W not made"; exit 5; }
[ "$RT" = empty ] || set_ok "$WS/lib" "$WS/manifest.md5" || exit 5
free=$(df -k "$W" | tail -n 1 | tr -s ' ' | cut -d' ' -f4)
[ "${free:-0}" -gt 400000 ] || { say "WALK_STOP $W has ${free} kB free, want 400000"; exit 5; }
ts=$(evdev hyn_ts)
[ -n "$ts" ] && [ -c "/dev/input/$ts" ] || { say "WALK_STOP no hyn_ts node [$ts]"; exit 5; }
ab=$(absread "$ts")
absset "$ab" || { say "WALK_STOP the ABS_MT_POSITION_X and Y ranges of $ts read [$ab]"; exit 5; }
ni=$(grep -ci -e "$TI" /proc/interrupts)
[ "$ni" = 1 ] || { say "WALK_STOP want one /proc/interrupts line matching [$TI] for the touch IRQ, have $ni (WALK_TOUCHIRQ sets the pattern)"; exit 5; }
I0=$(irq)
lit || { say "WALK_STOP $(dark), before any change"; exit 5; }
[ -n "$(logmark)" ] || { say "WALK_STOP no journal cursor"; exit 5; }
say "WALK_WATCH 60 s of the touch IRQ before any change"
quiet 60 || { say "WALK_STOP the touch IRQ moved in the 60 s watch, someone is on the unit"; exit 5; }
save || { say "WALK_STOP save failed"; exit 5; }
saved=1
vol_cap || { stopfail=1; say "WALK_STOP the host volume is not held at $VMAX or under: [$(hv_read "$hid")]"; exit 5; }
rm -rf "${R:?}"
mkdir -p "$R"
WF=$R/walk.fifo
if [ -n "${BASH_VERSION:-}" ]; then
    mkfifo -m 600 "$WF" || { say "WALK_STOP no fifo $WF for the waits"; exit 5; }
fi
stop_player || { stopfail=1; say "WALK_STOP funeos still running after the stop"; exit 5; }
lib_up || { say "WALK_STOP the walk library is not set up"; exit 5; }
flag noaudio
flag nullsink
flag log
flag frames
[ "${WALK_STEP:-0}" = 1 ] && flag stepclock
volume0 || { say "WALK_STOP $LD/state.json does not hold volume 0 after the write"; exit 5; }
walk_settings
gl0=$(logmark)
start_player || { say "WALK_STOP funeos not up after the start"; exit 5; }
L=$gl0
P=$(pidof funeos)
LP=$(pidof labwc | cut -d' ' -f1)
X=$(readlink "/proc/$P/exe")
quiet 15 || { tripped=1; say "WALK_STOP the touch IRQ moved in the 15 s after the start, someone is on the unit"; exit 3; }
lit || { say "WALK_STOP $(dark) after the start"; exit 5; }
I0=$(irq)
say "WALK_BEGIN player $P exe $X touch $ts x $XM+$XW y $YM+$YW irq $I0 canvas $CW x $CH at x $OX from $TK route $RT library $LL data $LD reps $RP step ${WALK_STEP:-0} front $s0 ran $p0 host [$(cat "$S/hostvol")] settings [$wk]"
queues
ups
exec 3> "/dev/input/$ts"
fds=1
case $RT in
soak) soak ;;
pans) pans ;;
motion) motion_route ;;
empty) empty_route ;;
*) walk ;;
esac
say "WALK_END $n steps"
say "WALK_TABLE $(wc -l < "$R/win.txt" 2> /dev/null || echo 0) windows"
sed 's/^/  /' "$R/win.txt" 2> /dev/null
