"""Draws app.ico: a pinned window sitting in front of another one.

Run with Pillow installed:  python resources/make_icon.py
Every size is drawn on its own, snapped to whole pixels, so the small ones
stay sharp in the tray and in title bars.
"""

from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
OVERSAMPLE = 8

BACK = ((52, 104, 200), (28, 62, 140))
FRONT = ((92, 214, 255), (28, 116, 236))
TITLE_BAR = (190, 234, 255, 255)
BACK_BAR = (134, 178, 244, 255)


def gradient(size, box, colors):
    """Diagonal gradient across box, on a transparent canvas of the given size."""
    left, top, right, bottom = (round(v) for v in box)
    width, height = right - left, bottom - top
    across = Image.linear_gradient("L").rotate(90).resize((width, height))
    down = Image.linear_gradient("L").resize((width, height))
    blend = Image.blend(across, down, 0.65)
    fill = Image.composite(
        Image.new("RGB", (width, height), colors[1]), Image.new("RGB", (width, height), colors[0]), blend
    )
    canvas = Image.new("RGBA", (size, size))
    canvas.paste(fill, (left, top))
    return canvas


def draw_window(canvas, box, radius, bar, colors, bar_color):
    size = canvas.width
    mask = Image.new("L", (size, size))
    ImageDraw.Draw(mask).rounded_rectangle((box[0], box[1], box[2] - 1, box[3] - 1), radius, fill=255)
    window = gradient(size, box, colors)
    ImageDraw.Draw(window).rectangle((box[0], box[1], box[2], box[1] + bar - 1), fill=bar_color)
    window.putalpha(ImageChops.multiply(window.getchannel("A"), mask))
    canvas.alpha_composite(window)
    return mask


def draw_pin(canvas, center, height):
    """A white pushpin, leaning to the right."""
    size = canvas.width
    layer = Image.new("RGBA", (size, size))
    draw = ImageDraw.Draw(layer)
    cx, cy = center
    u = height / 100

    def box(x0, y0, x1, y1, radius):
        draw.rounded_rectangle((cx + x0 * u, cy + y0 * u, cx + x1 * u, cy + y1 * u), radius * u, fill="white")

    box(-25, -50, 25, -37, 6)
    draw.polygon(
        [(cx + x * u, cy + y * u) for x, y in [(-16, -40), (16, -40), (20, -4), (-20, -4)]], fill="white"
    )
    box(-33, -7, 33, 7, 7)
    draw.polygon([(cx + x * u, cy + y * u) for x, y in [(-4.5, 5), (4.5, 5), (0, 52)]], fill="white")
    canvas.alpha_composite(layer.rotate(-35, Image.Resampling.BICUBIC, center=center))


def draw_icon(size):
    full = size * OVERSAMPLE
    canvas = Image.new("RGBA", (full, full))

    def snap(fraction):
        return round(fraction * size) * OVERSAMPLE

    radius = max(2, size * 0.085) * OVERSAMPLE
    bar = max(2, round(size * 0.12)) * OVERSAMPLE
    back = (snap(0.03), snap(0.34), snap(0.72), snap(0.95))
    front = (snap(0.24), snap(0.06), snap(0.97), snap(0.72))

    back_mask = draw_window(canvas, back, radius, bar, BACK, BACK_BAR)

    # The front window's shadow falls only on the window behind it.
    shadow = Image.new("L", (full, full))
    drop = size * 0.025 * OVERSAMPLE
    ImageDraw.Draw(shadow).rounded_rectangle(
        (front[0] - drop, front[1], front[2], front[3] + 2 * drop), radius, fill=150
    )
    shadow = shadow.filter(ImageFilter.GaussianBlur(size * 0.025 * OVERSAMPLE))
    layer = Image.new("RGBA", (full, full), (4, 12, 40, 0))
    layer.putalpha(ImageChops.multiply(shadow, back_mask))
    canvas.alpha_composite(layer)

    draw_window(canvas, front, radius, bar, FRONT, TITLE_BAR)
    if size >= 32:
        body = ((front[0] + front[2]) / 2, (front[1] + bar + front[3]) / 2)
        draw_pin(canvas, body, (front[3] - front[1] - bar) * 0.82)
    return canvas.resize((size, size), Image.Resampling.BOX)


def main():
    icons = [draw_icon(size) for size in SIZES]
    icons[-1].save(
        Path(__file__).with_name("app.ico"),
        sizes=[(size, size) for size in SIZES],
        append_images=icons[:-1],
    )


if __name__ == "__main__":
    main()
