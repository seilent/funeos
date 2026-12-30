#!/usr/bin/env bash
set -euo pipefail

jobs=$1 hash=$2 dev=${3:-}
k=/kernel
o=/out
a=$o/ap80${dev:+-$dev}
sdk=$o/sdk
src=$o/tree-ap80
defconfig=halley2_linux_sfcnand_ubi_defconfig
patches=(
    0005-usb-gadget-configfs-usb_gadget-class-and-soft_discon.patch
    0006-usb-gadget-mass_storage-inquiry_string-in-configfs.patch
    0008-usb-gadget-uac_sa-the-USB-DAC-function.patch
    0013-mm-set-no-page-block-aside-when-one-is-most-of-a-zone.patch
    0015-ALSA-pcm-705600-Hz-as-on-the-vendor-kernel.patch
    0018-usb-gadget-uac-sa-safety.patch
    0019-pstore-ram-device-tree-binding.patch
    0021-MIPS-mark-memblock-reserved-pages-PageReserved.patch
    0022-usb-dwc2-IN-NAK-interrupt-only-while-isoc-IN-waits.patch
    0023-usb-dwc2-new-quirk-ep-out-aligned-size.patch
    0027-usb-dwc2-new-ctrl-buff-holds-back-to-back-setups.patch
    0028-usb-dwc2-new-parses-the-newest-of-back-to-back-setups.patch
    0029-usb-dwc2-new-reads-a-setup-in-the-status-stage.patch
    0030-Bluetooth-Prevent-stack-info-leak-from-the-EFS-element.patch
    0031-Bluetooth-Check-L2CAP-option-sizes-returned-from-l2cap_get_conf_opt.patch
    0032-Bluetooth-Verify-that-l2cap_get_conf_opt-provides-large-enough-buffer.patch
    0033-Bluetooth-L2CAP-Fix-attempting-to-access-uninitialized-memory.patch
    0034-Bluetooth-L2CAP-Fix-u8-overflow.patch
    0035-Bluetooth-L2CAP-Introduce-proper-defines-for-PSM-ranges.patch
    0036-Bluetooth-L2CAP-Fix-accepting-connection-request-for-invalid-SPSM.patch
    0037-Bluetooth-L2CAP-Fix-l2cap_global_chan_by_psm.patch
    0038-locking-atomic-kref-Add-kref_read.patch
    0039-Bluetooth-L2CAP-Fix-use-after-free-caused-by-l2cap_chan_put.patch
    0040-Bluetooth-rfcomm-Fix-null-ptr-deref-in-rfcomm_check_security.patch
    0041-Bluetooth-Align-minimum-encryption-key-size-for-LE-and-BR-EDR-connections.patch
    0042-Bluetooth-Enforce-key-size-of-16-bytes-on-FIPS-level.patch
    0043-Bluetooth-l2cap-Check-encryption-key-size-on-incoming-connection.patch
    0044-Bluetooth-L2CAP-Fix-not-checking-l2cap_chan-security-level.patch
    0045-Bluetooth-L2CAP-Fix-missing-key-size-check-for-L2CAP_LE_CONN_REQ.patch
    0046-Bluetooth-Check-state-in-l2cap_disconnect_rsp.patch
    0047-Bluetooth-L2CAP-Validate-L2CAP_INFO_RSP-payload-length-before-access.patch
    0048-Bluetooth-L2CAP-validate-connectionless-PSM-length.patch
    0049-Bluetooth-L2CAP-validate-option-length-before-reading-conf-opt-value.patch
    0050-Bluetooth-L2CAP-Fix-user-after-free.patch
    0051-Bluetooth-l2cap-fix-null-ptr-deref-in-l2cap_chan_timeout.patch
    0052-Bluetooth-RFCOMM-validate-skb-length-in-rfcomm_recv_frame.patch
    0053-Bluetooth-RFCOMM-Reject-short-EA-0-frames-in-rfcomm_recv_frame.patch
    0054-Bluetooth-Reject-connection-with-the-device-which-has-same-BD_ADDR.patch
    0055-Bluetooth-hci_event-Ignore-NULL-link-key.patch
    0056-Bluetooth-Fix-refcount-use-after-free-issue.patch
    0057-Bluetooth-prefetch-channel-before-killing-sock.patch
    0058-Bluetooth-Only-mark-socket-zapped-after-unlocking.patch
    0059-Bluetooth-fix-use-after-free-error-in-lock_sock_nested.patch
    0060-Bluetooth-L2CAP-Fix-use-after-free-in-l2cap_disconnect_req-rsp.patch
    0061-Bluetooth-L2CAP-fix-bad-unlock-balance-in-l2cap_disconnect_rsp.patch
    0062-Bluetooth-Fix-l2cap_disconnect_req-deadlock.patch
    0063-Bluetooth-L2CAP-Fix-use-after-free.patch
    0064-Bluetooth-fix-kernel-oops-in-store_pending_adv_report.patch
    0065-Bluetooth-SMP-Fail-if-remote-and-local-public-keys-are-identical.patch
    0066-Bluetooth-SMP-derive-legacy-responder-STK-authentication-from-MITM-state.patch
    0067-Bluetooth-SMP-force-responder-MITM-requirements-before-building-the-pairing-response.patch
    0068-Bluetooth-L2CAP-Reject-signalling-responses-in-invalid-states.patch
    0069-Bluetooth-L2CAP-Only-accept-connection-responses-to-outstanding-requests.patch
    0070-Bluetooth-L2CAP-Fix-potential-user-after-free.patch
    0072-Bluetooth-RFCOMM-validate-skb-length-in-MCC-handlers.patch
    0073-Bluetooth-hci_event-Align-BR-EDR-JUST_WORKS-paring-with-LE.patch
    0074-Bluetooth-L2CAP-validate-frame-length-before-control-and-FCS-access.patch
    0075-Bluetooth-L2CAP-Reject-mode-changes-on-connected-channels.patch
    0076-Bluetooth-L2CAP-Fix-ERTM-re-init-and-zero-pdu_len-infinite-loop.patch
    0077-Bluetooth-L2CAP-Do-not-accept-a-deferred-channel-before-its-security-check.patch
    0078-Bluetooth-L2CAP-Keep-a-channel-pending-on-a-security-confirm-without-authentication.patch
    0079-Bluetooth-RFCOMM-Keep-a-channel-pending-on-a-security-confirm-without-authentication.patch
    0080-Bluetooth-Consolidate-encryption-handling-in-hci_encrypt_cfm.patch
    0081-Bluetooth-Fix-update-of-connection-state-in-hci_encrypt_cfm.patch
    0082-Bluetooth-Disconnect-if-E0-is-used-for-Level-4.patch
    0083-Bluetooth-MGMT-Fix-not-checking-if-BT_HS-is-enabled.patch
    0084-Bluetooth-MGMT-Fix-misplaced-BT_HS-check.patch
    0085-Bluetooth-L2CAP-Refuse-channel-move-commands-without-the-A2MP-channel.patch
    0086-Bluetooth-Refuse-a-pairing-the-peer-starts-while-not-bondable.patch
    0087-Bluetooth-serialize-accept_q-access.patch
    0088-Bluetooth-switch-to-lock_sock-in-RFCOMM.patch
    0089-Bluetooth-fix-UAF-in-l2cap_sock_cleanup_listen-vs-l2cap_conn_del.patch
    0090-Bluetooth-L2CAP-Fix-UAF-in-channel-timeout-by-holding-conn-ref.patch
    0091-Bluetooth-L2CAP-reject-accept-queue-add-unless-BT_LISTEN.patch
    0092-Bluetooth-L2CAP-Hold-the-listener-while-notifying-child-teardown.patch
    0093-Bluetooth-RFCOMM-Validate-MTU-in-rfcomm_apply_pn-to-prevent-infinite-loop.patch
    0094-Bluetooth-RFCOMM-take-rfcomm_mutex-for-the-deferred-setup-accept.patch
    0095-Bluetooth-RFCOMM-Fix-slab-use-after-free-in-rfcomm_dev_add.patch
    0096-Bluetooth-RFCOMM-free-the-skb-when-the-DLC-has-no-owner.patch
    0097-Bluetooth-L2CAP-refuse-__l2cap_chan_add-if-chan-already-has-conn.patch
    0098-Bluetooth-L2CAP-Keep-recvmsg-from-resuming-a-closed-channel.patch
    0099-Bluetooth-L2CAP-access-chan-conn-safely-in-get-setsockopt.patch
    0100-Bluetooth-RFCOMM-Fix-session-UAF-in-set_termios.patch
    0101-Bluetooth-RFCOMM-serialize-security-confirmation-handling.patch
    0102-bluetooth-l2cap-sync-sock-recv-cb-and-release.patch
    0103-Bluetooth-L2CAP-take-the-channel-lock-in-l2cap_sock_listen.patch
    0104-Bluetooth-L2CAP-Fix-deadlock.patch
    0105-Bluetooth-L2CAP-do-not-leave-dangling-sk-pointer-on-error-in-l2cap_sock_create.patch
    0106-Bluetooth-L2CAP-Reject-invalid-TxWindow-in-configuration-requests.patch
    0107-Bluetooth-L2CAP-Use-default-TxWindow-for-zero-socket-option.patch
    0108-Bluetooth-L2CAP-reject-BR-EDR-signaling-packets-over-MTUsig.patch
    0109-Bluetooth-L2CAP-Fix-use-after-free-in-l2cap_sock_ready_cb.patch
    0110-Bluetooth-L2CAP-refuse-listen-after-shutdown.patch
    0111-Bluetooth-L2CAP-refuse-connect-after-shutdown-or-listen.patch
    0112-Bluetooth-L2CAP-check-the-socket-in-set_shutdown-and-suspend-callbacks.patch
    0113-Bluetooth-L2CAP-recheck-the-channel-s-connection-in-shutdown.patch
    0114-usb-gadget-f_ncm-bounds-checks.patch
    0115-usb-gadget-u_ether-port_usb-under-lock.patch
    0116-Bluetooth-L2CAP-Fix-L2CAP-MTU-negotiation.patch
    0117-usb-dwc2-OUT-token-interrupt-only-while-isoc-OUT-is-active.patch
    0118-exfat-free-an-inode-after-an-RCU-grace-period.patch
    0119-tcp-limit-payload-size-of-sacked-skbs.patch
    0120-tcp-tcp_fragment-should-apply-sane-memory-limits.patch
    0121-tcp-add-tcp_min_snd_mss-sysctl.patch
    0122-tcp-enforce-tcp_min_snd_mss-in-tcp_mtu_probing.patch
    0123-tcp-avoid-collapses-in-tcp_prune_queue-if-possible.patch
    0124-tcp-detect-malicious-patterns-in-tcp_collapse_ofo_queue.patch
    0125-tcp-increment-sk_drops-for-dropped-rx-packets.patch
    0126-tcp-use-an-RB-tree-for-ooo-receive-queue.patch
    0127-tcp-free-batches-of-packets-in-tcp_prune_ofo_queue.patch
    0129-dma-ingenic-drop-the-cyclic-descriptor-from-the-tasklet-when-it-is-freed.patch
    0130-exfat-files-whose-stored-name-hash-is-wrong-open.patch
    0142-alsa-usb-audio-pauses-after-control-messages.patch
    ap80-btearly.patch
    v1-kbuild-gzip-n.patch
    ap80-dts.patch
    ap80-gpio-pull.patch
    ap80-mmc.patch
    ap80-x1000-wdt.patch
    ap80-x1000-reset.patch
    ap80-sfc.patch
    ap80-progress.patch
    ap80-usbphy.patch
    ap80-axp.patch
    ap80-axphost.patch
    ap80-usbhost.patch
    ap80-usboff.patch
    ap80-gauge.patch
    ap80-jack.patch
    ap80-btpower.patch
    ap80-rtc.patch
    ap80-fb.patch
    ap80-pwm.patch
    ap80-ring.patch
    ap80-remote.patch
    ap80-touch.patch
    ap80-i2sclk.patch
    ap80-aic.patch
    ap80-es9218.patch
    ap80-pm.patch
    ap80-sleep.patch
)
frags=(base ${dev:+"$dev"})
level=m8
[[ $dev != initramfs ]] || level=m1
pm=
[[ $dev != pm ]] || pm=1
if [[ $pm ]]; then
    want=$(sed -n 's/^\(CONFIG_CMDLINE=".*\)"$/\1 usbcore.autosuspend=-1"/p' "$k/configs/ap80-base.config")
    [[ $want && $(grep '^CONFIG_CMDLINE=' "$k/configs/ap80-pm.config") == "$want" ]] ||
        { echo "kernel: the command line of ap80-pm.config is not base's with usbcore.autosuspend=-1" >&2; exit 1; }
    unset want
