#!/usr/bin/env python3
"""Generate src/haskell_lsp_stdlib.cpp: the library names mep-haskell-lsp knows.

    just haskell-lsp-vocab        (= python3 -I tools/gen_haskell_vocab.py)

For each module in MODULES, the `ghci` on PATH lists the exports (`:browse`)
with their types, and `:doc` gives each one's Haddock comment (GHC's boot
libraries are built with their documentation, base 4.20 with GHC 9.10). The
types are tidied (module qualifiers dropped, `HasCallStack =>` removed) and
the docs kept as Haddock markup (mep-haskell-lsp renders it as Markdown),
cut to their first paragraphs.
"""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
OUT = REPO / 'src' / 'haskell_lsp_stdlib.cpp'

MODULES = [
    'Prelude', 'Data.List', 'Data.Char', 'Data.Maybe', 'Data.Either', 'Data.Function', 'Data.Ord',
    'Data.Foldable', 'Data.IORef', 'Data.Word', 'Data.Int', 'Data.Bits', 'Data.Complex', 'Data.Ratio',
    'Control.Monad', 'Control.Exception', 'System.IO', 'System.Exit', 'System.Environment', 'Text.Printf',
    'Text.Read', 'Numeric', 'Debug.Trace', 'Data.Map.Strict', 'Data.Set', 'Data.ByteString',
]

DOC_LIMIT = 1400


def ghci(script):
    with tempfile.NamedTemporaryFile('w', suffix='.ghci', delete=False) as f:
        f.write(script)
        name = f.name
    try:
        with open(name) as inp:
            r = subprocess.run(['ghci', '-v0', '-ignore-dot-ghci'], stdin=inp, capture_output=True, text=True,
                               timeout=900)
    finally:
        Path(name).unlink()
    return r.stdout


QUAL = re.compile(r"\b(?:[A-Z][A-Za-z0-9_']*\.)+(?=[A-Za-z_(])")


def tidy(t):
    t = ' '.join(t.split())
    t = t.replace('Q.', '')
    t = QUAL.sub('', t)
    t = re.sub(r'\bHasCallStack =>\s*', '', t)
    t = re.sub(r'\{-#[^#]*#-\}', '', t)
    return ' '.join(t.split())


def entries_of(module):
    out = ghci(f'import qualified {module} as Q\n:browse {module}\n')
    # Group into top-level entries: a line at column 0 starts one; indented lines continue it.
    groups = []
    for line in out.splitlines():
        if not line.strip():
            continue
        if line[0] != ' ':
            groups.append([line])
        elif groups:
            groups[-1].append(line)
    result = []
    for g in groups:
        head = g[0]
        if head.startswith('type role') or re.match(r'^type \S+ :: ', head):
            continue
        if head.startswith('class '):
            # Header up to `where`, then the methods at two spaces.
            text = '\n'.join(g)
            hdr, _, body = text.partition(' where')
            hdr = tidy(hdr)
            m = re.match(r'class (?:.*=> )?(\S+)', hdr)
            if not m:
                continue
            cname = m.group(1)
            result.append(('class', cname, hdr, cname))
            meths, cur = [], None
            for l in body.splitlines():
                if not l.strip() or '{-# MINIMAL' in l:
                    continue
                if l.startswith('  ') and not l.startswith('   ') and ' :: ' in l + ' ':
                    cur = [l]
                    meths.append(cur)
                elif cur is not None:
                    cur.append(l)
            for mm in meths:
                s = tidy(' '.join(mm))
                n, _, ty = s.partition(' :: ')
                if not ty:
                    continue
                result.append(('method', n.strip('()'), s, cname))
            continue
        text = tidy(' '.join(g))
        if text.startswith(('data ', 'newtype ')):
            kw, rest = text.split(' ', 1)
            name = rest.split()[0]
            lhs, eq, rhs = text.partition(' = ')
            internal = '#' in rhs or 'Internal' in ' '.join(g)
            sig = text if eq and not internal and len(text) < 160 else lhs
            result.append(('data', name, sig, ''))
            if eq and not internal:
                depth, cur, cons = 0, '', []
                for ch in rhs:
                    if ch in '([{':
                        depth += 1
                    elif ch in ')]}':
                        depth -= 1
                    if ch == '|' and depth == 0:
                        cons.append(cur)
                        cur = ''
                    else:
                        cur += ch
                cons.append(cur)
                for c in cons:
                    c = c.strip()
                    cn = c.split()[0] if c else ''
                    if re.match(r"^[A-Z][\w']*$", cn):
                        result.append(('constructor', cn, c, name))
            continue
        if text.startswith('type '):
            name = text.split()[1]
            result.append(('type', name, text, ''))
            continue
        n, sep, ty = text.partition(' :: ')
        if not sep:
            continue
        n = n.strip()
        if n.startswith('('):
            n = n[1:-1]
        result.append(('function', n, f'{n if n[0].isalpha() or n[0] == "_" else "(" + n + ")"} :: {ty}', ''))
    return result


