r=${FUNEOS_ROOT:-}

card() {
	i=0
	while [ $i -lt 50 ]; do
		for c in "$r"/sys/class/sound/card*/id; do
			[ "$(cat "$c" 2> /dev/null)" = hibysoundcard ] && return 0
		done
		sleep 0.1
		i=$((i + 1))
	done
	return 1
}

if grep -qx 'codec open' "$r/tmp/funeos-kernel-state" 2> /dev/null; then
	insmod x1600_hiby_r1_sound_card.ko
	if ! card; then
		rmmod x1600_hiby_r1_sound_card
		rmmod codec_cs43131
		sh codec_cs43131.sh fallback
		insmod vendor/x1600_hiby_r1_sound_card.ko
	fi
else
	insmod vendor/x1600_hiby_r1_sound_card.ko
fi
exit 0
