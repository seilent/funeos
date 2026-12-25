lfm_k=
lfm_s=
lfm_m=

lfm_path() {
    printf '%s\n' "${FUNEOS_LASTFM_PROPS:-${HOME:-/nonexistent}/keystores/funecomp/lastfm.properties}"
}

lfm_wipe() {
    lfm_k=
    lfm_s=
    lfm_m=
    return 0
}

lfm_read() {
    local p=$1 x=0 line k v nk=0 ns=0 rc=0
    [[ $- == *x* ]] && x=1 && set +x
    lfm_wipe
    if [[ ! -e $p ]]; then
        rc=3
    elif [[ ! -f $p || ! -r $p ]]; then
        echo "lfmkeys.sh: $p is not a readable file" >&2
        rc=1
    else
        while IFS= read -r line || [[ -n $line ]]; do
            line=${line%$'\r'}
            [[ $line =~ ^[[:space:]]*$ || $line =~ ^[[:space:]]*[#!] ]] && continue
            if [[ $line =~ ^[[:space:]]*([^=:[:space:]]+)[[:space:]]*[=:][[:space:]]*(.*)$ ]]; then
                k=${BASH_REMATCH[1]}
                v=${BASH_REMATCH[2]}
            elif [[ $line =~ ^[[:space:]]*(lastfm\.key|lastfm\.secret)([[:space:]]|$) ]]; then
                echo "lfmkeys.sh: ${BASH_REMATCH[1]} in $p has no = or : after it" >&2
                rc=1
                break
            else
                continue
            fi
            v=${v%"${v##*[![:space:]]}"}
            case $k in
                lastfm.key)
                    nk=$((nk + 1))
                    lfm_k=$v
                    ;;
                lastfm.secret)
                    ns=$((ns + 1))
                    lfm_s=$v
                    ;;
            esac
        done < "$p"
        v=
        line=
        if ((rc == 0)); then
            if ((nk != 1)); then
                echo "lfmkeys.sh: lastfm.key appears $nk times in $p, want once" >&2
                rc=1
            elif ((ns != 1)); then
                echo "lfmkeys.sh: lastfm.secret appears $ns times in $p, want once" >&2
                rc=1
            elif [[ ! $lfm_k =~ ^[0-9a-f]{32}$ ]]; then
                echo "lfmkeys.sh: lastfm.key in $p is not 32 lowercase hex" >&2
                rc=1
            elif [[ ! $lfm_s =~ ^[0-9a-f]{32}$ ]]; then
                echo "lfmkeys.sh: lastfm.secret in $p is not 32 lowercase hex" >&2
                rc=1
            fi
        fi
    fi
    [[ x =~ x ]]
    ((rc == 0)) || lfm_wipe
    ((x == 0)) || set -x
    return $rc
}

lfm_mask() {
    local f=$1 v=$2 x=0 d i c b h=
    [[ $- == *x* ]] && x=1 && set +x
    d=$(printf 'funeos-lastfm embedded %s \0\0\0\0' "$f" | sha256sum)
    d=${d%% *}
    if [[ ! $d =~ ^[0-9a-f]{64}$ || ${#v} -gt 32 ]]; then
        echo "lfmkeys.sh: no 32 byte mask for $f" >&2
        ((x == 0)) || set -x
        return 1
    fi
    for ((i = 0; i < ${#v}; i++)); do
        printf -v c '%d' "'${v:i:1}"
        b=$((16#${d:i*2:2}))
        printf -v h '%s%02x' "$h" $((c ^ b))
    done
    lfm_m=$h
    v=
    c=
    ((x == 0)) || set -x
    return 0
}

lfm_load() {
    local p rc=0
    p=$(lfm_path)
    lfm_read "$p" || rc=$?
    if ((rc == 3)); then
        if [[ ${FUNEOS_LASTFM_NEED:-0} == 1 ]]; then
            echo "lfmkeys.sh: no $p, and this build needs the Last.fm pair" >&2
            return 1
        fi
        return 3
    fi
    return $rc
}

lfm_rows() {
    local m=$1 i j row out=
    for ((i = 0; i < 64; i += 16)); do
        row="   "
        for ((j = i; j < i + 16; j += 2)); do
            row+=" 0x${m:j:2},"
        done
        out+=$row$'\n'
    done
    printf '%s' "$out"
}

lfm_write_src() {
    local dst=$1 x=0 rc=0 mk ms n=32 t tmp
    lfm_load || rc=$?
    ((rc == 0 || rc == 3)) || return 1
    [[ $- == *x* ]] && x=1 && set +x
    if ((rc == 0)); then
        lfm_mask key "$lfm_k" && mk=$lfm_m && lfm_mask secret "$lfm_s" && ms=$lfm_m || {
            lfm_wipe
            ((x == 0)) || set -x
            return 1
        }
    else
        mk=$(printf '%064d' 0)
        ms=$mk
        n=0
    fi
    lfm_wipe
    t="#include <cstddef>"$'\n\n'"namespace fd {"$'\n\n'
    t+="extern const unsigned char kScrobLfmKey[32] = {"$'\n'"$(lfm_rows "$mk")"$'\n'"};"$'\n'
    t+="extern const unsigned char kScrobLfmSecret[32] = {"$'\n'"$(lfm_rows "$ms")"$'\n'"};"$'\n'
    t+="extern const size_t kScrobLfmKeyLen = $n;"$'\n'"extern const size_t kScrobLfmSecretLen = $n;"$'\n\n'"}"$'\n'
    mk=
    ms=
    tmp=$dst.$$.tmp
    if ! (umask 077 && printf '%s' "$t" > "$tmp"); then
        t=
        rm -f "${tmp:?}"
        ((x == 0)) || set -x
        echo "lfmkeys.sh: $tmp not written" >&2
        return 1
    fi
    t=
    if cmp -s "$tmp" "$dst"; then
        rm -f "${tmp:?}"
    else
        mv -f "$tmp" "$dst" || {
            rm -f "${tmp:?}"
            ((x == 0)) || set -x
            echo "lfmkeys.sh: $dst not written" >&2
            return 1
        }
    fi
    ((x == 0)) || set -x
    chmod 600 "$dst" || { echo "lfmkeys.sh: $dst not made 0600" >&2; return 1; }
    if ((n == 0)); then
        echo "lastfm: no pair in this build, no Last.fm sign in on the player"
    else
        echo "lastfm: pair embedded"
    fi
    return 0
}

lfm_scan() {
    local x=0 rc=0 hits g=(grep)
    if [[ ${LFM_SUDO:-0} == 1 ]]; then
        sudo -n true || { echo "lfmkeys.sh: no sudo for the scan of $*" >&2; return 1; }
        g=(sudo -n grep)
    fi
    lfm_load || rc=$?
    ((rc == 0)) || {
        ((rc != 3)) || echo "lfmkeys.sh: no Last.fm pair to scan for" >&2
        return 1
    }
    [[ $- == *x* ]] && x=1 && set +x
    hits=$(printf '%s\n%s\n' "$lfm_k" "$lfm_s" | "${g[@]}" -rlF -D skip -f - -- "$@" 2> /dev/null) || rc=$?
    lfm_wipe
    ((x == 0)) || set -x
    if ((rc == 0)); then
        echo "lfmkeys.sh: the raw Last.fm pair is in: $(printf '%s' "$hits" | tr '\n' ' ')" >&2
        return 1
    fi
    ((rc == 1)) || { echo "lfmkeys.sh: the scan of $* could not read every file" >&2; return 1; }
    return 0
}

lfm_holds() {
    local f=$1 x=0 rc=0 mk ms hits nk ns r=(od)
    [[ ${LFM_SUDO:-0} != 1 ]] || r=(sudo -n od)
    lfm_load || rc=$?
    ((rc == 0)) || return 1
    [[ $- == *x* ]] && x=1 && set +x
    lfm_mask key "$lfm_k" && mk=$lfm_m && lfm_mask secret "$lfm_s" && ms=$lfm_m || {
        lfm_wipe
        ((x == 0)) || set -x
        return 1
    }
    lfm_wipe
    mk=$(sed 's/../ &/g' <<< "$mk")
    ms=$(sed 's/../ &/g' <<< "$ms")
    hits=$("${r[@]}" -An -v -tx1 -- "$f" | tr -d '\n' | grep -oF -f <(printf '%s\n%s\n' "$mk" "$ms")) || hits=
    nk=$(grep -cxF -f <(printf '%s\n' "$mk") <<< "$hits") || nk=0
    ns=$(grep -cxF -f <(printf '%s\n' "$ms") <<< "$hits") || ns=0
    hits=
    [[ $nk == 1 && $ns == 1 ]] || rc=1
    mk=
    ms=
    ((x == 0)) || set -x
    ((rc == 0)) || echo "lfmkeys.sh: $f does not hold the masked Last.fm pair" >&2
    return $rc
}

lfm_scan_stage() {
    local d=$1 g=$2 e=0
    [[ ${FUNEOS_LASTFM_NEED:-0} == 1 ]] || return 0
    lfm_scan "$d" || return 1
    if [[ -f $d/usr/bin/funeos ]]; then
        e=1
    elif [[ ${LFM_SUDO:-0} == 1 ]] && sudo -n test -f "$d/usr/bin/funeos"; then
        e=1
    fi
    if ((e)) && [[ -f $g ]]; then
        lfm_holds "$d/usr/bin/funeos" || return 1
    fi
    echo "lastfm: stage $d scanned"
    return 0
}
