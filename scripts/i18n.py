"""Ombra's translations (ombra/i18n.h): extract the template, check the .po files, update them.

  py -I scripts/i18n.py extract        write lang/ombra.pot from the source
  py -I scripts/i18n.py check          fail on a stale template, a stale or broken translation, or a
                                       .po missing from lang.rc; report what is left untranslated
  py -I scripts/i18n.py update CODE    create or refresh lang/CODE.po from the template: keeps what
                                       is translated, adds new strings empty, retires stale ones (#~)
  py -I scripts/i18n.py pseudo DIR     write DIR/qps-ploc.po, the pseudo-locale of the template only:
                                       with OMBRA_LANG_DIR=DIR, English left on screen is text the
                                       template misses

The template lists every literal passed to Tr, TrC, TrF, TrN, TrNF and N_ in the source. A call whose text
isn't a literal (a table's field) is found through N_ where the table is defined.
"""

import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LANG = os.path.join(ROOT, "lang")
POT = os.path.join(LANG, "ombra.pot")
RC = os.path.join(ROOT, "src", "ombra-ui", "lang.rc")
I18N_CPP = os.path.join(ROOT, "src", "ombra", "i18n.cpp")
BRAND_H = os.path.join(ROOT, "src", "ombra", "brand.h")
SOURCES = [os.path.join("src", "ombra"), os.path.join("src", "ombra-ui")]
SKIP = {os.path.join("src", "ombra", "i18n.h"), os.path.join("src", "ombra", "i18n.cpp")}

# gettext's Plural-Forms for each rule in i18n.cpp's kLanguages; a .po must use exactly this.
PLURAL_FORMS = {
    "PluralOne": "nplurals=1; plural=0;",
    "PluralNotOne": "nplurals=2; plural=(n != 1);",
    "PluralOver1": "nplurals=2; plural=(n > 1);",
    "PluralEastSlavic": "nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && n%10<=4 && (n%100<12 || n%100>14) ? 1 : 2);",
    "PluralPolish": "nplurals=3; plural=(n==1 ? 0 : n%10>=2 && n%10<=4 && (n%100<12 || n%100>14) ? 1 : 2);",
    "PluralCzech": "nplurals=3; plural=(n==1 ? 0 : (n>=2 && n<=4) ? 1 : 2);",
    "PluralRomanian": "nplurals=3; plural=(n==1 ? 0 : (n==0 || (n%100>0 && n%100<20)) ? 1 : 2);",
    "PluralLithuanian": "nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && (n%100<10 || n%100>=20) ? 1 : 2);",
    "PluralLatvian": "nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n != 0 ? 1 : 2);",
    "PluralSlovenian": "nplurals=4; plural=(n%100==1 ? 0 : n%100==2 ? 1 : n%100==3 || n%100==4 ? 2 : 3);",
}

CALLS = {"Tr": ("id",), "TrF": ("id",), "N_": ("id",), "TrC": ("ctx", "id"),
         "TrN": (None, "id", "plural"), "TrNF": (None, "id", "plural")}
# UI helpers that pass these arguments through Tr themselves (like xgettext's --keyword): their
# literal arguments are template text without an N_ at each call. Keep in step with screens.cpp's
# row_of lambdas and AppearanceRow, the Diagnostics card's button and the memory card's legend.
KEYWORDS = {"row_of": (0, 1), "AppearanceRow": (0, 1), "button": (0,), "legend": (0,)}
CALL_RE = re.compile(r"\b(TrNF|TrN|TrC|TrF|Tr|N_|" + "|".join(KEYWORDS) + r")\s*\(")
PLACEHOLDER_RE = re.compile(r"\{\d+\}")


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def registry():
    """code -> Plural-Forms, from kLanguages in i18n.cpp."""
    out = {}
    for code, forms, rule in re.findall(r'\{"([A-Za-z-]+)", L"[^"]*", (\d+), (\w+)\}', read(I18N_CPP)):
        expr = PLURAL_FORMS[rule]
        assert expr.startswith(f"nplurals={forms};"), f"{code}: {rule} isn't {forms} forms"
        out[code] = expr
    return out


def macros():
    return dict(re.findall(r'#define\s+(\w+)\s+"([^"]*)"', read(BRAND_H)))


# --- C++ source ----------------------------------------------------------------------------------

ESCAPES = {"n": "\n", "t": "\t", "r": "\r", '"': '"', "'": "'", "\\": "\\", "0": "\0"}


