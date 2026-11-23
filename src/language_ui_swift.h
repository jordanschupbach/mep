// Swift language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .swift
// buffer), kBuiltinLanguageUi's Swift consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in language_ui_vb.h's
// shape. Included by main.cpp only; BuiltinLanguageUiSwift() is the Lua chunk
// (help/swift-mode.org is the user's page).
//
// The console is run output plus docs: a Python program (console_source
// below, written into the session directory and started as
// `python3 mep_swift_console.py ...`; mep.opt.swift_ui_cmd replaces the python3)
// that runs the file and shows its DocC doc:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; datamunge's examples
//     carry `// CMD: just TARGET=x run-swift`) typed in mep's directory, else
//     `swift FILE` (mep.opt.swift_ui_swift) in the file's directory.
//     :MepSwiftRunOnSave (mep.opt.swift_ui_run_on_save) re-runs it on every save
//     of a .swift file in its directory. Other typed lines run as shell
//     commands in the file's directory (swift build, swift test).
//   - :build: `swift build` in the file's package (the nearest
//     Package.swift), else the lone file compiled with swiftc into the
//     session directory.
//   - Help: :doc NAME (gh) -- `mep-swift-lsp --doc`, which renders the DocC doc
//     (`///` and `/** */` comments) of the file, the workspace's .swift
//     files and MEP_SWIFT_PATH as Markdown.
//   - Members: the file's declarations (`mep-swift-lsp --outline`), indented
//     by nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
#pragma once
#include <string>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverlength-strings"
#endif

