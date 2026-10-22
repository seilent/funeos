boardid='if grep -q "^lcd_lg35583 " /proc/modules; then echo r1; elif grep -q "^lcd_st7789_8080_8bit " /proc/modules; then echo v1; else b=$(cat /etc/funeos/board 2>/dev/null); echo "${b:-none}"; fi'