def split_args(text, start):
    """The top-level arguments of the call whose '(' is just before `start`, as raw text."""
    args, depth, i, cur = [], 0, start, start
    while i < len(text):
        c = text[i]
        if c in "\"'":
            q, i = c, i + 1
            while i < len(text) and text[i] != q:
                i += 2 if text[i] == "\\" else 1
        elif c == "/" and text.startswith("//", i):
            i = text.find("\n", i)
            if i < 0:
                break
            continue
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            if depth == 0:
                args.append(text[cur:i])
                return args
            depth -= 1
        elif c == "," and depth == 0:
            args.append(text[cur:i])
            cur = i + 1
        i += 1
    return None


def literal(arg, defs):
    """The value of `arg` when it is only string literals and brand macros, else None."""
    out, i, arg = [], 0, arg.strip()
    if not arg:
        return None
    while i < len(arg):
        if arg[i].isspace():
            i += 1
            continue
        m = re.match(r'(?:L|u8)?"', arg[i:])
        if m:
            i += m.end()
            while i < len(arg) and arg[i] != '"':
                if arg[i] == "\\":
                    nxt = arg[i + 1]
                    if nxt == "x":
                        h = re.match(r"[0-9A-Fa-f]+", arg[i + 2:]).group()
                        out.append(chr(int(h, 16)))
                        i += 2 + len(h)
                        continue
                    if nxt == "u":
                        out.append(chr(int(arg[i + 2:i + 6], 16)))
                        i += 6
                        continue
                    out.append(ESCAPES[nxt])
                    i += 2
                else:
                    out.append(arg[i])
                    i += 1
            i += 1
            continue
        m = re.match(r"\w+", arg[i:])
        if m and m.group() in defs:
            out.append(defs[m.group()])
            i += m.end()
            continue
        return None
    return "".join(out)


def top_level_split(arg, seps):
    """`arg` split at the characters in `seps` that sit outside quotes and brackets ("::" kept)."""
    parts, depth, i, cur = [], 0, 0, 0
    while i < len(arg):
        c = arg[i]
        if c in "\"'":
            q, i = c, i + 1
            while i < len(arg) and arg[i] != q:
                i += 2 if arg[i] == "\\" else 1
        elif c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif c == ":" and (arg.startswith("::", i) or arg[i - 1:i] == ":"):
            pass
        elif c in seps and depth == 0:
            parts.append(arg[cur:i])
            cur = i + 1
        i += 1
    parts.append(arg[cur:])
    return parts


def literals(arg, defs):
    """Every text `arg` can be: one literal, or each literal branch of `a ? L"x" : L"y"` (nested
    too). A branch that isn't a literal is a variable, which its N_ marks."""
    whole = literal(arg, defs)
    if whole is not None:
        return [whole]
    parts = top_level_split(arg, "?:")
    if len(parts) < 3:
        return []
    return [v for v in (literal(p, defs) for p in parts[1:]) if v is not None]


def extract():
    """{(ctx, id): {"plural": str|None, "refs": [path]}} in order of first use."""
    defs, found = macros(), {}
    for top in SOURCES:
        for dirpath, _, files in os.walk(os.path.join(ROOT, top)):
            for name in sorted(files):
                if not name.endswith((".cpp", ".h", ".inl")):
                    continue
                path = os.path.join(dirpath, name)
                if os.path.relpath(path, ROOT) in SKIP:
                    continue
                rel = os.path.relpath(path, ROOT).replace(os.sep, "/")
                text = read(path)
                for m in CALL_RE.finditer(text):
                    before = text[max(0, m.start() - 7):m.start()]
                    if before.endswith((".", "->")) or (before.endswith("::") and not before.endswith("ombra::")):
                        continue  # another class's Tr
                    args = split_args(text, m.end())
                    line = text.count("\n", 0, m.start()) + 1
                    if m.group(1) in KEYWORDS:
                        if not args:
                            continue
                        for pos in KEYWORDS[m.group(1)]:
                            for msgid in literals(args[pos], defs) if pos < len(args) else []:
                                e = found.setdefault(("", msgid), {"plural": None, "refs": []})
                                if e["plural"] is not None:
                                    sys.exit(f"{rel}:{line}: {msgid!r} is used both with and without a plural")
                                if rel not in e["refs"]:
                                    e["refs"].append(rel)
                        continue
                    roles = CALLS[m.group(1)]
                    if not args or len(args) < len(roles):
                        continue
                    vals = {}
                    for role, arg in zip(roles, args):
                        if role:
                            vals[role] = literal(arg, defs)
                    if "plural" in vals and (vals["id"] is None or vals["plural"] is None):
                        # N_ marks no plural pair, so text from a variable would never reach the template.
                        sys.exit(f"{rel}:{line}: {m.group(1)} needs both texts as literals at the call")
                    if "ctx" in vals and vals["ctx"] is None:
                        continue  # text from a variable: its N_ marks it
                    # Tr(cond ? L"a" : L"b"): each branch. A plural keeps its pair of literals.
                    ids = [vals["id"]] if "plural" in vals else literals(args[roles.index("id")], defs)
                    for msgid in ids:
                        if msgid is None:
                            continue
                        key = (vals.get("ctx", ""), msgid)
                        e = found.setdefault(key, {"plural": vals.get("plural"), "refs": []})
                        if e["plural"] != vals.get("plural"):
                            sys.exit(f"{rel}:{line}: {key[1]!r} is used both with and without a plural")
                        if rel not in e["refs"]:
                            e["refs"].append(rel)  # file only: a line number would stale on every edit above it
    return found


