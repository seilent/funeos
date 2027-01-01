#!/m500w/busybox sh
B=/m500w/busybox
G=/sys/kernel/config/usb_gadget/m500
UD=/mnt/ud
FLASH=/usr/libexec/funeos-m500-flash
REC=/usr/libexec/funeos-m500-rec
RESC=/usr/bin/funeos-rescue
SLOT=/usr/libexec/funeos-m500slot
EMMC=4744000.sdhci
$B mount -t proc proc /proc
$B mount -t sysfs sys /sys
$B mknod /dev/null c 1 3
$B mknod /dev/zero c 1 5
$B mknod -m 600 /dev/kmsg c 1 11
$B mknod -m 600 /dev/console c 5 1
$B mknod /dev/tty c 5 0
$B mknod /dev/ptmx c 5 2
$B mknod /dev/urandom c 1 9
$B chmod 666 /dev/null /dev/zero /dev/tty /dev/ptmx /dev/urandom
exec > /dev/kmsg 2>&1
log() {
  echo "m500 $*" > /dev/kmsg
}
unmark() {
  $B dd if=/dev/zero of=$UDN bs=24 count=1 conv=notrunc 2> /dev/null && $B sync
}
slotmark() {
  H=
  while [ -z "$H" ]; do
    if ! $B kill -0 $1 2> /dev/null; then
      log "slot $2 not marked, rootfs $1 is gone before the first frame, each start spends one retry"
      return
    fi
    H=$($B cat /tmp/funeos/funeos.home 2> /dev/null)
    [ -n "$H" ] || $B sleep 5
  done
  $B sleep 25
  HB=$($B cat /tmp/funeos/funeos.hb 2> /dev/null)
  $B sleep 5
  if ! $B kill -0 $1 2> /dev/null; then
    log "slot $2 not marked, rootfs $1 is gone within 30 s of the first frame, each start spends one retry"
    return
  fi
  if [ "$($B cat /tmp/funeos/funeos.home 2> /dev/null)" != "$H" ]; then
    log "slot $2 not marked, funeos.home changed or was removed within 30 s of the first frame, each start spends one retry"
    return
  fi
  if [ "$($B cat /tmp/funeos/funeos.hb 2> /dev/null)" = "$HB" ]; then
    log "slot $2 not marked, no player heartbeat in the last 5 s of the 30 s after the first frame, each start spends one retry"
    return
  fi
  OUT=$($SLOT mark $2 2>&1)
  RC=$?
  OUT=$(printf '%s\n' "$OUT" | $B tr '\n' ' ')
  OUT=${OUT% }
  if [ $RC != 0 ]; then
    log "slot mark $2 refused, rc $RC: $OUT"
    return
  fi
  case "$OUT" in
    *"marked boot_"* | *"repaired "*) log "slot mark $2: $OUT" ;;
  esac
}
modargs() {
  case "$1" in
    msm_drm.ko)
      PANEL=$($B sed -n 's/^.*msm_drm\.dsi_display0=\([^ ]*\).*$/\1/p' /proc/cmdline)
      log "panel ${PANEL:-boe499, the bootloader named none}"
      echo "dsi_display0=${PANEL:-qcom,mdss_dsi_boe499_720p_video}"
      ;;
  esac
}
nodes() {
  for D in /sys/class/block/*; do
    N=${D##*/}
    [ -e /dev/$N ] && continue
    [ -e $D/dev ] || continue
    read MM < $D/dev
    $B mknod -m 600 /dev/$N b ${MM%:*} ${MM#*:}
    $B ln -s /dev/$N /dev/block/$N
    PN=$($B sed -n 's/^PARTNAME=//p' $D/uevent)
    case $(cd -P $D 2> /dev/null && pwd) in
      */$EMMC/*) ;;
      *) [ -n "$PN" ] && log "partition $N on another host, not linked"; PN= ;;
    esac
    case "$PN" in
      *[!A-Za-z0-9_.-]*) log "partition $N name not linked: $PN"; PN= ;;
    esac
    [ -n "$PN" ] && $B ln -s /dev/$N "/dev/block/by-name/$PN"
  done
  for D in /sys/class/input/event* /sys/class/drm/card0 /sys/class/drm/renderD128 /sys/class/sound/*; do
    [ -e $D/dev ] || continue
    N=${D##*/}
    case "$N" in
      event*) T=/dev/input/$N ;;
      card* | render*) T=/dev/dri/$N ;;
      controlC* | pcmC* | hwC* | timer | seq) T=/dev/snd/$N ;;
      *) continue ;;
    esac
    [ -e $T ] && continue
    read MM < $D/dev
    $B mknod -m 600 $T c ${MM%:*} ${MM#*:}
  done
  cnodes
}
cnodes() {
  for D in /sys/class/tty/ttyHS0 /sys/class/bt-dev/btpower /sys/class/dma_heap/qcom,system-uncached \
    /sys/class/dma_heap/system /sys/class/misc/ashmem /sys/class/audio-pkt/aud_pasthru_adsp \
    /sys/class/msm_audio_ion/msm_audio_ion /sys/class/msm_audio_ion_cma/msm_audio_ion_cma /sys/class/misc/device-mapper \
    /sys/class/misc/cpu_dma_latency /sys/class/kgsl/kgsl-3d0 /sys/class/pmsg/pmsg0; do
    [ -e $D/dev ] || continue
    case "$D" in
      */dma_heap/*) T=/dev/dma_heap/${D##*/} ;;
      */device-mapper) T=/dev/mapper/control ;;
      *) T=/dev/${D##*/} ;;
    esac
    [ -e $T ] && continue
    $B mkdir -p ${T%/*}
    read MM < $D/dev
    $B mknod -m 600 $T c ${MM%:*} ${MM#*:} 2> /dev/null || [ -e $T ] || log "node $T not made"
  done
}
alog() {
  log "$*"
  echo "$*" >> /tmp/funeos/m500audio
}
pdstart() {
  PD=
  P=$UD/rootfs/usr/bin/pd-mapper
  if [ ! -x $P ]; then
    alog "pd-mapper not started: no $P"
    return
  fi
  $P < /dev/null > /tmp/funeos/pd-mapper.log 2>&1 &
  PD=$!
}
pdcheck() {
  [ -n "$PD" ] || return
  if $B kill -0 $PD 2> /dev/null; then
    alog "pd-mapper pid $PD"
    return
  fi
  wait $PD
  alog "pd-mapper exited rc $?: $($B tail -n 1 /tmp/funeos/pd-mapper.log)"
}
acdb() {
  V=$UD/rootfs/usr/bin/funeos-m500vendor
  if [ -z "$SUF" ]; then
    alog "acdb copy not run: no slot suffix in bootconfig"
    return
  fi
  if [ ! -x $V ]; then
    alog "acdb copy not run: no $V"
    return
  fi
  bounded_run 30 alog /tmp/funeos/acdb.log true $V acdb $HS /tmp/funeos/acdb/bengal_idp
  alog "acdb copy rc $?: $($B tr '\n' ' ' < /tmp/funeos/acdb.log)"
}
gpu() {
  V=$UD/rootfs/usr/bin/funeos-m500vendor
  if [ -z "$SUF" ]; then
    log "gpu not started: no slot suffix in bootconfig"
    return
  fi
  if [ ! -x $V ]; then
    log "gpu not started: no $V"
    return
  fi
  $B mkdir -p $UD/rootfs/vendor
  bounded_run 30 log /tmp/funeos/gpu.log true $V gl $HS $UD/rootfs/vendor /dev/funeos-gllib
  RC=$?
  log "gpu libraries rc $RC: $($B tail -n 1 /tmp/funeos/gpu.log)"
  [ $RC = 0 ] || return
  for F in a610_zap.mdt a610_zap.b00 a610_zap.b01 a610_zap.b02 a610_zap.elf a630_sqe.fw; do
    if ! $B ln -sf $UD/rootfs/vendor/firmware/$F /lib/firmware/$F; then
      log "gpu not started: firmware link $F not made"
      return
    fi
  done
  mods /m500w/gpu.list
  cnodes
  if [ ! -e /dev/kgsl-3d0 ]; then
    log "gpu node missing after msm_kgsl"
    return
  fi
  $B chown 0:1030 /dev/kgsl-3d0
  $B chmod 660 /dev/kgsl-3d0
}
pmic() {
  $B dmesg | $B sed -n "/PMIC@SID0.*ower-$1 reason/{s/.*PMIC@SID0:* *//;s/^Power-$1 reason: //;p;}" |
    $B tail -n 1 | $B cut -c1-160
}
startkind() {
  KIND=empty
  SEEN=
  for F in $PS/dmesg-ramoops-[0-9]*; do
    [ -f $F ] || continue
    SEEN=$($B cat $PS/dmesg-ramoops-[0-9]* | $B md5sum | $B cut -c1-32)
    break
  done
  if [ -n "$SEEN" ] && [ "$SEEN" != "$($B cat $KC/seen 2> /dev/null)" ]; then
    KIND=dump
    if $B grep -q '^Panic#' $PS/dmesg-ramoops-[0-9]*; then
      KIND=panic
      $B grep -q 'soft lockup' $PS/dmesg-ramoops-[0-9]* && KIND=lockup
    elif $B grep -q '^Oops#' $PS/dmesg-ramoops-[0-9]*; then
      KIND=oops
    elif $B grep -q '^\(Restart\|Halt\|Poweroff\|Shutdown\)#' $PS/dmesg-ramoops-[0-9]*; then
      KIND=restart
    fi
    [ $KIND = restart ] || return
  fi
  for F in $PS/console-ramoops-[0-9]*; do
    [ -f $F ] || continue
    L=$($B tail -n 40 $F)
    case "$L" in
      *"reboot: Restarting system"* | *"reboot: Power down"* | *"reboot: System halted"*) KIND=restart ;;
      *"sysrq: "*Resetting*) KIND=sysrq ;;
      *) KIND=reset ;;
    esac
    return
  done
  [ $KIND = empty ] && [ -f $PS/pmsg-ramoops-0 ] && KIND=reset
}
startsave() {
  L=
  for F in $KC/k[0-9][0-9][0-9][0-9][0-9][0-9]; do
    [ -d $F ] && L=${F##*/k}
  done
  N=k$(printf '%06d' $((1${L:-000000} - 999999)))
  W=$KC/.tmp
  $B rm -rf "${W:?}"
  $B mkdir $W || return 1
  DONE=
  LEFT=
  SZ=0
  for F in $PS/dmesg-ramoops-[0-9]* $PS/console-ramoops-[0-9]* $PS/pmsg-ramoops-[0-9]*; do
    [ -f $F ] || continue
    if [ $SZ -ge 1572864 ]; then
      LEFT="$LEFT ${F##*/}"
      continue
    fi
    $B tail -c 524288 $F > $W/${F##*/} || return 1
    [ "$($B tail -c 524288 $F | $B md5sum)" = "$($B md5sum < $W/${F##*/})" ] || return 1
    SZ=$((SZ + $($B wc -c < $W/${F##*/})))
    DONE="$DONE $F"
  done
  {
    echo "kind $KIND" && echo "time ${T:-unset}" && echo "boot $ID" && echo "uptime $UP" && echo "on $ON" &&
      echo "off $OFF" && echo "battery $BAT" && echo "left${LEFT:- none}"
  } > $W/info || return 1
  $B sync
  $B mv $W $KC/$N && $B sync || return 1
  RECN=$N
  for F in $DONE; do
    case $F in
      */dmesg-*) $B rm -f $F ;;
    esac
  done
  [ -z "$SEEN" ] || { echo "$SEEN" > $KC/seen.tmp && $B mv -f $KC/seen.tmp $KC/seen; }
  set -- $KC/k[0-9][0-9][0-9][0-9][0-9][0-9]
  while [ $# -gt 5 ]; do
    $B rm -rf "${1:?}"
    shift
  done
}
startrec() {
  umask 077
  PS=/sys/fs/pstore
  KC=$UD/funeos/kcrash
  if [ -L $KC ] || ! $B mkdir -p $KC || ! $B chmod 700 $KC; then
    log "start record not written: no $KC"
    return
  fi
  T=$(clockat log $UD/funeos)
  read -r ID < /proc/sys/kernel/random/boot_id
  read -r UP X < /proc/uptime
  ON=$(pmic on)
  OFF=$(pmic off)
  ON=${ON:-not in the kernel log}
  OFF=${OFF:-not in the kernel log}
  BAT=$($B tail -n 1 $UD/funeos/battery.log 2> /dev/null | $B cut -c1-240)
  BAT=${BAT:-none}
  RECN=none
  startkind
  case $KIND in
    empty | restart) ;;
    *)
      if ! startsave; then
        log "$KIND: start record not written"
        $B rm -rf "${KC:?}/.tmp"
      fi
      ;;
  esac
  log "start kind $KIND, record $RECN, on $ON, off $OFF"
  [ -f $KC/starts ] || : > $KC/starts
  if $B tail -n 199 $KC/starts > $KC/starts.tmp &&
    echo "time ${T:-unset} boot $ID kind $KIND record $RECN on $ON; off $OFF; battery $BAT" >> $KC/starts.tmp &&
    $B mv -f $KC/starts.tmp $KC/starts; then
    $B sync
  else
    log "start line not written to $KC/starts"
    $B rm -f $KC/starts.tmp
  fi
}
marked() {
  $SLOT show 2> /dev/null | $B sed -n "s/^boot_$1 .* successful \\([01]\\) .*/\\1/p"
}
hibyslot() {
  SUF=$($B sed -n 's/^androidboot.slot_suffix = "_\(.\)"$/\1/p' /proc/bootconfig)
  HS=
  if [ -f $UD/funeos/hiby.slot ] && trusted $UD/funeos && trusted $UD/funeos/hiby.slot; then
    read -r HS < $UD/funeos/hiby.slot
  fi
  case "$HS" in
    a | b) ;;
    *) HS=$SUF ;;
  esac
}
notback() {
  log "$1"
  msg "hiby's firmware not restored" "the player is restarting"
  $B sleep 10
  down
}
hibyback() {
  read -r WANT < $UD/funeos/hiby.want
  if OUT=$($SLOT ready "$WANT" 2>&1); then
    log "back to hiby's firmware, slot $WANT: $OUT"
    msg "restoring hiby's firmware" "the player is restarting"
    $B umount $UD || log "userdata still mounted"
    OUT=
    for P in /dev/block/by-name/metadata $UDN; do
      [ -b $P ] && $B dd if=/dev/zero of=$P bs=4096 count=256 conv=fsync 2> /dev/null && continue
      OUT="$P start not zeroed"
      break
    done
    if [ -z "$OUT" ]; then
      OUT=$($SLOT switch "$WANT" 2>&1) && down
      notback "slot $WANT not made active: $OUT"
    fi
    blank && notback "$OUT"
    if ! $B mount -t ext4 $UDN $UD; then
      UM=0
      return
    fi
  fi
  log "slot $WANT refused: $OUT"
  $B rm -f $UD/funeos/hiby.want
  : > $UD/funeos/install-window && $B sync
}
startwait() {
  WI=0
  while [ $WI -lt 5 ] && $B kill -0 $1 2> /dev/null; do
    $B sleep 1
    WI=$((WI + 1))
  done
}
ddrrest() {
  DV=/sys/devices/system/cpu/bus_dcvs/DDR
  for KV in "mbps_zones 762 2086 2929 3879 5931 6881 7980" "sample_ms 4" "hist_memory 20" "hyst_length 0" \
    "down_thres 80" "guard_band_mbps 0" "up_scale 250" "idle_mbps 1600" "max_freq 2092000"; do
    echo "${KV#* }" > "$DV/1b8e300.qcom,bwmon-ddr/${KV%% *}" || log "memory clock ${KV%% *} not set"
  done
  read -r LOW < $DV/hw_min_freq
  echo "$LOW" > $DV/boost_freq || log "memory clock held at its start value"
}
cpurest() {
  I=0
  while [ $I -lt 60 ] && [ -z "$($B cat /tmp/funeos/funeos.home 2> /dev/null)" ]; do
    $B sleep 1
    I=$((I + 1))
  done
  for P in /sys/devices/system/cpu/cpufreq/policy*; do
    echo schedutil > $P/scaling_governor || log "cpu governor not set on ${P##*/}"
  done
  echo 0 > /proc/sys/walt/sched_boost || log "scheduler boost not ended, work kept on the big cores"
  echo 0 > /sys/devices/system/cpu/qcom_lpm/parameters/sleep_disabled || log "cpu idle states not turned on"
  echo 0 > /proc/sys/kernel/sched_util_clamp_min_rt_default || log "cpu clock still raised for real time threads"
  echo 1000000 > /sys/devices/system/cpu/cpu0/rq-stats/def_timer_ms || log "run queue statistics timer not slowed"
  ddrrest
}
usbdebug() {
  F=$UD/funeos/settings.ini
  [ -f $F ] || [ -L $F ] || return 1
  if ! trusted $UD/funeos || ! trusted $F; then
    log "settings.ini untrusted, usbDebug off"
    return 1
  fi
  V=$($B sed -n 's/^[[:space:]]*usbDebug[[:space:]]*=[[:space:]]*//p' $F | $B tail -n 1 | $B tr -d '\r ')
  [ "$V" = on ]
}
mods() {
  while read M A; do
    [ -n "$M" ] || continue
    if ! $B insmod /m500w/mods/$M $A 2> /m500.err; then
      read ER < /m500.err
      log "mod fail $M $ER"
    fi
  done < $1
}
msg() {
  bounded_run 5 log /tmp/funeos/fbmsg.log true /usr/bin/funeos-fbmsg /usr/share/funeos/fonts/selawk.ttf "$@"
}
installing() {
  [ -e $UD/funeos/install-window ]
}
inst() {
  if [ -n "$IP" ] && read -r HP 2> /dev/null < /tmp/funeos-fbmsg.pid && [ "$HP" = "$IP" ]; then
    return
  fi
  bounded_run 5 log /tmp/funeos/fbmsg.log true /usr/bin/funeos-fbmsg --dots /usr/share/funeos/fonts/selawk.ttf \
    "installing fune" "the player restarts a few times" "keep the cable in"
  IP=
  read -r IP 2> /dev/null < /tmp/funeos-fbmsg.pid
}
notdone() {
  msg "install not finished" "connect to the computer" "and run the installer"
}
installwait() {
  LS=$($B ls -ln $UD/funeos/update 2> /dev/null)
  WI=0
  UN=0
  while installing; do
    NS=$($B ls -ln $UD/funeos/update 2> /dev/null)
    US=
    [ -n "$UDC" ] && read -r US 2> /dev/null < /sys/class/udc/$UDC/state
    if [ "$US" = "not attached" ]; then
      UN=$((UN + 5))
    else
      UN=0
    fi
    if [ "$NS" != "$LS" ]; then
      LS=$NS
      WI=0
      TX=1
      inst
    elif [ $TX = 1 ] && { [ $WI -ge 300 ] || [ $UN -ge 60 ]; }; then
      log "no installer at work for $WI s, usb ${US:-unread}"
      TX=0
      notdone
    fi
    $B sleep 5
    WI=$((WI + 5))
  done
}
blank() {
  Z=$($B dd if=$UDN bs=4096 count=256 2> /dev/null | $B sha256sum)
  [ "${Z%% *}" = 30e14955ebf1352266dc2ff8067e68104607e750abb9d3b36582b8af909fcb58 ]
}
down() {
  $B sync
  $B reboot -f
  while true; do
    $B sleep 60
  done
}
serial() {
  SN=$($B sed -n 's/^androidboot.serialno = "\([0-9a-f]*\)"$/\1/p' /proc/bootconfig)
  case $SN in
    '' | ? | ?? | ???) echo fune_m500_dev ;;
    *) echo "fune_m500_${SN#"${SN%????}"}" ;;
  esac
}
gadget() {
  [ -d $G ] && return
  I=0
  while [ $I -lt 30 ]; do
    for U in /sys/class/udc/*; do
      [ -e "$U" ] && UDC=${U##*/}
    done
    [ -n "$UDC" ] && break
    I=$((I + 1))
    $B sleep 1
  done
  log "udc=$UDC"
  echo 0 > /sys/devices/platform/soc/4e00000.ssusb/enable_l1_suspend || log "usb link power management not turned off"
  $B mkdir $G
  echo 0x18d1 > $G/idVendor
  echo 0xd002 > $G/idProduct
  echo 0x206 > $G/bcdDevice
  echo high-speed > $G/max_speed
  $B mkdir -p $G/strings/0x409 $G/configs/c.1/strings/0x409 $G/functions/ffs.adb
  echo fune > $G/strings/0x409/manufacturer
  echo "fune m500" > $G/strings/0x409/product
  serial > $G/strings/0x409/serialnumber
  echo adb > $G/configs/c.1/strings/0x409/configuration
  echo 1 > $G/os_desc/use
  echo 0xcd > $G/os_desc/b_vendor_code
  echo MSFT100 > $G/os_desc/qw_sign
  $B ln -s $G/configs/c.1 $G/os_desc/c.1
}
adbon() {
  gadget
  [ -z "$AP" ] && [ -n "$UDC" ] || return 0
  $B ln -s $G/functions/ffs.adb $G/configs/c.1/ffs.adb
  $B mount -t functionfs adb /dev/usb-ffs/adb
  /m500w/adbd < /dev/null > /dev/null 2>&1 &
  AP=$!
  $B sleep 1
  echo $UDC > $G/UDC
  log "adb open, bound $UDC"
}
menu() {
  adbon
  $REC run $1 "$2"
}
lost() {
  $B grep -q " $UD " /proc/mounts || return 0
  [ ! -d $UD/funeos ] && { [ -d $UD/funeos.old ] || [ -d $UD/funeos.new ]; }
}
settle() {
  $REC journal
  JR=$?
  while [ $JR = 1 ] && lost; do
    menu journal
    $REC journal
    JR=$?
  done
}
adboff() {
  [ -n "$AP" ] || return 0
  echo "" > $G/UDC || log "udc unbind fail"
  $B kill $AP 2> /dev/null
  WN=0
  while [ $WN -lt 5 ] && read -r A1 A2 A3 A4 2> /dev/null < /proc/$AP/stat && [ "$A3" != Z ]; do
    $B sleep 1
    WN=$((WN + 1))
  done
  if [ $WN -ge 5 ]; then
    $B kill -9 $AP 2> /dev/null
    log "adbd $AP killed"
  fi
  wait $AP
  $B umount /dev/usb-ffs/adb || log "functionfs unmount fail"
  $B rm -f $G/configs/c.1/ffs.adb || log "adb unlink fail"
  AP=
  log "adb closed"
}
windowhold() {
  WI=0
  WN=0
  S=
  while { [ -e $UD/funeos/install-window ] || [ -e $UD/funeos/install-window.used ]; } && [ $WI -lt 120 ] &&
    [ $WN -lt 10 ]; do
    S=
    [ -n "$UDC" ] && read -r S 2> /dev/null < /sys/class/udc/$UDC/state
    if [ "$S" = configured ]; then
      WN=0
    else
      WN=$((WN + 1))
    fi
    $B sleep 1
    WI=$((WI + 1))
  done
  if [ -e $UD/funeos/install-window ] || [ -e $UD/funeos/install-window.used ]; then
    $B rm -f $UD/funeos/install-window $UD/funeos/install-window.used
    $B sync
    log "install window closed after $WI s, usb ${S:-unread}"
  else
    log "install window removed by the installer after $WI s"
    $B sleep 15
  fi
  [ $UDBG = 1 ] || adboff
}
$B mkdir -p /dev/pts /dev/usb-ffs/adb /dev/block/by-name /dev/input /dev/dri /dev/snd /bin /system/bin
$B mount -t devpts devpts /dev/pts
$B mount -t configfs none /sys/kernel/config
$B mount -t pstore pstore /sys/fs/pstore
$B mkdir -p /tmp
$B mount -t tmpfs tmpfs /tmp
$B mkdir -m 755 /tmp/funeos
$B --install -s /bin
$B ln -s $B /system/bin/sh
$B ln -s $B /bin/busybox
PATH=/bin:/m500w
export PATH
. /usr/libexec/funeos-bounded.sh
. /usr/libexec/funeos-m500-clock.sh
log "rel start"
$B mkdir /m500.ld
for PASS in 1 2 3 4 5 6; do
  while read M; do
    [ -e /m500.ld/$M ] || [ -e /m500w/mods/$M ] && continue
    if $B insmod /lib/modules/$M $(modargs $M) 2> /m500.err; then
      : > /m500.ld/$M
    fi
  done < /lib/modules/modules.load.recovery
