"""Turn a yt-dlp/caption cue dump into de-duplicated paragraph text.

Input : text with lines like "[3:13] some caption text"
Output: "[m:ss] merged paragraph text" blocks (~45s each)
Used only for making lecture transcripts readable/greppable; raw cues stay untouched.
"""
import html, re, sys

LINE = re.compile(r'^\[(\d+):(\d\d)(?::(\d\d))?\]\s*(.*)$')

def parse(path):
    cues = []
    for ln in open(path, encoding='utf-8'):
        m = LINE.match(ln.strip())
        if not m:
            continue
        a, b, c, text = m.groups()
        if c is None:
            sec = int(a) * 60 + int(b)
        else:
            sec = int(a) * 3600 + int(b) * 60 + int(c)
        text = html.unescape(text)
        text = text.replace('\u200b', ' ')
        text = re.sub(r'\[(Music|Applause|Laughter)\]', ' ', text, flags=re.I)
        text = re.sub(r'\s+', ' ', text).strip()
        if text:
            cues.append((sec, text))
    return cues

def dedupe(cues):
    out = []  # (sec, word)
    prev = []
    for sec, text in cues:
        cur = text.split()
        k = 0
        for size in range(min(len(prev), len(cur)), 0, -1):
            if prev[-size:] == cur[:size]:
                k = size
                break
        for w in cur[k:]:
            out.append((sec, w))
        prev = cur
    return out

def main(src, dst):
    words = dedupe(parse(src))
    blocks, cur, start = [], [], None
    for sec, w in words:
        if start is None:
            start = sec
        cur.append(w)
        if len(cur) >= 55:
            blocks.append((start, ' '.join(cur)))
            cur, start = [], None
    if cur:
        blocks.append((start, ' '.join(cur)))
    fmt = lambda s: f'{s // 60}:{s % 60:02d}'
    with open(dst, 'w', encoding='utf-8') as f:
        for s, t in blocks:
            f.write(f'[{fmt(s)}] {t}\n')
    print(f'{dst}')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
