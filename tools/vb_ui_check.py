#!/usr/bin/env python3
"""Check the Visual Basic language UI mode (src/language_ui_vb.h) without a window.

Three parts:
  - the editor side: the mode's Lua chunk loaded against a stubbed `mep`
    table in a real `lua` -- the console argv (a REPL: override), what
    <leader>rr / <leader>re / gh type into the console, re-run on save, the
    Members/History/Help poll and the Members tab's clicks;
  - the console side: the console program the mode writes, run under a real
    python3 -- :doc and :members through a built mep-vb-lsp on a
    datamunge-shaped workspace (a library with ''' doc comments and a program
    using it); :run of a CMD: header, of a file in a .vbproj and of a lone file
    (a generated project) with dotnet; a shell command;
  - the interactive console under a pty (script(1)): its prompt.
Needs lua and python3; --lsp names a built mep-vb-lsp (the doc, members and
run checks are skipped without one); the runs need dotnet on PATH (skipped
without it; they take a minute: each is a `dotnet run`). GUI coverage is manual.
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
HEADER = (ROOT / 'src/language_ui_vb.h').read_text()
# The chunk is a concatenation of raw string pieces (MSVC caps each literal's length).
CHUNK = ''.join(m.group(2) for m in re.finditer(r'R"(MEPLUA|MEPPY)\((.*?)\)\1"', HEADER, re.S))
CONSOLE = CHUNK.split('local console_source = [===[\n', 1)[1].split(']===]', 1)[0]
FIXTURES = ROOT / 'test/fixtures/vb'

STUBS = r"""
local files, sections, sent, notes, cmds = {}, {}, {}, {}, {}
local buffer, tab, epoch = 1, 1, 0
local fname = '/proj/app/Program.vb'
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
function mep.bundled_tool(name) return '/opt/mep/bin/' .. name end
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
function mep_lsp_abspath(p) return p end
local help_sym = 'Data.Iris'
function mep.help_symbol_at_cursor() return help_sym end
"""

CHECKS = r'''
assert(mep.language_ui_extensions.vb == 'vb')
assert(mep.language_ui_modes.vb and mep.language_ui_eval_handlers.vb and providers.vb)

-- Opening: the written script under python3, the file and its directory, the server.
local handle = mep.vb_ui_open()
local argv = table.concat(mep.started, ' ')
assert(argv == 'python3 /tmp/session_vbui/mep_vb_console.py --dir /tmp/session_vbui --src-dir /proj/app '
  .. '--src /proj/app/Program.vb --lsp /opt/mep/bin/mep-vb-lsp', argv)
assert(files['/tmp/session_vbui/mep_vb_console.py']:find('^#!/usr/bin/env python3\n'))
assert(sections.Members and sections.History and sections.Help)
assert(handle.prefer_session_run == true and handle.run_source)

-- <leader>rr and <leader>re: saved, then :run of the file (its own save does not re-run it).
handle.run_source('/proj/app/Program.vb')
assert(cmds[#cmds] == 'write' and sent[#sent] == ':run /proj/app/Program.vb\n', sent[#sent])
local count = #sent
mep.vb_ui_poll()
assert(#sent == count, 'the run\'s own save is not a save to react to')
mep.language_ui_eval_handlers.vb()
assert(sent[#sent] == ':run /proj/app/Program.vb\n')

-- A save of a .vb file of the directory: the Members refreshed; with run-on-save, also a run.
epoch = epoch + 1
mep.vb_ui_poll()
assert(sent[#sent] == ':members\n', sent[#sent])
commands.MepVbRunOnSave()
assert(mep.vb_ui_info().run_on_save == true and notes[#notes]:find('on'))
epoch = epoch + 1
mep.vb_ui_poll()
assert(sent[#sent - 1] == ':members\n' and sent[#sent] == ':run /proj/app/Program.vb\n', sent[#sent])
-- A save elsewhere: nothing.
fname = '/elsewhere/notes.txt'
count = #sent
epoch = epoch + 1
mep.vb_ui_poll()
assert(#sent == count)
fname = '/proj/app/Program.vb'

-- gh: :doc with the file, Help revealed; a lower-case receiver (`df.SortBy`) asks for the member.
assert(providers.vb() == true)
assert(sent[#sent] == ':doc Data.Iris /proj/app/Program.vb\n', sent[#sent])
assert(mep.revealed == 101)
help_sym = 'df.SortBy'
providers.vb()
assert(sent[#sent] == ':doc SortBy /proj/app/Program.vb\n', sent[#sent])

-- The poll: the Members table (nested by depth), history, help.
files['/tmp/session_vbui/members.txt'] = '@file\t/proj/app/Program.vb\n'
  .. '0\tnamespace\tDatamunge\t8\tNamespace Datamunge\t\n'
  .. '1\tclass\tDataFrame\t14\tPublic Class DataFrame\tA table of named columns of numbers.\n'
  .. '2\tfunction\tSortBy\t54\tPublic Function SortBy(column As String) As DataFrame\tSorts the rows by one column.\n'
files['/tmp/session_vbui/history.txt'] = ':run /proj/app/Program.vb\ndotnet test\n'
files['/tmp/session_vbui/help.txt'] = 'SortBy docs\n'
mep.revealed = nil
mep.vb_ui_poll()
local secs = sections.Members
assert(secs[1].title == 'Program.vb', secs[1].title)
local w = secs[1].widgets
assert(w[1].text == 'Namespace Datamunge' and w[2].text == '  Public Class DataFrame', w[2].text)
assert(w[3].text == '    Public Function SortBy(column As String) As DataFrame')
assert(w[3].tooltip:find('Sorts the rows by one column.') and w[3].tooltip:find('line 54'))
assert(mep.revealed == 101 and sections.Help == 'SortBy docs\n')
w[3].on_click()
assert(sent[#sent] == ':doc DataFrame.SortBy /proj/app/Program.vb\n', sent[#sent])
w[2].on_click()
assert(sent[#sent] == ':doc Datamunge.DataFrame /proj/app/Program.vb\n', sent[#sent])
local hist = sections.History[1].widgets
assert(hist[1].text == 'dotnet test' and hist[2].text == ':run /proj/app/Program.vb')
hist[1].on_click()
assert(sent[#sent] == 'dotnet test\n')

-- A REPL: override replaces only the python3.
mep.language_ui_repl_override = 'nix shell nixpkgs#python3 --command python3'
mep.vb_ui_open()
assert(mep.started[1] == 'sh' and mep.started[5]:match('mep_vb_console.py$'), table.concat(mep.started, ' '))
mep.language_ui_repl_override = nil

-- No console: a warning, nothing sent.
tab = 2
count = #sent
mep.language_ui_eval_handlers.vb()
assert(#sent == count and notes[#notes]:find('No Visual Basic console'))
assert(providers.vb() == false)
print('editor side passed')
'''


class VbUi(unittest.TestCase):
    def test_editor_side(self):
        p = subprocess.run([LUA_EXE, '-'], input=STUBS + CHUNK + CHECKS, text=True, capture_output=True, timeout=10)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn('editor side passed', p.stdout)

    def workspace(self, root):
        """A copy of test/fixtures/vb (datamunge/Datamunge.vb, app/Program.vb + App.vbproj, Kitchen.vb)."""
        dst = Path(root) / 'ws'
        shutil.copytree(FIXTURES, dst)
        (dst / '.git').mkdir()  # the console indexes the enclosing checkout
        return dst

    def console(self, root, cwd, inputs, src):
        session = Path(root) / 'session'
        session.mkdir(exist_ok=True)
        script = session / 'mep_vb_console.py'
        script.write_text(CONSOLE)
        args = [PYTHON_EXE, str(script), '--dir', str(session), '--src-dir', str(Path(src).parent), '--src', str(src)]
        if LSP_EXE:
            args += ['--lsp', LSP_EXE]
        env = dict(os.environ, XDG_CACHE_HOME=str(Path(root) / 'cache'), DOTNET_CLI_TELEMETRY_OPTOUT='1',
                   DOTNET_NOLOGO='1', DOTNET_SKIP_FIRST_TIME_EXPERIENCE='1')
        p = subprocess.run(args, input=''.join(line + '\n' for line in inputs), text=True, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=900, cwd=cwd, env=env)
        self.assertEqual(p.returncode, 0, p.stdout)
        return p.stdout, session

    def test_console_docs_and_members(self):
        if not LSP_EXE:
            self.skipTest('no mep-vb-lsp build (--lsp)')
        with tempfile.TemporaryDirectory(prefix='mep-vbui-') as root:
            ws = self.workspace(root)
            program = ws / 'app/Program.vb'
            pages = {}
            members = None
            for name in ['DataFrame.SortBy', 'Datamunge.DataFrame', 'Iris', 'Main', 'NothingLikeThis']:
                out, session = self.console(root, root, [':doc %s %s' % (name, program)], src=program)
                self.assertIn('# %s: in the Help tab' % name, out)
                pages[name] = (session / 'help.txt').read_text()
                if members is None:
                    members = (session / 'members.txt').read_text()
            # From the library next to the program (the workspace), as Markdown.
            self.assertIn('```vb\nPublic Function SortBy(column As String, Optional descending As Boolean = False) '
                          'As DataFrame\n```', pages['DataFrame.SortBy'])
            self.assertIn('**Parameters**\n\n- `column`: The column\'s name.', pages['DataFrame.SortBy'])
            self.assertIn('**Returns:** A new, sorted frame.', pages['DataFrame.SortBy'])
            self.assertIn('**Members**', pages['Datamunge.DataFrame'])
            self.assertIn('A few rows of Fisher\'s iris data.', pages['Iris'])
            self.assertIn('Prints the iris frame\'s largest sepal length.', pages['Main'])  # the file itself
            self.assertIn('NothingLikeThis: no documentation found', pages['NothingLikeThis'])
            # The Members tab: the program's declarations.
            self.assertTrue(members.startswith('@file\t%s\n' % program), members)
            self.assertIn('0\tmodule\tProgram\t3\tModule Program\t\n', members)
            self.assertIn('1\tsub\tMain\t6\tSub Main(args As String())\tPrints the iris frame\'s largest sepal length.\n',
                          members)
            out, session = self.console(root, root, [':members %s' % (ws / 'datamunge/Datamunge.vb')], src=program)
            table = (session / 'members.txt').read_text()
            self.assertIn('2\tfunction\tSortBy\t54\t', table)
            self.assertIn('# Datamunge.vb: 12 declarations in the Members tab', out)

    def test_console_run(self):
        with tempfile.TemporaryDirectory(prefix='mep-vbui-') as root:
            ws = self.workspace(root)
            withcmd = ws / 'withcmd.vb'
            withcmd.write_text("' CMD: echo built by cmd $((40 + 2))\nModule M\n    Sub Main()\n    End Sub\nEnd Module\n")
            inputs = [':run %s' % withcmd, 'echo shell $((6 * 7))']
            if LSP_EXE and DOTNET_EXE:
                inputs += [':run %s' % (ws / 'app/Program.vb'),  # app/App.vbproj
                           ':run %s' % (ws / 'Kitchen.vb')]      # no project: a generated one
            out, session = self.console(root, root, inputs, src=withcmd)
            self.assertIn('$ echo built by cmd $((40 + 2))\nbuilt by cmd 42\n', out)
            self.assertIn('$ echo shell $((6 * 7))\nshell 42\n', out)
            history = (session / 'history.txt').read_text()
            self.assertIn(':run %s\n' % withcmd, history)
            self.assertIn('echo shell $((6 * 7))\n', history)
            if LSP_EXE and DOTNET_EXE:
                self.assertIn('$ dotnet run --project %s\n' % (ws / 'app/App.vbproj'), out)
                self.assertIn('rows 4 first 7\n9\n', out)
                gen = Path(root) / 'cache/mep/vb-run'
                self.assertRegex(out, r'\$ dotnet run --project %s/Kitchen-[0-9a-f]+/Kitchen\.vbproj\n' % re.escape(str(gen)))
                self.assertIn('small 2\nCircle\n', out)
            else:
                print('(dotnet or mep-vb-lsp missing: the dotnet runs were not checked)')

    def test_interactive_console(self):
        script = shutil.which('script')
        if not script:
            self.skipTest('script(1) not installed')
        with tempfile.TemporaryDirectory(prefix='mep-vbui-') as root:
            session = Path(root) / 'session'
            session.mkdir()
            (session / 'mep_vb_console.py').write_text(CONSOLE)
            cmd = '%s %s --dir %s --src-dir %s' % (PYTHON_EXE, session / 'mep_vb_console.py', session, root)
            p = subprocess.run([script, '-qfec', cmd, '/dev/null'], input='echo hi $((1 + 1))\n:quit\n',
                               text=True, capture_output=True, timeout=120, env=dict(os.environ, TERM='dumb'))
            self.assertIn('vb> ', p.stdout)
            self.assertIn('hi 2', p.stdout)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--lua', default=shutil.which('lua'))
    parser.add_argument('--python', default=sys.executable)
    parser.add_argument('--dotnet', default=shutil.which('dotnet'))
    lsp_default = next((str(p) for p in [ROOT / 'build/native/mep-vb-lsp', ROOT / 'build/native-dev/mep-vb-lsp']
                        if p.exists()), shutil.which('mep-vb-lsp'))
    parser.add_argument('--lsp', default=lsp_default)
    args, remaining = parser.parse_known_args()
    if not args.lua:
        print('lua not installed: skipping the Visual Basic UI check')
        sys.exit(77)
    LUA_EXE, PYTHON_EXE, DOTNET_EXE = args.lua, args.python, args.dotnet
    if not DOTNET_EXE:
        print('dotnet not installed: the console checks that run dotnet are skipped')
    LSP_EXE = os.path.abspath(args.lsp) if args.lsp else None
    unittest.main(argv=[sys.argv[0], *remaining], verbosity=2)
