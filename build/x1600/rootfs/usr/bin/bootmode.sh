#!/bin/sh

dev=/dev/mtd5
want=ota:kernel
[ "$1" = Recovery ] && want=ota:kernel2

put() {
    flash_erase $dev 0 1
    printf "%-256s" "$1" | nandwrite -s 0 -p $dev -
}

same() {
    [ "$(nanddump -q -s 0 -l 256 -a $dev | head -c 256 | md5sum)" = "$(printf "%-256s" "$1" | md5sum)" ]
}

same $want && exit 0
put $want
same $want && exit 0
echo "bootmode.sh: $dev does not read back $want, writing ota:kernel" >&2
put ota:kernel
same ota:kernel || echo "bootmode.sh: $dev does not read back ota:kernel" >&2
exit 1
