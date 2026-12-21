#!/usr/bin/env python3
"""
gen.py - builds the Markdown sources of the Team 12 code explorer.

    python3 site/gen.py [--strict]

1. Reads every file listed in site/config.yml from the pinned commit
   (git show <pin>:<path>), never from the working tree.
2. Finds the symbols in it: C functions, macros, types and file-scope
   variables; shell functions, shared variables and script sections;
   Makefile variables and rules. Each symbol knows its exact line range.
3. Builds the call graph ("calls", "called by", "uses") by resolving the
   identifiers in every body against the symbols visible from that file.
4. Joins each symbol's code with its explanation from
   site/content/<lang>/code/<file>.yml and writes one page per module,
   one page per member, a symbol index and the hand-written pages to
   site/build/docs_<lang>/, plus site/build/mkdocs.<lang>.yml.

With --strict it exits with 1 if any symbol has no explanation in any
language, or if a [[link]] in a text cannot be resolved.
"""
import os
import re
import shutil
import subprocess
import sys
from collections import defaultdict

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BUILD = os.path.join(HERE, "build")
LANGS = os.environ.get("SITE_LANGS", "en,ru").split(",")

# ---------------------------------------------------------------------------
# UI strings
# ---------------------------------------------------------------------------

T = {
    "en": {
        "site_name": "T12 JobRunner — code explained",
        "site_desc": "Every file, function and global of the Team 12 job runner, explained.",
        "home": "Home", "arch": "How it connects", "team": "Team", "code": "Code",
        "index": "Symbol index", "glossary": "Glossary",
        "arch_overview": "Overview", "arch_lifecycle": "Life of a job",
        "arch_threads": "Server threads and locking", "arch_scenarios": "Failure scenarios",
        "arch_protocol": "Protocol", "arch_callgraph": "Call graph",
        "team_all": "All members",
        "owner": "Owner", "files": "Files", "course": "the course (given, never changed)",
        "view_file": "View the whole file on GitHub",
        "g_macro": "Macros and constants", "g_type": "Types", "g_global": "Global state",
        "g_function": "Functions", "g_variable": "Shared variables", "g_section": "Script sections",
        "g_rule": "Rules", "g_mvar": "Variables", "g_file": "Whole file",
        "k_macro": "macro", "k_type": "type", "k_global": "global variable",
        "k_function": "function", "k_static": "static", "k_variable": "shell variable",
        "k_section": "script section", "k_rule": "make rule", "k_mvar": "make variable",
        "k_cond": "make conditional", "k_file": "file", "k_shfunc": "shell function",
        "calls": "Calls", "called_by": "Called by", "uses": "Uses", "used_by": "Used by",
        "declared": "Declared in",
        "missing": "Explanation not written yet.",
        "graph_module": "Call graph inside this module",
        "graph_legend": "Solid arrows: calls inside the module. Dashed: calls into other modules.",
        "col_symbol": "Symbol", "col_kind": "Kind", "col_file": "File", "col_owner": "Owner",
        "col_summary": "What it does", "col_module": "Module",
        "member_code": "Code owned", "member_symbols": "Every symbol, one line each",
        "pinned": "Code shown from commit",
        "all_symbols_intro": "Every function, macro, type, global and script section on this site, in alphabetical order. Use the search box (top right) to jump faster.",
    },
    "ru": {
        "site_name": "T12 JobRunner — разбор кода",
        "site_desc": "Каждый файл, функция и глобальная переменная проекта Team 12 с объяснением.",
        "home": "Главная", "arch": "Как всё связано", "team": "Команда", "code": "Код",
        "index": "Указатель символов", "glossary": "Глоссарий",
        "arch_overview": "Обзор", "arch_lifecycle": "Жизнь задачи",
        "arch_threads": "Потоки и блокировки сервера", "arch_scenarios": "Сценарии сбоев",
        "arch_protocol": "Протокол", "arch_callgraph": "Граф вызовов",
        "team_all": "Все участники",
        "owner": "Владелец", "files": "Файлы", "course": "курс (дано, не изменяется)",
        "view_file": "Открыть весь файл на GitHub",
        "g_macro": "Макросы и константы", "g_type": "Типы", "g_global": "Глобальное состояние",
        "g_function": "Функции", "g_variable": "Общие переменные", "g_section": "Части скрипта",
        "g_rule": "Правила", "g_mvar": "Переменные", "g_file": "Файл целиком",
        "k_macro": "макрос", "k_type": "тип", "k_global": "глобальная переменная",
        "k_function": "функция", "k_static": "static", "k_variable": "переменная shell",
        "k_section": "часть скрипта", "k_rule": "правило make", "k_mvar": "переменная make",
        "k_cond": "условие make", "k_file": "файл", "k_shfunc": "функция shell",
        "calls": "Вызывает", "called_by": "Кто вызывает", "uses": "Использует", "used_by": "Где используется",
        "declared": "Объявлена в",
        "missing": "Объяснение ещё не написано.",
        "graph_module": "Граф вызовов внутри модуля",
        "graph_legend": "Сплошные стрелки: вызовы внутри модуля. Пунктир: вызовы в другие модули.",
        "col_symbol": "Символ", "col_kind": "Вид", "col_file": "Файл", "col_owner": "Владелец",
        "col_summary": "Что делает", "col_module": "Модуль",
        "member_code": "Код участника", "member_symbols": "Все символы, по строке на каждый",
        "pinned": "Код показан из коммита",
        "all_symbols_intro": "Все функции, макросы, типы, глобальные переменные и части скриптов на сайте, по алфавиту. Поиск (вверху справа) работает быстрее.",
    },
}