# --- .po files -----------------------------------------------------------------------------------

def po_quote(s):
    s = s.replace("\\", "\\\\").replace('"', '\\"').replace("\t", "\\t").replace("\r", "\\r")
    if "\n" not in s.rstrip("\n"):
        return '"' + s.replace("\n", "\\n") + '"'
    parts = s.split("\n")
    lines = [p + "\\n" for p in parts[:-1]] + ([parts[-1]] if parts[-1] else [])
    return '""\n' + "\n".join(f'"{p}"' for p in lines)


def po_unquote(s):
    s = s.strip()
    assert s.startswith('"') and s.endswith('"'), s
    return re.sub(r'\\(.)', lambda m: ESCAPES[m.group(1)], s[1:-1])


def parse_po(text):
    """[{ctx, id, plural, str: {i: s}, fuzzy, obsolete, comments}] including the header."""
    entries, cur, target = [], None, None

    def new():
        nonlocal cur
        cur = {"ctx": None, "id": None, "plural": None, "str": {}, "fuzzy": False,
               "obsolete": False, "comments": [], "refs": []}
        entries.append(cur)

    new()
    for raw in text.splitlines():
        line = raw.strip()
        obsolete = line.startswith("#~")
        if obsolete:
            line = line[2:].strip()
        if not line:
            target = None
            continue
        # An entry starts at its first comment, msgctxt or msgid.
        has_body = cur["id"] is not None
        if line.startswith("#"):
            target = None
            if has_body or cur["ctx"] is not None:
                new()
            if line.startswith("#,") and "fuzzy" in line:
                cur["fuzzy"] = True
            elif line.startswith("#:"):
                cur["refs"].append(line[2:].strip())
            elif line.startswith("# ") or line == "#":
                cur["comments"].append(raw)  # the translator's own; "#." and "#:" are regenerated
            continue
        if line.startswith('"'):
            field, i = target
            if i is None:
                cur[field] += po_unquote(line)
            else:
                cur["str"][i] += po_unquote(line)
            continue
        kw, _, val = line.partition(" ")
        if (kw == "msgctxt" and (has_body or cur["ctx"] is not None)) or (kw == "msgid" and has_body):
            new()
        cur["obsolete"] = cur["obsolete"] or obsolete
        if kw in ("msgctxt", "msgid", "msgid_plural"):
            field = {"msgctxt": "ctx", "msgid": "id", "msgid_plural": "plural"}[kw]
            cur[field] = po_unquote(val)
            target = (field, None)
        elif kw == "msgstr" or kw.startswith("msgstr["):
            i = 0 if kw == "msgstr" else int(kw[7:-1])
            cur["str"][i] = po_unquote(val)
            target = ("str", i)
        else:
            raise ValueError(f"unknown keyword {kw!r}")
    return [e for e in entries if e["id"] is not None]


def header(entries):
    for e in entries:
        if e["id"] == "" and not e["ctx"]:
            return dict(l.split(": ", 1) for l in e["str"].get(0, "").splitlines() if ": " in l)
    return {}


