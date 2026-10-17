if grep -qx 'vendor yes' /tmp/funeos-kernel-state 2> /dev/null; then
	insmod vendor/soc_fb.ko lcd_is_inited=0 frame_num=2 pan_display_sync=1
else
	insmod soc_fb.ko lcd_is_inited=0 frame_num=2 pan_display_sync=1 ||
		insmod vendor/soc_fb.ko lcd_is_inited=0 frame_num=2 pan_display_sync=1
fi
exit 0