GROUP_ORDER = ["file", "macro", "type", "global", "variable", "mvar", "rule", "function", "section"]
GROUP_KEY = {"file": "g_file", "macro": "g_macro", "type": "g_type", "global": "g_global",
             "variable": "g_variable", "mvar": "g_mvar", "rule": "g_rule",
             "function": "g_function", "section": "g_section"}

problems = []   # collected for --strict


# ---------------------------------------------------------------------------
# Reading files from the pinned commit
# ---------------------------------------------------------------------------

def git(*args):
    return subprocess.run(["git", "-C", ROOT, *args], check=True,
                          capture_output=True, text=True).stdout


def read_pinned(sha, path):
    return git("show", f"{sha}:{path}")


# ---------------------------------------------------------------------------
# Symbols
# ---------------------------------------------------------------------------

class Sym:
    def __init__(self, file, name, kind, start, end, body, static=False, group=None):
        self.file = file          # "src/server.c"
        self.name = name          # "dispatch"
        self.kind = kind          # function | macro | type | global | variable | section | rule | mvar | cond | file
        self.group = group or kind
        self.start = start        # first line shown (1-based, leading comment included)
        self.end = end            # last line shown
        self.body = body          # code text used for finding references
        self.static = static
        self.module = None
        self.anchor = None
        self.decl = None          # (file, start, end) of a header prototype
        self.calls, self.uses = [], []
        self.called_by, self.used_by = [], []

    @property
    def base(self):
        return os.path.basename(self.file)

    @property
    def key(self):
        return f"{self.base}:{self.name}"

    def label(self):
        return f"{self.name}()" if self.kind in ("function", "shfunc") else self.name


IDENT = re.compile(r"\b[A-Za-z_]\w*\b")


def mask_c(text):
    """Returns (masked, open_at_eol): comments and string/char contents are
    replaced by spaces (newlines kept), and for each line whether a block
    comment is still open at its end."""
    out = []
    open_eol = []
    i, n = 0, len(text)
    state = "code"
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "\n":
            if state == "line":
                state = "code"
            open_eol.append(state == "block")
            out.append("\n")
            i += 1
            continue
        if state == "code":
            if c == "/" and nxt == "*":
                state = "block"; out.append("  "); i += 2; continue
            if c == "/" and nxt == "/":
                state = "line"; out.append("  "); i += 2; continue
            if c == '"':
                state = "str"; out.append('"'); i += 1; continue
            if c == "'":
                state = "chr"; out.append("'"); i += 1; continue
            out.append(c); i += 1; continue
        if state == "block":
            if c == "*" and nxt == "/":
                state = "code"; out.append("  "); i += 2; continue
            out.append(" "); i += 1; continue
        if state == "line":
            out.append(" "); i += 1; continue
        if state in ("str", "chr"):
            q = '"' if state == "str" else "'"
            if c == "\\" and nxt:
                out.append("  " if nxt != "\n" else " "); i += 1 if nxt == "\n" else 2; continue
            if c == q:
                state = "code"; out.append(q); i += 1; continue
            out.append(" "); i += 1; continue
    if not text.endswith("\n"):
        open_eol.append(state == "block")
    return "".join(out), open_eol


def leading_comment_start(orig, masked, claimed, start):
    """Walks up from line index `start` over comment-only lines that are not
    part of an earlier statement. Returns the new first index."""
    k = start - 1
    while k >= 0 and not claimed[k] and orig[k].strip() and not masked[k].strip():
        k -= 1
    return k + 1


def parse_c(path, text):
    syms, protos = [], []
    orig = text.split("\n")
    masked_text, open_eol = mask_c(text)
    masked = masked_text.split("\n")
    while len(open_eol) < len(orig):
        open_eol.append(False)
    claimed = [False] * len(orig)
    n = len(orig)
    last_ifndef = None
    i = 0

    def extend_comment(e):
        while e < n - 1 and open_eol[e]:
            e += 1
        return e

    while i < n:
        m = masked[i]
        s = m.strip()
        if not s:
            i += 1
            continue
        if s.startswith("#"):
            e = i
            while e < n - 1 and (orig[e].rstrip().endswith("\\") or open_eol[e]):
                e += 1
            for k in range(i, e + 1):
                claimed[k] = True
            d = re.match(r"#\s*(define|ifndef)\s+(\w+)", s)
            if d and d.group(1) == "ifndef":
                last_ifndef = d.group(2)
            elif d and d.group(1) == "define":
                name = d.group(2)
                if name != last_ifndef:            # skip include guards
                    st = leading_comment_start(orig, masked, claimed, i)
                    body = "\n".join(masked[i:e + 1])
                    body = re.sub(r"#\s*define\s+\w+", "", body, count=1)
                    syms.append(Sym(path, name, "macro", st + 1, e + 1, body))
            i = e + 1
            continue

        # A top-level statement: function, type, variable or prototype.
        depth, kind, end = 0, None, None
        prefix = []
        j = i
        while j < n and end is None:
            for ch in masked[j]:
                if ch == "{":
                    if depth == 0 and kind is None:
                        p = " ".join(prefix).strip()
                        if re.match(r"(typedef|struct|enum|union)\b", p) or "=" in p or "(" not in p:
                            kind = "data"
                        else:
                            kind = "function"
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 0 and kind == "function":
                        end = j
                        break
                elif ch == ";" and depth == 0:
                    end = j
                    break
                if depth == 0 and kind is None:
                    prefix.append(ch)
            if end is None:
                prefix.append(" ")
                j += 1
        if end is None:
            break
        end = extend_comment(end)
        for k in range(i, end + 1):
            claimed[k] = True
        st = leading_comment_start(orig, masked, claimed, i)
        stmt = " ".join(masked[i:end + 1])
        stmt_flat = re.sub(r"\s+", " ", stmt).strip()
        body = "\n".join(masked[i:end + 1])
        static = bool(re.match(r"(static|static inline)\b", stmt_flat))

        if kind == "function":
            head = stmt_flat.split("{", 1)[0]
            name = name_before_paren(head)
            if name:
                syms.append(Sym(path, name, "function", st + 1, end + 1, body, static=static))
        elif re.match(r"typedef\b", stmt_flat):
            tail = stmt_flat.rsplit("}", 1)[-1] if "}" in stmt_flat else stmt_flat
            ids = IDENT.findall(tail.replace(";", " "))
            if ids:
                syms.append(Sym(path, ids[-1], "type", st + 1, end + 1, body))
        elif re.match(r"enum\b", stmt_flat):
            named = re.match(r"enum\s+(\w+)\s*\{", stmt_flat)
            if named:
                name = named.group(1)
            else:
                members = re.findall(r"[{,]\s*([A-Za-z_]\w*)", stmt_flat)
                pre = os.path.commonprefix(members) if members else "enum"
                name = (pre.rstrip("_") + "_*") if pre else "enum"
            syms.append(Sym(path, name, "type", st + 1, end + 1, body))
        elif "(" in stmt_flat and ("=" not in stmt_flat or stmt_flat.index("(") < stmt_flat.index("=")):
            name = name_before_paren(stmt_flat)
            if name:
                protos.append((name, path, st + 1, end + 1))
        else:
            lhs = stmt_flat.split("=", 1)[0].split(";", 1)[0]
            lhs = re.sub(r"\[[^\]]*\]", "", lhs)
            ids = IDENT.findall(lhs)
            if ids and not stmt_flat.startswith("extern"):
                syms.append(Sym(path, ids[-1], "global", st + 1, end + 1, body, static=static))
        i = end + 1
    return syms, protos


