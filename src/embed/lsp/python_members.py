
import sys, os, importlib, inspect, warnings
warnings.simplefilter('ignore')
os.environ.setdefault('MPLBACKEND', 'Agg')
out = sys.stdout
sys.stdout = sys.stderr
parts = sys.argv[1].split('.')
try:
    obj = importlib.import_module(parts[0])
    for i in range(1, len(parts)):
        try:
            obj = getattr(obj, parts[i])
        except AttributeError:
            obj = importlib.import_module('.'.join(parts[:i + 1]))
except BaseException:
    sys.exit(1)
def clean(s):
    return ' '.join(str(s).split())
rows = []
for name in sorted(dir(obj), key=lambda n: (n.startswith('_'), n.lower())):
    try:
        val = getattr(obj, name)
    except BaseException:
        continue
    if inspect.ismodule(val):
        kind, detail = 9, 'module'
    elif inspect.isclass(val):
        kind, detail = 7, 'class'
    elif callable(val):
        kind = 2 if inspect.isclass(obj) else 3
        try:
            detail = str(inspect.signature(val)).replace('=Ellipsis', '=...')
        except BaseException:
            detail = '(...)'
    else:
        kind, detail = 21 if name.isupper() else 6, type(val).__name__
    doc = ''
    if kind != 6 and kind != 21:
        try:
            doc = (inspect.getdoc(val) or '').strip().split('\n\n')[0]
        except BaseException:
            pass
    detail, doc = clean(detail)[:160], clean(doc)[:200]
    rows.append(name + '\t' + str(kind) + '\t' + detail + '\t' + doc)
out.buffer.write('\n'.join(rows).encode('utf-8', 'replace'))
