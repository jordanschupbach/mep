#!/usr/bin/env python3
"""PDFs for `mep-pdf-bench` that need no TeX: python3 tools/bench_pdf_fixtures.py OUTDIR

  text_100p.pdf     100 pages of set text in two fonts
  images_10p.pdf    10 pages, each with its own 1200x900 deflated photo-like picture
  vectors_4p.pdf    4 pages of 500 page-sized filled and stroked curves

The same bytes every time, so results stay comparable.
"""

import os
import random
import sys
import zlib


def pdf(pages, images=()):
    """pages: [(content bytes, image index or None)] -> the file's bytes."""
    objects = [b"<< /Type /Catalog /Pages 2 0 R >>", None,
               b"<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>",
               b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold >>"]
    first_image = len(objects) + 1
    for w, h, data in images:
        packed = zlib.compress(data, 6)
        objects.append(b"<< /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceRGB /BitsPerComponent 8"
                       b" /Filter /FlateDecode /Length %d >>\nstream\n%s\nendstream" % (w, h, len(packed), packed))
    kids = []
    for content, image in pages:
        packed = zlib.compress(content, 6)
        objects.append(b"<< /Filter /FlateDecode /Length %d >>\nstream\n%s\nendstream" % (len(packed), packed))
        extra = b" /XObject << /Im %d 0 R >>" % (first_image + image) if image is not None else b""
        objects.append(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents %d 0 R /Resources <<"
                       b" /Font << /F1 3 0 R /F2 4 0 R >>%s >> >>" % (len(objects), extra))
        kids.append(b"%d 0 R" % len(objects))
    objects[1] = b"<< /Type /Pages /Count %d /Kids [%s] >>" % (len(kids), b" ".join(kids))
    out = bytearray(b"%PDF-1.5\n")
    offsets = []
    for i, body in enumerate(objects, 1):
        offsets.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (i, body)
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    out += b"".join(b"%010d 00000 n \n" % o for o in offsets)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref)
    return bytes(out)


def main():
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    rng = random.Random(1)
    words = "the editor draws every page of a long document while a reader scrolls through it looking for one sentence".split()
    pages = []
    for p in range(100):
        c = ["BT /F2 18 Tf 72 730 Td (Chapter %d) Tj ET" % (p + 1), "BT /F1 11 Tf 72 700 Td 14 TL"]
        c += ["(%s) Tj T*" % " ".join(rng.choice(words) for _ in range(14)) for _ in range(44)]
        pages.append(("\n".join(c + ["ET"]).encode(), None))
    files = {"text_100p.pdf": pdf(pages)}
    images = []
    for i in range(10):
        data = bytearray()
        for y in range(900):
            for x in range(0, 1200, 4):
                v = (x * (i + 3) // 7 + y * 2 + rng.randrange(24)) & 255
                data += bytes((v, (v + y) & 255, (255 - v) & 255)) * 4
        images.append((1200, 900, bytes(data)))
    files["images_10p.pdf"] = pdf([(b"q 540 0 0 405 36 300 cm /Im Do Q", i) for i in range(10)], images)
    pages = []
    for _ in range(4):
        c = []
        for k in range(500):
            pts = " ".join("%d" % rng.randrange(600) for _ in range(6))
            c.append("%.2f %.2f %.2f %s %d %d m %s c %s" % (rng.random(), rng.random(), rng.random(), "rg" if k % 2 else "RG",
                                                            rng.randrange(600), rng.randrange(780), pts, "f" if k % 2 else "S"))
        pages.append(("\n".join(c).encode(), None))
    files["vectors_4p.pdf"] = pdf(pages)
    for name, data in files.items():
        with open(os.path.join(outdir, name), "wb") as f:
            f.write(data)


if __name__ == "__main__":
    main()
