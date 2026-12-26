#!/usr/bin/env python3
"""Generate src/d_lsp_vocab_data.c: mep-d-lsp's druntime/Phobos vocabulary.

    just d-lsp-vocab        (python3 -I tools/gen_d_vocab.py [--ldc2 LDC2] [-o OUT])

Every documented public module-level declaration of the `std.*` and `core.*`
modules and `object` (std.internal/core.internal left out) -- and every public
one of `core.stdc.*` and `core.stdcpp.*`, the C and C++ standard library
bindings, which druntime leaves mostly undocumented -- with its
signature and the first paragraph of its ddoc comment, read from the LDC on
PATH: its own library sources, through the compiler's own JSON output
(`ldc2 -o- -D -X` keeps the ddoc comments). Declarations that are not
templates carry their type as written (`originalType`) when it has one, and
otherwise only a mangled type, read back with druntime's core.demangle (a
small filter compiled with the same ldc2).

One entry per name and module (the first overload); sorted by name, then
module, in byte order, as d_lsp_vocab.h requires. Phobos and druntime are
under the Boost Software License 1.0, which the generated file repeats.
"""

import argparse
import html
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
OUT = REPO / 'src' / 'd_lsp_vocab_data.c'

DEMANGLE_D = '''import core.demangle : demangle;
import std.stdio;
void main() { foreach (line; stdin.byLine) writeln(demangle(line)); }
'''

# Function attributes a signature leaves out (they say how, not what).
NOISE = {'pure', 'nothrow', '@nogc', '@safe', '@trusted', '@system', '@live'}


def undocumented_ok(module):
    """The C and C++ standard library bindings: public is enough, docs or not."""
    return module.startswith(('core.stdc.', 'core.stdcpp.')) or module in ('core.stdc', 'core.stdcpp')

KIND = {'function': 'D_VOCAB_FUNCTION', 'type': 'D_VOCAB_TYPE', 'enum': 'D_VOCAB_ENUM',
        'template': 'D_VOCAB_TEMPLATE', 'variable': 'D_VOCAB_VARIABLE', 'alias': 'D_VOCAB_ALIAS'}
AGGREGATES = {'struct', 'class', 'interface', 'union'}


def import_dir(ldc2):
    """druntime/Phobos' source directory: where `object` comes from."""
    with tempfile.TemporaryDirectory() as tmp:
        probe = Path(tmp) / 'probe.d'
        probe.write_text('void main() {}\n')
        out = subprocess.run([ldc2, '-v', '-o-', str(probe)], capture_output=True, text=True, check=True).stdout
    m = re.search(r'^import\s+object\s+\((.*)/object\.d\)$', out, re.M)
    if not m:
        sys.exit('gen_d_vocab: cannot find object.d in `ldc2 -v` output')
    return Path(m.group(1))


def ldc_version(ldc2):
    out = subprocess.run([ldc2, '--version'], capture_output=True, text=True, check=True).stdout
    m = re.search(r'\((\d+\.\d+\.\d+)\)', out)
    return m.group(1) if m else 'unknown'


# --- ddoc comments -------------------------------------------------------------------

SECTION = re.compile(r'^(Params|Returns|Throws|See_Also|See Also|Example|Examples|Note|Notes|Bugs|Standards|'
                     r'Deprecated|History|License|Authors|Copyright|Complexity|Preconditions|Postconditions|'
                     r'Macros|Version|Date|Source|Constraints|Precondition|Postcondition):')


