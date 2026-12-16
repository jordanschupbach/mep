#!/usr/bin/env python3
"""Every header in src/ compiles on its own as strict C17.

A .c file only proves a header compiles after whatever that file included
first. This compiles each header alone, through a one-line .c probe, with
mep's warnings as errors, so a header that leans on its includers (or a
non-C17 construct in one no .c file includes yet) is caught.

Usage: check_c_headers.py [--build-dir build/native] [--cc cc] [--jobs N]
"""
import argparse
import concurrent.futures
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FLAGS = ['-std=c17', '-fsyntax-only', '-Wall', '-Wextra', '-Wpedantic', '-Wshadow', '-Wconversion',
         '-Wsign-conversion', '-Wstrict-prototypes', '-Wmissing-prototypes', '-Wvla', '-Werror',
         # A Nix cc wrapper adds linker flags even to a -fsyntax-only run.
         '-Wno-unused-command-line-argument']
# Vendored single-file libraries: C already, but not held to mep's warnings.
VENDORED = {'dr_flac.h', 'dr_mp3.h'}
# Not standalone by design, by path under src/.
FRAGMENTS = {
    'pure_c/editor_core_fields.h',      # struct body, included inside EditorState
    'tex/tex_engine_members.h',         # struct body, included inside the TeX engine
    'embed/lsp/objc_foundation.h',      # Objective-C, embedded as LSP data
    'indexed_lsp_test.h',               # test helpers (static, after the POSIX feature macros)
    'test_workspace.h',                 # test helper (static)
    'base/tls.h',                       # platform-only content: empty here
}


def headers():
    out = []
    for dirpath, _, files in os.walk(os.path.join(ROOT, 'src')):
        for name in files:
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, os.path.join(ROOT, 'src'))
            if name.endswith('.h') and name not in VENDORED and rel not in FRAGMENTS:
                out.append(path)
    return sorted(out)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-dir', default='build/native')
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    args = parser.parse_args()
    includes = [
        '-I', os.path.join(ROOT, 'src'),
        '-I', os.path.join(ROOT, args.build_dir, 'generated'),
        '-isystem', os.path.join(ROOT, 'third_party', 'tree-sitter', 'include'),
    ]
    found = headers()
    with tempfile.TemporaryDirectory() as tmp:
        def check(index_header):
            index, header = index_header
            # Through a .c file that includes it, so the compiler treats the
            # header as C whatever its extension says.
            probe = os.path.join(tmp, 'probe%d.c' % index)
            with open(probe, 'w') as f:
                f.write('#include "%s"\n' % header)
            result = subprocess.run([args.cc, *FLAGS, *includes, probe], capture_output=True, text=True)
            return header, result
        failed = 0
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            for header, result in pool.map(check, enumerate(found)):
                if result.returncode != 0:
                    failed += 1
                    print('== %s does not compile as C:' % os.path.relpath(header, ROOT))
                    print(result.stderr.rstrip())
    print('check_c_headers: %d header(s), %d failed' % (len(found), failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
