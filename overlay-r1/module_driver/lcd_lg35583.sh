r=${FUNEOS_ROOT:-}

insmod lcd_lg35583.ko gpio_lcd_power_en=-1 gpio_lcd_rst=PA31 gpio_spi_cs=PA30 gpio_spi_sck=PA00 gpio_spi_mosi=PA01 spi_bus_num=5 vcc_regulator_name=bldo1 vccio_regulator_name=bldo2
if [ ! -e "$r/sys/class/graphics/fb0" ] && [ -e "$r/sys/module/soc_fb/parameters/funeos" ]; then
	rmmod lcd_lg35583 2> /dev/null
	rmmod soc_fb &&
		insmod vendor/soc_fb.ko lcd_is_inited=0 frame_num=2 pan_display_sync=1 &&
		insmod lcd_lg35583.ko gpio_lcd_power_en=-1 gpio_lcd_rst=PA31 gpio_spi_cs=PA30 gpio_spi_sck=PA00 gpio_spi_mosi=PA01 spi_bus_num=5 vcc_regulator_name=bldo1 vccio_regulator_name=bldo2
fi
sleep 0.01
exit 0
