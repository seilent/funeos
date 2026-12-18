#!/usr/bin/env bash
set -euo pipefail

jobs=$1 gpl_sha=$2
a=/a30
o=/out
src=$o/wsrc
wo=$o/wifi
bp=$wo/bp
cmod=drivers/misc/mediatek/conn_soc/common/mtk_wmt_wifi_soc.ko
bpmods=(compat/compat.ko net/wireless/cfg80211.ko drivers/net/wireless/mt_soc/conn_soc/mt_wifi/wlan/wlan_mt.ko)

wifi() {
    awk -v k="$1" '$1 == k {sub(/^[^ ]+ /, ""); print}' "$a/wifi.txt"
}

export PATH=/tc/bin:$PATH
cfg=$(md5sum < "$o/config" | cut -c1-32)
[[ -f $o/differs.txt ]] || { echo "wifi: no $o/differs.txt from the main stage" >&2; exit 1; }
mapfile -t differs < "$o/differs.txt"
for k in buildtime c bp; do
    [[ $(grep -cE "^[[:space:]]*$k([[:space:]]|\$)" "$a/wifi.txt") == 1 && $(grep -cE "^$k [^ ]" "$a/wifi.txt") == 1 ]] ||
        { echo "wifi: wifi.txt wants one $k row, of the form '$k VALUE'" >&2; exit 1; }
done
if [[ $(cat "$src/.funeos-gpl" 2> /dev/null) != "$gpl_sha" ]]; then
    echo "wifi: extracting the GPL tree"
    rm -rf "${src:?}"
    mkdir -p "$src"
    tar --no-same-owner -xzf /gpl.tar.gz -C "$src"
    echo "$gpl_sha" > "$src/.funeos-gpl"
fi
cd "$src"
MK=(make ARCH=arm CROSS_COMPILE=arm-eabi- "HOSTCC=gcc -fcommon" LOCALVERSION=)

cmp -s "$o/config" .config || cp "$o/config" .config
[[ $(md5sum < .config | cut -c1-32) == "$cfg" ]] ||
    { echo "wifi: .config is not md5 $cfg, the main stage config, before modules_prepare" >&2; exit 1; }
"${MK[@]}" modules_prepare < /dev/null
echo "wifi: make -j$jobs modules"
"${MK[@]}" -j"$jobs" modules < /dev/null
read -ra objs <<< "$(wifi layout | awk '{print $1}' | paste -sd' ')"
echo "wifi: make ${objs[*]}"
"${MK[@]}" "${objs[@]}" < /dev/null
read -r bm bd by bt bx <<< "$(wifi buildtime)"
[[ $bm =~ ^[A-Z][a-z]{2}$ && $bd =~ ^[0-9]{2}$ && $by =~ ^[0-9]{4}$ && $bt =~ ^[0-9]{2}:[0-9]{2}:[0-9]{2}$ && -z $bx ]] ||
    { echo "wifi: wifi.txt buildtime row '$(wifi buildtime)', want 'Mmm DD YYYY HH:MM:SS'" >&2; exit 1; }
kcf="KCFLAGS=-Wno-builtin-macro-redefined -D__DATE__='\"$bm $bd $by\"' -D__TIME__='\"$bt\"'"
read -ra cmk <<< "$(wifi c)"
rm -f "$cmod"
echo "wifi: make M=${cmod%/*} ${cmk[*]} $kcf modules"
"${MK[@]}" -j"$jobs" M="${cmod%/*}" "${cmk[@]}" "$kcf" modules < /dev/null

