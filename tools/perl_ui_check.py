#!/usr/bin/env python3
"""Check the Perl language UI mode (src/language_ui_perl.h) without a window.

Three parts:
  - the editor side: the mode's Lua chunk loaded against a stubbed `mep`
    table in a real `lua` -- the console argv (a REPL: override), what
    <leader>rr / <leader>re / gh type into the console, re-run on save, the
    Members/History/Help poll and the Members tab's clicks;
  - the console side: the console program the mode writes, run under a real
    python3 -- :doc and :members through a built mep-perl-lsp on a
    datamunge-shaped workspace (test/fixtures/perl: a binding with POD and
    a script using it), perldoc for a builtin; :run of a CMD: header and of a
    lone file with perl; a shell command;
  - the interactive console under a pty (script(1)): its prompt.
Needs lua and python3; --lsp names a built mep-perl-lsp (the doc and members
checks are skipped without one); the `perl FILE` run needs perl on PATH
(skipped without it). GUI coverage is manual.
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
HEADER = (ROOT / 'src/language_ui_perl.h').read_text()
# The chunk is a concatenation of raw string pieces (MSVC caps each literal's length).
CHUNK = ''.join(m.group(2) for m in re.finditer(r'R"(MEPLUA|MEPPY)\((.*?)\)\1"', HEADER, re.S))
CONSOLE = CHUNK.split('local console_source = [===[\n', 1)[1].split(']===]', 1)[0]
FIXTURES = ROOT / 'test/fixtures/perl'

STUBS = r"""
local files, sections, sent, notes, cmds = {}, {}, {}, {}, {}
local buffer, tab, epoch = 1, 1, 0
local fname = '/proj/examples/frame_ex.pl'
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
local help_sym = 'DataFrame::select'
function mep.help_symbol_at_cursor() return help_sym end
local dialect = 'perl'
function mep.buffer_pl_dialect() return dialect end
function mep.pl_dialect() return 'perl' end
"""

CHECKS = r'''
assert(mep.language_ui_extensions.pm == 'perl' and mep.language_ui_extensions.t == 'perl')
-- .pl: Perl unless the buffer reads as Prolog.
assert(mep.language_ui_extensions.pl(buffer, fname) == 'perl')
dialect = 'prolog'
assert(mep.language_ui_extensions.pl(buffer, fname) == nil)
dialect = 'perl'
assert(mep.language_ui_modes.perl and mep.language_ui_eval_handlers.perl and providers.perl)
assert(mep.opt.perl_ui_perl == 'perl')

-- Opening: the written script under python3, the file and its directory, the server, perl.
local handle = mep.perl_ui_open()
local argv = table.concat(mep.started, ' ')
assert(argv == 'python3 /tmp/session_perlui/mep_perl_console.py --dir /tmp/session_perlui --src-dir /proj/examples '
  .. '--src /proj/examples/frame_ex.pl --lsp /opt/mep/bin/mep-perl-lsp --perl perl', argv)
assert(files['/tmp/session_perlui/mep_perl_console.py']:find('^#!/usr/bin/env python3\n'))
assert(sections.Members and sections.History and sections.Help)
assert(handle.prefer_session_run == true and handle.run_source)

-- <leader>rr and <leader>re: saved, then :run of the file (its own save does not re-run it).
handle.run_source('/proj/examples/frame_ex.pl')
assert(cmds[#cmds] == 'write' and sent[#sent] == ':run /proj/examples/frame_ex.pl\n', sent[#sent])
local count = #sent
mep.perl_ui_poll()
assert(#sent == count, 'the run\'s own save is not a save to react to')
mep.language_ui_eval_handlers.perl()
assert(sent[#sent] == ':run /proj/examples/frame_ex.pl\n')

-- A save of a Perl file of the directory: the Members refreshed; with run-on-save, also a run.
epoch = epoch + 1
mep.perl_ui_poll()
assert(sent[#sent] == ':members\n', sent[#sent])
commands.MepPerlRunOnSave()
assert(mep.perl_ui_info().run_on_save == true and notes[#notes]:find('on'))
epoch = epoch + 1
mep.perl_ui_poll()
assert(sent[#sent - 1] == ':members\n' and sent[#sent] == ':run /proj/examples/frame_ex.pl\n', sent[#sent])
-- A save elsewhere: nothing.
fname = '/elsewhere/notes.txt'
count = #sent
epoch = epoch + 1
mep.perl_ui_poll()
assert(#sent == count)
fname = '/proj/examples/frame_ex.pl'
assert(commands.MepPerlRestart)

-- gh: :doc with the file, Help revealed; stray `::` dropped.
assert(providers.perl() == true)
assert(sent[#sent] == ':doc DataFrame::select /proj/examples/frame_ex.pl\n', sent[#sent])
assert(mep.revealed == 101)
help_sym = '::Datamunge::DataFrame::'
providers.perl()
assert(sent[#sent] == ':doc Datamunge::DataFrame /proj/examples/frame_ex.pl\n', sent[#sent])
help_sym = '42'
count = #sent
providers.perl()
assert(#sent == count and notes[#notes]:find('no Perl name'))

-- The poll: the Members table (nested by depth), history, help.
files['/tmp/session_perlui/members.txt'] = '@file\t/proj/examples/frame_ex.pl\n'
  .. '0\tpackage\tDatamunge\t8\tpackage Datamunge\t\n'
  .. '0\tpackage\tDatamunge::DataFrame\t59\tpackage Datamunge::DataFrame\tA table of named, typed columns.\n'
  .. '1\tsub\tselect\t91\tsub select($selected_columns)\tKeeps the named columns.\n'
files['/tmp/session_perlui/history.txt'] = ':run /proj/examples/frame_ex.pl\nprove -l t\n'
files['/tmp/session_perlui/help.txt'] = 'select docs\n'
mep.revealed = nil
mep.perl_ui_poll()
local secs = sections.Members
assert(secs[1].title == 'frame_ex.pl', secs[1].title)
local w = secs[1].widgets
assert(w[1].text == 'package Datamunge' and w[2].text == 'package Datamunge::DataFrame', w[2].text)
assert(w[3].text == '  sub select($selected_columns)', w[3].text)
assert(w[3].tooltip:find('Keeps the named columns.') and w[3].tooltip:find('line 91'))
assert(mep.revealed == 101 and sections.Help == 'select docs\n')
w[3].on_click()
assert(sent[#sent] == ':doc Datamunge::DataFrame::select /proj/examples/frame_ex.pl\n', sent[#sent])
w[2].on_click()
assert(sent[#sent] == ':doc Datamunge::DataFrame /proj/examples/frame_ex.pl\n', sent[#sent])
local hist = sections.History[1].widgets
assert(hist[1].text == 'prove -l t' and hist[2].text == ':run /proj/examples/frame_ex.pl')
hist[1].on_click()
assert(sent[#sent] == 'prove -l t\n')

-- A REPL: override replaces only the python3.
mep.language_ui_repl_override = 'nix shell nixpkgs#python3 --command python3'
mep.perl_ui_open()
assert(mep.started[1] == 'sh' and mep.started[5]:match('mep_perl_console.py$'), table.concat(mep.started, ' '))
mep.language_ui_repl_override = nil

-- No console: a warning, nothing sent.
tab = 2
count = #sent
mep.language_ui_eval_handlers.perl()
assert(#sent == count and notes[#notes]:find('No Perl console'))
assert(providers.perl() == false)
print('editor side passed')
'''


class PerlUi(unittest.TestCase):
    def test_editor_side(self):
        p = subprocess.run([LUA_EXE, '-'], input=STUBS + CHUNK + CHECKS, text=True, capture_output=True, timeout=10)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn('editor side passed', p.stdout)

    def workspace(self, root):
        """A copy of test/fixtures/perl (lib/Binding.pm, example.pl)."""
        dst = Path(root) / 'ws'
        shutil.copytree(FIXTURES, dst)
        (dst / '.git').mkdir()  # the console indexes the enclosing checkout
        return dst

    def console(self, root, cwd, inputs, src, perl='perl'):
        session = Path(root) / 'session'
        session.mkdir(exist_ok=True)
        script = session / 'mep_perl_console.py'
        script.write_text(CONSOLE)
        args = [PYTHON_EXE, str(script), '--dir', str(session), '--src-dir', str(Path(src).parent), '--src', str(src),
                '--perl', perl]
        if LSP_EXE:
            args += ['--lsp', LSP_EXE]
        env = dict(os.environ)
        env.pop('MEP_Perl_PATH', None)
        p = subprocess.run(args, input=''.join(line + '\n' for line in inputs), text=True, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=300, cwd=cwd, env=env)
        self.assertEqual(p.returncode, 0, p.stdout)
        return p.stdout, session

    def test_console_docs_and_members(self):
        if not LSP_EXE:
            self.skipTest('no mep-perl-lsp build (--lsp)')
        with tempfile.TemporaryDirectory(prefix='mep-perlui-') as root:
            ws = self.workspace(root)
            example = ws / 'example.pl'
            pages = {}
            members = None
            for name in ['DataFrame::select', 'DataFrame->sort_by()', 'Binding::DataFrame', 'read_csv', 'summarize',
                         'NothingLikeThis', 'sprintf']:
                out, session = self.console(root, root, [':doc %s %s' % (name, example)], src=example)
                self.assertIn('# %s: in the Help tab' % name.rstrip('()'), out)
                pages[name] = (session / 'help.txt').read_text()
                if members is None:
                    members = (session / 'members.txt').read_text()
            # From the binding next to the script (the workspace), as Markdown.
            self.assertIn('```perl\nsub select($selected_columns)\n```', pages['DataFrame::select'])
            self.assertIn('- `$selected_columns` (array reference of string)', pages['DataFrame::select'])
            self.assertIn('Returns Binding::DataFrame or undef.', pages['DataFrame::select'])
            self.assertIn('Sorts the rows by one column.', pages['DataFrame->sort_by()'])
            self.assertIn('**Subs**', pages['Binding::DataFrame'])
            self.assertIn('Reads a CSV file into a DataFrame.', pages['read_csv'])
            self.assertIn('sub summarize($df, $n)', pages['summarize'])  # the file
            self.assertIn('NothingLikeThis: no documentation found', pages['NothingLikeThis'])
            if shutil.which('perldoc') and subprocess.run(['perldoc', '-T', '-f', 'sprintf'], capture_output=True).returncode == 0:
                self.assertIn('(perldoc -f sprintf)', pages['sprintf'])
            else:
                print('(perldoc missing: the builtin fallback was not checked)')
            # The Members tab: the script's declarations.
            self.assertTrue(members.startswith('@file\t%s\n' % example), members)
            self.assertIn('0\tsub\tsummarize\t15\tsub summarize($df, $n)\t', members)
            out, session = self.console(root, root, [':members %s' % (ws / 'lib/Binding.pm')], src=example)
            table = (session / 'members.txt').read_text()
            self.assertIn('1\tsub\tselect\t91\tsub select($selected_columns)\t'
                          'Keeps the named columns, in the order given.\n', table)
            self.assertRegex(out, r'# Binding\.pm: \d+ declarations in the Members tab')

    def test_console_run(self):
        with tempfile.TemporaryDirectory(prefix='mep-perlui-') as root:
            ws = self.workspace(root)
            withcmd = ws / 'withcmd.pl'
            withcmd.write_text("# CMD: echo built by cmd $((40 + 2))\nprint 'not run';\n")
            lone = ws / 'lone.pl'
            lone.write_text("use strict;\nprint 'lone ', 6 * 7, \"\\n\";\n")
            inputs = [':run %s' % withcmd, 'echo shell $((6 * 7))', ':run %s' % lone, ':help']
            out, session = self.console(root, root, inputs, src=withcmd, perl=PERL_EXE or 'perl-not-installed')
            self.assertIn('$ echo built by cmd $((40 + 2))\nbuilt by cmd 42\n', out)
            self.assertIn('$ echo shell $((6 * 7))\nshell 42\n', out)
            self.assertIn(':doc NAME [FILE]', out)
            history = (session / 'history.txt').read_text()
            self.assertIn(':run %s\n' % withcmd, history)
            self.assertIn('echo shell $((6 * 7))\n', history)
            if PERL_EXE:
                self.assertIn('lone 42\n', out)
            else:
                self.assertIn('perl-not-installed is not on PATH: cannot run lone.pl', out)
                print('(perl missing: the `perl FILE` run was not checked)')

    def test_interactive_console(self):
        script = shutil.which('script')
        if not script:
            self.skipTest('script(1) not installed')
        with tempfile.TemporaryDirectory(prefix='mep-perlui-') as root:
            session = Path(root) / 'session'
            session.mkdir()
            (session / 'mep_perl_console.py').write_text(CONSOLE)
            cmd = '%s %s --dir %s --src-dir %s' % (PYTHON_EXE, session / 'mep_perl_console.py', session, root)
            p = subprocess.run([script, '-qfec', cmd, '/dev/null'], input='echo hi $((1 + 1))\n:quit\n',
                               text=True, capture_output=True, timeout=120, env=dict(os.environ, TERM='dumb'))
            self.assertIn('perl> ', p.stdout)
            self.assertIn('hi 2', p.stdout)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--lua', default=shutil.which('lua'))
    parser.add_argument('--python', default=sys.executable)
    parser.add_argument('--perl', default=shutil.which('perl'))
    lsp_default = next((str(p) for p in [ROOT / 'build/native/mep-perl-lsp', ROOT / 'build/native-dev/mep-perl-lsp']
                        if p.exists()), shutil.which('mep-perl-lsp'))
    parser.add_argument('--lsp', default=lsp_default)
    args, remaining = parser.parse_known_args()
    if not args.lua:
        print('lua not installed: skipping the Perl UI check')
        sys.exit(77)
    LUA_EXE, PYTHON_EXE, PERL_EXE = args.lua, args.python, args.perl
    if not PERL_EXE:
        print('perl not installed: the `perl FILE` run is skipped')
    LSP_EXE = os.path.abspath(args.lsp) if args.lsp else None
    unittest.main(argv=[sys.argv[0], *remaining], verbosity=2)
