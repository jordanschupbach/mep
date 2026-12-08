
import sys, pkgutil, importlib, warnings
warnings.simplefilter('ignore')
out = sys.stdout
sys.stdout = sys.stderr
pkg = sys.argv[1] if len(sys.argv) > 1 else ''
found = {}
try:
    if pkg:
        for info in pkgutil.iter_modules(importlib.import_module(pkg).__path__):
            found[info.name] = info.ispkg
    else:
        for name in sys.builtin_module_names:
            found[name] = False
        for info in pkgutil.iter_modules():
            found.setdefault(info.name, info.ispkg)
except BaseException:
    sys.exit(1)
rows = [n + '\t9\t' + ('package' if p else 'module') + '\t'
        for n, p in sorted(found.items(), key=lambda kv: (kv[0].startswith('_'), kv[0].lower()))]
out.buffer.write('\n'.join(rows).encode('utf-8', 'replace'))