done
NF=0
while read M; do
  [ -e /m500.ld/$M ] || [ -e /m500w/mods/$M ] || NF=$((NF + 1))
done < /lib/modules/modules.load.recovery
log "modules done fails=$NF"
mods /m500w/modules.list
I=0
while [ $I -lt 60 ]; do
  nodes
  [ -e /dev/block/by-name/userdata ] && break
  I=$((I + 1))
  $B sleep 1
done
read -r ID < /proc/sys/kernel/random/boot_id
log "start boot $ID"
[ ! -c /dev/pmsg0 ] || echo "m500 start boot $ID" > /dev/pmsg0
OUT=$($SLOT lock 2>&1) || log "partitions still writable: $OUT"
touchrest() {
  TG=/sys/bus/i2c/devices/1-005d/gesture_enable
  I=0
  while [ ! -e $TG ] && [ $I -lt 30 ]; do
    $B sleep 1
    I=$((I + 1))
  done
  if echo disable > $TG; then
    log "touch gesture mode off after $I s"
  else
    log "touch gesture mode NOT off after $I s, touch can end when wi-fi comes on in the dark"
  fi
}
touchrest < /dev/null &
nodeloop() {
  while true; do
    $B sleep 5
    nodes
  done
}
nodeloop < /dev/null &
bounded_run 8 log /dev/kmsg true $RESC --held
KEY=0
[ -f /tmp/funeos/funeos-rescue.key ] && KEY=1
$B rm -f /tmp/funeos/funeos-rescue.key /tmp/funeos/funeos-rescue.done
UM=0
FRESH=0
TREE=0
AP=
UDC=
HL=
IP=
RES=
REQ= WHY=
UDN=/dev/block/by-name/userdata
MARK=funeos-userdata-format-1
$B mkdir -p $UD /tmp/funeos
if [ -e $UDN ]; then
  BL=$($B blkid $UDN)
  M=$($B dd if=$UDN bs=26 count=1 2> /dev/null)
  case "$M" in
    "$MARK "[ab]) HL=${M#"$MARK "} ;;
  esac
  case "$M" in
    $MARK*) M=$MARK ;;
  esac
  case "$BL" in
    *'LABEL="funedata"'*'TYPE="ext'*)
      [ "$M" = $MARK ] && ! unmark && log "userdata format mark beside funedata not cleared"
      ;;
    *)
      [ "$M" = $MARK ] || ! blank || M=$MARK
      [ "$M" = $MARK ] && inst
      if [ "$M" != $MARK ]; then
        log "userdata not funedata and not marked for a format: ${BL:-blkid found nothing}"
      elif MKE2FS_CONFIG=/usr/share/funeos/mke2fs.conf /usr/bin/mke2fs -q -F -t ext4 -b 4096 -L funedata -i 65536 \
        -m 0 -E lazy_itable_init=0,lazy_journal_init=0 $UDN; then
        log "userdata format"
        FRESH=1
        unmark || log "userdata format mark not cleared after the format"
        BL=$($B blkid $UDN)
      else
        log "userdata format fail"
      fi
      ;;
  esac
  case "$BL" in
    *'TYPE="ext2"'*)
      log "userdata ext2, checked before its mount"
      $REC repair boot && UM=1
      ;;
    *)
      if $B mount -t ext4 $UDN $UD; then
        UM=1
        log "userdata mounted"
      else
        log "userdata mount fail"
        $REC repair boot && UM=1
      fi
      ;;
  esac