def macro(name, args):
    """One ddoc macro's plain text, its arguments already expanded."""
    parts = [p.strip() for p in top_level_split(args)] if args.strip() else []
    first = parts[0] if parts else ''
    if name in ('D', 'D_INLINECODE', 'CODE', 'DDOC_BACKQUOTED', 'D_CODE', 'TT', 'DIL', 'D_PARAM', 'D_KEYWORD'):
        return '`' + args.strip().strip('`') + '`'
    if name in ('REF', 'LREF', 'XREF', 'CXREF', 'ECXREF', 'OBJREF', 'REF_SHORT', 'LREF2', 'DREF', 'MYREF', 'FULLREF'):
        return '`' + first.strip('`') + '`'
    if name == 'MREF':
        return '`' + '.'.join(parts) + '`'
    if name in ('REF_ALTTEXT', 'MREF_ALTTEXT', 'LREF_ALTTEXT'):
        return first
    if name in ('LINK2', 'HTTP', 'HTTPS', 'PHOBOSSRC', 'DRUNTIMESRC', 'WEB'):
        return ', '.join(parts[1:]) if len(parts) > 1 else first
    if name in ('BR', 'DDOC_BLANKLINE'):
        return ' '
    return ' ' + args + ' ' if name in ('UL', 'OL', 'LI', 'TABLE', 'TR', 'TD', 'TH', 'P') else args


def expand_macros(text):
    """$(NAME args) -> plain text, nested macros and parentheses respected."""
    out, i = [], 0
    while i < len(text):
        if text.startswith('$(', i):
            depth, j = 0, i + 1
            while j < len(text):
                if text[j] == '(':
                    depth += 1
                elif text[j] == ')':
                    depth -= 1
                    if depth == 0:
                        break
                j += 1
            body = text[i + 2:j]
            m = re.match(r'\s*([A-Za-z_][A-Za-z_0-9]*)[ \t\n,]?', body)
            if m:
                out.append(macro(m.group(1), expand_macros(body[m.end():])))
            i = j + 1
            continue
        out.append(text[i])
        i += 1
    return ''.join(out)


def summary(comment):
    """The first paragraph, as one line of plain text."""
    para = []
    in_code = False
    for line in (l.strip() for l in comment.replace('\r', '').split('\n')):
        if line.startswith(('---', '```')):
            in_code = not in_code
            if para:
                break
            continue
        if in_code:
            continue
        if not line:
            if para:
                break
            continue
        if SECTION.match(line):  # Params:, Returns: ... : no summary past them.
            break
        para.append(line)
    text = expand_macros(' '.join(para))
    text = html.unescape(text)
    text = re.sub(r'(?<![\w`])_(?=[A-Za-z])', '', text)  # ddoc's _word: no emphasis.
    return re.sub(r'\s+', ' ', text).strip()


def is_ditto(comment):
    return comment.strip().lower() in ('ditto', 'ditto.')


# --- signatures ----------------------------------------------------------------------

def short_types(s):
    """`std.stdio.File` -> `File`: a qualified name read as its last part."""
    return re.sub(r'\b(?:[a-z_][a-z0-9_]*\.)+(?=[A-Za-z_])', '', s)


def matching_open(s, close):
    depth = 0
    for i in range(close, -1, -1):
        if s[i] == ')':
            depth += 1
        elif s[i] == '(':
            depth -= 1
            if depth == 0:
                return i
    return -1


def top_level_split(s):
    parts, depth, start = [], 0, 0
    for i, c in enumerate(s):
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ',' and depth == 0:
            parts.append(s[start:i])
            start = i + 1
    if s.strip():
        parts.append(s[start:])
    return [p.strip() for p in parts]


# D's one-letter mangled basic types, for a value template parameter ldc2
# gives only a mangled type (`size_t N` arrives as deco `m`, ulong).
BASIC_TYPES = dict(zip('vghstiklmfdeauwb', ['void', 'byte', 'ubyte', 'short', 'ushort', 'int', 'uint', 'long',
                                              'ulong', 'float', 'double', 'real', 'char', 'wchar', 'dchar', 'bool']))


def template_params(params):
    out = []
    for p in params:
        name, kind = p.get('name', ''), p.get('kind')
        if kind == 'tuple':
            out.append(name + '...')
        elif kind == 'alias':
            out.append('alias ' + name + (' = ' + p['defaultAlias'] if 'defaultAlias' in p else ''))
        elif kind == 'value':
            t = p.get('type') or BASIC_TYPES.get(p.get('deco', ''), '')
            out.append((t + ' ' if t else '') + name + (' = ' + p['defaultValue'] if 'defaultValue' in p else ''))
        elif kind == 'this':
            out.append('this ' + name)
        else:
            s = name
            if 'specType' in p:
                s += ' : ' + p['specType']
            if 'defaultType' in p:
                s += ' = ' + p['defaultType']
            out.append(s)
    return '(' + ', '.join(out) + ')'


