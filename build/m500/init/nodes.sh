B=/m500w/busybox
EMMC=4744000.sdhci
log() {
  echo "m500 $*" > /dev/kmsg
}
link() {
  [ "$($B readlink "$1")" = $T ] || $B ln -sf $T "$1"
}
node() {
  D=$1
  N=${D##*/}
  K=c
  case "$D" in
    /sys/class/block/*) K=b T=/dev/$N ;;
    /sys/class/input/event*) T=/dev/input/$N ;;
    /sys/class/drm/card0 | /sys/class/drm/renderD128) T=/dev/dri/$N ;;
    /sys/class/sound/controlC* | /sys/class/sound/pcmC* | /sys/class/sound/hwC* | /sys/class/sound/timer | \
      /sys/class/sound/seq) T=/dev/snd/$N ;;
    /sys/class/dma_heap/qcom,system-uncached | /sys/class/dma_heap/system) T=/dev/dma_heap/$N ;;
    /sys/class/misc/device-mapper) T=/dev/mapper/control ;;
    /sys/class/tty/ttyHS0 | /sys/class/bt-dev/btpower | /sys/class/misc/ashmem | /sys/class/misc/cpu_dma_latency | \
      /sys/class/audio-pkt/aud_pasthru_adsp | /sys/class/msm_audio_ion/msm_audio_ion | \
      /sys/class/msm_audio_ion_cma/msm_audio_ion_cma | /sys/class/kgsl/kgsl-3d0 | /sys/class/pmsg/pmsg0) T=/dev/$N ;;
    *) return ;;
  esac
  MM=
  [ ! -e $D/dev ] || read -r MM < $D/dev
  if [ -e $T ]; then
    set -- $($B ls -ln $T)
    [ "${5%,}:$6" = "$MM" ] && return
    $B rm -f $T
    [ $K = c ] || $B rm -f /dev/block/$N
  fi
  [ -n "$MM" ] || return
  [ -d ${T%/*} ] || $B mkdir -p ${T%/*}
  if [ $K = b ]; then
    link /dev/block/$N
    PN=$($B sed -n 's/^PARTNAME=//p' $D/uevent)
    case $(cd -P $D 2> /dev/null && pwd) in
      */$EMMC/*) ;;
      *) [ -n "$PN" ] && log "partition $N on another host, not linked"; PN= ;;
    esac
    case "$PN" in
      *[!A-Za-z0-9_.-]*) log "partition $N name not linked: $PN"; PN= ;;
    esac
    [ -z "$PN" ] || link "/dev/block/by-name/$PN"
  fi
  $B mknod -m 600 $T $K ${MM%:*} ${MM#*:} 2> /dev/null || [ -e $T ] || log "node $T not made"
}
nodes() {
  for C in /sys/class/block/* /sys/class/input/event* /sys/class/drm/card0 /sys/class/drm/renderD128 \
    /sys/class/sound/*; do
    node $C
  done
  cnodes
}
cnodes() {
  for C in /sys/class/tty/ttyHS0 /sys/class/bt-dev/* /sys/class/dma_heap/* /sys/class/misc/* /sys/class/audio-pkt/* \
    /sys/class/msm_audio_ion/* /sys/class/msm_audio_ion_cma/* /sys/class/kgsl/* /sys/class/pmsg/*; do
    node $C
  done
}
nodeevent() {
  umask 022
  [ "$ACTION $DEVTYPE" != "remove partition" ] || $B usleep 100000
  node /sys/class/$SUBSYSTEM/${DEVPATH##*/}
}
