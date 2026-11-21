#!/usr/bin/env bash
set -uo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
t=$(mktemp -d "${TMPDIR:-/tmp}/rootset-neg.XXXXXX")
trap 'rm -rf "${t:?}"' EXIT
n=$t/root
pass=0 fail=0

elf() {
    python3 - "$@" <<'EOF'
import struct, sys
path, cls, machine, flags, kind, *applets = sys.argv[1:]
cls, machine, flags = int(cls), int(machine), int(flags, 0)
ident = b"\x7fELF" + bytes([cls, 1, 1]) + bytes(9)
types = [1, 3] if kind == "dynamic" else [1]
if cls == 1:
    head = struct.pack("<16sHHIIIIIHHHHHH", ident, 2, machine, 1, 0, 52, 0, flags, 52, 32, len(types), 40, 0, 0)
    ph = b"".join(struct.pack("<8I", p, 0, 0, 0, 0, 0, 5, 4) for p in types)
else:
    head = struct.pack("<16sHHIQQQIHHHHHH", ident, 2, machine, 1, 0, 64, 0, flags, 64, 56, len(types), 64, 0, 0)
    ph = b"".join(struct.pack("<IIQQQQQQ", p, 5, 0, 0, 0, 0, 0, 8) for p in types)
table = b"\0".join(a.encode() for a in sorted(set(applets) | {"[", "[["})) + b"\0\0" if applets else b""
with open(path, "wb") as f:
    f.write(head + ph + table)
EOF
    chmod 755 "$1"
}

roots() {
    python3 - "$repo/build/lib/rootset.py" "$1" <<'EOF'
import ast, sys
name = {"a105": "A105_ROOTS"}[sys.argv[2]]
for a in ast.parse(open(sys.argv[1]).read()).body:
    if isinstance(a, ast.Assign) and getattr(a.targets[0], "id", "") == name:
        print("\n".join(ast.literal_eval(a.value)))
EOF
}

up() {
    local p=$1
    echo "$p" | sed 's|[^/]*/|../|g; s|[^/]*$||'
}

script() {
    mkdir -p "$(dirname "$n/$1")"
    printf '#!/bin/sh\n%s\nexit 0\n' "$2" > "$n/$1"
    chmod 755 "$n/$1"
}

