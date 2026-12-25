"""Draws taw's icon: a dark terminal tile with a block waveform and a playhead.

    python assets/make_icon.py

Writes assets/taw.ico with every size Windows asks for; assets/taw.rc puts it in taw.exe. Each
size is drawn on its own pixel grid, so the bars stay sharp at 16 px instead of being a blurred
shrink of the big one.
"""
from pathlib import Path
from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
TILE = (20, 22, 27, 255)
EDGE = (58, 62, 72, 255)
BAR = (255, 176, 0, 255)       # amber
HEAD = (240, 240, 240, 255)    # the playhead bar
HEIGHTS = [0.34, 0.72, 1.0, 0.56, 0.24]  # share of the tallest bar; the middle one is the playhead
SS = 8  # supersampling, for the tile's round corners only


def draw(size: int) -> Image.Image:
    big = Image.new("RGBA", (size * SS, size * SS), (0, 0, 0, 0))
    d = ImageDraw.Draw(big)
    edge = max(1, round(size / 48)) * SS
    d.rounded_rectangle([0, 0, size * SS - 1, size * SS - 1], radius=round(size * 0.19 * SS),
                        fill=TILE, outline=EDGE, width=edge)
    img = big.resize((size, size), Image.LANCZOS)

    # Bars sit on whole pixels: width w, gap g, centred.
    d = ImageDraw.Draw(img)
    n = len(HEIGHTS)
    w = max(2, round(size * 0.105))
    g = max(1, round(size * 0.06))
    total = n * w + (n - 1) * g
    x0 = (size - total) // 2
    tallest = round(size * 0.62)
    for i, h in enumerate(HEIGHTS):
        bh = max(2, round(tallest * h))
        if (size - bh) % 2:  # keep it centred on the pixel grid
            bh += 1
        x = x0 + i * (w + g)
        y = (size - bh) // 2
        d.rectangle([x, y, x + w - 1, y + bh - 1], fill=HEAD if i == n // 2 else BAR)
    return img


def main() -> None:
    out = Path(__file__).parent
    images = {s: draw(s) for s in SIZES}
    images[256].save(out / "taw.ico", sizes=[(s, s) for s in SIZES],
                     append_images=[images[s] for s in SIZES if s != 256])
    print("wrote", out / "taw.ico")


if __name__ == "__main__":
    main()