def name_before_paren(s):
    depth = 0
    for idx, ch in enumerate(s):
        if ch == "(":
            m = re.search(r"([A-Za-z_]\w*)\s*$", s[:idx])
            return m.group(1) if m else None
    return None


def slugify(text, words=6):
    t = re.sub(r"[^a-z0-9]+", "-", text.lower()).strip("-")
    return "-".join(t.split("-")[:words]) or "section"


def parse_sh(path, text):
    """Shell: functions, shared UPPERCASE variables before the first
    function or section, and top-level sections that start with a comment
    after a blank line."""
    syms = []
    lines = text.split("\n")
    n = len(lines)
    if lines and lines[-1] == "":
        n -= 1
    # header: shebang + first comment block
    h = 0
    while h < n and (lines[h].startswith("#") or (h == 0 and lines[h].startswith("#!"))):
        h += 1
    syms.append(Sym(path, "header", "file", 1, max(h, 1), "", group="file"))
    in_func = None
    owner = [None] * n      # which symbol each top-level line belongs to
    i = h
    seen_block = False
    cur_section = None
    pending_vars_area = True
    funcs = []
    while i < n:
        line = lines[i]
        fm = re.match(r"^([A-Za-z_]\w*)\(\)\s*\{", line)
        if fm:
            st = i
            while st - 1 >= h and lines[st - 1].lstrip().startswith("#"):
                st -= 1
            e = i
            while e < n and lines[e].rstrip() != "}":
                e += 1
            sym = Sym(path, fm.group(1), "shfunc", st + 1, e + 1,
                      strip_sh_comments("\n".join(lines[i + 1:e])), group="function")
            syms.append(sym)
            if cur_section and cur_section.end >= st + 1:
                cur_section.end = st  # cut a section that ran into the function
                trim_end(cur_section, lines)
            cur_section = None
            pending_vars_area = False
            i = e + 1
            continue
        vm = re.match(r"^([A-Z_][A-Z0-9_]*)=", line)
        if vm and pending_vars_area and cur_section is None:
            st = i
            while st - 1 >= h and lines[st - 1].lstrip().startswith("#") and lines[st - 1].strip() != "#":
                st -= 1
            syms.append(Sym(path, vm.group(1), "variable", st + 1, i + 1,
                            strip_sh_comments(line.split("=", 1)[1]), group="variable"))
            i += 1
            continue
        starts_section = (line.startswith("#") and i > 0 and lines[i - 1].strip() == ""
                          and not line.startswith("#!"))
        if starts_section:
            # a comment block right above a function belongs to the function
            k = i
            while k < n and lines[k].startswith("#"):
                k += 1
            if k < n and re.match(r"^([A-Za-z_]\w*)\(\)\s*\{", lines[k]):
                if cur_section is not None:
                    cur_section.end = i
                    trim_end(cur_section, lines)
                    cur_section = None
                i = k
                continue
        if starts_section or (cur_section is None and line.strip() and not line.startswith("source ")
                              and not re.match(r"^([A-Z_][A-Z0-9_]*)=", line) and not line.startswith("#")):
            if cur_section is not None:
                cur_section.end = i
                trim_end(cur_section, lines)
            title = line.lstrip("#").strip() if line.startswith("#") else line.strip()
            cur_section = Sym(path, slugify(title), "section", i + 1, n, "", group="section")
            cur_section.title = title
            syms.append(cur_section)
            pending_vars_area = False
        i += 1
    if cur_section is not None:
        cur_section.end = n
        trim_end(cur_section, lines)
    # a section that is only a comment (a "# Row 7" title line) is merged
    # into the section that follows it
    merged = []
    carry = None
    for s in syms:
        if s.kind != "section":
            merged.append(s)
            continue
        if carry is not None:
            s.start, s.title = carry.start, carry.title
            s.name = carry.name
            carry = None
        code = [x for x in lines[s.start - 1:s.end] if x.strip() and not x.lstrip().startswith("#")]
        if not code:
            carry = s
            continue
        merged.append(s)
    syms = merged
    for s in syms:
        if s.kind == "section":
            s.body = strip_sh_comments("\n".join(lines[s.start - 1:s.end]))
    # make section names unique inside a file
    seen = defaultdict(int)
    for s in syms:
        if s.kind == "section":
            seen[s.name] += 1
            if seen[s.name] > 1:
                s.name = f"{s.name}-{seen[s.name]}"
    return syms


