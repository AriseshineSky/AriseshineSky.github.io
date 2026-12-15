#!/usr/bin/env python3
"""从 Sidekiq / ActiveJob 日志里还原 job 时长与排队时间。

    kubectl -n <ns> logs <pod> --since=6h | job_stats.py -
    job_stats.py /tmp/pod-a.log /tmp/pod-b.log
    kubectl -n <ns> logs <pod> --since=6h | job_stats.py - --enqueues

两套 logger 混在同一条日志流里，字段来源不同，别弄混：

    2026-… pid=1 tid=1c7gpd class=X jid=… INFO: Performing X (Job ID: …) from Sidekiq(q) enqueued at <t> with arguments: […]
        └─ ActiveJob::LogSubscriber：enqueued_at 是入队时间，排队延迟从这里算
    2026-… pid=1 tid=1c7gpd class=X jid=… INFO: Performed X (Job ID: …) from Sidekiq(q) in 5114.67ms
        └─ ActiveJob::LogSubscriber：端到端时长
    2026-… pid=1 tid=1c7gpd class=X jid=… elapsed=5.125 INFO: done
        └─ Sidekiq::JobLogger：同一次执行，秒，进 JSON 上下文

排队延迟 = Performed 的时间戳 − enqueued_at。它按 jid 配对，因为多线程日志是交错的。
"""

from __future__ import annotations

import re
import sys
from collections import Counter, defaultdict
from datetime import datetime

PERFORMING = re.compile(
    r"^(?P<ts>\S+) .*?jid=(?P<jid>\w+) INFO: Performing (?P<cls>\S+) "
    r"\(Job ID: [^)]+\) from (?P<q>\S+) enqueued at (?P<enq>\S+)"
)
PERFORMED = re.compile(
    r"^(?P<ts>\S+) .*?jid=(?P<jid>\w+) INFO: Performed (?P<cls>\S+) "
    r"\(Job ID: [^)]+\) from (?P<q>\S+) in (?P<ms>[\d.]+)ms"
)
ENQUEUED = re.compile(
    r"^(?P<ts>\S+) .*?jid=(?P<jid>\w+) INFO: Enqueued (?P<cls>\S+) "
    r"\(Job ID: [^)]+\) to (?P<q>\S+) with arguments: (?P<args>.*)$"
)


def parse_ts(s: str) -> datetime:
    """2026-12-15T07:59:48.940633054Z / 2026-12-15T13:12:27.480Z → naive UTC datetime。"""
    s = s.rstrip("Z")
    if "." in s:
        head, frac = s.split(".", 1)
        s = f"{head}.{(frac + '000000')[:6]}"
    return datetime.fromisoformat(s)


def pct(values: list[float], p: float) -> float:
    if not values:
        return float("nan")
    return values[min(len(values) - 1, int(len(values) * p))]


def report(paths: list[str], show_enqueues: bool) -> None:
    durations: dict[tuple[str, str], list[float]] = defaultdict(list)
    waits: dict[tuple[str, str], list[float]] = defaultdict(list)
    pending: dict[str, tuple[datetime, str, str]] = {}
    minutes: Counter[str] = Counter()
    enqueues: Counter[tuple[str, str, str]] = Counter()  # (jid, class, args) → 次数
    errors: Counter[str] = Counter()
    total = 0

    for path in paths:
        stream = sys.stdin if path == "-" else open(path, encoding="utf-8", errors="replace")
        for line in stream:
            if m := PERFORMING.match(line):
                pending[m["jid"]] = (parse_ts(m["enq"]), m["q"], m["cls"])
                continue
            if m := PERFORMED.match(line):
                total += 1
                ms = float(m["ms"])
                key = (m["q"], m["cls"])
                durations[key].append(ms)
                minutes[m["ts"][:16]] += 1
                if (hit := pending.pop(m["jid"], None)) is not None:
                    enq, _, _ = hit
                    waits[key].append((parse_ts(m["ts"]) - enq).total_seconds())
                continue
            if show_enqueues and (m := ENQUEUED.match(line)):
                # 同一个 jid 内对同一 class + 同一参数重复入队 = 冗余下游任务
                enqueues[(m["jid"], m["cls"], m["args"][:120])] += 1
                continue
            if " ERROR: " in line:
                errors[line.split(" ERROR: ", 1)[1][:60]] += 1

    print(f"# {total} 个 job，窗口 {len(minutes)} 分钟")
    header = f"{'queue':<26} {'class':<42} {'n':>6} {'p50':>8} {'p90':>8} {'p99':>8} {'max':>9} {'wait_p50':>9} {'wait_p90':>9}"
    print(header)
    print("-" * len(header))
    for key in sorted(durations, key=lambda k: -len(durations[k])):
        d = sorted(durations[key])
        w = sorted(waits.get(key, []))
        print(
            f"{key[0]:<26} {key[1]:<42} {len(d):>6} "
            f"{pct(d, .5):>7.0f}ms {pct(d, .9):>7.0f}ms {pct(d, .99):>7.0f}ms {d[-1]:>8.0f}ms "
            f"{pct(w, .5):>8.1f}s {pct(w, .9):>8.1f}s"
        )

    if minutes:
        rates = sorted(minutes.values())
        print(f"\n吞吐：p50 {pct(rates, .5):.0f} job/min，峰值 {rates[-1]} job/min（{len(rates)} 个有流量的分钟）")

    if show_enqueues and enqueues:
        total_enq = sum(enqueues.values())
        redundant = sum(v - 1 for v in enqueues.values() if v > 1)
        print(f"下游入队：{total_enq} 次，其中冗余 {redundant} 次（{redundant / total_enq * 100:.1f}%）")
        for cls, n in Counter({c: sum(v - 1 for (j, cc, a), v in enqueues.items() if cc == c and v > 1)
                               for (j, c, a) in enqueues}).most_common(5):
            if n:
                print(f"  {cls:<45} 冗余 {n}")

    if errors:
        print("\nERROR 行：")
        for msg, n in errors.most_common(5):
            print(f"  {n:>4}× {msg}")


if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if a != "--enqueues"]
    if not args:
        raise SystemExit(__doc__)
    report(args, "--enqueues" in sys.argv[1:])