base() {
    local b=$1 r=$t/base-$1 p id web cls=2 mach=183 flags=0
    local -a all applets=(init linuxrc sh timeout mount cat)
    mapfile -t all < <(roots "$b")
    for p in "${all[@]}"; do
        applets+=("${p##*/}")
    done
    rm -rf "${r:?}"
    mkdir -p "$r/bin"
    n=$r
    elf "$r/bin/busybox" "$cls" "$mach" "$flags" static "${applets[@]}"
    for p in "${all[@]}" bin/timeout bin/mount bin/cat; do
        [[ ! -e $r/$p && ! -L $r/$p ]] || continue
        case $p in
            etc/init.d/* | *.sh | usr/bin/adbon) script "$p" ":" ;;
            *)
                mkdir -p "$(dirname "$r/$p")"
                ln -s "$(up "$p")bin/busybox" "$r/$p"
                ;;
        esac
    done
    script etc/init.d/rcS 'f() {
    :
}
trap f EXIT
trap '"'exit 1'"' TERM
timeout -t 5 true
timeout 5 true
timeout -s KILL 5 cat /proc/cmdline
for s in /etc/init.d/S[0-9]*; do
    "$s" start
done
ls "$r"/etc/init.d/S[0-9]* > /dev/null'
    mkdir -p "$r/etc/funeos"
    printf '::sysinit:/etc/init.d/rcS\n::shutdown:/etc/init.d/rcK\n' > "$r/etc/inittab"
    echo "$b" > "$r/etc/funeos/board"
    id=$(sed -n 's/^constexpr int kMtpId = \([0-9]*\);$/\1/p' "$repo/player/board/$b.h")
    web=$(sed -n 's/^constexpr int kWebId = \([0-9]*\);$/\1/p' "$repo/player/board/$b.h")
    printf 'root:x:0:0:root:/root:/bin/sh\nmtp:x:%s:%s:mtp:/:/bin/false\nweb:x:%s:%s:web:/:/bin/false\n' \
        "$id" "$id" "$web" "$web" > "$r/etc/passwd"
    printf 'root:x:0:\nmtp:x:%s:\nweb:x:%s:\n' "$id" "$web" > "$r/etc/group"
    printf 'root:*:0:0:99999:7:::\nmtp:*:0:0:99999:7:::\nweb:*:0:0:99999:7:::\n' > "$r/etc/shadow"
    echo other=stock > "$r/etc/funeos/ab.conf"
    echo 0 > "$r/etc/funeos/testkey"
    mkdir -p "$r"/{dev,proc,sys,tmp,run,data,vendor,mnt/sd_0,root}
}

stockset() {
    local s=$t/stock o=$t/copy/build/negs/rootfs m
    rm -rf "${s:?}" "${t:?}/img" "${t:?}/out" "${t:?}/copy"
    mkdir -p "$s/etc/init.d" "$s/sbin" "$s/usr/bin" "$s/module_driver" "$t/out" "$t/copy/build/lib" "$o/etc/funeos" \
        "$t/copy/player/board"
    cp "$repo/build/lib/rootset.py" "$repo/build/lib/svc.txt" "$t/copy/build/lib/"
    cp "$repo/player/board/boards.txt" "$t/copy/player/board/"
    echo "name=negs out=negs" >> "$t/copy/player/board/boards.txt"
    cp "$repo/build/lib/trait.sh" "$t/copy/build/lib/"
    mkdir -p "$t/po/negs"
    printf 'kRescue=0\nkLateStage=0\nkHasWifi=0\nkBtCleared=0\nkCompanionCleared=0\n' > "$t/po/negs/board.facts"
    printf 'rootset_roots usr/bin/stocktool usr/bin/amixer\nrootset_replaced usr/bin/amixer\nrootset_dirs module_driver\noverlay negs build/negs/rootfs\n' > \
        "$t/copy/build/negs/image.conf"
    echo 'stock tool' > "$s/usr/bin/stocktool"
    echo 'stock amixer, runs /usr/bin/gonetool' > "$s/usr/bin/amixer"
    echo gone > "$s/usr/bin/gonetool"
    for m in kept gone; do
        echo "insmod $m.ko" > "$s/module_driver/$m.sh"
        echo "$m module" > "$s/module_driver/$m.ko"
    done
    echo 'boot kept.sh' > "$o/etc/funeos/modules.order"
    cp -a "$s" "$t/img"
    printf '#!/bin/sh\n' > "$t/img/usr/bin/funeos-fbmsg"
    chmod 755 "$t/img/usr/bin/funeos-fbmsg"
    rm "$t/img/usr/bin/gonetool" "$t/img/module_driver/gone.sh" "$t/img/module_driver/gone.ko"
    echo 'our amixer, names /usr/bin/gonetool' > "$t/img/usr/bin/amixer"
    mkdir -p "$t/img/etc/funeos" && cp "$o/etc/funeos/modules.order" "$t/img/etc/funeos/"
    printf './usr/bin/gonetool f\n./module_driver/gone.ko f\n./module_driver/gone.sh f\n' > "$t/deleted"
    printf './usr/bin/amixer f 775 build\n./etc/funeos/modules.order f 664 negs\n' > "$t/manifest"
}

stockcheck() {
    local d l
    for d in stock:orig img:negs; do
        l=$t/out/${d#*:}
        (cd "$t/${d%%:*}" && find . -printf '%p\t%y\t%m\t%U\t%G\t%s\t%n\t%l\n' | LC_ALL=C sort) > "$l.list"
        (cd "$t/${d%%:*}" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) > "$l.sha"
    done
    FUNEOS_PLAYER_OUT=$t/po python3 "$t/copy/build/lib/rootset.py" "$t/stock" "$t/out" negs "$t/deleted" "$t/manifest" \
        --image "$t/img" 2>&1
}

facts() {
    mkdir -p "$t/po/$1"
    sed -n 's/^constexpr bool \(kRescue\|kLateStage\|kHasWifi\|kBtCleared\|kCompanionCleared\) = \(true\|false\);$/\1=\2/p' \
        "$repo/player/board/$1.h" | sed 's/=true$/=1/; s/=false$/=0/' > "$t/po/$1/board.facts"
}

check() {
    if [[ -n ${stock:-} ]]; then
        stockcheck
        return
    fi
    (cd "$n" && find . -mindepth 1 | LC_ALL=C sort | sed 's/$/ f/') > "$t/files"
    [[ -z ${drop:-} ]] || sed -i "\\|^\\./$drop f\$|d" "$t/files"
    FUNEOS_PLAYER_OUT=$t/po python3 "${rs:-$repo/build/lib/rootset.py}" "$n" - "$board" - "$t/files" 2>&1
}

run() {
    local what=$1 want=$2 out rc=0
    out=$(check) || rc=$?
    if ((rc == 1)) && [[ $out == *"$want"* ]]; then
        echo "PASS $board $what: $(grep -m1 -F -- "$want" <<< "$out" | sed 's/^ *//')"
        pass=$((pass + 1))
    else
        echo "FAIL $board $what: rc $rc, want $want"
        tail -5 <<< "$out"
        fail=$((fail + 1))
    fi
    drop=
}