def write_entry(out, e, forms):
    for c in e.get("comments", []):
        out.append(c)
    if PLACEHOLDER_RE.search(e["id"]) or (e.get("plural") and PLACEHOLDER_RE.search(e["plural"])):
        out.append("#. {0}, {1}... are filled in; keep them, in any order")
    for r in e.get("refs", []):
        out.append(f"#: {r}")
    if e.get("fuzzy"):
        out.append("#, fuzzy")
    if e.get("ctx"):
        out.append(f"msgctxt {po_quote(e['ctx'])}")
    out.append(f"msgid {po_quote(e['id'])}")
    if e.get("plural") is not None:
        out.append(f"msgid_plural {po_quote(e['plural'])}")
        for i in range(forms):
            out.append(f"msgstr[{i}] {po_quote(e.get('str', {}).get(i, ''))}")
    else:
        out.append(f"msgstr {po_quote(e.get('str', {}).get(0, ''))}")
    out.append("")


def render_pot(found):
    out = ['# Ombra\'s English text, the template for lang/<code>.po. Generated by scripts/i18n.py:',
           '# edit the source, then run `py -I scripts/i18n.py extract`.',
           'msgid ""', 'msgstr ""', '"Content-Type: text/plain; charset=UTF-8\\n"', '']
    for (ctx, mid), e in found.items():
        write_entry(out, {"ctx": ctx, "id": mid, "plural": e["plural"], "refs": e["refs"]}, 2)
    return "\n".join(out)


def render_po(code, plural_forms, pot_entries, old_entries, old_header_extra):
    old = {(e["ctx"] or "", e["id"]): e for e in old_entries if not e["obsolete"] and e["id"]}
    forms = int(re.match(r"nplurals=(\d+)", plural_forms).group(1))
    out = ['msgid ""', 'msgstr ""', f'"Language: {code}\\n"', '"Content-Type: text/plain; charset=UTF-8\\n"',
           f'"Plural-Forms: {plural_forms}\\n"']
    out += [f'"{k}: {v}\\n"' for k, v in old_header_extra.items()]
    out.append("")
    used = set()
    for e in pot_entries:
        key = (e["ctx"] or "", e["id"])
        prev = old.get(key)
        used.add(key)
        write_entry(out, {**e, "comments": prev["comments"] if prev else [],
                          "str": prev["str"] if prev and (prev["plural"] is None) == (e["plural"] is None) else {},
                          "fuzzy": bool(prev and prev["fuzzy"])}, forms)
    for key, e in old.items():
        if key in used or not any(s for s in e["str"].values()):
            continue
        tmp = []
        write_entry(tmp, {**e, "refs": []}, forms)
        out += ["#~ " + l if l and not l.startswith("#") else l for l in tmp]
    return "\n".join(out)


def pot_entries():
    entries = parse_po(read(POT))
    return [e for e in entries if e["id"]]


# --- commands ------------------------------------------------------------------------------------

def cmd_extract():
    os.makedirs(LANG, exist_ok=True)
    text = render_pot(extract())
    with open(POT, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"lang/ombra.pot: {text.count(chr(10) + 'msgid ') - 1} strings")


def rc_entries():
    return dict((name, path) for name, path in re.findall(r'^(\S+)\s+PO\s+"lang/([^"]+)\.po"', read(RC), re.M))


