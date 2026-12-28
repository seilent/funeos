fmark=funeos-userdata-format-1

data_part() {
    local h
    un=$(readlink "$node" 2> /dev/null)
    un=${un##*/}
    us=
    [ -n "$un" ] && [ -b "$r/dev/$un" ] || {
        echo "storage partition not found"
        return 1
    }
    h=$(readlink "$r/sys/class/block/$un" 2> /dev/null)
    case $h in */4744000.sdhci/*) ;; *) h= ;; esac
    if [ -z "$h" ] || ! grep -qx PARTNAME=userdata "$r/sys/class/block/$un/uevent" 2> /dev/null; then
        echo "$un is not the storage partition"
        return 1
    fi
    read -r us 2> /dev/null < "$r/sys/class/block/$un/size"
    case $us in
        '' | *[!0-9]*)
            echo "size of $un not read"
            return 1
            ;;
    esac
    [ $((us % 8)) != 0 ] || {
        echo "$un has no sector behind its file system"
        return 1
    }
}

tail_read() {
    dd if="$r/dev/$un" bs=512 skip=$((us - 1)) count=1 2> /dev/null | tr -d '\000' | sed -n 1p
}

tail_write() {
    local b=$t/storage.tail
    dd if="$r/dev/zero" of="$b" bs=512 count=1 2> /dev/null &&
        printf '%s\n' "$1" | dd of="$b" conv=notrunc 2> /dev/null &&
        dd if="$b" of="$r/dev/$un" bs=512 seek=$((us - 1)) count=1 conv=notrunc,fsync 2> /dev/null &&
        [ "$(tail_read)" = "$1" ]
}

mark_off() {
    tail_write "" || say "format mark not cleared"
}

mark_left() {
    data_part > /dev/null || return 0
    case $(tail_read) in "$fmark"*) mark_off ;; esac
}

format_failed() {
    mounted "$ud" && return 1
    echo "format failed" | dd of="$node" conv=notrunc,fsync 2> /dev/null || say "storage start not written"
    mark_off
}

make_storage() {
    MKE2FS_CONFIG=$r/usr/share/funeos/mke2fs.conf "$r/usr/bin/mke2fs" -q -F -t ext4 -b 4096 -L funedata -i 65536 -m 0 \
        -E lazy_itable_init=0,lazy_journal_init=0 "$node"
}

slot_other() {
    local run oth b
    run=$(sed -n 's/^androidboot.slot_suffix = "_\(.\)"$/\1/p' "$r/proc/bootconfig" 2> /dev/null)
    case $run in
        a) oth=b ;;
        b) oth=a ;;
        *)
            say "hiby's slot not known: no slot suffix in bootconfig"
            return 1
            ;;
    esac
    b=$("$r/usr/libexec/funeos-m500slot" show 2> /dev/null |
        sed -n "s/^boot_$oth .* retry \([0-7]\) successful \([01]\) unbootable \([01]\).*/\1\2\3/p")
    case $b in
        ?10 | 001) say "hiby's slot by the partition table: $oth" ;;
        ???)
            say "hiby's slot by the partition table: $run, $oth is not marked successful"
            oth=$run
            ;;
        *)
            say "hiby's slot inferred, not the running one: $oth"
            echo "$oth"
            return 1
            ;;
    esac
    echo "$oth"
}

hiby_slot() {
    local x f s
    x=$(tail_read)
    case $x in
        "$fmark "[ab]" card")
            x=${x#"$fmark "}
            echo "${x% card}"
            return 0
            ;;
    esac
    if bounded_run 10 say "$t/mount.log" true mount -t ext4 -o ro,noload "$node" "$ud"; then
        x=
        for f in hiby.slot hiby.tree; do
            s=
            read -r s 2> /dev/null < "$data/$f"
            case $s in a | b) x=$s; break ;; esac
        done
        umount "$ud" || return 1
        if [ -n "$x" ]; then
            say "hiby's slot by $f: $x"
            echo "$x"
            return 0
        fi
    elif kill -0 "$bounded_pid" 2> /dev/null; then
        return 1
    fi
    x=$(slot_other) || x=-
    echo "$x"
}

format_storage() {
    local s
    [ "$(cat "$unfixed" 2> /dev/null)" = failed ] || {
        echo "storage not formatted: no repair has failed"
        return 1
    }
    mounted "$ud" && {
        echo "storage not formatted: it is mounted"
        return 1
    }
    fsck_live && {
        echo "storage not formatted: storage check still running"
        return 1
    }
    data_part > "$t/tail.log" || {
        echo "storage not formatted: $(cat "$t/tail.log")"
        return 1
    }
    if grep -q -e "^$r/dev/$un " -e "^$node " "$r/proc/mounts"; then
        echo "storage not formatted: $un is mounted"
        return 1
    fi
    mkdir -p "$ud"
    if mount_ud; then
        rm -f "$unfixed"
        storage_in
        echo "storage not formatted: it works again"
        return 1
    fi
    kill -0 "$bounded_pid" 2> /dev/null && {
        echo "storage not formatted: a mount still runs"
        return 1
    }
    s=$(hiby_slot) || {
        echo "storage not formatted: storage still in use"
        return 1
    }
    say "formats $un, userdata, $us sectors, hiby's slot $s"
    tail_write "$fmark $s card" || {
        mark_off
        echo "storage not formatted: mark not written"
        return 1
    }
    : > "$t/mkfs.log"
    make_storage > "$t/mkfs.log" 2>&1
    rc=$?
    if [ $rc != 0 ]; then
        say "mke2fs exit $rc: $(sed -n '$p' "$t/mkfs.log")"
        format_failed
        echo "storage not formatted: mke2fs exit $rc"
        return 1
    fi
    mount_ud && mkdir -p "$data" && mkdir -m 700 "$data/update" || {
        format_failed
        echo "storage not formatted: it does not mount after it"
        return 1
    }
    [ "$s" = - ] || echo "$s" > "$data/hiby.slot"
    sync
    mark_off
    rm -f "$unfixed"
    storage_in
    echo "storage formatted"
    return 0
}

storage_verb() {
    node=$(userdata)
    case $1 in
        slot)
            slot_other
            return
            ;;
        format)
            if [ "${2:-}" = boot ]; then
                make_storage
            else
                format_storage
            fi
            return
            ;;
    esac
    data_part > /dev/null || return 1
    case ${2:-} in
        off) mark_off ;;
        failed) format_failed ;;
        *) tail_read ;;
    esac
}
