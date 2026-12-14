#!/usr/bin/env python3
"""生成「樊登读书」视频索引（fandeng-notes/90-video-index.md）。

数据来源
--------
`fandeng-notes/data/videos.tsv` 是频道快照（id / 时长 / 播放数 / 所属播放列表 / 书或系列 / 标题），
由 yt-dlp 从官方繁体频道采集（见 --fetch）。索引文件只是这份数据的渲染结果，**不要手改**。

分类规则
--------
1. 频道自己的播放列表优先：书（`《书名》`）与系列（`【系列】`）播放列表 → 明确主题；
2. 频道自己的主题列表（认识自我 / 家庭与教育 / 人际 / 爱情 / 商业 / 高效阅读 / 论语 / 国学）；
3. 最后才用标题关键词兜底，命不中的归入「其他」。

用法
----
    python3 tools/fandeng_index.py              # 用缓存重渲染索引
    python3 tools/fandeng_index.py --stats      # 只看分类统计
    python3 tools/fandeng_index.py --fetch      # 重新采集快照（需要 yt-dlp 与网络）

版本：抓取日期 2026-12-14；频道 UCFhKqw9UUe2neKk04eo4RRQ；yt-dlp 2026.07.04。
"""

from __future__ import annotations

import argparse
import collections
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DATA = ROOT / "fandeng-notes" / "data" / "videos.tsv"
OUT = ROOT / "fandeng-notes" / "90-video-index.md"
CHANNEL = "UCFhKqw9UUe2neKk04eo4RRQ"
WATCH = "https://youtu.be/"

# 主题顺序即索引与专栏页里的顺序
THEMES = [
    ("self", "自我与心理", "情绪、自我认知、幸福与意义"),
    ("habit", "习惯、能力与学习", "习惯设计、刻意练习、动机与原创力"),
    ("family", "亲子与教育", "育儿、教养方式、孩子的内驱力"),
    ("relation", "关系与沟通", "亲密关系、人际边界、关键对话"),
    ("business", "商业、投资与战略", "投资常识、企业案例、用战略看人生"),
    ("humanities", "人文、历史与经典", "论语、国学、三国、传记"),
    ("health", "健康与生活", "睡眠、饮食、运动、身体与疾病"),
    ("method", "读书方法与演讲对谈", "怎么读、怎么讲、年度演讲与作者对谈"),
    ("event", "活动与公告", "线下活动、节日问候、频道公告"),
    ("misc", "未归类的短视频", "钩子式标题、没有书名线索的短切片，留待补标"),
]

# 书 / 系列播放列表 → 主题
GROUP_THEME = {
    "《更快樂，哈佛最受歡迎的一堂課》": "self",
    "《自卑與超越》": "self",
    "《人性實驗》": "self",
    "《快思慢想》": "self",
    "【我可能錯了】": "self",
    "【隨他們去】": "self",
    "【你的人生，他們六個說了算】": "self",
    "【活學】": "self",
    "《原子習慣》": "habit",
    "《刻意練習》": "habit",
    "《內在動機》": "habit",
    "【反叛，改變世界的力量】": "habit",
    "《自驱型成长》": "family",
    "《窮查理的普通常識》": "business",
    "《反脆弱》": "business",
    "《你要如何衡量你的人生》": "business",
    "【大道至簡】": "business",
    "【納瓦爾寶典】": "business",
    "【蓋洛威教授的人生財富課】": "business",
    "【馬斯克寶典】": "business",
    "【一如既往】": "business",
    "【郭德綱講三國】": "humanities",
}