inline const char* BuiltinLanguageUiSwift() {
    static const std::string chunk = std::string(R"MEPLUA(
mep.opt = mep.opt or {}
mep.opt.swift_ui_cmd = mep.opt.swift_ui_cmd or {'python3'}
-- Re-run the file whenever a .swift file of its directory is saved (:MepSwiftRunOnSave toggles it).
mep.opt.swift_ui_run_on_save = mep.opt.swift_ui_run_on_save or false
mep.opt.swift_ui_info_share = mep.opt.swift_ui_info_share or 0.34
mep.opt.swift_ui_bottom_share = mep.opt.swift_ui_bottom_share or 0.4
mep.opt.swift_ui_bottom_info_share = mep.opt.swift_ui_bottom_info_share or 0.5
mep.language_ui_extensions.swift = mep.language_ui_extensions.swift or 'swift'
-- The interpreter `:run` uses when the file has no CMD: header.
mep.opt.swift_ui_swift = mep.opt.swift_ui_swift or 'swift'

-- The console (see the header comment), written into each session directory.
local console_source = [===[
)MEPLUA") + R"MEPPY(#!/usr/bin/env python3
# mep's Swift console: run output plus docs. :run runs a file (its `CMD:`
# header, else `swift FILE`), :doc NAME writes the DocC doc of NAME to the Help
# tab (mep-swift-lsp --doc), :members lists the file's declarations for the
# Members tab. Any other line runs as a shell command in the file's
# directory (swift build, swift test). The panels are files in the
# session directory that mep's Swift UI mode re-reads (language_ui_swift.h).
import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys

HELP = """Swift console -- run output and docs.
  :run FILE         run the file's CMD: header, else `swift FILE`
  :build [FILE]     `swift build` in the file's package (the nearest Package.swift), else swiftc FILE
  :doc NAME [FILE]  the DocC doc of NAME in the Help tab (Type, Type.member, function)
  :members [FILE]   the file's declarations in the Members tab
  :cd DIR           the directory commands run in (the source file's by default)
  :help             this list
  :quit             leave
  anything else     a shell command, run in that directory (swift build, swift test)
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
        self.swift = args.swift or 'swift'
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
        """The file's CMD: header (typed as the Run button would, in mep's directory), else `swift FILE`."""
        self.record(':run %s' % path)
        cmd = find_cmd_header(read_text(path).split('\n'))
        if cmd:
            self.shell(cmd, os.getcwd())
            return
        words = self.swift.split()
        if not words or not shutil.which(words[0]):
            print('%s is not on PATH: cannot run %s' % (self.swift, os.path.basename(path)))
            return
        self.shell(self.swift + ' ' + shlex.quote(os.path.abspath(path)), os.path.dirname(os.path.abspath(path)))

    def build(self, path):
        """`swift build` in the package around the file, else `swiftc FILE -o <session>/NAME`."""
        path = os.path.abspath(path)
        self.record(':build %s' % path)
        d = os.path.dirname(path)
        while True:
            if os.path.exists(os.path.join(d, 'Package.swift')):
                self.shell('swift build', d)
                return
            parent = os.path.dirname(d)
            if parent == d:
                break
            d = parent
        out = os.path.join(self.dir, os.path.splitext(os.path.basename(path))[0] or 'main')
        self.shell('swiftc %s -o %s' % (shlex.quote(path), shlex.quote(out)), os.path.dirname(path))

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
            text = ('%s: no documentation found -- no declaration of it in this file, '
                    'the workspace\'s .swift files or MEP_SWIFT_PATH.\n' % name)
        self.write_file('help.txt', text + ('\n' if not text.endswith('\n') else ''))
        print('# %s: in the Help tab' % name)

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
    ap.add_argument('--swift', default='swift')
    args = ap.parse_args()
    c = Console(args)
    for n in ('help.txt', 'members.txt', 'history.txt'):
        c.write_file(n, '')
    try:
        import readline  # noqa: F401  line editing and history at the prompt
    except ImportError:
        pass
    ver = '%s not found on PATH' % c.swift
    words = c.swift.split()
    exe = shutil.which(words[0]) if words else None
    if exe:
        try:
            p = subprocess.run([exe, '--version'], capture_output=True, text=True, timeout=60)
            first = p.stdout.strip().split('\n')[0] if p.stdout.strip() else ''
            ver = ' '.join(first.split()[:3]) if first else ver
        except (OSError, subprocess.TimeoutExpired):
            pass
    print('%s -- mep Swift console: <leader>rr runs the file, gh / :doc NAME shows its DocC doc, '
          ':help lists commands; other lines run as shell commands.' % ver)
    c.members()
    sys.stdout.flush()
    interactive = sys.stdin.isatty()
    while True:
        try:
            line = input('swift> ' if interactive else '')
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
                elif cmd == 'build':
                    c.build(rest or c.src)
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
    mep.notify('Swift console exited; :MepSwiftRestart starts a fresh one', 'warn')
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
            -- The doc of the declaration on that line: Type.member reads best, so pass the
            -- enclosing class's name along when there is one.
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
    '(gh over a name, or :doc NAME in the console: the DocC doc of this file, the workspace and MEP_SWIFT_PATH)')
end

-- line -> Type.member for the Members tab's clicks (from the outline's depth column).
local function member_names(text)
  local names, stack = {}, {}
  for line in (text or ''):gmatch('[^\n]+') do
    local depth, kind, name, lnum = line:match('^(%d+)\t([^\t]*)\t([^\t]*)\t(%d+)\t')
    if depth then
      depth = tonumber(depth)
      for i = #stack, depth + 1, -1 do stack[i] = nil end
      local parent = stack[depth]
      stack[depth + 1] = name
      names[tonumber(lnum)] = (parent and kind ~= 'namespace') and (parent .. '.' .. name) or name
    end
  end
  return names
end

-- Saves the source and runs it: its CMD: header, else `swift FILE`.
local function run(st)
  mep.cmd('write')
  st.save_epoch = mep.buffer_save_epoch and mep.buffer_save_epoch() or st.save_epoch
  send(st, ':run ' .. st.src_abs)
end

function mep.swift_ui_open()
  local fname = mep.filename()
  local src_abs = mep_lsp_abspath(fname)
  local dir = mep.language_ui_session_dir('swiftui')
  local paths = {members = dir .. '/members.txt', history = dir .. '/history.txt', help = dir .. '/help.txt'}
  for _, p in pairs(paths) do mep.language_ui_write_file(p, '') end
  local script = dir .. '/mep_swift_console.py'
  mep.language_ui_write_file(script, console_source)
  local src_dir = src_abs:match('^(.*)/[^/]*$') or '.'
  local argv = mep.language_ui_cmd(mep.opt.swift_ui_cmd)
  for _, a in ipairs({script, '--dir', dir, '--src-dir', src_dir, '--src', src_abs,
      '--lsp', mep.bundled_tool and mep.bundled_tool('mep-swift-lsp') or 'mep-swift-lsp',
      '--swift', tostring(mep.opt.swift_ui_swift or 'swift')}) do
    argv[#argv + 1] = a
  end
  local src_buf = mep.current_buffer()
  local layout = mep.language_ui_layout({
    info_share = mep.opt.swift_ui_info_share, bottom_share = mep.opt.swift_ui_bottom_share,
    bottom_info_share = mep.opt.swift_ui_bottom_info_share,
    console = function() mep.terminal_here_argv(argv, 'swift') end,
  })
  local tid = mep.current_tab_id()
  ensure_sidebars()
  local st = {
    paths = paths, dir = dir, console_buf = layout.console_buf, editor_pane = layout.editor_pane,
    src_buf = src_buf, src_abs = src_abs, src_dir = src_dir, argv = argv,
    run_on_save = mep.opt.swift_ui_run_on_save == true,
    save_epoch = mep.buffer_save_epoch and mep.buffer_save_epoch() or 0,
    members_text = '', history_text = '', help_text = '', member_names = {},
  }
  state[tid] = st
  render_all()
  mep.language_ui_open_tabs(layout.top_pane, {sidebars.members, sidebars.history})
  local help_bufs = mep.language_ui_open_tabs(layout.bottom_pane, {sidebars.help})
  st.help_buf = help_bufs[sidebars.help]
  mep.pane_focus(layout.editor_pane)
  mep.notify('Swift language UI: run output below; Members/History top-right, Help bottom-right; <leader>rr runs the file, gh shows its DocC doc'
    .. (st.run_on_save and '; re-runs on save' or ''))
  return {
    run_source = function() run(st) end,
    prefer_session_run = true,
    close = function()
      state[tid] = nil
      mep.language_ui_teardown(layout)
      mep.notify('Swift language UI mode closed')
    end,
  }
end
mep.language_ui_modes.swift = {open = mep.swift_ui_open}

-- <leader>re: runs the file too (the Swift REPL knows nothing of the script's context).
function mep.swift_ui_eval()
  local st = state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then
    mep.notify('No Swift console in this tab -- <leader>uu opens one', 'warn')
    return
  end
  run(st)
end
mep.language_ui_eval_handlers.swift = mep.swift_ui_eval

-- gh: the DocC doc of the name under the cursor (Type, Type.member, member).
function mep.swift_ui_help_at_cursor()
  local st = state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then return false end
  -- `DataFrame.select` stays whole; so does `df.select` (--doc resolves the member through df's type when it can).
  local sym = mep.help_symbol_at_cursor('[%w_.]')
  if sym then sym = sym:gsub('^[.]+', ''):gsub('[.]+$', '') end
  if not sym or sym == '' or not sym:match('^[%a_]') then mep.notify('gh: no Swift name under the cursor', 'warn') return true end
  local from_source = mep.current_buffer() == st.src_buf
  send(st, ':doc ' .. sym .. (from_source and (' ' .. st.src_abs) or ''))
  if from_source then
    if st.help_buf then mep.reveal_buffer(st.help_buf, true) end
  elseif st.help_buf then
    mep.jump_to_buffer(st.help_buf)
  end
  return true
end
mep.help_register_provider('swift', mep.swift_ui_help_at_cursor)

-- :MepSwiftRunOnSave toggles re-running the file whenever a .swift file of its
-- directory is saved (mep.opt.swift_ui_run_on_save sets the default).
function mep.swift_ui_toggle_run_on_save()
  local st = state[mep.current_tab_id()]
  if not st then mep.notify('No Swift language UI in this tab', 'warn') return end
  st.run_on_save = not st.run_on_save
  mep.notify('Swift: re-run on save ' .. (st.run_on_save and 'on' or 'off'))
end
mep.command('MepSwiftRunOnSave', mep.swift_ui_toggle_run_on_save)

mep.command('MepSwiftRestart', function()
  if not state[mep.current_tab_id()] then return end
  mep.language_ui_toggle(); mep.language_ui_toggle()
end)

-- This tab's session as the panels see it (nil when no Swift mode is open).
function mep.swift_ui_info()
  local st = state[mep.current_tab_id()]
  if not st then return nil end
  return {directory = st.dir, console_buf = st.console_buf, argv = st.argv, run_on_save = st.run_on_save,
    members = st.members_text, history = st.history_text, help = st.help_text}
end

-- A save of a .swift file in the source's directory: the Members tab refreshed,
-- and the program re-run when run-on-save is on.
local function on_save(st)
  local f = mep.filename and mep.filename() or ''
  local abs = f ~= '' and mep_lsp_abspath(f) or ''
  if not abs:lower():match('%.swift$') or (abs:match('^(.*)/[^/]*$') or '.') ~= st.src_dir then return end
  send(st, ':members')
  if st.run_on_save then send(st, ':run ' .. st.src_abs) end
end

-- Poll loop: re-reads the panel files on a timer, only while a Swift mode is
-- open on the active tab; also notices saves.
function mep.swift_ui_poll(st)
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
    mep.swift_ui_poll(st)
  end)
end
)MEPLUA";
    return chunk.c_str();
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
