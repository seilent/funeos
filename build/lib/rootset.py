import os
import re
import subprocess
import sys

rootfs, out, variant, deleted_file, manifest = sys.argv[1:6]
orphans = sys.argv[6:] == ["--orphans"]
image_root = sys.argv[7] if sys.argv[6:7] == ["--image"] and len(sys.argv) == 8 else None

STAGE_ROOTS = [
    "init", "sbin/init", "bin/sh", "etc/init.d/rcS", "etc/init.d/rcK",
    "etc/init.d/S05adb", "sbin/usb_adb_enable.sh", "etc/init.d/S92_03_start_music_player", "usr/bin/funeos.sh", "usr/bin/funeos",
    "usr/bin/funeos-fbmsg", "usr/bin/funeos-fatck", "usr/bin/funeos-syncfs", "usr/bin/funeos-flock",
    "usr/bin/funeos-fwsig", "usr/bin/adbd", "usr/bin/adbon", "sbin/hwclock",
    "sbin/watchdog", "bin/mount", "bin/umount", "sbin/reboot", "sbin/poweroff", "bin/kill", "usr/bin/tail",
    "bin/dd", "usr/bin/od", "usr/bin/tr", "usr/bin/head", "bin/sed", "bin/grep", "usr/bin/killall", "usr/bin/setsid",
    "bin/sleep", "bin/cat", "bin/mkdir", "bin/ln", "bin/rm", "bin/ls", "usr/bin/awk", "usr/bin/mkfifo", "bin/pidof",
    "bin/chown", "bin/chmod",
    "usr/bin/md5sum", "usr/bin/find", "usr/bin/wc", "bin/dmesg", "usr/bin/nohup", "sbin/mkdosfs",
    "sbin/e2fsck", "sbin/mke2fs", "usr/bin/printf", "usr/bin/flock",
]
STAGE_MARKERS = {"etc/funeos/norefill", "etc/funeos/touchfb", "usr/bin/funeos-early"}
A105_ROOTS = STAGE_ROOTS + [
    "etc/init.d/S10_a105_early", "etc/init.d/S93_a105_stockcopy", "bin/nice",
    "usr/bin/funeos-abrefill", "usr/bin/funeos-wdt", "usr/bin/umtprd", "sbin/mdev",
    "usr/libexec/funeos-wifi/funeos-wifi", "usr/libexec/funeos-wifi/udhcpc.script", "usr/sbin/wpa_supplicant",
    "sbin/insmod", "sbin/rmmod", "sbin/ifconfig", "sbin/route", "sbin/udhcpc", "bin/uname", "bin/mktemp",
    "usr/libexec/funeos-bt/funeos-bt", "usr/libexec/funeos-bt/bluetoothd", "usr/libexec/funeos-bt/bluealsad",
    "usr/bin/btattach", "usr/bin/btmgmt", "usr/bin/dbus-daemon",
]
A105_RUNTIME = ("proc/", "sys/", "dev/", "tmp/", "data/", "vendor/", "mnt/", "run/")
DX160_ROOTS = STAGE_ROOTS + ["etc/init.d/S10_dx160_early", "usr/bin/funeos-early", "usr/bin/umtprd",
                             "usr/libexec/funeos-wifi/funeos-wifi", "usr/libexec/funeos-wifi/udhcpc.script",
                             "usr/sbin/wpa_supplicant", "sbin/insmod", "sbin/rmmod", "sbin/ifconfig", "sbin/route",
                             "sbin/udhcpc", "bin/uname", "bin/mktemp",
                             "usr/libexec/funeos-bt/funeos-bt", "usr/libexec/funeos-bt/bluetoothd",
                             "usr/libexec/funeos-bt/bluealsad", "usr/bin/brcm_patchram_plus", "usr/bin/dbus-daemon"]
DX160_RUNTIME = ("proc/", "sys/", "dev/", "tmp/", "data/", "vendor/", "mnt/", "run/")
DX160_MARKERS = STAGE_MARKERS | {"usr/bin/funeos-abrefill", "usr/bin/funeos-wdt"}
A30_ROOTS = [p for p in STAGE_ROOTS if p not in ("sbin/usb_adb_enable.sh", "usr/bin/adbon")] + [
    "usr/libexec/funeos-adb", "usr/libexec/funeos-data", "sbin/tune2fs", "sbin/mdev", "sbin/insmod",
    "usr/libexec/funeos-bt/funeos-bt", "usr/libexec/funeos-bt/bluetoothd", "usr/libexec/funeos-bt/bluealsad",
    "usr/libexec/funeos-bt/funeos-stpbt", "usr/bin/btattach", "usr/bin/btmgmt", "usr/bin/dbus-daemon",
    "usr/libexec/funeos-wifi/funeos-wifi", "usr/libexec/funeos-wifi/udhcpc.script", "usr/sbin/wpa_supplicant",
    "sbin/rmmod", "sbin/ifconfig", "sbin/route", "sbin/udhcpc", "bin/mknod", "bin/nice", "bin/mktemp", "bin/touch",
]
A30_RUNTIME = ("proc/", "sys/", "dev/", "tmp/", "data/", "mnt/", "run/")
A30_MARKERS = DX160_MARKERS


