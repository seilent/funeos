#!/usr/bin/env bash
set -uo pipefail
export LC_ALL=C

(($# == 1)) || { echo "usage: launchcheck.sh ROOT" >&2; exit 2; }
root=$1
bad=0
fail() {
    echo "launchcheck: $1" >&2
    bad=1
}

grep -qx '::sysinit:/etc/init.d/rcS' "$root/etc/inittab" 2> /dev/null ||
    fail "etc/inittab: no ::sysinit:/etc/init.d/rcS line"
while IFS= read -r l; do
    fail "etc/inittab:$l: names the launcher on the launch chain"
done < <(grep -nE 'funeos\.sh|usr/bin/funeos' "$root/etc/inittab" 2> /dev/null)
s92=$root/etc/init.d/S92_03_start_music_player
grep -qF '( setsid -- /usr/bin/funeos.sh' "$s92" 2> /dev/null ||
    fail "etc/init.d/S92_03_start_music_player: no ( setsid -- /usr/bin/funeos.sh on the launch chain"
while IFS= read -r f; do
    fail "${f#"$root"/}: a second S92 script on the launch chain"
done < <(find "$root/etc/init.d" -maxdepth 1 -name 'S92*' ! -name S92_03_start_music_player)

files=("$root/etc/inittab" "$root/usr/bin/funeos.sh")
[[ ! -f $root/etc/profile ]] || files+=("$root/etc/profile")
while IFS= read -r f; do
    files+=("$f")
done < <(find "$root/etc/init.d" -maxdepth 1 -type f | sort)
while IFS= read -r f; do
    files+=("$f")
done < <(grep -rIl . "$root/usr/libexec" 2> /dev/null | sort)
words='setpriv|su|runuser|sudo|setuidgid|chpst|capsh|unshare|ulimit|prlimit|sysctl|load_policy'
cmd="(^|[^[:alnum:]_./-])($words)([[:space:]]|\$|;|\\))"
other='chroot.*--userspec|start-stop-daemon.*[[:space:]](-c|--chuid)([[:space:]=]|$)|mount.*cgroup'
other+='|sched_rt_(runtime|period)_us'
for f in "${files[@]}"; do
    [[ -f $f ]] || continue
    while IFS= read -r l; do
        fail "${f#"$root"/}:${l%%:*}: ${l#*:} on the launch chain"
    done < <(grep -nE "$cmd|$other" "$f" | grep -vE '^[0-9]+:[[:space:]]*#')
done
[[ ! -e $root/etc/selinux ]] || fail "etc/selinux on the launch chain"
while IFS= read -r f; do
    fail "${f#"$root"/}: a SELinux policy on the launch chain"
done < <(find "$root" -xdev -name 'sepolicy*' 2> /dev/null)
exit "$bad"
