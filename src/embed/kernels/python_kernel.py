
import sys, os, io, json, ast, traceback, base64, builtins, tempfile

_out = sys.stdout
_in = sys.stdin
_exec_count = 0


def _emit(msg):
    _out.write(json.dumps(msg) + "\n")
    _out.flush()


class _Stream(io.TextIOBase):
    def __init__(self, name):
        self._name = name
        self.id = -1
        self._buf = ""

    def writable(self):
        return True

    def isatty(self):
        return False

    @property
    def encoding(self):
        return "utf-8"

    def write(self, s):
        if not isinstance(s, str):
            s = str(s)
        self._buf += s
        if "\n" in s or len(self._buf) > 4096:
            self.flush()
        return len(s)

    def flush(self):
        if self._buf:
            _emit({"type": "stream", "id": self.id, "name": self._name, "text": self._buf})
            self._buf = ""


class _NoStdin(io.TextIOBase):
    def readable(self):
        return True

    def read(self, *args):
        raise EOFError("stdin is not available in a mep notebook cell")

    readline = read


_stdout = _Stream("stdout")
_stderr = _Stream("stderr")
sys.stdout = _stdout
sys.stderr = _stderr
sys.stdin = _NoStdin()

_ns = {"__name__": "__main__", "__builtins__": builtins}

# Inline matplotlib backend: a real module on sys.path (matplotlib's
# module:// loader needs an importable module, not an in-memory object),
# whose show() hands every open figure back to this kernel as PNG.
_backend_dir = tempfile.mkdtemp(prefix="mep_nb_")
with open(os.path.join(_backend_dir, "mep_nb_backend.py"), "w") as _f:
    _f.write(
        "from matplotlib.backends.backend_agg import FigureCanvasAgg\n"
        "from matplotlib.backend_bases import FigureManagerBase\n"
        "import builtins\n"
        "FigureCanvas = FigureCanvasAgg\n"
        "FigureManager = FigureManagerBase\n"
        "def show(*args, **kwargs):\n"
        "    hook = getattr(builtins, '_mep_nb_show_hook', None)\n"
        "    if hook is not None:\n"
        "        hook()\n"
    )
sys.path.insert(0, _backend_dir)
os.environ["MPLBACKEND"] = "module://mep_nb_backend"


def _figure_png(fig):
    buf = io.BytesIO()
    fig.savefig(buf, format="png", dpi=100, bbox_inches="tight", facecolor=fig.get_facecolor())
    return base64.b64encode(buf.getvalue()).decode("ascii")


def _capture_figures():
    if "matplotlib" not in sys.modules:
        return
    try:
        from matplotlib._pylab_helpers import Gcf
    except Exception:
        return
    managers = list(Gcf.get_all_fig_managers())
    for manager in managers:
        fig = manager.canvas.figure
        try:
            if fig.get_axes():
                _emit({"type": "display_data", "id": _stdout.id, "png": _figure_png(fig), "text": None})
        except Exception as e:
            _stderr.write("mep notebook: could not render figure: %r\n" % (e,))
    Gcf.destroy_all()


builtins._mep_nb_show_hook = _capture_figures


def _emit_result(rid, value):
    png = None
    try:
        repr_png = getattr(value, "_repr_png_", None)
        if callable(repr_png):
            data = repr_png()
            if isinstance(data, str):
                png = data
            elif data:
                png = base64.b64encode(data).decode("ascii")
        elif "matplotlib" in sys.modules:
            import matplotlib.figure
            if isinstance(value, matplotlib.figure.Figure):
                png = _figure_png(value)
                # Shown once, as this result -- not again by the
                # end-of-cell capture (real Jupyter shows it twice here).
                from matplotlib._pylab_helpers import Gcf
                Gcf.destroy_fig(value)
    except Exception:
        png = None
    try:
        text = repr(value)
    except Exception as e:
        text = "<repr failed: %r>" % (e,)
    _emit({"type": "execute_result", "id": rid, "text": text, "png": png})


def _format_error(etype, evalue, tb):
    while tb is not None and tb.tb_frame.f_code.co_filename != "<cell>":
        tb = tb.tb_next
    if tb is None:
        lines = traceback.format_exception_only(etype, evalue)
    else:
        lines = traceback.format_exception(etype, evalue, tb)
    out = []
    for chunk in lines:
        out.extend(chunk.rstrip("\n").split("\n"))
    return out


def _run(req):
    global _exec_count
    rid = req.get("id", -1)
    code = req.get("code", "")
    _stdout.id = rid
    _stderr.id = rid
    _exec_count += 1
    try:
        tree = ast.parse(code, filename="<cell>", mode="exec")
        last = None
        if tree.body and isinstance(tree.body[-1], ast.Expr) and not code.rstrip().endswith(";"):
            last = ast.Expression(tree.body[-1].value)
            ast.fix_missing_locations(last)
            tree.body = tree.body[:-1]
        exec(compile(tree, "<cell>", "exec"), _ns)
        if last is not None:
            value = eval(compile(last, "<cell>", "eval"), _ns)
            if value is not None:
                _ns["_"] = value
                _emit_result(rid, value)
    except BaseException:
        etype, evalue, tb = sys.exc_info()
        _stdout.flush()
        _emit({
            "type": "error", "id": rid,
            "ename": etype.__name__, "evalue": str(evalue),
            "traceback": _format_error(etype, evalue, tb),
        })
    finally:
        try:
            _capture_figures()
        except BaseException as e:
            _stderr.write("mep notebook: figure capture failed: %r\n" % (e,))
        _stdout.flush()
        _stderr.flush()
    _emit({"type": "done", "id": rid, "execution_count": _exec_count})


_emit({"type": "ready", "python": sys.version.split()[0]})
while True:
    try:
        line = _in.readline()
    except KeyboardInterrupt:
        continue
    if not line:
        break
    line = line.strip()
    if not line:
        continue
    try:
        req = json.loads(line)
    except Exception:
        continue
    op = req.get("op")
    if op == "execute":
        _run(req)
    elif op == "shutdown":
        break
