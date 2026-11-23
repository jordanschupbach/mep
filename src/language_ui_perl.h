// Perl language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .pl,
// .pm or .t buffer), kBuiltinLanguageUi's Perl consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in language_ui_php.h's
// shape. Included by main.cpp only; BuiltinLanguageUiPerl() is the Lua chunk
// (help/perl-mode.org is the user's page).
//
// The console is run output plus docs: a Python program (console_source
// below, written into the session directory and started as
// `python3 mep_perl_console.py ...`; mep.opt.perl_ui_cmd replaces the python3)
// that runs the file and shows its POD:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; datamunge's examples
//     carry `# CMD: just TARGET=x run-perl`) typed in mep's directory, else
//     `perl FILE` (mep.opt.perl_ui_perl) in the file's directory.
//     :MepPerlRunOnSave (mep.opt.perl_ui_run_on_save) re-runs it on every save
//     of a Perl file in its directory. Other typed lines run as shell
//     commands in the file's directory (prove -l t, perl -de0).
//   - Help: :doc NAME (gh) -- `mep-perl-lsp --doc`, which renders the POD
//     of the file, the workspace's Perl files and MEP_PERL_PATH as Markdown;
//     a name none of them declares goes to `perldoc` (a builtin, a module).
//   - Members: the file's declarations (`mep-perl-lsp --outline`), indented
//     by nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
//
// .pl is also Prolog's extension: mep.language_ui_extensions.pl is a function
// that answers 'perl' only when mep.buffer_pl_dialect does (main.cpp), so a
// Prolog mode can claim the rest.
#pragma once
#include <string>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverlength-strings"
#endif

