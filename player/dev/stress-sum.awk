$1 == "U" { up = $2; n++; seen_bt = 0; anon_bt = 0 }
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
}
END {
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
    if (ln)
        printf "ledger %d samples, peak raw %d kB, peak net %d kB, charge %d kB at the net peak\n", ln, lraw, lnet,
            lcharge
    printf "gate cpu sum under 85%%: %s\n", total < 85 ? "pass" : "FAIL"
    printf "gate output thread major faults 0: %s\n", !outseen ? "n/a (no output thread)" : outmaj == 0 ? "pass" : "FAIL"
    if (vn) printf "mixer Left Playback Volume %s at the start, %s at the end, %d samples changed\n", v0, vlast, vch
    if (mode == "none" || mode == "dac")
        printf "gate G1 (peak anon at most 14730 kB): %s\n", lib == "10k" ? (peak <= 14730 ? "pass" : "FAIL") : "n/a at 50k"
    else
        printf "gate G2 (peak anon plus row 18 at most C - 2 MiB): %d kB, C not measured\n", peak2
}