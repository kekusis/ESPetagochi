"""
Generate stylized WigglePaint pixel art sprites (curated 16-color palette,
zero anti-aliasing, zero outlines) for ESP32 Tamagotchi:
  1. treat_sprites.h   (all 14 food props + sponge)
  2. fishing_sprites.h (10 bespoke crisp pixel-art fish + 56x72 idle/bent rods + 3-frame pond & floater)
  3. bug_sprites.h     (fly + butterfly with red-wing greenscreen mask 0xF81F)
"""
import os
import numpy as np
from PIL import Image, ImageEnhance, ImageSequence

UPLOAD_DIR = r"C:\Users\pezda\.gemini\antigravity\brain\8155fed1-7058-4969-ae78-4bfdb4de59ab\.user_uploaded"
DOWNLOAD_DIR = r"C:\Users\pezda\Downloads"
INCLUDE_DIR = r"C:\Users\pezda\Desktop\ESPetagochi-main\firmware\include"

FUR_COLOR = (155, 155, 155)
FUR_RGB565 = 0x9CD3
BUTTERFLY_WING_MASK = 0xF81F

# Curated 16-color WigglePaint / PICO-8 inspired palette
WIGGLE_PALETTE = np.array([
    [ 20,  16,  24],  # 0: Ink Black
    [ 95,  87,  79],  # 1: Warm Slate
    [194, 195, 199],  # 2: Light Grey
    [255, 241, 232],  # 3: Cream White
    [255,   0,  77],  # 4: Coral Red
    [255, 163,   0],  # 5: Tangerine Orange
    [255, 236,  39],  # 6: Sunny Yellow
    [  0, 228,  54],  # 7: Mint Green
    [ 41, 173, 255],  # 8: Sky Cyan
    [ 29,  43,  83],  # 9: Deep Navy
    [131, 118, 156],  # 10: Cozy Lavender
    [255, 119, 168],  # 11: Bubblegum Pink
    [255, 204, 170],  # 12: Warm Peach
    [171,  82,  54],  # 13: Cocoa Brown
    [  0, 135,  81],  # 14: Forest Green
    [126,  37,  83],  # 15: Berry Plum
], dtype=np.float32)

FOOD_IMAGES = [
    ("media_1794706515777_f975436c.jpg", "watermelon"),
    ("media_1794706515811_c796d47b.png", "apple"),
    ("media_1794706515842_eaaeda38.png", "pizza"),
    ("media_1794706515844_09fc6205.png", "burger"),
    ("media_1794706515863_f86d52ab.png", "mushroom"),
    ("media_1794706515880_25ca9cd9.png", "steak"),
    ("media_1794706515892_33c4bdc2.png", "fries"),
    ("media_1794706515900_2a757d0c.png", "orange"),
    ("media_1794706515908_f8587eb7.png", "sushi"),
    ("media_1794706515913_0446ac07.png", "donut"),
    ("media_1794706515917_bdb018b4.png", "salmon"),
    ("media_1794706515923_584ed5b8.png", "tomato"),
    ("media_1794706516817_95f57188.png", "lasagna"),
    ("media_1794706516825_1bf114d0.png", "cotton_candy"),
]

SPONGE_IMAGE = ("media_1794706699446_95b57b7b.png", "sponge")
FLY_IMAGE = "media_1797218415178_3792eed9.png"
BUTTERFLY_IMAGE = "media_1797218415060_e0304cfc.png"
ROD_IDLE_IMAGE = "media_1797218415178_3eb5510c.png"
ROD_BENT_IMAGE = "media_1797218415060_95e1e3dd.png"

TREAT_W, TREAT_H = 32, 32
SPONGE_W, SPONGE_H = 20, 14
FISH_W, FISH_H = 32, 32
ROD_W, ROD_H = 56, 72
POND_W, POND_H = 120, 72
FLOATER_W, FLOATER_H = 24, 24
BUG_W, BUG_H = 32, 32


def rgb_to_rgb565(r, g, b):
    r, g, b = int(r), int(g), int(b)
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def map_to_wiggle_palette(rgb_arr):
    flat = rgb_arr.reshape(-1, 3).astype(np.float32)
    weights = np.array([2.0, 4.0, 3.0], dtype=np.float32)
    diff = flat[:, None, :] - WIGGLE_PALETTE[None, :, :]
    dist = np.sum((diff * diff) * weights, axis=2)
    idx = np.argmin(dist, axis=1)
    return WIGGLE_PALETTE[idx].astype(np.uint8).reshape(rgb_arr.shape)


