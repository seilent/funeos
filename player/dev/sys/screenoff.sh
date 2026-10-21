here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is
lc() { D "grep lcdc-1 /proc/interrupts" | awk '{print $2}'; }
cpu() { D "cat /proc/\$(pidof funeos)/stat" | awk '{print $14 + $15}'; }
wake; sleep 2
a=$(cpu); sleep 60; b=$(cpu); echo "screen on idle: $((b - a)) ticks in 60 s"
l0=$(lc); sleep 5; l1=$(lc); echo "screen on lcdc-1 in 5 s: $((l1 - l0))"
inj keyhold 116 1000; sleep 3; echo "backlight $(lit)"
l0=$(lc); a=$(cpu); sleep 60; b=$(cpu); l1=$(lc); echo "screen off: $((b - a)) ticks in 60 s, lcdc-1 +$((l1 - l0))"
D "cat /tmp/funeos/funeos.hb"
inj key 116; sleep 2; echo "backlight $(lit)"; l0=$(lc); inj key 105; sleep 1; inj key 106; sleep 1; l1=$(lc); echo "after wake lcdc-1 +$((l1 - l0))"
D "grep -E 'audio|noaudio' /tmp/funeos/funeos.log | tail -2; getconf CLK_TCK 2>/dev/null"