# 频道自带主题列表 → 主题
PLAYLIST_THEME = {
    "PLrTCIgdLHnAp-GyHg1zJO8Ji5-pn_ldEq": "self",       # 樊登讲“认识自我”系列
    "PLrTCIgdLHnAqkCN-5k34BVGaNxMMjjklm": "family",      # 樊登说“家庭与教育”系列
    "PLrTCIgdLHnAq6JWvi9GEdh5BJQ3iIBDbe": "relation",    # 樊登谈“人际”系列
    "PLrTCIgdLHnAo3r6NwItKAxrpUwNZhxGWX": "relation",    # 樊登讲“爱情”系列
    "PLrTCIgdLHnAo9YYkdxHMd6Bc-3zx27fVM": "business",    # 樊登说“商业”系列
    "PLrTCIgdLHnAol6BS_BWBerj4U0vQrl5RK": "method",      # 樊登讲“高效阅读”
    "PLrTCIgdLHnArPAJ3sz0x5ABjRe9jvafE1": "method",      # 樊登讲“高效阅读”系列
    "PLrTCIgdLHnAoZD8Rpcwaq_hAo205h0_0K": "humanities",  # 樊登讲论语系列
    "PLrTCIgdLHnApn93CBR-IBlYlcyABsP7v9": "humanities",  # 樊登讲“论语”系列
    "PLrTCIgdLHnAookl1F0T6famqMai4AJ06z": "humanities",  # 樊登讲国学
}

# 频道品牌前缀（【樊登讀書】【樊书海海】…），匹配关键词前先剥掉，否则「讀書」会命中每一条
BRAND_TAG = re.compile(r"【[^】]{1,20}】")

# 频道标题繁简混排（2023 年前的简体、之后的繁体），关键词统一写简体，标题按字表折叠。
# 这不是 OpenCC：只覆盖下面 KEYWORDS 用到的字，加新词时缺字就补一对。
T2S_PAIRS = [
    ("習", "习"), ("學", "学"), ("動", "动"), ("機", "机"), ("壓", "压"), ("關", "关"),
    ("係", "系"), ("義", "义"), ("懼", "惧"), ("憤", "愤"), ("內", "内"), ("慮", "虑"),
    ("獨", "独"), ("納", "纳"), ("療", "疗"), ("癒", "愈"), ("創", "创"), ("傷", "伤"),
    ("邊", "边"), ("態", "态"), ("後", "后"), ("擇", "择"), ("媽", "妈"), ("兒", "儿"),
    ("師", "师"), ("業", "业"), ("試", "试"), ("長", "长"), ("養", "养"), ("愛", "爱"),
    ("戀", "恋"), ("侶", "侣"), ("溝", "沟"), ("對", "对"), ("傾", "倾"), ("聽", "听"),
    ("際", "际"), ("衝", "冲"), ("討", "讨"), ("說", "说"), ("談", "谈"), ("資", "资"),
    ("財", "财"), ("經", "经"), ("濟", "济"), ("場", "场"), ("產", "产"), ("領", "领"),
    ("導", "导"), ("隊", "队"), ("績", "绩"), ("職", "职"), ("闆", "板"), ("屬", "属"),
    ("國", "国"), ("歷", "历"), ("論", "论"), ("語", "语"), ("傳", "传"), ("記", "记"),
    ("詩", "诗"), ("詞", "词"), ("蘇", "苏"), ("東", "东"), ("飲", "饮"), ("運", "运"),
    ("減", "减"), ("營", "营"), ("體", "体"), ("醫", "医"), ("腦", "脑"), ("癮", "瘾"),
    ("鬱", "郁"), ("憂", "忧"), ("筆", "笔"), ("講", "讲"), ("書", "书"), ("達", "达"),
    ("寫", "写"), ("選", "选"), ("單", "单"), ("讀", "读"), ("閱", "阅"), ("專", "专"),
    ("標", "标"), ("堅", "坚"), ("決", "决"), ("賦", "赋"), ("練", "练"), ("債", "债"),
    ("脹", "胀"), ("護", "护"), ("價", "价"), ("購", "购"), ("複", "复"), ("緒", "绪"),
    ("預", "预"), ("來", "来"), ("襲", "袭"), ("圓", "圆"), ("滿", "满"), ("報", "报"),
    ("現", "现"), ("龍", "龙"), ("會", "会"), ("見", "见"), ("開", "开"), ("頒", "颁"),
    ("獎", "奖"), ("聖", "圣"), ("誕", "诞"), ("線", "线"), ("時", "时"), ("間", "间"),
    ("識", "识"), ("費", "费"), ("錢", "钱"), ("錯", "错"), ("鐘", "钟"), ("習", "习"),
]
T2S = str.maketrans({t: s for t, s in T2S_PAIRS})