def make_wiggle_pixel_art(im, target_w=32, target_h=32, bg_mode="alpha",
                          pixel_grid=20, red_greenscreen=False):
    im_rgba = im.convert("RGBA")
    arr = np.array(im_rgba)

    if bg_mode == "dark":
        is_bg = (arr[:, :, 0] < 35) & (arr[:, :, 1] < 35) & (arr[:, :, 2] < 35)
        arr[is_bg, 3] = 0
    elif bg_mode == "white":
        is_bg = (arr[:, :, 0] > 235) & (arr[:, :, 1] > 235) & (arr[:, :, 2] > 235)
        arr[is_bg, 3] = 0
    else:
        is_bg = arr[:, :, 3] <= 90
        arr[is_bg, 3] = 0

    im_rgba = Image.fromarray(arr, "RGBA")
    fg = ~is_bg

    rows = np.where(np.any(fg, axis=1))[0]
    cols = np.where(np.any(fg, axis=0))[0]
    if len(rows) > 0 and len(cols) > 0:
        im_rgba = im_rgba.crop((cols[0], rows[0], cols[-1] + 1, rows[-1] + 1))

    if bg_mode != "white":
        rgb = ImageEnhance.Color(im_rgba.convert("RGB")).enhance(1.55)
        rgb = ImageEnhance.Contrast(rgb).enhance(1.25)
        im_rgba = Image.merge("RGBA", (*rgb.split(), im_rgba.split()[3]))

    w, h = im_rgba.size
    scale = min(target_w / w, target_h / h)
    new_w = max(4, int(round(w * scale)))
    new_h = max(4, int(round(h * scale)))

    if pixel_grid and bg_mode != "white":
        grid_scale = min(pixel_grid / w, pixel_grid / h)
        gw = max(4, int(round(w * grid_scale)))
        gh = max(4, int(round(h * grid_scale)))
        low = im_rgba.resize((gw, gh), Image.Resampling.NEAREST)
        scaled = low.resize((new_w, new_h), Image.Resampling.NEAREST)
    else:
        scaled = im_rgba.resize((new_w, new_h), Image.Resampling.NEAREST)

    canvas = Image.new("RGBA", (target_w, target_h), (0, 0, 0, 0))
    ox = (target_w - new_w) // 2
    oy = (target_h - new_h) // 2
    canvas.paste(scaled, (ox, oy), scaled)

    c_arr = np.array(canvas)
    mask = c_arr[:, :, 3] > 128
    mapped = map_to_wiggle_palette(c_arr[:, :, :3]) if bg_mode != "white" else c_arr[:, :, :3]

    final_arr = np.full((target_h, target_w, 3), FUR_COLOR, dtype=np.uint8)
    final_arr[mask] = mapped[mask]

    rgb565_data = []
    for y in range(target_h):
        for x in range(target_w):
            r, g, b = final_arr[y, x]
            if red_greenscreen and mask[y, x] and r > 170 and g < 85 and b < 85:
                rgb565_data.append(BUTTERFLY_WING_MASK)
                continue
            val = rgb_to_rgb565(r, g, b)
            if mask[y, x] and (val == FUR_RGB565 or (red_greenscreen and val == BUTTERFLY_WING_MASK)):
                val = 0x9CD4
            rgb565_data.append(val)
    return rgb565_data