def cmd_check():
    problems = []
    def shape(entries):  # what translators see; order and refs may drift without failing
        return sorted((e.get("ctx") or "", e["id"], e.get("plural") or "") for e in entries)
    found = extract()
    if not os.path.exists(POT) or shape(pot_entries()) != shape(
            {"ctx": c, "id": i, "plural": v["plural"]} for (c, i), v in found.items()):
        problems.append("lang/ombra.pot is stale: run `py -I scripts/i18n.py extract`")
    reg = registry()
    rc = rc_entries()
    pot = {(e["ctx"] or "", e["id"]): e for e in pot_entries()} if os.path.exists(POT) else {}
    codes = sorted(f[:-3] for f in os.listdir(LANG) if f.endswith(".po")) if os.path.isdir(LANG) else []
    for name, stem in rc.items():
        if stem not in codes:
            problems.append(f"lang.rc: {name} names lang/{stem}.po, which doesn't exist")
    for code in codes:
        where = f"lang/{code}.po"
        if code not in reg:
            problems.append(f"{where}: no plural rule for {code!r} in i18n.cpp's kLanguages")
            continue
        if rc.get(code.upper()) != code:
            problems.append(f'{where}: add `{code.upper()} PO "lang/{code}.po"` to lang.rc')
        try:
            entries = parse_po(read(os.path.join(LANG, code + ".po")))
        except Exception as e:  # noqa: BLE001 - any parse failure is the report
            problems.append(f"{where}: can't be read: {e}")
            continue
        h = header(entries)
        if h.get("Language") != code:
            problems.append(f"{where}: header Language is {h.get('Language')!r}, not {code!r}")
        if re.sub(r"\s", "", h.get("Plural-Forms", "")) != re.sub(r"\s", "", reg[code]):
            problems.append(f"{where}: Plural-Forms must be `{reg[code]}`")
        forms = int(re.match(r"nplurals=(\d+)", reg[code]).group(1))
        todo = 0
        for e in entries:
            if e["obsolete"] or not e["id"]:
                continue
            key = (e["ctx"] or "", e["id"])
            label = f"{where}: {e['id'][:50]!r}"
            src = pot.get(key)
            if not src:
                problems.append(f"{label} is no longer in the source: run `py -I scripts/i18n.py update {code}`")
                continue
            if (src["plural"] is None) != (e["plural"] is None):
                problems.append(f"{label}: plural in one and not the other")
                continue
            strs = [s for s in e["str"].values() if s]
            if e["fuzzy"] or len(strs) < (forms if e["plural"] is not None else 1):
                todo += 1
                continue
            want = set(PLACEHOLDER_RE.findall(e["id"] + (e["plural"] or "")))
            for i, s in e["str"].items():
                got = set(PLACEHOLDER_RE.findall(s))
                bad = got - want if e["plural"] is not None else got ^ want
                if bad:
                    problems.append(f"{label}: msgstr[{i}] placeholders {sorted(got)} don't match {sorted(want)}")
        present = {(e["ctx"] or "", e["id"]) for e in entries if not e["obsolete"]}
        todo += sum(1 for k in pot if k not in present)
        print(f"{where}: {len(pot) - todo} of {len(pot)} translated")
    for p in problems:
        print("ERROR", p)
    return 1 if problems else 0


def cmd_update(code):
    reg = registry()
    if code not in reg:
        sys.exit(f"{code!r} has no plural rule in i18n.cpp's kLanguages: add the language there first")
    path = os.path.join(LANG, code + ".po")
    old = parse_po(read(path)) if os.path.exists(path) else []
    extra = {k: v for k, v in header(old).items() if k not in ("Language", "Content-Type", "Plural-Forms")}
    text = render_po(code, reg[code], pot_entries(), old, extra)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"wrote lang/{code}.po")
    if code.upper() not in rc_entries():
        print(f'new language: add `{code.upper()} PO "lang/{code}.po"` to lang.rc to build it in')


def pseudo(en):
    """i18n.cpp's Pseudo(): accented, a third longer, bracketed; {0} kept."""
    table = dict(zip("aceinosuyACEINOSUY", "åçéîñöšûýÅÇÉÎÑÖŠÛÝ"))
    out, letters = [], 0
    for part in re.split(r"(\{\d+\})", en):
        if PLACEHOLDER_RE.fullmatch(part):
            out.append(part)
            continue
        out.append("".join(table.get(c, c) for c in part))
        letters += sum(c.isalpha() for c in part)
    return "[" + "".join(out) + "~" * ((letters * 35 + 99) // 100) + "]"


def cmd_pseudo(folder):
    """qps-ploc.po from the template: only text a translator can reach is marked, so English
    left in the pseudo-locale is text the template is missing (a Tr(variable) without its N_)."""
    out = ['msgid ""', 'msgstr ""', '"Language: qps-ploc\\n"', '"Content-Type: text/plain; charset=UTF-8\\n"',
           f'"Plural-Forms: {PLURAL_FORMS["PluralNotOne"]}\\n"', ""]
    for e in pot_entries():
        write_entry(out, {**e, "refs": [], "str": {i: pseudo(e["plural"] if i and e["plural"] else e["id"])
                                                    for i in range(2)}}, 2)
    text = "\n".join(out)
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "qps-ploc.po"), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"wrote {os.path.join(folder, 'qps-ploc.po')}: run with OMBRA_LANG_DIR={folder} OMBRA_UI_LANG=qps-ploc")


def main():
    args = sys.argv[1:]
    if args == ["extract"]:
        cmd_extract()
    elif args == ["check"]:
        sys.exit(cmd_check())
    elif len(args) == 2 and args[0] == "update":
        cmd_update(args[1])
    elif len(args) == 2 and args[0] == "pseudo":
        cmd_pseudo(args[1])
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
