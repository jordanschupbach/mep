
import sys, os, importlib, inspect
os.environ.setdefault('MPLBACKEND', 'Agg')
out = sys.stdout
sys.stdout = sys.stderr
q = sys.argv[1]
parts = q.split('.')
try:
    obj = importlib.import_module(parts[0])
    for i in range(1, len(parts)):
        try:
            obj = getattr(obj, parts[i])
        except AttributeError:
            obj = importlib.import_module('.'.join(parts[:i + 1]))
except BaseException:
    sys.exit(1)
try:
    # `...` stands for a default with no literal spelling (native text signatures use it).
    sig = str(inspect.signature(obj)).replace('=Ellipsis', '=...')
except BaseException:
    sig = ''
if inspect.ismodule(obj):
    head = 'module ' + obj.__name__
elif inspect.isclass(obj):
    head = 'class ' + q + sig
elif callable(obj):
    head = 'def ' + q + sig if sig else q
else:
    r = repr(obj)
    head = q + ': ' + type(obj).__name__ + (' = ' + r if len(r) <= 80 else '')
own = inspect.ismodule(obj) or inspect.isclass(obj) or callable(obj) or \
    getattr(obj, '__doc__', None) != getattr(type(obj), '__doc__', None)
doc = (inspect.getdoc(obj) or '') if own else ''
lines = doc.splitlines()
if len(lines) > 200:
    lines = lines[:200] + ['...']
text = head + ('\n\n' + '\n'.join(lines) if lines else '')
src = getattr(inspect.getmodule(obj), '__name__', '')
if src and not inspect.ismodule(obj) and src != q.rsplit('.', 1)[0]:
    text += '\n\nDefined in ' + src
out.buffer.write(text.encode('utf-8', 'replace'))
