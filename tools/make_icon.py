"""Generate Nullex Windows icon (src/gui/nullex.ico) and vector logo (src/gui/ui/logo.svg)."""

from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
ICO_PATH = ROOT / "src" / "gui" / "nullex.ico"
SVG_PATH = ROOT / "src" / "gui" / "ui" / "logo.svg"

BG_TILE = (4, 6, 11, 255)
BORDER_TILE = (24, 34, 44, 255)
MINT = (142, 250, 196, 255)

# Exact normalized geometry measured from the minimalist Nullex monogram (100x100 viewport):
# razor-pointed top-left N stem, diagonal to razor-pointed bottom-right N stem, intersected by '/'.
LEFT_STEM = [(14.0, 8.0), (21.5, 17.8), (21.5, 86.0), (14.0, 86.0)]
DIAG_STROKE = [(14.0, 8.0), (21.5, 17.8), (74.5, 85.0), (74.5, 94.0), (67.0, 84.2), (14.0, 17.0)]
RIGHT_STEM = [(67.0, 15.0), (74.5, 15.0), (74.5, 94.0), (67.0, 84.2)]
SLASH_STROKE = [(87.5, 14.5), (92.8, 18.6), (34.5, 87.0), (29.2, 82.9)]


def scale_pts(pts, size: int, pad: float = 0.0) -> list[tuple[float, float]]:
    span = size - 2.0 * pad
    return [(pad + x * span / 100.0, pad + y * span / 100.0) for x, y in pts]


def render_icon(size: int) -> Image.Image:
    ss = 4
    dim = size * ss
    img = Image.new("RGBA", (dim, dim), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)

    margin = dim * 0.035
    radius = dim * 0.22
    draw.rounded_rectangle(
        [margin, margin, dim - margin, dim - margin],
        radius=radius,
        fill=BG_TILE,
        outline=BORDER_TILE,
        width=max(1, int(dim * 0.016)),
    )

    pad = dim * 0.14
    for poly in (LEFT_STEM, RIGHT_STEM, DIAG_STROKE, SLASH_STROKE):
        draw.polygon(scale_pts(poly, dim, pad), fill=MINT)

    return img.resize((size, size), Image.Resampling.LANCZOS)


def write_svg() -> None:
    def fmt(pts) -> str:
        return " ".join(f"{x},{y}" for x, y in pts)

    svg = f"""<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100" fill="none">
  <polygon points="{fmt(LEFT_STEM)}" fill="#8efac4"/>
  <polygon points="{fmt(RIGHT_STEM)}" fill="#8efac4"/>
  <polygon points="{fmt(DIAG_STROKE)}" fill="#8efac4"/>
  <polygon points="{fmt(SLASH_STROKE)}" fill="#8efac4"/>
</svg>
"""
    SVG_PATH.parent.mkdir(parents=True, exist_ok=True)
    SVG_PATH.write_text(svg, encoding="utf-8", newline="\n")


def main() -> None:
    ICO_PATH.parent.mkdir(parents=True, exist_ok=True)
    sizes = [16, 24, 32, 48, 64, 128, 256]
    frames = [render_icon(s) for s in sizes]
    frames[-1].save(
        ICO_PATH,
        format="ICO",
        sizes=[(s, s) for s in sizes],
        append_images=frames[:-1],
    )
    write_svg()
    print(f"Wrote {ICO_PATH} ({len(sizes)} sizes) and {SVG_PATH}")


if __name__ == "__main__":
    main()
