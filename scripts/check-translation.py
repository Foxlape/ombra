"""Renders every Settings page, Home and setup in one language with `ombra-ui.exe --drive`, and lists
text that overflows, overlaps or is cut with an ellipsis. Reads lang/<code>.po directly, so a changed
translation needs no build.

  py -I scripts/check-translation.py CODE [--dpi 1.5] [--size 1920x1080]

PNGs and log.txt go to out/translation-CODE. Exit 1 when the driver reports a problem; cut text is
only listed, since some of it is cut in English too. Look at the PNGs as well: a bad line break
isn't listed, nor is a long side menu label, which widens the menu and squeezes the page. Only the
part of a page in view is checked.
"""
import argparse
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UI = os.path.join(ROOT, "build", "Release", "ombra-ui.exe")
RAILS = ["capture", "replay", "games", "appearance", "shortcuts", "advanced", "add-ons"]
TABS = 5  # more than any page has; a page without tab N stays on its first


def script():
    lines = ["fixture settings", "fixture windows", "fixture audio perapp", "fixture games", "fixture addons"]
    for rail in RAILS:
        for tab in range(TABS):
            lines += [f"rail {rail}", "tab 0", f"tab {tab}", f"snap {rail}-{tab} full", "lint", "text"]
    lines += ['fixture home on 300 "game:Counter-Strike 2" frames:30,1800,600,0', "home", "snap home full", "lint", "text"]
    lines += ["fixture setup", "snap setup full", "lint", "text"]
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("code", help="a lang/<code>.po, or qps-ploc for the pseudo-locale")
    ap.add_argument("--dpi", default="1")
    ap.add_argument("--size", default="1920x1080")
    args = ap.parse_args()
    lang = os.path.join(ROOT, "lang")
    if args.code != "qps-ploc" and not os.path.exists(os.path.join(lang, args.code + ".po")):
        sys.exit(f"no lang/{args.code}.po")
    if not os.path.exists(UI):
        sys.exit(f"not built: {UI}")
    out = os.path.join(ROOT, "out", "translation-" + args.code)
    os.makedirs(out, exist_ok=True)
    for old in glob.glob(os.path.join(out, "*.png")):
        os.remove(old)
    env = dict(os.environ, OMBRA_LANG_DIR=lang, OMBRA_UI_LANG=args.code)
    r = subprocess.run([UI, "--drive", "--dpi", args.dpi, "--size", args.size, "--out", out, "-"],
                       input=script().encode(), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    text = r.stdout.decode("utf-8", "replace")
    with open(os.path.join(out, "log.txt"), "w", encoding="utf-8") as f:
        f.write(text)

    # A tab the page doesn't have gives its first page again.
    for rail in RAILS:
        images = [os.path.join(out, f"{rail}-{tab}.png") for tab in range(TABS)]
        if not all(os.path.exists(p) for p in images):
            continue  # the run stopped early; its exit code says so below
        first = open(images[0], "rb").read()
        for path in images[1:]:
            if open(path, "rb").read() == first:
                os.remove(path)

    page, cut, problems = "", {}, {}
    for line in text.splitlines():
        snap = re.match(r"> snap (\S+)", line)
        if snap:
            page = snap.group(1)
        elif re.search(r"\btrimmed\b", line.rpartition('"')[2]):
            cut.setdefault(line.strip(), page)
        elif "FAIL layout lint" in line:
            continue  # its problems are the lines above it
        elif re.search("overflow|overlap|fail ", re.sub('".*"', "", line), re.I):  # not the text itself
            problems.setdefault(line.strip(), page)
    for title, found in (("layout problems", problems), ("cut with an ellipsis", cut)):
        print(f"{title}: {len(found)}")
        for line, where in found.items():
            print(f"  {where}: {line}")
    print(f"images and log.txt in {out}" + (f"; the driver exited with {r.returncode}" if r.returncode else ""))
    return 1 if r.returncode else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.exit(main())
