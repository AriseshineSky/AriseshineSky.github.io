#!/usr/bin/env python3
"""给引用了源码 `file:line` 的 Markdown 追加「源码索引」表格。

背景：文章里到处写 `internal/box.h:40-42` 很干净，但上游代码一改，行号就漂了，
读者点进去也对不上。约定是——**正文保持 `file:line` 纯文本，文末用一张表把版本钉住**：
每个引用给一个指向固定 commit 的 permalink（`blob/<sha>/<path>#Lx-Ly`），代码再怎么变，
链接永远指向当时那一版。

用法::

    # 只看会生成什么
    python3 tools/source_index.py --repo ruby/ruby --ref e83592ba14 _posts/xxx.md

    # 写回文件（幂等：重复跑只替换标记内的内容）
    python3 tools/source_index.py --repo ruby/ruby --ref e83592ba14 --write _posts/xxx.md

    # 引用过多时按文件聚合
    python3 tools/source_index.py --repo mruby/mruby --ref f601369 --group cruby-notes/01-box.md

约定：

- 只识别**反引号内**的 `path:line` / `path:line-line2`，行内代码以外的文本不碰；
- 表格按文件、行号排序并去重；
- 默认引用数 > 40 时自动改为「每个文件一行」，避免笔记尾部出现两百行表格。
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from collections import OrderedDict
from pathlib import Path

PATH_MAP_HINT = "tools/source_index_paths.json"

BEGIN = "<!-- source-index:begin -->"
END = "<!-- source-index:end -->"

# 反引号里的 path:line 或 path:line-line2，扩展名限定在源码/配置类
CITATION = re.compile(
    r"`(?P<path>[A-Za-z0-9_][A-Za-z0-9_./+-]*\.(?:c|h|cc|cpp|rb|py|S|s|y|rake|gemspec|yml|yaml|adoc|txt|md))"
    r":(?P<start>\d+)(?:-(?P<end>\d+))?`"
)


def collect(text: str) -> "OrderedDict[str, list[tuple[int, int]]]":
    hits: "OrderedDict[str, list[tuple[int, int]]]" = OrderedDict()
    for m in CITATION.finditer(text):
        path = m.group("path")
        start = int(m.group("start"))
        end = int(m.group("end") or start)
        hits.setdefault(path, [])
        if (start, end) not in hits[path]:
            hits[path].append((start, end))
    for path in hits:
        hits[path].sort()
    return hits


def load_path_map(map_file: str | None, key: str) -> dict[str, str]:
    """从映射表里取出「文中写法 → 仓库真实路径」，例如 mruby 的 `class.c` → `src/class.c`。

    文中为了可读性常省略目录（glibc 的 `malloc.c`、mruby 的 `class.c`），
    但 permalink 必须指到真实路径。映射按 `<repo>@<ref>` 分组，缺省返回空表。
    """
    if not map_file:
        return {}
    data = json.loads(Path(map_file).read_text(encoding="utf-8"))
    if key not in data:
        print(f"注意：{map_file} 里没有 {key} 的映射，路径按原样使用", file=sys.stderr)
        return {}
    return data[key]


def blob_url(repo: str, ref: str, path: str, start: int, end: int, template: str | None = None) -> str:
    if template:
        return template.format(path=path, ref=ref, start=start, end=end,
                               anchor=f"L{start}" if start == end else f"L{start}-L{end}")
    frag = f"#L{start}" if start == end else f"#L{start}-L{end}"
    return f"https://github.com/{repo}/blob/{ref}/{path}{frag}"


def tree_url(repo: str, ref: str) -> str:
    return f"https://github.com/{repo}/tree/{ref}"


def render(
    hits: "OrderedDict[str, list[tuple[int, int]]]",
    repo: str,
    ref: str,
    note: str,
    group: bool,
    template: str | None = None,
    version_url: str | None = None,
    path_prefix: str = "",
    path_map: dict[str, str] | None = None,
) -> str:
    total = sum(len(v) for v in hits.values())
    lines = [BEGIN, "", "## 源码索引", ""]
    ver = f"对照版本：[`{repo}@{ref}`]({version_url or tree_url(repo, ref)})"
    ver += f"（{note}）。" if note else "。"
    lines.append(
        ver + "正文里的 `file:line` 均以该版本为准，链接是 permalink——上游代码后续变动不会让它们指错位置。"
    )
    lines.append("")

    def resolve(path: str) -> str:
        if path_map and path in path_map:
            return path_map[path]
        if path_prefix and "/" not in path:
            return path_prefix + path
        return path

    if group:
        lines += ["| 文件 | 引用位置 | 源码 |", "| --- | --- | --- |"]
        for path, ranges in hits.items():
            pos = "、".join(f"L{a}" if a == b else f"L{a}-L{b}" for a, b in ranges)
            a, b = ranges[0]
            lines.append(f"| `{resolve(path)}` | {pos} | [查看]({blob_url(repo, ref, resolve(path), a, b, template)}) |")
    else:
        lines += ["| 文件 | 位置 | 源码 |", "| --- | --- | --- |"]
        for path, ranges in hits.items():
            for a, b in ranges:
                pos = f"L{a}" if a == b else f"L{a}-L{b}"
                lines.append(f"| `{resolve(path)}` | {pos} | [查看]({blob_url(repo, ref, resolve(path), a, b, template)}) |")

    lines += ["", END, ""]
    return "\n".join(lines), total


def apply(text: str, block: str) -> str:
    """幂等写入：标记存在就替换，否则追加到文末。"""
    if BEGIN in text and END in text:
        head, _, rest = text.partition(BEGIN)
        _, _, tail = rest.partition(END)
        return head + block.rstrip("\n") + tail
    return text.rstrip("\n") + "\n\n" + block


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+", type=Path)
    ap.add_argument("--repo", required=True, help="owner/name，例如 ruby/ruby")
    ap.add_argument("--ref", required=True, help="commit SHA 或 tag，写进 permalink 的那个版本")
    ap.add_argument("--note", default="", help="版本补充说明，例如 （`ruby 4.1.0dev`）")
    ap.add_argument("--group", action="store_true", help="每个文件一行（引用很多时更紧凑）")
    ap.add_argument("--url-template", default=None,
                    help="非 GitHub 仓库的链接模板，占位符 {path} {ref} {start} {end} {anchor}；"
                         "例如 glibc 的 sourceware gitweb")
    ap.add_argument("--version-url", default=None, help="表头版本链接，默认 GitHub tree/<ref>")
    ap.add_argument("--path-prefix", default="",
                    help="给不带目录的路径补前缀，例如 glibc 的 malloc.c → malloc/malloc.c")
    ap.add_argument("--path-map", default=None,
                    help=f"路径映射表（按 <repo>@<ref> 分组），默认参考 {PATH_MAP_HINT}")
    ap.add_argument("--write", action="store_true", help="写回文件，否则只打印")
    ap.add_argument("--threshold", type=int, default=40, help="引用数超过该值时自动按文件聚合")
    args = ap.parse_args()

    path_map = load_path_map(args.path_map, f"{args.repo}@{args.ref}")
    rc = 0
    for path in args.files:
        text = path.read_text(encoding="utf-8")
        hits = collect(text)
        if not hits:
            print(f"{path}: 没有找到 file:line 引用，跳过", file=sys.stderr)
            continue
        group = args.group or sum(len(v) for v in hits.values()) > args.threshold
        block, total = render(hits, args.repo, args.ref, args.note, group,
                              args.url_template, args.version_url, args.path_prefix, path_map)
        if args.write:
            path.write_text(apply(text, block), encoding="utf-8")
            print(f"{path}: {total} 处引用 / {len(hits)} 个文件 → 已写入索引（{'按文件聚合' if group else '逐条'}）")
        else:
            print(block)
        rc = 0
    return rc


if __name__ == "__main__":
    raise SystemExit(main())