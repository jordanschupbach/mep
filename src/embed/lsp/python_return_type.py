
import sys, os, importlib, inspect, ast, typing, json, re, builtins, textwrap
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
def class_type(cls):
    if not inspect.isclass(cls):
        return {}
    q = cls.__module__ + '.' + cls.__qualname__
    return {'name': q} if all(p.isidentifier() for p in q.split('.')) else {}
def named_type(name):
    name = name.strip().strip('`').lstrip('~.')
    if not re.fullmatch(r'[A-Za-z_]\w*(\.[A-Za-z_]\w*)*', name):
        return {}
    bits = name.split('.')
    # Extension methods (method_descriptor) have no __module__: use their class's.
    module = inspect.getmodule(obj) or inspect.getmodule(getattr(obj, '__objclass__', None))
    value = getattr(module, bits[0], getattr(builtins, bits[0], None)) if module else None
    try:
        for bit in bits[1:]:
            value = getattr(value, bit)
        result = class_type(value)
        if result:
            return result
    except AttributeError:
        pass
    for i in range(len(bits) - 1, 0, -1):
        try:
            value = importlib.import_module('.'.join(bits[:i]))
            for bit in bits[i:]:
                value = getattr(value, bit)
            return class_type(value)
        except (ImportError, AttributeError):
            pass
    return {}
def syntax_type(node, depth=0):
    if depth > 16:
        return {}
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return string_type(node.value, depth + 1)
    if isinstance(node, ast.Subscript) and ast.unparse(node.value) in ('tuple', 'typing.Tuple', 'Tuple'):
        items = node.slice.elts if isinstance(node.slice, ast.Tuple) else [node.slice]
        if any(isinstance(n, ast.Constant) and n.value is Ellipsis for n in items):
            return {}
        return {'elements': [syntax_type(n, depth + 1) for n in items]}
    if isinstance(node, (ast.Name, ast.Attribute)):
        return named_type(ast.unparse(node))
    return {}
def string_type(text, depth=0):
    try:
        return syntax_type(ast.parse(text, mode='eval').body, depth)
    except (SyntaxError, ValueError):
        return {}
def annotation_type(ann, depth=0):
    if depth > 16 or ann is inspect.Signature.empty:
        return {}
    if isinstance(ann, str):
        return string_type(ann)
    if typing.get_origin(ann) is tuple:
        args = typing.get_args(ann)
        if not args or Ellipsis in args:
            return {}
        return {'elements': [annotation_type(a, depth + 1) for a in args]}
    return class_type(ann)
result = class_type(obj)
if not result:
    try:
        if sys.version_info >= (3, 14) and (inspect.isfunction(obj) or inspect.ismethod(obj)):
            # Even Format.STRING can execute parts of a deferred annotation.
            # Read its source syntax instead of invoking __annotate__.
            tree = ast.parse(textwrap.dedent(inspect.getsource(obj)))
            node = tree.body[0]
            if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)) and node.returns:
                result = syntax_type(node.returns)
        else:
            result = annotation_type(inspect.signature(obj).return_annotation)
    except (OSError, ValueError, TypeError, SyntaxError):
        pass
if not result:
    lines = (inspect.getdoc(obj) or '').splitlines()
    for i in range(len(lines) - 1):
        if lines[i].strip() != 'Returns' or not re.fullmatch(r'-+', lines[i + 1].strip()):
            continue
        entries = []
        for j in range(i + 2, len(lines)):
            line = lines[j]
            if j + 1 < len(lines) and re.fullmatch(r'-+', lines[j + 1].strip()):
                break
            if line and not line[0].isspace():
                entries.append(named_type(line.split(':', 1)[-1]))
        if entries:
            result = entries[0] if len(entries) == 1 else {'elements': entries}
        break
out.write(json.dumps(result))
