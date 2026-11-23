#!/usr/bin/env python3
"""Check the Rust language UI mode (src/language_ui_rust.h) without a window.

Three parts:
  - the editor side: the mode's Lua chunk loaded against a stubbed `mep`
    table in a real `lua` -- the console argv (a REPL: override), what
    <leader>rr / <leader>re / gh type into the console, re-run on save, the
    Members/History/Help poll and the Members tab's clicks, and
    mep.rust_cargo_command (the Run button's cargo line) through a built
    mep-rust-lsp;
  - the console side: the console program the mode writes, run under a real
    python3 -- :doc and :members through a built mep-rust-lsp on a
    datamunge-shaped Cargo workspace (test/fixtures/rust: a library crate
    with /// docs and an examples package using it); :run of a CMD: header,
    of an [[example]] (cargo run --example), of a lone file (rustc); :build,
    :test; a shell command;
  - the interactive console under a pty (script(1)): its prompt.
Needs lua and python3; --lsp names a built mep-rust-lsp (the doc, members
and cargo checks are skipped without one); the runs need cargo and rustc on
PATH (skipped without them; they take a little while: each builds). GUI
coverage is manual.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
HEADER = (ROOT / 'src/language_ui_rust.h').read_text()
# The chunk is a concatenation of raw string pieces (MSVC caps each literal's length).
CHUNK = ''.join(m.group(2) for m in re.finditer(r'R"(MEPLUA|MEPPY)\((.*?)\)\1"', HEADER, re.S))
CONSOLE = CHUNK.split('local console_source = [===[\n', 1)[1].split(']===]', 1)[0]
FIXTURES = ROOT / 'test/fixtures/rust'

STUBS = r"""
local files, sections, sent, notes, cmds = {}, {}, {}, {}, {}
local buffer, tab, epoch = 1, 1, 0
local fname = '/proj/examples/iris_ex.rs'
local cursor_row = 6
mep = {opt = {language_ui_poll_interval = 1}, language_ui_extensions = {}, language_ui_modes = {},
  language_ui_eval_handlers = {}}
