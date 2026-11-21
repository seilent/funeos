board_repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
board_table=$board_repo/player/board/boards.txt
board_keys=(name flag arch tokens out aout bdw stock_root image legs pick serial probe probe_order soc flash_rest data)

board_rows() {
    [[ -f $board_table ]] || { echo "boards.sh: no $board_table" >&2; return 1; }
    cat "$board_table"
}

board_field() {
    local f fields
    read -r -a fields <<< "$1"
    for f in "${fields[@]}"; do
        [[ $f != "$2="* ]] || { printf '%s\n' "${f#*=}"; return 0; }
    done
    return 1
}

board_names() {
    local rows row
    rows=$(board_rows) || return 1
    while read -r row; do
        board_field "$row" name || { echo "boards.sh: a row of $board_table has no name" >&2; return 1; }
    done <<< "$rows"
}

board_facts() {
    local rows row k v
    rows=$(board_rows) || return 1
    row=$(awk -v n="name=$1" '{ for (i = 1; i <= NF; i++) if ($i == n) { print; exit } }' <<< "$rows")
    [[ -n $row ]] || { echo "boards.sh: no board '$1' in $board_table" >&2; return 1; }
    for k in "${board_keys[@]}"; do
        v=$(board_field "$row" "$k") || { echo "boards.sh: board $1 has no $k in $board_table" >&2; return 1; }
        printf -v "board_$k" '%s' "$v"
    done
    board_outdir=player/out board_aoutdir=player/audio/out
    [[ $board_out == . ]] || board_outdir+=/$board_out
    [[ $board_aout == . ]] || board_aoutdir+=/$board_aout
    board_serials=()
    [[ $board_serial == - ]] || IFS=, read -r -a board_serials <<< "$board_serial"
    for k in "${board_serials[@]}"; do
        [[ -n $k ]] || { echo "boards.sh: board $1 has an empty serial prefix in $board_table" >&2; return 1; }
    done
    board_idname=$1
    [[ $board_probe != none ]] || board_idname=none
    (($# > 1)) || return 0
    [[ -f $2 ]] || { echo "boards.sh: no $2, the board.facts of a $1 build" >&2; return 1; }
    for k in mount:kMount w:kScreenW h:kScreenH; do
        v=$(awk -v k="${k#*:}=" 'index($0, k) == 1 { print substr($0, length(k) + 1); f = 1; exit } END { exit !f }' "$2") ||
            { echo "boards.sh: $2 has no ${k#*:}" >&2; return 1; }
        printf -v "board_${k%%:*}" '%s' "$v"
    done
}

board_factspath() {
    local d=${FUNEOS_PLAYER_OUT:-$board_repo/player/out}
    [[ $board_out == . ]] || d+=/$board_out
    echo "$d/board.facts"
}

board_ours() {
    local p
    [[ -n $1 ]] || return 1
    for p in "${board_serials[@]}"; do
        [[ $1 != "$p"* ]] || return 0
    done
    return 1
}

board_idcmd() {
    local rows row name order probe c= list=()
    rows=$(board_rows) || return 1
    while read -r row; do
        name=$(board_field "$row" name) && probe=$(board_field "$row" probe) && order=$(board_field "$row" probe_order) ||
            { echo "boards.sh: a row of $board_table has no name, probe or probe_order" >&2; return 1; }
        [[ $probe == - || $probe == none ]] && continue
        [[ $order =~ ^[0-9]+$ ]] || { echo "boards.sh: board $name probe_order '$order', want a number" >&2; return 1; }
        list+=("$order $name $probe")
    done <<< "$rows"
    ((${#list[@]})) || { echo "boards.sh: no probe in $board_table" >&2; return 1; }
    while read -r order name probe; do
        [[ ${probe#*:} =~ ^[A-Za-z0-9._=-]+$ ]] || { echo "boards.sh: board $name probe '$probe', want [A-Za-z0-9._=-]" >&2; return 1; }
        c+="${c:+el}if "
        case $probe in
            module:?*) c+="grep -q \"^${probe#module:} \" /proc/modules" ;;
            cmdline:?*) c+="grep -q \"${probe#cmdline:}\" /proc/cmdline" ;;
            *) echo "boards.sh: board $name probe '$probe', want module:NAME, cmdline:TEXT, none or -" >&2; return 1 ;;
        esac
        c+="; then echo $name; "
    done < <(printf '%s\n' "${list[@]}" | sort -n -k 1,1)
    echo "${c}else b=\$(cat /etc/funeos/board 2>/dev/null); echo \"\${b:-none}\"; fi"
}

board_soccmd() {
    local rows row v c=
    rows=$(board_rows) || return 1
    while read -r row; do
        v=$(board_field "$row" soc) || { echo "boards.sh: a row of $board_table has no soc" >&2; return 1; }
        [[ $v == - ]] && continue
        [[ $v =~ ^[A-Za-z0-9._=-]+$ ]] || { echo "boards.sh: soc '$v', want [A-Za-z0-9._=-]" >&2; return 1; }
        [[ " $c " == *" '$v' "* ]] || c+=" '$v'"
    done <<< "$rows"
    echo "for s in$c; do grep -q -F \"\$s\" /proc/cpuinfo /proc/cmdline && echo \"\$s\"; done; true"
}

board_noadb() {
    local d i s k=${FUNEOS_USB_SYSFS:-/sys/bus/usb/devices}
    for d in "$k"/*; do
        s=$(cat "$d/serial" 2> /dev/null) || continue
        [[ $s == fune_${1}_* ]] || continue
        for i in "$d"/*:*; do
            [[ $(cat "$i/bInterfaceClass" "$i/bInterfaceSubClass" "$i/bInterfaceProtocol" 2> /dev/null | tr '\n' ' ') != "ff 42 01 " ]] ||
                continue 2
        done
        echo "no adb: turn on Settings > connect > usb debugging (the $1 at usb ${d##*/} shows no adb interface)"
        return 0
    done
    return 1
}

board_find() {
    local want=$1 s=${2:-} who=${board_who:-${0##*/}} found=() id socs
    board_facts "$want" || return 1
    [[ $board_pick == glob || $board_pick == usb ]] ||
        { echo "$who: the $want has no device pick (pick $board_pick)" >&2; return 1; }
    if [[ -z $s && -n ${ANDROID_SERIAL:-} ]]; then
        [[ $ANDROID_SERIAL == usb:?* ]] || board_ours "$ANDROID_SERIAL" || {
            echo "$who: ANDROID_SERIAL '$ANDROID_SERIAL' is no usb: path or ${board_serial//,/ or } serial of board $want" >&2
            return 1
        }
        s=$ANDROID_SERIAL
    fi
    case $board_pick in
        glob)
            if [[ -z $s ]]; then
                while read -r id; do
                    board_ours "$id" && found+=("$id")
                done < <(adb devices -l < /dev/null | awk '$2 == "device" {print $1}')
                ((${#found[@]} > 0)) || ! board_noadb "$want" >&2 || return 1
                ((${#found[@]} == 1)) ||
                    { echo "$who: want one ${board_serial//,/ or } device for the $want, found ${#found[@]}: ${found[*]}" >&2; return 1; }
                s=${found[0]}
            fi
            ;;
        usb)
            if [[ -z $s ]]; then
                s=${FUNEOS_R1_USB:-}
                [[ -n $s || ! -f ~/.config/funeos/r1-usb ]] || read -r s < ~/.config/funeos/r1-usb || true
                [[ -n $s ]] || { echo "$who: no R1 usb path: set FUNEOS_R1_USB or ~/.config/funeos/r1-usb" >&2; return 1; }
                s=usb:$s
            fi
            [[ $s == usb:?* ]] || board_ours "$s" ||
                { echo "$who: want usb:PATH or a ${board_serial//,/ or } serial for the $want, got '$s'" >&2; return 1; }
            ;;
    esac
    [[ $(adb -s "$s" get-state < /dev/null 2> /dev/null) == device ]] ||
        { board_noadb "$want" >&2 || echo "$who: no device $s" >&2; return 1; }
    socs=$(adb -s "$s" shell "$boardsoc" < /dev/null | tr -d '\r')
    if [[ $board_soc == - ]]; then
        [[ -z $socs ]] || { echo "$who: $s is an ${socs%%$'\n'*} unit, not the $want" >&2; return 1; }
    else
        [[ $'\n'$socs$'\n' == *$'\n'$board_soc$'\n'* ]] || { echo "$who: $s is not an $board_soc unit" >&2; return 1; }
    fi
    id=$(adb -s "$s" shell "$boardid" < /dev/null | tr -d '\r' | head -n 1)
    [[ $id == "$board_idname" ]] || { echo "$who: $s is board '$id', not the $want" >&2; return 1; }
    board_unit=$s
}

boardid=$(board_idcmd)
boardsoc=$(board_soccmd)