OWN = {
    "a105": {
        "machine": 183, "class": 2, "arch": "aarch64", "roots": A105_ROOTS, "runtime": A105_RUNTIME,
        "markers": STAGE_MARKERS, "outside": A105_RUNTIME, "init": ("init", ["init"]), "flags": (),
        "files": ["etc/inittab", "etc/funeos/board", "etc/funeos/ab.conf", "etc/funeos/testkey", "etc/passwd", "etc/group",
                  "etc/shadow"],
        "links": {}, "dirs": ["dev", "proc", "sys", "tmp", "run", "data", "vendor", "mnt/sd_0", "root"],
    },
    "dx160": {
        "machine": 183, "class": 2, "arch": "aarch64", "roots": DX160_ROOTS, "runtime": DX160_RUNTIME,
        "markers": DX160_MARKERS, "outside": DX160_RUNTIME, "init": ("init", ["init"]), "flags": (),
        "files": ["etc/inittab", "etc/funeos/board", "etc/funeos/testkey", "etc/passwd", "etc/group", "etc/shadow"],
        "links": {"system/vendor": "/vendor"},
        "dirs": ["dev", "proc", "sys", "tmp", "run", "data", "vendor", "system", "mnt/sd_0", "root"],
    },
    "a30": {
        "machine": 40, "class": 1, "arch": "arm", "roots": A30_ROOTS, "runtime": A30_RUNTIME,
        "markers": A30_MARKERS | {"etc/funeos/devroot"}, "outside": A30_RUNTIME, "init": ("init", ["init"]),
        "flags": (), "dynamic": ("lib/", "system/", "usr/bin/funeos-gl"),
        "files": ["etc/inittab", "etc/funeos/board", "etc/funeos/testkey", "etc/funeos/ownroot", "etc/passwd",
                  "etc/group", "etc/shadow"],
        "links": {"system/lib/modules": "/lib/modules"},
        "dirs": ["dev", "proc", "sys", "tmp", "run", "data", "system", "lib/modules", "mnt/sd_0", "root"],
    },
}
HELPERS = {
    "kRescue": ["usr/bin/funeos-rescue"], "kLateStage": ["usr/libexec/funeos-late"],
    "kHasWifi": ["usr/libexec/funeos-wifi/funeos-wifi", "usr/libexec/funeos-wifi/udhcpc.script"],
    "kBtCleared": ["usr/libexec/funeos-bt/funeos-bt"], "kCompanionCleared": ["usr/libexec/funeos-bt/funeos-bt"],
    "kPlayerPkg": ["usr/bin/funeos-plslot"],
}
SH_PATH = ["bin", "sbin", "usr/bin", "usr/sbin"]
SH_KEYWORDS = {"if", "then", "else", "elif", "fi", "do", "done", "while", "until", "!", "{", "}", "time"}
SH_BUILTINS = {".", ":", "[", "alias", "bg", "break", "cd", "chdir", "command", "continue", "echo", "eval", "exec",
               "exit", "export", "false", "fg", "getopts", "hash", "jobs", "kill", "let", "local", "printf", "pwd",
               "read", "readonly", "return", "set", "shift", "source", "test", "times", "trap", "true", "type",
               "ulimit", "umask", "unalias", "unset", "wait"}
INITTAB_ACTIONS = {"sysinit", "wait", "once", "respawn", "askfirst", "shutdown", "restart", "ctrlaltdel"}
SH_NEEDS = {"mount": ("-a", "etc/fstab"), "swapon": ("-a", "etc/fstab"), "swapoff": ("-a", "etc/fstab"),
            "ifup": (None, "etc/network/interfaces"), "ifdown": (None, "etc/network/interfaces")}


def trait_helpers(board):
    trait = os.path.join(os.path.dirname(os.path.abspath(__file__)), "trait.sh")
    need = {"usr/bin/funeos-fbmsg": "the launcher draws its dead ends with it"}
    for k, paths in HELPERS.items():
        r = subprocess.run([trait, board, k], capture_output=True, text=True)
        if r.returncode != 0 or r.stdout.strip() not in ("0", "1"):
            print(f"rootset: {board}: {k} not read: {r.stderr.strip() or r.stdout.strip()}")
            sys.exit(1)
        if r.stdout.strip() == "1":
            for p in paths:
                need.setdefault(p, f"{k} is 1")
    return need


def sh_close(text, i, pair):
    depth = 0
    while i < len(text):
        c = text[i]
        if c == "\\":
            i += 2
            continue
        if c == "'" and pair == "()":
            i = text.find("'", i + 1)
            if i < 0:
                return len(text)
        elif c == pair[0]:
            depth += 1
        elif c == pair[1]:
            depth -= 1
            if depth <= 0:
                return i
        i += 1
    return len(text)


def sh_dollar(text, i, subs):
    if text.startswith("$((", i):
        return sh_close(text, i + 1, "()") + 1
    if text.startswith("$(", i):
        j = sh_close(text, i + 1, "()")
        subs.append(text[i + 2:j])
        return j + 1
    if text.startswith("${", i):
        return sh_close(text, i + 1, "{}") + 1
    m = re.match(r"[A-Za-z0-9_?@#*!$-]?[A-Za-z0-9_]*", text[i + 1:])
    return i + 1 + len(m.group(0))


