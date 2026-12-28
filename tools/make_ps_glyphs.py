#!/usr/bin/env python3
"""Draw the patch's own artwork and write it to embedded_art.h, with the layout of the button prompts.

Usage: make_ps_glyphs.py                              write embedded_art.h
       make_ps_glyphs.py --png <dump dir> <out dir>   write the finished prompt textures as PNG

Only needed after changing the art or the layout below: embedded_art.h is in the repository.

The PC game still loads the PlayStation prompt atlas of the console version (at twice the scale) but
never draws from it. At run time glyphs.c copies most prompts from there, following COPIED_CELLS, and adds
what is drawn here: L2/R2 plates, Create, Options, and the symbols and labels of the Controls diagram.
Nothing in embedded_art.h comes from the game.

--png does the same work offline from a tz_dump directory (DumpTextures = 1), to check glyphs.c against or
as a starting point for custom prompts: <crc32>.png in a glyphs folder next to the DLL replaces the texture
with that CRC32.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

XBOX_ATLAS = "74f5352d_512x240"
PS_ATLAS = "8d7a5256_1024x512"
CONTROLS_DIAGRAM = "a5d6e8b6_2560x1440"

FONT = "LiberationSans-Bold.ttf"
TITLE_FONT = "NotoSerif-Regular.ttf"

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


def trigger_plate():
    """Both trigger cells have this size. Kept supersampled: the lettering is added before scaling down."""
    (l, t, r, b), _ = TRIGGER_CELLS[0]
    w, h = r - l, b - t
    return button_plate(w, h, (0.5, 0.5, w - 0.5, h - 0.5), 5)


def trigger(ps_atlas, cell, letters):
    w, h = cell[2] - cell[0], cell[3] - cell[1]
    im = trigger_plate()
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


def scaled_cell(cell, art):
    return art.resize((cell[2] - cell[0], cell[3] - cell[1]), Image.LANCZOS)


def diagram_symbol(name):
    size = (2 * DIAGRAM_BUTTON_RADIUS + 4) * SS
    im = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.ellipse((SS, SS, size - SS, size - SS), fill=(62, 63, 64, 255))
    draw_symbol(d, name, size // 2, size // 2, 14 * SS, 3 * SS + SS // 2)
    return im.resize((size // SS, size // SS), Image.LANCZOS)


def diagram_label(box, background, text, height):
    """The whole box, inclusive of its right and bottom edge: background and lettering."""
    im = Image.new("RGBA", (box[2] - box[0] + 1, box[3] - box[1] + 1), background)
    l, t, r, b = ImageFont.truetype(FONT, 200).getbbox(text)
    w = min(round((r - l) * height / (b - t)), box[2] - box[0] - 2)
    letters = fitted_text(text, w * SS, height * SS, (255, 255, 255, 255)).resize((w, height), Image.LANCZOS)
    im.alpha_composite(letters, ((box[0] + box[2] - w) // 2 - box[0], (box[1] + box[3] - height + 1) // 2 - box[1]))
    return im


def diagram_patches():
    """(left, top, art) in drawing order. Symbols are blended over the diagram, labels are opaque."""
    r = DIAGRAM_BUTTON_RADIUS
    for name, (cx, cy) in DIAGRAM_BUTTONS.items():
        yield cx - r - 2, cy - r - 2, diagram_symbol(name)
    for box, background, text, height in DIAGRAM_LABELS:
        yield box[0], box[1], diagram_label(box, background, text, height)


def make_diagram(dump):
    out = load(dump, CONTROLS_DIAGRAM)
    for x, y, art in diagram_patches():
        out.alpha_composite(art, (x, y))

    # The green guide button becomes a neutral one
    ring = out.crop(DIAGRAM_GUIDE_RING)
    alpha = ring.getchannel("A")
    grey = ring.convert("L")
    out.paste(Image.merge("RGBA", (grey, grey, grey, alpha)), DIAGRAM_GUIDE_RING[:2])
    return out


def title_label():
    """Coverage of "Zestiria Unlocked" for the title menu, at the size and spacing of its other entries.
    The glow and the highlight bar are made at run time."""
    scale, spacing = 4, 3.2
    font = ImageFont.truetype(TITLE_FONT, 43 * scale)
    text = "Zestiria  Unlocked"
    width = sum(font.getlength(c) + spacing * scale for c in text)
    im = Image.new("L", (int(width) + 40, 80 * scale), 0)
    x = 10.0
    for c in text:
        ImageDraw.Draw(im).text((x, 51 * scale), c, font=font, fill=255, anchor="ls")
        x += font.getlength(c) + spacing * scale
    im = im.crop(im.getbbox())
    top = 21
    return im.resize((round(im.width / scale * 1.04), round(im.height / scale)), Image.LANCZOS), top


def runs(values, size):
    """Run-length encoding: a count, then the value's bytes."""
    out = []
    for v in values:
        if out and out[-1][1] == v and out[-1][0] < 255:
            out[-1][0] += 1
        else:
            out.append([1, v])
    return [b for n, v in out for b in ([n] + (list(v) if size > 1 else [v]))]


