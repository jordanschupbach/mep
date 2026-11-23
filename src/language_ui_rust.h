// Rust language UI mode (<leader>uu / <leader>lu / :MepLanguageUi in a .rs
// buffer), kBuiltinLanguageUi's Rust consumer, built on
// kBuiltinLanguageUiCommon (mep.language_ui_layout) in the Visual Basic
// mode's shape. Included by main.cpp only; BuiltinLanguageUiRust() is the
// Lua chunk (help/rust-mode.org is the user's page).
//
// Rust has no REPL, so the console is cargo output plus docs: a Python
// program (console_source below, written into the session directory and
// started as `python3 mep_rust_console.py ...`; mep.opt.rust_ui_cmd replaces
// the python3) that runs, builds and tests the file and shows its /// docs:
//   - :run (<leader>rr, the Run button, <leader>re): the file's `CMD:`
//     header (main.cpp's mep_run_button_cmd_override; `// CMD: just
//     TARGET=lm_ex run-rust`) typed in mep's directory, else `cargo run`
//     in the nearest Cargo package (`--example NAME` for an example,
//     `--bin NAME` for src/bin/NAME.rs; `mep-rust-lsp --cargo-command`),
//     else rustc on the lone file. :build is `cargo build`, :test `cargo
//     test`. :MepRustRunOnSave (mep.opt.rust_ui_run_on_save) re-runs it on
//     every save of a .rs file of its package. Other typed lines run as
//     shell commands in the file's directory (cargo clippy, cargo doc).
//   - Help: :doc NAME (gh) -- `mep-rust-lsp --doc`, the /// docs of the
//     file, its Cargo workspace (members and path dependencies),
//     MEP_RUST_PATH and std, as Markdown; gh resolves the name on its line
//     (`df.select` is DataFrame::select when df is a DataFrame).
//   - Members: the file's items (`mep-rust-lsp --outline`), indented by
//     nesting; clicking one shows its doc.
//   - History: runs and commands; clicking one runs it again.
// Without the mode, the Run button still runs `cargo run` for a .rs file of
// a Cargo package (mep.rust_cargo_command below, from main.cpp's
// mep.run_button_run) unless Setup gave .rs a command of its own.
#pragma once
#include <string>

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverlength-strings"
#endif