def sh_word(text, i, subs):
    buf, dyn = [], False
    while i < len(text):
        c = text[i]
        if c in " \t\n;&|()<>":
            break
        if c == "\\":
            if text[i + 1:i + 2] != "\n":
                buf.append(text[i + 1:i + 2])
            i += 2
        elif c == "'":
            j = text.find("'", i + 1)
            j = len(text) if j < 0 else j
            buf.append(text[i + 1:j])
            i = j + 1
        elif c == '"':
            i += 1
            while i < len(text) and text[i] != '"':
                if text[i] == "\\":
                    buf.append(text[i + 1:i + 2])
                    i += 2
                elif text[i] == "$":
                    dyn = True
                    i = sh_dollar(text, i, subs)
                elif text[i] == "`":
                    j = text.find("`", i + 1)
                    j = len(text) if j < 0 else j
                    subs.append(text[i + 1:j])
                    dyn = True
                    i = j + 1
                else:
                    buf.append(text[i])
                    i += 1
            i += 1
        elif c == "$":
            dyn = True
            i = sh_dollar(text, i, subs)
        elif c == "`":
            j = text.find("`", i + 1)
            j = len(text) if j < 0 else j
            subs.append(text[i + 1:j])
            dyn = True
            i = j + 1
        else:
            buf.append(c)
            i += 1
    return "".join(buf), dyn, i


def sh_tokens(text, subs):
    toks, docs, i = [], [], 0
    while i < len(text):
        c = text[i]
        if c in " \t":
            i += 1
        elif c == "\\" and text[i + 1:i + 2] == "\n":
            i += 2
        elif c == "#":
            j = text.find("\n", i)
            i = len(text) if j < 0 else j
        elif c == "\n":
            toks.append(("op", "\n"))
            i += 1
            for delim, dash in docs:
                while i < len(text):
                    j = text.find("\n", i)
                    j = len(text) if j < 0 else j
                    line = text[i:j]
                    i = j + 1
                    if (line.lstrip("\t") if dash else line) == delim:
                        break
            docs = []
        elif c in ";&|":
            two = text[i:i + 2]
            if two in (";;", "&&", "||"):
                toks.append(("op", two))
                i += 2
            elif two == "&>":
                i = sh_redirect(text, i + 2, subs, docs, False)
            else:
                toks.append(("op", c))
                i += 1
        elif c == "(" and text.startswith("((", i):
            i = sh_close(text, i, "()") + 1
        elif c in "()":
            toks.append(("op", c))
            i += 1
        elif c in "<>":
            j = i
            while j < len(text) and text[j] in "<>&|-":
                j += 1
            op = text[i:j]
            i = sh_redirect(text, j, subs, docs, op.startswith("<<") and not op.startswith("<<<"), op.startswith("<<-"))
        else:
            w, dyn, j = sh_word(text, i, subs)
            if w.isdigit() and not dyn and j < len(text) and text[j] in "<>":
                i = j
                continue
            toks.append(("w", w, dyn))
            i = j
    return toks


def sh_redirect(text, i, subs, docs, doc, dash=False):
    while i < len(text) and text[i] in " \t":
        i += 1
    w, _, i = sh_word(text, i, subs if not doc else [])
    if doc:
        docs.append((w, dash))
    return i


def sh_parse(text, funcs):
    subs = []
    toks = sh_tokens(text, subs)
    cmds, cmd, case = [], [], []

    def end():
        nonlocal cmd
        words = cmd
        cmd = []
        while words and not words[0][1] and words[0][0] in SH_KEYWORDS:
            words = words[1:]
        if words and not words[0][1] and words[0][0] == "for":
            return
        while words and not words[0][1] and re.match(r"[A-Za-z_][A-Za-z0-9_]*=", words[0][0]):
            words = words[1:]
        if words and words[0][0] == "function":
            funcs.add(words[1][0] if len(words) > 1 else "")
        elif words:
            cmds.append(words)

    k = 0
    while k < len(toks):
        t = toks[k]
        k += 1
        if t[0] == "op":
            op = t[1]
            if cmd and cmd[0] == ("[[", False) and cmd[-1] != ("]]", False) and op in ("&&", "||", "(", ")"):
                continue
            if case and case[-1] == "pat":
                if op == ")":
                    case[-1] = "body"
                    cmd = []
                continue
            if case and case[-1] == "head":
                continue
            if op == "(" and len(cmd) == 1 and k < len(toks) and toks[k] == ("op", ")"):
                funcs.add(cmd[0][0])
                cmd = []
                k += 1
                continue
            end()
            if op == ";;" and case:
                case[-1] = "pat"
            continue
        w = (t[1], t[2])
        if case and case[-1] == "pat":
            if w == ("esac", False) and not cmd:
                case.pop()
            else:
                cmd.append(w)
            continue
        if case and case[-1] == "head":
            if w == ("in", False):
                case[-1] = "pat"
            continue
        if not cmd and w == ("case", False):
            case.append("head")
            continue
        if not cmd and w == ("esac", False) and case:
            case.pop()
            continue
        cmd.append(w)
    end()
    for s in subs:
        cmds += sh_parse(s, funcs)
    return cmds


