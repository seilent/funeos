insmod aic8800_bsp.ko \
	wlan_mmc_num=0 \
	gpio_wlan_reg_on=PA19 \
	sdio_clock=40000000 || exit 1
insmod aic8800_btlpm.ko
