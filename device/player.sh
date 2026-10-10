player_ppids() {
    for pid in $(pidof hiby_player); do
        awk '{print $4}' "/proc/$pid/stat" 2>/dev/null
    done
}

stop_player() {
    pidof hiby_player > /dev/null || return 0
    for ppid in $(player_ppids); do
        if [ "$ppid" -gt 1 ]; then
            echo "stopping player launcher $ppid: $(tr '\0' ' ' < "/proc/$ppid/cmdline" 2>/dev/null)"
            kill "$ppid"
        fi
    done
    sleep 1
    for ppid in $(player_ppids); do
        if [ "$ppid" != 1 ]; then
            echo "player launcher $ppid still alive, not stopping the player (the launcher reboots when it exits)"
            return 1
        fi
    done
    player_stopped=1
    killall hiby_player 2>/dev/null
    sleep 2
    killall -9 hiby_player 2>/dev/null
    sleep 1
    if pidof hiby_player > /dev/null; then
        echo "hiby_player still running"
        return 1
    fi
    return 0
}

restart_player() {
    [ "$player_stopped" = 1 ] || return 0
    player_stopped=0
    echo "== restarting stock player"
    nohup setsid /etc/init.d/S92_03_start_music_player start < /dev/null > /dev/null 2>&1 &
}