def own_rootfs(root, board, manifest):
    cfg = OWN[board]
    hdr = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), "player/board",
                       f"{board}.h")
    if not os.path.isfile(hdr):
        print(f"rootset: {board}: no {hdr}, the account ids come from it")
        return 1
    with open(hdr) as f:
        ids = {"0"} | set(re.findall(r"constexpr int k[A-Za-z]*Id = ([0-9]+);", f.read()))
    want = trait_helpers(board)
    bad = []
    built = set()
    with open(manifest) as f:
        for line in f:
            built.add(line.split(" ", 1)[0][2:])

    def norm(p):
        return os.path.normpath("/" + p.lstrip("/"))[1:]

    def target(q):
        t = os.readlink(os.path.join(root, q))
        return norm(t if t.startswith("/") else os.path.join(os.path.dirname(q), t))

    def place(a, cwd):
        return norm(a) if a.startswith("/") else norm(os.path.join(cwd, a)) if cwd is not None else None

    def resolve(p):
        parts = p.split("/")
        done, depth = [], 0
        while parts:
            x = parts.pop(0)
            if x in ("", "."):
                continue
            if x == "..":
                done = done[:-1]
                continue
            if depth > 16:
                return None
            done.append(x)
            q = "/".join(done)
            full = os.path.join(root, q)
            if os.path.islink(full):
                depth += 1
                n = target(q)
                if n.startswith(cfg["outside"]):
                    return None
                parts = n.split("/") + parts
                done = []
            elif not os.path.lexists(full):
                return None
        return "/".join(done)

    def real(p):
        r = resolve(p)
        return os.path.join(root, r) if r is not None and os.path.isfile(os.path.join(root, r)) else None

    def elf(q):
        with open(q, "rb") as f:
            h = f.read(64)
            if h[:4] != b"\x7fELF":
                return None
            if h[4] != cfg["class"] or h[5] != 1 or int.from_bytes(h[18:20], "little") != cfg["machine"]:
                return f"not {cfg['arch']}"
            flags = int.from_bytes(h[36:40] if cfg["class"] == 1 else h[48:52], "little")
            if any(flags & m != v for m, v in cfg["flags"]):
                return f"e_flags {flags:#010x}, not {cfg['flagname']}"
            if cfg["class"] == 2:
                phoff, phentsize, phnum = (int.from_bytes(h[a:b], "little") for a, b in ((32, 40), (54, 56), (56, 58)))
            else:
                phoff, phentsize, phnum = (int.from_bytes(h[a:b], "little") for a, b in ((28, 32), (42, 44), (44, 46)))
            f.seek(phoff)
            for _ in range(phnum):
                t = int.from_bytes(f.read(phentsize)[:4], "little")
                if t in (2, 3):
                    return "dynamic"
        return "static"

    tables = {}

    def applets(r):
        if r not in tables:
            with open(os.path.join(root, r), "rb") as f:
                d = f.read()
            i = d.find(b"[\0[[\0")
            tables[r] = set(d[i:d.index(b"\0\0", i)].decode().split("\0")) if i >= 0 else set()
        return tables[r]

    need = {}

    def require(p, by):
        r = resolve(p)
        if r is None:
            bad.append(f"{by}: names /{p}, not in the image")
            return None
        q = norm(p)
        while q not in need and resolve(os.path.dirname(q)) == os.path.dirname(q):
            need[q] = by
            if not os.path.islink(os.path.join(root, q)):
                break
            q = target(q)
        need.setdefault(r, by)
        return r

    def is_script(r):
        return os.path.isfile(os.path.join(root, r)) and elf(os.path.join(root, r)) is None

    runtime = cfg["runtime"]
    own_set = ("usr/bin/adbon", "usr/libexec/funeos-late", "usr/libexec/funeos-stage.sh")
    scanned = set()
    todo = []

    def script(p, by, cwd=None):
        r = require(p, by)
        if r is not None and is_script(r):
            todo.append((r, cwd))
        return r

    def tool(w, by, cwd, path):
        if "/" in w:
            return script(place(w, cwd), by, cwd) if place(w, cwd) else None
        r = next((f"{d}/{w}" for d in path if resolve(f"{d}/{w}")), None)
        if r is None:
            bad.append(f"{by}: runs {w}, not in the image")
            return None
        return script(r, by, cwd)

    def fragment(text, by, cwd, path, mine, funcs=None):
        funcs = set() if funcs is None else funcs
        cmds = sh_parse(text, funcs)
        for d in re.findall(r"(?:^|[\s:=])PATH=([^\s;]+)", text):
            path = path + [x.lstrip("/") for x in d.strip("'\"").split(":") if x.startswith("/")]
        for words in cmds:
            k = 0
            while k < len(words):
                w, dyn = words[k]
                if dyn:
                    break
                if w in ("nohup", "setsid", "nice", "env", "timeout") and w not in funcs:
                    tool(w, by, cwd, path)
                if w in ("exec", "nohup", "setsid"):
                    k += 1
                elif w == "command" and k + 1 < len(words) and words[k + 1][0] not in ("-v", "-V"):
                    k += 1
                elif w == "nice":
                    k += 3 if k + 1 < len(words) and words[k + 1][0] == "-n" else 1
                elif w == "env":
                    k += 1
                    while k < len(words) and not words[k][1] and ("=" in words[k][0] or words[k][0].startswith("-")):
                        k += 1
                elif w == "timeout":
                    k += 1
                    secs = 1
                    while k < len(words) and not words[k][1] and words[k][0].startswith("-"):
                        secs = secs and words[k][0] != "-t"
                        k += 2 if words[k][0] in ("-s", "-k", "-t") else 1
                    k += secs
                else:
                    break
            if k >= len(words) or words[k][1]:
                continue
            w, args = words[k][0], [a for a, dyn in words[k + 1:] if not dyn]
            if mine:
                for a in args:
                    m = norm(a)
                    if a.startswith("/") and m and not re.search(r"[*?\[]", m) and not (m + "/").startswith(runtime) \
                            and m not in cfg["markers"]:
                        require(m, by)
            if w == "cd":
                cwd = (args[0].strip("/") or None) if args and args[0].startswith("/") else None
                continue
            if w in (".", "source") and args:
                if "/" in args[0] and place(args[0], cwd):
                    script(place(args[0], cwd), by, cwd)
                continue
            rest = words[k + 1:]
            if w == "eval" and rest and not any(d for _, d in rest):
                fragment(" ".join(a for a, _ in rest), by, cwd, path, mine, funcs)
            if w == "trap" and len(rest) > 1 and not rest[0][1] and rest[0][0] and not rest[0][0].startswith("-") \
                    and not rest[0][0].isdigit():
                fragment(rest[0][0], by, cwd, path, mine, funcs)
            if w in funcs or w in SH_BUILTINS or w in SH_KEYWORDS or re.search(r"[*?\[=]", w):
                continue
            r = tool(w, by, cwd, path)
            if r is None:
                continue
            name = os.path.basename(words[k][0])
            if name in SH_NEEDS and (SH_NEEDS[name][0] is None or SH_NEEDS[name][0] in args):
                require(SH_NEEDS[name][1], f"{by} ({name} {' '.join(args)})".rstrip())
            if name in ("sh", "ash", "bash") and rest and not rest[0][1]:
                if rest[0][0] == "-c":
                    if len(rest) > 1 and not rest[1][1]:
                        fragment(rest[1][0], by, cwd, path, mine)
                elif not rest[0][0].startswith("-") and place(rest[0][0], cwd):
                    script(place(rest[0][0], cwd), by, cwd)
            if name == "insmod" and args and args[0].endswith(".ko") and place(args[0], cwd):
                require(place(args[0], cwd), by)

    for p in cfg["files"]:
        if real(p) is None:
            bad.append(f"{p}: missing")
        else:
            require(p, "files")
    initd = os.path.join(root, "etc/init.d")
    roots = list(dict.fromkeys(cfg["roots"] + sorted(want) + sorted(
        f"etc/init.d/{n}" for n in (os.listdir(initd) if os.path.isdir(initd) else []) if re.match(r"S[0-9]", n))))
    for p in roots:
        r = resolve(p)
        why = f" ({want[p]})" if p in want else ""
        if r is None:
            bad.append(f"{p}: missing{why}")
        elif not os.path.isfile(os.path.join(root, r)) or not os.access(os.path.join(root, r), os.X_OK):
            bad.append(f"{p}: not an executable file{why}")
        else:
            script(p, "roots")
    init, lists = cfg["init"]
    r = resolve(init)
    if r is None or not os.path.isfile(os.path.join(root, r)) or elf(os.path.join(root, r)) is None or \
            not set(lists) <= applets(r):
        bad.append(f"{init}: not a busybox that lists {' and '.join(lists)}")
    for p, t in cfg["links"].items():
        if resolve(os.path.dirname(p)) != os.path.dirname(p) or not os.path.islink(os.path.join(root, p)) or \
                os.readlink(os.path.join(root, p)) != t:
            bad.append(f"{p}: not a link to {t}")
        else:
            need.setdefault(p, "skeleton")
    for p in cfg["dirs"]:
        if resolve(p) != p or not os.path.isdir(os.path.join(root, p)):
            bad.append(f"{p}: not a directory")
        else:
            need.setdefault(p, "skeleton")
    if real("etc/passwd") and real("etc/shadow"):
        users = [line.split(":") for line in open(real("etc/passwd")) if line.strip()]
        extra = [u[0] for u in users if len(u) < 3 or u[2] not in ids]
        if extra:
            bad.append(f"etc/passwd: {', '.join(extra)} not root or an id from player/board/{board}.h")
        locked = {s[0] for s in (line.split(":") for line in open(real("etc/shadow"))) if
                  len(s) > 1 and s[1][:1] in ("*", "!")}
        if {u[0] for u in users} - locked:
            bad.append(f"etc/shadow: no locked entry for {', '.join(sorted({u[0] for u in users} - locked))}")
    if real("etc/inittab"):
        sysinit = False
        for line in open(real("etc/inittab")):
            if not line.split("#", 1)[0].strip():
                continue
            c = line.split("#", 1)[0].rstrip("\n").split(":", 3)
            if len(c) != 4 or c[2] not in INITTAB_ACTIONS or not c[3].strip():
                bad.append(f"etc/inittab: {line.strip()}: not id:runlevels:action:process with a busybox init action")
                continue
            sysinit |= c[2] == "sysinit"
            fragment(c[3].strip().lstrip("-"), "etc/inittab", None, SH_PATH, True)
        if not sysinit:
            bad.append("etc/inittab: no sysinit line")
    mods = real("etc/funeos/modules")
    if mods:
        for line in open(mods):
            c = line.split()
            if len(c) == 2:
                script(f"module_driver/{c[1]}", "etc/funeos/modules", "module_driver")

    hosts = {}

    def drain():
        while todo:
            p, cwd = todo.pop()
            if p in scanned:
                continue
            scanned.add(p)
            with open(os.path.join(root, p), "rb") as f:
                body = f.read()
            mine = p.startswith("etc/init.d/") or p in own_set
            for m, glob in re.findall(rb'\$(?:r|\{r\})"?/([A-Za-z0-9_./-]+)([*?\[]?)', body) if mine else []:
                m = norm(m.decode())
                if not glob and not m.startswith(runtime) and m not in cfg["markers"]:
                    r = require(m, p)
                    if r is not None and (r.startswith("etc/init.d/") or r in own_set) and is_script(r):
                        todo.append((r, None))
            funcs = set(hosts.get(p, ()))
            sourced = []
            for m in re.findall(rb'^[ \t]*(?:\.|source)[ \t]+"?\$(?:r|\{r\})"?/([A-Za-z0-9_./-]+)', body, re.M):
                r = require(norm(m.decode()), p)
                if r is not None and is_script(r):
                    with open(os.path.join(root, r), "rb") as f:
                        sh_parse(f.read().decode(errors="replace"), funcs)
                    todo.append((r, None))
                    sourced.append(r)
            fragment(body.decode(errors="replace"), p, cwd, SH_PATH, mine, funcs)
            for r in sourced:
                hosts.setdefault(r, set()).update(funcs)

    drain()
    if "sbin/mdev" in need and real("etc/mdev.conf"):
        require("etc/mdev.conf", "sbin/mdev")
        for line in open(real("etc/mdev.conf")):
            m = re.search(r"\s[@$*](.*)$", line.split("#", 1)[0])
            if m:
                fragment(m.group(1), "etc/mdev.conf", None, SH_PATH, False)
        drain()
    nelf = ndyn = 0
    for base, dirs, files in os.walk(root):
        for n in dirs + files:
            q = os.path.join(base, n)
            p = os.path.relpath(q, root)
            if os.path.islink(q):
                r = resolve(p)
                if r is None and not target(p).startswith(cfg["outside"]):
                    bad.append(f"{p}: link to {os.readlink(q)} leads nowhere")
                elif r is not None and n != "busybox" and os.path.isfile(os.path.join(root, r)) and \
                        elf(os.path.join(root, r)) is not None and applets(r) and n not in applets(r):
                    bad.append(f"{p}: link to busybox /{r}, which has no {n} applet")
                continue
            if not os.path.isfile(q):
                continue
            e = elf(q)
            if e is not None:
                nelf += 1
                if e == "dynamic" and p.startswith(cfg.get("dynamic", ())):
                    ndyn += 1
                elif e != "static":
                    bad.append(f"{p}: {e}")
                continue
            with open(q, "rb") as f:
                head = f.read(256)
            if head.startswith(b"#!"):
                interp = head.split(b"\n", 1)[0][2:].split()[0].decode().lstrip("/")
                if resolve(interp) is None:
                    bad.append(f"{p}: interpreter /{interp} missing")
    for p, by in sorted(need.items()):
        if p not in built:
            bad.append(f"{p}: from the stock base, not built (named by {by})")
    if bad:
        print(f"rootset: {board}: runtime set broken:")
        for b in dict.fromkeys(bad):
            print(f"  {b}")
        return 1
    dyn = f", {ndyn} dynamic under {' '.join(cfg['dynamic'])}" if ndyn else ""
    print(f"rootset: {board}: {len(roots)} runtime paths executable, {nelf - ndyn} ELF files static {cfg['arch']}{dyn},"
          " every link, interpreter and named path in the image")
    return 0