rm -rf "${wo:?}/modules" "${wo:?}/rebuilt"
mkdir -p "$wo/modules" "$wo/rebuilt"
[[ -f $cmod ]] || { echo "wifi: no $cmod" >&2; exit 1; }
arm-eabi-strip --strip-debug -o "$wo/modules/${cmod##*/}" "$cmod"
n=0
while read -r m; do
    m=${m#kernel/}
    [[ -f $o/stock/modules/${m##*/} && " ${differs[*]} " != *" ${m##*/} "* ]] || continue
    arm-eabi-strip --strip-debug -o "$wo/rebuilt/${m##*/}" "$m"
    n=$((n + 1))
done < modules.order

rm -rf "${bp:?}"
cp -a backports-3.17.1-1 "$bp"
for p in "$a"/patches/*.patch; do
    patch -d "$bp" -p1 -F0 -N -t --no-backup-if-mismatch < "$p" ||
        { echo "wifi: ${p##*/} does not apply clean to the backports tree" >&2; exit 1; }
done
read -ra bmk <<< "$(wifi bp)"
BK=("${MK[@]}" -C "$bp" KLIB="$src" KLIB_BUILD="$src" "${bmk[@]}")
cp "$a/bp.config" "$bp/.config"
"${BK[@]}" olddefconfig > /dev/null < /dev/null
[[ $(cat "$bp/.kernel_config_md5") == "$cfg" ]] ||
    { echo "wifi: backports read a kernel config of md5 $(cat "$bp/.kernel_config_md5"), want $cfg, the main stage config" >&2; exit 1; }
cp "$bp/.config" "$wo/bp.config"
while IFS= read -r l; do
    if [[ $l == "# "*" is not set" ]]; then
        k=${l#\# }
        k=${k% is not set}
        if grep -q "^$k=" "$wo/bp.config"; then
            echo "lost $l, got $(grep "^$k=" "$wo/bp.config")"
        fi
    elif ! grep -qxF "$l" "$wo/bp.config"; then
        echo "lost $l, got $(grep "^${l%%=*}=" "$wo/bp.config" || echo absent)"
    fi
done < "$a/bp.config" > "$wo/bp-delta.txt"
[[ ! -s $wo/bp-delta.txt ]] || { cat "$wo/bp-delta.txt"; echo "wifi: the backports config lost bp.config lines" >&2; exit 1; }
echo "wifi: backports config: bp.config held, $(grep -c '^CPTCFG_[A-Za-z0-9_]*=[ym]$' "$wo/bp.config") options set"
echo "wifi: make -j$jobs -C ${bp#"$o"/} ${bmk[*]} $kcf modules"
"${BK[@]}" "$kcf" -j"$jobs" modules < /dev/null
for m in "${bpmods[@]}"; do
    [[ -f $bp/$m ]] || { echo "wifi: no $m in the backports tree" >&2; exit 1; }
    arm-eabi-strip --strip-debug -o "$wo/modules/${m##*/}" "$bp/$m"
done
grep -q -a -F "$bm $bd $by" "$wo/modules/wlan_mt.ko" ||
    { echo "wifi: wlan_mt.ko holds no build date $bm $bd $by, the wifi.txt buildtime row" >&2; exit 1; }

[[ $(md5sum < .config | cut -c1-32) == "$cfg" ]] || { echo "wifi: .config moved from the main stage config during the build" >&2; exit 1; }
awk '/^#define (CONFIG_WIRELESS_EXT|CONFIG_WEXT_|CONFIG_CFG80211|CONFIG_MTK_COMBO_WIFI|CONFIG_MTK_CONNSYS_WIFI)/ {print; bad = 1}
    END {exit bad}' include/generated/autoconf.h ||
    { echo "wifi: include/generated/autoconf.h defines a Wi-Fi option" >&2; exit 1; }
{
    echo "check: main stage config $cfg before modules_prepare and after the last make ok"
    echo "check: autoconf none of CONFIG_WIRELESS_EXT CONFIG_WEXT_* CONFIG_CFG80211* CONFIG_MTK_COMBO_WIFI" \
        "CONFIG_MTK_CONNSYS_WIFI ok"
    echo "check: backports kernel config $cfg, the main stage config, ok"
    echo "check: backports config holds bp.config ok"
    echo "check: __DATE__ and __TIME__ pinned to $bm $bd $by $bt (wifi.txt buildtime), the date in wlan_mt.ko ok"
} > "$wo/config.txt"
echo "wifi: $(ls "$wo/modules" | paste -sd' '), $n shipped modules rebuilt: $(ls "$wo/rebuilt" | paste -sd' ')"
echo "wifi: ok"
