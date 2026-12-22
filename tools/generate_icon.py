#!/usr/bin/env python3
"""Generate the assets/ icon set for the spectrum analyzer.

The design is drawn from scratch on a 1024-unit canvas: a dark rounded tile,
five cyan spectrum bars, and a warm peak-hold trace.  Every ICO frame is
rendered independently at 4x supersampling so the small sizes stay legible.
Only Pillow and NumPy are needed to regenerate the checked-in assets:

    python tools/generate_icon.py
"""
from __future__ import annotations

import io
import struct
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
ICO_SIZES = (16, 24, 32, 48, 64, 128, 256)

# Design-space geometry (1024 x 1024).
TOP = np.array([11.0, 27.0, 44.0], dtype=np.float32)
BOTTOM = np.array([5.0, 10.0, 19.0], dtype=np.float32)
BAR_TOP_COLOR = np.array([92.0, 232.0, 255.0], dtype=np.float32)
BAR_BOTTOM_COLOR = np.array([0.0, 142.0, 229.0], dtype=np.float32)
BAR_WIDTH = 104.0
BAR_RADIUS = 40.0
BAR_BASE = 790.0
# (left x, top y): a rising, then falling, equalizer silhouette.
BARS = ((148.0, 610.0), (304.0, 480.0), (460.0, 220.0), (616.0, 370.0), (772.0, 560.0))
# Peak-hold trace floating above the bars; the third point is the main peak.
TRACE_POINTS = ((200.0, 515.0), (356.0, 365.0), (512.0, 105.0), (668.0, 260.0), (824.0, 455.0))


def _rgba(rgb: np.ndarray) -> Image.Image:
    return Image.fromarray(np.clip(rgb + 0.5, 0, 255).astype(np.uint8), "RGB").convert("RGBA")


