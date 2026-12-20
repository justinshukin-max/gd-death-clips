"""Draws the 20 demon tier faces for the More Demons mod.

Outputs (UHD size; Geode makes the HD/SD copies):
  tierNN_btn_001.png   160x180  face + tier name   (level browser)
  tierNN_btn2_001.png  178x218  face + "Name/Demon" (level page)
  tierNN_icon_001.png   80x80   face only          (info popup / buttons)
"""
import math, random, sys, os
import cairocffi as cairo

OUT = sys.argv[1] if len(sys.argv) > 1 else "out"
os.makedirs(OUT, exist_ok=True)

def hexc(h, a=1.0):
    h = h.lstrip("#")
    return (int(h[0:2], 16) / 255, int(h[2:4], 16) / 255, int(h[4:6], 16) / 255, a)

# name, face inner, face outer, horn color, horn type, eye color, eye type, mouth, extras, aura
TIERS = [
    ("Infernal",     "#ff7a2e", "#a81d0a", "#f4f1ea", "classic", "#ffe14a", "angry",   "teeth",  ["embers"],                 None),
    ("Abyssal",      "#2a8fa8", "#0b2d4a", "#14374f", "long",    "#5ff7ff", "angry",   "teeth",  ["drips"],                  None),
    ("Hellfire",     "#ffb02e", "#d23b00", "#1d1210", "classic", "#fffbe0", "angry",   "jagged", ["flames"],                 "#ff6a00"),
    ("Cursed",       "#a35ad6", "#3e1466", "#e8dcc0", "ram",     "#7dff4f", "angry",   "stitch", ["runes"],                  None),
    ("Wraith",       "#cfd9e8", "#58667d", "#8d99ad", "spikes",  "#e9fbff", "hollow",  "void",   ["mist"],                   "#b6d4ff"),
    ("Phantom",      "#f1e8ff", "#9b85c9", "#2a1f3d", "long",    "#ff2e4d", "angry",   "grin",   [],                         "#c9a6ff"),
    ("Nightmare",    "#55225f", "#12041a", "#d1162c", "long",    "#ff1f3a", "angry",   "jagged", ["cracks"],                 "#7a0c2e"),
    ("Calamity",     "#e2343b", "#5a0710", "#f2c14b", "ram",     "#ff9b1f", "angry",   "teeth",  ["lava"],                   None),
    ("Cataclysm",    "#7a1212", "#1c0303", "#2a2a2a", "crownspikes", "#ffd21f", "angry", "jagged", ["lava", "flames"],      "#ff3d00"),
    ("Apocalypse",   "#3a0d0d", "#050101", "#b3121f", "quad",    "#ff2a1a", "three",   "teeth",  ["flames", "cracks"],       "#ff1a00"),
    ("Ascended",     "#ffe58a", "#c48a12", "#fffdf2", "classic", "#4fc3ff", "angry",   "grin",   ["halo"],                   "#fff1a8"),
    ("Supreme",      "#8a3ad1", "#2b0a52", "#ffd24a", "classic", "#ffd24a", "angry",   "teeth",  ["crown"],                  "#ffcf3a"),
    ("Void",         "#141018", "#000000", "#0a0a0a", "long",    "#ffffff", "void",    "void",   ["swirl"],                  "#8a2cff"),
    ("Eldritch",     "#3f7a3a", "#0d2410", "#1b3b19", "tentacle","#e7ff3a", "three",   "jagged", ["runes"],                  "#5cff6a"),
    ("Cosmic",       "#4b3bd6", "#0c0838", "#d9e2ff", "long",    "#ffffff", "star",    "teeth",  ["stars"],                  "#7a5cff"),
    ("Singularity",  "#121212", "#000000", "#ff9d2e", "spikes",  "#ffffff", "cyclops", "void",   ["ring"],                   "#ff8a1a"),
    ("Eternal",      "#bff8ff", "#2aa6c4", "#e9feff", "crystal", "#00e5ff", "angry",   "grin",   ["halo", "ring"],           "#7ef3ff"),
    ("Transcendent", "#ffffff", "#9a6cff", "#f2fbff", "crystal", "#ffffff", "angry",   "grin",   ["prism"],                  "#ff9cf2"),
    ("Omnipotent",   "#fffaf0", "#e0b43a", "#fff3c4", "crownspikes", "#ffb300", "three", "teeth", ["halo", "rays"],         "#ffe27a"),
    ("Impossible",   "#1a1a1a", "#000000", "#f5f5f5", "broken",  "#ff0033", "glitch",  "jagged", ["cracks", "glitch"],       "#ff0033"),
]

OUTLINE = (0, 0, 0, 1)

