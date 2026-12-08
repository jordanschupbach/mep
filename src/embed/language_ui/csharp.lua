mep.opt = mep.opt or {}
mep.opt.csharp_ui_rlwrap = mep.opt.csharp_ui_rlwrap ~= false
mep.opt.csharp_ui_info_share = mep.opt.csharp_ui_info_share or 0.3
mep.opt.csharp_ui_bottom_share = mep.opt.csharp_ui_bottom_share or 0.4
mep.opt.csharp_ui_bottom_info_share = mep.opt.csharp_ui_bottom_info_share or 0.4
for _, e in ipairs({'cs', 'csx'}) do
  mep.language_ui_extensions[e] = mep.language_ui_extensions[e] or 'csharp'
end
-- The console's launcher: builds the program above once per .NET SDK
-- version (and again whenever mep ships a different one) into the cache,
-- then runs it, under rlwrap when there is one.
local mep_csharp_ui_launcher = [==[
src=$1 proj=$2 sess=$3 use_rlwrap=$4
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 DOTNET_SKIP_FIRST_TIME_EXPERIENCE=1
if ! command -v dotnet >/dev/null 2>&1; then
  echo "mep's C# console needs the .NET SDK (dotnet) on PATH."
  exit 1
fi
ver=$(dotnet --version 2>/dev/null)
if [ -z "$ver" ]; then
  echo "mep's C# console needs a .NET SDK: 'dotnet --version' found none."
  exit 1
fi
root=${XDG_CACHE_HOME:-$HOME/.cache}/mep/csharp-ui/$ver
mkdir -p "$root/src" || exit 1
dll=$root/bin/mep-csharp-repl.dll
if [ ! -f "$dll" ] || ! cmp -s "$src" "$root/src/Program.cs" || ! cmp -s "$proj" "$root/src/mep-csharp-repl.csproj"; then
  echo "Building mep's C# console (once per .NET SDK version, a few seconds)..."
  rm -rf "$root/build" "$root/bin.new"
  mkdir -p "$root/build" &&
    cp "$src" "$root/build/Program.cs" && cp "$proj" "$root/build/mep-csharp-repl.csproj" &&
    dotnet build "$root/build/mep-csharp-repl.csproj" -c Release -o "$root/bin.new" -nologo -v q \
      -nodeReuse:false -p:UseSharedCompilation=false >"$root/build.log" 2>&1 &&
    rm -rf "$root/bin" && mv "$root/bin.new" "$root/bin" &&
    cp "$src" "$root/src/Program.cs" && cp "$proj" "$root/src/mep-csharp-repl.csproj" || {
    echo "Building it failed ($root/build.log):"
    tail -n 20 "$root/build.log"
    exit 1
  }
fi
if [ "$use_rlwrap" = 1 ] && command -v rlwrap >/dev/null 2>&1; then
  exec rlwrap -H "$root/history" dotnet "$dll" "$sess"
fi
exec dotnet "$dll" "$sess"
]==]
local mep_csharp_ui_state = {}
local mep_csharp_ui_sidebars = nil
local function mep_csharp_ui_ensure_sidebars()
  if mep_csharp_ui_sidebars then return end
  mep_csharp_ui_sidebars = {
    variables = mep.sidebar_create('Variables', 'right', 44),
    definitions = mep.sidebar_create('Definitions', 'right', 44),
    inspect = mep.sidebar_create('Inspect', 'right', 44),
    session = mep.sidebar_create('Session', 'right', 44),
    history = mep.sidebar_create('History', 'right', 44),
    help = mep.sidebar_create('Help', 'right', 44),
  }
end
-- values.txt: one "\1name : Type" header per variable, then its value laid
-- out one item or member per line.
local function mep_csharp_ui_value_of(st, name)
  for header, body in (st.values_text or ''):gmatch('\1([^\n]*)\n([^\1]*)') do
    if header:match('^(%S+)') == name then return header .. '\n\n' .. body end
  end
  return nil
end
local function mep_csharp_ui_send(st, text)
  mep.terminal_write(st.console_buf, text .. '\n')
end
local function mep_csharp_ui_render_variables()
  local sb = mep_csharp_ui_sidebars
  if not sb then return end
  local st = mep_csharp_ui_state[mep.current_tab_id()]
  local widgets = {}
  for line in ((st and st.vars_text) or ''):gmatch('[^\n]+') do
    local name, ty, val = line:match('^([^\t]*)\t([^\t]*)\t(.*)$')
    if name then
      widgets[#widgets + 1] = {id = name, text = string.format('%s : %s = %s', name, ty, val),
        tooltip = 'inspect ' .. name,
        on_click = function()
          st.inspect_text = mep_csharp_ui_value_of(st, name) or (name .. ': no value recorded')
          mep.language_ui_render_textbox(sb.inspect, st.inspect_text, '')
          if st.inspect_buf then mep.reveal_buffer(st.inspect_buf, true) end
        end}
    end
  end
  if #widgets == 0 then widgets[1] = {id = 'empty', text = '(no variables yet -- declare one in the console: var x = 1;)'} end
  mep.sidebar_set_sections(sb.variables, {{id = 'variables', title = '', collapsed = false, widgets = widgets}})
