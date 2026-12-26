#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

use='usage: drawpath.sh PLAYER_DIR [--list] [--from FILE [--by-category]]'
(($# >= 1)) || { echo "$use" >&2; exit 2; }
dir=$1 list=0 from= bycat=0
shift
while (($#)); do
    case $1 in
    --list) list=1 ;;
    --from)
        (($# >= 2)) || { echo "$use" >&2; exit 2; }
        from=$2
        shift
        ;;
    --by-category) bycat=1 ;;
    *) echo "$use" >&2; exit 2 ;;
    esac
    shift
done
[[ ($list == 0 || -z $from) && ($bycat == 0 || -n $from) ]] || { echo "$use" >&2; exit 2; }
[[ -d $dir ]] || { echo "drawpath.sh: $dir is not a dir" >&2; exit 2; }
top=$(cd "$dir" && pwd)
rec=$top/tools/drawpath.txt
((list)) || [[ -f $rec ]] || { echo "drawpath.sh: no $rec" >&2; exit 2; }
[[ -z $from || -f $from ]] || { echo "drawpath.sh: no $from" >&2; exit 2; }

cats=(paint retained owner target direct hooks raster board backend route gl)
closed=(board)
rules=(
    'paint walk - - (^|[^A-Za-z0-9_])OpKind::Paint([^A-Za-z0-9_]|$)'
    'retained walk - - (^|[^A-Za-z0-9_])(retained\(|RetainedOps([^A-Za-z0-9_]|$)|paint\(const Op&)'
    'owner ui twins - (^|[^A-Za-z0-9_])(LayerBlock::|move_block\(|OpFamily::|kLayer[A-Z][A-Za-z0-9_]*([^A-Za-z0-9_]|$)|gl::[A-Z][A-Za-z0-9_]*([^A-Za-z0-9_]|$)|[a-z][a-z0-9_]*_src_([^A-Za-z0-9_]|$))'
    'owner ui notwins - (==|!=)[[:space:]]*&[A-Za-z0-9_.>-]*_src_([^A-Za-z0-9_]|$)|&[A-Za-z0-9_.>-]*_src_[[:space:]]*(==|!=)'
    'target uinocpu - - (\.|->)(draw_target|warp_target|turn_target|screen|last)\(\)|(\.|->)(present|present_warp|present_turn|begin_full|begin_cover)\('
    'target app - - (\.|->)(draw_target|warp_target|turn_target)\(\)|(\.|->)(present|present_warp|present_turn|begin_full|begin_cover)\('
    'direct uiapp - - (^|[^A-Za-z0-9_])backend_\.direct\('
    'hooks uiapp - - (^|[^A-Za-z0-9_])(begin|bind)\(const Frame&[^)]*\)[^;{]*override([^A-Za-z0-9_]|$)|(^|[^A-Za-z0-9_])(gpu|after)\(Presenter&[^)]*\)[^;{]*override([^A-Za-z0-9_]|$)|(^|[^A-Za-z0-9_])cpu\(\)[^;{]*override([^A-Za-z0-9_]|$)|(^|[^A-Za-z0-9_])o\.(cpu|cold|hold_cpu|sole|cpu_run_uploads|probe)[[:space:]]*=([^=]|$)'
    'raster raster - - (^|[^A-Za-z0-9_])frame_draw(_ops)?\('
    'board ui - - ^[[:space:]]*#[[:space:]]*(el)?if(n?def)?([^A-Za-z0-9_].*)?[^A-Za-z0-9_](FD_BOARD_[A-Z0-9_]+|FD_NET|FD_PREFETCH)([^A-Za-z0-9_]|$)'
    'backend backend - ^[[:space:]]*#[[:space:]]*include[[:space:]]+"(backend|glbackend|gllower|glroles|frame|palette|tokens|tokens-[a-z0-9_-]*)\.h" ^[[:space:]]*#[[:space:]]*include[[:space:]]+"([a-z0-9_-]+)\.h"'
    'gl owner - - ^[[:space:]]*#[[:space:]]*(el)?if(n?def)?([^A-Za-z0-9_].*)?[^A-Za-z0-9_]FD_GL([^A-Za-z0-9_]|$)'
    'gl owner - - (^|[^A-Za-z0-9_])(kG(l|pu)[A-Z][A-Za-z0-9_]*|Backend::k[A-Z][A-Za-z0-9_]*|gpu_p_|gl::[A-Za-z][A-Za-z0-9_]*|nav_held_|board::kBackend)([^A-Za-z0-9_]|$)|(^|[^A-Za-z0-9_])backend_\.(upload|write|wrote|fit|spend|paint_ahead|paint_unspent|paint_since|rest_warm|spans)\('
    'gl ui forms - (^|[^A-Za-z0-9_])[a-z][a-z0-9_]*_ops\(|(\.|->)add\(OpKind::'
    'gl glroles roles - ^[[:space:]]+[A-Za-z_][A-Za-z0-9_]*'
)
backend=(ui/backend.h ui/cpubackend.cpp ui/glbackend.h ui/glbackend.cpp ui/gllower.h ui/gllower.cpp ui/glroles.h)
twins=(source twin key refused mix_recipe page_twin op_key evicted)
forms=(App::over_land_post App::np_pose_show)
glboards=(board/a105.h board/dx160.h board/a30.h board/m500.h)
allowset=(
    'target ui/setuppage.cpp SetupPage::frame 1'
    'target ui/recoverypage.cpp RecoveryPage::frame 3'
    'target ui/glbackend.cpp GlBackend::part_paint 1'
    'raster ui/glbackend.cpp GlBackend::part_paint 1'
    'raster ui/app.cpp App::pd_reference 1'
    'raster ui/app.cpp App::shot_pivot_cpu 1'
    'raster ui/app.cpp App::shot_np_flatten 1'
    'raster ui/app.cpp App::shot_move_cpu 1'
    'board ui/tokens.h - 7'
    'board ui/app.cpp App::power_items 1'
    'board ui/app.cpp App::reboot_offered 1'
    'board ui/app.cpp App::dialog_act 2'
    'board ui/app.cpp App::settings_info 2'
    'board ui/app.cpp App::settings_act 1'
    'board ui/app.cpp App::row_group 1'
    'board ui/app.cpp App::open_reboot_sheet 1'
    'board ui/app.cpp App::close_row_sheet 1'
    'board ui/app.cpp App::row_accept 1'
    'board ui/app.cpp App::style_ask 1'
    'board ui/app.h - 1'
    'board ui/app.h App 5'
    'board ui/settings.cpp key_sub 1'
    'board ui/settings.cpp SettingsPage::listed_rows 2'
    'board ui/settings.cpp SettingsPage::act_of 1'
    'board ui/settings.h SettingsInfo 2'
    'board ui/settings.h SettingsPage 2'
    'board ui/devclass.cpp DevTree::cls_setting 2'
    'board ui/devclass.cpp DevTree::cls_dialog 1'
    'board ui/devtree.cpp DevTree::Surf::dialog_scope 1'
    'board ui/devtree.cpp DevTree::Surf::row_opener 1'
    'route board/a105.h Lost 1'
    'route board/a105.h NotUp 1'
    'route board/dx160.h Part 1'
    'route board/m500.h Part 1'
)

declare -A iscat=() isclosed=() ceil=()
for c in "${cats[@]}"; do
    iscat[$c]=1
done
for c in "${closed[@]}"; do
    isclosed[$c]=1
done
need=()
for f in "${backend[@]}"; do
    need+=("$f"$'\t'-)
done
for f in "${twins[@]}"; do
    need+=(ui/app.cpp$'\t'"App::Twins::$f")
done
for f in "${forms[@]}"; do
    need+=(ui/app.cpp$'\t'"$f")
done
need+=(ui/backend.h$'\t'ShowOpts ui/app.h$'\t''struct Twins'
    ui/glroles.h$'\t''enum Key' ui/glroles.h$'\t''enum MoveKey')
for a in "${allowset[@]}"; do
    read -r c f an n <<< "$a"
    key="$c|$f|$an"
    ceil[$key]=$n
    need+=("$f"$'\t'"$an")
done

gk=$(grep -m 1 -E '^[[:space:]]*enum class GlKey[[:space:]]*\{[^}]*\}' "$top/board/glkinds.h" 2> /dev/null || true)
gk=${gk#*\{} gk=${gk%%\}*}
glkeys=()
IFS=', ' read -r -a glkeys <<< "$gk"
((${#glkeys[@]})) || { echo "drawpath.sh: no enum class GlKey in board/glkinds.h" >&2; exit 2; }
for k in "${glkeys[@]}"; do
    [[ $k =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]] || { echo "drawpath.sh: bad GlKey $k in board/glkinds.h" >&2; exit 2; }
done

files=()
while IFS= read -r -d '' f; do
    files+=("$f")
done < <(find "$top" \( -name out -o -name 'out-*' -o -name cache -o -name work -o -name .git \) -prune -o \
    -type f \( -name '*.cpp' -o -name '*.h' \) -print0 | sort -z)
((${#files[@]})) || { echo "drawpath.sh: no sources under $top" >&2; exit 2; }

t=$(mktemp "${TMPDIR:-/tmp}/drawpath.XXXXXX")
trap 'rm -f "${t:?}"' EXIT
DP_TOP=$top DP_CATS="${cats[*]}" DP_RULES=$(printf '%s\n' "${rules[@]}") DP_BACKEND="${backend[*]}" \
    DP_FORMS="${forms[*]}" DP_KEYS="${glkeys[*]}" DP_GLBOARDS="${glboards[*]}" DP_NEED=$(printf '%s\n' "${need[@]}") awk '
    function trim(s) {
        sub(/^[[:space:]]+/, "", s)
        sub(/[[:space:]]+$/, "", s)
        return s
    }
    function inset(r, s,    u, a) {
        u = (r ~ /^ui\/[^\/]+\.(cpp|h)$/)
        a = (r ~ /^app\/[^\/]+\.(cpp|h)$/)
        if (s == "walk")
            return 1
        if (s == "ui")
            return u
        if (s == "uinocpu")
            return u && r != "ui/cpubackend.cpp"
        if (s == "owner")
            return u && !(r in back) && r != "ui/frame.h" && r != "ui/frame.cpp"
        if (s == "glroles")
            return r == "ui/glroles.h"
        if (s == "backend")
            return (r in back)
        if (s == "app")
            return a
        if (s == "uiapp")
            return u || a
        if (s == "raster")
            return (u || a) && r != "ui/frame.h" && r != "ui/frame.cpp" && r != "ui/cpubackend.cpp"
        return 0
    }
    function inscope(s, i) {
        if (s == "-")
            return 1
        if (s == "twins")
            return index(an[i], "App::Twins::") == 1
        if (s == "notwins")
            return index(an[i], "App::Twins::") != 1
        if (s == "forms")
            return (an[i] in isform) && i > ah[i]
        if (s == "roles")
            return inr[i]
        return 0
    }
    function head(s,    t, p, i, j) {
        if (s !~ /^[A-Za-z_]/ || s ~ /^(public|private|protected)[[:space:]]*:/ ||
            s ~ /^(namespace|using|static_assert|extern|typedef)([^A-Za-z0-9_]|$)/ ||
            s ~ /^template[[:space:]]*<.*>[[:space:]]*$/)
            return ""
        t = s
        sub(/[[:space:]]+$/, "", t)
        if (t ~ /;$/)
            return ""
        if (match(t, /^(struct|class|union|enum)[[:space:]]+((class|struct)[[:space:]]+)?[A-Za-z_][A-Za-z0-9_:]*/)) {
            p = substr(t, 1, RLENGTH)
            sub(/^(struct|class|union|enum)[[:space:]]+((class|struct)[[:space:]]+)?/, "", p)
            sub(/:+$/, "", p)
            return p
        }
        i = index(t, "(")
        if (!i)
            return ""
        j = index(t, "[")
        if (j && j < i)
            i = j
        j = index(t, "=")
        if (j && j < i)
            i = j
        p = substr(t, 1, i - 1)
        sub(/[[:space:]]+$/, "", p)
        return match(p, /[A-Za-z_~][A-Za-z0-9_:~]*$/) ? substr(p, RSTART, RLENGTH) : ""
    }
    function glif(s) {
        if (s !~ /(^|[^A-Za-z0-9_])FD_GL([^A-Za-z0-9_]|$)/)
            return 0
        if (s ~ /^[[:space:]]*#[[:space:]]*ifndef/ ||
            s ~ /![[:space:]]*(defined[[:space:]]*\(?[[:space:]]*)?FD_GL([^A-Za-z0-9_]|$)/)
            return 2
        return 1
    }
    function hit(c, a, i) {
        if ((c SUBSEP i) in ha)
            return
        ha[c SUBSEP i] = a
        nh++
    }
    function done(    i, k, r, s, t, cur, b, d, m, o, x, p, q, st, pc, ok, cnt) {
        cur = "-"
        b = 0
        for (i = 1; i <= n; i++) {
            hd[i] = head(ln[i])
            if (hd[i] != "") {
                cur = hd[i]
                b = i
                if ((rel SUBSEP cur) in need)
                    found[rel SUBSEP cur] = 1
            }
            an[i] = cur
            ah[i] = b
            inr[i] = 0
        }
        found[rel SUBSEP "-"] = 1
        for (i = 1; i < n; i++)
            if (hd[i + 1] != "" && ln[i] ~ /^[[:space:]]*#[[:space:]]*(if|elif|else|endif)/) {
                an[i] = hd[i + 1]
                ah[i] = i + 1
            }
        if (rel == "ui/glroles.h") {
            b = ""
            for (i = 1; i <= n; i++)
                if (b == "") {
                    if (ln[i] ~ /^enum (Key|MoveKey)([^A-Za-z0-9_]|$)/) {
                        b = substr(ln[i], 6)
                        sub(/[^A-Za-z0-9_].*$/, "", b)
                    }
                } else if (ln[i] ~ /^};/) {
                    found[rel SUBSEP "enum " b] = 1
                    b = ""
                } else
                    inr[i] = 1
        }
        if (inset(rel, "uiapp"))
            for (i = 1; i <= n; i++) {
                s = ln[i]
                while (match(s, /(^|[^A-Za-z0-9_])ShowOpts[ &]+[A-Za-z_][A-Za-z0-9_]*/)) {
                    t = substr(s, RSTART, RLENGTH)
                    s = substr(s, RSTART + RLENGTH)
                    sub(/^.*[ &]/, "", t)
                    if (t != "o")
                        printf "E\tdrawpath.sh: %s:%d names a ShowOpts %s, not o\n", rel, i, t
                }
            }
        if (inset(rel, "owner")) {
            for (i = 1; i <= n; i++) {
                s = ln[i]
                if (i < n && s ~ /(^|[^A-Za-z0-9_])(struct|class)[[:space:]]+[A-Za-z_]/ && s !~ /[{;]/)
                    s = s " " ln[i + 1]
                if (s !~ /(^|[^A-Za-z0-9_])(struct|class)[[:space:]]+[^;]*:[^;]*(^|[^A-Za-z0-9_])GlTwins([^A-Za-z0-9_]|$)/)
                    continue
                if (rel != "ui/app.h" || s !~ /^[[:space:]]*struct[[:space:]]+Twins[[:space:]]*:/) {
                    printf "E\tdrawpath.sh: %s:%d derives GlTwins outside ui/app.h struct Twins\n", rel, i
                    continue
                }
                found[rel SUBSEP "struct Twins"] = 1
                o = 0
                d = 0
                for (k = i; k <= n; k++) {
                    s = ln[k]
                    if (!o) {
                        p = index(s, "{")
                        if (!p)
                            continue
                        o = 1
                        d = 1
                        s = substr(s, p + 1)
                    }
                    t = s
                    x = gsub(/[{]/, "&", t)
                    m = gsub(/[}]/, "&", t)
                    if (x && s !~ /(^|[^A-Za-z0-9_])bad\(\)/)
                        printf "E\tdrawpath.sh: %s:%d struct Twins holds a body but bad()\n", rel, k
                    d += x - m
                    if (d <= 0)
                        break
                }
            }
            d = 0
            cnt = 0
            for (i = 1; i <= n; i++) {
                s = ln[i]
                if (s ~ /^[[:space:]]*#[[:space:]]*if/) {
                    x = glif(s)
                    d++
                    arm[d] = (x == 1)
                    els[d] = (x == 2)
                } else if (s ~ /^[[:space:]]*#[[:space:]]*elif/) {
                    if (d) {
                        x = glif(s)
                        arm[d] = (x == 1)
                        els[d] = els[d] || x == 2
                    }
                } else if (s ~ /^[[:space:]]*#[[:space:]]*else/) {
                    if (d)
                        arm[d] = els[d]
                } else if (s ~ /^[[:space:]]*#[[:space:]]*endif/) {
                    if (d)
                        d--
                } else
                    for (k = 1; k <= d; k++)
                        if (arm[k]) {
                            cnt++
                            break
                        }
            }
            if (cnt)
                printf "R\t%s\t%d\n", rel, cnt
        }
        if (rel ~ /^board\/[^\/]+\.h$/)
            for (i = 1; i <= n; i++) {
                if (ln[i] !~ /(^|[^A-Za-z0-9_])kGlRoutes\[\][[:space:]]*=/)
                    continue
                inits[rel]++
                p = 0
                for (k = i; k <= n; k++) {
                    s = (k == i) ? substr(ln[k], index(ln[k], "kGlRoutes")) : ln[k]
                    while (match(s, /GlRoute::[A-Za-z_][A-Za-z0-9_]*/)) {
                        t = substr(s, RSTART + 9, RLENGTH - 9)
                        s = substr(s, RSTART + RLENGTH)
                        p++
                        if (p <= nk)
                            found[rel SUBSEP gk[p]] = 1
                        if (t == "CpuFrame" || t == "CpuRun" || t == "CpuSession")
                            printf "X\troute\t%s\t%s\t%d\t%s\n", rel, (p <= nk ? gk[p] : "-"), k, trim(ln[k])
                    }
                    if (index(ln[k], "};"))
                        break
                }
                if (p != nk)
                    printf "E\tdrawpath.sh: %s:%d kGlRoutes has %d entries, GlKey has %d\n", rel, i, p, nk
                i = k
            }
        if (rel in back)
            for (i = 1; i <= n; i++) {
                s = ln[i]
                if (rel ~ /\.cpp$/)
                    x = match(s, /^[[:space:]]*(enum[[:space:]]+(class[[:space:]]+)?|struct[[:space:]]+|class[[:space:]]+|union[[:space:]]+)[A-Za-z_][A-Za-z0-9_]*[[:space:]]*($|[{]|final([^A-Za-z0-9_]|$)|:([^:]|$))/)
                else
                    x = match(s, /^[[:space:]]+(enum[[:space:]]+(class[[:space:]]+)?|struct[[:space:]]+|class[[:space:]]+|union[[:space:]]+)[A-Za-z_][A-Za-z0-9_]*[[:space:]]*($|[{]|final([^A-Za-z0-9_]|$)|:([^:]|$))/)
                if (x) {
                    t = substr(s, 1, RLENGTH)
                    sub(/^[[:space:]]*(enum[[:space:]]+(class[[:space:]]+)?|struct[[:space:]]+|class[[:space:]]+|union[[:space:]]+)/, "", t)
                    sub(/[^A-Za-z0-9_].*$/, "", t)
                    if (t in owner)
                        printf "E\tdrawpath.sh: %s:%d declares %s, an owner type of %s: rename one\n", rel, i, t, owner[t]
                }
                ok = 0
                q = 0
                while (!ok && match(substr(s, q + 1), /[A-Za-z_][A-Za-z0-9_]*/)) {
                    st = q + RSTART
                    t = substr(s, st, RLENGTH)
                    q = st + RLENGTH - 1
                    if (!(t in owner))
                        continue
                    pc = st > 1 ? substr(s, st - 1, 1) : " "
                    if (pc ~ /[A-Za-z0-9_:]/ && !(st > 4 && substr(s, st - 4, 4) == "fd::"))
                        continue
                    if (s ~ ("(^|[^A-Za-z0-9_])(enum|struct|class|union)[[:space:]]+(class[[:space:]]+)?" t "([^A-Za-z0-9_]|$)") ||
                        s ~ ("^[[:space:]]*" t "[[:space:]]*(=|,|$)"))
                        continue
                    ok = 1
                }
                if (ok)
                    hit("backend", an[i], i)
            }
        for (r = 1; r <= nr; r++) {
            if (!inset(rel, rset[r]))
                continue
            for (i = 1; i <= n; i++)
                if (ln[i] ~ rre[r] && (rless[r] == "" || ln[i] !~ rless[r]) && inscope(rscope[r], i))
                    hit(rcat[r], rcat[r] == "gl" ? "*" : an[i], i)
        }
        if (nh)
            for (i = 1; i <= n; i++)
                for (k = 1; k <= nc; k++)
                    if ((cl[k] SUBSEP i) in ha)
                        printf "X\t%s\t%s\t%s\t%d\t%s\n", cl[k], rel, ha[cl[k] SUBSEP i], i, trim(ln[i])
        delete ha
        nh = 0
    }
    BEGIN {
        top = ENVIRON["DP_TOP"]
        nc = split(ENVIRON["DP_CATS"], cl, " ")
        for (i = 1; i <= nc; i++)
            iscat[cl[i]] = 1
        split("walk ui uinocpu owner glroles backend app uiapp raster", f, " ")
        for (i in f)
            isset[f[i]] = 1
        split("- twins notwins forms roles", f, " ")
        for (i in f)
            isscope[f[i]] = 1
        nr = split(ENVIRON["DP_RULES"], f, "\n")
        for (i = 1; i <= nr; i++) {
            if (!match(f[i], /^[^ ]+ [^ ]+ [^ ]+ [^ ]+ /)) {
                printf "E\tdrawpath.sh: bad rule %d: %s\n", i, f[i]
                continue
            }
            rre[i] = substr(f[i], RLENGTH + 1)
            split(substr(f[i], 1, RLENGTH - 1), g, " ")
            rcat[i] = g[1]
            rset[i] = g[2]
            rscope[i] = g[3]
            rless[i] = (g[4] == "-") ? "" : g[4]
            if (rre[i] == "" || !(g[1] in iscat) || !(g[2] in isset) || !(g[3] in isscope))
                printf "E\tdrawpath.sh: bad rule %d: %s\n", i, f[i]
        }
        split(ENVIRON["DP_BACKEND"], f, " ")
        for (i in f)
            back[f[i]] = 1
        split(ENVIRON["DP_FORMS"], f, " ")
        for (i in f)
            isform[f[i]] = 1
        nk = split(ENVIRON["DP_KEYS"], gk, " ")
        ngb = split(ENVIRON["DP_GLBOARDS"], gb, " ")
        m = split(ENVIRON["DP_NEED"], f, "\n")
        for (i = 1; i <= m; i++) {
            split(f[i], g, "\t")
            need[g[1] SUBSEP g[2]] = 1
        }
        for (i = 1; i < ARGC; i++) {
            r = substr(ARGV[i], length(top) + 2)
            if (!inset(r, "owner") || r !~ /\.h$/)
                continue
            while ((getline s < ARGV[i]) > 0)
                if (match(s, /^(class|struct)[[:space:]]+[A-Za-z_][A-Za-z0-9_]*/)) {
                    t = substr(s, 1, RLENGTH)
                    sub(/^(class|struct)[[:space:]]+/, "", t)
                    if (!(t in owner))
                        owner[t] = r
                }
            close(ARGV[i])
        }
    }
    FNR == 1 {
        if (NR > 1)
            done()
        rel = substr(FILENAME, length(top) + 2)
        n = 0
    }
    {
        ln[++n] = $0
    }
    END {
        if (NR)
            done()
        for (k in need)
            if (!(k in found)) {
                split(k, p, SUBSEP)
                if (p[2] == "-")
                    printf "E\tdrawpath.sh: no %s\n", p[1]
                else
                    printf "E\tdrawpath.sh: no %s in %s\n", p[2], p[1]
            }
        for (k = 1; k <= ngb; k++)
            if (inits[gb[k]] != 1)
                printf "E\tdrawpath.sh: %s has %d kGlRoutes initializers, not 1\n", gb[k], inits[gb[k]]
    }
' "${files[@]}" > "$t" || { echo "drawpath.sh: awk failed" >&2; exit 2; }

declare -A cnt=() row=() base=() seen=() now=()
hk=() hn=() ht=() regions=()
bad=0
while IFS=$'\t' read -r ty a b c d e; do
    case $ty in
    E)
        echo "$a" >&2
        bad=1
        ;;
    R) regions+=("$a $b") ;;
    X)
        key="$a|$b|$c"
        cnt[$key]=$((${cnt[$key]:-0} + 1))
        hk+=("$key") hn+=("$d") ht+=("$e")
        ;;
    esac
done < "$t"
((bad == 0)) || exit 2
if ((${#regions[@]})); then
    r=$(printf '%s, ' "${regions[@]}")
    echo "drawpath.sh: gl regions: ${r%, }" >&2
else
    echo "drawpath.sh: gl regions: none" >&2
fi

rows() {
    local file=$1 mode=$2 line k c f a n key
    while IFS= read -r line || [[ -n $line ]]; do
        [[ -n $line ]] || continue
        IFS='|' read -r k c f a n <<< "$line"
        if [[ $line != *'|'*'|'*'|'*'|'* || ($k != ratchet && $k != allow) || -z $c || -z ${iscat[$c]:-} || -z $f ||
            -z $a || ! $n =~ ^[1-9][0-9]*$ ]]; then
            echo "drawpath.sh: bad row in $file: $line" >&2
            exit 2
        fi
        key="$c|$f|$a"
        if [[ $mode == base ]]; then
            ((bycat)) || c="$c|$f"
            base[$c]=$((${base[$c]:-0} + n))
            continue
        fi
        [[ -z ${row[$key]:-} ]] || { echo "drawpath.sh: drawpath.txt lists a row twice: $line" >&2; exit 2; }
        if [[ $k == allow && -z ${ceil[$key]:-} ]]; then
            echo "drawpath.sh: drawpath.txt has an allow row outside the allow set: $line" >&2
            exit 2
        fi
        if [[ $k == ratchet && -n ${ceil[$key]:-} ]]; then
            echo "drawpath.sh: drawpath.txt has a ratchet row on an allow anchor: $line" >&2
            exit 2
        fi
        if [[ $k == ratchet && -n ${isclosed[$c]:-} ]]; then
            echo "drawpath.sh: drawpath.txt has a ratchet row in closed category $c: $line" >&2
            exit 2
        fi
        row[$key]=$n
    done < "$file"
    return 0
}

fail=0
mapfile -t keys < <(printf '%s\n' "${!ceil[@]}" | sort)
for key in "${keys[@]}"; do
    n=${cnt[$key]:-0} m=${ceil[$key]}
    if ((n > m)); then
        c=${key%%|*} r=${key#*|}
        echo "drawpath.sh: ${r%%|*} ${r#*|} $c has $n lines, its ceiling is $m" >&2
        fail=1
    fi
done
if ((list)); then
    for i in "${!hk[@]}"; do
        key=${hk[$i]} c=${hk[$i]%%|*}
        [[ -n ${isclosed[$c]:-} && -z ${ceil[$key]:-} ]] || continue
        r=${key#*|}
        echo "drawpath.sh: ${r%%|*}:${hn[$i]} $c ${r#*|}: ${ht[$i]} (closed category)" >&2
        fail=1
    done
    out=()
    for key in "${!cnt[@]}"; do
        k=ratchet
        [[ -z ${ceil[$key]:-} ]] || k=allow
        out+=("$k|$key|${cnt[$key]}")
    done
    ((${#out[@]} == 0)) || printf '%s\n' "${out[@]}" | sort
    exit "$fail"
fi

rows "$rec" rec
for i in "${!hk[@]}"; do
    key=${hk[$i]}
    n=$((${seen[$key]:-0} + 1)) m=${row[$key]:-0}
    seen[$key]=$n
    if ((n > m)); then
        c=${key%%|*} r=${key#*|}
        echo "drawpath.sh: ${r%%|*}:${hn[$i]} $c ${r#*|}: ${ht[$i]}" >&2
        fail=1
    fi
done
mapfile -t keys < <(printf '%s\n' "${!row[@]}" | sort)
for key in "${keys[@]}"; do
    [[ -n $key ]] || continue
    n=${cnt[$key]:-0} m=${row[$key]}
    if ((n != m)); then
        c=${key%%|*} r=${key#*|}
        echo "drawpath.sh: ${r%%|*} ${r#*|} $c has $n lines, drawpath.txt says $m" >&2
        fail=1
    fi
done
if [[ -n $from ]]; then
    rows "$from" base
    for key in "${!cnt[@]}"; do
        c=${key%%|*} r=${key#*|}
        ((bycat)) || c="$c|${r%%|*}"
        now[$c]=$((${now[$c]:-0} + ${cnt[$key]}))
    done
    mapfile -t keys < <(printf '%s\n' "${!now[@]}" | sort)
    for c in "${keys[@]}"; do
        [[ -n $c ]] || continue
        n=${now[$c]} m=${base[$c]:-0}
        ((n > m)) || continue
        if ((bycat)); then
            echo "drawpath.sh: $c has $n lines over all files, $from has $m" >&2
        else
            echo "drawpath.sh: ${c#*|} ${c%%|*} has $n lines, $from has $m" >&2
        fi
        fail=1
    done
fi
exit "$fail"