def rgba(ctx, c):
    ctx.set_source_rgba(*c)

def stroke_fill(ctx, fill, lw=5, outline=OUTLINE):
    rgba(ctx, fill); ctx.fill_preserve()
    rgba(ctx, outline); ctx.set_line_width(lw); ctx.stroke()

def radial(cx, cy, r, inner, outer):
    g = cairo.RadialGradient(cx - r * 0.3, cy - r * 0.35, r * 0.1, cx, cy, r)
    g.add_color_stop_rgba(0, *inner)
    g.add_color_stop_rgba(1, *outer)
    return g

def aura(ctx, cx, cy, r, color, strength=1.0):
    c = hexc(color)
    g = cairo.RadialGradient(cx, cy, r * 0.8, cx, cy, r * 1.55)
    g.add_color_stop_rgba(0, c[0], c[1], c[2], 0.75 * strength)
    g.add_color_stop_rgba(1, c[0], c[1], c[2], 0)
    ctx.set_source(g)
    ctx.arc(cx, cy, r * 1.6, 0, 2 * math.pi); ctx.fill()

# ---------------- horns ----------------
def horn(ctx, base_x, base_y, tip_x, tip_y, width, bend, color, lw=4.5):
    """One curved horn from a base on the head to a tip. bend>0 curves outward."""
    dx, dy = tip_x - base_x, tip_y - base_y
    nx, ny = -dy, dx
    L = math.hypot(nx, ny) or 1
    nx, ny = nx / L, ny / L
    mx, my = base_x + dx * 0.5 + nx * bend, base_y + dy * 0.5 + ny * bend
    ctx.move_to(base_x - nx * width, base_y - ny * width)
    ctx.curve_to(mx - nx * width * 0.6, my - ny * width * 0.6, mx - nx * width * 0.2, my - ny * width * 0.2, tip_x, tip_y)
    ctx.curve_to(mx + nx * width * 0.2, my + ny * width * 0.2, mx + nx * width * 0.6, my + ny * width * 0.6, base_x + nx * width, base_y + ny * width)
    ctx.close_path()
    c = hexc(color)
    g = cairo.LinearGradient(base_x, base_y, tip_x, tip_y)
    g.add_color_stop_rgba(0, c[0] * 0.72, c[1] * 0.72, c[2] * 0.72, 1)
    g.add_color_stop_rgba(1, min(1, c[0] * 1.1 + 0.08), min(1, c[1] * 1.1 + 0.08), min(1, c[2] * 1.1 + 0.08), 1)
    ctx.set_source(g); ctx.fill_preserve()
    rgba(ctx, OUTLINE); ctx.set_line_width(lw); ctx.set_line_join(cairo.LINE_JOIN_ROUND); ctx.stroke()