if out == "-":
    if variant not in OWN:
        print(f"rootset: no own rootfs check for variant {variant}")
        sys.exit(1)
    sys.exit(own_rootfs(rootfs, variant, manifest))

ROOTS = {
    "adb": [
        "usr/bin/hiby_player", "usr/bin/hiby_player.sh", "usr/bin/sys_server", "usr/bin/early_mount",
        "bin/ntfs-3g", "bin/mount.exfat-fuse", "lib/libfuse.so.2.9.4",
        "sbin/wpa_supplicant", "sbin/wpa_cli", "sbin/airkiss", "sbin/akiss", "sbin/wifi_on.sh", "sbin/wifi_off.sh",
        "bin/iw",
        "usr/bin/bt_init", "usr/bin/bt_done", "usr/bin/bt_enable", "usr/bin/bt_disable", "usr/bin/bt_codec",
        "usr/bin/bt_ldac", "usr/bin/bt_deamon", "usr/bin/bt_suspend", "usr/bin/bt_resume", "usr/sbin/bluetoothd",
        "usr/bin/bt-agent", "usr/bin/bt-monitor", "usr/bin/bt-media", "usr/bin/bt-adapter", "usr/bin/bt-device",
        "usr/bin/bccmd", "usr/bin/hciattach", "usr/sbin/hciconfig", "usr/bin/sa_config", "usr/bin/dbus-daemon",
        "usr/bin/dbus-uuidgen", "etc/csr8811.psr",
        "sbin/adbd", "sbin/adbserver.sh", "sbin/kill_adbserver.sh", "bin/busybox", "linuxrc", "etc/inittab",
        "usr/bin/recovery_all.sh", "usr/sbin/ubimkvol",
    ],
    "player": [
        "bin/busybox", "linuxrc", "etc/inittab", "sbin/adbd", "sbin/adbserver.sh", "sbin/kill_adbserver.sh",
        "etc/csr8811.psr", "usr/resource/fonts/default.otf", "usr/resource/fonts/Korean.ttf",
        "usr/bin/sys_server", "usr/bin/early_mount", "bin/ntfs-3g", "bin/mount.exfat-fuse", "lib/libfuse.so.2.9.4",
        "sbin/wpa_supplicant", "sbin/wpa_cli", "sbin/airkiss", "sbin/akiss", "sbin/wifi_on.sh", "sbin/wifi_off.sh",
        "bin/iw", "usr/bin/recovery_all.sh", "usr/sbin/ubimkvol", "bin/mkfs.fat", "bin/mkfs.vfat", "bin/kill",
        "sbin/reboot", "sbin/poweroff", "usr/bin/tail",
    ],
}
DIRS = {
    "adb": ["usr/resource/fonts", "usr/resource/litegui", "usr/resource/str", "usr/resource/layout",
            "usr/lib/alsa-lib", "etc/dbus-1", "etc/bluetooth"],
    "player": ["firmware"],
}
BOOT = {"player": ["etc/init.d/S35_funeos_data", "etc/init.d/S36_funeos_logo"]}
OVERLAYS = {"player": ["build/rootfs", "build/ap80/rootfs"], "adb": ["build/ap80/adb"]}
REPLACED_OK = {}
STR_SETTINGS = {f"usr/resource/str/{d}/settings.ini" for d in (
    "english", "french", "german", "italy", "japanese", "korean", "poland", "russian", "simplified_chinese", "spain",
    "thai", "traditional_chinese")}
