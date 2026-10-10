#!/bin/sh
cd "$(dirname "$0")" || exit 1
. ./player.sh
B=./dapbench
fifo=/tmp/funeos-audio.fifo

echo "== processes"
ps
trap 'rm -f $fifo; restart_player' EXIT
trap 'exit 1' HUP INT TERM
stop_player || exit 1
echo "== player stopped"
ps | grep -i hiby | grep -v grep
grep -E 'MemTotal|MemFree|MemAvailable|Cached' /proc/meminfo

$B info
$B fbtest
$B decode a44.flac
$B decode a96.flac
$B jpeg art600.jpg
$B jpeg art1200.jpg

for t in fill list turnstile fade; do
    $B render $t 6 0
done
for t in list turnstile fade; do
    $B render $t 6 1
done
for t in list turnstile fade; do
    DB_FB=mem:360x480x16 $B render $t 6 0
done
for t in fill list turnstile fade; do
    DB_DIRECT=1 $B render $t 6 1
done

for f in a44 a96; do
    case $f in
        a44) fmt="-f S16_LE -r 44100" ;;
        a96) fmt="-f S32_LE -r 96000" ;;
    esac
    for t in list turnstile; do
        for rt in 0 1 d; do
            rm -f $fifo
            if ! mkfifo $fifo; then
                echo "mkfifo $fifo failed, skipping audio runs"
                break 3
            fi
            log=/tmp/aplay_${f}_${t}_${rt}.log
            if [ $rt = 1 ]; then
                echo "== $f $t decoder and aplay SCHED_FIFO"
                chrt -f 10 aplay -t raw -c 2 $fmt $fifo > $log 2>&1 &
                pid=$!
                DB_AUDIO_RT=1 $B render $t 10 1 $fifo $f.flac
            elif [ $rt = d ]; then
                echo "== $f $t default priority, drawn in place"
                aplay -t raw -c 2 $fmt $fifo > $log 2>&1 &
                pid=$!
                DB_DIRECT=1 $B render $t 10 1 $fifo $f.flac
            else
                echo "== $f $t default priority"
                aplay -t raw -c 2 $fmt $fifo > $log 2>&1 &
                pid=$!
                $B render $t 10 1 $fifo $f.flac
            fi
            sleep 1
            kill $pid 2>/dev/null
            wait $pid 2>/dev/null
            echo "  aplay underruns: $(grep -c -i underrun $log)"
            sed 's/^/  aplay: /' $log | head -5
            cp $log . 2>/dev/null
        done
    done
done
restart_player
sleep 3
ps | grep -i hiby | grep -v grep
echo "== done"