fi
[ $UM = 1 ] && [ -e $UD/funeos/hiby.want ] && hibyback
JR=0
[ $UM = 1 ] && settle
if [ $UM = 1 ] && [ -e $UD/funeos/recovery.want ]; then
  read REQ WHY < $UD/funeos/recovery.want
  $B rm -f $UD/funeos/recovery.want
  $B sync
  case "$REQ" in
    memory | package) ;;
    *) REQ=crash WHY= ;;
  esac
elif [ $UM = 1 ] && [ $KEY = 1 ]; then
  REQ=key
elif [ $JR != 0 ]; then
  REQ=journal
fi
if [ $UM = 1 ]; then
  $B mkdir -p -m 700 $UD/funeos/update
  $B chmod 700 $UD/funeos/update
  startrec < /dev/null &
  SR=$!
  if [ -n "$REQ" ] || [ -e $UD/funeos/update/apply ]; then
    startwait $SR
  fi
  if [ $FRESH = 1 ]; then
    [ -n "$HL" ] && echo $HL > $UD/funeos/hiby.slot
    : > $UD/funeos/install-window && $B sync
  fi
  hibyslot
  if [ -z "$REQ" ] && [ -n "$SUF" ] && [ "$HS" != "$SUF" ] && [ ! -e $UD/funeos/hiby.tree ]; then
    if installing; then
      inst
    else
      msg "installing fune" "keep the player on"
    fi
    case "$(marked $SUF)" in
      0) OUT= ;;
      1) OUT=$($SLOT clear $SUF 2>&1) && OUT= || OUT="slot $SUF stays marked, nothing copied: $OUT" ;;
      *) OUT="slot $SUF not read, nothing copied" ;;
    esac
    [ -n "$OUT" ] || OUT=$($FLASH follow $HS 2>&1)
    log "follow $HS, slot $SUF: $(printf '%s\n' "$OUT" | $B tr '\n' ' ')"
    case "$OUT" in
      *same)
        TREE=1
        echo $HS > $UD/funeos/hiby.tree
        $B sync
        ;;
      *"nothing copied"*) ;;
      *copied)
        installing || msg "installing fune" "the player is restarting"
        startwait $SR
        down
        ;;
      *)
        msg "install not finished" "the recovery menu is opening"
        startwait $SR
        $B sleep 5
        REQ=nostart
        ;;
    esac
  fi
  if [ "$REQ" != key ] && [ -e $UD/funeos/update/apply ]; then
    if installing; then
      inst
    else
      msg "installing fune" "keep the player on"
    fi
    while true; do
      $B rm -f $UD/funeos/update/result $UD/funeos/update/result.seen
      T0=
      [ -e $UD/funeos/update/tries ] && read T0 < $UD/funeos/update/tries
      $FLASH apply $UD
      RES=
      [ -e $UD/funeos/update/result ] && read RES < $UD/funeos/update/result
      log "apply ${RES:-ended with no result}"
      case "$RES" in
        "fail part"*) ;;
        *) break ;;
      esac
    done
    case "$RES" in
      ok*) down ;;
      '')
        T1=
        [ -e $UD/funeos/update/tries ] && read T1 < $UD/funeos/update/tries
        [ -e $UD/funeos/update/apply ] && [ -n "$T1" ] && [ "$T1" != "$T0" ] && down
        ;;
    esac
  fi