def c_array(name, data):
    lines = [", ".join(map(str, data[i:i + 32])) for i in range(0, len(data), 32)]
    return f"static const uint8_t {name}[] = {{\n    " + ",\n    ".join(lines) + "\n};\n"


def rgba_art(name, im):
    # Fully transparent pixels carry no colour
    pixels = [p if p[3] else (0, 0, 0, 0) for p in zip(*[iter(im.convert("RGBA").tobytes())] * 4)]
    return c_array(name, runs(pixels, 4))


def rect(box):
    return "{ %d, %d, %d, %d }" % (box[0], box[1], box[2] - box[0], box[3] - box[1])


def write_header(path):
    copied = "".join(f"    {{ {rect(d)}, {rect(s)} }},\n" for d, s in COPIED_CELLS)
    triggers = "".join(f"    {{ {rect(d)}, {rect(s)} }},\n" for d, s in TRIGGER_CELLS)
    plate = trigger_plate()
    create = scaled_cell(CREATE_CELL, menu_button(CREATE_CELL, "CREATE", "create"))
    options = scaled_cell(OPTIONS_CELL, menu_button(OPTIONS_CELL, "OPTIONS", "options"))
    label, label_top = title_label()

    arrays = [rgba_art("art_trigger_plate", plate), rgba_art("art_create", create), rgba_art("art_options", options)]
    patches = []
    for i, (x, y, art) in enumerate(diagram_patches()):
        arrays.append(rgba_art(f"art_diagram_{i}", art))
        patches.append(f"    {{ {{ {x}, {y}, {art.width}, {art.height} }}, art_diagram_{i} }},\n")
    arrays.append(c_array("art_title_label", runs(list(label.tobytes()), 1)))

    path.write_text(f"""/* Generated by tools/make_ps_glyphs.py. Only this project's own drawings: nothing here comes from the game. */
#pragma once

#include <stdint.h>

typedef struct {{ int x, y, w, h; }} ArtRect;
typedef struct {{ ArtRect dst, src; }} ArtCopy;
typedef struct {{ ArtRect dst; const uint8_t *rle; }} ArtPatch;

/* Pictures are run-length encoded: a count, then R, G, B, A (one coverage byte in art_title_label) */

/* Prompt atlas <- the game's PlayStation atlas */
static const ArtCopy art_copied_cells[] = {{
{copied}}};

/* L2/R2: lettering from the PlayStation atlas on our plate, at {SS} times the final size */
#define ART_TRIGGER_SCALE {SS}
#define ART_TRIGGER_TEXT_H {15}
static const ArtCopy art_trigger_cells[] = {{
{triggers}}};

#define ART_CREATE_CELL  {rect(CREATE_CELL)}
#define ART_OPTIONS_CELL {rect(OPTIONS_CELL)}
#define ART_GUIDE_RING   {rect(DIAGRAM_GUIDE_RING)}

#define ART_TITLE_LABEL_W   {label.width}
#define ART_TITLE_LABEL_H   {label.height}
#define ART_TITLE_LABEL_TOP {label_top}

{"".join(arrays)}
static const ArtPatch art_diagram_patches[] = {{
{"".join(patches)}}};
""")


def main():
    if len(sys.argv) == 1:
        path = Path(__file__).resolve().parent.parent / "embedded_art.h"
        write_header(path)
        print(path)
    elif len(sys.argv) == 4 and sys.argv[1] == "--png":
        dump, out = Path(sys.argv[2]), Path(sys.argv[3])
        out.mkdir(parents=True, exist_ok=True)
        for name, make in ((XBOX_ATLAS, make_atlas), (CONTROLS_DIAGRAM, make_diagram)):
            path = out / f"{name.split('_')[0]}.png"
            make(dump).save(path, optimize=True)
            print(path)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
