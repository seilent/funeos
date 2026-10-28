bounded_run() {
    local s=$1 tell=$2 out=$3 stuck=$4 c=$5 p i=0 a b st x
    shift 5
    "$c" "$@" < /dev/null >> "$out" 2>&1 &
    p=$!
    bounded_pid=$p
    while read -r a b st x 2>/dev/null < "/proc/$p/stat" && [ "$st" != Z ]; do
        if [ $i -ge $((s * 5)) ]; then
            $stuck
            $tell "${c##*/} $* still running after $s s, left running"
            return 1
        fi
        sleep 0.2
        i=$((i + 1))
    done
    wait "$p"
}
