stock_rule() {
    local n=
    [ -e "${FUNEOS_ROOT:-}/data/funeos/stock" ] && return 0
    [ -r "${FUNEOS_ROOT:-}/data/funeos/runs" ] && read -r n < "${FUNEOS_ROOT:-}/data/funeos/runs"
    case $n in
        ''|*[!0-9]*|0?*) n=0 ;;
        ??????????*) n=999999999 ;;
    esac
    [ "$n" -ge 3 ]
}
