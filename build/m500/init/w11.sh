#!/m500w/busybox sh
B=/m500w/busybox
P=/system/etc/ramdisk/build.prop
L=/m500.log
G=/sys/kernel/config/usb_gadget/m500
$B mount -t proc proc /proc
$B mount -t sysfs sys /sys
$B mknod /dev/null c 1 3
$B mknod /dev/zero c 1 5
$B mknod /dev/kmsg c 1 11
$B mknod /dev/console c 5 1
$B mknod /dev/tty c 5 0
$B mknod /dev/ptmx c 5 2
$B mknod /dev/urandom c 1 9
$B chmod 666 /dev/null /dev/zero /dev/tty /dev/ptmx /dev/urandom
exec >> $L 2>&1
echo 1 > /proc/sys/kernel/sysrq
( $B sleep 3600; /m500w/rb bootloader; $B sleep 5; echo b > /proc/sysrq-trigger ) &
WD=$!
echo $WD > /wd.pid
log() {
  read U I < /proc/uptime
  echo "$U $*"
  echo "m500 $*" > /dev/kmsg
}
modargs() {
  case "$1" in
    msm_drm.ko) echo "dsi_display0=qcom,mdss_dsi_boe499_720p_video" ;;
  esac
}
log w5 start
$B mkdir -p /dev/pts /dev/usb-ffs/adb /bin /system/bin
$B mount -t devpts devpts /dev/pts
$B mount -t configfs none /sys/kernel/config
$B --install -s /bin
$B ln -s $B /system/bin/sh
PATH=/bin:/m500w
export PATH
$B mkdir /m500.ld
for PASS in 1 2 3 4 5 6; do
  while read M; do
    [ -e /m500.ld/$M ] && continue
    if $B insmod /lib/modules/$M $(modargs $M) 2> /m500.err; then
      : > /m500.ld/$M
    fi
  done < /lib/modules/modules.load.recovery
done
F=
NF=
NL=
while read M; do
  if [ -e /m500.ld/$M ]; then
    NL=${NL}x
  else
    NF=${NF}x
    case "$F" in
      xxxxxxxxxxxx) ;;
      *)
        F=${F}x
        $B insmod /lib/modules/$M $(modargs $M) 2> /m500.err
        read ER < /m500.err
        log "fail $M $ER"
        ;;
    esac
  fi
done < /lib/modules/modules.load.recovery
log "modules done loaded=${#NL} fails=${#NF}"
$B mount -t debugfs none /sys/kernel/debug
UD=
for I in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30; do
  for U in /sys/class/udc/*; do
    [ -e "$U" ] && UD=${U##*/}
  done
  [ -n "$UD" ] && break
  $B sleep 1
done
log "udc=$UD"
if [ -z "$UD" ]; then
  $B cat /sys/kernel/debug/devices_deferred 2> /dev/null | $B head -n 14 > /m500.df
  while read DL; do
    log "df $DL"
  done < /m500.df
  $B ls -l /sys/bus/platform/devices/4e00000.dwc3/driver /sys/bus/platform/devices/4e00000.ssusb/driver 2> /m500.err | $B head -n 4 > /m500.dr
  while read DL; do
    log "dr $DL"
  done < /m500.dr
  $B dmesg | $B grep -i -E "dwc3|4e00000|usb" | $B tail -n 10 | $B head -c 1200 > /m500.dm
  while read DL; do
    log "dm $DL"
  done < /m500.dm