ok() {
    local what=$1 out rc=0
    out=$(check) || rc=$?
    if ((rc == 0)); then
        echo "PASS $board $what: rc 0"
        pass=$((pass + 1))
    else
        echo "FAIL $board $what: rc $rc"
        tail -5 <<< "$out"
        fail=$((fail + 1))
    fi
}

fresh() {
    n=$t/root
    rm -rf "${n:?}"
    cp -a "$t/base-$board" "$n"
}

base a105
facts a105

board=a105
fresh
ok "untouched"
fresh
sed -i 's/^kLateStage=0$/kLateStage=1/' "$t/po/a105/board.facts"
run "a trait whose helper the image lacks" "usr/libexec/funeos-late: missing (kLateStage is 1)"
facts a105
fresh
rm "$n/usr/libexec/funeos-wifi/funeos-wifi"
echo x > "$n/usr/libexec/funeos-wifi/funeos-wifi"
run "a trait helper not executable" "usr/libexec/funeos-wifi/funeos-wifi: not an executable file (kHasWifi is 1)"
fresh
rm "$n/usr/bin/funeos-fbmsg"
run "the dead end message tool missing" "usr/bin/funeos-fbmsg: missing (the launcher draws its dead ends with it)"
fresh
sed -i '/^kRescue=/d' "$t/po/a105/board.facts"
run "a trait not in the board facts" "rootset: a105: kRescue not read: trait.sh: no kRescue in $t/po/a105/board.facts"
facts a105
fresh
elf "$n/usr/bin/funeos.new" 2 62 0 static
mv "$n/usr/bin/funeos.new" "$n/usr/bin/funeos"
run "an x86-64 ELF" "usr/bin/funeos: not aarch64"
fresh
elf "$n/usr/bin/funeos.new" 2 183 0 dynamic
mv "$n/usr/bin/funeos.new" "$n/usr/bin/funeos"
run "a dynamic ELF" "usr/bin/funeos: dynamic"
fresh
script etc/init.d/S50t '/usr/bin/gone1 -x'
run "an absolute tool missing" "etc/init.d/S50t: names /usr/bin/gone1, not in the image"
fresh
script etc/init.d/S50t 'gone2 -x'
run "a bare tool missing" "etc/init.d/S50t: runs gone2, not in the image"
fresh
script etc/init.d/S50t '[ -e "$r/etc/funeos/gone3" ] || exit 0'
run "a \$r/ path missing" "etc/init.d/S50t: names /etc/funeos/gone3, not in the image"
fresh
script etc/init.d/S50t 'cat "${r}/etc/funeos/gone4"'
run "a \${r}/ path missing" "etc/init.d/S50t: names /etc/funeos/gone4, not in the image"
fresh
script etc/init.d/S50t '"$r"/usr/bin/gone5'
run "a \"\$r\"/ path missing" "etc/init.d/S50t: names /usr/bin/gone5, not in the image"
fresh
echo '::once:/usr/bin/gone6' >> "$n/etc/inittab"
run "an inittab tool missing by path" "etc/inittab: names /usr/bin/gone6, not in the image"
fresh
echo '::respawn:-gone7 -l' >> "$n/etc/inittab"
run "an inittab tool missing by name" "etc/inittab: runs gone7, not in the image"
fresh
sed -i 's/sysinit/sysinti/' "$n/etc/inittab"
run "an inittab action typo" "etc/inittab: ::sysinti:/etc/init.d/rcS: not id:runlevels:action:process"
fresh
sed -i 's/sysinit/sysinti/' "$n/etc/inittab"
run "an inittab action typo leaves no sysinit" "etc/inittab: no sysinit line"
fresh
sed -i '/sysinit/d' "$n/etc/inittab"
run "an inittab without sysinit" "etc/inittab: no sysinit line"
fresh
echo '::once' >> "$n/etc/inittab"
run "an inittab line with three fields" "etc/inittab: ::once: not id:runlevels:action:process"
fresh
echo '::once:' >> "$n/etc/inittab"
run "an inittab line with no process" "etc/inittab: ::once:: not id:runlevels:action:process"
fresh
rmdir "$n/mnt/sd_0"
run "a skeleton dir missing" "mnt/sd_0: not a directory"
fresh
elf "$n/usr/bin/funeos.new" 2 183 0 static
mv "$n/usr/bin/funeos.new" "$n/usr/bin/funeos"
rm "$n/init"
ln -s usr/bin/funeos "$n/init"
run "init not busybox" "init: not a busybox that lists init"
fresh
elf "$n/bin/busybox" 2 183 0 static sh mount cat timeout funeos
run "a busybox without the init applet" "init: not a busybox that lists init"
fresh
ln -s ../../bin/busybox "$n/usr/bin/frob"
run "a busybox link to an applet the binary lacks" "usr/bin/frob: link to busybox /bin/busybox, which has no frob applet"
fresh
script etc/init.d/S50t '. /etc/funeos/gone8.sh'
run ". of a missing file" "etc/init.d/S50t: names /etc/funeos/gone8.sh, not in the image"
fresh
script etc/init.d/S50t '. /etc/funeos/lib.sh'
printf 'gone9\n' > "$n/etc/funeos/lib.sh"
run ". of a file that runs a missing tool" "etc/funeos/lib.sh: runs gone9, not in the image"
fresh
script usr/libexec/lib2.sh 'libf() {
    :
}'
script usr/bin/funeos.sh '. "$r/usr/libexec/lib2.sh"
libf'
ok "a function from a \$r/ sourced file"
fresh
script usr/bin/funeos.sh '. "$r/usr/libexec/gone15.sh"'
run "a \$r/ sourced file missing" "usr/bin/funeos.sh: names /usr/libexec/gone15.sh, not in the image"
fresh
script etc/init.d/S50t 'cd /
sh "$x" word16'
ok "cd / then sh with a dynamic script word"
fresh
script etc/init.d/S50t 'sh -c "$x" arg17'
ok "sh -c with a dynamic string"
fresh
script etc/init.d/S50t "sh -c 'gone10 -x'"
run "sh -c with a missing tool" "etc/init.d/S50t: runs gone10, not in the image"
fresh
script etc/init.d/S50t "trap 'gone11' EXIT"
run "a trap string with a missing tool" "etc/init.d/S50t: runs gone11, not in the image"
fresh
script etc/init.d/S50t 'eval gone12 -x'
run "an eval string with a missing tool" "etc/init.d/S50t: runs gone12, not in the image"
fresh
script etc/init.d/S50t 'timeout -t 5 gone13'
run "timeout -t with a missing tool" "etc/init.d/S50t: runs gone13, not in the image"
fresh
script etc/init.d/S50t 'timeout 5 gone14'
run "timeout with a missing tool" "etc/init.d/S50t: runs gone14, not in the image"
fresh
script etc/init.d/S50t 'env A=1 true'
run "a missing wrapper" "etc/init.d/S50t: runs env, not in the image"
fresh
script etc/init.d/S50t 'mount -a'
run "mount -a without fstab" "etc/init.d/S50t (mount -a): names /etc/fstab, not in the image"
fresh
ln -s /usr/../../etc/passwd "$n/bin/lnk"
ok "an absolute link with .. above the root stays in the image"
fresh
ln -s /usr/../../../../../../../../../../../../etc/hostname "$n/bin/lnk"
run "an absolute link with .. that only the host resolves" "bin/lnk: link to /usr/../../../../../../../../../../../../etc/hostname leads nowhere"
fresh
ln -s ../../../../../../../../../../../../etc/hostname "$n/bin/lnk"
run "a relative link above the root" "bin/lnk: link to ../../../../../../../../../../../../etc/hostname leads nowhere"
fresh
script etc/init.d/S50t '/usr/../../../../../../../../../../../../etc/hostname -c :'
run "an absolute tool with .. that only the host resolves" "etc/init.d/S50t: names /etc/hostname, not in the image"
fresh
echo 'daemon:x:1:1:daemon:/:/bin/false' >> "$n/etc/passwd"
run "an extra account" "etc/passwd: daemon not root or an id from player/board/a105.h"
fresh
sed -i '/^mtp/d' "$n/etc/shadow"
run "an account with no shadow entry" "etc/shadow: no locked entry for mtp"
fresh
sed -i 's/^web:x:[0-9]*:[0-9]*:/web:x:1060:1060:/' "$n/etc/passwd"
run "the web account off kWebId" "etc/passwd: web not root or an id from player/board/a105.h"
fresh
drop=etc/funeos/ab.conf
run "a path not built" "etc/funeos/ab.conf: from the stock base, not built (named by files)"
fresh
mkdir -p "$t/copy/build/lib"
cp "$repo/build/lib/rootset.py" "$t/copy/build/lib/"
rs=$t/copy/build/lib/rootset.py
run "rootset.py outside a tree with player/board" "rootset: a105: no $t/copy/player/board/a105.h, the account ids come from it"
rs=