fi
clock log $UD/funeos
if [ -n "$REQ" ]; then
  menu $REQ "$WHY"
  settle
fi
while [ $UM = 0 ]; do
  menu nostart
  if $B grep -q " $UD " /proc/mounts; then
    UM=1
    settle
    $B mkdir -p -m 700 $UD/funeos/update
    $B chmod 700 $UD/funeos/update
    startrec < /dev/null &
    SR=$!
    clock log $UD/funeos
    if [ $JR != 0 ]; then
      startwait $SR
      menu journal
      settle
    fi
  fi
done
RS=0
[ -x $UD/rootfs/start ] && RS=1
ADB=0
HOLD=0
if [ -e $UD/funeos/install-window ]; then
  ADB=1
  if [ $RS = 1 ]; then
    HOLD=1
    $B mv -f $UD/funeos/install-window $UD/funeos/install-window.used && $B sync
  fi
else
  $B rm -f $UD/funeos/install-window.used
fi
UDBG=0
usbdebug && UDBG=1 && ADB=1
log "adb=$ADB rootfs=$RS"
gadget
[ $ADB = 0 ] || adbon
if [ $RS = 0 ] && installing; then
  TX=1
  case "$RES" in
    fail*)
      TX=0
      notdone
      ;;
    *) inst ;;
  esac
  installwait < /dev/null &