def draw_horns(ctx, cx, cy, R, kind, color):
    s = R / 50.0
    pairs = []
    if kind == "classic":
        pairs = [(-0.62, -0.62, -1.08, -1.35, 9, -10)]
    elif kind == "long":
        pairs = [(-0.55, -0.7, -1.25, -1.62, 8, -14)]
    elif kind == "ram":
        pairs = [(-0.7, -0.6, -1.42, -0.55, 10, 26), (-0.4, -0.85, -0.55, -1.38, 6, -4)]
    elif kind == "spikes":
        pairs = [(-0.45, -0.85, -0.7, -1.38, 7, -3), (-0.8, -0.45, -1.32, -0.95, 7, -3)]
    elif kind == "crownspikes":
        for i, a in enumerate([-150, -128, -106, -90, -74, -52, -30]):
            ar = math.radians(a)
            ln = 1.5 if a == -90 else (1.42 if a in (-106, -74) else 1.34)
            horn(ctx, cx + math.cos(ar) * R * 0.86, cy + math.sin(ar) * R * 0.86,
                 cx + math.cos(ar) * R * ln, cy + math.sin(ar) * R * ln, 6.5 * s, 0, color, 4 * s)
        return
    elif kind == "quad":
        pairs = [(-0.62, -0.62, -1.1, -1.45, 9, -10), (-0.88, -0.2, -1.5, -0.62, 7, -6)]
    elif kind == "tentacle":
        for sx in (-1, 1):
            for (bx, by, tx, ty, b) in [(0.55, -0.72, 0.95, -1.55, 16), (0.85, -0.38, 1.5, -0.9, 14), (0.25, -0.88, 0.32, -1.5, 10)]:
                horn(ctx, cx + sx * bx * R, cy + by * R, cx + sx * tx * R, cy + ty * R, 6.5 * s, sx * b * s, color, 4 * s)
        return
    elif kind == "crystal":
        for sx in (-1, 1):
            for (bx, by, tx, ty, w) in [(0.55, -0.72, 0.92, -1.55, 10), (0.8, -0.45, 1.38, -1.0, 7), (0.25, -0.86, 0.3, -1.38, 6)]:
                bxp, byp = cx + sx * bx * R, cy + by * R
                txp, typ = cx + sx * tx * R, cy + ty * R
                ang = math.atan2(typ - byp, txp - bxp) + math.pi / 2
                ox, oy = math.cos(ang) * w * s, math.sin(ang) * w * s
                ctx.move_to(bxp - ox, byp - oy)
                ctx.line_to(bxp + (txp - bxp) * 0.7 - ox * 0.9, byp + (typ - byp) * 0.7 - oy * 0.9)
                ctx.line_to(txp, typ)
                ctx.line_to(bxp + (txp - bxp) * 0.7 + ox * 0.9, byp + (typ - byp) * 0.7 + oy * 0.9)
                ctx.line_to(bxp + ox, byp + oy)
                ctx.close_path()
                c = hexc(color)
                g = cairo.LinearGradient(bxp - ox, byp - oy, bxp + ox, byp + oy)
                g.add_color_stop_rgba(0, c[0], c[1], c[2], 1)
                g.add_color_stop_rgba(0.5, 0.55, 0.85, 1, 1)
                g.add_color_stop_rgba(1, c[0] * 0.8, c[1] * 0.9, c[2], 1)
                ctx.set_source(g); ctx.fill_preserve()
                rgba(ctx, OUTLINE); ctx.set_line_width(3.5 * s); ctx.stroke()
        return
    elif kind == "broken":
        for sx in (-1, 1):
            bxp, byp = cx + sx * 0.62 * R, cy - 0.62 * R
            horn(ctx, bxp, byp, cx + sx * 1.08 * R, cy - 1.35 * R, 9 * s, -10 * s * sx, color, 4.5 * s)
            # snap: erase a notch so the horn reads as broken
            ctx.save()
            ctx.set_operator(cairo.OPERATOR_CLEAR)
            ctx.move_to(cx + sx * 0.93 * R, cy - 1.43 * R)
            ctx.line_to(cx + sx * 1.2 * R, cy - 1.08 * R)
            ctx.line_to(cx + sx * 1.2 * R, cy - 1.5 * R)
            ctx.close_path(); ctx.fill()
            ctx.restore()
            ctx.move_to(cx + sx * 0.93 * R, cy - 1.43 * R)
            ctx.line_to(cx + sx * 1.0 * R, cy - 1.22 * R)
            ctx.line_to(cx + sx * 1.08 * R, cy - 1.3 * R)
            rgba(ctx, OUTLINE); ctx.set_line_width(4 * s); ctx.stroke()
        return
    for (bx, by, tx, ty, w, b) in pairs:
        for sx in (-1, 1):
            horn(ctx, cx + sx * abs(bx) * R, cy + by * R,
                 cx + sx * abs(tx) * R, cy + ty * R, w * s, b * s * sx, color, 4.5 * s)

# ---------------- eyes ----------------
def eye_shape(ctx, ex, ey, w, h, side, slant):
    # side: -1 left eye, +1 right eye; inner corner sits higher->lower (angry brow)
    inner_x = ex - side * w * 0.5
    outer_x = ex + side * w * 0.5
    ctx.move_to(inner_x, ey - h * 0.05 + slant)
    ctx.curve_to(ex, ey - h * 0.15 + slant * 0.3, outer_x, ey - h * 0.75, outer_x, ey - h * 0.45)
    ctx.curve_to(outer_x, ey + h * 0.35, ex, ey + h * 0.65, inner_x, ey - h * 0.05 + slant)
    ctx.close_path()

def glow_fill(ctx, color, cx, cy, r):
    c = hexc(color)
    g = cairo.RadialGradient(cx, cy, 0, cx, cy, r)
    g.add_color_stop_rgba(0, 1, 1, 1, 1)
    g.add_color_stop_rgba(0.35, c[0], c[1], c[2], 1)
    g.add_color_stop_rgba(1, c[0] * 0.6, c[1] * 0.6, c[2] * 0.6, 1)
    ctx.set_source(g)

