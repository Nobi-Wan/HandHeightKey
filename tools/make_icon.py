# Regenerates src/gui/HandHeightKey.ico (run from the project root: python tools/make_icon.py, needs Pillow)
from PIL import Image, ImageDraw, ImageFilter

BLUE_TOP, BLUE_BOT = (59, 130, 246), (30, 64, 175)
RED = (239, 68, 68)
WHITE = (255, 255, 255)

def gradient_bg(n, radius):
    grad = Image.new("RGBA", (n, n))
    d = ImageDraw.Draw(grad)
    for y in range(n):
        t = y / (n - 1)
        c = tuple(int(BLUE_TOP[i] * (1 - t) + BLUE_BOT[i] * t) for i in range(3)) + (255,)
        d.line([(0, y), (n, y)], fill=c)
    mask = Image.new("L", (n, n), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, n - 1, n - 1], radius=radius, fill=255)
    out = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    out.paste(grad, (0, 0), mask)
    return out

def capsule(d, p0, p1, w, fill):
    d.line([p0, p1], fill=fill, width=int(w))
    for (x, y) in (p0, p1):
        d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=fill)

def hand(d, dy=0, simple=False, fill=WHITE):
    """Raised open hand, palm facing the viewer, on a 1024 canvas."""
    def rr(x0, y0, x1, y1, r):
        d.rounded_rectangle([x0, y0 + dy, x1, y1 + dy], radius=r, fill=fill)
    rr(352, 470, 700, 790, 125)          # palm
    rr(418, 740, 634, 905, 46)           # wrist
    if simple:                           # 3 chunky fingers read better at 16/24 px
        capsule(d, (414, 300 + dy), (414, 560 + dy), 112, fill)
        capsule(d, (527, 250 + dy), (527, 560 + dy), 112, fill)
        capsule(d, (640, 300 + dy), (640, 560 + dy), 112, fill)
        capsule(d, (395, 690 + dy), (262, 548 + dy), 112, fill)
    else:
        capsule(d, (398, 318 + dy), (398, 560 + dy), 86, fill)   # index
        capsule(d, (491, 262 + dy), (491, 560 + dy), 86, fill)   # middle
        capsule(d, (584, 290 + dy), (584, 560 + dy), 86, fill)   # ring
        capsule(d, (668, 372 + dy), (668, 580 + dy), 76, fill)   # little
        capsule(d, (400, 700 + dy), (262, 545 + dy), 92, fill)   # thumb, angled out

def render(n):
    simple = n <= 24
    big = 1024
    img = gradient_bg(big, 150 if simple else 210)
    d = ImageDraw.Draw(img)

    # red trigger line across the hand (drawn first, hand covers the middle part)
    ly = 560 if not simple else 548
    # line thickness grows as the icon shrinks, so it stays visible at every size
    lw = 200 if n <= 16 else 170 if n <= 24 else 120 if n <= 48 else 80
    d.rounded_rectangle([90, ly - lw // 2, 934, ly + lw // 2], radius=lw // 2, fill=RED)

    # hand on its own layer (small sizes: hand shrunk so more of the line shows)
    layer = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    sh = Image.new("L", (big, big), 0)
    hand(ImageDraw.Draw(sh), dy=26, simple=simple, fill=80)
    shadow = Image.new("RGBA", (big, big), (10, 20, 60, 0))
    shadow.putalpha(sh.filter(ImageFilter.GaussianBlur(20)))
    layer.alpha_composite(shadow)
    hand(ImageDraw.Draw(layer), simple=simple)
    if simple:
        k = 0.80
        small = layer.resize((int(big * k), int(big * k)), Image.LANCZOS)
        layer = Image.new("RGBA", (big, big), (0, 0, 0, 0))
        layer.alpha_composite(small, (int(big * (1 - k) / 2), int(big * (1 - k) / 2) + 40))
    img.alpha_composite(layer)

    if not simple:  # up-arrow chevron, top right
        d2 = ImageDraw.Draw(img)
        cx, cy = 836, 260
        for p0, p1 in (((cx - 72, cy + 58), (cx, cy - 14)), ((cx, cy - 14), (cx + 72, cy + 58))):
            capsule(d2, p0, p1, 44, WHITE)
    return img.resize((n, n), Image.LANCZOS)

sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
imgs = [render(n) for n in sizes]
imgs[-1].save("src/gui/HandHeightKey.ico", sizes=[(n, n) for n in sizes], append_images=imgs[:-1])
render(512).save("tools/icon_preview_512.png")
sheet = Image.new("RGBA", (16 + 24 + 32 + 48 + 64 + 128 + 256 + 8 * 10, 276), (240, 240, 240, 255))
x = 10
for n, im in zip(sizes, imgs):
    if n in (20, 40): continue
    sheet.alpha_composite(im, (x, 266 - n)); x += n + 10
dark = Image.new("RGBA", sheet.size, (32, 32, 32, 255)); x = 10
for n, im in zip(sizes, imgs):
    if n in (20, 40): continue
    dark.alpha_composite(im, (x, 266 - n)); x += n + 10
combo = Image.new("RGBA", (sheet.width, sheet.height * 2)); combo.paste(sheet, (0, 0)); combo.paste(dark, (0, sheet.height))
combo.save("tools/icon_sizes_preview.png")
print("ok")

# ---- installer wizard artwork (BMP, several DPI sizes) -> installer/
def wizard_side(w, h):
    img = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(img)
    for y in range(h):
        t = y / (h - 1)
        d.line([(0, y), (w, y)], fill=tuple(int(BLUE_TOP[i] * (1 - t) + BLUE_BOT[i] * t) for i in range(3)))
    n = int(w * 0.78)
    ico = render(n)
    img.paste(ico, ((w - n) // 2, int(h * 0.30)), ico)
    return img

def wizard_small(n):
    img = Image.new("RGB", (n, n), (255, 255, 255))
    ico = render(n)
    img.paste(ico, (0, 0), ico)
    return img

for scale, suffix in ((1.0, "100"), (1.5, "150"), (2.0, "200")):
    wizard_side(int(164 * scale), int(314 * scale)).save(f"installer/wizard_image_{suffix}.bmp")
    wizard_small(int(55 * scale)).save(f"installer/wizard_small_{suffix}.bmp")
print("wizard images ok")
