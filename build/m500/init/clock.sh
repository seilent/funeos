trusted() {
  [ ! -L $1 ] && [ -O $1 ] || return 1
  P=$(ls -ldn $1) || return 1
  case "$P" in
    ?????w* | ????????w*) return 1 ;;
  esac
}
clockat() {
  F=$2/clock.offset
  [ -f $F ] || return
  if ! trusted $2 || ! trusted $F; then
    $1 "clock.offset untrusted, clock not set"
    return
  fi
  O= S=
  read -r O < $F
  read -r S < "${r:-}/sys/class/rtc/rtc0/since_epoch"
  for V in "$O" "$S"; do
    case "$V" in
      "" | *[!0-9]* | 0?* | ????????????*) $1 "clock not set: offset '$O', rtc '$S'"; return ;;
    esac
  done
  echo $((S + O))
}
clock() {
  T=$(clockat $1 $2)
  [ -n "$T" ] || return
  date -s @$T > /dev/null 2>&1 || $1 "clock not set to @$T"
}
