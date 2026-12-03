"""Rebuild colr.ttf with fontTools. The test itself only needs the checked-in font."""

from pathlib import Path

from fontTools.colorLib.builder import buildCOLR, buildCPAL, populateCOLRv0
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib.tables.otTables import CompositeMode, ExtendMode, PaintFormat as F


def polygon(*points):
    pen = TTGlyphPen(None)
    if points:
        pen.moveTo(points[0])
        for point in points[1:]:
            pen.lineTo(point)
        pen.closePath()
    return pen.glyph()


def solid(index):
    return dict(Format=F.PaintSolid, PaletteIndex=index, Alpha=1)


def glyph(paint, shape="rect"):
    return dict(Format=F.PaintGlyph, Glyph=shape, Paint=paint)


def line(stops, extend=ExtendMode.PAD):
    return dict(Extend=extend, ColorStop=[(offset, index, 1) for offset, index in stops])


def linear(colors):
    # At pixel center (20.5, 20.5), t = 0.5.
    return dict(Format=F.PaintLinearGradient, ColorLine=colors,
                x0=105, y0=205, x1=305, y1=205, x2=105, y2=405)


def sweep(colors, start=0, end=360):
    return dict(Format=F.PaintSweepGradient, ColorLine=colors,
                centerX=305, centerY=305, startAngle=start, endAngle=end)


def affine(paint, **values):
    matrix = dict(xx=1, xy=0, yx=0, yy=1, dx=0, dy=0)
    return dict(Format=F.PaintTransform, Transform=matrix | values, Paint=paint)


red, blue, half_red, clear_blue, black, white, half_blue = range(7)
bw = line([(0, black), (1, white)])
rb = line([(0, red), (1, blue)])
hard = [(0.5, red), (0.5, blue)]
rectangle = glyph(solid(red))
translate = dict(Format=F.PaintTranslate, dx=100, dy=-100, Paint=rectangle)
square = (0, 0, 600, 600)
paints = {
    "B": glyph(solid(half_red)),
    "C": rectangle,  # Empty base outline, no ClipBox.
    "D": translate,
    "E": affine(rectangle, dx=100, dy=-100),
    "F": glyph(solid(blue)),  # Also has a v0 definition.
    "H": linear(bw),
    "I": linear(line([(0, red), (1, clear_blue)])),
    "J": dict(Format=F.PaintRadialGradient, ColorLine=bw,
              x0=105, y0=205, r0=100, x1=305, y1=205, r1=100),
    "K": dict(Format=F.PaintRadialGradient, ColorLine=bw,
              x0=105, y0=205, r0=200, x1=105, y1=205, r1=100),
    "L": sweep(rb),
    "M": sweep(line([(0.25, red), (0.75, blue)])),
    "N": sweep(line([(0, red), (1, blue)], ExtendMode.REPEAT), 90, 90),
    "O": sweep(rb, 90, 90),
    "P": linear(line(hard)),
    "Q": linear(line(hard, ExtendMode.REFLECT)),
    "R": dict(Format=F.PaintSkewAroundCenter, xSkewAngle=45, ySkewAngle=45,
              centerX=100, centerY=200, Paint=rectangle),
    "S": affine(rectangle, xy=-1, yx=1, dx=200, dy=-100),
    "T": dict(Format=F.PaintComposite, CompositeMode=CompositeMode.SRC_OVER,
              BackdropPaint=solid(black), SourcePaint=solid(half_red)),
    "U": dict(Format=F.PaintColrLayers, Layers=[
        dict(Format=F.PaintColrGlyph, Glyph="D"), rectangle]),
    "V": dict(Format=F.PaintComposite, CompositeMode=CompositeMode.SRC_IN,
              BackdropPaint=rectangle, SourcePaint=solid(blue)),
    "W": glyph(solid(half_red), "triangle"),
    "X": sweep(rb, 360, 0),
    "z": dict(Format=F.PaintColrLayers, Layers=[glyph(solid(half_red)), glyph(solid(half_blue))]),
    "b": dict(Format=F.PaintColrLayers, Layers=[
        glyph(dict(Format=F.PaintSolid, PaletteIndex=0xFFFF, Alpha=0.5)),
        glyph(solid(blue), "mark")]),
    "c": linear(dict(Extend=ExtendMode.PAD, ColorStop=[(0, 0xFFFF, 0.5), (1, blue, 0)])),
    "d": dict(Format=F.PaintRotateAroundCenter, angle=90, centerX=100, centerY=200,
              Paint=rectangle),
    "e": affine(rectangle, xx=0, xy=-1, yx=1, yy=0, dx=300, dy=100),
    "f": dict(Format=F.PaintScaleAroundCenter, scaleX=0.5, scaleY=1.5,
              centerX=100, centerY=200, Paint=rectangle),
    "g": affine(rectangle, xx=0.5, yy=1.5, dx=50, dy=-100),
    "h": solid(blue),  # Bounded by its ClipBox alone.
    "i": dict(Format=F.PaintTranslate, dx=-100, dy=100,
              Paint=dict(Format=F.PaintColrGlyph, Glyph="h")),
    "j": dict(Format=F.PaintColrGlyph, Glyph="h"),
    "k": dict(Format=F.PaintColrLayers, Layers=[solid(red), solid(blue)]),
    "l": dict(Format=F.PaintColrGlyph, Glyph="k"),
}
# Mixed resolved alpha intervals, nonconcentric circles and a fractional ClipBox.
for ch, extend in zip("mno", [ExtendMode.PAD, ExtendMode.REPEAT, ExtendMode.REFLECT]):
    stops = [(0.15, 0xFFFF, 0.999), (0.42, 7, 1), (0.68, 8, 0.5), (0.85, 7, 0)]
    if extend != ExtendMode.PAD:
        stops.insert(2, (0.42, 8, 1))
    paints[ch] = dict(Format=F.PaintRadialGradient, ColorLine=dict(Extend=extend, ColorStop=stops),
                      x0=250, y0=300, r0=0, x1=270, y1=320, r1=240)