def docs_of(module, names):
    script = f'import qualified {module} as Q\nimport Prelude\n'
    for n in names:
        q = f'(Q.{n})' if not (n[0].isalpha() or n[0] == '_') else f'Q.{n}'
        script += f':doc {q}\nputStrLn "@@@@"\n'
    out = ghci(script)
    parts = out.split('@@@@\n')
    docs = []
    for p in parts[:len(names)]:
        lines, started = [], False
        for l in p.splitlines():
            if l.startswith('-- |') or (started and l.startswith('--')):
                started = True
                lines.append(l[4:] if l.startswith('-- |') else l[3:] if l.startswith('-- ') else l[2:])
            elif started:
                break
        text = '\n'.join(lines).strip()
        # The first paragraphs, up to DOC_LIMIT characters.
        if len(text) > DOC_LIMIT:
            cut = text.rfind('\n\n', 0, DOC_LIMIT)
            text = text[:cut if cut > 0 else DOC_LIMIT].rstrip()
        docs.append(text)
    while len(docs) < len(names):
        docs.append('')
    return docs


def c_str(s):
    out = '"'
    for ch in s:
        if ch == '\\':
            out += '\\\\'
        elif ch == '"':
            out += '\\"'
        elif ch == '\n':
            out += '\\n'
        elif ch == '?':
            out += '\\?'  # no trigraphs
        elif ord(ch) < 32:
            out += '\\x%02x""' % ord(ch)
        else:
            out += ch
    return out + '"'


def main():
    version = subprocess.run(['ghc', '--numeric-version'], capture_output=True, text=True).stdout.strip()
    rows = []
    for m in MODULES:
        es = entries_of(m)
        seen, uniq = set(), []
        for e in es:
            if (e[0], e[1], e[3]) in seen:
                continue
            seen.add((e[0], e[1], e[3]))
            uniq.append(e)
        docs = docs_of(m, [e[1] for e in uniq])
        for e, d in zip(uniq, docs):
            rows.append((m, e[0], e[1], e[2], e[3], d))
        print(f'{m}: {len(uniq)} names', file=sys.stderr)
    with open(OUT, 'w') as f:
        f.write('// Generated by tools/gen_haskell_vocab.py (just haskell-lsp-vocab) -- do not edit.\n')
        f.write(f'// The exports of {len(MODULES)} modules of GHC {version}\'s boot libraries (base, containers,\n')
        f.write('// bytestring): names, types from ghci\'s :browse and Haddock documentation from its :doc.\n')
        f.write('// The documentation comes from GHC\'s libraries, BSD-3-Clause licensed: Copyright (c) The\n')
        f.write('// University of Glasgow and the contributors to base, containers and bytestring.\n')
        f.write('#include "haskell_lsp_stdlib.h"\n\n')
        f.write('const HaskellStdEntry kHaskellStd[] = {\n')
        for (m, k, n, s, c, d) in rows:
            f.write(f'    {{{c_str(m)}, {c_str(k)}, {c_str(n)}, {c_str(s)}, {c_str(c)}, {c_str(d)}}},\n')
        f.write('};\n\n')
        f.write('const size_t kHaskellStdCount = sizeof(kHaskellStd) / sizeof(kHaskellStd[0]);\n')
    print(f'wrote {OUT} ({len(rows)} entries)', file=sys.stderr)


if __name__ == '__main__':
    main()
