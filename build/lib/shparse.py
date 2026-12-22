import bisect
import os
import re

SH_KEYWORDS = {"if", "then", "else", "elif", "fi", "do", "done", "while", "until", "!", "{", "}", "time"}
SH_BUILTINS = {".", ":", "[", "alias", "bg", "break", "cd", "chdir", "command", "continue", "echo", "eval", "exec",
               "exit", "export", "false", "fg", "getopts", "hash", "jobs", "kill", "let", "local", "printf", "pwd",
               "read", "readonly", "return", "set", "shift", "source", "test", "times", "trap", "true", "type",
               "ulimit", "umask", "unalias", "unset", "wait"}
SH_WRAPPERS = {"nohup", "setsid", "nice", "env", "timeout"}
SH_XARGS_ARG = {"-n", "-s", "-I", "-P", "-E", "-L", "-d", "-a"}
SH_DEFAULT = re.compile(r"\$\{[0-9]+:?-([A-Za-z_][A-Za-z0-9_]*)\}")
SH_ASSIGN = re.compile(r"[A-Za-z_][A-Za-z0-9_]*=")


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
        subs.append((i + 2, text[i + 2:j]))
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
                    subs.append((i + 1, text[i + 1:j]))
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
            subs.append((i + 1, text[i + 1:j]))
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
        n, ti = len(subs), len(toks)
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
            if not (w.isdigit() and not dyn and j < len(text) and text[j] in "<>"):
                toks.append(("w", w, dyn, i, j))
            i = j
        subs[n:] = [(a, s, ti) for a, s in subs[n:]]
    return toks


def sh_redirect(text, i, subs, docs, doc, dash=False):
    while i < len(text) and text[i] in " \t":
        i += 1
    w, _, i = sh_word(text, i, subs if not doc else [])
    if doc:
        docs.append((w, dash))
    return i


def sh_parse(text, funcs, raw=None, line=1, scope=None):
    subs = []
    toks = sh_tokens(text, subs)
    cmds, cmd, span, case, prev, pend, cinfo, ends = [], [], [], [], [None], [None], [], []
    nl = [m.start() for m in re.finditer("\n", text)] if raw is not None else []

    def end(op=None):
        nonlocal cmd, span
        words, at, kw, before = cmd, span, [], prev[0]
        cmd, span = [], []
        if words:
            prev[0] = op
        while words and not words[0][1] and words[0][0] in SH_KEYWORDS:
            kw.append(words[0][0])
            words, at = words[1:], at[1:]
        if words and not words[0][1] and words[0][0] == "for":
            return
        while words and not words[0][1] and re.match(r"[A-Za-z_][A-Za-z0-9_]*=", words[0][0]):
            words, at = words[1:], at[1:]
        if words and words[0][0] == "function":
            funcs.add(words[1][0] if len(words) > 1 else "")
        elif words or raw is not None and kw:
            cmds.append(words)
            if raw is not None:
                ends.append((k, len(raw)))
                raw.append(([(line + bisect.bisect_left(nl, a), text[a:b]) for a, b in at], kw, before, scope, pend[0],
                            tuple((c[0], c[1]) for c, s in zip(cinfo, case) if s == "body")))
                pend[0] = None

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
                    cinfo[-1][1] = None if any(d for _, d in cmd) else tuple(x for x, _ in cmd)
                    cmd, span = [], []
                continue
            if case and case[-1] == "head":
                continue
            if op == "(" and len(cmd) == 1 and k < len(toks) and toks[k] == ("op", ")"):
                funcs.add(cmd[0][0])
                pend[0] = cmd[0][0]
                cmd, span = [], []
                k += 1
                continue
            end(op)
            if op == ";;" and case:
                case[-1] = "pat"
            continue
        w = (t[1], t[2])
        if case and case[-1] == "pat":
            if w == ("esac", False) and not cmd:
                case.pop()
                cinfo.pop()
            else:
                cmd.append(w)
                span.append(t[3:5])
            continue
        if case and case[-1] == "head":
            if w == ("in", False):
                case[-1] = "pat"
            elif not cinfo[-1][0]:
                cinfo[-1][0] = text[t[3]:t[4]]
            continue
        if not cmd and w == ("case", False):
            case.append("head")
            cinfo.append(["", ()])
            continue
        if not cmd and w == ("esac", False) and case:
            case.pop()
            cinfo.pop()
            continue
        cmd.append(w)
        span.append(t[3:5])
    k += 1
    end()
    his = [h for h, _ in ends]
    for at, s, ti in subs:
        i = bisect.bisect_right(his, ti)
        sc = (len(raw), ends[i][1] if i < len(ends) else None) if raw is not None else None
        cmds += sh_parse(s, funcs, raw, line + bisect.bisect_left(nl, at), sc)
    return cmds


