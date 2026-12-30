#!/usr/bin/env python3
"""Incremental convention checks for Sky's Notes posts.

Default: check posts changed in the working tree (staged, unstaged, untracked).
CI:      python3 tools/check_posts.py --changed-in HEAD

Checks:
  1. YAML front matter present with title/date/categories/tags/description
  2. filename date matches front matter date
  3. backticked `file:line` citations require a source-index block that covers
     every cited path/range, and no GitHub blob link pinned to master/main
  4. touched agent-engineering posts keep ## TL;DR and an English <details> fold

Exit 0 when clean, 1 when violations are found. Legacy untouched posts are not
checked (ratchet), pass --all to audit the whole corpus.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
POSTS_DIR = ROOT / "_posts"

BEGIN = "<!-- source-index:begin -->"
END = "<!-- source-index:end -->"

REQUIRED = ("title", "date", "categories", "tags", "description")
CITATION = re.compile(
    r"`(?P<path>[A-Za-z0-9_][A-Za-z0-9_./+-]*"
    r"(?:\.(?:c|h|cc|cpp|go|def|rb|py|S|s|y|rake|gemspec|mk|yml|yaml|adoc|txt|md|js|ts|mjs|cjs|jsx|tsx|tt|dev|rs))"
    r"):(?P<start>\d+)(?:-(?P<end>\d+))?`"
)
RANGE = re.compile(r"L(\d+)(?:-L(\d+))?")
BAD_PIN = re.compile(r"https?://github\.com/[^/\s]+/[^/\s]+/blob/(?:master|main)/")
FILENAME_DATE = re.compile(r"^(\d{4}-\d{2}-\d{2})-")
FM_DATE = re.compile(r"^\d{4}-\d{2}-\d{2}")


def run(cmd: list[str]) -> str:
    try:
        return subprocess.run(cmd, cwd=ROOT, check=True, capture_output=True, text=True).stdout
    except Exception:
        return ""


def changed_posts(changed_in: str | None) -> list[Path]:
    names: set[str] = set()
    if changed_in:
        out = run(["git", "diff-tree", "--no-commit-id", "--name-only", "-r", "--root", changed_in])
        names.update(x for x in out.splitlines() if x.startswith("_posts/") and x.endswith(".md"))
    else:
        status = run(["git", "status", "--porcelain", "--untracked-files=all"])
        for line in status.splitlines():
            if len(line) < 4:
                continue
            path = line[3:].strip().strip('"')
            if " -> " in path:
                path = path.split(" -> ", 1)[1]
            if path.startswith("_posts/") and path.endswith(".md"):
                names.add(path)
    return [ROOT / n for n in sorted(names) if (ROOT / n).exists()]


def split_front_matter(text: str) -> tuple[str | None, str]:
    if not text.startswith("---"):
        return None, text
    parts = text.split("---", 2)
    if len(parts) < 3:
        return None, text
    return parts[1], parts[2]


def check_post(path: Path) -> tuple[list[str], list[str]]:
    errors: list[str] = []
    warnings: list[str] = []
    text = path.read_text(encoding="utf-8", errors="ignore")
    fm, body = split_front_matter(text)
    if fm is None:
        return ["missing YAML front matter"], warnings

    fields = {}
    for key in REQUIRED:
        m = re.search(rf"^{key}:\s*(.*)$", fm, re.M)
        if not m:
            errors.append(f"front matter missing `{key}`")
            continue
        value = m.group(1).strip()
        fields[key] = value
        if not value:
            # folded / block scalar starts on next line
            block = re.search(rf"^{key}:\s*\n((?:\s+.*\n?)+)", fm, re.M)
            if not block or not block.group(1).strip():
                errors.append(f"front matter `{key}` is empty")

    name_date = FILENAME_DATE.match(path.name)
    if name_date:
        fm_date = fields.get("date", "")
        m = FM_DATE.search(fm_date)
        if m and m.group(0) != name_date.group(1):
            errors.append(f"filename date {name_date.group(1)} != front matter date {m.group(0)}")
    else:
        warnings.append("filename does not start with YYYY-MM-DD")

    # Citation / source-index consistency
    before_index = text
    index_block = ""
    if BEGIN in body and END in body:
        head, _, rest = body.partition(BEGIN)
        index_block, _, tail = rest.partition(END)
        before_index = fm + head + tail
    else:
        if BEGIN in text or END in text:
            errors.append("source-index markers are unpaired")
        before_index = fm + body

    cites = list(CITATION.finditer(before_index))
    if cites:
        if not index_block:
            errors.append(f"{len(cites)} code citation(s) but no source-index block ({BEGIN} … {END})")
        else:
            rows = [ln for ln in index_block.splitlines() if ln.lstrip().startswith("|")]
            for m in cites:
                cpath = m.group("path")
                start = int(m.group("start"))
                end = int(m.group("end") or start)
                covered = False
                for row in rows:
                    row_paths = re.findall(r"`([^`]+)`", row)
                    path_match = any(
                        rp == cpath or cpath.endswith("/" + rp) or rp.endswith("/" + cpath)
                        for rp in row_paths
                    )
                    if not path_match:
                        continue
                    for rm in RANGE.finditer(row):
                        rs = int(rm.group(1))
                        re_ = int(rm.group(2) or rs)
                        if (rs, re_) == (start, end) or (rs <= start and end <= re_):
                            covered = True
                            break
                    if covered:
                        break
                if not covered:
                    errors.append(f"citation `{cpath}:{start}{'' if end==start else '-'+str(end)}` missing from source-index")

    for m in BAD_PIN.finditer(text):
        errors.append(f"unpinned GitHub link (blob/master or blob/main): {m.group(0)}")

    # Agent-engineering posts keep bilingual structure
    if "agent-engineering" in fields.get("categories", "") or path.name not in ():
        if "agent-engineering" in fields.get("categories", ""):
            if "## TL;DR" not in body:
                errors.append("agent-engineering post missing `## TL;DR`")
            if '<details markdown="1">' not in body:
                errors.append("agent-engineering post missing English `<details markdown=\"1\">` fold")

    return errors, warnings


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--all", action="store_true", help="audit every post in _posts/")
    ap.add_argument("--changed-in", metavar="REF", help="check posts changed in a commit/ref (for CI)")
    ap.add_argument("paths", nargs="*", type=Path, help="explicit post paths")
    args = ap.parse_args()

    if args.paths:
        posts = [p if p.is_absolute() else ROOT / p for p in args.paths]
    elif args.all:
        posts = sorted(POSTS_DIR.glob("*.md"))
    else:
        posts = changed_posts(args.changed_in)

    if not posts:
        print("check_posts: no changed posts to check (ok)")
        return 0

    failed = 0
    for p in posts:
        errors, warnings = check_post(p)
        rel = p.relative_to(ROOT) if p.is_relative_to(ROOT) else p
        for w in warnings:
            print(f"WARN  {rel}: {w}")
        if errors:
            failed += 1
            for e in errors:
                print(f"FAIL  {rel}: {e}")
        else:
            print(f"OK    {rel}")

    print(f"check_posts: {len(posts) - failed}/{len(posts)} post(s) passed")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
