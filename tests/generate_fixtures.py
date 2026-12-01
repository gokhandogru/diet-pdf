"""Deterministic, local fixtures for rendering and selection integration tests."""
from __future__ import annotations

import hashlib
import json
from io import BytesIO
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont
from reportlab.pdfgen import canvas
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.lib.pdfencrypt import StandardEncryption
from reportlab.lib.utils import ImageReader
from pypdf import PdfReader, PdfWriter
from pypdf.generic import NameObject, BooleanObject, DecodedStreamObject, DictionaryObject, ArrayObject

ROOT = Path(__file__).resolve().parent
OUT = ROOT / "fixtures"
OUT.mkdir(exist_ok=True)
FONT = Path("C:/Windows/Fonts/arial.ttf")
pdfmetrics.registerFont(TTFont("FixtureArial", str(FONT)))


def document(name: str, *, encrypt=None):
    return canvas.Canvas(str(OUT / name), pagesize=(612, 792), pageCompression=1,
                         invariant=1, encrypt=encrypt)


def line(c, text, y, size=16, x=60):
    c.setFont("FixtureArial", size)
    c.drawString(x, y, text)


c = document("simple.pdf")
line(c, "Tiny PDF Reader test document", 725, 24)
line(c, "The quick brown fox jumps over the lazy dog.", 675)
line(c, "Select this text and copy it with Ctrl+C.", 645)
c.setStrokeColorRGB(0.1, 0.3, 0.6)
c.rect(60, 540, 492, 65)
line(c, "A visible vector rectangle", 565)
c.showPage()
c.save()

unicode_text = "Türkçe: İstanbul, ığüşöç İĞÜŞÖÇ. Català: col·laboració, qüestió, àèéíòóú."
c = document("unicode.pdf")
line(c, "Unicode text and selection", 725, 24)
line(c, unicode_text, 675, 12)
line(c, "Ligatures: office, affine, efficient. Symbols: € £ ©.", 640, 14)
c.showPage()
c.save()
(OUT / "Türkçe català.pdf").write_bytes((OUT / "unicode.pdf").read_bytes())

c = document("columns.pdf")
line(c, "Two-column page", 735, 24)
for i in range(8):
    line(c, f"Left column line {i + 1}.", 680 - i * 28, 14, 60)
for i in range(8):
    line(c, f"Right column line {i + 1}.", 680 - i * 28, 14, 330)
c.showPage()
c.save()

c = document("multipage.pdf")
for i, size in enumerate([(612, 792), (792, 612), (420, 595)]):
    c.setPageSize(size)
    line(c, f"Page {i + 1} of 3", size[1] - 65, 24)
    line(c, f"Page {i + 1} starts here.", size[1] - 110, 16)
    line(c, f"Page {i + 1} ends here.", 60, 16)
    c.showPage()
c.save()

r = PdfReader(str(OUT / "simple.pdf"))
w = PdfWriter()
w.add_page(r.pages[0]).rotate(90)
with (OUT / "rotated.pdf").open("wb") as f:
    w.write(f)

image = Image.new("RGB", (612, 792), "white")
draw = ImageDraw.Draw(image)
f = ImageFont.truetype(str(FONT), 24)
draw.text((60, 65), "Scanned page image", fill="black", font=f)
draw.text((60, 125), "An image remains readable.", fill="black", font=f)
draw.rectangle((60, 220, 550, 350), outline=(25, 80, 150), width=4)
stream = BytesIO()
image.save(stream, format="PNG")
stream.seek(0)
for name, text_layer in [("scan.pdf", False), ("scan_text.pdf", True)]:
    c = document(name)
    c.drawImage(ImageReader(stream), 0, 0, width=612, height=792)
    if text_layer:
        t = c.beginText(60, 705)
        t.setFont("FixtureArial", 24)
        t.setTextRenderMode(3)
        t.textLine("Scanned page image")
        t.setTextOrigin(60, 645)
        t.textLine("An image remains readable.")
        c.drawText(t)
    c.showPage()
    c.save()

for name, value in [("form_filled.pdf", "VISIBLE FORM VALUE"), ("form_empty.pdf", "")]:
    c = document(name)
    line(c, "Read-only form appearance", 725, 24)
    c.acroForm.textfield(name="test_value", tooltip="Test field", x=60, y=620,
                        width=360, height=40, value=value, fontName="Helvetica",
                        fontSize=18, borderWidth=1, forceBorder=True)
    c.showPage()
    c.save()
    fields = PdfReader(str(OUT / name)).get_fields()
    assert fields["test_value"]["/V"] == value

for name, user, copy in [("password.pdf", "reader", True), ("no_copy.pdf", "", False)]:
    enc = StandardEncryption(userPassword=user, ownerPassword="test-owner",
                             canPrint=1, canModify=0, canCopy=int(copy),
                             canAnnotate=0, strength=128)
    c = document(name, encrypt=enc)
    line(c, "Password and permissions fixture", 725, 22)
    line(c, "Reading this page must not change its bytes.", 675, 14)
    c.showPage()
    c.save()

for name, full in [("xfa_full.pdf", True), ("xfa_foreground.pdf", False)]:
    r = PdfReader(str(OUT / "simple.pdf"))
    w = PdfWriter()
    w.clone_document_from_reader(r)
    xml = DecodedStreamObject()
    xml.set_data(b'<xdp:xdp xmlns:xdp="http://ns.adobe.com/xdp/">'
                 b'<template xmlns="http://www.xfa.org/schema/xfa-template/3.3/">'
                 b'<subform name="test"/></template></xdp:xdp>')
    form = DictionaryObject({NameObject("/Fields"): ArrayObject(),
                             NameObject("/XFA"): w._add_object(xml)})
    w._root_object[NameObject("/AcroForm")] = w._add_object(form)
    w._root_object[NameObject("/NeedsRendering")] = BooleanObject(full)
    with (OUT / name).open("wb") as f:
        w.write(f)

c = document("long_book.pdf")
for i in range(400):
    line(c, f"Long document - page {i + 1} of 400", 725, 22)
    for row in range(20):
        line(c, f"Reading line {row + 1}: predictable text for page-cache tests.", 680 - row * 27, 12)
    c.showPage()
c.save()

(OUT / "malformed.pdf").write_bytes(b"This is deliberately not a PDF.\n")
(OUT / "truncated.pdf").write_bytes((OUT / "simple.pdf").read_bytes()[:120])

manifest = {
    "generator": "tests/generate_fixtures.py",
    "password": "reader",
    "unicode_expected": unicode_text,
    "fixtures": [{"file": p.name, "bytes": p.stat().st_size,
                  "sha256": hashlib.sha256(p.read_bytes()).hexdigest()}
                 for p in sorted(OUT.glob("*.pdf"))]
}
(OUT / "manifest.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
print(json.dumps({"created": len(manifest["fixtures"]), "folder": str(OUT)}, indent=2))
