here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is
D "for p in \$(pidof sleep); do ls -l /proc/\$p/cwd; done"
mark; menu_usb; since | grep -E "sd |toast|usb"
st