inline const char* BuiltinLanguageUiRust() {
    static const std::string chunk = std::string(R"MEPLUA(
mep.opt = mep.opt or {}
mep.opt.rust_ui_cmd = mep.opt.rust_ui_cmd or {'python3'}
-- Re-run the file whenever a .rs file of its package is saved (:MepRustRunOnSave toggles it).
mep.opt.rust_ui_run_on_save = mep.opt.rust_ui_run_on_save or false
mep.opt.rust_ui_info_share = mep.opt.rust_ui_info_share or 0.34
mep.opt.rust_ui_bottom_share = mep.opt.rust_ui_bottom_share or 0.4
mep.opt.rust_ui_bottom_info_share = mep.opt.rust_ui_bottom_info_share or 0.5
mep.language_ui_extensions.rs = mep.language_ui_extensions.rs or 'rust'

local function rust_lsp_tool()
  return (mep.bundled_tool and mep.bundled_tool('mep-rust-lsp')) or 'mep-rust-lsp'
end

local function shell_quote(s) return "'" .. tostring(s):gsub("'", "'\\''") .. "'" end

-- The cargo line that runs (verb 'run'), builds or tests FILE -- `cd 'PKG' && cargo run
-- --example NAME` -- or nil when no Cargo.toml is above it (mep-rust-lsp --cargo-command).
function mep.rust_cargo_command(file, verb)
  if not file or file == '' then return nil end
  local cmd = shell_quote(rust_lsp_tool()) .. ' --cargo-command --verb ' .. shell_quote(verb or 'run') .. ' '
    .. shell_quote(mep_lsp_abspath(file)) .. ' 2>/dev/null'
  -- mep's Lua is built without io.popen ("'popen' not supported"), so the
  -- capture goes through mep.org_shell_expand's synchronous `$(...)` then;
  -- an error here used to abort the whole Run of a .rs file.
  local out
  local ok, p = pcall(io.popen, cmd)
  if ok and p then
    out = p:read('*a') or ''
    p:close()
  elseif mep.org_shell_expand then
    out = mep.org_shell_expand('$(' .. cmd .. ')') or ''
  else
    return nil
  end
  out = out:gsub('%s+$', '')
  if out == '' then return nil end
  return out
end

-- The console (see the header comment), written into each session directory.
local console_source = [===[
)MEPLUA") + R"MEPPY(#!/usr/bin/env python3
# mep's Rust console: Rust has no REPL, so this is cargo output plus docs.
# :run runs a file (its `CMD:` header, else `cargo run` in its Cargo package,
# with --example/--bin as the file's place asks, else rustc on the lone
# file), :build and :test build and test it, :doc NAME writes the /// docs of
# NAME to the Help tab (mep-rust-lsp --doc), :members lists the file's items
# for the Members tab. Any other line runs as a shell command in the file's
# directory (cargo clippy, cargo doc). The panels are files in the session
# directory that mep's Rust UI mode re-reads (language_ui_rust.h).
import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys

HELP = '''Rust console -- cargo output and docs (Rust has no REPL).
  :run FILE               the file's CMD: header, else `cargo run` (--example NAME / --bin NAME), else rustc
  :build FILE             `cargo build` of the same target
  :test FILE              `cargo test` (`--test NAME` for a file in tests/)
  :doc NAME [FILE [LINE]] the /// docs of NAME in the Help tab (Type, Type::method, path::to::item, std items);
                          with FILE and LINE, NAME as it is used on that line (`df.select`)
  :members [FILE]         the file's items in the Members tab
  :cd DIR                 the directory commands run in (the source file's by default)
  :quit                   leave
  anything else           a shell command, run in that directory (cargo clippy, cargo doc --open)
'''


def esc(s):
    return s.replace('\\', '\\\\').replace('\n', '\\n').replace('\t', '\\t').replace('\r', '\\r')


class Console:
    def __init__(self, args):
        self.args = args
        self.dir = os.path.abspath(args.dir)
        self.cwd = os.path.abspath(args.src_dir or os.getcwd())
        self.src = os.path.abspath(args.src) if args.src else ''
        self.lsp = args.lsp
        self.history = []
        self.cargo = shutil.which('cargo')
        self.rustc = shutil.which('rustc')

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

    def cargo_command(self, path, verb):
        """`cd 'PKG' && cargo VERB [--example N | --bin N | --test N]`, or None without a Cargo.toml."""
        if not self.lsp:
            return None
        try:
            p = subprocess.run([self.lsp, '--cargo-command', '--verb', verb, path], capture_output=True, text=True,
                               timeout=60)
        except (OSError, subprocess.TimeoutExpired) as e:
            print('mep-rust-lsp --cargo-command failed: %s' % e)
            return None
        if p.returncode != 0:
            return None
        return p.stdout.strip() or None

    def run(self, path, verb='run'):
        """The file's CMD: header (typed as the Run button would, in mep's directory), else
        cargo in the file's package, else rustc on the file alone."""
        path = os.path.abspath(path)
        self.record(':%s %s' % (verb, path))
        cmd = find_cmd_header(read_text(path).split('\n')) if verb == 'run' else None
        if cmd:
            self.shell(cmd, os.getcwd())
            return
        cargo = self.cargo_command(path, verb)
        if cargo:
            if not self.cargo:
                print('cargo is not on PATH: cannot %s %s' % (verb, os.path.basename(path)))
                return
            self.shell(cargo, os.path.dirname(path))
            return
        # A lone .rs file: rustc builds it into the session directory.
        if not self.rustc:
            print('rustc is not on PATH (and no Cargo.toml above %s)' % os.path.basename(path))
            return
        name = os.path.splitext(os.path.basename(path))[0] or 'main'
        exe = os.path.join(self.dir, name + ('_test' if verb == 'test' else ''))
        build = 'rustc --edition 2021 %s%s -o %s' % ('--test ' if verb == 'test' else '', shlex.quote(path),
                                                     shlex.quote(exe))
        self.shell(build if verb == 'build' else build + ' && ' + shlex.quote(exe), os.path.dirname(path))

    # -- docs ----------------------------------------------------------------------
    def doc(self, name, file=None, line=None):
        name = name.strip().strip('&*!').rstrip('(').rstrip('.:')
        file = file or self.src or None
        text = None
        if self.lsp:
            argv = [self.lsp, '--doc', name]
            if file:
                argv += ['--file', file]  # its Cargo workspace is indexed
                if line:
                    argv += ['--line', str(line)]
            else:
                argv += ['--dir', self.cwd]
            try:
                p = subprocess.run(argv, capture_output=True, text=True, timeout=60)
                if p.returncode == 0 and p.stdout.strip():
                    text = p.stdout.strip()
            except (OSError, subprocess.TimeoutExpired):
                pass
        if text is None:
            text = ('%s: no documentation found -- no item of that name in this file, its Cargo workspace, '
                    'MEP_RUST_PATH or std.\n' % name)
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
        print('# %s: %d items in the Members tab' % (os.path.basename(file), len(rows)))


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
    args = ap.parse_args()
    c = Console(args)
    for n in ('help.txt', 'members.txt', 'history.txt'):
        c.write_file(n, '')
    try:
        import readline  # noqa: F401  line editing and history at the prompt
    except ImportError:
        pass
    ver = 'rustc not found on PATH'
    if c.rustc:
        try:
            p = subprocess.run([c.rustc, '--version'], capture_output=True, text=True, timeout=60)
            ver = p.stdout.strip() or ver
        except (OSError, subprocess.TimeoutExpired):
            pass
    if not c.cargo:
        ver += ' (cargo not found on PATH)'
    print('%s -- mep Rust console: <leader>rr runs the file (cargo run), :build / :test, gh / :doc NAME shows '
          'its docs, :help lists commands; other lines run as shell commands.' % ver)
    c.members()
    sys.stdout.flush()
    interactive = sys.stdin.isatty()
    while True:
        try:
            line = input('rs> ' if interactive else '')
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
                elif cmd in ('run', 'build', 'test'):
                    c.run(rest or c.src, cmd)
                elif cmd == 'doc':
                    parts = rest.split()
                    if not parts:
                        print('usage: :doc NAME [FILE [LINE]]')
                    else:
                        c.doc(parts[0], parts[1] if len(parts) > 1 else None,
                              parts[2] if len(parts) > 2 and parts[2].isdigit() else None)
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
    mep.notify('Rust console exited; :MepRustRestart starts a fresh one', 'warn')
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
        rows[#rows + 1] = {id = 'm' .. lnum .. name, text = string.rep('  ', tonumber(depth)) .. sig,
          tooltip = (summary ~= '' and summary .. '  ' or '') .. '(' .. kind .. ', line ' .. lnum .. ')',
          on_click = function()
            -- The doc of the item on that line: Type::method, with the line so the
            -- file's own item is the one shown.
            show_help(st, ':doc ' .. (st.member_names[tonumber(lnum)] or name) .. ' ' .. st.src_abs .. ' ' .. lnum)
          end}
      end
    end
  end
  if #rows == 0 then rows[1] = {id = 'empty', text = file and '(no items)' or '(the file\'s items appear here)'} end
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
    '(gh over a name, or :doc NAME in the console: the /// docs of this file, its Cargo workspace, MEP_RUST_PATH and std)')
end

-- line -> Type::member for the Members tab's clicks (from the outline's depth column; an
-- impl row's name is its type, a mod's its name).
local function member_names(text)
  local names, stack = {}, {}
  for line in (text or ''):gmatch('[^\n]+') do
    local depth, _, name, lnum = line:match('^(%d+)\t([^\t]*)\t([^\t]*)\t(%d+)\t')
    if depth then
      depth = tonumber(depth)
      for i = #stack, depth + 1, -1 do stack[i] = nil end
      local parent = stack[depth]
      stack[depth + 1] = name
      names[tonumber(lnum)] = parent and (parent .. '::' .. name) or name
    end
  end
  return names
end

-- The directory of the Cargo.toml nearest above `dir`, or nil.
local function package_dir(dir)
  local d = dir
  while d and d ~= '' do
    local f = io.open(d .. '/Cargo.toml', 'r')
    if f then f:close() return d end
    local parent = d:match('^(.*)/[^/]*$')
    if not parent or parent == d then break end
    d = parent
  end
  return nil
end

-- Saves the source and runs it: its CMD: header, else cargo run.
local function run(st)
  mep.cmd('write')
  st.save_epoch = mep.buffer_save_epoch and mep.buffer_save_epoch() or st.save_epoch
  send(st, ':run ' .. st.src_abs)
end

function mep.rust_ui_open()
  local fname = mep.filename()
  local src_abs = mep_lsp_abspath(fname)
  local dir = mep.language_ui_session_dir('rustui')
  local paths = {members = dir .. '/members.txt', history = dir .. '/history.txt', help = dir .. '/help.txt'}
  for _, p in pairs(paths) do mep.language_ui_write_file(p, '') end
  local script = dir .. '/mep_rust_console.py'
  mep.language_ui_write_file(script, console_source)
  local src_dir = src_abs:match('^(.*)/[^/]*$') or '.'
  local argv = mep.language_ui_cmd(mep.opt.rust_ui_cmd)
  for _, a in ipairs({script, '--dir', dir, '--src-dir', src_dir, '--src', src_abs, '--lsp', rust_lsp_tool()}) do
    argv[#argv + 1] = a
  end
  local src_buf = mep.current_buffer()
  local layout = mep.language_ui_layout({
    info_share = mep.opt.rust_ui_info_share, bottom_share = mep.opt.rust_ui_bottom_share,
    bottom_info_share = mep.opt.rust_ui_bottom_info_share,
    console = function() mep.terminal_here_argv(argv, 'rust') end,
  })
  local tid = mep.current_tab_id()
  ensure_sidebars()
  local st = {
    paths = paths, dir = dir, console_buf = layout.console_buf, editor_pane = layout.editor_pane,
    src_buf = src_buf, src_abs = src_abs, src_dir = src_dir, pkg_dir = package_dir(src_dir) or src_dir,
    argv = argv, run_on_save = mep.opt.rust_ui_run_on_save == true,
    save_epoch = mep.buffer_save_epoch and mep.buffer_save_epoch() or 0,
    members_text = '', history_text = '', help_text = '', member_names = {},
  }
  state[tid] = st
  render_all()
  mep.language_ui_open_tabs(layout.top_pane, {sidebars.members, sidebars.history})
  local help_bufs = mep.language_ui_open_tabs(layout.bottom_pane, {sidebars.help})
  st.help_buf = help_bufs[sidebars.help]
  mep.pane_focus(layout.editor_pane)
  mep.notify('Rust language UI: cargo output below (Rust has no REPL); Members/History top-right, Help bottom-right; <leader>rr runs the file, gh shows its docs'
    .. (st.run_on_save and '; re-runs on save' or ''))
  return {
    run_source = function() run(st) end,
    prefer_session_run = true,
    close = function()
      state[tid] = nil
      mep.language_ui_teardown(layout)
      mep.notify('Rust language UI mode closed')
    end,
  }
end
mep.language_ui_modes.rust = {open = mep.rust_ui_open}

-- <leader>re: Rust has no REPL, so it runs the file too.
function mep.rust_ui_eval()
  local st = state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then
    mep.notify('No Rust console in this tab -- <leader>uu opens one', 'warn')
    return
  end
  run(st)
end
mep.language_ui_eval_handlers.rust = mep.rust_ui_eval

-- gh: the docs of the name under the cursor (Type, Type::method, path::item, recv.method),
-- resolved as it is used on the cursor's line when gh is pressed in the source.
function mep.rust_ui_help_at_cursor()
  local st = state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then return false end
  local from_source = mep.current_buffer() == st.src_buf
  if not from_source and mep.language_for_buffer and mep.language_for_buffer() ~= 'rust'
      and mep.current_buffer() ~= st.help_buf then
    return false
  end
  local sym = mep.help_symbol_at_cursor('[%w_:%.]')
  if sym then sym = sym:gsub('^[%.:]+', ''):gsub('[%.:]+$', '') end
  if not sym or sym == '' or not sym:match('^[%a_]') then mep.notify('gh: no Rust name under the cursor', 'warn') return true end
  local where = ''
  if from_source then
    local line = mep.cursor and select(1, mep.cursor())
    where = ' ' .. st.src_abs .. (type(line) == 'number' and (' ' .. line) or '')
  end
  send(st, ':doc ' .. sym .. where)
  if from_source then
    if st.help_buf then mep.reveal_buffer(st.help_buf, true) end
  elseif st.help_buf then
    mep.jump_to_buffer(st.help_buf)
  end
  return true
end
mep.help_register_provider('rust', mep.rust_ui_help_at_cursor)

-- :MepRustRunOnSave toggles re-running the file whenever a .rs file of its
-- package is saved (mep.opt.rust_ui_run_on_save sets the default).
function mep.rust_ui_toggle_run_on_save()
  local st = state[mep.current_tab_id()]
  if not st then mep.notify('No Rust language UI in this tab', 'warn') return end
  st.run_on_save = not st.run_on_save
  mep.notify('Rust: re-run on save ' .. (st.run_on_save and 'on' or 'off'))
end
mep.command('MepRustRunOnSave', mep.rust_ui_toggle_run_on_save)

mep.command('MepRustRestart', function()
  if not state[mep.current_tab_id()] then return end
  mep.language_ui_toggle(); mep.language_ui_toggle()
end)

-- This tab's session as the panels see it (nil when no Rust mode is open).
function mep.rust_ui_info()
  local st = state[mep.current_tab_id()]
  if not st then return nil end
  return {directory = st.dir, console_buf = st.console_buf, argv = st.argv, run_on_save = st.run_on_save,
    package = st.pkg_dir, members = st.members_text, history = st.history_text, help = st.help_text}
end

-- A save of a .rs file of the source's package: the Members tab refreshed (when
-- it is the source), and the program re-run when run-on-save is on.
local function on_save(st)
  local f = mep.filename and mep.filename() or ''
  local abs = f ~= '' and mep_lsp_abspath(f) or ''
  if not abs:match('%.rs$') then return end
  local root = st.pkg_dir .. '/'
  if abs ~= st.src_abs and abs:sub(1, #root) ~= root then return end
  if abs == st.src_abs then send(st, ':members') end
  if st.run_on_save then send(st, ':run ' .. st.src_abs) end
end

-- Poll loop: re-reads the panel files on a timer, only while a Rust mode is
-- open on the active tab; also notices saves.
function mep.rust_ui_poll(st)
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
    mep.rust_ui_poll(st)
  end)
end
)MEPLUA";
    return chunk.c_str();
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
