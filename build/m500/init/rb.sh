#!/m500w/busybox sh
c=/sys/bus/i2c/devices/2-004b/mp2731_charge_enable
l=/sys/class/power_supply/mp2731-charger/charge_control_limit
v=
[ ! -e $c ] || echo 1 > $c
[ ! -e $l ] || read -r v < $l
[ "$v" != 1000000 ] || echo 4000000 > $l
exec /usr/libexec/funeos-m500slot restart "${1:-bootloader}"