def extract_gif_nonblank_frames(gif_path, target_w, target_h, red_greenscreen=False):
    """Load a GIF, strip blank white frames, and convert each frame cleanly (NEAREST, no AA)."""
    im = Image.open(gif_path)
    raw_frames = []
    for fr in ImageSequence.Iterator(im):
        rgba = fr.convert("RGBA")
        arr = np.array(rgba)
        if np.sum((arr[:, :, 0] < 240) | (arr[:, :, 1] < 240) | (arr[:, :, 2] < 240)) > 10:
            raw_frames.append(rgba)
    # Compute shared tight bounding box across all non-blank frames so animation is centered
    union_fg = None
    for rgba in raw_frames:
        arr = np.array(rgba)
        fg = (arr[:, :, 0] < 238) | (arr[:, :, 1] < 238) | (arr[:, :, 2] < 238)
        union_fg = fg if union_fg is None else (union_fg | fg)
    rows = np.where(np.any(union_fg, axis=1))[0]
    cols = np.where(np.any(union_fg, axis=0))[0]
    bbox = (cols[0], rows[0], cols[-1] + 1, rows[-1] + 1)
    bw, bh = bbox[2] - bbox[0], bbox[3] - bbox[1]
    scale = min(target_w / bw, target_h / bh)
    nw, nh = max(4, int(round(bw * scale))), max(4, int(round(bh * scale)))
    ox, oy = (target_w - nw) // 2, (target_h - nh) // 2

    out = []
    for rgba in raw_frames:
        cropped = rgba.crop(bbox)
        arr = np.array(cropped)
        is_bg = (arr[:, :, 0] > 235) & (arr[:, :, 1] > 235) & (arr[:, :, 2] > 235)
        arr[is_bg, 3] = 0
        cropped = Image.fromarray(arr, "RGBA")
        scaled = cropped.resize((nw, nh), Image.Resampling.NEAREST)
        canvas = Image.new("RGBA", (target_w, target_h), (0, 0, 0, 0))
        canvas.paste(scaled, (ox, oy), scaled)
        s_arr = np.array(canvas)
        mask = s_arr[:, :, 3] > 128
        rgb565 = []
        for y in range(target_h):
            for x in range(target_w):
                if not mask[y, x]:
                    rgb565.append(FUR_RGB565)
                else:
                    r, g, b = s_arr[y, x, :3]
                    if red_greenscreen and r > 170 and g < 85 and b < 85:
                        rgb565.append(BUTTERFLY_WING_MASK)
                    else:
                        val = rgb_to_rgb565(r, g, b)
                        if val == FUR_RGB565 or (red_greenscreen and val == BUTTERFLY_WING_MASK):
                            val = 0x9CD4
                        rgb565.append(val)
        out.append(rgb565)
    return out


def render_bespoke_fish_16x16(pattern, cmap):
    """Render a crisp 16x16 fish pixel grid upscaled 2x NEAREST -> 32x32 RGB565."""
    grid = np.full((16, 16, 3), FUR_COLOR, dtype=np.uint8)
    for y, row in enumerate(pattern):
        for x, ch in enumerate(row):
            if ch != '.':
                grid[y, x] = WIGGLE_PALETTE[cmap[ch]]
    up = np.repeat(np.repeat(grid, 2, axis=0), 2, axis=1)
    out = []
    for y in range(32):
        for x in range(32):
            r, g, b = up[y, x]
            if (r, g, b) == FUR_COLOR:
                out.append(FUR_RGB565)
            else:
                val = rgb_to_rgb565(r, g, b)
                out.append(0x9CD4 if val == FUR_RGB565 else val)
    return out