fi
while [ $RS = 0 ] && [ ! -e $UD/funeos/install-window ]; do
  log "no rootfs start and no install window, recovery menu"
  menu nostart
  settle
  [ -x $UD/rootfs/start ] && RS=1
done
[ $ADB = 1 ] || adboff
hibyslot
echo "$HS" > /tmp/funeos/m500hiby
log "slot $SUF, hiby's $HS"
if [ -e /sys/module/msm_poweroff/parameters/download_mode ]; then
  echo 0 > /sys/module/msm_poweroff/parameters/download_mode || log "download mode off fail"
else
  log "download mode switch missing"
fi
mods /m500w/audio.list
cnodes
while read S D T O; do
  [ -n "$S" ] || continue
  $B mkdir -p $D
  $B mount -t $T -o ${O:-ro} /dev/block/by-name/${S}_$HS $D || log "mount fail ${S}_$HS"
done < /m500w/mounts.list
$B mkdir -p /lib/firmware
for F in /vendor/firmware_mnt/image/*; do
  [ -e "$F" ] && $B ln -s "$F" "/lib/firmware/${F##*/}"
done
if [ -e /sys/kernel/boot_adsp/boot ]; then
  echo 1 > /sys/kernel/boot_adsp/boot || log "adsp boot fail"
else
  log "adsp loader missing"