end
local function mep_csharp_ui_render_definitions()
  local sb = mep_csharp_ui_sidebars
  if not sb then return end
  local st = mep_csharp_ui_state[mep.current_tab_id()]
  local widgets = {}
  for line in ((st and st.defs_text) or ''):gmatch('[^\n]+') do
    local kind, name, file, lnum, input = line:match('^([^\t]*)\t([^\t]*)\t([^\t]*)\t(%d+)\t(%d+)$')
    if kind then
      local where = file ~= '' and ((file:match('[^/]+$') or file) .. ':' .. lnum) or ('[' .. input .. ']')
      -- A type's members (Point.Dist(), a constructor) sit under it.
      local head = name:match('^[^(]*') or name
      local indent = (kind == 'ctor' or (kind ~= 'using' and head:find('.', 1, true))) and '  ' or ''
      widgets[#widgets + 1] = {id = 'd' .. #widgets, text = string.format('%s%s %s  %s', indent, kind, name, where),
        tooltip = file ~= '' and ('go to ' .. file .. ':' .. lnum) or 'its source, in the Help tab',
        on_click = function()
          if file ~= '' and mep.fs_exists and mep.fs_exists(file) and mep.pane_focus(st.editor_pane) then
            mep.open(file)
            mep.set_cursor(tonumber(lnum), 1)
          elseif kind == 'using' then
            mep_csharp_ui_send(st, ':help ' .. name)
          else
            local short = name:match('^([%w_%.]+)') or name
            mep_csharp_ui_send(st, ':help ' .. short)
          end
        end}
    end
  end
  if #widgets == 0 then widgets[1] = {id = 'empty', text = '(nothing defined in this session yet -- a class, record, method or using)'} end
  mep.sidebar_set_sections(sb.definitions, {{id = 'definitions', title = '', collapsed = false, widgets = widgets}})