fi
guard='^CONFIG_[A-Z0-9_]*(MTD|NAND|SFC|UBI|UBIFS|CMDLINE|WATCHDOG|WDT|RTC|EFUSE|AP80|PANIC)[A-Z0-9_]*='

if [[ ! -f $sdk/.ok ]]; then
    echo "kernel: extracting the SDK kernel and toolchain"
    rm -rf "$sdk"
    mkdir -p "$sdk"
    tar --no-same-owner -I lbzip2 -xf /sdk.tar.bz2 -C "$sdk" --strip-components=1 --exclude=.git --wildcards \
        '*/kernel/kernel-4.4.94/*' '*/prebuilts/toolchains/mips-gcc720-glibc229/*'
    touch "$sdk/.ok"
fi
export PATH=$sdk/prebuilts/toolchains/mips-gcc720-glibc229/bin:$PATH
command -v mips-linux-gnu-gcc > /dev/null || { echo "kernel: no toolchain in $sdk" >&2; exit 1; }
mkdir -p "$a"
rm -f "$a/report.txt" "$a/xImage"
[[ $dev != initramfs || -f $a/initramfs/initramfs.cpio ]] || { echo "kernel: no initramfs in $a/initramfs" >&2; exit 1; }

pf=(-p1 -s -F0 -N --batch --no-backup-if-mismatch)
stamp=$(cd "$k/patches" && { echo "patch ${pf[*]}"; sha256sum "${patches[@]}"; } | sha256sum | cut -c1-64)
fresh=incremental
if [[ $(cat "$src/.funeos-patches" 2> /dev/null) != "$stamp" ]]; then
    fresh=fresh
    echo "kernel: fresh ap80 tree (patch set changed or no tree)"
    rm -rf "$src"
    mkdir -p "$src"
    rsync -a "$sdk/kernel/kernel-4.4.94/" "$src/"
