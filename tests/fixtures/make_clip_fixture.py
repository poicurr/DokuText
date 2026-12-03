"""Generate clip.ttf for nested COLRv1 mask tests (fontTools, generation only)."""
from pathlib import Path

from fontTools.colorLib.builder import buildCOLR, buildCPAL
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib.tables.otTables import CompositeMode, ExtendMode, PaintFormat as F


def outline(box=None, diagonal=False):
    pen = TTGlyphPen(None)
    if box:
        x0, y0, x1, y1 = box
        pen.moveTo((x0, y0))
        pen.lineTo((x0, y1))
        pen.lineTo((x1, y1))
        if not diagonal:
            pen.lineTo((x1, y0))
        pen.closePath()
    return pen.glyph()


def clip(shape, paint):
    return dict(Format=F.PaintGlyph, Glyph=shape, Paint=paint)


def solid(index, alpha=1):
    return dict(Format=F.PaintSolid, PaletteIndex=index, Alpha=alpha)


def layers(*paints):
    return dict(Format=F.PaintColrLayers, Layers=list(paints))


def translate(paint, dx, dy):
    return dict(Format=F.PaintTranslate, Paint=paint, dx=dx, dy=dy)


gradient = dict(Format=F.PaintLinearGradient, x0=0, y0=0, x1=600, y1=0, x2=0, y2=600,
                ColorLine=dict(Extend=ExtendMode.PAD, ColorStop=[(0, 0, 1), (1, 1, 1)]))
red, blue, half = solid(0), solid(1), solid(0, 0.5)
inner = clip("inner", gradient)
cut = clip("intersection", gradient)
outside = clip("right", blue)
shifted = clip("outer", red)
paints = {
    "A": clip("outer", inner), "B": cut,
    "C": clip("outer", clip("right", gradient)),
    "D": clip("outer", layers(inner, half)), "E": layers(cut, clip("outer", half)),
    "F": layers(translate(clip("outer", gradient), -900, 700), red),
    "G": layers(clip("blank", gradient), red), "H": red,
    "I": translate(shifted, -153, 137),
    "J": dict(Format=F.PaintTransform, Paint=shifted,
              Transform=dict(xx=1, xy=0, yx=0, yy=1, dx=-153, dy=137)),
    "K": layers(clip("outer", dict(Format=F.PaintComposite, SourcePaint=inner,
                                   CompositeMode=CompositeMode.SRC_OVER, BackdropPaint=red)),
                outside),
    "L": layers(clip("outer", red), cut, outside),
    "M": clip("outer", clip("right", solid(7))),  # Invalid palette even under empty clip.
    "N": clip("outer", shifted), "O": shifted,
    "P": clip("outer", clip("right", blue)),
    "Q": clip("diagonal", clip("diagonal", red)), "R": clip("diagonal", red),
}
boxes = {"outer": (100, 100, 400, 500), "inner": (250, 300, 650, 550),
         "intersection": (250, 300, 400, 500), "right": (450, 100, 550, 400),
         "diagonal": (0, 0, 600, 600)}
order = [".notdef", *paints, *boxes, "blank"]
font = FontBuilder(1000, isTTF=True)
font.setupGlyphOrder(order)
font.setupCharacterMap({ord(c): c for c in paints})
font.setupGlyf({name: outline(boxes.get(name), name == "diagonal") for name in order})
font.setupHorizontalMetrics({name: (700, boxes.get(name, (0,))[0]) for name in order})
font.setupHorizontalHeader(ascent=800, descent=-200)
font.setupNameTable(dict(familyName="DokuText Clip Test", styleName="Regular"))
font.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200)
font.setupPost()
font.setupMaxp()
font.font["CPAL"] = buildCPAL([[(1, 0, 0, 1), (0, 0, 1, 1)]])
font.font["COLR"] = buildCOLR(paints, version=1, glyphMap=font.font.getReverseGlyphMap(),
                              clipBoxes={c: (0, 0, 600, 600) for c in paints})
font.font.recalcTimestamp = False
font.font["head"].created = font.font["head"].modified = 2082844800
font.save(Path(__file__).with_name("clip.ttf"))
