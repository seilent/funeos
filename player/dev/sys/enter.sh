here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
date -Is; mark; menu_usb; since | grep -E "sd |toast|usb"; st