fi
cd "$src"
epoch=${SOURCE_DATE_EPOCH:?}
MK=(make ARCH=mips CROSS_COMPILE=mips-linux-gnu- "HOSTCC=gcc -fcommon" KBUILD_BUILD_USER=funeos KBUILD_BUILD_HOST=funeos
    KBUILD_BUILD_VERSION=1 "KBUILD_BUILD_TIMESTAMP=$(date -u -d "@$epoch" '+%a %b %e %H:%M:%S UTC %Y')")
if [[ $fresh == fresh ]]; then
    "${MK[@]}" mrproper > /dev/null
    printf '+\n' > .scmversion
    for p in "${patches[@]}"; do
        echo "kernel: patch $p"
        patch "${pf[@]}" < "$k/patches/$p"
    done
    echo "$stamp" > .funeos-patches
fi
cmp -s "$k/dts/ap80.dts" arch/mips/boot/dts/ingenic/ap80.dts || cp "$k/dts/ap80.dts" arch/mips/boot/dts/ingenic/ap80.dts

"${MK[@]}" "$defconfig" > /dev/null
files=()
for f in "${frags[@]}"; do
    files+=("$k/configs/ap80-$f.config")
done
./scripts/kconfig/merge_config.sh -m -O . .config "${files[@]}" | grep -E '^(Value|Previous|New|WARNING|warning)' || true
"${MK[@]}" olddefconfig > /dev/null