def path_norm(p):
    return os.path.normpath("/" + p.lstrip("/"))[1:]


def path_target(root, q):
    t = os.readlink(os.path.join(root, q))
    return path_norm(t if t.startswith("/") else os.path.join(os.path.dirname(q), t))


def path_resolve(root, p, outside=()):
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
            n = path_target(root, q)
            if n.startswith(outside):
                return None
            parts = n.split("/") + parts
            done = []
        elif not os.path.lexists(full):
            return None
    return "/".join(done)


def applet_table(d):
    i = d.find(b"[\0[[\0")
    return set(d[i:d.index(b"\0\0", i)].decode().split("\0")) if i >= 0 else None


def sh_command(words, funcs, more=False):
    k, wraps = 0, []
    while k < len(words):
        w, dyn = words[k]
        if dyn:
            break
        n = os.path.basename(w) if more and w.startswith("/") else w
        if (n in SH_WRAPPERS or more and n == "xargs") and n not in funcs:
            wraps.append(k)
        if n in ("exec", "nohup"):
            k += 1
        elif n == "setsid":
            k += 1
            while k < len(words) and not words[k][1] and words[k][0].startswith("-") and (more or words[k][0] == "--"):
                k += 1
        elif n == "command" and k + 1 < len(words) and words[k + 1][0] not in ("-v", "-V"):
            k += 1
        elif n == "nice":
            k += 3 if k + 1 < len(words) and words[k + 1][0] == "-n" else 1
        elif n == "env":
            k += 1
            while k < len(words) and not words[k][1] and ("=" in words[k][0] or words[k][0].startswith("-")):
                k += 2 if more and words[k][0] == "-u" else 1
        elif n == "timeout":
            k += 1
            secs = 1
            while k < len(words) and not words[k][1] and words[k][0].startswith("-"):
                secs = secs and words[k][0] != "-t"
                k += 2 if words[k][0] in ("-s", "-k", "-t") else 1
            k += secs
        elif more and n == "xargs":
            k += 1
            while k < len(words) and not words[k][1] and words[k][0].startswith("-"):
                k += 2 if words[k][0] in SH_XARGS_ARG else 1
        else:
            break
    return wraps, k


def sh_bare(words, at):
    a = 0
    while a < len(words) and SH_ASSIGN.match(at[a][1]):
        a += 1
    return words[a:], at[a:]


def sh_called(words, at, funcs):
    words, at = sh_bare(words, at)
    _, k = sh_command(words, funcs, True)
    if k >= len(words):
        return []
    w, dyn = words[k]
    if dyn:
        names = [] if SH_ASSIGN.match(at[k][1]) else SH_DEFAULT.findall(at[k][1])
    elif w == "trap" and w not in funcs:
        names = [words[k + 1][0]] if k + 1 < len(words) and not words[k + 1][1] else []
    elif w in funcs:
        names = [w]
        for (x, d), (_, s) in zip(words[k + 1:], at[k + 1:]):
            names += SH_DEFAULT.findall(s) if d else [x]
    else:
        names = []
    return [n for n in names if n in funcs]


def sh_block(frames, x, fname):
    n, top = len(frames), frames[-1]
    if x == "if":
        frames.append({"kind": "if"})
    elif x in ("while", "until") or x == "do" and not (top["kind"] == "loop" and not top["body"]):
        frames.append({"kind": "loop", "body": x == "do"})
    elif x == "do":
        top["body"] = True
    elif x == "{":
        frames.append({"kind": "{", "fname": fname})
    elif (x, top["kind"]) in (("fi", "if"), ("}", "{"), ("done", "loop")):
        frames.pop()
    return frames[-1] if len(frames) > n else None


def sh_owners(raw):
    owners, frames, scope, base = [], [], 0, None
    for _, kw, _, sc, fname, _ in raw:
        if sc != scope:
            scope, frames = sc, [{"kind": "file"}]
            base = owners[sc[1]] if sc is not None and sc[1] is not None else None
        for x in kw:
            sh_block(frames, x, fname)
        owners.append(next((f["fname"] for f in reversed(frames) if f.get("fname")), base))
    return owners