board=negs stock=1
stockset
ok "an overlay that names a deleted path, its stock text not read"
stockset
echo 'stock tool, runs /usr/bin/gonetool' | tee "$t/stock/usr/bin/stocktool" > "$t/img/usr/bin/stocktool"
run "a stock file left in the image that names a deleted path" "usr/bin/gonetool: deleted but named by usr/bin/stocktool"
stockset
ok "a module and its script deleted from a runtime dir, no table row names them"
stockset
echo 'late gone.sh' | tee -a "$t/copy/build/negs/rootfs/etc/funeos/modules.order" "$t/img/etc/funeos/modules.order" > /dev/null
run "a module table row that names a deleted script" "module_driver/gone.sh: deleted but named by overlay etc/funeos/modules.order"
stockset
sed -i '/^name=negs /d' "$t/copy/player/board/boards.txt"
run "a recipe whose variant has no boards.txt row" \
    "rootset: negs: no name=negs row in $t/copy/player/board/boards.txt, its trait helpers come from it"
stockset
sed -i 's/^name=negs /# &/' "$t/copy/player/board/boards.txt"
run "a recipe whose variant row is a comment" \
    "rootset: negs: no name=negs row in $t/copy/player/board/boards.txt, its trait helpers come from it"
stockset
rm "$t/copy/player/board/boards.txt"
run "a recipe in a tree with no boards.txt" "rootset: negs: no $t/copy/player/board/boards.txt, the boards come from it"
stockset
sed -i 's/^kLateStage=0$/kLateStage=1/' "$t/po/negs/board.facts"
run "a board's recipe needs its trait helpers in the image" \
    "usr/libexec/funeos-late: not an executable file in the image (kLateStage is 1)"
