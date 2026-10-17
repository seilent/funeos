r=${FUNEOS_ROOT:-}

insmod lcd_st7789_8080_8bit.ko gpio_lcd_power_en=-1 gpio_lcd_rst=PB05 gpio_lcd_cs=PB04 gpio_lcd_rd=PA24 lcd_regulator_name="bldo1" lcd_regulator_name1="bldo2"
if [ ! -e "$r/sys/class/graphics/fb0" ] && [ -e "$r/sys/module/soc_fb/parameters/band" ]; then
	rmmod lcd_st7789_8080_8bit 2> /dev/null
	rmmod soc_fb &&
		insmod vendor/soc_fb.ko lcd_is_inited=0 frame_num=2 pan_display_sync=1 &&
		insmod lcd_st7789_8080_8bit.ko gpio_lcd_power_en=-1 gpio_lcd_rst=PB05 gpio_lcd_cs=PB04 gpio_lcd_rd=PA24 lcd_regulator_name="bldo1" lcd_regulator_name1="bldo2"
fi
exit 0
