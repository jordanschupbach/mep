
mep.snippets.nix = mep.snippets.nix or {}
local N = mep.snippets.nix

local function flake(desc, lets, shell)
  local lines = {
    '{',
    '  description = "${1:' .. desc .. '}";',
    '  inputs.datamunge.url = "github:jordanschupbach/datamunge";',
    '  inputs.nixpkgs.follows = "datamunge/nixpkgs";',
    '  inputs.flake-utils.follows = "datamunge/flake-utils";',
    '',
    '  outputs =',
    '    { nixpkgs, flake-utils, datamunge, ... }:',
    '    flake-utils.lib.eachDefaultSystem (',
    '      system:',
    '      let',
    '        pkgs = nixpkgs.legacyPackages.${system};',
  }
  for _, l in ipairs(lets) do lines[#lines + 1] = '        ' .. l end
  lines[#lines + 1] = '      in'
  lines[#lines + 1] = '      {'
  lines[#lines + 1] = '        devShells.default = pkgs.mkShell {'
  for _, l in ipairs(shell) do lines[#lines + 1] = '          ' .. l end
  for _, l in ipairs({'        };', '      }', '    );', '}'}) do lines[#lines + 1] = l end
  return lines
end

local PY = '(python3.withPackages (ps: with ps; [ dm.pydatamunge ${2:numpy matplotlib} ]))'
local RW = '(rWrapper.override { packages = with rPackages; [ dm.datamunger ${%d:ggplot2 dplyr} ]; })'

N.dmpyflake = flake('Python with datamunge', {'dm = datamunge.packages.${system};'},
  {'packages = with pkgs; [', '  ' .. PY .. '${0}', '];'})
N.dmrflake = flake('R with datamunge', {'dm = datamunge.packages.${system};'},
  {'packages = with pkgs; [', '  ' .. RW:format(2) .. '${0}', '];'})

-- The rest: trigger, report shell, the language's name.
local others = {
  {'dmcppflake', 'cpp', 'C++'}, {'dmcsflake', 'csharp', 'C#'}, {'dmdflake', 'd', 'D'},
  {'dmgoflake', 'go', 'Go'}, {'dmguileflake', 'guile', 'Guile'}, {'dmjavaflake', 'java', 'Java'},
  {'dmjsflake', 'javascript', 'JavaScript'}, {'dmluaflake', 'lua', 'Lua'},
  {'dmocamlflake', 'ocaml', 'OCaml'}, {'dmoctflake', 'octave', 'Octave'},
  {'dmplflake', 'perl', 'Perl'}, {'dmphpflake', 'php', 'PHP'}, {'dmrbflake', 'ruby', 'Ruby'},
  {'dmtclflake', 'tcl', 'Tcl'},
}
local names = {}
for _, o in ipairs(others) do
  names[#names + 1] = '"' .. o[2] .. '"'
  N[o[1]] = flake(o[3] .. ' with datamunge', {},
    {'# The ' .. o[3] .. ' runtime and the datamunge binding, with the environment that finds it.',
     'inputsFrom = [ datamunge.devShells.${system}.report-' .. o[2] .. ' ];',
     'packages = with pkgs; [', '  ${0}', '];'})
end

-- Every language: Python and R as above, the rest from their report shells.
N.dmflake = flake('datamunge in every language', {
    'dm = datamunge.packages.${system};',
    'dmShells = datamunge.devShells.${system};',
  }, {
    '# Delete a language to leave its runtime (and binding build) out.',
    'inputsFrom = map (lang: dmShells."report-${lang}") [',
    '  ' .. table.concat(names, ' ', 1, 7),
    '  ' .. table.concat(names, ' ', 8),
    '];',
    'packages = with pkgs; [',
    '  ' .. PY,
    '  ' .. RW:format(3) .. '${0}',
    '];',
  })
