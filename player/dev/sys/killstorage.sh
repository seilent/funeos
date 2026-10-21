here=$(cd "$(dirname "$0")" && pwd)
. "$here/lib.sh"
set -u; T=$here/../../out/tmp; mkdir -p $T
date -Is
D "/usr/bin/funeos.sh restart"; sleep 6
st; D "grep 'sd start' /tmp/funeos/funeos.log | tail -1"
gad || exit 1
P=/mnt/funeos-gadget
sudo -n mkdir -p $P && sudo -n mount -o uid=$(id -u),gid=$(id -g) ${G}1 $P || exit 1
grep " $P " /proc/mounts
rm -rf $P/storagetest; mkdir -p $P/storagetest
for i in $(seq 1 10); do head -c 1048576 /dev/urandom > $P/storagetest/a$i.bin; done; sync
old=$(D "pidof funeos"); echo "kill -9 $old"
D "kill -9 $old"
for i in $(seq 1 20); do sleep 1; new=$(D "pidof funeos"); [ -n "$new" ] && [ "$new" != "$old" ] && break; done
sleep 4; echo "new pid $new"; st; D "grep 'sd start' /tmp/funeos/funeos.log | tail -1"
for i in $(seq 1 10); do head -c 1048576 /dev/urandom > $P/storagetest/b$i.bin; done
rm $P/storagetest/a3.bin; sync
(cd $P/storagetest && md5sum * | sort -k2) > $T/storage-host.md5; wc -l < $T/storage-host.md5
sudo -n umount $P && sudo -n fsck.fat -n ${G}1; echo fsck rc $?
mark; sudo -n eject $G; echo eject rc $?
sleep 8; since | grep -E "sd |eject|scan"; st
D "cd /mnt/sd_0/storagetest && md5sum * | sort -k2" > $T/storage-dev.md5
diff $T/storage-host.md5 $T/storage-dev.md5 && echo "md5 lists match: $(wc -l < $T/storage-dev.md5) files"