def function_params(params):
    out = []
    for p in params or []:
        if 'type' not in p:
            return None
        s = ' '.join(p.get('storageClass', []) + [p['type'], p.get('name', '')]).strip()
        if 'default' in p:
            s += ' = ' + p['default']
        out.append(s)
    return out


def strip_attributes(prefix):
    prefix = re.sub(r'extern\s*\([^)]*\)', ' ', prefix)
    return ' '.join(w for w in prefix.split() if w not in NOISE)


def written_function_signature(name, written):
    """From a function's type as written, `nothrow @nogc extern (C) int(scope const char* format, ...)`:
    `int printf(scope const char* format, ...)`; None when there is none."""
    if not written or not written.endswith(')'):
        return None
    open_ = matching_open(written, len(written) - 1)
    if open_ <= 0:
        return None
    ret = strip_attributes(written[:open_]) or 'auto'
    return f'{ret} {name}{written[open_:]}'


def templated_function_signature(name, tparams, fn):
    """From an eponymous template's function member: `bool exists(R)(R name)`."""
    t = fn.get('type', '')
    close = t.rfind(')')
    open_ = matching_open(t, close) if close >= 0 else -1
    ret = strip_attributes(t[:open_]) if open_ > 0 else ''
    storage = [s for s in fn.get('storageClass', []) if s not in NOISE]
    if not ret:
        ret = ' '.join(storage) or 'auto'
    elif 'ref' in storage and not ret.startswith('ref'):
        ret = 'ref ' + ret
    params = t[open_:close + 1] if open_ >= 0 else '()'
    return f'{ret} {name}{template_params(tparams)}{params}'


class Demangler:
    """druntime's core.demangle, as a long-lived filter process."""

    def __init__(self, ldc2, workdir):
        src = Path(workdir) / 'demangle.d'
        src.write_text(DEMANGLE_D)
        exe = Path(workdir) / 'demangle'
        subprocess.run([ldc2, '-O', f'-of={exe}', str(src)], check=True, capture_output=True)
        self.exe = str(exe)

    def run(self, mangled):
        out = subprocess.run([self.exe], input='\n'.join(mangled) + '\n', capture_output=True, text=True,
                             check=True).stdout.split('\n')
        return out[:len(mangled)]


def symbol(name, deco):
    return f'_D1x{len(name)}{name}{deco}'


# --- declarations --------------------------------------------------------------------

class Entry:
    def __init__(self, name, module, kind, doc, signature=None, deco=None, params=None):
        self.name, self.module, self.kind, self.doc = name, module, kind, doc
        self.signature, self.deco, self.params = signature, deco, params


def eponymous(t):
    members = [m for m in t.get('members', []) if m.get('name') == t['name']]
    return members[0] if members else None