# 10 crisp, distinct, recognizable 16x16 pixel-art fish (facing RIGHT)
FISH_PATTERNS = [
    # 0: Puntius Carp (plump river carp with dorsal fin & forked tail)
    ([
        "................",
        "......FFFF......",
        ".....FFFFFF.....",
        ".TT..BBBBBB.....",
        ".TTTBBBBBBBBB...",
        "..TTBBBBBHHWKB..",
        "..TBBBBBBHHKKB..",
        "...BBBBBBBBBBB..",
        "..TBBBBSSBBBBB..",
        "..TTBBSSSSBBB...",
        ".TTT.SSSSSSS....",
        ".TT....FF.......",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 13, 'H': 12, 'S': 3, 'F': 5, 'T': 13, 'W': 3, 'K': 0}),
    # 1: Goldie (cute round goldfish with big flowy fan tail)
    ([
        "................",
        "................",
        "......FFFF......",
        ".TT..HHHHHH.....",
        ".TTTBBBBBBBB....",
        "..TTBBBBHHWKB...",
        "..TTBBBBHHKKB...",
        "...TBBBBBBBBBB..",
        "..TTBBBBSSBBB...",
        ".TTTBBBBSSSS....",
        ".TT..SSSSFF.....",
        ".T..............",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 5, 'H': 6, 'S': 12, 'F': 4, 'T': 6, 'W': 3, 'K': 0}),
    # 2: Brook Trout (sleek spotted trout)
    ([
        "................",
        "......FFFF......",
        ".....FFFFFF.....",
        ".T...BBBBBBB....",
        ".TT.BBPBBPBBBBB.",
        "..TTBBBBBBHHWKB.",
        "..TBBBPBBBHHKKB.",
        "...BBBBBBBBBBBB.",
        "..TTBBBSSSSBBB..",
        ".TT..SSSSSSSS...",
        ".T.....FF.......",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 14, 'H': 7, 'S': 12, 'P': 4, 'F': 5, 'T': 14, 'W': 3, 'K': 0}),
    # 3: Silver Dace (long fast streamlined minnow)
    ([
        "................",
        "................",
        ".......FFF......",
        ".T....BBBBBBB...",
        ".TT..BBHHHHHWKB.",
        "..TTBBBBBBBBKKB.",
        "..TTBBBBBBBBBBB.",
        ".TT..SSSSSSSS...",
        ".T.....FF.......",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 8, 'H': 2, 'S': 3, 'F': 9, 'T': 8, 'W': 3, 'K': 0}),
    # 4: Coral Tang (tall triangular reef fish)
    ([
        "................",
        ".....FFFFF......",
        "....FFFFFFF.....",
        ".T..BBBBBBBB....",
        ".TTBBBBBBHHWKB..",
        "..TBBBBBBHHKKB..",
        "..TBBBBBBBBBBB..",
        ".TTBBBBSSBBBB...",
        ".T..BBBSSSBB....",
        ".....FFFFFF.....",
        "......FFFF......",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 8, 'H': 6, 'S': 9, 'F': 6, 'T': 6, 'W': 3, 'K': 0}),
    # 5: Striped Perch (bold dark vertical stripes)
    ([
        "................",
        "......FFFF......",
        ".....FFFFFF.....",
        ".T...BBKBBKBBB..",
        ".TT.BBBKBBKBBWKB",
        "..TTBBBKBBKBBKKB",
        "..TTBBBKBBKBBBBB",
        ".TT..SSKSSKSSS..",
        ".T.....FF.......",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 7, 'S': 6, 'F': 4, 'T': 4, 'W': 3, 'K': 0}),
    # 6: Puffer Pal (round spiky pufferfish)
    ([
        "................",
        "....K..K..K.....",
        "...KKKKKKKKK....",
        "..KBBBBBBBBBK...",
        ".KBBBBBBHHWKBK..",
        "KTTBBBBBBHHKKBK.",
        ".KBBBBBBBBBBBK..",
        "..KBBBSSSSBBK...",
        "...KSSSSSSSSK...",
        "....K..K..K.....",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 6, 'H': 12, 'S': 3, 'T': 5, 'W': 3, 'K': 0}),
    # 7: Clownfish (vibrant orange with crisp white bands)
    ([
        "................",
        "......FFFF......",
        ".....FFWWFF.....",
        ".T..BBWWBBWWB...",
        ".TT.BBWWBBWWBWKB",
        "..TTBBWWBBWWBKKB",
        "..TTBBWWBBWWBBBB",
        ".TT..BWWBBWWBB..",
        ".T....FFFF......",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 5, 'F': 4, 'T': 5, 'W': 3, 'K': 0}),
    # 8: Koi Prince (royal cream, coral red & ink patches)
    ([
        "................",
        "......FFFF......",
        ".TT..PPBBBB.....",
        ".TTT.PPBBKKBWKB.",
        "..TTBBBBKKBBKKB.",
        "..TTBBBPPBBBBBB.",
        ".TTTBBBBPPBBBB..",
        ".TT..SSSSFF.....",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 3, 'P': 4, 'S': 2, 'F': 4, 'T': 4, 'W': 3, 'K': 0}),
    # 9: Cosmic Koi (mythic deep navy, berry & glowing yellow stars)
    ([
        "................",
        "......FFFF......",
        ".TT..SSBBBB.....",
        ".TTT.SSBBYYBWKB.",
        "..TTBBBBYYBBKKB.",
        "..TTBBBSSBBBBBB.",
        ".TTTBBBBSSBBBB..",
        ".TT..YYYYFF.....",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
        "................",
    ], {'B': 9, 'S': 15, 'Y': 6, 'F': 11, 'T': 8, 'W': 3, 'K': 0}),
]


def find_rod_tip(data, w, h):
    for y in range(h):
        for x in range(w - 1, -1, -1):
            if data[y * w + x] != FUR_RGB565:
                return x, y
    return w - 1, 0


def format_array(name, data, w, h):
    lines = [f"// {name} ({w}x{h})", f"const uint16_t {name}[{w*h}] PROGMEM = {{"]
    hex_vals = [f"0x{v:04X}" for v in data]
    for i in range(0, len(hex_vals), 12):
        chunk = ", ".join(hex_vals[i:i + 12])
        lines.append(f"  {chunk}," if i + 12 < len(hex_vals) else f"  {chunk}")
    lines.append("};")
    lines.append("")
    return lines


