#!/bin/sh

load() {
    local rc up x
    sh "$1"
    rc=$?
    read up x < /proc/uptime
    echo "$up $1 end $rc" >> "${FUNEOS_ROOT:-}/tmp/funeos-boot"
}

load utils.sh
load rmem_manager.sh
load soc_utils.sh
load soc_i2c.sh
load i2c_gpio_add.sh
load axp2101.sh
load cw2015.sh
load keyboard_gpio_add.sh
load soc_gpio.sh
load soc_pwm.sh
load pwm_backlight.sh
load soc_fb.sh
load soc_aic.sh
load soc_msc.sh
load soc_adc.sh
load sa_sound_switch.sh
load sa_sound_hbc3000.sh
load codec_cs43198_dual.sh
load cst8xx_touch.sh
load cywdhd.sh
load keyboard_adc.sh
load lcd_st7789_8080_8bit.sh
load leds_sgm31324_add.sh
load sa_config.sh
load sa_earpods_adc.sh
load sa_hgl_dma.sh
load sau.sh
load soc_efuse.sh
load tcs1421.sh
load x1600_tempotec_v1_sound_card.sh