def trim_end(sym, lines):
    while sym.end > sym.start and not lines[sym.end - 1].strip():
        sym.end -= 1


def strip_sh_comments(text):
    out = []
    for ln in text.split("\n"):
        if ln.lstrip().startswith("#"):
            continue
        out.append(re.sub(r"\s#\s.*$", "", ln))
    return "\n".join(out)


def parse_make(path, text):
    syms = []
    lines = text.split("\n")
    n = len(lines)
    if lines and lines[-1] == "":
        n -= 1
    h = 0
    while h < n and lines[h].startswith("#"):
        h += 1
    syms.append(Sym(path, "header", "file", 1, max(h, 1), "", group="file"))
    i = h
    while i < n:
        line = lines[i]
        st = i
        while st - 1 >= h and lines[st - 1].startswith("#"):
            st -= 1
        vm = re.match(r"^([A-Za-z_]\w*)\s*[:+?]?=", line)
        rm = re.match(r"^([A-Za-z_.][\w.]*)\s*:(?!=)", line)
        cm = re.match(r"^ifeq\s*\(\$\((\w+)\)", line)
        if cm:
            e = i
            while e < n and not lines[e].startswith("endif"):
                e += 1
            syms.append(Sym(path, f"ifeq-{cm.group(1)}", "cond", st + 1, e + 1,
                            "\n".join(lines[i:e + 1]), group="mvar"))
            i = e + 1
            continue
        if vm:
            syms.append(Sym(path, vm.group(1), "mvar", st + 1, i + 1,
                            line.split("=", 1)[1], group="mvar"))
        elif rm:
            e = i
            while e + 1 < n and lines[e + 1].startswith("\t"):
                e += 1
            syms.append(Sym(path, rm.group(1), "rule", st + 1, e + 1,
                            "\n".join(lines[i:e + 1]), group="rule"))
            i = e + 1
            continue
        i += 1
    return syms


def parse_plain(path, text):
    n = len(text.rstrip("\n").split("\n"))
    return [Sym(path, "file", "file", 1, n, "", group="file")]


# ---------------------------------------------------------------------------
# Resolution: which symbol does an identifier in a body refer to?
# ---------------------------------------------------------------------------

def includes_of(texts):
    inc = {}
    for path, text in texts.items():
        if path.endswith((".c", ".h")):
            names = re.findall(r'#\s*include\s+"([^"]+)"', text)
            inc[path] = ["src/" + x for x in names]
    def closure(p, seen=None):
        seen = seen or set()
        for q in inc.get(p, []):
            if q not in seen:
                seen.add(q)
                closure(q, seen)
        return seen
    return {p: closure(p) for p in inc}


def build_graph(syms, texts, cfg):
    inc = includes_of(texts)
    by_file = defaultdict(dict)
    for s in syms:
        by_file[s.file].setdefault(s.name, s)
    prog_files = defaultdict(set)
    for files in cfg["programs"].values():
        for f in files:
            prog_files[f] |= set(files)

    def visible(path, name):
        own = by_file[path].get(name)
        if own:
            return own
        if path.endswith((".c", ".h")):
            for h in sorted(inc.get(path, ())):
                s = by_file[h].get(name)
                if s:
                    return s
            for f in sorted(prog_files.get(path, ())):
                s = by_file[f].get(name)
                if s and s.kind == "function" and not s.static:
                    return s
            return None
        if path.endswith(".sh"):
            return by_file["tests/lib.sh"].get(name)
        return None

    for s in syms:
        if not s.body:
            continue
        if s.file.endswith(".sh"):
            words = set(re.findall(r"\$\{?([A-Z_][A-Z0-9_]*)", s.body))
            cmds = set(re.findall(r"(?:^|[\s;|&(`]|\$\()([a-z_]\w*)\b", s.body, re.M))
            for w in sorted(cmds):
                t = visible(s.file, w)
                if t and t is not s and t.kind == "shfunc":
                    s.calls.append(t)
            for w in sorted(words):
                t = visible(s.file, w)
                if t and t is not s and t.kind == "variable":
                    s.uses.append(t)
            continue
        if s.file == "Makefile":
            for w in sorted(set(re.findall(r"\$\((\w+)\)", s.body))):
                t = by_file["Makefile"].get(w)
                if t and t is not s:
                    s.uses.append(t)
            continue
        seen = set()
        for w in IDENT.findall(s.body):
            if w == s.name or w in seen:
                continue
            seen.add(w)
            t = visible(s.file, w)
            if not t or t is s:
                continue
            (s.calls if t.kind == "function" else s.uses).append(t)
    for s in syms:
        for t in s.calls:
            t.called_by.append(s)
        for t in s.uses:
            t.used_by.append(s)


# ---------------------------------------------------------------------------
# Texts and links
# ---------------------------------------------------------------------------