def draw_eyes(ctx, cx, cy, R, kind, color, rng):
    s = R / 50.0
    ey = cy - R * 0.12
    if kind == "cyclops":
        ctx.arc(cx, ey, R * 0.3, 0, 2 * math.pi)
        glow_fill(ctx, color, cx, ey, R * 0.3); ctx.fill_preserve()
        rgba(ctx, OUTLINE); ctx.set_line_width(4.5 * s); ctx.stroke()
        ctx.save(); ctx.translate(cx, ey); ctx.scale(0.28, 1)
        ctx.arc(0, 0, R * 0.22, 0, 2 * math.pi); ctx.restore()
        rgba(ctx, (0, 0, 0, 1)); ctx.fill()
        return
    for side in (-1, 1):
        ex = cx + side * R * 0.38
        if kind == "void":
            eye_shape(ctx, ex, ey, R * 0.5, R * 0.42, side, R * 0.12)
            glow_fill(ctx, color, ex, ey, R * 0.3); ctx.fill_preserve()
            rgba(ctx, OUTLINE); ctx.set_line_width(4 * s); ctx.stroke()
            continue
        if kind == "hollow":
            eye_shape(ctx, ex, ey, R * 0.5, R * 0.42, side, R * 0.12)
            rgba(ctx, (0.02, 0.02, 0.05, 1)); ctx.fill_preserve()
            rgba(ctx, OUTLINE); ctx.set_line_width(4 * s); ctx.stroke()
            ctx.arc(ex, ey - R * 0.02, R * 0.07, 0, 2 * math.pi)
            glow_fill(ctx, color, ex, ey, R * 0.07); ctx.fill()
            continue
        eye_shape(ctx, ex, ey, R * 0.5, R * 0.42, side, R * 0.12)
        glow_fill(ctx, color, ex, ey - R * 0.05, R * 0.32); ctx.fill_preserve()
        rgba(ctx, OUTLINE); ctx.set_line_width(4 * s); ctx.stroke()
        px, py = ex - side * R * 0.02, ey - R * 0.06
        if kind == "star":
            ctx.save(); ctx.translate(px, py)
            for i in range(10):
                a = -math.pi / 2 + i * math.pi / 5
                rr = R * (0.12 if i % 2 == 0 else 0.05)
                (ctx.move_to if i == 0 else ctx.line_to)(math.cos(a) * rr, math.sin(a) * rr)
            ctx.close_path(); ctx.restore()
            rgba(ctx, (0.1, 0.05, 0.3, 1)); ctx.fill()
        elif kind == "glitch":
            rgba(ctx, (0, 0, 0, 1))
            ctx.rectangle(px - R * 0.05, py - R * 0.1, R * 0.1, R * 0.2); ctx.fill()
            rgba(ctx, hexc("#00ffff", 0.9))
            ctx.rectangle(px - R * 0.16, py - R * 0.04, R * 0.22, R * 0.05); ctx.fill()
        else:
            ctx.save(); ctx.translate(px, py); ctx.scale(0.35, 1)
            ctx.arc(0, 0, R * 0.12, 0, 2 * math.pi); ctx.restore()
            rgba(ctx, (0, 0, 0, 1)); ctx.fill()
        # angry brow
        ctx.move_to(ex - side * R * 0.32, ey - R * 0.1)
        ctx.line_to(ex + side * R * 0.3, ey - R * 0.42)
        rgba(ctx, OUTLINE); ctx.set_line_width(5.5 * s); ctx.set_line_cap(cairo.LINE_CAP_ROUND); ctx.stroke()
    if kind == "three":
        tx, ty = cx, cy - R * 0.55
        ctx.save(); ctx.translate(tx, ty); ctx.scale(0.6, 1)
        ctx.arc(0, 0, R * 0.17, 0, 2 * math.pi); ctx.restore()
        glow_fill(ctx, color, tx, ty, R * 0.16); ctx.fill_preserve()
        rgba(ctx, OUTLINE); ctx.set_line_width(3.5 * s); ctx.stroke()
        ctx.save(); ctx.translate(tx, ty); ctx.scale(0.25, 1)
        ctx.arc(0, 0, R * 0.1, 0, 2 * math.pi); ctx.restore()
        rgba(ctx, (0, 0, 0, 1)); ctx.fill()

# ---------------- mouth ----------------
def mouth_path(ctx, cx, my, w, h):
    ctx.move_to(cx - w, my - h * 0.25)
    ctx.curve_to(cx - w * 0.4, my - h * 0.05, cx + w * 0.4, my - h * 0.05, cx + w, my - h * 0.25)
    ctx.curve_to(cx + w * 0.85, my + h * 0.9, cx - w * 0.85, my + h * 0.9, cx - w, my - h * 0.25)
    ctx.close_path()