def render(size: int) -> Image.Image:
    """Render one icon frame at `size` pixels, returning RGBA."""
    ss = 2 if size >= 512 else 4
    side = size * ss
    u = side / 1024.0  # design unit -> pixels in this supersampled canvas

    def p(value: float) -> float:
        return value * u

    yy, xx = np.mgrid[0:side, 0:side].astype(np.float32)
    dx, dy = xx / u, yy / u

    # Vertical navy gradient.
    t = (yy / (side - 1))[..., None]
    rgb = TOP * (1.0 - t) + BOTTOM * t

    # Soft radial glow behind the bars.
    glow = np.exp(-(((dx - 512.0) ** 2 + (dy - 450.0) ** 2) / (2.0 * 265.0 ** 2)))
    rgb = rgb + glow[..., None] * np.array([0.0, 36.0, 56.0], dtype=np.float32)
    img = _rgba(rgb)

    # Clip everything to a rounded tile.  Alpha is applied again at the end so
    # drawing helpers below cannot accidentally paint outside the tile.
    tile_mask = Image.new("L", (side, side), 0)
    ImageDraw.Draw(tile_mask).rounded_rectangle(
        [p(34.0), p(34.0), p(990.0), p(990.0)], radius=p(220.0), fill=255
    )

    # Cyan bloom behind the bars.
    halo = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    hd = ImageDraw.Draw(halo)
    for x0, top in BARS:
        hd.rounded_rectangle(
            [p(x0 - 16.0), p(top - 16.0), p(x0 + BAR_WIDTH + 16.0), p(BAR_BASE + 14.0)],
            radius=p(BAR_RADIUS + 16.0),
            fill=(0, 183, 255, 125),
        )
    halo = halo.filter(ImageFilter.GaussianBlur(radius=p(26.0)))
    img = Image.alpha_composite(img, halo)

    # Cyan bars with a light-top / deeper-bottom gradient.
    bars_mask = Image.new("L", (side, side), 0)
    bd = ImageDraw.Draw(bars_mask)
    for x0, top in BARS:
        bd.rounded_rectangle(
            [p(x0), p(top), p(x0 + BAR_WIDTH), p(BAR_BASE)], radius=p(BAR_RADIUS), fill=255
        )
    bt = np.clip((dy - 195.0) / (BAR_BASE - 195.0), 0.0, 1.0)[..., None]
    bar_rgb = BAR_TOP_COLOR * (1.0 - bt) + BAR_BOTTOM_COLOR * bt
    # A slight warm bounce near the bottom gives the blue more depth.
    bar_rgb[..., 0] += bt[..., 0] * 8.0
    img.paste(_rgba(bar_rgb), (0, 0), bars_mask)

    # Bright rounded caps, the same visual cue as the live bars in the app.
    if size >= 32:
        caps = Image.new("RGBA", (side, side), (0, 0, 0, 0))
        cd = ImageDraw.Draw(caps)
        cap_h = max(17.0 * u, 5.2)
        for x0, top in BARS:
            inset = p(13.0)
            cd.rounded_rectangle(
                [p(x0) + inset, p(top) + p(10.0), p(x0 + BAR_WIDTH) - inset, p(top) + p(10.0) + cap_h],
                radius=cap_h / 2.0,
                fill=(200, 248, 255, 200),
            )
        img = Image.alpha_composite(img, caps)

    # Warm peak-hold trace with round joins/caps and a soft glow.
    line_w = max(22.0 * u, 1.45 * ss)
    radius = max(24.0 * u, 0.95 * ss)
    points = [(p(x), p(y)) for x, y in TRACE_POINTS]
    trace_glow = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    tg = ImageDraw.Draw(trace_glow)
    glow_w = max(38.0 * u, 2.6 * ss)
    tg.line(points, fill=(255, 110, 70, 125), width=max(1, round(glow_w)), joint="curve")
    for x, y in points:
        rr = radius + glow_w * 0.22
        tg.ellipse([x - rr, y - rr, x + rr, y + rr], fill=(255, 110, 70, 125))
    trace_glow = trace_glow.filter(ImageFilter.GaussianBlur(radius=max(1.0, p(10.0))))
    img = Image.alpha_composite(img, trace_glow)

    trace = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    td = ImageDraw.Draw(trace)
    td.line(points, fill=(255, 132, 90, 255), width=max(1, round(line_w)), joint="curve")
    for x, y in points:
        td.ellipse([x - radius, y - radius, x + radius, y + radius], fill=(255, 190, 112, 255))
    img = Image.alpha_composite(img, trace)

    # Thin cool rim for crisp separation from light and dark backgrounds.
    if size >= 32:
        rim = Image.new("RGBA", (side, side), (0, 0, 0, 0))
        rm = max(round(8.0 * u), ss)
        ImageDraw.Draw(rim).rounded_rectangle(
            [p(43.0), p(43.0), p(981.0), p(981.0)],
            radius=p(214.0),
            outline=(47, 101, 132, 255),
            width=rm,
        )
        img = Image.alpha_composite(img, rim)

    img.putalpha(tile_mask)
    if img.size != (size, size):
        img = img.resize((size, size), Image.Resampling.LANCZOS)
    return img


def write_ico(frames: list[Image.Image], path: Path) -> None:
    """Write a multi-resolution ICO whose frames are embedded RGBA PNGs."""
    blobs: list[bytes] = []
    for frame in frames:
        buf = io.BytesIO()
        frame.save(buf, format="PNG", optimize=True)
        blobs.append(buf.getvalue())

    header = struct.pack("<HHH", 0, 1, len(frames))
    offset = len(header) + 16 * len(frames)
    entries = bytearray()
    for frame, blob in zip(frames, blobs):
        w = 0 if frame.width == 256 else frame.width
        h = 0 if frame.height == 256 else frame.height
        entries += struct.pack("<BBBBHHII", w, h, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    path.write_bytes(header + bytes(entries) + b"".join(blobs))


def main() -> None:
    ASSETS.mkdir(exist_ok=True)
    frames = {size: render(size) for size in ICO_SIZES}
    write_ico([frames[size] for size in ICO_SIZES], ASSETS / "spectrum.ico")
    render(256).save(ASSETS / "spectrum-256.png", format="PNG", optimize=True)
    render(512).save(ASSETS / "spectrum-512.png", format="PNG", optimize=True)
    print("wrote assets/spectrum.ico", ", ".join(f"{s}px" for s in ICO_SIZES))
    print("wrote assets/spectrum-256.png and assets/spectrum-512.png")


if __name__ == "__main__":
    main()