def collect(modules):
    entries = []
    names = []
    for mod in modules:
        mname = mod.get('name')
        if not mname:
            continue
        names.append(mname)
        last_doc = ''
        bare = '' if undocumented_ok(mname) else None  # An undocumented declaration's doc.
        for d in mod.get('members', []):
            if d.get('name', '').startswith('__unittest'):
                continue
            comment = d.get('comment', '')
            if is_ditto(comment):
                doc = last_doc
            elif comment.strip():
                doc = summary(comment)
                last_doc = doc
            else:
                doc = bare  # Undocumented: in the vocabulary only where bare is ''.
            if d.get('protection', 'public') not in ('public', 'export'):
                continue
            kind, name = d.get('kind'), d.get('name', '')
            if kind == 'enum' and not name:
                # An anonymous enum's members are module-level constants.
                for m in d.get('members', []):
                    mdoc = m.get('comment', '')
                    mdoc = doc if is_ditto(mdoc) else (summary(mdoc) if mdoc.strip() else doc)
                    if mdoc is None or not m.get('name') or m['name'].startswith('__'):
                        continue
                    sig = f"enum {m['name']}" + (f" = {m['value']}" if 'value' in m else '')
                    entries.append(Entry(m['name'], mname, 'variable', mdoc, signature=sig))
                continue
            if doc is None or not name or name.startswith('__'):
                continue
            if kind == 'enum member':
                sig = f'enum {name}' + (f" = {d['value']}" if 'value' in d else '')
                entries.append(Entry(name, mname, 'variable', doc, signature=sig))
                continue
            if kind == 'function':
                sig = written_function_signature(name, d.get('originalType'))
                entries.append(Entry(name, mname, 'function', doc, signature=sig, deco=d.get('deco'),
                                     params=d.get('parameters')))
            elif kind == 'template':
                ep = eponymous(d)
                if ep and ep.get('kind') == 'function':
                    entries.append(Entry(name, mname, 'function', doc,
                                         signature=templated_function_signature(name, d.get('parameters', []), ep)))
                elif ep and ep.get('kind') in AGGREGATES:
                    entries.append(Entry(name, mname, 'type', doc,
                                         signature=f"{ep['kind']} {name}{template_params(d.get('parameters', []))}"))
                elif ep and ep.get('kind') == 'enum':
                    entries.append(Entry(name, mname, 'enum', doc,
                                         signature=f"enum {name}{template_params(d.get('parameters', []))}"))
                else:
                    word = 'mixin template' if d.get('storageClass') and 'mixin' in d['storageClass'] else 'template'
                    entries.append(Entry(name, mname, 'template', doc,
                                         signature=f"{word} {name}{template_params(d.get('parameters', []))}"))
            elif kind in AGGREGATES:
                bases = ([d['base']] if 'base' in d else []) + d.get('interfaces', [])
                sig = f'{kind} {name}' + (' : ' + ', '.join(short_types(b) for b in bases) if bases else '')
                entries.append(Entry(name, mname, 'type', doc, signature=sig))
            elif kind == 'enum':
                entries.append(Entry(name, mname, 'enum', doc, signature=f'enum {name}'))
            elif kind == 'variable':
                if 'originalType' in d:
                    entries.append(Entry(name, mname, 'variable', doc, signature=f"{d['originalType']} {name}"))
                else:
                    entries.append(Entry(name, mname, 'variable', doc, deco=d.get('deco')))
            elif kind == 'alias':
                target = d.get('originalType')
                if target or not d.get('deco'):
                    entries.append(Entry(name, mname, 'alias', doc,
                                         signature=f'alias {name} = {target}' if target else f'alias {name}'))
                else:
                    entries.append(Entry(name, mname, 'alias', doc, deco=d['deco']))
    return entries, names


def finish_signatures(entries, demangler):
    todo = [e for e in entries if e.signature is None]
    symbols = [symbol(e.name, e.deco) if e.deco else '' for e in todo]
    for e, text in zip(todo, demangler.run(symbols)):
        if not e.deco or text.startswith('_D'):
            e.signature = (e.kind == 'function' and f'{e.name}(...)') or e.name
            continue
        text = text.replace(f'x.{e.name}', e.name, 1)
        if e.kind == 'function':
            close = text.rfind(')')
            open_ = matching_open(text, close)
            prefix = strip_attributes(text[:open_])
            params = top_level_split(text[open_ + 1:close])
            names = [p.get('name', '') for p in e.params or []]
            if len(names) == len(params):
                params = [f'{t} {n}'.strip() + (f" = {p['default']}" if 'default' in p else '')
                          for t, n, p in zip(params, names, e.params or [])]
            e.signature = f"{prefix}({', '.join(params)}){text[close + 1:]}"
        elif e.kind == 'alias':
            # `<type> x.NAME` -> `alias NAME = <type>`.
            e.signature = f"alias {e.name} = {text[:-len(' ' + e.name)].strip()}" if text.endswith(' ' + e.name) \
                else f'alias {e.name}'
        else:
            e.signature = text
        e.signature = short_types(e.signature)