def draw_mouth(ctx, cx, cy, R, kind, rng):
    s = R / 50.0
    my, w, h = cy + R * 0.38, R * 0.62, R * 0.5
    if kind == "stitch":
        ctx.move_to(cx - w * 0.9, my + h * 0.1)
        ctx.curve_to(cx - w * 0.3, my + h * 0.35, cx + w * 0.3, my + h * 0.35, cx + w * 0.9, my + h * 0.1)
        rgba(ctx, OUTLINE); ctx.set_line_width(5 * s); ctx.stroke()
        for i in range(-3, 4):
            x = cx + i * w * 0.25
            y = my + h * 0.25 - abs(i) * h * 0.03
            ctx.move_to(x - 2 * s, y - h * 0.22); ctx.line_to(x + 2 * s, y + h * 0.22)
            rgba(ctx, (0.92, 0.9, 0.82, 1)); ctx.set_line_width(4 * s); ctx.stroke()
        return
    mouth_path(ctx, cx, my, w, h)
    inner = (0.05, 0.0, 0.0, 1) if kind != "void" else (0, 0, 0, 1)
    rgba(ctx, inner); ctx.fill_preserve()
    ctx.save(); ctx.clip_preserve()
    if kind == "void":
        g = cairo.RadialGradient(cx, my + h * 0.3, 0, cx, my + h * 0.3, w)
        g.add_color_stop_rgba(0, 0.45, 0.1, 0.9, 0.7); g.add_color_stop_rgba(1, 0, 0, 0, 0)
        ctx.set_source(g); ctx.paint()
    else:
        # tongue / throat
        ctx.new_path()
        ctx.arc(cx, my + h * 0.75, w * 0.45, 0, 2 * math.pi)
        rgba(ctx, (0.55, 0.05, 0.08, 1)); ctx.fill()
        n = 6 if kind == "teeth" else (8 if kind == "jagged" else 7)
        top = my - h * 0.2
        for i in range(n):
            x0 = cx - w + (2 * w) * i / n
            x1 = cx - w + (2 * w) * (i + 1) / n
            th = h * (0.42 if kind != "jagged" else 0.36 + rng.random() * 0.25)
            if kind == "grin": th = h * 0.3
            ctx.move_to(x0, top - 4); ctx.line_to(x1, top - 4); ctx.line_to((x0 + x1) / 2, top + th); ctx.close_path()
            rgba(ctx, (0.97, 0.97, 0.95, 1)); ctx.fill_preserve()
            rgba(ctx, OUTLINE); ctx.set_line_width(2.2 * s); ctx.stroke()
        bot = my + h * 0.7
        for i in range(n - 1):
            x0 = cx - w * 0.8 + (1.6 * w) * i / (n - 1)
            x1 = cx - w * 0.8 + (1.6 * w) * (i + 1) / (n - 1)
            th = h * (0.33 if kind != "jagged" else 0.28 + rng.random() * 0.2)
            ctx.move_to(x0, bot + 6); ctx.line_to(x1, bot + 6); ctx.line_to((x0 + x1) / 2, bot - th); ctx.close_path()
            rgba(ctx, (0.97, 0.97, 0.95, 1)); ctx.fill_preserve()
            rgba(ctx, OUTLINE); ctx.set_line_width(2.2 * s); ctx.stroke()
    ctx.restore()
    rgba(ctx, OUTLINE); ctx.set_line_width(4.5 * s); ctx.stroke()

# ---------------- extras ----------------
def flames(ctx, cx, cy, R, rng, color="#ff6a00"):
    c = hexc(color)
    for i in range(9):
        a = math.pi * (1.1 + 0.8 * i / 8)
        bx, by = cx + math.cos(a) * R * 0.9, cy + math.sin(a) * R * 0.9
        tip = R * (1.35 + rng.random() * 0.25)
        tx, ty = cx + math.cos(a) * tip, cy + math.sin(a) * tip
        ox, oy = -math.sin(a) * R * 0.14, math.cos(a) * R * 0.14
        ctx.move_to(bx - ox, by - oy)
        ctx.curve_to(bx - ox * 0.2 + (tx - bx) * 0.5, by - oy * 0.2 + (ty - by) * 0.5, tx, ty, tx, ty)
        ctx.curve_to(tx, ty, bx + ox * 0.2 + (tx - bx) * 0.5, by + oy * 0.2 + (ty - by) * 0.5, bx + ox, by + oy)
        ctx.close_path()
        g = cairo.LinearGradient(bx, by, tx, ty)
        g.add_color_stop_rgba(0, 1, 0.95, 0.4, 0.95)
        g.add_color_stop_rgba(0.5, c[0], c[1], c[2], 0.9)
        g.add_color_stop_rgba(1, c[0] * 0.8, 0, 0, 0.0)
        ctx.set_source(g); ctx.fill()

