#!/usr/bin/env python3
"""Generate src/prolog_lsp_builtins.cpp: the predicates mep-prolog-lsp knows.

    just prolog-lsp-vocab        (= python3 -I tools/gen_prolog_vocab.py)

The `swipl` on PATH lists what a program can call without loading anything
itself: the built-in predicates (module system) and the library predicates
SWI-Prolog autoloads (its autoload index: lists, apply, aggregate, strings,
...), plus the exports of a few libraries programs load explicitly
(EXPLICIT: clpfd, dcg/basics, ...). Each one's one-line summary comes from
the manual's index (doc/manindex.db), its argument modes from the manual's
HTML (`append(?List1, ?List2, ?List1AndList2)`) or else from the PlDoc `%!`
line in the library's source. Predicates without a summary or a mode line
(undocumented internals) are left out.
"""

import html
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
OUT = REPO / 'src' / 'prolog_lsp_builtins.cpp'

# Libraries a program loads with use_module (not autoloaded), whose exports are listed too.
EXPLICIT = ['clpfd', 'dcg/basics', 'dcg/high_order', 'yall', 'apply_macros', 'readutil', 'strings', 'optparse',
            'main', 'thread_pool', 'csv', 'solution_sequences', 'tables', 'ugraphs', 'assoc', 'pairs', 'rbtrees',
            'ordsets', 'nb_set', 'random', 'aggregate', 'lists', 'apply', 'error', 'debug', 'option', 'dicts',
            'readln', 'occurs', 'terms', 'varnumbers', 'gensym', 'when', 'coinduction', 'heaps', 'date', 'url',
            'base64', 'utf8', 'sha', 'md5', 'crypto', 'json', 'http/json', 'process', 'filesex', 'prolog_stack',
            'listing', 'portray_text', 'pprint', 'statistics', 'tabling', 'plunit']

DUMP = r'''
:- initialization(main, main).

out(Kind, Name, Arity, Module, Summary) :-
    format("~w\t~q\t~d\t~w\t~w~n", [Kind, Name, Arity, Module, Summary]).

clean(S0, S) :-
    split_string(S0, "\t\n", "", Parts), atomic_list_concat(Parts, ' ', S).

summary(Name, Arity, Kind, S) :-
    ( Kind == dcg -> PI = Name//Arity ; PI = Name/Arity ),
    ( man(PI, S0) -> clean(S0, S) ; S = "" ).

:- dynamic man/2.

% Defined in module system itself (current_predicate/1 does not autoload).
builtin(H) :-
    functor(H, N, A), current_predicate(system:N/A), \+ predicate_property(system:H, imported_from(_)).

load_index(File) :-
    setup_call_cleanup(open(File, read, In),
        ( repeat, read_term(In, T, []),
          ( T == end_of_file -> !
          ; ( T = i(PI, Summary, _, _, _), ( PI = _/_ ; PI = _//_ ), \+ man(PI, _)
            -> assertz(man(PI, Summary)) ; true ),
            fail )
        ),
        close(In)).

main :-
    current_prolog_flag(argv, [Index|Libs]),
    load_index(Index),
    % Built-ins.
    forall(( man(PI, _), ( PI = N/A, Kind = pred, A1 = A ; PI = N//A, Kind = dcg, A1 is A + 2 ),
             atom(N), \+ sub_atom(N, 0, _, _, $), functor(H, N, A1),
             builtin(H) ),
           ( summary(N, A, Kind, S), out(Kind, N, A, system, S) )),
    % The autoload index.
    forall(( '$autoload':library_index(H, M, _), functor(H, N, A), \+ sub_atom(N, 0, _, _, $),
             \+ builtin(H) ),
           ( ( man(N//A2, _), A2 =:= A - 2 -> summary(N, A2, dcg, S), out(dcg, N, A2, M, S)
             ; summary(N, A, pred, S), out(pred, N, A, M, S) ) )),
    % Explicitly loaded libraries.
    forall(member(L, Libs),
           catch(( term_to_atom(Spec, L), use_module(library(Spec)),
                   absolute_file_name(library(Spec), F, [file_type(prolog), access(read)]),
                   module_property(M, file(F)), module_property(M, exports(Es)),
                   forall(( member(N/A, Es), \+ sub_atom(N, 0, _, _, $) ),
                          ( ( man(N//A2, _), A2 =:= A - 2 -> summary(N, A2, dcg, S), out(dcg, N, A2, M, S)
                            ; summary(N, A, pred, S), out(pred, N, A, M, S) ) )) ),
                 _, true)).
'''


def swipl_home():
    out = subprocess.run(['swipl', '--dump-runtime-variables'], capture_output=True, text=True, check=True).stdout
    m = re.search(r'PLBASE="([^"]*)"', out)
    return Path(m.group(1))


def version():
    return subprocess.run(['swipl', '--version'], capture_output=True, text=True, check=True).stdout.strip()