def load_yaml(path):
    if not os.path.exists(path):
        return {}
    with open(path, encoding="utf-8") as f:
        return yaml.safe_load(f) or {}


class Linker:
    """Turns [[name]] / [[file:name]] in texts into relative Markdown links."""

    def __init__(self, syms):
        self.by_name = defaultdict(list)
        self.by_key = {}
        for s in syms:
            self.by_name[s.name].append(s)
            self.by_key[s.key] = s

    def find(self, ref):
        if ":" in ref:
            return self.by_key.get(ref)
        cands = self.by_name.get(ref, [])
        return cands[0] if len(cands) == 1 else None

    def href(self, sym, from_page):
        target = f"code/{sym.module}.md"
        rel = os.path.relpath(target, os.path.dirname(from_page) or ".")
        return f"{rel}#{sym.anchor}"

    def link(self, sym, from_page, label=None):
        return f"[`{label or sym.label()}`]({self.href(sym, from_page)})"

    def expand(self, text, from_page, where):
        def rep(m):
            ref = m.group(1)
            label = m.group(2)
            s = self.find(ref)
            if not s:
                problems.append(f"unresolved link [[{ref}]] in {where}")
                return f"`{ref}`"
            return self.link(s, from_page, label)
        # never touch fenced code (Mermaid uses [[...]] for a node shape)
        parts = re.split(r"(^ *```.*?^ *```[ \t]*$)", text, flags=re.M | re.S)
        for k in range(0, len(parts), 2):
            parts[k] = re.sub(r"\[\[([^\]|]+?)(?:\|([^\]]+))?\]\]", rep, parts[k])
        return "".join(parts)


def first_sentence(md):
    if not md:
        return ""
    t = re.sub(r"\[\[([^\]|]+?)(?:\|([^\]]+))?\]\]", lambda m: m.group(2) or m.group(1).split(":")[-1], md)
    t = t.strip().split("\n\n")[0].replace("\n", " ")
    m = re.match(r"(.+?[.!?])(\s|$)", t)
    s = m.group(1) if m else t
    return s.replace("|", "\\|")


# ---------------------------------------------------------------------------
# Rendering
# ---------------------------------------------------------------------------

def permalink(cfg, sha, path, a=None, b=None):
    url = f"https://github.com/{cfg['repo']}/blob/{sha}/{path}"
    if a:
        url += f"#L{a}" + (f"-L{b}" if b and b != a else "")
    return url


def lang_of(path):
    if path.endswith((".c", ".h")):
        return "c"
    if path.endswith(".sh"):
        return "bash"
    if path == "Makefile":
        return "makefile"
    return "text"


def code_block(lines, start, end, lang, indent=""):
    body = "\n".join(lines[start - 1:end])
    fence = "````" if "```" in body else "```"
    out = [f"{fence}{lang} linenums=\"{start}\""]
    out += body.split("\n")
    out.append(fence)
    return "\n".join(indent + x if x else x for x in out)


def kind_label(s, L):
    if s.kind == "function":
        k = L["k_function"] + (" · " + L["k_static"] if s.static else "")
    elif s.kind == "global":
        k = L["k_global"] + (" · " + L["k_static"] if s.static else "")
    else:
        k = L.get("k_" + s.kind, s.kind)
    return k


def ref_list(items, page, linker):
    uniq = []
    for t in items:
        if t not in uniq:
            uniq.append(t)
    return " · ".join(linker.link(t, page) for t in uniq)


def render_symbol(s, lang, L, texts, linker, file_lines, cfg, sha, page, level="####"):
    out = []
    title = s.label()
    if s.kind == "section":
        title = getattr(s, "title", s.name)
    if s.kind == "file":
        title = L["k_file"] + " " + s.base if s.name != "header" else s.base
    out.append(f"{level} `{title}` {{ #{s.anchor} }}")
    out.append("")
    gh = permalink(cfg, sha, s.file, s.start, s.end)
    out.append(f'<span class="sym-meta">{kind_label(s, L)} · '
               f'<a href="{gh}">{s.file}:{s.start}–{s.end}</a></span>')
    out.append("")
    out.append(code_block(file_lines[s.file], s.start, s.end, lang_of(s.file)))
    out.append("")
    if s.decl:
        df, da, db = s.decl
        out.append(f'??? info "{L["declared"]} `{os.path.basename(df)}`, {da}–{db}"')
        out.append("")
        out.append(code_block(file_lines[df], da, db, "c", indent="    "))
        out.append("")
    text = texts.get(s.name)
    if text:
        out.append(linker.expand(str(text).strip(), page, f"{lang}:{s.key}"))
    else:
        problems.append(f"missing {lang} text: {s.key}")
        out.append(f'!!! warning "{L["missing"]}"')
    out.append("")
    rel = []
    if s.calls:
        rel.append(f"**{L['calls']}:** {ref_list(s.calls, page, linker)}")
    if s.called_by:
        rel.append(f"**{L['called_by']}:** {ref_list(s.called_by, page, linker)}")
    if s.uses:
        rel.append(f"**{L['uses']}:** {ref_list(s.uses, page, linker)}")
    if s.used_by:
        rel.append(f"**{L['used_by']}:** {ref_list(s.used_by, page, linker)}")
    if rel:
        out.append('<div class="sym-rel" markdown>')
        out.append("")
        out.append("<br>\n".join(rel))
        out.append("")
        out.append("</div>")
        out.append("")
    return "\n".join(out)


def mermaid_id(s):
    return re.sub(r"\W", "_", f"{s.base}_{s.name}")