def generate_treats():
    print("=== Generating WigglePaint Pixel Art Treats ===")
    sprites = []
    for filename, name in FOOD_IMAGES:
        filepath = os.path.join(UPLOAD_DIR, filename)
        if not os.path.exists(filepath):
            continue
        im = Image.open(filepath)
        data = make_wiggle_pixel_art(
            im, TREAT_W, TREAT_H,
            bg_mode="dark" if filename.endswith(".jpg") else "alpha",
            pixel_grid=20
        )
        sprites.append((name, data))

    sponge_path = os.path.join(UPLOAD_DIR, SPONGE_IMAGE[0])
    sponge_data = (
        make_wiggle_pixel_art(Image.open(sponge_path), SPONGE_W, SPONGE_H, pixel_grid=14)
        if os.path.exists(sponge_path)
        else [FUR_RGB565] * (SPONGE_W * SPONGE_H)
    )

    lines = [
        "// Auto-generated WigglePaint pixel art treat & sponge sprites",
        "#pragma once",
        "#include <Arduino.h>",
        "",
        f"#define TREAT_SPRITE_W {TREAT_W}",
        f"#define TREAT_SPRITE_H {TREAT_H}",
        f"#define SPONGE_SPRITE_W {SPONGE_W}",
        f"#define SPONGE_SPRITE_H {SPONGE_H}",
        f"#define NUM_TREAT_TYPES {len(sprites)}",
        f"#define COLOR_TREAT_BG 0x{FUR_RGB565:04X}",
        "",
    ]
    for name, data in sprites:
        lines.extend(format_array(f"treat_{name}", data, TREAT_W, TREAT_H))
    lines.extend(format_array("sponge_sprite", sponge_data, SPONGE_W, SPONGE_H))
    lines.append("const uint16_t* const treat_sprites[NUM_TREAT_TYPES] PROGMEM = {")
    for i, (name, _) in enumerate(sprites):
        lines.append(f"  treat_{name}{',' if i < len(sprites) - 1 else ''}")
    lines.append("};\n")

    with open(os.path.join(INCLUDE_DIR, "treat_sprites.h"), "w") as f:
        f.write("\n".join(lines))


def generate_fishing():
    print("\n=== Generating Crisp Bespoke Fish, Rods, Pond & Floater ===")
    rod_idle = make_wiggle_pixel_art(Image.open(os.path.join(UPLOAD_DIR, ROD_IDLE_IMAGE)), ROD_W, ROD_H, bg_mode="white", pixel_grid=None)
    rod_bent = make_wiggle_pixel_art(Image.open(os.path.join(UPLOAD_DIR, ROD_BENT_IMAGE)), ROD_W, ROD_H, bg_mode="white", pixel_grid=None)
    itx, ity = find_rod_tip(rod_idle, ROD_W, ROD_H)
    btx, bty = find_rod_tip(rod_bent, ROD_W, ROD_H)

    pond_frames = extract_gif_nonblank_frames(os.path.join(DOWNLOAD_DIR, "pond.gif"), POND_W, POND_H)
    floater_frames = extract_gif_nonblank_frames(os.path.join(DOWNLOAD_DIR, "floater.gif"), FLOATER_W, FLOATER_H)
    print(f"  pond frames (non-blank): {len(pond_frames)}, floater frames (non-blank): {len(floater_frames)}")

    lines = [
        "// Auto-generated WigglePaint fish, rods, pond & floater sprites",
        "#pragma once",
        "#include <Arduino.h>",
        "",
        f"#define FISH_SPRITE_W {FISH_W}",
        f"#define FISH_SPRITE_H {FISH_H}",
        f"#define ROD_SPRITE_W {ROD_W}",
        f"#define ROD_SPRITE_H {ROD_H}",
        f"#define POND_SPRITE_W {POND_W}",
        f"#define POND_SPRITE_H {POND_H}",
        f"#define NUM_POND_FRAMES {len(pond_frames)}",
        f"#define FLOATER_SPRITE_W {FLOATER_W}",
        f"#define FLOATER_SPRITE_H {FLOATER_H}",
        f"#define NUM_FLOATER_FRAMES {len(floater_frames)}",
        f"#define ROD_IDLE_TIP_X {itx}",
        f"#define ROD_IDLE_TIP_Y {ity}",
        f"#define ROD_BENT_TIP_X {btx}",
        f"#define ROD_BENT_TIP_Y {bty}",
        f"#define NUM_FISH_TYPES {len(FISH_PATTERNS)}",
        f"#define COLOR_FISH_BG 0x{FUR_RGB565:04X}",
        "",
    ]

    fish_names = []
    for idx, (pat, cmap) in enumerate(FISH_PATTERNS):
        data = render_bespoke_fish_16x16(pat, cmap)
        vname = f"fish_sprite_{idx}"
        fish_names.append(vname)
        lines.extend(format_array(vname, data, FISH_W, FISH_H))

    lines.extend(format_array("rod_idle_sprite", rod_idle, ROD_W, ROD_H))
    lines.extend(format_array("rod_bent_sprite", rod_bent, ROD_W, ROD_H))

    for idx, pdata in enumerate(pond_frames):
        lines.extend(format_array(f"pond_frame_{idx}", pdata, POND_W, POND_H))
    lines.append("const uint16_t* const pond_frames[NUM_POND_FRAMES] PROGMEM = {")
    for idx in range(len(pond_frames)):
        lines.append(f"  pond_frame_{idx}{',' if idx < len(pond_frames) - 1 else ''}")
    lines.append("};\n")

    for idx, fdata in enumerate(floater_frames):
        lines.extend(format_array(f"floater_frame_{idx}", fdata, FLOATER_W, FLOATER_H))
    lines.append("const uint16_t* const floater_frames[NUM_FLOATER_FRAMES] PROGMEM = {")
    for idx in range(len(floater_frames)):
        lines.append(f"  floater_frame_{idx}{',' if idx < len(floater_frames) - 1 else ''}")
    lines.append("};\n")

    lines.append("const uint16_t* const fish_sprites[NUM_FISH_TYPES] PROGMEM = {")
    for i, fn in enumerate(fish_names):
        lines.append(f"  {fn}{',' if i < len(fish_names) - 1 else ''}")
    lines.append("};\n")

    with open(os.path.join(INCLUDE_DIR, "fishing_sprites.h"), "w") as f:
        f.write("\n".join(lines))


