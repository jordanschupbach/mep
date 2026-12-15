#!/usr/bin/env python3
"""Exercise math-preview setup with Windows paths, without launching a shell."""
import ast
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent


def builtin(name):
    source = (ROOT / 'src/builtin_lua.c').read_text(encoding='utf-8').split('const char *' + name + ' =', 1)[1]
    parts = []
    for line in source.splitlines():
        match = re.fullmatch(r'\s*("(?:[^"\\]|\\.)*")(;?)\s*', line)
        if match:
            parts.append(ast.literal_eval(match[1]))
            if match[2]:
                break
    return ''.join(parts)


tex = builtin('kBuiltinTex')
probe = tex[tex.index('local function mep_tex_exists'):tex.index('-- The configured engine')]
latex = builtin('kBuiltinOrgLatex')
cache = latex[latex.index('local mep_org_latex_dir = nil'):latex.index('local mep_org_latex_memo,')]
CHECKS = r'''
local getenv = os.getenv
local native_platform = mep.platform
local tool = mep.bundled_tool('mep-tex')
local env = {PATH = '"' .. ROOT .. '/tools with spaces"', LOCALAPPDATA = ROOT .. '/Local App Data'}
assert(mep.fs_mkdirp(ROOT .. '/tools with spaces'))
local f = assert(io.open(ROOT .. '/tools with spaces/fixture.exe', 'w')); f:close()
os.getenv = function(key) return env[key] end
os.execute = function() error('math preview launched a shell') end
mep.platform = function() return 'windows' end
local has = assert(load(PROBE .. '\nreturn mep_tex_has_exe'))()
-- A formula-heavy document repeatedly asks about both present and absent tools.
for i = 1, 300 do
  assert(has(tool), 'bundled tool was not recognized: ' .. tool)
  if native_platform() == 'windows' then
    assert(has(tool:gsub('/', string.char(92))), 'backslash path was not recognized')
  end
  assert(has('fixture'), 'PATH lookup must append .exe and handle quotes/spaces')
  assert(not has('missing-tool'), 'missing tool should be reported absent')
end
local dir = assert(load(CACHE .. '\nreturn mep_org_latex_cache_dir'))()
assert(dir() == env.LOCALAPPDATA .. '/mep/latex')
local f = assert(io.open(dir() .. '/formula.tex', 'w')); f:write('$x$'); f:close()
-- Typical Windows environment has no HOME; TEMP remains a valid fallback.
env.LOCALAPPDATA = nil
env.TEMP = ROOT .. '/Temp with spaces'
dir = assert(load(CACHE .. '\nreturn mep_org_latex_cache_dir'))()
assert(dir() == env.TEMP .. '/mep/latex')
-- Load the complete preview library and scan the actual Iris report using
-- the native parser. Capture async job submissions so the check needs no GUI
-- or TeX subprocesses and exercises all synchronous work done on opening it.
mep.leader_map = function() end
mep.on_buffer_changed = function() end
mep_org_babel_file_exists = function(path)
  local f = io.open(path, 'r'); if f then f:close(); return true end
  return false
end
local submissions = 0
mep.job_start = function(argv, opts)
  submissions = submissions + 1
  assert(argv[1] == tool, argv[1])
  assert(opts.cwd:find(ROOT, 1, true), opts.cwd)
  return submissions
end
assert(load(TEX))()
assert(load(LATEX))()
mep.open(REPORT)
mep.mepml_view = function() return true end
local fragments = mep.org_latex_scan_fragments()
assert(#fragments.blocks + #fragments.inlines > 30, 'Iris math was not parsed')
mep.org_latex_scan()
assert(submissions > 0 and submissions <= MEP_ORG_LATEX_MAX_JOBS, submissions)
local done = assert(io.open(ROOT .. '/passed', 'w')); done:close()
'''
with tempfile.TemporaryDirectory(prefix='mep-latex-') as tmp:
    script = Path(tmp) / 'check.lua'
    script.write_text('local ROOT = [====[' + Path(tmp).as_posix() + ']====]\n'
                      + 'local PROBE = [====[' + probe + ']====]\n'
                      + 'local CACHE = [====[' + cache + ']====]\n'
                      + 'local TEX = [====[' + tex + ']====]\n'
                      + 'local LATEX = [====[' + latex + ']====]\n'
                      + 'local REPORT = [====[' + (ROOT / 'examples/mepl/iris_r/iris_r.mepml').as_posix() + ']====]\n'
                      + 'local ok, err = xpcall(function()\n' + CHECKS
                      + '\nend, debug.traceback)\nif not ok then local f = assert(io.open(ROOT .. "/error", "w")); f:write(err); f:close(); error(err) end\n',
                      encoding='utf-8')
    result = subprocess.run([sys.argv[1] if len(sys.argv) > 1 else 'build/win/mep.exe',
                             '--run-lua', str(script)], timeout=30)
    if (Path(tmp) / 'error').exists():
        raise AssertionError((Path(tmp) / 'error').read_text(encoding='utf-8'))
    result.check_returncode()
    assert (Path(tmp) / 'passed').exists(), 'Lua checks did not complete'
print('Windows math preview setup checks passed (300 formulas, no shell launches)')