def module_graph(mod_syms, L):
    funcs = [s for s in mod_syms if s.kind in ("function", "shfunc", "section")]
    names = set(funcs)
    edges, ext = [], {}
    for s in funcs:
        for t in dict.fromkeys(s.calls):
            if t in names:
                edges.append((s, t, "-->"))
            else:
                ext[t] = True
                edges.append((s, t, "-.->"))
    if not edges:
        return ""
    out = ["```mermaid", "flowchart LR"]
    for s in funcs:
        lab = getattr(s, "title", None) or s.label()
        out.append(f'  {mermaid_id(s)}["{lab}"]')
    for t in ext:
        out.append(f'  {mermaid_id(t)}(["{t.label()} · {t.base}"]):::ext')
    for a, b, arrow in edges:
        out.append(f"  {mermaid_id(a)} {arrow} {mermaid_id(b)}")
    out.append("  classDef ext fill:#eef,stroke:#88a,stroke-dasharray:3 3")
    out.append("```")
    return "\n".join(out)


def owner_name(cfg, oid, L):
    if oid == "course":
        return L["course"]
    for m in cfg["members"]:
        if m["id"] == oid:
            return f"[{m['name']}](../members/{m['id']}.md)"
    return oid


def render_module(mod, lang, L, syms, texts_by_file, mod_intro, linker, file_lines, cfg, sha):
    page = f"code/{mod['id']}.md"
    mod_syms = [s for s in syms if s.module == mod["id"]]
    out = [f"# {mod['title'][lang]}", ""]
    files = ", ".join(f"[`{f}`]({permalink(cfg, sha, f)})" for f in mod["files"])
    out.append(f'<div class="mod-meta" markdown>**{L["owner"]}:** {owner_name(cfg, mod["owner"], L)} · '
               f'**{L["files"]}:** {files}</div>')
    out.append("")
    intro = mod_intro.get(mod["id"])
    if intro:
        out.append(linker.expand(str(intro).strip(), page, f"{lang}:module {mod['id']}"))
        out.append("")
    else:
        problems.append(f"missing {lang} module intro: {mod['id']}")
    g = module_graph(mod_syms, L)
    if g:
        out.append(f'??? abstract "{L["graph_module"]}"')
        out.append("")
        out.append(f"    {L['graph_legend']}")
        out.append("")
        out.append("\n".join("    " + x for x in g.split("\n")))
        out.append("")
    for f in mod["files"]:
        fsyms = [s for s in mod_syms if s.file == f]
        texts = texts_by_file.get(f, {})
        anchor = "file-" + slugify(os.path.basename(f))
        out.append(f"## `{f}` {{ #{anchor} }}")
        out.append("")
        ftext = texts.get("_file")
        if ftext:
            out.append(linker.expand(str(ftext).strip(), page, f"{lang}:{f}:_file"))
            out.append("")
        else:
            problems.append(f"missing {lang} file text: {f}")
        out.append(f"[:octicons-mark-github-16: {L['view_file']}]({permalink(cfg, sha, f)})")
        out.append("")
        for g_ in GROUP_ORDER:
            gs = [s for s in fsyms if s.group == g_]
            if not gs:
                continue
            if not (g_ == "file" and len(gs) == 1 and gs[0].name == "header"):
                out.append(f"### {L[GROUP_KEY[g_]]} {{ #{anchor}-{g_} }}")
                out.append("")
            for s in gs:
                out.append(render_symbol(s, lang, L, texts, linker, file_lines, cfg, sha, page))
    return page, "\n".join(out)


def render_member(member, lang, L, cfg, syms, member_texts, linker, texts_by_file):
    page = f"members/{member['id']}.md"
    out = [f"# {member['name']}", "", f"*{member['role'][lang]}*", ""]
    t = member_texts.get(member["id"])
    if t:
        out.append(linker.expand(str(t).strip(), page, f"{lang}:member {member['id']}"))
        out.append("")
    else:
        problems.append(f"missing {lang} member text: {member['id']}")
    out.append(f"## {L['member_code']}")
    out.append("")
    for mid in member["modules"]:
        mod = next(m for m in cfg["modules"] if m["id"] == mid)
        files = ", ".join(f"`{f}`" for f in mod["files"])
        out.append(f"- [{mod['title'][lang]}](../code/{mid}.md) — {files}")
    out.append("")
    out.append(f"## {L['member_symbols']}")
    out.append("")
    out.append(f"| {L['col_symbol']} | {L['col_kind']} | {L['col_file']} | {L['col_summary']} |")
    out.append("|---|---|---|---|")
    for s in syms:
        if s.module in member["modules"] and s.kind != "file":
            summ = first_sentence(texts_by_file.get(s.file, {}).get(s.name, ""))
            title = getattr(s, "title", None) or s.label()
            out.append(f"| [`{title}`]({linker.href(s, page)}) | {kind_label(s, L)} | `{s.base}` | {summ} |")
    out.append("")
    return page, "\n".join(out)


def render_index(lang, L, cfg, syms, linker, texts_by_file):
    page = "reference/index.md"
    out = [f"# {L['index']}", "", L["all_symbols_intro"], "",
           f"| {L['col_symbol']} | {L['col_kind']} | {L['col_file']} | {L['col_owner']} | {L['col_summary']} |",
           "|---|---|---|---|---|"]
    owners = {m["id"]: m["owner"] for m in cfg["modules"]}
    names = {m["id"]: m["name"] for m in cfg["members"]}
    for s in sorted((s for s in syms if s.kind != "file"),
                    key=lambda s: ((getattr(s, "title", None) or s.name).lower(), s.file)):
        o = owners[s.module]
        oname = names.get(o, "—")
        summ = first_sentence(texts_by_file.get(s.file, {}).get(s.name, ""))
        title = getattr(s, "title", None) or s.label()
        out.append(f"| [`{title}`]({linker.href(s, page)}) | {kind_label(s, L)} | `{s.base}` | {oname} | {summ} |")
    out.append("")
    return page, "\n".join(out)