local providers, commands = {}, {}
function mep.help_register_provider(name, fn) providers[name] = fn end
function mep.current_tab_id() return tab end
function mep.current_buffer() return buffer end
function mep.is_terminal_buffer(b) return b == 2 end
function mep.terminal_info() return {exited = false} end
function mep.terminal_write(_, text) sent[#sent + 1] = text end
function mep.notify(msg) notes[#notes + 1] = msg end
function mep.cmd(c) cmds[#cmds + 1] = c if c == 'write' then epoch = epoch + 1 end end
function mep.command(name, fn) commands[name] = fn end
function mep.buffer_save_epoch() return epoch end
function mep.language_ui_session_dir(s) return '/tmp/session_' .. s end
function mep.language_ui_write_file(path, text) files[path] = text end
function mep.language_ui_read_file(path) return files[path] end
function mep.language_ui_cmd(default)
  if mep.language_ui_repl_override then return {'sh', '-c', mep.language_ui_repl_override .. ' "$@"', 'mep-repl'} end
  local a = {} for _, x in ipairs(default) do a[#a + 1] = x end return a
end
function mep.bundled_tool(name) return BUNDLED[name] or ('/opt/mep/bin/' .. name) end
function mep.language_ui_layout(opts) opts.console() return {editor_pane = 10, top_pane = 20, bottom_pane = 30, console_buf = 2} end
function mep.terminal_here_argv(argv) mep.started = argv end
function mep.sidebar_create(name) return name end
function mep.sidebar_set_sections(id, value) sections[id] = value end
function mep.language_ui_open_tabs(_, ids) local b = {} for i, id in ipairs(ids) do b[id] = 100 + i end return b end
function mep.language_ui_render_textbox(id, value) sections[id] = value end
function mep.language_ui_teardown() end
function mep.pane_focus() return true end
function mep.reveal_buffer(b) mep.revealed = b end
function mep.jump_to_buffer(b) mep.jumped = b end
function mep.on_frame() end
function mep.now() return 0 end
function mep.filename() return fname end
function mep.cursor() return cursor_row, 9 end
function mep.language_for_buffer() return fname:match('%.rs$') and 'rust' or nil end
function mep_lsp_abspath(p) return p end
local help_sym = 'DataFrame::sort_by'
function mep.help_symbol_at_cursor() return help_sym end
"""

CHECKS = r'''
assert(mep.language_ui_extensions.rs == 'rust')
assert(mep.language_ui_modes.rust and mep.language_ui_eval_handlers.rust and providers.rust)

-- Opening: the written script under python3, the file and its directory, the server.
local handle = mep.rust_ui_open()
local argv = table.concat(mep.started, ' ')
assert(argv == 'python3 /tmp/session_rustui/mep_rust_console.py --dir /tmp/session_rustui --src-dir /proj/examples '
  .. '--src /proj/examples/iris_ex.rs --lsp ' .. mep.bundled_tool('mep-rust-lsp'), argv)
assert(files['/tmp/session_rustui/mep_rust_console.py']:find('^#!/usr/bin/env python3\n'))
assert(sections.Members and sections.History and sections.Help)
assert(handle.prefer_session_run == true and handle.run_source)

-- <leader>rr and <leader>re: saved, then :run of the file (its own save does not re-run it).
handle.run_source('/proj/examples/iris_ex.rs')
assert(cmds[#cmds] == 'write' and sent[#sent] == ':run /proj/examples/iris_ex.rs\n', sent[#sent])
local count = #sent
mep.rust_ui_poll()
assert(#sent == count, 'the run\'s own save is not a save to react to')
mep.language_ui_eval_handlers.rust()
assert(sent[#sent] == ':run /proj/examples/iris_ex.rs\n')

-- A save of the source: the Members refreshed; with run-on-save, also a run.
epoch = epoch + 1
mep.rust_ui_poll()
assert(sent[#sent] == ':members\n', sent[#sent])
commands.MepRustRunOnSave()
assert(mep.rust_ui_info().run_on_save == true and notes[#notes]:find('on'))
epoch = epoch + 1
mep.rust_ui_poll()
assert(sent[#sent - 1] == ':members\n' and sent[#sent] == ':run /proj/examples/iris_ex.rs\n', sent[#sent])
-- A save of another .rs file under the directory: a run, no members.
fname = '/proj/examples/helpers/util.rs'
count = #sent
epoch = epoch + 1
mep.rust_ui_poll()
assert(#sent == count + 1 and sent[#sent] == ':run /proj/examples/iris_ex.rs\n', sent[#sent])
-- A save elsewhere: nothing.
fname = '/elsewhere/notes.txt'
count = #sent
epoch = epoch + 1
mep.rust_ui_poll()
assert(#sent == count)
fname = '/elsewhere/other.rs'
epoch = epoch + 1
mep.rust_ui_poll()
assert(#sent == count)
fname = '/proj/examples/iris_ex.rs'
commands.MepRustRunOnSave()

-- gh: :doc with the file and the cursor's line, Help revealed; `df.sort_by` is passed as is
-- (the server types df from the line).
assert(providers.rust() == true)
assert(sent[#sent] == ':doc DataFrame::sort_by /proj/examples/iris_ex.rs 6\n', sent[#sent])
assert(mep.revealed == 101)
help_sym = 'df.sort_by'
providers.rust()
assert(sent[#sent] == ':doc df.sort_by /proj/examples/iris_ex.rs 6\n', sent[#sent])
help_sym = 'std::vec::Vec::'
providers.rust()
assert(sent[#sent] == ':doc std::vec::Vec /proj/examples/iris_ex.rs 6\n', sent[#sent])
-- From the Help buffer: no file, Help focused.
buffer = 101
help_sym = 'Vec::push'
providers.rust()
assert(sent[#sent] == ':doc Vec::push\n' and mep.jumped == 101, sent[#sent])
buffer = 1

-- The poll: the Members table (nested by depth), history, help.
files['/tmp/session_rustui/members.txt'] = '@file\t/proj/datamunge/src/lib.rs\n'
  .. '0\tstruct\tDataFrame\t8\tpub struct DataFrame\tA table of named columns of numbers.\n'
  .. '0\timpl\tDataFrame\t13\timpl DataFrame\t\n'
  .. '1\tmethod\tsort_by\t35\tpub fn sort_by(&self, column: &str) -> Result<DataFrame>\tSorts the rows by one column.\n'
  .. '0\tmod\ttests\t58\tmod tests\t\n'
  .. '1\tfn\tsorts\t60\tfn sorts()\t\n'
files['/tmp/session_rustui/history.txt'] = ':run /proj/examples/iris_ex.rs\ncargo clippy\n'
files['/tmp/session_rustui/help.txt'] = 'sort_by docs\n'
mep.revealed = nil
mep.rust_ui_poll()
local secs = sections.Members
assert(secs[1].title == 'lib.rs', secs[1].title)
local w = secs[1].widgets
assert(w[1].text == 'pub struct DataFrame' and w[2].text == 'impl DataFrame', w[2].text)
assert(w[3].text == '  pub fn sort_by(&self, column: &str) -> Result<DataFrame>')
assert(w[3].tooltip:find('Sorts the rows by one column.') and w[3].tooltip:find('line 35'))
assert(mep.revealed == 101 and sections.Help == 'sort_by docs\n')
w[3].on_click()
assert(sent[#sent] == ':doc DataFrame::sort_by /proj/examples/iris_ex.rs 35\n', sent[#sent])
w[5].on_click()
assert(sent[#sent] == ':doc tests::sorts /proj/examples/iris_ex.rs 60\n', sent[#sent])
local hist = sections.History[1].widgets
assert(hist[1].text == 'cargo clippy' and hist[2].text == ':run /proj/examples/iris_ex.rs')
hist[1].on_click()
assert(sent[#sent] == 'cargo clippy\n')

-- A REPL: override replaces only the python3.
mep.language_ui_repl_override = 'nix shell nixpkgs#python3 --command python3'
mep.rust_ui_open()
assert(mep.started[1] == 'sh' and mep.started[5]:match('mep_rust_console.py$'), table.concat(mep.started, ' '))
mep.language_ui_repl_override = nil

-- The Run button's cargo line (through the real server when there is one).
if BUNDLED['mep-rust-lsp'] then
  local c = mep.rust_cargo_command(FIXTURE .. '/examples/iris_ex.rs', 'run')
  assert(c and c:find("&& cargo run %-%-example iris_ex$"), tostring(c))
  assert(mep.rust_cargo_command('/nonexistent-dir-xyz/a.rs', 'run') == nil)
end

-- No console: a warning, nothing sent; gh declines.
tab = 2
count = #sent
mep.language_ui_eval_handlers.rust()
assert(#sent == count and notes[#notes]:find('No Rust console'))
assert(providers.rust() == false)
print('editor side passed')
'''


def lua_string(s):
    return '"' + s.replace('\\', '\\\\').replace('"', '\\"') + '"'


class RustUi(unittest.TestCase):
    def test_editor_side(self):
        prelude = 'BUNDLED = {%s}\nFIXTURE = %s\n' % (
            ('["mep-rust-lsp"] = %s' % lua_string(LSP_EXE)) if LSP_EXE else '', lua_string(str(FIXTURES)))
        p = subprocess.run([LUA_EXE, '-'], input=prelude + STUBS + CHUNK + CHECKS, text=True, capture_output=True,
                           timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn('editor side passed', p.stdout)

    def workspace(self, root):
        """A copy of test/fixtures/rust (datamunge/ library, examples/ package with iris_ex)."""
        dst = Path(root) / 'ws'
        shutil.copytree(FIXTURES, dst)
        return dst

    def console(self, root, cwd, inputs, src):
        session = Path(root) / 'session'
        session.mkdir(exist_ok=True)
        script = session / 'mep_rust_console.py'
        script.write_text(CONSOLE)
        args = [PYTHON_EXE, str(script), '--dir', str(session), '--src-dir', str(Path(src).parent), '--src', str(src)]
        if LSP_EXE:
            args += ['--lsp', LSP_EXE]
        env = dict(os.environ, CARGO_TARGET_DIR=str(Path(root) / 'target'), CARGO_NET_OFFLINE='true',
                   CARGO_TERM_COLOR='never')
        p = subprocess.run(args, input=''.join(line + '\n' for line in inputs), text=True, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=900, cwd=cwd, env=env)
        self.assertEqual(p.returncode, 0, p.stdout)
        return p.stdout, session

    def test_console_docs_and_members(self):
        if not LSP_EXE:
            self.skipTest('no mep-rust-lsp build (--lsp)')
        with tempfile.TemporaryDirectory(prefix='mep-rustui-') as root:
            ws = self.workspace(root)
            example = ws / 'examples/iris_ex.rs'
            pages = {}
            members = None
            for name, line in [('DataFrame::sort_by', ''), ('DataFrame', ''), ('iris', ''), ('main', ''),
                               ('sorted.nrows', '7'), ('df', '6'), ('Vec::push', ''), ('NothingLikeThis', '')]:
                out, session = self.console(root, root, [':doc %s %s %s' % (name, example, line)], src=example)
                self.assertIn('# %s: in the Help tab' % name, out)
                pages[name] = (session / 'help.txt').read_text()
                if members is None:
                    members = (session / 'members.txt').read_text()
            # From the library crate the example depends on, as Markdown.
            self.assertIn('### datamunge::DataFrame::sort_by\n\n```rust\n'
                          'pub fn sort_by(&self, column: &str) -> Result<DataFrame>\n```', pages['DataFrame::sort_by'])
            self.assertIn("- `column`: the column's name.", pages['DataFrame::sort_by'])
            self.assertIn('**Members**', pages['DataFrame'])
            self.assertIn('`pub fn nrows(&self) -> usize` -- The number of rows.', pages['DataFrame'])
            self.assertIn("A few rows of Fisher's iris data.", pages['iris'])
            self.assertIn("Prints the iris frame's smallest sepal length.", pages['main'])  # the file itself
            self.assertIn('### datamunge::DataFrame::nrows', pages['sorted.nrows'])  # typed from the line
            self.assertIn('let df: DataFrame', pages['df'])
            self.assertIn('std::vec::Vec::push', pages['Vec::push'])
            self.assertIn('NothingLikeThis: no documentation found', pages['NothingLikeThis'])
            # The Members tab: the example's items.
            self.assertTrue(members.startswith('@file\t%s\n' % example), members)
            self.assertIn("0\tfn\tmain\t4\tfn main() -> Result<()>\tPrints the iris frame's smallest sepal length.\n",
                          members)
            out, session = self.console(root, root, [':members %s' % (ws / 'datamunge/src/lib.rs')], src=example)
            table = (session / 'members.txt').read_text()
            self.assertIn('1\tmethod\tsort_by\t35\tpub fn sort_by(&self, column: &str) -> Result<DataFrame>\t'
                          'Sorts the rows by one column.\n', table)
            self.assertIn('# lib.rs: 13 items in the Members tab', out)

    def test_console_run(self):
        with tempfile.TemporaryDirectory(prefix='mep-rustui-') as root:
            ws = self.workspace(root)
            withcmd = ws / 'examples/withcmd.rs'
            withcmd.write_text('// CMD: echo built by cmd $((40 + 2))\nfn main() {}\n')
            lone = Path(root) / 'lone/kitchen.rs'
            lone.parent.mkdir()
            lone.write_text('fn main() {\n    println!("kitchen {}", 6 * 7);\n}\n\n'
                            '#[test]\nfn adds() {\n    assert_eq!(2 + 2, 4);\n}\n')
            inputs = [':run %s' % withcmd, 'echo shell $((6 * 7))']
            runs = bool(LSP_EXE and shutil.which('cargo') and shutil.which('rustc'))
            if runs:
                inputs += [':run %s' % (ws / 'examples/iris_ex.rs'),     # [[example]]: cargo run --example
                           ':build %s' % (ws / 'examples/iris_ex.rs'),
                           ':test %s' % (ws / 'datamunge/src/lib.rs'),   # the library's unit tests
                           ':run %s' % lone,                              # no Cargo.toml: rustc
                           ':test %s' % lone]
            out, session = self.console(root, root, inputs, src=withcmd)
            self.assertIn('$ echo built by cmd $((40 + 2))\nbuilt by cmd 42\n', out)
            self.assertIn('$ echo shell $((6 * 7))\nshell 42\n', out)
            history = (session / 'history.txt').read_text()
            self.assertIn(':run %s\n' % withcmd, history)
            self.assertIn('echo shell $((6 * 7))\n', history)
            if runs:
                self.assertIn("$ cd '%s' && cargo run --example iris_ex\n" % (ws / 'examples'), out)
                self.assertIn('rows 4 first 4.9\n', out)
                self.assertIn("$ cd '%s' && cargo build --example iris_ex\n" % (ws / 'examples'), out)
                self.assertIn("$ cd '%s' && cargo test\n" % (ws / 'datamunge'), out)
                self.assertIn('test tests::sorts ... ok', out)
                self.assertIn('kitchen 42\n', out)
                self.assertIn('test adds ... ok', out)
                self.assertNotIn('[exit status', out)
            else:
                print('(cargo, rustc or mep-rust-lsp missing: the cargo runs were not checked)')

    def test_interactive_console(self):
        script = shutil.which('script')
        if not script:
            self.skipTest('script(1) not installed')
        with tempfile.TemporaryDirectory(prefix='mep-rustui-') as root:
            session = Path(root) / 'session'
            session.mkdir()
            (session / 'mep_rust_console.py').write_text(CONSOLE)
            cmd = '%s %s --dir %s --src-dir %s' % (PYTHON_EXE, session / 'mep_rust_console.py', session, root)
            p = subprocess.run([script, '-qfec', cmd, '/dev/null'], input='echo hi $((1 + 1))\n:help\n:quit\n',
                               text=True, capture_output=True, timeout=120, env=dict(os.environ, TERM='dumb'))
            self.assertIn('rs> ', p.stdout)
            self.assertIn('hi 2', p.stdout)
            self.assertIn(':test FILE', p.stdout)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--lua', default=shutil.which('lua'))
    parser.add_argument('--python', default=sys.executable)
    lsp_default = next((str(p) for p in [ROOT / 'build/native/mep-rust-lsp', ROOT / 'build/native-dev/mep-rust-lsp']
                        if p.exists()), shutil.which('mep-rust-lsp'))
    parser.add_argument('--lsp', default=lsp_default)
    args, remaining = parser.parse_known_args()
    if not args.lua:
        print('lua not installed: skipping the Rust UI check')
        sys.exit(77)
    LUA_EXE, PYTHON_EXE = args.lua, args.python
    if not (shutil.which('cargo') and shutil.which('rustc')):
        print('cargo or rustc not installed: the console checks that build are skipped')
    LSP_EXE = os.path.abspath(args.lsp) if args.lsp else None
    unittest.main(argv=[sys.argv[0], *remaining], verbosity=2)
