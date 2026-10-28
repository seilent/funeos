BEGIN {
    k = "MemFree: MemAvailable: Buffers: Cached: Active(file): Inactive(file): Mlocked: AnonPages: Shmem: Slab: "
    split(k "SUnreclaim:", mk, " ")
    for (i in mk) mwant[mk[i]] = 1
}
function memblock(    k) {
    if (!("MemFree:" in mi)) return
    if (!mfn++) for (k in mi) mfirst[k] = mi[k]
    if (mfn == 1 || mi["MemFree:"] < mmin["MemFree:"]) for (k in mi) mmin[k] = mi[k]
    for (k in mi) delete mi[k]
}
function memline(what, m,    f) {
    f = "meminfo %s: MemFree %d kB, MemAvailable %d kB, Cached %d kB (file lru %d kB), Buffers %d kB, "
    f = f "AnonPages %d kB, Mlocked %d kB, Shmem %d kB, Slab %d kB (unreclaimable %d kB)\n"
    printf f, what, m["MemFree:"], m["MemAvailable:"], m["Cached:"], m["Active(file):"] + m["Inactive(file):"],
        m["Buffers:"], m["AnonPages:"], m["Mlocked:"], m["Shmem:"], m["Slab:"], m["SUnreclaim:"]
}
$1 == "U" { memblock(); up = $2; n++; seen_bt = 0; anon_bt = 0 }
$1 in mwant { mi[$1] = $2 }
$1 == "cpu" {
    busy = $2 + $3 + $4 + $7 + $8; tot = busy + $5 + $6
    if (pt) { db = busy - pb; dt = tot - pt; if (dt > 0) { p = 100 * db / dt; if (p > maxsys) maxsys = p; sumsys += p; ns++ } }
    pb = busy; pt = tot
}
$1 == "MemFree:" { if (!minfree || $2 < minfree) minfree = $2 }
$1 == "T" {
    name = $3; gsub(/[()]/, "", name); tid = $2
    comm[tid] = name; cpu[tid] = $15 + $16; maj[tid] = $13
}
$1 == "P" { k = $2 "[" $3 "]"; if (!(k in p0)) p0[k] = $5 + $6; pcpu[k] = $5 + $6 - p0[k] }
$1 == "V" { if (!vn++) v0 = $2; else if ($2 != v0) vch++ ; vlast = $2 }
$1 == "A" && $2 == "funeos" { a = $3; if (a > peak) peak = a; if (a > peak2) peak2 = a; fl = a }
$1 == "A" && $2 != "funeos" { anon_bt += $3; if (fl + anon_bt > peak2) peak2 = fl + anon_bt }
$1 == "L" {
    for (i = 2; i < NF; i += 2) lv[$i] = $(i + 1)
    raw = lv["anon"] + lv["swap"]
    if (raw > lraw) lraw = raw
    if (!ln++ || lv["net"] > lnet) { lnet = lv["net"]; lcharge = lv["charge"] }
    if (mode == "soak" && up - t0 >= scan) {
        st = up - t0 - scan; b = int(st / 600)
        if (!(b in bmin) || lv["net"] < bmin[b]) bmin[b] = lv["net"]
        if (b > blast) blast = b
        sn++; sat[sn] = st; snet[sn] = lv["net"]
    }
}
function median(v, n,    i, j, x, w) {
    for (i = 1; i <= n; i++) w[i] = v[i]
    for (i = 2; i <= n; i++) { x = w[i]; for (j = i - 1; j > 0 && w[j] > x; j--) w[j + 1] = w[j]; w[j + 1] = x }
    return n % 2 ? w[(n + 1) / 2] : (w[n / 2] + w[n / 2 + 1]) / 2
}
END {
    memblock()
    el = up - t0; if (el <= 0) el = 1
    printf "elapsed %.0f s, %d samples\n", el, n
    total = 0
    for (t in cpu) {
        c = 100 * cpu[t] / hz / el; total += c
        printf "thread %-12s %6.2f%% cpu, %d major faults\n", comm[t], c, maj[t]
        if (comm[t] == "fd-output") { outmaj = maj[t]; outseen = 1 }
    }
    for (p in pcpu) { c = 100 * pcpu[p] / hz / el; total += c; printf "process %-11s %6.2f%% cpu\n", p, c }
    printf "cpu sum %.1f%%, system busy avg %.1f%% max %.1f%% per sample\n", total, ns ? sumsys / ns : 0, maxsys
    printf "funeos peak anon %d kB, with the Bluetooth daemons %d kB, MemFree min %d kB\n", peak, peak2, minfree
    if ("MemAvailable:" in mfirst) { memline("at the first sample", mfirst); memline("at the MemFree min", mmin) }
    if (ln)
        printf "ledger %d samples, peak raw %d kB, peak net %d kB, charge %d kB at the net peak\n", ln, lraw, lnet,
            lcharge
    printf "gate cpu sum under 85%%: %s\n", total < 85 ? "pass" : "FAIL"
    printf "gate output thread major faults 0: %s\n", !outseen ? "n/a (no output thread)" : outmaj == 0 ? "pass" : "FAIL"
    if (vn) printf "mixer Left Playback Volume %s at the start, %s at the end, %d samples changed\n", v0, vlast, vch
    if (mode == "none" || mode == "dac")
        printf "gate G1 (peak anon at most 14730 kB): %s\n", lib == "10k" ? (peak <= 14730 ? "pass" : "FAIL") : "n/a at 50k"
    else if (mode != "soak")
        printf "gate G2 (peak anon plus row 18 at most C - 2 MiB): %d kB, C not measured\n", peak2
    if (mode == "soak") {
        nb = 0; sx = 0; sy = 0; sxx = 0; sxy = 0
        for (b = 0; b <= blast; b++) {
            if (!(b in bmin)) continue
            x = (b * 600 + 300) / 3600; nb++; sx += x; sy += bmin[b]; sxx += x * x; sxy += x * bmin[b]
        }
        slope = nb > 1 && nb * sxx - sx * sx > 0 ? (nb * sxy - sx * sy) / (nb * sxx - sx * sx) : 0
        nf = 0; nl = 0
        for (i = 1; i <= sn; i++) {
            if (sat[i] < 1800) fv[++nf] = snet[i]
            if (sat[i] >= sat[sn] - 1800) lvv[++nl] = snet[i]
        }
        m0 = nf ? median(fv, nf) : 0; m1 = nl ? median(lvv, nl) : 0
        d = m1 - m0; if (d < 0) d = -d
        printf "soak %d blocks of 10 min, slope %.0f kB/h, first 30 min median %d kB, last 30 min median %d kB\n", nb,
            slope, m0, m1
        printf "gate soak (slope at most 1024 kB/h, medians within 2048 kB): %s\n",
            (nb > 1 && slope <= 1024 && d <= 2048) ? "pass" : "FAIL"
    }
}