def strip_tags(s):
    s = re.sub(r'<[^>]*>', '', s)
    return ' '.join(html.unescape(s).split())


def manual_heads(home):
    """name/arity (or name//arity) -> the head as the manual prints it, from doc/Manual/*.html."""
    heads = {}
    for page in sorted((home / 'doc' / 'Manual').glob('*.html')):
        text = page.read_text(errors='replace')
        for dt in re.findall(r'<dt class="pubdef">(.*?)</dt>', text, re.S):
            m = re.search(r'<a id="([^"]+)">(.*?)</a>', dt, re.S)
            if not m:
                continue
            key = html.unescape(m.group(1))
            head = strip_tags(m.group(2))
            if key not in heads and head:
                heads[key] = head
    return heads


MODE = re.compile(r'^%!\s+(.*?)\s*$')


def source_heads(home):
    """name/arity -> the first PlDoc mode line for it in the library's sources."""
    heads = {}
    for f in sorted((home / 'library').rglob('*.pl')):
        try:
            lines = f.read_text(errors='replace').splitlines()
        except OSError:
            continue
        for line in lines:
            m = MODE.match(line)
            if not m:
                continue
            mode = m.group(1)
            nm = re.match(r"([a-z][A-Za-z0-9_]*|'[^']*')(\(|//|\s|$)", mode)
            if not nm:
                continue
            name = nm.group(1).strip("'")
            body = mode[len(nm.group(1)):]
            dcg = '//' in body.split(' is ')[0] and not body.startswith('(')
            if body.startswith('('):
                depth, i, args = 0, 0, 1
                for i, c in enumerate(body):
                    if c in '([{':
                        depth += 1
                    elif c in ')]}':
                        depth -= 1
                        if depth == 0:
                            break
                    elif c == ',' and depth == 1:
                        args += 1
                arity = args
                dcg = body[i + 1:].lstrip().startswith('//')
            else:
                arity = 0
            key = f'{name}//{arity}' if dcg else f'{name}/{arity}'
            heads.setdefault(key, mode)
    return heads


def c_string(s):
    out = []
    for ch in s:
        if ch == '\\':
            out.append('\\\\')
        elif ch == '"':
            out.append('\\"')
        elif ch == '\n':
            out.append('\\n')
        elif ch == '?':
            out.append('\\?')  # no trigraphs
        else:
            out.append(ch)
    return '"' + ''.join(out) + '"'


def main():
    home = swipl_home()
    with tempfile.TemporaryDirectory() as tmp:
        script = Path(tmp) / 'dump.pl'
        script.write_text(DUMP)
        r = subprocess.run(['swipl', '-q', str(script), str(home / 'doc' / 'manindex.db')] + EXPLICIT,
                           capture_output=True, text=True, timeout=600)
    if r.returncode != 0:
        sys.stderr.write(r.stderr)
        sys.exit('swipl failed')
    man = manual_heads(home)
    src = source_heads(home)
    seen = set()
    rows = []
    for line in r.stdout.splitlines():
        parts = line.split('\t')
        if len(parts) != 5:
            continue
        kind, name, arity, module, summary = parts
        if name.startswith("'") and name.endswith("'"):
            name = name[1:-1].replace("\\'", "'")
        arity = int(arity)
        key = f'{name}//{arity}' if kind == 'dcg' else f'{name}/{arity}'
        if key in seen:
            continue
        head = man.get(key) or src.get(key) or ''
        if not summary and not head:
            continue
        seen.add(key)
        rows.append((module, kind, name, arity, head, summary.strip()))
    rows.sort(key=lambda r: (r[0] != 'system', r[0], r[2], r[3]))
    modules = sorted({r[0] for r in rows})
    with OUT.open('w') as o:
        o.write('// Generated by tools/gen_prolog_vocab.py (just prolog-lsp-vocab) -- do not edit.\n')
        o.write(f'// {len(rows)} predicates of {version()}: its built-ins and the library predicates it\n')
        o.write(f'// autoloads or a program loads ({len(modules)} modules), with the summaries of its manual\'s index\n')
        o.write('// and the argument modes of its manual or the library\'s PlDoc. The summaries and modes come\n')
        o.write('// from SWI-Prolog\'s documentation, BSD-2-Clause licensed: Copyright (c) the SWI-Prolog authors.\n')
        o.write('#include "prolog_lsp_builtins.h"\n\n')
        o.write('const PrologBuiltin kPrologBuiltins[] = {\n')
        for module, kind, name, arity, head, summary in rows:
            o.write(f'    {{{c_string(module)}, {c_string(name)}, {arity}, {"true" if kind == "dcg" else "false"}, '
                    f'{c_string(head)}, {c_string(summary)}}},\n')
        o.write('};\n\n')
        o.write('const size_t kPrologBuiltinCount = sizeof(kPrologBuiltins) / sizeof(kPrologBuiltins[0]);\n')
    print(f'{OUT}: {len(rows)} predicates, {len(modules)} modules')


if __name__ == '__main__':
    main()