# Foreground over translucent red. The sloped edge supplies partial coverage.
paints["p"] = dict(Format=F.PaintColrLayers, Layers=[
    glyph(solid(half_red)), glyph(dict(Format=F.PaintSolid, PaletteIndex=0xFFFF, Alpha=0.5), "triangle")])
shapes = {
    "rect": polygon((100, 200), (100, 600), (400, 600), (400, 200)),
    "mark": polygon((450, 200), (450, 600), (550, 600), (550, 200)),
    "triangle": polygon((100, 200), (100, 600), (405, 205)),
}
chars = sorted(set(paints) | {"A", "G", "Y", "Z", "a"})
order = [".notdef", *(c for c in chars if c not in "mnop"), *shapes, *"mnop"]
font = FontBuilder(1000, isTTF=True)
font.setupGlyphOrder(order)
font.setupCharacterMap({ord(c): c for c in chars})
outlines = {name: polygon() for name in order} | shapes | {"G": shapes["rect"]}
font.setupGlyf(outlines)
font.setupHorizontalMetrics({name: (700, getattr(outline, "xMin", 0))
                             for name, outline in outlines.items()})
font.setupHorizontalHeader(ascent=800, descent=-200)
font.setupNameTable(dict(familyName="DokuText COLR Test", styleName="Regular"))
font.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200)
font.setupPost()
font.setupMaxp()
palette = [(1, 0, 0, 1), (0, 0, 1, 1), (1, 0, 0, 128/255),
                                (0, 0, 1, 0), (0, 0, 0, 1), (1, 1, 1, 1), (0, 0, 1, 128/255)]
palette.extend([(37/255, 183/255, 91/255, 1), (213/255, 56/255, 149/255, 1)])
font.font["CPAL"] = buildCPAL([palette, palette], paletteTypes=[0, 2])
clip_boxes = {c: square for c in "BDEHIJKLMNOPQTXc"}
clip_boxes["h"] = clip_boxes["k"] = (100, 200, 400, 600)
clip_boxes.update({c: (13, 17, 593, 587) for c in "mno"})
colr = buildCOLR(paints, version=1, glyphMap=font.font.getReverseGlyphMap(), clipBoxes=clip_boxes)
v0_layers = {
    "A": [("rect", half_red)], "F": [("rect", red)], "Y": [("triangle", half_red)],
    "Z": [("rect", half_red), ("rect", half_blue)], "a": [("rect", 0xFFFF), ("mark", blue)],
}
populateCOLRv0(colr.table, v0_layers, font.font.getReverseGlyphMap())
font.font["COLR"] = colr
font.font.recalcTimestamp = False
font.font["head"].created = font.font["head"].modified = 2082844800
font.save(Path(__file__).with_name("colr.ttf"))
