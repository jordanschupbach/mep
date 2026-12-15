"""Lower C11 Unicode literals for TinyCC on Linux, keeping source locations."""
import ast
import json
import re
import sys
from pathlib import Path

# Consume whole comments, ordinary strings and character constants as well,
# so literal-looking text inside them is never rewritten.
TOKEN = re.compile(r"""//[^\n]*|/\*.*?\*/|\bU##|(?P<prefix>\b[uU])?(?P<literal>"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*')""", re.S)


def lower(source):
    arrays = {}

    def convert(match):
        token = match[0]
        if token == 'U##':
            return 'L##'
        if not match['prefix']:
            return token
        # On Linux TinyCC uses 32-bit wchar_t and decodes UTF-8 in L literals.
        if match['prefix'] == 'U':
            return 'L' + match['literal']
        value = ast.literal_eval(match['literal'].replace(r'\?', '?'))
        data = value.encode('utf-16-le', errors='surrogatepass')
        units = [int.from_bytes(data[i:i+2], 'little') for i in range(0, len(data), 2)]
        if match['literal'].startswith("'"):
            if len(units) != 1:
                raise ValueError(f'expected one UTF-16 code unit in {token}')
            return str(units[0])
        items = ', '.join(map(str, [*units, 0]))
        if re.search(r'\[\s*\]\s*=\s*$', source[max(0, match.start()-64):match.start()]):
            return '{' + items + '}'
        # Static duration and array type matter for global initializers and sizeof.
        return arrays.setdefault(items, f'mep_utf16_{len(arrays)}')

    body = TOKEN.sub(convert, source)
    declarations = ''.join(f'static const unsigned short {name}[] = {{{items}}};\n'
                           for items, name in arrays.items())
    return declarations, body


def generate(src, dst):
    prefix, text = lower(src.read_text(encoding='utf-8'))
    output = f'{prefix}#line 1 {json.dumps(str(src))}\n{text}'.encode('utf-8')
    if not dst.exists() or dst.read_bytes() != output:
        dst.write_bytes(output)


if __name__ == '__main__':
    if sys.argv[1] == '--output-dir':
        directory = Path(sys.argv[2])
        directory.mkdir(parents=True, exist_ok=True)
        for path in map(Path, sys.argv[3:]):
            generate(path, directory / path.name)
    else:
        generate(*map(Path, sys.argv[1:]))
