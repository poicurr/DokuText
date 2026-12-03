"""Rebuild the append-plan test font. Runtime tests only read plan.ttf."""
from pathlib import Path

from fontTools.colorLib.builder import buildCOLR, buildCPAL
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib.tables.otTables import PaintFormat

font = FontBuilder(1000, isTTF=True)
order = [".notdef", "base", "keycap", "blank", "unbounded", "shifted"]
font.setupGlyphOrder(order)
font.setupCharacterMap({ord("A"): "base", 0x20E3: "keycap",
                        ord(" "): "blank", ord("!"): "unbounded", ord("P"): "shifted"})
outlines = {}
for name in order:
    pen = TTGlyphPen(None)
    if name in ("base", "keycap"):
        size = 300 if name == "base" else 100
        pen.moveTo((0, 0))
        pen.lineTo((0, size))
        pen.lineTo((size, size))
        pen.lineTo((size, 0))
        pen.closePath()
    if name == "shifted":
        # Slanted edge leaves both partial coverage and transparent pixels.
        pen.moveTo((0, 0))
        pen.lineTo((0, 355))
        pen.lineTo((347, 0))
        pen.closePath()
    outlines[name] = pen.glyph()
font.setupGlyf(outlines)
font.setupHorizontalMetrics({name: (0 if name == "keycap" else 600, 0)
                             for name in order})
font.setupHorizontalHeader(ascent=800, descent=-200)
font.setupNameTable(dict(familyName="DokuText Plan Test", styleName="Regular"))
font.setupOS2(sTypoAscender=800, sTypoDescender=-200,
              usWinAscent=800, usWinDescent=200)
font.setupPost()
font.setupMaxp()
addOpenTypeFeaturesFromString(font.font, """
markClass keycap <anchor 0 0> @mark;
feature kern { pos shifted <-150 120 90 0>; } kern;
feature mark { pos base base <anchor 350 500> mark @mark; } mark;
""")
# Shaping succeeds, but the unbounded root has neither an outline nor a ClipBox.
font.font["COLR"] = buildCOLR({"unbounded": dict(Format=PaintFormat.PaintSolid,
                                                PaletteIndex=0, Alpha=1)},
                              version=1, glyphMap=font.font.getReverseGlyphMap())
font.font["CPAL"] = buildCPAL([[(1, 0, 0, 1)]])
font.font.recalcTimestamp = False
font.font["head"].created = font.font["head"].modified = 2082844800
font.save(Path(__file__).with_name("plan.ttf"))