fi
for U in /sys/class/typec/* /sys/class/usb_role/*; do
  [ -e "$U" ] && log "link ${U#/sys/class/}"
done
$B mkdir $G
echo 0x18d1 > $G/idVendor
echo 0xd002 > $G/idProduct
$B mkdir -p $G/strings/0x409 $G/configs/c.1/strings/0x409 $G/functions/ffs.adb
echo fune > $G/strings/0x409/manufacturer
echo "fune m500 own init" > $G/strings/0x409/product
echo m500init > $G/strings/0x409/serialnumber
echo adb > $G/configs/c.1/strings/0x409/configuration
$B ln -s $G/functions/ffs.adb $G/configs/c.1/ffs.adb
$B mount -t functionfs adb /dev/usb-ffs/adb
/m500w/adbd < /dev/null > /dev/null 2>&1 &
AP=$!
$B sleep 1
OK=0
if [ -n "$UD" ]; then
  echo $UD > $G/UDC
  log "bound $UD"
  for I in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31 32 33 34 35 36 37 38 39 40; do
    read ST < /sys/class/udc/$UD/state
    if [ "$ST" = configured ]; then
      OK=1
      break
    fi
    $B sleep 1
  done
  log "udc state=$ST"
fi
if [ "$OK" = 1 ]; then
  log "own init stays: adb configured"
  $B mkdir -p /dev/block/by-name /sys/fs/pstore
  $B mount -t pstore pstore /sys/fs/pstore
  if $B insmod /m500w/gt9xx.ko 2> /m500.err; then
    log "gt9xx loaded"
  else
    read ER < /m500.err
    log "gt9xx fail $ER"
  fi
  UDM=0
  while true; do
    read UT I < /proc/uptime
    TZ=
    for T in /sys/class/thermal/thermal_zone*/temp; do
      read TV < $T 2> /dev/null
      TZ="$TZ $TV"
    done
    echo "m500 hb $UT t$TZ" > /dev/kmsg
    for D in /sys/class/block/*; do
      N=${D##*/}
      [ -e /dev/$N ] && continue
      [ -e $D/dev ] || continue
      read MM < $D/dev
      $B mknod /dev/$N b ${MM%:*} ${MM#*:}
      $B ln -s /dev/$N /dev/block/$N
      PN=$($B sed -n 's/^PARTNAME=//p' $D/uevent)
      [ -n "$PN" ] && $B ln -s /dev/$N /dev/block/by-name/$PN
    done
    $B mkdir -p /dev/input /dev/dri
    for D in /sys/class/input/event* /sys/class/drm/card0 /sys/class/drm/renderD128; do
      [ -e $D/dev ] || continue
      N=${D##*/}
      case "$N" in
        event*) T=/dev/input/$N ;;
        *) T=/dev/dri/$N ;;
      esac
      [ -e $T ] && continue
      read MM < $D/dev
      $B mknod $T c ${MM%:*} ${MM#*:}
    done
    if [ "$UDM" = 0 ] && [ -e /dev/block/by-name/userdata ]; then
      UDM=1
      $B mkdir -p /mnt/ud
      if $B mount -t ext4 /dev/block/by-name/userdata /mnt/ud; then
        log "userdata mounted"
        if [ -x /mnt/ud/rootfs/start ]; then
          $B mkdir -p /mnt/ud/rootfs/dev /mnt/ud/rootfs/proc /mnt/ud/rootfs/sys
          $B mount --bind /dev /mnt/ud/rootfs/dev
          $B mount --bind /proc /mnt/ud/rootfs/proc
          $B mount --bind /sys /mnt/ud/rootfs/sys
          $B chroot /mnt/ud/rootfs /start < /dev/null > /mnt/ud/rootfs.log 2>&1 &
          log "rootfs start $!"
        fi
      else
        log "userdata mount fail"
      fi
    fi
    : > /m500.bat
    for PS in /sys/class/power_supply/*; do
      PN=${PS##*/}
      read CAP < $PS/capacity 2> /dev/null
      read STA < $PS/status 2> /dev/null
      echo "$PN cap=$CAP status=$STA" >> /m500.bat
    done
    $B sleep 5
  done
fi
log "fallback to stock init"
echo "" > $G/UDC
$B kill $AP
$B rm $G/configs/c.1/ffs.adb
$B rmdir $G/configs/c.1/strings/0x409 $G/configs/c.1 $G/functions/ffs.adb $G/strings/0x409 $G
$B umount /dev/usb-ffs/adb
$B umount /dev/pts
$B umount /sys/kernel/config
$B kill $WD
echo "" >> $P
C=
while read LN; do
  C=${C}x
  echo "ro.m500.w5.$C=$LN" >> $P
done < $L
$B rm -rf /bin /system/bin/sh
$B umount /sys/kernel/debug
$B umount /sys
$B umount /proc
exec /init.real "$@"