# 标题关键词兜底（顺序即优先级，全部简体）
KEYWORDS = [
    ("event", ["预告", "来袭", "圆满", "专场", "报名", "现场", "沙龙", "聚会", "读书会",
               "服务中心", "见面会", "开幕", "颁奖", "年会", "祝福", "新年", "圣诞",
               "端午", "中秋", "活动", "直播", "上线啦", "招募", "抽奖"]),
    ("family", ["孩子", "妈妈", "爸爸", "育儿", "教育", "学校", "老师", "青春期", "绘本",
                "作业", "考试", "家长", "女儿", "儿子", "宝宝", "教养", "儿童", "青少年",
                "陪写", "亲子", "原生家庭"]),
    ("relation", ["爱情", "婚姻", "恋爱", "伴侣", "夫妻", "分手", "沟通", "对话", "倾听",
                  "人际", "朋友", "同事", "冲突", "讨好", "道歉", "抱怨", "说服", "谈判",
                  "社交", "社恐", "内向", "关系"]),
    ("business", ["投资", "股票", "基金", "财富", "经济", "理财", "商业", "市场", "企业",
                  "品牌", "资产", "退休金", "复利", "房产", "创业", "公司", "股东",
                  "商业模式", "定价", "增长", "护城河", "估值", "债务", "通胀", "领导力",
                  "管理", "下属", "职场", "老板", "团队", "绩效", "成功", "并购", "上市"]),
    ("humanities", ["三国", "历史", "哲学", "论语", "文学", "诗", "传记", "孔子", "孟子",
                    "王阳明", "文化", "国学", "唐诗", "宋词", "苏东坡", "曾国藩", "春秋",
                    "古人", "皇帝", "王朝"]),
    ("health", ["睡眠", "饮食", "运动", "健康", "癌症", "减肥", "大脑", "营养", "血糖",
                "跑步", "身体", "疾病", "医生", "免疫", "呼吸", "焦虑症", "人格", "精神",
                "抑郁", "忧郁", "疫苗", "病毒", "上瘾", "成瘾"]),
    ("method", ["笔记", "讲书", "演讲", "表达", "写作", "选书", "书单", "读完", "高效阅读",
                "读懂一本书", "知识体系", "输出"]),
    ("habit", ["习惯", "自律", "拖延", "刻意练习", "动机", "专注", "效率", "时间管理",
               "目标", "坚持", "心流", "学习", "思维", "决策", "创新", "天赋"]),
    ("self", ["情绪", "焦虑", "自卑", "自我", "幸福", "意义", "痛苦", "恐惧", "愤怒",
              "压力", "内耗", "自尊", "中年", "孤独", "接纳", "疗愈", "创伤", "边界",
              "心态", "期待", "后悔", "选择", "人生", "潜意识", "快乐", "松弛"]),
]


def normalize(title: str) -> str:
    return BRAND_TAG.sub("", title).translate(T2S)


def read_rows() -> list[dict]:
    rows = []
    for line in DATA.read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or not line.strip():
            continue
        vid, dur, views, playlists, group, title = line.split("\t")[:6]
        rows.append({
            "id": vid,
            "dur": int(dur or 0),
            "views": int(views or 0),
            "playlists": [p for p in playlists.split("|") if p],
            "group": group,
            "title": title,
        })
    return rows


def classify(row: dict) -> str:
    if row["group"] in GROUP_THEME:
        return GROUP_THEME[row["group"]]
    for pid in row["playlists"]:
        if pid in PLAYLIST_THEME:
            return PLAYLIST_THEME[pid]
    title = normalize(row["title"])
    for theme, words in KEYWORDS:
        if any(w in title for w in words):
            return theme
    return "misc"


