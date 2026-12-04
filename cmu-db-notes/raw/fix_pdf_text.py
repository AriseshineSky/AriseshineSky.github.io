"""Repair CMU lecture-note PDF text extraction (broken ligature ToUnicode map).

The notes PDFs map the ligature glyphs to unrelated ASCII: 'Th'->'!', 'tt'->'\u201d',
'ffi'->'#', 'fi'->'$', 'ff'->'%'. Some of those characters are also legitimately used
('!=' in code, '#' in 'Lecture #01', '%' as a SQL wildcard), so repairs are context based.
Also re-flows hard-wrapped lines and drops page headers/footers.
"""
import re, sys, pathlib

LIG = [
    (re.compile(r'(?<![=!])!(?=[A-Za-z])'), 'Th'),      # !ere -> There
    (re.compile(r'(?<=[A-Za-z])#(?=[A-Za-z])'), 'ffi'), # e#cient -> efficient
    (re.compile(r'(?<=[A-Za-z])#(?![A-Za-z0-9])'), 'ffi'),
    (re.compile(r'(?<=[A-Za-z])\$(?=[A-Za-z])'), 'fi'),
    (re.compile(r'(?<![A-Za-z])?\$(?=[bcdfghjklmnpqrstvwxz])'), 'fi'),  # $nd -> find
    (re.compile(r'(?<=[A-Za-z])%'), 'ff'),              # o% -> off
    (re.compile(r'(?<=[A-Za-z])\u201d(?=[A-Za-z])'), 'tt'),  # a”ributes -> attributes
]

HDR = re.compile(r'^(Fall 2025|Spring 2025)\s+[–-]\s+Lecture #\d+', re.I)
FOOT = re.compile(r'^(15-445/645 Database Systems|Page \d+ of \d+|\d+)$')

def repair(s: str) -> str:
    for rx, rep in LIG:
        s = rx.sub(rep, s)
    return s

def reflow(raw: str) -> str:
    raw = raw.replace('\x0c', '\n\n')
    out, buf = [], []
    def flush():
        if buf:
            para = ' '.join(x.strip() for x in buf)
            para = re.sub(r'(\w)- (\w)', r'\1\2', para)  # keep hyphenless joins minimal
            out.append(para)
            buf.clear()
    for line in raw.split('\n'):
        t = line.rstrip()
        if not t.strip():
            flush()
            continue
        if HDR.match(t.strip()) or FOOT.match(t.strip()):
            continue
        buf.append(t)
    flush()
    return '\n\n'.join(out)

def main(src, dst):
    raw = pathlib.Path(src).read_text(encoding='utf-8', errors='ignore')
    pathlib.Path(dst).write_text(repair(reflow(raw)) + '\n', encoding='utf-8')

if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