NAMED_OK = {
    "player": {
        "usr/bin/sys_server": {"usr/bin/bt-adapter", "usr/bin/bt-connect", "usr/bin/bt-control", "usr/bin/bt-device",
                               "usr/bin/bt_deamon", "usr/bin/bt_disable", "usr/bin/bt_enable"},
        "overlay usr/bin/funeos.sh": STR_SETTINGS,
        "overlay usr/libexec/funeos-datafw": STR_SETTINGS,
    },
}
SVC_DIR = "usr/libexec/funeos-svc"
SVC_VARIANTS = set()
NESTED = set()
repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
recipe = os.path.join(repo, "build", variant, "image.conf")
if os.path.isfile(recipe):
    conf = {}
    with open(recipe) as f:
        for line in f:
            c = line.split()
            if c:
                conf.setdefault(c[0], []).append(c[1:])

    def words(k):
        return [w for row in conf.get(k, []) for w in row]

    ROOTS[variant] = words("rootset_roots")
    DIRS[variant] = words("rootset_dirs")
    BOOT[variant] = words("rootset_boot")
    REPLACED_OK[variant] = set(words("rootset_replaced"))
    NAMED_OK[variant] = {"overlay " + row[0]: set(row[1:]) for row in conf.get("rootset_named_overlay", [])}
    NAMED_OK[variant].update({row[0]: set(row[1:]) for row in conf.get("rootset_named_stock", [])})
    OVERLAYS = {row[0]: [row[1]] for row in conf.get("overlay", [])}
    OVERLAYS.update({row[0]: row[1:] for row in conf.get("rootset_overlay", [])})
    if words("rootset_svc") == ["yes"]:
        SVC_VARIANTS.add(variant)
    if words("rootset_nested") == ["yes"]:
        NESTED.add(variant)