end
local function mep_csharp_ui_render_history()
  local sb = mep_csharp_ui_sidebars
  if not sb then return end
  local st = mep_csharp_ui_state[mep.current_tab_id()]
  local widgets = {}
  for i = (st and #st.history or 0), 1, -1 do
    local code = st.history[i]
    widgets[#widgets + 1] = {id = 'h' .. i, text = code, wrap = true, wrap_indent = 0,
      on_click = function() mep_csharp_ui_send(st, code) end}
  end
  if #widgets == 0 then widgets[1] = {id = 'empty', text = '(no history yet -- evaluate something in the console)'} end
  mep.sidebar_set_sections(sb.history, {{id = 'history', title = '', collapsed = false, widgets = widgets}})
end
local function mep_csharp_ui_render_all()
  local sb = mep_csharp_ui_sidebars
  if not sb then return end
  local st = mep_csharp_ui_state[mep.current_tab_id()]
  mep_csharp_ui_render_variables()
  mep_csharp_ui_render_definitions()
  mep_csharp_ui_render_history()
  mep.language_ui_render_textbox(sb.inspect, st and st.inspect_text, '(nothing inspected yet -- click a Variables row)')
  mep.language_ui_render_textbox(sb.session, st and st.session_text, '(nothing kept yet: every input that compiles and runs is kept here, as one submission)')
  mep.language_ui_render_textbox(sb.help, st and st.help_text, '(no help viewed yet -- gh over a name, or :help string.Split in the console)')
end
-- <leader>re: the console finds the top-level statement or member around
-- the cursor itself, with Roslyn's parser, in a copy of the buffer.
function mep.csharp_ui_eval_block()
  local st = mep_csharp_ui_state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then
    mep.notify('No C# console in this tab -- <leader>uu opens one', 'warn')
    return
  end
  local n = mep.line_count()
  local lines = {}
  for i = 1, n do lines[i] = mep.get_line(i) or '' end
  mep.language_ui_write_file(st.eval_path, table.concat(lines, '\n') .. '\n')
  local row = mep.cursor()
  local fname = mep.filename()
  local src = (fname and fname ~= '') and mep_lsp_abspath(fname) or nil
  mep_csharp_ui_send(st, ':evalat ' .. st.eval_path .. ' ' .. row .. (src and (' ' .. src) or ''))
end
mep.language_ui_eval_handlers.csharp = mep.csharp_ui_eval_block
function mep.csharp_ui_open()
  local session_dir = mep.language_ui_session_dir('csharpui')
  local paths = {
    vars = session_dir .. '/vars.txt', values = session_dir .. '/values.txt', defs = session_dir .. '/defs.txt',
    session = session_dir .. '/session.csx', history = session_dir .. '/history.txt', help = session_dir .. '/help.txt',
  }
  for _, p in pairs(paths) do mep.language_ui_write_file(p, '') end
  local src_path = session_dir .. '/Program.cs'
  local proj_path = session_dir .. '/mep-csharp-repl.csproj'
  mep.language_ui_write_file(src_path, mep_csharp_ui_repl_source)
  mep.language_ui_write_file(proj_path, mep_csharp_ui_project)
  local argv = {'sh', '-c', mep_csharp_ui_launcher, 'mep-csharp-ui', src_path, proj_path, session_dir,
    mep.opt.csharp_ui_rlwrap and '1' or '0'}
  local layout = mep.language_ui_layout({
    info_share = mep.opt.csharp_ui_info_share, bottom_share = mep.opt.csharp_ui_bottom_share,
    bottom_info_share = mep.opt.csharp_ui_bottom_info_share,
    console = function() mep.terminal_here_argv(argv, 'csharp') end,
  })
  local tid = mep.current_tab_id()
  mep_csharp_ui_ensure_sidebars()
  local sb = mep_csharp_ui_sidebars
  local st = {
    paths = paths, console_buf = layout.console_buf, editor_pane = layout.editor_pane,
    eval_path = session_dir .. '/eval.cs',
    vars_text = '', values_text = '', defs_text = '', session_text = '', help_text = '', inspect_text = '',
    history = {}, history_raw = '', help_buf = nil, inspect_buf = nil,
  }
  mep_csharp_ui_state[tid] = st
  mep_csharp_ui_render_all()
  local bufs = mep.language_ui_open_tabs(layout.top_pane, {sb.variables, sb.definitions, sb.inspect, sb.session, sb.history})
  local help_bufs = mep.language_ui_open_tabs(layout.bottom_pane, {sb.help})
  st.help_buf = help_bufs[sb.help]
  st.inspect_buf = bufs[sb.inspect]
  mep.pane_focus(layout.editor_pane)
  mep.notify('C# language UI: console below (Roslyn submissions; state persists); Variables/Definitions/Inspect/Session/History top-right, Help bottom-right; <leader>re sends the statement or member at the cursor, <leader>rr runs the file')
  -- run_source: <leader>rr / the Run button while the mode is open -- writes
  -- the buffer, then runs it in the console (:run).
  local function run_source(fname)
    mep.cmd('write')
    mep_csharp_ui_send(st, ':run ' .. mep_lsp_abspath(fname))
  end
  return {
    run_source = run_source,
    close = function()
      mep_csharp_ui_state[tid] = nil
      mep.language_ui_teardown(layout)
      mep.notify('C# language UI mode closed')
    end,
  }
end
mep.language_ui_modes.csharp = {open = mep.csharp_ui_open}
-- gh: the documentation of the name under the cursor -- string, string.Split,
-- Console.WriteLine, or xs.Select (the variable's type from the session) --
-- from the reference pack's XML docs, or the session's own source.
function mep.csharp_ui_help_at_cursor()
  local st = mep_csharp_ui_state[mep.current_tab_id()]
  if not st or not mep.is_terminal_buffer(st.console_buf) then return false end
  local sym = mep.help_symbol_at_cursor('[%w_%.]')
  if sym then sym = sym:gsub('^[%.]+', ''):gsub('[%.]+$', '') end
  if not sym or sym == '' then mep.notify('gh: no C# name under the cursor', 'warn') return true end
  mep_csharp_ui_send(st, ':help ' .. sym)
  if st.help_buf then mep.jump_to_buffer(st.help_buf) end
  return true
end
mep.help_register_provider('csharp', mep.csharp_ui_help_at_cursor)
do
  local last_poll = 0
  mep.on_frame(function()
    local tid = mep.current_tab_id()
    local st = mep_csharp_ui_state[tid]
    if not st then return end
    local now = mep.now()
    if now - last_poll < mep.opt.language_ui_poll_interval then return end
    last_poll = now
    local changed, help_changed = false, false
    local function take(key, field)
      local text = mep.language_ui_read_file(st.paths[key])
      if text and text ~= st[field] then
        st[field] = text
        changed = true
        return true
      end
      return false
    end
    take('vars', 'vars_text')
    take('values', 'values_text')
    take('defs', 'defs_text')
    take('session', 'session_text')
    help_changed = take('help', 'help_text')
    local hist_raw = mep.language_ui_read_file(st.paths.history)
    if hist_raw and hist_raw ~= st.history_raw then
      st.history_raw = hist_raw
      local hist = {}
      for entry in hist_raw:gmatch('[^\30]+') do hist[#hist + 1] = entry end
      st.history = hist
      changed = true
    end
    if changed then mep_csharp_ui_render_all() end
    if help_changed and st.help_buf then mep.reveal_buffer(st.help_buf, true) end
  end)
end
