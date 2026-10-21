S=0123456789ABCDEF
D() { adb -s $S shell "$@" < /dev/null | tr -d '\r'; }
inj() { D "/data/funeos/fdin $*"; }
mark() { M=$(D "wc -l < /tmp/funeos/funeos.log"); }
since() { D "tail -n +$((M + 1)) /tmp/funeos/funeos.log"; }
lit() { D "cat /sys/class/backlight/pwm-backlight.0/brightness"; }
wake() { [ "$(lit)" = 0 ] && { inj key 116; sleep 1.5; }; true; }
menu_usb() { wake; inj keyhold 116 2100; sleep 1.5; for i in 1 2 3; do inj key 105; sleep 0.4; done; sleep 0.5; inj key 116; sleep 2; }
st() { D "echo lun=[\$(cat /sys/class/android_usb/android0/f_mass_storage/lun/file)] mnt=\$(grep -c ' /mnt/sd_0 ' /proc/mounts) dir=\$([ -d /mnt/sd_0 ] && echo 1 || echo 0) runs=\$(cat /data/funeos/runs) c=\$(cat /tmp/funeos/funeos.crashes 2>/dev/null) pid=\$(pidof funeos)"; }
gad() { G=$(readlink -f /dev/disk/by-id/usb-Linux_File-CD_Gadget_0123456789ABCDEF-0:0); [ -n "$G" ] && [ "$(lsblk -dno MODEL "$G" | xargs)" = "File-CD Gadget" ] || { echo "gadget not found or model mismatch: $G"; return 1; }; }
lock() {
    [ "$(D "mkdir /tmp/funeos-devlock 2>/dev/null && echo sys > /tmp/funeos-devlock/owner && echo ok")" = ok ] || {
        echo "device lock held by $(D "cat /tmp/funeos-devlock/owner")"
        exit 75
    }
    hup='p=$(pidof funeos); [ -n "$p" ] && grep -q "debug log" /proc/$p/exe && kill -HUP $p'
    D "touch /data/funeos/dev/log; $hup"
    trap 'D "rm -f /data/funeos/dev/log; $hup; rm -rf /tmp/funeos-devlock"' EXIT
}
lock