def cracks(ctx, cx, cy, R, rng, color=(0, 0, 0, 0.85), lw=2.5):
    for (sx, sy) in [(-0.85, -0.25), (0.75, 0.15), (0.2, -0.95)]:
        x, y = cx + sx * R, cy + sy * R
        ctx.move_to(x, y)
        for k in range(4):
            x += (cx - x) * 0.22 + (rng.random() - 0.5) * R * 0.22
            y += (cy - y) * 0.22 + (rng.random() - 0.5) * R * 0.22
            ctx.line_to(x, y)
        rgba(ctx, color); ctx.set_line_width(lw * R / 50); ctx.stroke()

def halo(ctx, cx, cy, R, color="#fff1a8"):
    ctx.save(); ctx.translate(cx, cy - R * 1.32); ctx.scale(1, 0.28)
    ctx.arc(0, 0, R * 0.62, 0, 2 * math.pi); ctx.restore()
    rgba(ctx, OUTLINE); ctx.set_line_width(10 * R / 50); ctx.stroke_preserve()
    rgba(ctx, hexc(color)); ctx.set_line_width(5.5 * R / 50); ctx.stroke()

def crown(ctx, cx, cy, R):
    s = R / 50
    y0 = cy - R * 0.9
    pts = [(-0.55, 0), (-0.6, -0.5), (-0.3, -0.22), (0, -0.62), (0.3, -0.22), (0.6, -0.5), (0.55, 0)]
    for i, (x, y) in enumerate(pts):
        (ctx.move_to if i == 0 else ctx.line_to)(cx + x * R, y0 + y * R)
    ctx.close_path()
    g = cairo.LinearGradient(0, y0 - R * 0.6, 0, y0)
    g.add_color_stop_rgba(0, 1, 0.95, 0.55, 1); g.add_color_stop_rgba(1, 0.85, 0.55, 0.05, 1)
    ctx.set_source(g); ctx.fill_preserve()
    rgba(ctx, OUTLINE); ctx.set_line_width(4 * s); ctx.stroke()
    for x in (-0.3, 0, 0.3):
        ctx.arc(cx + x * R, y0 - R * 0.12, R * 0.06, 0, 2 * math.pi)
        rgba(ctx, hexc("#ff2a5a")); ctx.fill_preserve(); rgba(ctx, OUTLINE); ctx.set_line_width(2 * s); ctx.stroke()

def stars(ctx, cx, cy, R, rng):
    for i in range(18):
        a = rng.random() * 2 * math.pi; d = rng.random() * R * 0.85
        x, y = cx + math.cos(a) * d, cy + math.sin(a) * d
        r = 0.6 + rng.random() * 1.8
        ctx.arc(x, y, r * R / 50, 0, 2 * math.pi)
        rgba(ctx, (1, 1, 1, 0.55 + rng.random() * 0.45)); ctx.fill()

def ring(ctx, cx, cy, R, color):
    c = hexc(color)
    ctx.save(); ctx.translate(cx, cy + R * 0.05); ctx.rotate(-0.25); ctx.scale(1, 0.26)
    ctx.arc(0, 0, R * 1.42, 0, 2 * math.pi); ctx.restore()
    rgba(ctx, OUTLINE); ctx.set_line_width(9 * R / 50); ctx.stroke_preserve()
    g = cairo.LinearGradient(cx - R * 1.4, cy, cx + R * 1.4, cy)
    g.add_color_stop_rgba(0, 1, 1, 0.8, 1); g.add_color_stop_rgba(0.5, *c); g.add_color_stop_rgba(1, 1, 0.9, 0.6, 1)
    ctx.set_source(g); ctx.set_line_width(5 * R / 50); ctx.stroke()

def rays(ctx, cx, cy, R, color):
    c = hexc(color)
    for i in range(16):
        a = i * math.pi / 8
        ctx.move_to(cx, cy)
        ctx.line_to(cx + math.cos(a - 0.09) * R * 1.75, cy + math.sin(a - 0.09) * R * 1.75)
        ctx.line_to(cx + math.cos(a + 0.09) * R * 1.75, cy + math.sin(a + 0.09) * R * 1.75)
        ctx.close_path()
        g = cairo.RadialGradient(cx, cy, R * 0.8, cx, cy, R * 1.75)
        g.add_color_stop_rgba(0, c[0], c[1], c[2], 0.8); g.add_color_stop_rgba(1, c[0], c[1], c[2], 0)
        ctx.set_source(g); ctx.fill()

def runes(ctx, cx, cy, R, color="#7dff4f"):
    c = hexc(color, 0.85)
    for (x, y) in [(-0.7, 0.35), (0.72, 0.3), (-0.15, -0.72), (0.3, -0.7)]:
        px, py = cx + x * R, cy + y * R
        ctx.move_to(px - R * 0.06, py - R * 0.08); ctx.line_to(px + R * 0.06, py); ctx.line_to(px - R * 0.06, py + R * 0.08)
        ctx.move_to(px + R * 0.06, py - R * 0.08); ctx.line_to(px + R * 0.06, py + R * 0.08)
        rgba(ctx, c); ctx.set_line_width(2.2 * R / 50); ctx.stroke()

