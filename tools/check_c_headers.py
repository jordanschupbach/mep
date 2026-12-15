#!/usr/bin/env python3
"""Every C header in src/ compiles on its own as strict C17.

A header is a C header when it carries the C++ linkage guard
(C_MIGRATION_PLAN.md, section 3):

    #ifdef __cplusplus
    extern "C" {
    #endif

The compiler already rejects a .c file that includes a C++ header. What it
cannot see is a C header that only .cpp files include yet: C++ could creep
back into it unnoticed until the first .c includer arrives. This compiles
each one alone, as C and as C++, with mep's warnings, as errors.

Usage: check_c_headers.py [--build-dir build/native] [--cc cc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GUARD = re.compile(r'#\s*ifdef\s+__cplusplus\s*\n\s*extern\s+"C"\s*\{', re.M)
FLAGS = ['-std=c17', '-fsyntax-only', '-Wall', '-Wextra', '-Wpedantic', '-Wshadow', '-Wconversion',
         '-Wsign-conversion', '-Wstrict-prototypes', '-Wmissing-prototypes', '-Wvla', '-Werror',
         # A Nix cc wrapper adds linker flags even to a -fsyntax-only run.
         '-Wno-unused-command-line-argument']
CXX_FLAGS = ['-std=c++20', '-fsyntax-only', '-Wall', '-Wextra', '-Wpedantic', '-Wshadow', '-Wold-style-cast',
             '-Wconversion', '-Wsign-conversion', '-Werror', '-Wno-unused-command-line-argument']
# Vendored single-file libraries: C already, but not held to mep's warnings.
VENDORED = {'dr_flac.h', 'dr_mp3.h'}


def c_headers():
    out = []
    for dirpath, _, files in os.walk(os.path.join(ROOT, 'src')):
        for name in files:
            if name.endswith('.h') and name not in VENDORED:
                path = os.path.join(dirpath, name)
                with open(path, encoding='utf-8', errors='replace') as f:
                    if GUARD.search(f.read()):
                        out.append(path)
    return sorted(out)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-dir', default='build/native')
    parser.add_argument('--cc', default=os.environ.get('CC', 'cc'))
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'c++'))
    args = parser.parse_args()
    includes = [
        '-I', os.path.join(ROOT, 'src'),
        '-I', os.path.join(ROOT, args.build_dir, 'generated'),
        '-isystem', os.path.join(ROOT, 'third_party', 'tree-sitter', 'include'),
    ]
    failed = 0
    headers = c_headers()
    with tempfile.TemporaryDirectory() as tmp:
        for header in headers:
            # Through a .c file that includes it, so the compiler treats the
            # header as C whatever its extension says.
            probe = os.path.join(tmp, 'probe.c')
            with open(probe, 'w') as f:
                f.write('#include "%s"\n' % header)
            result = subprocess.run([args.cc, *FLAGS, *includes, probe], capture_output=True, text=True)
            if result.returncode != 0:
                failed += 1
                print('== %s does not compile as C:' % os.path.relpath(header, ROOT))
                print(result.stderr.rstrip())
                continue
            # And as C++ with mep's C++ warnings: C++ includers compile the
            # header too (its declarations and its C++ shim block), and a C
            # cast in a macro or inline shim code fails -Wold-style-cast there.
            probe_cc = os.path.join(tmp, 'probe.cc')
            with open(probe_cc, 'w') as f:
                f.write('#include "%s"\n' % header)
            result = subprocess.run([args.cxx, *CXX_FLAGS, *includes, probe_cc], capture_output=True, text=True)
            if result.returncode != 0:
                failed += 1
                print('== %s does not compile as C++:' % os.path.relpath(header, ROOT))
                print(result.stderr.rstrip())
    print('check_c_headers: %d C header(s), %d failed' % (len(headers), failed))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