fi
if [ $HOLD = 1 ]; then
  inst
  windowhold
fi
if [ $RS = 1 ]; then
  pdstart
  acdb
  gpu
  pdcheck
  $B mkdir -p $UD/rootfs/dev $UD/rootfs/proc $UD/rootfs/sys $UD/rootfs/tmp $UD/rootfs/data/funeos
  $B mount --bind /dev $UD/rootfs/dev
  $B mount --bind /dev/pts $UD/rootfs/dev/pts
  $B mount --bind /tmp $UD/rootfs/tmp
  $B mount --bind /proc $UD/rootfs/proc
  $B mount --bind /sys $UD/rootfs/sys
  $B mount --bind /sys/kernel/config $UD/rootfs/sys/kernel/config || log "usb setup not bound, no usb modes"
  [ -z "$AP" ] || $B mount --bind /dev/usb-ffs/adb $UD/rootfs/dev/usb-ffs/adb || log "adb function not bound"
  if [ -d $UD/funeos-wadb ] && trusted $UD/funeos-wadb; then
    $B mkdir -p $UD/rootfs/data/funeos-wadb
    $B mount --bind $UD/funeos-wadb $UD/rootfs/data/funeos-wadb
  fi
  $B mount --bind $UD/funeos $UD/rootfs/data/funeos
  $B chroot $UD/rootfs /start < /dev/null > $UD/rootfs.log 2>&1 &
  SP=$!
  log "rootfs start $SP"
  cpurest &
  if [ -n "$SUF" ] && [ "$HS" != "$SUF" ] && [ $TREE = 0 ] && [ ! -e $UD/funeos/hiby.tree ]; then
    log "slot mark skipped, the device tree is not hiby's current one"
  elif [ -n "$SUF" ]; then
    slotmark $SP $SUF &
  else
    log "slot mark skipped, no androidboot.slot_suffix in bootconfig"
  fi
fi
while true; do
  $B sleep 60
done