# --- output --------------------------------------------------------------------------

def c_string(s):
    s = s.replace('\\', '\\\\').replace('"', '\\"').replace('\n', ' ').replace('\t', ' ')
    s = s.replace('??', '?\\?')  # No trigraphs.
    return '"' + s + '"'


BOOST = '''// Boost Software License - Version 1.0 - August 17th, 2003
//
// Permission is hereby granted, free of charge, to any person or organization
// obtaining a copy of the software and accompanying documentation covered by
// this license (the "Software") to use, reproduce, display, distribute,
// execute, and transmit the Software, and to prepare derivative works of the
// Software, and to permit third-parties to whom the Software is furnished to
// do so, all subject to the following:
//
// The copyright notices in the Software and this entire statement, including
// the above license grant, this restriction and the following disclaimer,
// must be included in all copies of the Software, in whole or in part, and
// all derivative works of the Software, unless such copies or derivative
// works are solely in the form of machine-executable object code generated by
// a source language processor.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE, TITLE AND NON-INFRINGEMENT. IN NO EVENT
// SHALL THE COPYRIGHT HOLDERS OR ANYONE DISTRIBUTING THE SOFTWARE BE LIABLE
// FOR ANY DAMAGES OR OTHER LIABILITY, WHETHER IN CONTRACT, TORT OR OTHERWISE,
// ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.
'''


def render(entries, modules, version):
    out = [f'// Generated by tools/gen_d_vocab.py (just d-lsp-vocab) from LDC {version}\'s druntime and\n'
           '// Phobos -- do not edit. Names, signatures and ddoc summaries, which come with\n'
           '// this notice:\n//\n', BOOST, '\n#include "d_lsp_vocab.h"\n\nconst DVocabEntry d_vocab[] = {\n']
    for e in entries:
        out.append(f'    {{{c_string(e.name)}, {c_string(e.module)}, {c_string(e.signature)}, {c_string(e.doc)}, '
                   f'{KIND[e.kind]}}},\n')
    out.append(f'}};\nconst size_t d_vocab_count = {len(entries)};\n\nconst char *const d_vocab_modules[] = {{\n')
    for m in modules:
        out.append(f'    {c_string(m)},\n')
    out.append(f'}};\nconst size_t d_vocab_module_count = {len(modules)};\n')
    return ''.join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--ldc2', default=shutil.which('ldc2') or 'ldc2')
    ap.add_argument('-o', '--out', default=str(OUT))
    args = ap.parse_args()

    src = import_dir(args.ldc2)
    files = sorted(str(p.relative_to(src)) for p in [*src.glob('std/**/*.d'), *src.glob('core/**/*.d'),
                                                        src / 'object.d']
                   if not str(p.relative_to(src)).startswith(('std/internal/', 'core/internal/')))
    with tempfile.TemporaryDirectory() as tmp:
        json_path = Path(tmp) / 'vocab.json'
        subprocess.run([args.ldc2, '-o-', '-oq', '-D', f'-Dd={tmp}/ddoc', '-X', f'-Xf={json_path}', *files],
                       cwd=src, check=True)
        modules = json.loads(json_path.read_text())
        entries, names = collect(modules)
        finish_signatures(entries, Demangler(args.ldc2, tmp))

    # One entry per name and module: the first overload.
    unique, seen = [], set()
    for e in entries:
        if (e.name, e.module) not in seen:
            seen.add((e.name, e.module))
            unique.append(e)
    unique.sort(key=lambda e: (e.name.encode(), e.module.encode()))
    names = sorted(set(names), key=str.encode)
    Path(args.out).write_text(render(unique, names, ldc_version(args.ldc2)))
    print(f'{len(unique)} names in {len(names)} modules -> {args.out}', file=sys.stderr)


if __name__ == '__main__':
    main()