def render_callgraph_block(lang, L, cfg, syms):
    """Module-level graph: one node per module, one edge per pair with the
    number of distinct calls and up to three example function names."""
    pairs = defaultdict(set)
    for s in syms:
        for t in s.calls:
            if s.module != t.module:
                pairs[(s.module, t.module)].add(t.name)
    titles = {m["id"]: m["title"][lang] for m in cfg["modules"]}
    out = ["```mermaid", "flowchart LR"]
    linked = {x for pair in pairs for x in pair}
    for m in cfg["modules"]:
        if m["id"] in linked:
            out.append(f'  {m["id"]}["{titles[m["id"]]}"]')
    for (a, b), names in sorted(pairs.items()):
        ex = ", ".join(sorted(names)[:3]) + (" …" if len(names) > 3 else "")
        out.append(f'  {a} -->|"{len(names)}: {ex}"| {b}')
    out.append("```")
    lines = ["\n".join(out), ""]
    # also a table of every cross-module call
    hdr = {"en": ("From", "Calls", "In module"), "ru": ("Откуда", "Вызывает", "В модуле")}[lang]
    lines.append(f"| {hdr[0]} | {hdr[1]} | {hdr[2]} |")
    lines.append("|---|---|---|")
    rows = []
    for s in syms:
        for t in dict.fromkeys(s.calls):
            if s.module != t.module:
                rows.append((s, t))
    page = "architecture/callgraph.md"
    for s, t in sorted(rows, key=lambda p: (p[0].module, p[0].name, p[1].name)):
        lines.append(f"| {LINKER.link(s, page)} `{s.base}` | {LINKER.link(t, page)} `{t.base}` | {titles[t.module]} |")
    return "\n".join(lines)


LINKER = None


# ---------------------------------------------------------------------------
# mkdocs.yml
# ---------------------------------------------------------------------------

def mkdocs_config(lang, L, cfg, sha):
    other = "ru" if lang == "en" else "en"
    base = cfg["site_url"].rstrip("/") + "/"
    url = base if lang == "en" else base + "ru/"
    nav = [
        {L["home"]: "index.md"},
        {L["arch"]: [
            {L["arch_overview"]: "architecture/index.md"},
            {L["arch_lifecycle"]: "architecture/lifecycle.md"},
            {L["arch_threads"]: "architecture/threads.md"},
            {L["arch_scenarios"]: "architecture/scenarios.md"},
            {L["arch_protocol"]: "architecture/protocol.md"},
            {L["arch_callgraph"]: "architecture/callgraph.md"},
        ]},
        {L["team"]: [{L["team_all"]: "members/index.md"}] +
            [{f"{m['name']} — {m['role'][lang].split('·')[-1].strip()}": f"members/{m['id']}.md"}
             for m in cfg["members"]]},
        {L["code"]: [{m["title"][lang]: f"code/{m['id']}.md"} for m in cfg["modules"]]},
        {L["index"]: "reference/index.md"},
        {L["glossary"]: "glossary.md"},
    ]
    path_prefix = re.sub(r"^https?://[^/]+", "", base)
    return {
        "site_name": L["site_name"],
        "site_description": L["site_desc"],
        "site_url": url,
        "repo_url": f"https://github.com/{cfg['repo']}",
        "repo_name": cfg["repo"],
        "edit_uri": "",
        "docs_dir": f"docs_{lang}",
        "site_dir": "site" if lang == "en" else "site/ru",
        "theme": {
            "name": "material",
            "language": lang,
            "features": ["navigation.tabs", "navigation.sections", "navigation.top",
                         "navigation.indexes", "navigation.footer", "toc.follow",
                         "search.highlight", "search.suggest", "content.code.copy"],
            "palette": [
                {"media": "(prefers-color-scheme: light)", "scheme": "default",
                 "primary": "indigo", "accent": "teal",
                 "toggle": {"icon": "material/weather-night", "name": "Dark"}},
                {"media": "(prefers-color-scheme: dark)", "scheme": "slate",
                 "primary": "indigo", "accent": "teal",
                 "toggle": {"icon": "material/weather-sunny", "name": "Light"}},
            ],
            "icon": {"repo": "fontawesome/brands/github", "logo": "material/cog-play"},
        },
        "extra": {
            "pin": sha,
            "alternate": [
                {"name": "English", "link": path_prefix, "lang": "en"},
                {"name": "Русский", "link": path_prefix + "ru/", "lang": "ru"},
            ],
        },
        "extra_css": ["assets/extra.css"],
        "extra_javascript": ["assets/extra.js"],
        "plugins": [{"search": {"lang": [lang, other] if lang == "ru" else ["en"]}}],
        "markdown_extensions": [
            "admonition", "attr_list", "md_in_html", "tables", "footnotes", "def_list",
            {"toc": {"permalink": True, "toc_depth": 4}},
            "pymdownx.details",
            {"pymdownx.highlight": {"anchor_linenums": True, "line_spans": "__span",
                                    "pygments_lang_class": True}},
            "pymdownx.inlinehilite",
            {"pymdownx.superfences": {"custom_fences": [
                {"name": "mermaid", "class": "mermaid",
                 "format": "!!python/name:pymdownx.superfences.fence_code_format"}]}},
            {"pymdownx.emoji": {"emoji_index": "!!python/name:material.extensions.emoji.twemoji",
                                "emoji_generator": "!!python/name:material.extensions.emoji.to_svg"}},
            "pymdownx.tabbed", "pymdownx.mark", "pymdownx.keys",
        ],
        "validation": {"anchors": "warn", "unrecognized_links": "warn", "omitted_files": "warn"},
        "nav": nav,
    }