def drips(ctx, cx, cy, R, color):
    c = hexc(color)
    for x in (-0.55, -0.15, 0.3, 0.62):
        px = cx + x * R; py = cy + math.sqrt(max(0, 1 - x * x)) * R * 0.92
        ctx.move_to(px - R * 0.07, py - R * 0.05)
        ctx.curve_to(px - R * 0.07, py + R * 0.2, px + R * 0.07, py + R * 0.2, px + R * 0.07, py - R * 0.05)
        ctx.close_path()
        rgba(ctx, c); ctx.fill_preserve(); rgba(ctx, OUTLINE); ctx.set_line_width(2.5 * R / 50); ctx.stroke()

def swirl(ctx, cx, cy, R, color):
    c = hexc(color)
    for k in range(3):
        ctx.new_path()
        for i in range(120):
            t = i / 119
            a = t * math.pi * 2.6 + k * 2.09
            r = R * (0.95 + t * 0.6)
            (ctx.move_to if i == 0 else ctx.line_to)(cx + math.cos(a) * r, cy + math.sin(a) * r)
        rgba(ctx, (c[0], c[1], c[2], 0.55)); ctx.set_line_width(4 * R / 50); ctx.stroke()

def embers(ctx, cx, cy, R, rng):
    for i in range(10):
        a = math.pi * (1.05 + rng.random() * 0.9); d = R * (1.05 + rng.random() * 0.4)
        ctx.arc(cx + math.cos(a) * d, cy + math.sin(a) * d, (1 + rng.random() * 1.6) * R / 50, 0, 2 * math.pi)
        rgba(ctx, (1, 0.6 + rng.random() * 0.3, 0.1, 0.9)); ctx.fill()

def mist(ctx, cx, cy, R):
    for i in range(5):
        y = cy + R * (0.55 + i * 0.12)
        g = cairo.LinearGradient(cx - R, y, cx + R, y)
        g.add_color_stop_rgba(0, 0.85, 0.92, 1, 0); g.add_color_stop_rgba(0.5, 0.85, 0.92, 1, 0.45); g.add_color_stop_rgba(1, 0.85, 0.92, 1, 0)
        ctx.set_source(g)
        ctx.save(); ctx.translate(cx + (i % 2 - 0.5) * R * 0.3, y); ctx.scale(1, 0.18)
        ctx.arc(0, 0, R * 1.05, 0, 2 * math.pi); ctx.restore(); ctx.fill()

def glitch(ctx, surface, cx, cy, R, rng):
    # shift a few horizontal slices of the finished face sideways, tinted
    w, h = surface.get_width(), surface.get_height()
    snap = cairo.ImageSurface(cairo.FORMAT_ARGB32, w, h)
    sc = cairo.Context(snap); sc.set_source_surface(surface); sc.paint()
    for i in range(5):
        y = cy - R * 1.2 + rng.random() * R * 2.2
        hh = R * (0.04 + rng.random() * 0.08)
        dx = (rng.random() - 0.5) * R * 0.35
        ctx.save(); ctx.rectangle(0, y, w, hh); ctx.clip()
        ctx.set_operator(cairo.OPERATOR_CLEAR); ctx.paint()
        ctx.set_operator(cairo.OPERATOR_OVER)
        ctx.set_source_surface(snap, dx, 0); ctx.paint()
        rgba(ctx, (1, 0, 0.2, 0.25) if i % 2 else (0, 1, 1, 0.25)); ctx.mask_surface(snap, dx, 0)
        ctx.restore()