stockset
rm "$t/img/usr/bin/funeos-fbmsg"
run "a board's recipe needs the dead end tool in the image" \
    "usr/bin/funeos-fbmsg: not an executable file in the image (the launcher draws its dead ends with it)"
stock=
devroot() {
    d=$t/dev
    rm -rf "${d:?}"
    mkdir -p "$d/etc" "$d/sbin"
    ln -s ../bin/busybox "$d/sbin/mdev"
    cp "$repo/build/$1/rootfs/etc/inittab" "$repo/build/$1/rootfs/etc/mdev.conf" "$d/etc/"
    [[ $1 != x1600 ]] || printf '%s\n' 'proc /proc proc defaults 0 0' 'tmpfs /dev/shm tmpfs mode=0777 0 0' \
        'devpts /dev/pts devpts defaults,gid=5,mode=620,ptmxmode=0666 0 0' > "$d/etc/fstab"
}

devcase() {
    local what=$1 want=$2 out rc=0
    out=$("$repo/build/lib/devcheck.sh" "$d" "${bc:-$repo/build/pkg/busybox-x1600.config}" 2>&1) || rc=$?
    if { [[ -z $want ]] && ((rc == 0)); } || { [[ -n $want ]] && ((rc == 1)) && [[ $out == *"$want"* ]]; }; then
        echo "PASS devcheck $what: $( [[ -z $want ]] && echo "rc 0" || grep -m1 -F -- "$want" <<< "$out")"
        pass=$((pass + 1))
    else
        echo "FAIL devcheck $what: rc $rc, want ${want:-rc 0}"
        tail -5 <<< "$out"
        fail=$((fail + 1))
    fi
}