declare -A want from
opts=()
for f in "${frags[@]}"; do
    while IFS= read -r line; do
        case $line in
            CONFIG_*=*) opt=${line%%=*} ;;
            "# CONFIG_"*" is not set") opt=${line#\# } opt=${opt%% *} line= ;;
            *) continue ;;
        esac
        [[ -v from[$opt] ]] || opts+=("$opt")
        want[$opt]=$line
        from[$opt]=$f
    done < "$k/configs/ap80-$f.config"
done
lost=0
for opt in "${opts[@]}"; do
    have=$(grep -E "^$opt=" .config || true)
    if [[ $have != "${want[$opt]}" ]]; then
        echo "kernel: ap80-${from[$opt]}.config asked '${want[$opt]:-$opt off}', got '${have:-off}'"
        lost=1
    fi
done
(( lost == 0 )) || { echo "kernel: requested options did not stick" >&2; exit 1; }
echo "kernel: options ok"

echo "kernel: make -j$jobs xImage"
"${MK[@]}" -j"$jobs" xImage
cp arch/mips/boot/zcompressed/xImage "$a/xImage.new"
cp System.map "$a/System.map"
cp .config "$a/config"
cp arch/mips/boot/dts/ingenic/ap80.dtb "$a/ap80.dtb"
mips-linux-gnu-objdump -d arch/mips/boot/zcompressed/head.o > "$a/head.dis"
mips-linux-gnu-objcopy -O binary -j .text arch/mips/boot/zcompressed/head.o "$a/head.text"
grep -E "$guard" .config > "$a/config-guard.txt"
python3 "$k/ap80check.py" --config "$a/config" --ximage "$a/xImage.new" --head-dis "$a/head.dis" \
    --head-text "$a/head.text" --dtb "$a/ap80.dtb" --level "$level" ${pm:+--pm} | tee "$a/check.txt"
mv "$a/xImage.new" "$a/xImage"
{
    echo "tree $hash"
    echo "level ap80"
    echo "configs ${frags[*]}"
    echo "patches $stamp"
    echo "build $fresh"
    echo "uname $(sed -n 's/.*UTS_RELEASE "\(.*\)"/\1/p' include/generated/utsrelease.h) $(sed -n 's/.*UTS_VERSION "\(.*\)"/\1/p' include/generated/compile.h)"
    [[ $dev != initramfs ]] || echo "initramfs $(stat -c %s "$a/initramfs/initramfs.cpio") $(md5sum < "$a/initramfs/initramfs.cpio" | cut -c1-32)"
    echo "xImage $(stat -c %s "$a/xImage") $(md5sum < "$a/xImage" | cut -c1-32)"
    sed -n 's/^check: //p' "$a/check.txt"
} > "$a/report.txt"
echo "kernel: ok"