def draw_face(surface, ctx, cx, cy, R, t, idx):
    name, fin, fout, hcol, hkind, ecol, ekind, mkind, extras, auracol = t
    rng = random.Random(idx * 7919 + 3)
    s = R / 50
    if "rays" in extras: rays(ctx, cx, cy, R, auracol or "#ffffff")
    if auracol: aura(ctx, cx, cy, R, auracol, 1.0)
    if "swirl" in extras: swirl(ctx, cx, cy, R, auracol)
    if "flames" in extras: flames(ctx, cx, cy, R, rng, auracol or "#ff6a00")
    if "ring" in extras:
        # back half of the ring goes behind the face
        ctx.save(); ctx.rectangle(0, 0, 400, cy); ctx.clip(); ring(ctx, cx, cy, R, auracol); ctx.restore()
    if "halo" in extras: halo(ctx, cx, cy, R, auracol or "#fff1a8")
    draw_horns(ctx, cx, cy, R, hkind, hcol)
    # face
    ctx.arc(cx, cy, R, 0, 2 * math.pi)
    if "prism" in extras:
        g = cairo.LinearGradient(cx - R, cy - R, cx + R, cy + R)
        for i, col in enumerate(["#ff8ad8", "#ffd27a", "#9dffb0", "#7ad7ff", "#b48aff"]):
            g.add_color_stop_rgba(i / 4, *hexc(col))
        ctx.set_source(g)
    else:
        ctx.set_source(radial(cx, cy, R, hexc(fin), hexc(fout)))
    ctx.fill_preserve()
    rgba(ctx, OUTLINE); ctx.set_line_width(6 * s); ctx.stroke()
    # face shine
    ctx.save(); ctx.translate(cx - R * 0.35, cy - R * 0.55); ctx.rotate(-0.5); ctx.scale(1, 0.45)
    ctx.arc(0, 0, R * 0.28, 0, 2 * math.pi); ctx.restore()
    rgba(ctx, (1, 1, 1, 0.22)); ctx.fill()
    ctx.save(); ctx.arc(cx, cy, R - 3 * s, 0, 2 * math.pi); ctx.clip()
    if "stars" in extras: stars(ctx, cx, cy, R, rng)
    if "lava" in extras: cracks(ctx, cx, cy, R, rng, (1, 0.55, 0.05, 0.95), 3.2)
    if "cracks" in extras: cracks(ctx, cx, cy, R, rng, (1, 1, 1, 0.75) if fin in ("#1a1a1a", "#3a0d0d") else (0, 0, 0, 0.8), 2.6)
    if "runes" in extras: runes(ctx, cx, cy, R, ecol)
    ctx.restore()
    draw_eyes(ctx, cx, cy, R, ekind, ecol, rng)
    draw_mouth(ctx, cx, cy, R, mkind, rng)
    if "drips" in extras: drips(ctx, cx, cy, R, fin)
    if "ring" in extras:
        ctx.save(); ctx.rectangle(0, cy, 400, 400); ctx.clip(); ring(ctx, cx, cy, R, auracol); ctx.restore()
    if "crown" in extras: crown(ctx, cx, cy, R)
    if "embers" in extras: embers(ctx, cx, cy, R, rng)
    if "mist" in extras: mist(ctx, cx, cy, R)
    if "glitch" in extras: glitch(ctx, surface, cx, cy, R, rng)

def text_line(ctx, txt, cx, base_y, max_w, size, fill=(1, 1, 1, 1), outline=6):
    ctx.select_font_face("Luckiest Guy")
    ctx.set_font_size(size)
    adv = ctx.text_extents(txt)[4]
    if adv > max_w:
        size *= max_w / adv
        ctx.set_font_size(size); adv = ctx.text_extents(txt)[4]
    x = cx - adv / 2
    ctx.move_to(x, base_y); ctx.text_path(txt)
    rgba(ctx, (0, 0, 0, 1)); ctx.set_line_width(outline); ctx.set_line_join(cairo.LINE_JOIN_ROUND); ctx.stroke_preserve()
    g = cairo.LinearGradient(0, base_y - size * 0.8, 0, base_y)
    g.add_color_stop_rgba(0, 1, 1, 1, 1); g.add_color_stop_rgba(1, fill[0] * 0.8, fill[1] * 0.8, fill[2] * 0.8, 1)
    ctx.set_source(g); ctx.fill()

def render(t, idx, w, h, cx, cy, R, lines, path):
    surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, w, h)
    ctx = cairo.Context(surf)
    ctx.set_antialias(cairo.ANTIALIAS_BEST)
    draw_face(surf, ctx, cx, cy, R, t, idx)
    for (txt, base, size) in lines:
        text_line(ctx, txt.upper(), w / 2, base, w - 10, size, hexc(t[5]) if txt != "Demon" else (1, 1, 1, 1))
    surf.write_to_png(path)

for i, t in enumerate(TIERS, start=1):
    name = t[0]
    # level browser: face + tier name
    render(t, i, 160, 180, 80, 80, 46, [(name, 172, 34)], f"{OUT}/tier{i:02d}_btn_001.png")
    # level page: face + "Name / Demon"
    render(t, i, 178, 218, 89, 78, 46, [(name, 172, 34), ("Demon", 210, 34)], f"{OUT}/tier{i:02d}_btn2_001.png")
    # face only
    render(t, i, 120, 120, 60, 66, 34, [], f"{OUT}/tier{i:02d}_icon_001.png")
print("ok", len(TIERS))
