"""Draw the Core Critical Mod Studio icon: the reactor mark with one plate still a wireframe.

Needs Pillow. Run: python make_icon.py Assets
"""
import sys
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter

CANVAS = 1024                      # every size is drawn here, then reduced
SIZES = (16, 24, 32, 48, 64, 128, 256)
BACKGROUND = (17, 22, 24, 255)     # the launcher mark's background
AMBER_LIGHT, AMBER_DARK = (255, 196, 70), (205, 108, 36)
WIRE = (255, 178, 64, 255)
CENTRE = CANVAS / 2


def reactor_plate(left, top, gap, core):
    """Corner points and mask of one plate, with the round core cut out."""
    outer_x, flat_x = 24, 262      # where the sloped side meets the gap and the flat edge
    flat_y = 56
    points = [(outer_x, CENTRE - gap), (flat_x, flat_y), (CENTRE - gap, flat_y),
              (CENTRE - gap, CENTRE - gap)]
    if not left:
        points = [(CANVAS - x, y) for x, y in points]
    if not top:
        points = [(x, CANVAS - y) for x, y in points]
    mask = Image.new("L", (CANVAS, CANVAS))
    draw = ImageDraw.Draw(mask)
    draw.polygon(points, fill=255)
    draw.ellipse([CENTRE - core, CENTRE - core, CENTRE + core, CENTRE + core], fill=0)
    return mask


def amber():
    """The mark's amber: light at the top, darker at the bottom of each half."""
    shade = Image.new("RGB", (1, CANVAS))
    for y in range(CANVAS):
        t = (y % (CANVAS // 2)) / (CANVAS / 2)
        shade.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(AMBER_LIGHT, AMBER_DARK)))
    return shade.resize((CANVAS, CANVAS)).convert("RGBA")


def draw_icon(size):
    small = size <= 32             # thin lines vanish at small sizes, so draw them thicker
    gap = 50 if small else 42
    core = 176
    line = {16: 88, 24: 72, 32: 62, 48: 46, 64: 38}.get(size, 22)
    image = Image.new("RGBA", (CANVAS, CANVAS))
    ImageDraw.Draw(image).rounded_rectangle([0, 0, CANVAS - 1, CANVAS - 1], 150, fill=BACKGROUND)
    fill = amber()
    for left, top in ((True, True), (False, True), (True, False)):
        image.paste(fill, (0, 0), reactor_plate(left, top, gap, core))

    plate = reactor_plate(False, False, gap, core)
    shrink = plate
    for _ in range(line // 2):     # a 3-pixel filter takes one pixel off every side
        shrink = shrink.filter(ImageFilter.MinFilter(3))
    outline = ImageChops.subtract(plate, shrink)
    if size >= 48:                 # mesh lines and points, as in a model editor
        mesh = Image.new("L", (CANVAS, CANVAS))
        draw = ImageDraw.Draw(mesh)
        arc = CENTRE + core * 0.7071
        corners = [(CANVAS - 262, CANVAS - 56), (CANVAS - 30, CENTRE + gap + 8)]
        for corner in corners:
            draw.line([(arc, arc), corner], fill=255, width=max(12, line // 2 + 4))
        outline = ImageChops.lighter(outline, ImageChops.multiply(mesh, plate))
        tint = Image.new("RGBA", (CANVAS, CANVAS), WIRE)
        image.paste(tint, (0, 0), shrink.point(lambda v: v * 30 // 255))
    image.paste(Image.new("RGBA", (CANVAS, CANVAS), WIRE), (0, 0), outline)
    return image.resize((size, size), Image.LANCZOS)


if __name__ == "__main__":
    folder = Path(sys.argv[1])
    icons = [draw_icon(size) for size in SIZES]
    icons[-1].save(folder / "app-icon.ico", sizes=[(s, s) for s in SIZES], append_images=icons[:-1])
    draw_icon(128).save(folder / "app-mark.png")   # the title bar's picture
