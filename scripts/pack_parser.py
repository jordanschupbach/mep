"""Store large generated C tables as reproducible single-file archives.

    python3 scripts/pack_parser.py grammars/tree-sitter-<name>/src   # -> src/parser.tar.zst
    python3 scripts/pack_parser.py src/<name>.c                      # -> src/<name>.tar.zst

The archive holds the one C file and replaces it; CMakeLists.txt unpacks it
into the build tree (mep_grammar, mep_packed_sources).
"""
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile


def pack(path):
    parser = path / "parser.c" if path.is_dir() else path
    src = parser.parent
    archive = src / f"{parser.stem}.tar.zst"
    size = parser.stat().st_size
    with tempfile.TemporaryDirectory(dir=src) as tmp:
        # Normalize the timestamp, mode and ownership regardless of checkout.
        tar = Path(tmp) / "parser.tar"
        with tarfile.open(tar, "w", format=tarfile.USTAR_FORMAT) as output, parser.open("rb") as data:
            info = tarfile.TarInfo(parser.name)
            info.size = size
            output.addfile(info, data)
        packed = Path(tmp) / archive.name
        subprocess.run(["zstd", "-q", "-19", "--single-thread", str(tar), "-o", str(packed)], check=True)
        subprocess.run(["cmake", "-E", "tar", "xf", str(packed.resolve()), parser.name], cwd=tmp, check=True)
        if (Path(tmp) / parser.name).read_bytes() != parser.read_bytes():
            raise ValueError(f"failed to round-trip {parser}")
        packed.replace(archive)
    parser.unlink()


if __name__ == "__main__":
    for arg in sys.argv[1:]:
        pack(Path(arg))