def dump_mkdocs(conf, path):
    text = yaml.safe_dump(conf, allow_unicode=True, sort_keys=False, width=200)
    # PyYAML quotes the !!python/name tags; mkdocs needs them as real tags.
    text = re.sub(r"'(!!python/name:[^']+)'", r"\1", text)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------

def main():
    global LINKER
    strict = "--strict" in sys.argv
    cfg = load_yaml(os.path.join(HERE, "config.yml"))
    sha = git("rev-parse", cfg["pin"] + "^{commit}").strip()

    texts, file_lines = {}, {}
    syms, protos = [], []
    for mod in cfg["modules"]:
        for f in mod["files"]:
            t = read_pinned(sha, f)
            texts[f] = t
            file_lines[f] = t.split("\n")
            if f.endswith((".c", ".h")):
                s, p = parse_c(f, t)
                protos += p
            elif f.endswith(".sh"):
                s = parse_sh(f, t)
            elif f == "Makefile":
                s = parse_make(f, t)
            else:
                s = parse_plain(f, t)
            for x in s:
                x.module = mod["id"]
            syms += s

    # header prototypes -> the function definition
    defs = {(s.name): s for s in syms if s.kind == "function" and not s.static}
    for name, pf, a, b in protos:
        if pf.endswith(".h") and name in defs:
            defs[name].decl = (pf, a, b)

    # anchors: the name, or file-name when a module has the same name twice
    count = defaultdict(int)
    for s in syms:
        count[(s.module, s.name)] += 1
    for s in syms:
        a = s.name if count[(s.module, s.name)] == 1 else f"{os.path.splitext(s.base)[0]}-{s.name}"
        if s.kind == "file":
            a = f"{slugify(s.base)}-{s.name}"
        s.anchor = re.sub(r"[^A-Za-z0-9_-]", "-", a)

    build_graph(syms, texts, cfg)
    LINKER = Linker(syms)

    if os.path.exists(BUILD):
        shutil.rmtree(BUILD)
    os.makedirs(BUILD)

    for lang in LANGS:
        L = T[lang]
        docs = os.path.join(BUILD, f"docs_{lang}")
        src_pages = os.path.join(HERE, "content", lang, "pages")
        shutil.copytree(src_pages, docs)
        shutil.copytree(os.path.join(HERE, "assets"), os.path.join(docs, "assets"))
        texts_by_file = {}
        for mod in cfg["modules"]:
            for f in mod["files"]:
                texts_by_file[f] = load_yaml(os.path.join(HERE, "content", lang, "code",
                                                          os.path.basename(f) + ".yml"))
                # a key with no symbol: the code changed or the key has a typo
                names = {s.name for s in syms if s.file == f} | {"_file"}
                for key in (texts_by_file[f] or {}):
                    if key not in names:
                        problems.append(f"unused {lang} text: {os.path.basename(f)}:{key}")
        mod_intro = load_yaml(os.path.join(HERE, "content", lang, "modules.yml"))
        member_texts = load_yaml(os.path.join(HERE, "content", lang, "members.yml"))
        os.makedirs(os.path.join(docs, "code"), exist_ok=True)
        os.makedirs(os.path.join(docs, "members"), exist_ok=True)
        os.makedirs(os.path.join(docs, "reference"), exist_ok=True)

        generated = {}
        for mod in cfg["modules"]:
            p, md = render_module(mod, lang, L, syms, texts_by_file, mod_intro, LINKER, file_lines, cfg, sha)
            generated[p] = md
        for m in cfg["members"]:
            p, md = render_member(m, lang, L, cfg, syms, member_texts, LINKER, texts_by_file)
            generated[p] = md
        p, md = render_index(lang, L, cfg, syms, LINKER, texts_by_file)
        generated[p] = md

        # hand-written pages: expand [[links]] and generator placeholders
        for dirpath, _, files in os.walk(docs):
            for fn in files:
                if not fn.endswith(".md"):
                    continue
                full = os.path.join(dirpath, fn)
                rel = os.path.relpath(full, docs)
                with open(full, encoding="utf-8") as f:
                    md = f.read()
                md = md.replace("<!-- gen:module_graph -->", render_callgraph_block(lang, L, cfg, syms))
                md = md.replace("<!-- gen:pin -->",
                                f"[`{sha[:7]}`](https://github.com/{cfg['repo']}/tree/{sha})")
                generated.setdefault(rel, None)
                generated[rel] = LINKER.expand(md, rel, f"{lang}:{rel}")

        for rel, md in generated.items():
            full = os.path.join(docs, rel)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            with open(full, "w", encoding="utf-8") as f:
                f.write(md)

        dump_mkdocs(mkdocs_config(lang, L, cfg, sha), os.path.join(BUILD, f"mkdocs.{lang}.yml"))

    n_by_kind = defaultdict(int)
    for s in syms:
        n_by_kind[s.kind] += 1
    print(f"pin {sha[:7]}: {len(syms)} symbols " +
          ", ".join(f"{k}={v}" for k, v in sorted(n_by_kind.items())))
    uniq = sorted(set(problems))
    if uniq:
        print(f"{len(uniq)} problem(s):")
        for p in uniq[:400]:
            print("  " + p)
    if strict and uniq:
        sys.exit(1)


if __name__ == "__main__":
    main()
