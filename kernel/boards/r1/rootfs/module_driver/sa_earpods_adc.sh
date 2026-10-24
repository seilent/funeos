r=${FUNEOS_ROOT:-}
s=$r/tmp/funeos-kernel-state
f=$r/usr/data/funeos
p=$f/remotefail.pend

num() {
	v=$(cat "$1" 2> /dev/null)
	case "$v" in
		'' | *[!0-9]*) echo 0 ;;
		*) echo "$v" ;;
	esac
}

save() {
	echo "$2" > "$1.tmp" && mv -f "$1.tmp" "$1" && sync
}

kmsg() {
	echo "funeos-remote: $*" >> "$r/dev/kmsg" 2> /dev/null
}

state() {
	{ grep -v '^remote ' "$s" 2> /dev/null; echo "remote $1"; } > "$s.remote" && mv -f "$s.remote" "$s"
}

fail() {
	n=$(($(num "$f/remotefail") + 1))
	save "$f/remotefail" $n
	rm -f "$p"
	sync
}

open() {
	insmod sa_earpods_adc.ko \
		sea_adc_channel=2 \
		sea_sdev_name=headset \
		sea_pwr_name=aldo4 \
		sea_play_pause_min=0 sea_play_pause_max=10 \
		sea_volume_up_min=50 sea_volume_up_max=250 \
		sea_volume_down_min=350 sea_volume_down_max=550 \
		sea_poll_ms=10 \
		sea_play_pause_press_hold_ms=500 sea_play_pause_press_hold_repeat_ms=200 \
		sea_play_pause_release_reset_ms=500 "$@"
}

vendor() {
	insmod vendor/sa_earpods_adc.ko \
		sea_adc_channel=2 \
		sea_sdev_name=headset \
		sea_pwr_name=aldo4 \
		sea_play_pause_min=0 sea_play_pause_max=10 \
		sea_volume_up_min=50 sea_volume_up_max=250 \
		sea_volume_down_min=350 sea_volume_down_max=550 \
		sea_poll_ms=10 \
		sea_play_pause_press_hold_ms=500 sea_play_pause_press_hold_repeat_ms=200 \
		sea_play_pause_release_reset_ms=500
}

off() {
	echo off > "$r/sys/devices/platform/earpods_adc/earpods_adc/earpods_adc_sw" 2> /dev/null
	v=none
	for d in "$r"/sys/class/regulator/*; do
		[ "$(cat "$d/name" 2> /dev/null)" = aldo4 ] || continue
		v=$(cat "$d/state" 2> /dev/null)
		break
	done
	if [ "$v" = disabled ]; then
		kmsg "vendor, bias off ($v)"
	else
		kmsg "vendor, bias on (${v:-none})"
	fi
}

boot() {
	if grep -qx 'data mounted' "$s" 2> /dev/null && [ -e "$p" ]; then
		fail
		kmsg "no clean start last boot, remotefail $n"
	fi
	if grep -qx 'vendor yes' "$s" 2> /dev/null; then
		state vendor
	elif [ -e "$f/dev/noremote" ]; then
		state noremote
		vendor
		return 0
	elif ! grep -qx 'data mounted' "$s" 2> /dev/null; then
		state "failed data"
	elif [ "$(num "$f/remotefail")" -ge 2 ]; then
		state "failed $(num "$f/remotefail")"
	elif [ "$(num "$f/remotehang")" -ge 2 ]; then
		state "hang $(num "$f/remotehang")"
	elif ! { echo > "$p" && sync; } 2> /dev/null; then
		rm -f "$p" 2> /dev/null
		state "failed data"
	elif [ -e "$f/dev/remotefailtest" ] && open sea_pwr_name=none; then
		kmsg "failtest loaded"
		state open
		return 0
	elif [ -e "$f/dev/remotefailtest" ]; then
		fail
		kmsg "failed load"
		state failtest
	elif ! open; then
		fail
		kmsg "failed load"
		state "failed load"
	elif [ ! -e "$r/sys/bus/platform/drivers/earpods_adc/earpods_adc" ]; then
		rmmod sa_earpods_adc
		fail
		kmsg "unbound, remotefail $n"
		state "failed unbound"
	else
		state open
		return 0
	fi
	vendor
	off
}

boot
exit 0
