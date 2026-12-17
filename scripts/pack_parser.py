"""Store large generated Tree-sitter C tables as reproducible single-file archives."""
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile


def pack(src):
    parser = src / "parser.c"
    archive = src / "parser.tar.zst"
    size = parser.stat().st_size
    if size < 5_000_000 and not archive.exists():
        return
    with tempfile.TemporaryDirectory(dir=src) as tmp:
        # Normalize the timestamp, mode and ownership regardless of checkout.
        tar = Path(tmp) / "parser.tar"
        with tarfile.open(tar, "w", format=tarfile.USTAR_FORMAT) as output, parser.open("rb") as data:
            info = tarfile.TarInfo(parser.name)
            info.size = size
            output.addfile(info, data)
        packed = Path(tmp) / archive.name
        subprocess.run(["zstd", "-q", "-19", "--single-thread", str(tar), "-o", str(packed)], check=True)
        subprocess.run(["cmake", "-E", "tar", "xf", str(packed.resolve()), "parser.c"], cwd=tmp, check=True)
        if (Path(tmp) / parser.name).read_bytes() != parser.read_bytes():
            raise ValueError(f"failed to round-trip {parser}")
        packed.replace(archive)
    parser.unlink()


if __name__ == "__main__":
    pack(Path(sys.argv[1]))
