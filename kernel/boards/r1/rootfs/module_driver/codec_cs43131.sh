r=${FUNEOS_ROOT:-}
s=$r/tmp/funeos-kernel-state
f=$r/usr/data/funeos
p=$f/codecfail.pend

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
	echo "funeos-codec: $*" > "$r/dev/kmsg" 2> /dev/null
}

state() {
	{ grep -v '^codec ' "$s" 2> /dev/null; echo "codec $1"; } > "$s.codec" && mv -f "$s.codec" "$s"
}

fail() {
	n=$(($(num "$f/codecfail") + 1))
	save "$f/codecfail" $n
	rm -f "$p"
	sync
}

hung() {
	h=$f/hang.log
	[ -f "$h" ] || return 1
	sum=$(md5sum < "$h" 2> /dev/null | cut -d' ' -f1)
	[ -n "$sum" ] && [ "$sum" != "$(cat "$f/codechang.seen" 2> /dev/null)" ] || return 1
	for t in $(awk '$1 == "hang" && $2 == "task" && $5 == "D" {print $3}' "$h"); do
		grep -E "^hang stack $t .*(aic_|cs43131)" "$h" > /dev/null && return 0
	done
	return 1
}

open() {
	insmod codec_cs43131.ko cs43131_i2c_bus_num=3 cs43131_pwr_gpio=PB02 cs43131_pwr_en_level=1 \
		cs43131_rst_gpio=PB21 cs43131_rst_en_level=1 \
		cs43131_mute_gpio=-1 cs43131_mute_en_level=-1 \
		cs43131_po_sel_gpio=-1 cs43131_po_sel_en_level=-1
}

vendor() {
	insmod vendor/codec_cs43131.ko cs43131_i2c_bus_num=3 cs43131_pwr_gpio=PB02 cs43131_pwr_en_level=1 \
		cs43131_rst_gpio=PB21 cs43131_rst_en_level=1 \
		cs43131_mute_gpio=-1 cs43131_mute_en_level=-1 \
		cs43131_po_sel_gpio=-1 cs43131_po_sel_en_level=-1
}

boot() {
	if grep -qx 'data mounted' "$s" 2> /dev/null; then
		if [ -e "$p" ]; then
			fail
			kmsg "no clean close last boot, codecfail $n"
		fi
		if hung; then
			n=$(($(num "$f/codechang") + 1))
			save "$f/codechang" $n
			save "$f/codechang.seen" "$sum"
			kmsg "hang in codec or aic, codechang $n"
		fi
	fi
	if grep -qx 'vendor yes' "$s" 2> /dev/null || ! grep -qw aic_codec_ops_set "$r/proc/kallsyms" 2> /dev/null ||
		[ ! -e "$r/sys/module/soc_aic/parameters/linger" ]; then
		state vendor
	elif [ -e "$f/dev/nocodec" ]; then
		state nocodec
	elif ! grep -qx 'data mounted' "$s" 2> /dev/null; then
		state "failed data"
	elif [ "$(num "$f/codecfail")" -ge 2 ]; then
		state "failed $(num "$f/codecfail")"
	elif [ "$(num "$f/codechang")" -ge 2 ]; then
		state "hang $(num "$f/codechang")"
	elif ! { echo > "$p" && sync; } 2> /dev/null; then
		rm -f "$p" 2> /dev/null
		state "failed data"
	elif open; then
		state open
		return 0
	else
		fail
		kmsg "open codec load failed, vendor pair, codecfail $n"
		state "failed $n"
	fi
	vendor
}

case "$1" in
	fallback)
		fail
		kmsg "card missing, vendor pair, codecfail $n"
		state "failed $n"
		vendor
		;;
	*) boot ;;
esac
exit 0
