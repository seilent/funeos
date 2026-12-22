v=1200000
bv=2800000
id=$("${FUNEOS_ROOT:-}/usr/bin/funeos-socid" 2> /dev/null)
case $id in
    0x4a00 | 0x4900)
        v=1800000
        bv=3000000
        ;;
    0x0a00) ;;
    *) echo "axp2101.sh: SoC id ${id:-unread}, DCDC4 $v" 2> /dev/null >> "${FUNEOS_ROOT:-}/dev/kmsg" ;;
esac
read up x < /proc/uptime
echo "$up socid ${id:-unread}" 2> /dev/null >> "${FUNEOS_ROOT:-}/tmp/funeos/funeos-boot"
insmod axp2101.ko i2c_bus_num=0 charge_voltage_limit=4400 charge_term_current=100 dcdc3_always_pwmmode=1 dcdc1=\"regulator_name=dcdc1 boot_on=enable work_voltage=3300000 suspend_volage=3300000\" dcdc2=\"regulator_name=dcdc2 boot_on=enable work_voltage=1100000 suspend_volage=1100000\" dcdc3=\"regulator_name=dcdc3 boot_on=enable work_voltage=1800000 suspend_volage=1800000\" dcdc4=\"regulator_name=dcdc4 boot_on=enable work_voltage=$v suspend_volage=$v\" rtcldo=\"regulator_name=RTCLDO boot_on=enable work_voltage=1800000 suspend_volage=1800000\" aldo1=\"regulator_name=aldo1 boot_on=disable work_voltage=3300000 suspend_volage=3300000\" aldo2=\"regulator_name=aldo2 boot_on=disable work_voltage=3300000 suspend_volage=3300000\" aldo3=\"regulator_name=aldo3 boot_on=enable work_voltage=1100000 suspend_volage=1100000\" aldo4=\"regulator_name=aldo4 boot_on=disable work_voltage=3300000 suspend_volage=3300000\" bldo1=\"regulator_name=bldo1 boot_on=disable work_voltage=$bv suspend_volage=$bv\" bldo2=\"regulator_name=bldo2 boot_on=disable work_voltage=$bv suspend_volage=$bv\" dldo1=\"regulator_name=dldo1 boot_on=disable work_voltage=3300000 suspend_volage=3300000\" dldo2=\"regulator_name=dldo2 boot_on=disable work_voltage=1250000 suspend_volage=1250000\" pmu_int_gpio=PB23
