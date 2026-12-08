
local H = {done = true, jobs = {}}
mep_mepml_headless = H
local function now() return mep_mepml_headless_clock or os.time() end
-- Every job a block starts, so a timed-out block's can be killed.
local real_job_start = mep.job_start
mep.job_start = function(argv, o)
  local id = real_job_start(argv, o)
  if id then H.jobs[#H.jobs + 1] = id end
  return id
end
-- No status line here: notices go to stderr with --verbose, else nowhere
-- (each block's outcome is reported on its own below).
mep.notify = function(msg) if H.opts and H.opts.verbose then io.stderr:write('    ', tostring(msg), '\n') end end
local function json_str(s)
  s = tostring(s or '')
  s = s:gsub('[%c"\\]', function(c)
    local named = {['"'] = '\\"', ['\\'] = '\\\\', ['\n'] = '\\n', ['\r'] = '\\r', ['\t'] = '\\t'}
    return named[c] or string.format('\\u%04x', c:byte())
  end)
  return '"' .. s .. '"'
end
-- The last `n` lines of `text`, for a failure's report.
local function tail(text, n)
  local lines = {}
  for l in (tostring(text or '') .. '\n'):gmatch('(.-)\n') do
    -- (Not the earlier run's figure line the runner appends.)
    if not l:match('^\\image%(') and not l:match('^\\video%(') then lines[#lines + 1] = l end
  end
  while #lines > 0 and lines[#lines] == '' do lines[#lines] = nil end
  local first = math.max(1, #lines - n + 1)
  return table.concat(lines, '\n', first), first > 1
end
local function to_json()
  local parts = {}
  for _, r in ipairs(H.results) do
    parts[#parts + 1] = string.format(
      '{"index": %d, "line": %d, "lang": %s, "status": %s, "reason": %s, "seconds": %.3f, "output": %s}',
      r.index, r.line, json_str(r.lang), json_str(r.status), json_str(r.reason), r.seconds, json_str(r.output))
  end
  return '[' .. table.concat(parts, ', ') .. ']'
end
function mep_mepml_headless_start(opts)
  H.opts, H.done, H.results, H.index, H.failed, H.skipped, H.json = opts, false, {}, 0, 0, 0, '[]'
  H.token = (H.token or 0) + 1
  local name = opts.name or mep.filename()
  local total = #mep.mepml_code_blocks()
  if not opts.quiet then io.stderr:write(string.format('%s: %d code block%s\n', name, total, total == 1 and '' or 's')) end
  local function record(st)
    local b = H.current
    st = st or {status = 'ok'}
    if H.timed_out then st = {status = 'failed', reason = string.format('timed out after %g s', opts.timeout), output = st.output} end
    local out, cut = '', false
    if st.status == 'failed' then out, cut = tail(st.output, 40) end
    local r = {index = H.index, line = b.first - 1, lang = b.lang, status = st.status, reason = st.reason or '',
               seconds = st.seconds or (now() - H.started), output = out}
    H.results[#H.results + 1] = r
    if r.status == 'failed' then H.failed = H.failed + 1 elseif r.status == 'skipped' then H.skipped = H.skipped + 1 end
    if not opts.quiet or r.status == 'failed' then
      io.stderr:write(string.format('  [%d/%d] %s:%d %s %s%s (%.1f s)\n', r.index, total, name, r.line, r.lang,
        r.status, r.reason ~= '' and (': ' .. r.reason) or '', r.seconds))
      if r.status == 'failed' and out ~= '' then
        if cut then io.stderr:write('      ...\n') end
        io.stderr:write('      ', (out:gsub('\n', '\n      ')), '\n')
      end
    end
  end
  local next_block
  -- A block's completion counts once, and only while it is the current
  -- block (the watchdog may have given up on it already).
  local function finisher()
    local tok = H.token
    return function(st)
      if tok ~= H.token then return end
      H.token = H.token + 1
      record(st)
      next_block()
    end
  end
  next_block = function()
    H.index = H.index + 1
    local list = mep.mepml_code_blocks()
    if H.index > #list then
      H.json = to_json()
      H.done = true
      return
    end
    H.current, H.started, H.jobs, H.timed_out, H.idle_since = list[H.index], now(), {}, false, nil
    local done = finisher()
    H.give_up = done
    local ok, err = xpcall(mep.mepml_run_block_at, debug.traceback, H.current.first, done,
                           {headless = true, keep_failed = not opts.write_errors, refresh_cache = opts.refresh_cache,
                            cancelled = function() return H.timed_out or done ~= H.give_up end})
    if not ok then done({status = 'failed', reason = 'runner error', output = tostring(err)}) end
  end
  next_block()
end
function mep_mepml_headless_timeout()
  H.timed_out = true
  for _, id in ipairs(H.jobs) do pcall(mep.job_kill, id) end
end
-- Called by the C++ loop now and then: a block with no job running for a
-- while that has not finished was stranded (a Lua error in a callback):
-- count it as failed and go on.
function mep_mepml_headless_watch()
  if H.done then return end
  for _, id in ipairs(H.jobs) do
    if mep.job_is_running(id) then H.idle_since = nil return end
  end
  H.idle_since = H.idle_since or now()
  if now() - H.idle_since > 10 and H.give_up then
    H.give_up({status = 'failed', reason = 'the runner stopped without finishing the block (see -v)'})
  end
end
