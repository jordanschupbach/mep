#!/usr/bin/env python3
"""Check the actual polyglot directory helpers without opening a window."""
from pathlib import Path
import ast
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parent.parent
chunk = (root / 'src/builtin_lua.c').read_text(encoding='utf-8').split('const char *kBuiltinOrgPolyglot =', 1)[1]
parts = []
for line in chunk.splitlines():
    match = re.fullmatch(r'\s*("(?:[^"\\]|\\.)*")(;?)\s*', line)
    if match:
        parts.append(ast.literal_eval(match[1]))
        if match[2]:
            break
source = ''.join(parts)
helpers = source[source.index('local function mep_polyglot_sanitize'):source.index('local function mep_polyglot_per_block')]
harness = r'''
-- Opening a report must never launch a shell to make shadow directories.
os.execute = function() error('unexpected shell launch') end
local sanitize, ensure = assert(load(HELPERS .. '\nreturn mep_polyglot_sanitize, mep_polyglot_ensure_dir'))()
local seen = {}
for _, path in ipairs({
  'C:/Users/Jordan/My Reports/iris_r.mepml',
  'C:\\Users\\Jordan\\My Reports\\iris_r.mepml',
  '//server/share/iris_r.mepml', '/home/user/iris_r.mepml',
  'a/b', 'a_b', 'a_2fb', 'C:/a&b/report.mepml'
}) do
  local name = sanitize(path)
  assert(not name:find('[^%w_%-]'), name)
  assert(not seen[name], 'shadow directory collision: ' .. name)
  seen[name] = true
  local dir = TEST_ROOT .. '/space & punctuation/' .. name .. '/r'
  assert(ensure(dir), dir)
  assert(ensure(dir), 'existing directory should succeed')
  local f = assert(io.open(dir .. '/shadow.R', 'w'))
  f:write('summary(iris)\n'); f:close()
end
local f = assert(io.open(TEST_ROOT .. '/file', 'w')); f:close()
assert(not ensure(TEST_ROOT .. '/file/child'), 'file cannot be a parent directory')
local done = assert(io.open(TEST_ROOT .. '/passed', 'w')); done:close()
'''
with tempfile.TemporaryDirectory(prefix='mep-polyglot-') as tmp:
    script = Path(tmp) / 'check.lua'
    script.write_text('local HELPERS = [====[' + helpers + ']====]\n'
                      + 'local TEST_ROOT = [====[' + Path(tmp).as_posix() + ']====]\n'
                      + harness, encoding='utf-8')
    subprocess.run([sys.argv[1] if len(sys.argv) > 1 else 'build/win/mep.exe',
                    '--run-lua', str(script)], check=True, timeout=30)
    assert (Path(tmp) / 'passed').exists(), 'Lua regression checks did not complete'
print('Polyglot shadow path checks passed')