def fmt_dur(seconds: int) -> str:
    if seconds <= 0:
        return "—"
    hours, rest = divmod(seconds, 3600)
    minutes, secs = divmod(rest, 60)
    if hours:
        return f"{hours}:{minutes:02d}:{secs:02d}"
    return f"{minutes}:{secs:02d}"


def kind(seconds: int) -> str:
    if seconds >= 1500:
        return "长片"
    return "切片"


ORDER = {k: i for i, (k, _, _) in enumerate(THEMES)}


def render(rows: list[dict]) -> str:
    by_theme = collections.defaultdict(list)
    for row in rows:
        by_theme[classify(row)].append(row)

    lines = [
        "# 樊登读书 · 全量视频索引",
        "",
        "> 由 `tools/fandeng_index.py` 从 `fandeng-notes/data/videos.tsv` 生成，**不要手改**。",
        "> 频道：[樊登讀書](https://www.youtube.com/channel/" + CHANNEL + ")；"
        f"快照 {len(rows)} 条，抓取日期 2026-12-14。",
        "",
        "分类以频道自己的播放列表为主、标题关键词兜底：同一主题里先按「书/系列」聚，再按时长排。",
        "",
    ]
    for key, name, blurb in THEMES:
        items = by_theme.get(key, [])
        if not items:
            continue
        total = sum(i["dur"] for i in items)
        lines.append(f"## {name}")
        lines.append("")
        lines.append(f"{blurb}。共 **{len(items)} 条 / {total // 3600} 小时 {total % 3600 // 60:02d} 分**。")
        lines.append("")
        groups = collections.defaultdict(list)
        for it in items:
            groups[it["group"] or "—"].append(it)
        ordered = sorted(groups.items(), key=lambda kv: (kv[0] == "—", -len(kv[1]), kv[0]))
        for group, members in ordered:
            if group != "—":
                lines.append(f"### {group} <span class=\"text-muted\">· {len(members)}</span>")
                lines.append("")
            lines.append("| 标题 | 时长 | 形态 |")
            lines.append("| --- | --- | --- |")
            for it in sorted(members, key=lambda x: -x["dur"]):
                title = it["title"].replace("|", "／")
                lines.append(f"| [{title}]({WATCH}{it['id']}) | {fmt_dur(it['dur'])} | {kind(it['dur'])} |")
            lines.append("")
    return "\n".join(lines).rstrip() + "\n"


def fetch() -> None:
    """重新采集频道快照（需要 yt-dlp）。"""
    cmd = [
        "yt-dlp", "--flat-playlist", "--extractor-args", "youtube:lang=zh-TW",
        "--print", "%(id)s\t%(duration)s\t%(view_count)s\t%(title)s",
        f"https://www.youtube.com/channel/{CHANNEL}/videos",
    ]
    print("+", " ".join(cmd), file=sys.stderr)
    out = subprocess.run(cmd, capture_output=True, text=True, check=True).stdout
    print("fetched", len(out.splitlines()), "rows; 播放列表归属需另行补采，见 README。", file=sys.stderr)


def main() -> None:
    ap = argparse.ArgumentParser(description="生成樊登读书视频索引")
    ap.add_argument("--stats", action="store_true", help="只打印分类统计")
    ap.add_argument("--fetch", action="store_true", help="重新采集频道快照")
    args = ap.parse_args()

    if args.fetch:
        fetch()
        return

    rows = read_rows()
    counts = collections.Counter(classify(r) for r in rows)
    stats = [(ORDER[k], name, counts.get(k, 0), sum(r["dur"] for r in rows if classify(r) == k))
             for k, name, _ in THEMES]
    for _, name, n, total in sorted(stats):
        print(f"{name:<16} {n:>4} 条  {total / 3600:>5.1f}h")
    print(f"{'合计':<16} {len(rows):>4} 条  {sum(r['dur'] for r in rows) / 3600:>5.1f}h")
    if args.stats:
        return
    OUT.write_text(render(rows), encoding="utf-8")
    print(f"写入 {OUT.relative_to(ROOT)}", file=sys.stderr)


if __name__ == "__main__":
    main()