inline const char* BuiltinLanguageUiPerl() {
    static const std::string chunk = std::string(R"MEPLUA(
mep.opt = mep.opt or {}
mep.opt.perl_ui_cmd = mep.opt.perl_ui_cmd or {'python3'}
-- Re-run the file whenever a Perl file of its directory is saved (:MepPerlRunOnSave toggles it).
mep.opt.perl_ui_run_on_save = mep.opt.perl_ui_run_on_save or false
mep.opt.perl_ui_info_share = mep.opt.perl_ui_info_share or 0.34
mep.opt.perl_ui_bottom_share = mep.opt.perl_ui_bottom_share or 0.4
mep.opt.perl_ui_bottom_info_share = mep.opt.perl_ui_bottom_info_share or 0.5
mep.language_ui_extensions.pm = mep.language_ui_extensions.pm or 'perl'
mep.language_ui_extensions.t = mep.language_ui_extensions.t or 'perl'
-- .pl: Perl unless the buffer reads as Prolog (a Prolog mode may wrap this to answer for the rest).
local function perl_dialect_of(buf, name)
  if buf == mep.current_buffer() then return mep.buffer_pl_dialect(name) end
  local f = io.open(name, 'r')
  if not f then return 'perl' end
  local text = f:read(8192) or ''
  f:close()
  return mep.pl_dialect(text)
end
mep.perl_ui_dialect_of = perl_dialect_of
mep.language_ui_extensions.pl = mep.language_ui_extensions.pl or function(buf, name)
  if perl_dialect_of(buf, name) == 'perl' then return 'perl' end
  return nil
end
-- The interpreter `:run` uses when the file has no CMD: header.
mep.opt.perl_ui_perl = mep.opt.perl_ui_perl or 'perl'

-- The console (see the header comment), written into each session directory.
local console_source = [===[
)MEPLUA") + R"MEPPY(#!/usr/bin/env python3
# mep's Perl console: run output plus docs. :run runs a file (its `CMD:`
# header, else `perl FILE`), :doc NAME writes the POD of NAME to the Help
# tab (mep-perl-lsp --doc), :members lists the file's declarations for the
# Members tab. Any other line runs as a shell command in the file's
# directory (prove -l t, perl -de0 for the debugger as a REPL). The panels are files in the
# session directory that mep's Perl UI mode re-reads (language_ui_perl.h).
import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys

HELP = """Perl console -- run output and docs.
  :run FILE         run the file's CMD: header, else `perl FILE`
  :doc NAME [FILE]  the POD of NAME in the Help tab (Pkg::Class, Class::sub, Class->method, sub; else perldoc)
  :members [FILE]   the file's declarations in the Members tab
  :cd DIR           the directory commands run in (the source file's by default)
  :help             this list
  :quit             leave
  anything else     a shell command, run in that directory (prove -l t, perl -de0)
"""


def esc(s):
    return s.replace('\\', '\\\\').replace('\n', '\\n').replace('\t', '\\t').replace('\r', '\\r')


class Console:
    def __init__(self, args):
        self.args = args
        self.dir = os.path.abspath(args.dir)
        self.cwd = os.path.abspath(args.src_dir or os.getcwd())
        self.src = os.path.abspath(args.src) if args.src else ''
        self.lsp = args.lsp
        self.perl = args.perl or 'perl'
        self.history = []

    def write_file(self, name, text):
        path = os.path.join(self.dir, name)
        with open(path + '.tmp', 'w') as f:
            f.write(text)
        os.replace(path + '.tmp', path)

    def record(self, text):
        self.history.append(text)
        self.history = self.history[-200:]
        self.write_file('history.txt', ''.join(esc(h) + '\n' for h in self.history))

    # -- running -------------------------------------------------------------------
    def shell(self, cmd, cwd):
        print('$ ' + cmd)
        sys.stdout.flush()
        try:
            p = subprocess.run(['sh', '-c', cmd], cwd=cwd)
        except KeyboardInterrupt:
            print('\n[interrupted]')
            return 130
        if p.returncode != 0:
            print('[exit status %d]' % p.returncode)
        sys.stdout.flush()
        return p.returncode

    def run(self, path):
        """The file's CMD: header (typed as the Run button would, in mep's directory), else `perl FILE`."""
        self.record(':run %s' % path)
        cmd = find_cmd_header(read_text(path).split('\n'))
        if cmd:
            self.shell(cmd, os.getcwd())
            return
        words = self.perl.split()
        if not words or not shutil.which(words[0]):
            print('%s is not on PATH: cannot run %s' % (self.perl, os.path.basename(path)))
            return
        self.shell(self.perl + ' ' + shlex.quote(os.path.abspath(path)), os.path.dirname(os.path.abspath(path)))

    # -- docs ----------------------------------------------------------------------
    def workspace(self, file):
        """The directory --doc indexes: the enclosing git checkout, else the file's directory."""
        start = os.path.dirname(os.path.abspath(file)) if file else self.cwd
        d = start
        while True:
            if os.path.exists(os.path.join(d, '.git')):
                return d
            parent = os.path.dirname(d)
            if parent == d:
                break
            d = parent
        return start

    def doc(self, name, file=None):
        name = name.strip().rstrip('();')
        file = file or self.src or None
        text = None
        if self.lsp:
            argv = [self.lsp, '--doc', name, '--dir', self.workspace(file)]
            if file:
                argv += ['--file', file]
            try:
                p = subprocess.run(argv, capture_output=True, text=True, timeout=60)
                if p.returncode == 0 and p.stdout.strip():
                    text = p.stdout.strip()
            except (OSError, subprocess.TimeoutExpired):
                pass
        if text is None:
            text = self.perldoc(name)
        if text is None:
            text = ('%s: no documentation found -- no declaration of it in this file, '
                    'the workspace\'s Perl files or MEP_PERL_PATH, and perldoc knows none.\n' % name)
        self.write_file('help.txt', text + ('\n' if not text.endswith('\n') else ''))
        print('# %s: in the Help tab' % name)

    def perldoc(self, name):
        """perldoc's text for a builtin (-f), a module, else a variable (-v); None without one."""
        exe = shutil.which('perldoc')
        if not exe:
            return None
        name = name.split('->')[-1]
        tries = [['-f', name]] if re.match(r'^\w+$', name) else []
        tries += [[name]] if re.match(r'^[A-Za-z_][\w:]*$', name) else []
        tries += [['-v', name]] if name[:1] in '$@%' else []
        for t in tries:
            try:
                p = subprocess.run([exe, '-T'] + t, capture_output=True, text=True, timeout=60,
                                   env=dict(os.environ, PERLDOC_PAGER='cat', PAGER='cat'))
                if p.returncode == 0 and p.stdout.strip():
                    return '(perldoc %s)\n\n%s' % (' '.join(t), p.stdout.strip())
            except (OSError, subprocess.TimeoutExpired):
                pass
        return None

    def members(self, file=None):
        file = os.path.abspath(file) if file else self.src
        rows = []
        if self.lsp and file:
            try:
                p = subprocess.run([self.lsp, '--outline', file], capture_output=True, text=True, timeout=60)
                if p.returncode == 0:
                    rows = [l for l in p.stdout.split('\n') if l]
            except (OSError, subprocess.TimeoutExpired):
                pass
        self.write_file('members.txt', '@file\t%s\n' % file + ''.join(r + '\n' for r in rows))
        print('# %s: %d declarations in the Members tab' % (os.path.basename(file), len(rows)))


def read_text(path):
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            return f.read()
    except OSError:
        return ''


def find_cmd_header(lines):
    """The Run button's `CMD:` comment (main.cpp's mep_run_button_cmd_override), or None."""
    for line in lines:
        m = re.match(r'^\s*[^\w\s]+\s*[Cc][Mm][Dd]:\s*(.*?)\s*$', line)
        if m and m.group(1):
            return m.group(1)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--dir', required=True)
    ap.add_argument('--src-dir', default='')
    ap.add_argument('--src', default='')
    ap.add_argument('--lsp', default='')
    ap.add_argument('--perl', default='perl')
    args = ap.parse_args()
    c = Console(args)
    for n in ('help.txt', 'members.txt', 'history.txt'):
        c.write_file(n, '')
    try:
        import readline  # noqa: F401  line editing and history at the prompt
    except ImportError:
        pass
    ver = '%s not found on PATH' % c.perl
    words = c.perl.split()
    exe = shutil.which(words[0]) if words else None
    if exe:
        try:
            p = subprocess.run([exe, '-e', 'print "perl $^V"'], capture_output=True, text=True, timeout=60)
            ver = p.stdout.strip() or ver
        except (OSError, subprocess.TimeoutExpired):
            pass
    print('%s -- mep Perl console: <leader>rr runs the file, gh / :doc NAME shows its POD, '
          ':help lists commands; other lines run as shell commands.' % ver)
    c.members()
    sys.stdout.flush()
    interactive = sys.stdin.isatty()
    while True:
        try:
            line = input('perl> ' if interactive else '')
        except EOFError:
            break
        except KeyboardInterrupt:
            print()
            continue
        s = line.strip()
        try:
            if not s:
                continue
            if s.startswith(':'):
                cmd, _, rest = s[1:].partition(' ')
                rest = rest.strip()
                if cmd in ('quit', 'q', 'exit'):
                    break
                elif cmd == 'help':
                    sys.stdout.write(HELP)
                elif cmd == 'run':
                    c.run(rest or c.src)
                elif cmd == 'doc':
                    name, _, file = rest.partition(' ')
                    c.doc(name, file or None)
                elif cmd == 'members':
                    c.members(rest or None)
                elif cmd == 'cd':
                    d = os.path.abspath(os.path.join(c.cwd, rest)) if rest else c.cwd
                    if os.path.isdir(d):
                        c.cwd = d
                    print('# commands run in ' + c.cwd)
                else:
                    print('unknown command :%s (:help lists them)' % cmd)
                continue
            c.record(s)
            c.shell(s, c.cwd)
        except KeyboardInterrupt:
            print('\n# interrupted')
        except Exception as e:  # keep the console alive
            print('mep console error: %s' % e)
        sys.stdout.flush()


if __name__ == '__main__':
    main()
)MEPPY" + R"MEPLUA(]===]

-- tab id -> session state; the sidebars are single global instances that
-- always render whichever tab is active, as in the other modes.
local state, sidebars = {}, nil

local function decode(text)
  return (text:gsub('\\([nrt\\])', function(c) return ({n = '\n', r = '\r', t = '\t', ['\\'] = '\\'})[c] end))
end

local function ensure_sidebars()
  if sidebars then return end
  sidebars = {
    members = mep.sidebar_create('Members', 'right', 50),
    history = mep.sidebar_create('History', 'right', 50),
    help = mep.sidebar_create('Help', 'right', 50),
  }
end

local function send(st, text)
  if not st or not mep.is_terminal_buffer(st.console_buf) then return false end
  local info = mep.terminal_info and mep.terminal_info(st.console_buf)
  if info and info.exited then
    mep.notify('Perl console exited; :MepPerlRestart starts a fresh one', 'warn')
    return false
  end
  mep.terminal_write(st.console_buf, text .. '\n')
  return true
end

local function show_help(st, text)
  send(st, text)
  if st.help_buf then mep.reveal_buffer(st.help_buf, true) end
end

local function render_all()
  if not sidebars then return end
  local st = state[mep.current_tab_id()]
  local file, rows = nil, {}
  for line in ((st and st.members_text) or ''):gmatch('[^\n]+') do
    local tag, value = line:match('^@(%w+)\t(.*)$')
    if tag == 'file' then
      file = value
    else
      local depth, kind, name, lnum, sig, summary = line:match('^(%d+)\t([^\t]*)\t([^\t]*)\t(%d+)\t([^\t]*)\t?(.*)$')
      if depth then
        local qualified = name
        rows[#rows + 1] = {id = 'm' .. lnum .. name, text = string.rep('  ', tonumber(depth)) .. sig,
          tooltip = (summary ~= '' and summary .. '  ' or '') .. '(' .. kind .. ', line ' .. lnum .. ')',
          on_click = function()
            -- The doc of the declaration on that line: Pkg::sub reads best, so pass the
            -- enclosing package's name along when there is one.
            show_help(st, ':doc ' .. (st.member_names[tonumber(lnum)] or qualified) .. ' ' .. st.src_abs)
          end}
      end
    end
  end
  if #rows == 0 then rows[1] = {id = 'empty', text = file and '(no declarations)' or '(the file\'s declarations appear here)'} end
  local label = file and (file:match('[^/]+$') or file) or ''
  mep.sidebar_set_sections(sidebars.members, {{id = 'members', title = label, collapsed = false, widgets = rows}})
  local widgets, history = {}, {}
  for line in ((st and st.history_text) or ''):gmatch('[^\n]+') do history[#history + 1] = decode(line) end
  for i = #history, math.max(1, #history - 199), -1 do
    local cmd = history[i]
    widgets[#widgets + 1] = {id = 'h' .. i, text = cmd, wrap = true, on_click = function() send(st, cmd) end}
  end
  if #widgets == 0 then widgets[1] = {id = 'empty', text = '(runs and commands appear here; clicking one runs it again)'} end
  mep.sidebar_set_sections(sidebars.history, {{id = 'history', title = '', collapsed = false, widgets = widgets}})
  mep.language_ui_render_textbox(sidebars.help, st and st.help_text,
    '(gh over a name, or :doc NAME in the console: the POD of this file, the workspace and MEP_PERL_PATH)')
end

-- line -> Pkg::sub for the Members tab's clicks (from the outline's depth column).
local function member_names(text)
  local names, stack = {}, {}
  for line in (text or ''):gmatch('[^\n]+') do
    local depth, kind, name, lnum = line:match('^(%d+)\t([^\t]*)\t([^\t]*)\t(%d+)\t')
    if depth then
      depth = tonumber(depth)
      for i = #stack, depth + 1, -1 do stack[i] = nil end
      local parent = stack[depth]
      stack[depth + 1] = name
      names[tonumber(lnum)] = (parent and kind ~= 'package' and kind ~= 'class') and (parent .. '::' .. name) or name
    end
  end
  return names
end

-- Saves the source and runs it: its CMD: header, else `perl FILE`.
local function run(st)
  mep.cmd('write')
  st.save_epoch = mep.buffer_save_epoch and mep.buffer_save_epoch() or st.save_epoch
  send(st, ':run ' .. st.src_abs)
end

function mep.perl_ui_open()
  local fname = mep.filename()
  local src_abs = mep_lsp_abspath(fname)
  local dir = mep.language_ui_session_dir('perlui')
  local paths = {members = dir .. '/members.txt', history = dir .. '/history.txt', help = dir .. '/help.txt'}
  for _, p in pairs(paths) do mep.language_ui_write_file(p, '') end
  local script = dir .. '/mep_perl_console.py'
  mep.language_ui_write_file(script, console_source)
  local src_dir = src_abs:match('^(.*)/[^/]*$') or '.'
  local argv = mep.language_ui_cmd(mep.opt.perl_ui_cmd)
  for _, a in ipairs({script, '--dir', dir, '--src-dir', src_dir, '--src', src_abs,
      '--lsp', mep.bundled_tool and mep.bundled_tool('mep-perl-lsp') or 'mep-perl-lsp',
      '--perl', tostring(mep.opt.perl_ui_perl or 'perl')}) do
    argv[#argv + 1] = a
  end
  local src_buf = mep.current_buffer()
  local layout = mep.language_ui_layout({
    info_share = mep.opt.perl_ui_info_share, bottom_share = mep.opt.perl_ui_bottom_share,
    bottom_info_share = mep.opt.perl_ui_bottom_info_share,
    console = function() mep.terminal_here_argv(argv, 'perl') end,
  })
  local tid = mep.current_tab_id()
  ensure_sidebars()
  local st = {
    paths = paths, dir = dir, console_buf = layout.console_buf, editor_pane = layout.editor_pane,
    src_buf = src_buf, src_abs = src_abs, src_dir = src_dir, argv = argv,
    run_on_save = mep.opt.perl_ui_run_on_save == true,
    save_epoch = mep.buffer_save_epoch and mep.buffer_save_epoch() or 0,
    members_text = '', history_text = '', help_text = '', member_names = {},
  }
  state[tid] = st
  render_all()
  mep.language_ui_open_tabs(layout.top_pane, {sidebars.members, sidebars.history})
  local help_bufs = mep.language_ui_open_tabs(layout.bottom_pane, {sidebars.help})
  st.help_buf = help_bufs[sidebars.help]
  mep.pane_focus(layout.editor_pane)
  mep.notify('Perl language UI: run output below; Members/History top-right, Help bottom-right; <leader>rr runs the file, gh shows its POD'
    .. (st.run_on_save and '; re-runs on save' or ''))
  return {
    run_source = function() run(st) end,
    prefer_session_run = true,
    close = function()
      state[tid] = nil
      mep.language_ui_teardown(layout)
      mep.notify('Perl language UI mode closed')
    end,
  }
end
mep.language_ui_modes.perl = {open = mep.perl_ui_open}

-- <leader>re: runs the file too (Perl has no REPL that knows the script's context).
function mep.perl_ui_eval()
  local st = state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then
    mep.notify('No Perl console in this tab -- <leader>uu opens one', 'warn')
    return
  end
  run(st)
end
mep.language_ui_eval_handlers.perl = mep.perl_ui_eval

-- gh: the POD of the name under the cursor (Pkg::Class, Pkg::sub, sub, a builtin).
function mep.perl_ui_help_at_cursor()
  local st = state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then return false end
  -- `$df->select` gives `select` (`-` and `>` stop it); `Datamunge::DataFrame` stays whole.
  local sym = mep.help_symbol_at_cursor('[%w_:]')
  if sym then sym = sym:gsub('^:+', ''):gsub(':+$', '') end
  if not sym or sym == '' or not sym:match('^[%a_]') then mep.notify('gh: no Perl name under the cursor', 'warn') return true end
  local from_source = mep.current_buffer() == st.src_buf
  send(st, ':doc ' .. sym .. (from_source and (' ' .. st.src_abs) or ''))
  if from_source then
    if st.help_buf then mep.reveal_buffer(st.help_buf, true) end
  elseif st.help_buf then
    mep.jump_to_buffer(st.help_buf)
  end
  return true
end
mep.help_register_provider('perl', mep.perl_ui_help_at_cursor)

-- :MepPerlRunOnSave toggles re-running the file whenever a Perl file of its
-- directory is saved (mep.opt.perl_ui_run_on_save sets the default).
function mep.perl_ui_toggle_run_on_save()
  local st = state[mep.current_tab_id()]
  if not st then mep.notify('No Perl language UI in this tab', 'warn') return end
  st.run_on_save = not st.run_on_save
  mep.notify('Perl: re-run on save ' .. (st.run_on_save and 'on' or 'off'))
end
mep.command('MepPerlRunOnSave', mep.perl_ui_toggle_run_on_save)

mep.command('MepPerlRestart', function()
  if not state[mep.current_tab_id()] then return end
  mep.language_ui_toggle(); mep.language_ui_toggle()
end)

-- This tab's session as the panels see it (nil when no Perl mode is open).
function mep.perl_ui_info()
  local st = state[mep.current_tab_id()]
  if not st then return nil end
  return {directory = st.dir, console_buf = st.console_buf, argv = st.argv, run_on_save = st.run_on_save,
    members = st.members_text, history = st.history_text, help = st.help_text}
end

-- A save of a Perl file (.pl .pm .t) in the source's directory: the Members tab refreshed,
-- and the program re-run when run-on-save is on.
local function on_save(st)
  local f = mep.filename and mep.filename() or ''
  local abs = f ~= '' and mep_lsp_abspath(f) or ''
  local ext = abs:lower():match('%.(%w+)$')
  if not (ext == 'pl' or ext == 'pm' or ext == 't') or (abs:match('^(.*)/[^/]*$') or '.') ~= st.src_dir then return end
  send(st, ':members')
  if st.run_on_save then send(st, ':run ' .. st.src_abs) end
end

-- Poll loop: re-reads the panel files on a timer, only while a Perl mode is
-- open on the active tab; also notices saves.
function mep.perl_ui_poll(st)
  st = st or state[mep.current_tab_id()]
  if not st then return end
  if mep.buffer_save_epoch then
    local epoch = mep.buffer_save_epoch()
    if epoch ~= st.save_epoch then
      st.save_epoch = epoch
      on_save(st)
    end
  end
  local changed, help_changed = false, false
  for _, key in ipairs({'members', 'history', 'help'}) do
    local text = mep.language_ui_read_file(st.paths[key])
    if text and text ~= st[key .. '_text'] then
      st[key .. '_text'] = text
      changed = true
      if key == 'help' then help_changed = true end
      if key == 'members' then st.member_names = member_names(text) end
    end
  end
  if changed then render_all() end
  if help_changed and st.help_buf then mep.reveal_buffer(st.help_buf, true) end
end
do
  local last_poll = 0
  mep.on_frame(function()
    local st = state[mep.current_tab_id()]
    if not st then return end
    local now = mep.now()
    if now - last_poll < mep.opt.language_ui_poll_interval then return end
    last_poll = now
    mep.perl_ui_poll(st)
  end)
end
)MEPLUA";
    return chunk.c_str();
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
