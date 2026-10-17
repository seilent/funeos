d=.
grep -qx 'vendor yes' /tmp/funeos-kernel-state 2> /dev/null && d=vendor
insmod $d/x1600_tempotec_v1_sound_card.ko