def generate_bugs():
    fly_frames = extract_gif_nonblank_frames(os.path.join(DOWNLOAD_DIR, "fly.gif"), BUG_W, BUG_H)
    bfly_frames = extract_gif_nonblank_frames(os.path.join(DOWNLOAD_DIR, "butterfly.gif"), BUG_W, BUG_H, red_greenscreen=True)
    print(f"  fly frames: {len(fly_frames)}, butterfly frames: {len(bfly_frames)}")
    lines = [
        "// Auto-generated multi-frame WigglePaint bug sprites",
        "#pragma once",
        "#include <Arduino.h>",
        "",
        f"#define BUG_SPRITE_W {BUG_W}",
        f"#define BUG_SPRITE_H {BUG_H}",
        f"#define NUM_FLY_FRAMES {len(fly_frames)}",
        f"#define NUM_BFLY_FRAMES {len(bfly_frames)}",
        f"#define COLOR_BUG_BG 0x{FUR_RGB565:04X}",
        f"#define BUTTERFLY_WING_MASK 0x{BUTTERFLY_WING_MASK:04X}",
        "",
    ]
    for i, fdata in enumerate(fly_frames):
        lines.extend(format_array(f"bug_fly_frame_{i}", fdata, BUG_W, BUG_H))
    lines.append("const uint16_t* const bug_fly_frames[NUM_FLY_FRAMES] PROGMEM = {")
    for i in range(len(fly_frames)):
        lines.append(f"  bug_fly_frame_{i}{',' if i < len(fly_frames) - 1 else ''}")
    lines.append("};\n")

    for i, bdata in enumerate(bfly_frames):
        lines.extend(format_array(f"bug_butterfly_frame_{i}", bdata, BUG_W, BUG_H))
    lines.append("const uint16_t* const bug_butterfly_frames[NUM_BFLY_FRAMES] PROGMEM = {")
    for i in range(len(bfly_frames)):
        lines.append(f"  bug_butterfly_frame_{i}{',' if i < len(bfly_frames) - 1 else ''}")
    lines.append("};\n")

    lines.append("#define bug_fly_sprite bug_fly_frame_0")
    lines.append("#define bug_butterfly_sprite bug_butterfly_frame_0")
    with open(os.path.join(INCLUDE_DIR, "bug_sprites.h"), "w") as f:
        f.write("\n".join(lines))


if __name__ == "__main__":
    generate_treats()
    generate_fishing()
    generate_bugs()
    print("\nAll sprites regenerated!")