devroot x1600
devcase "the v1 and r1 inittab, fstab and mdev.conf" ""
devroot a105
devcase "the a105 inittab and mdev.conf" ""
devroot x1600
echo '::sysinit:/bin/mount -t tmpfs tmpfs /dev' >> "$d/etc/inittab"
devcase "the stock inittab tmpfs over /dev" "::sysinit:/bin/mount -t tmpfs tmpfs /dev: mounts on /dev over the kernel devtmpfs"
devroot x1600
echo 'tmpfs /dev tmpfs mode=0755 0 0' >> "$d/etc/fstab"
devcase "an fstab row on /dev" "tmpfs /dev tmpfs mode=0755 0 0: mounts on /dev over the kernel devtmpfs"
devroot x1600
sed -i '/^mmcblk/d' "$d/etc/mdev.conf"
devcase "the stock mdev.conf" "etc/mdev.conf lets mdev make and remove /dev/mmcblk0p1, which devtmpfs owns"
devroot a105
printf -- '-mmcblk.*\t0:0 600 !\nmmcblk[0-9]+(p[0-9]+)?\t0:0 660\n' > "$d/etc/mdev.conf"
devcase "a keep matching ! rule before a rule that makes the node" "etc/mdev.conf lets mdev make and remove /dev/mmcblk0, which devtmpfs owns"
devroot a105
rm "$d/etc/mdev.conf"
devcase "mdev with no mdev.conf" "sbin/mdev with no etc/mdev.conf, mdev makes and removes every node"
for o in MDEV FEATURE_MDEV_CONF FEATURE_MDEV_RENAME; do
    devroot a105
    bc=$t/busybox.config
    sed "/^CONFIG_$o=y\$/d" "$repo/build/pkg/busybox-x1600.config" > "$bc"
    devcase "a busybox without CONFIG_$o" "$bc has no CONFIG_$o=y, so mdev drops the ! rules"
    bc=
done

echo "rootsetneg: $pass passed, $fail failed"
((fail == 0))
