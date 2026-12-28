#!/usr/bin/env python3
"""Build the PlayStation button-prompt textures in glyphs/ from the game's own textures.

Usage: make_ps_glyphs.py <dump dir> [output dir]

<dump dir> is the tz_dump directory written by the patch with DumpTextures = 1. The PC game
still loads the PlayStation prompt atlas of the console version (at twice the scale) but
never draws from it, so most of the art is copied from there. L2/R2, Create and Options are
drawn here, as the console atlas has them in other shapes or not at all.

Each output is named after the CRC32 of the texture it replaces and has the same size.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

XBOX_ATLAS = "74f5352d_512x240"
PS_ATLAS = "8d7a5256_1024x512"
CONTROLS_DIAGRAM = "a5d6e8b6_2560x1440"

FONT = "LiberationSans-Bold.ttf"

# Colours of the console atlas
FACE = (51, 52, 51, 255)
RIM = (148, 142, 123, 255)
SHADOW = (20, 20, 20, 170)
LABEL = (240, 240, 235, 255)

# --- Cells, as (left, top, right, bottom) in the Xbox atlas / the PlayStation atlas ---
COPIED_CELLS = [
    ((0, 0, 38, 38), (240, 0, 316, 76)),       # A  -> Cross
    ((40, 0, 78, 38), (0, 0, 76, 76)),         # B  -> Circle
    ((80, 0, 118, 38), (80, 0, 156, 76)),      # X  -> Square
    ((120, 0, 158, 38), (160, 0, 236, 76)),    # Y  -> Triangle
    ((272, 0, 318, 28), (736, 0, 828, 56)),    # RB -> R1
    ((366, 0, 412, 28), (544, 0, 636, 56)),    # LB -> L1
    # D-pad: none, up, down, right, left, left+right, up+down
    ((3, 42, 41, 80), (0, 78, 84, 162)),
    ((48, 42, 86, 80), (96, 78, 180, 162)),
    ((98, 42, 136, 80), (192, 78, 276, 162)),
    ((147, 42, 185, 80), (288, 78, 372, 162)),
    ((193, 42, 231, 80), (384, 78, 468, 162)),
    ((240, 42, 278, 80), (480, 78, 564, 162)),
    ((289, 42, 327, 80), (576, 78, 660, 162)),
    # All 30 stick pictures, including L3/R3: the same grid in both atlases
    ((0, 86, 480, 232), (0, 172, 960, 464)),
]
TRIGGER_CELLS = [
    ((332, 1, 356, 36), (846, 8, 910, 46)),    # RT -> R2, lettering from the console atlas
    ((428, 1, 452, 36), (654, 8, 718, 46)),    # LT -> L2
]
CREATE_CELL = (170, 2, 208, 39)                # Back
OPTIONS_CELL = (212, 2, 258, 39)               # Start

# --- Controls screen diagram: centres and radius of the face buttons, label boxes ---
DIAGRAM_BUTTONS = {
    "cross": (1516, 659), "circle": (1571, 604), "square": (1461, 604), "triangle": (1516, 549),
}
DIAGRAM_BUTTON_RADIUS = 28
DIAGRAM_GREY, DIAGRAM_BLACK = (101, 102, 101, 255), (5, 6, 8, 255)
DIAGRAM_LABELS = [
    # (box holding the old label, background, new label, its height)
    ((1033, 422, 1059, 438), DIAGRAM_GREY, "L2", 13),
    ((1033, 453, 1061, 469), DIAGRAM_GREY, "L1", 13),
    ((1502, 422, 1532, 438), DIAGRAM_GREY, "R2", 13),
    ((1502, 453, 1532, 469), DIAGRAM_GREY, "R1", 13),
    ((1161, 588, 1217, 604), DIAGRAM_BLACK, "CREATE", 11),
    ((1318, 588, 1374, 604), DIAGRAM_BLACK, "OPTIONS", 11),
]
DIAGRAM_GUIDE_RING = (1232, 507, 1298, 573)
SYMBOL_COLOURS = {
    "cross": (124, 160, 228), "circle": (221, 84, 104), "square": (226, 150, 214), "triangle": (64, 214, 178),
}

SS = 8  # supersampling for drawn art


def load(dump, name):
    path = dump / f"{name}.dds"
    if not path.is_file():
        sys.exit(f"missing {path}: run test_glyph_dump.txt with DumpTextures = 1")
    return Image.open(path).convert("RGBA")


def replace(dst, box, art):
    """Put art in place of everything inside box (which is cleared, not blended over)."""
    dst.paste(art.resize((box[2] - box[0], box[3] - box[1]), Image.LANCZOS), box[:2])


def fitted_text(text, width, height, colour, outline=0):
    """Text stretched to exactly width x height (supersampled pixels)."""
    font = ImageFont.truetype(FONT, 200)
    left, top, right, bottom = font.getbbox(text, stroke_width=outline)
    im = Image.new("RGBA", (right - left, bottom - top), colour[:3] + (0,))
    ImageDraw.Draw(im).text((-left, -top), text, font=font, fill=colour, stroke_width=outline, stroke_fill=SHADOW)
    return im.resize((width, height), Image.LANCZOS)


def button_plate(width, height, box, radius):
    """A dark button with a tan rim and soft edge, like the console atlas. Units: final pixels."""
    im = Image.new("RGBA", (width * SS, height * SS), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    x0, y0, x1, y1 = (int(v * SS) for v in box)
    d.rounded_rectangle((x0, y0, x1, y1), int(radius * SS), fill=SHADOW)
    i = int(0.6 * SS)
    d.rounded_rectangle((x0 + i, y0 + i, x1 - i, y1 - i), int((radius - 0.6) * SS), fill=FACE, outline=RIM, width=int(1.4 * SS))
    return im


def trigger(ps_atlas, cell, letters):
    w, h = cell[2] - cell[0], cell[3] - cell[1]
    im = button_plate(w, h, (0.5, 0.5, w - 0.5, h - 0.5), 5)
    text = ps_atlas.crop(letters).resize(((w - 5) * SS, 15 * SS), Image.LANCZOS)
    im.alpha_composite(text, (5 * SS // 2, (h * SS - text.height) // 2))
    return im


def menu_button(cell, label, icon):
    w, h = cell[2] - cell[0], cell[3] - cell[1]
    pw = 20
    im = button_plate(w, h, ((w - pw) / 2, 16, (w + pw) / 2, h - 0.5), 5)
    im.alpha_composite(fitted_text(label, w * SS, 14 * SS, LABEL, outline=22), (0, 0))
    d = ImageDraw.Draw(im)
    cx, cy, lw = w / 2, (16 + h - 0.5) / 2, int(1.6 * SS)
    if icon == "options":
        lines = [((cx - 5, cy + dy), (cx + 5, cy + dy)) for dy in (-4, 0, 4)]
    else:
        lines = [((cx, cy + 1), (cx, cy - 5)), ((cx - 3, cy + 3), (cx - 6, cy - 3)), ((cx + 3, cy + 3), (cx + 6, cy - 3))]
    for a, b in lines:
        d.line([tuple(int(v * SS) for v in p) for p in (a, b)], fill=LABEL, width=lw)
    return im


def make_atlas(dump):
    out, ps = load(dump, XBOX_ATLAS), load(dump, PS_ATLAS)
    for dst, src in COPIED_CELLS:
        replace(out, dst, ps.crop(src))
    for dst, letters in TRIGGER_CELLS:
        replace(out, dst, trigger(ps, dst, letters))
    replace(out, CREATE_CELL, menu_button(CREATE_CELL, "CREATE", "create"))
    replace(out, OPTIONS_CELL, menu_button(OPTIONS_CELL, "OPTIONS", "options"))
    return out


def draw_symbol(d, name, cx, cy, r, width):
    colour = SYMBOL_COLOURS[name] + (255,)
    if name == "circle":
        d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=colour, width=width)
    elif name == "square":
        r *= 0.88
        d.rectangle((cx - r, cy - r, cx + r, cy + r), outline=colour, width=width)
    elif name == "cross":
        r *= 0.88
        d.line((cx - r, cy - r, cx + r, cy + r), fill=colour, width=width)
        d.line((cx - r, cy + r, cx + r, cy - r), fill=colour, width=width)
    else:
        pts = [(cx, cy - r * 1.15), (cx + r * 1.1, cy + r * 0.75), (cx - r * 1.1, cy + r * 0.75)]
        d.line(pts + pts[:2], fill=colour, width=width, joint="curve")


def make_diagram(dump):
    out = load(dump, CONTROLS_DIAGRAM)
    d = ImageDraw.Draw(out)

    r = DIAGRAM_BUTTON_RADIUS
    size = (2 * r + 4) * SS
    for name, (cx, cy) in DIAGRAM_BUTTONS.items():
        im = Image.new("RGBA", (size, size), (0, 0, 0, 0))
        di = ImageDraw.Draw(im)
        mid = size // 2
        di.ellipse((SS, SS, size - SS, size - SS), fill=(62, 63, 64, 255))
        draw_symbol(di, name, mid, mid, 14 * SS, 3 * SS + SS // 2)
        im = im.resize((2 * r + 4, 2 * r + 4), Image.LANCZOS)
        out.alpha_composite(im, (cx - r - 2, cy - r - 2))

    for box, background, text, height in DIAGRAM_LABELS:
        d.rectangle(box, fill=background)
        font = ImageFont.truetype(FONT, 200)
        l, t, rgt, b = font.getbbox(text)
        w = min(round((rgt - l) * height / (b - t)), box[2] - box[0] - 2)
        im = fitted_text(text, w * SS, height * SS, (255, 255, 255, 255)).resize((w, height), Image.LANCZOS)
        out.alpha_composite(im, ((box[0] + box[2] - w) // 2, (box[1] + box[3] - height + 1) // 2))

    # The green guide button becomes a neutral one
    ring = out.crop(DIAGRAM_GUIDE_RING)
    alpha = ring.getchannel("A")
    grey = ring.convert("L")
    out.paste(Image.merge("RGBA", (grey, grey, grey, alpha)), DIAGRAM_GUIDE_RING[:2])
    return out


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    dump = Path(sys.argv[1])
    out = Path(sys.argv[2]) if len(sys.argv) == 3 else Path(__file__).resolve().parent.parent / "glyphs"
    out.mkdir(parents=True, exist_ok=True)
    for name, make in ((XBOX_ATLAS, make_atlas), (CONTROLS_DIAGRAM, make_diagram)):
        path = out / f"{name.split('_')[0]}.png"
        make(dump).save(path, optimize=True)
        print(path)


if __name__ == "__main__":
    main()