if variant not in ROOTS:
    print(f"rootset: no runtime set for variant {variant}")
    sys.exit(1)
LIBDIRS = ["lib", "usr/lib", "usr/lib/alsa-lib"]
DLOPEN = re.compile(rb"lib[A-Za-z0-9_+\-.]*\.so(?:\.[0-9]+)*")


def full(p):
    return os.path.join(rootfs, p)


def overlaid(p):
    return image_root is not None and p in overlay


def held(p):
    return os.path.join(image_root, p) if overlaid(p) else full(p)


def is_elf(p):
    try:
        with open(held(p), "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def needed(p):
    r = subprocess.run(["readelf", "-d", held(p)], capture_output=True, text=True)
    return re.findall(r"Shared library: \[([^\]]+)\]", r.stdout)


def resolve(name):
    found = []
    for d in LIBDIRS:
        p = os.path.join(d, name)
        while os.path.lexists(full(p)):
            found.append(p)
            if not os.path.islink(full(p)):
                return found
            t = os.readlink(full(p))
            p = os.path.normpath(os.path.join(os.path.dirname(p), t)) if not t.startswith("/") else t.lstrip("/")
    return found


overlay = set()
sources = {}
with open(manifest) as f:
    for line in f:
        c = line.split()
        overlay.add(c[0][2:])
        sources[c[0][2:]] = c[3]
scripts = sorted(os.path.join(d, n) for d in ("etc/init.d", "sbin") for n in os.listdir(full(d))
                 if d == "etc/init.d" or n.endswith(".sh"))

deleted = {}
with open(deleted_file) as f:
    for line in f:
        p, t = line.rstrip("\n").rsplit(" ", 1)
        deleted[p[2:]] = t
required = set()
todo = [p for p in scripts if p not in overlay and p not in deleted and os.path.isfile(full(p))]
for r in ROOTS[variant]:
    if not os.path.lexists(full(r)):
        print(f"rootset: root {r} not in the stock rootfs")
        sys.exit(1)
    todo.append(r)
for d in DIRS[variant]:
    for base, dirs, files in os.walk(full(d)):
        for n in files:
            p = os.path.relpath(os.path.join(base, n), rootfs)
            if p not in deleted:
                todo.append(p)
while todo:
    p = todo.pop()
    if p in required:
        continue
    required.add(p)
    if os.path.islink(full(p)):
        t = os.readlink(full(p))
        todo.append(os.path.normpath(os.path.join(os.path.dirname(p), t)) if not t.startswith("/") else t.lstrip("/"))
        continue
    if not is_elf(p):
        continue
    names = set(needed(p))
    if p in ("usr/bin/hiby_player", "usr/bin/sys_server") or p.startswith("usr/lib/alsa-lib"):
        with open(held(p), "rb") as f:
            names |= {m.decode() for m in DLOPEN.findall(f.read())}
    for n in names:
        todo.extend(resolve(n))

if orphans:
    rows = []
    for base, dirs, files in os.walk(rootfs):
        for n in files:
            p = os.path.relpath(os.path.join(base, n), rootfs)
            if p not in required and p not in overlay and p not in deleted and \
                    not any(p.startswith(d + "/") for d, t in deleted.items() if t == "d"):
                rows.append((os.lstat(full(p)).st_size, p))
    for size, p in sorted(rows, reverse=True):
        print(f"{size}\t{p}")
    sys.exit(0)


def listing(name):
    rows = {}
    with open(os.path.join(out, name + ".list")) as f:
        for line in f:
            c = line.rstrip("\n").split("\t")
            rows[c[0][2:]] = c
    sums = {}
    with open(os.path.join(out, name + ".sha")) as f:
        for line in f:
            s, p = line.rstrip("\n").split("  ", 1)
            sums[p[2:]] = s
    return rows, sums


orig, orig_sha = listing("orig")
image, image_sha = listing(variant)
bad = []
for p in sorted(required):
    if p in deleted:
        bad.append(f"{p}: deleted")
    elif p in overlay and sources[p] != "kernel" and p not in REPLACED_OK.get(variant, ()):
        bad.append(f"{p}: replaced by an overlay")
    elif p in overlay:
        continue
    elif p not in image:
        bad.append(f"{p}: missing from the image")
    elif image[p][1] != orig[p][1] or int(image[p][2], 8) != int(orig[p][2], 8) & 0o1777 or \
            image_sha.get(p) != orig_sha.get(p):
        bad.append(f"{p}: differs from stock")
for p in BOOT.get(variant, ()):
    if p not in overlay or p not in image or image[p][1] != "f" or not int(image[p][2], 8) & 0o111:
        bad.append(f"{p}: boot script not an executable overlay file in the image")
if os.path.isfile(recipe):
    boards = os.path.join(repo, "player", "board", "boards.txt")
    if not os.path.isfile(boards):
        print(f"rootset: {variant}: no {boards}, the boards come from it")
        sys.exit(1)
    with open(boards) as f:
        board = any(f"name={variant}" in line.split() for line in f if not line.lstrip().startswith("#"))
    if not board:
        print(f"rootset: {variant}: no name={variant} row in {boards}, its trait helpers come from it")
        sys.exit(1)
    for p, why in sorted(trait_helpers(variant).items()):
        if p not in image or image[p][1] != "f" or not int(image[p][2], 8) & 0o111:
            bad.append(f"{p}: not an executable file in the image ({why})")

with open(os.path.join(repo, "build", "lib", "svc.txt")) as f:
    listed = {line.split()[0] for line in f if line.strip()}
helpers = {}
for p in sorted(overlay):
    if not p.startswith(SVC_DIR + "/"):
        continue
    parts = p[len(SVC_DIR) + 1:].split("/")
    if variant not in SVC_VARIANTS or parts[0] not in listed:
        bad.append(f"{p}: helper path of no build/lib/svc.txt helper for {variant}")
    elif len(parts) > 2:
        bad.append(f"{p}: not a helper file")
    elif len(parts) == 2:
        helpers.setdefault(parts[0], set()).add(parts[1])
for i, names in sorted(helpers.items()):
    exe = f"{SVC_DIR}/{i}/funeos-{i}"
    if names != {f"funeos-{i}", "manifest"}:
        bad.append(f"{SVC_DIR}/{i}: holds {sorted(names)}, want funeos-{i} and manifest")
    elif exe not in image or image[exe][1] != "f" or int(image[exe][2], 8) & 0o7777 != 0o755:
        bad.append(f"{exe}: helper not an 0755 file in the image")

texts = {}
for p in sorted(required | {q for q in scripts if q not in overlay and q not in deleted}):
    if os.path.isfile(full(p)) and not os.path.islink(full(p)) and not overlaid(p):
        with open(full(p), "rb") as f:
            texts[p] = re.findall(rb"[\x20-\x7e]{4,}", f.read())
own = {os.path.basename(p) for p in sources}
for p, src in sorted(sources.items()):
    q = next((q for q in (os.path.join(repo, d, p) for d in OVERLAYS.get(src, ())) if os.path.isfile(q)), "")
    if q and not os.path.islink(q):
        with open(q, "rb") as f:
            body = f.read()
        if body.startswith(b"#!"):
            texts["overlay " + p] = re.findall(rb"[\x20-\x7e]{4,}", body)
        elif p == "etc/funeos/modules.order":
            texts["overlay " + p] = [c[1] for c in (line.split() for line in body.splitlines()) if len(c) > 1]


def names(run, b):
    return run == b or run.endswith(b"/" + b) or run.startswith(b + b" ") or b"/" + b + b" " in run or \
        b" " + b + b" " in run


def named(runs):
    out = set()
    for r in runs:
        parts = r.split(b" ")
        out.add(r)
        out.add(r.rsplit(b"/", 1)[-1])
        out.update(parts[1:-1])
        out.update(x.rsplit(b"/", 1)[-1] for x in parts[:-1])
    return out


words = {q: named(runs) for q, runs in texts.items()}
for p, t in sorted(deleted.items()):
    if t == "d" or variant in NESTED and os.path.dirname(p) in deleted:
        continue
    b = os.path.basename(p).encode()
    for q, runs in texts.items():
        if p in NAMED_OK.get(variant, {}).get(q, ()):
            continue
        if q.startswith("overlay ") and b.decode() in own:
            continue
        if (b in words[q] if b" " not in b and b"/" not in b else any(names(r, b) for r in runs)):
            bad.append(f"{p}: deleted but named by {q}")

if bad:
    print(f"rootset: {variant}: runtime set broken:")
    for b in bad[:20]:
        print(f"  {b}")
    sys.exit(1)
print(f"rootset: {variant}: {len(required)} runtime paths intact, {len(deleted)} deleted paths named by none")
