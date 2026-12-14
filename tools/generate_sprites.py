"""
Generate cozy, palette-limited pixel art sprites for ESP32 Tamagotchi:
  1. treat_sprites.h  (all 14 food props + sponge, cozy 10-color pixel art)
  2. fishing_sprites.h (5 cozy pixel-art fish + idle/bent fishing rods)
  3. bug_sprites.h    (fly + butterfly with red-wing greenscreen mask 0xF81F)
"""
import os
import numpy as np
from PIL import Image, ImageEnhance, ImageFilter

UPLOAD_DIR = r"C:\Users\pezda\.gemini\antigravity\brain\8155fed1-7058-4969-ae78-4bfdb4de59ab\.user_uploaded"
FISH_RAW_DIR = r"C:\Users\pezda\Desktop\ESPetagochi-main\assets\fish_raw"
INCLUDE_DIR = r"C:\Users\pezda\Desktop\ESPetagochi-main\firmware\include"

FUR_COLOR = (155, 155, 155)
FUR_RGB565 = 0x9CD3
BUTTERFLY_WING_MASK = 0xF81F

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
ROD_W, ROD_H = 44, 56
BUG_W, BUG_H = 32, 32


def rgb_to_rgb565(r, g, b):
    r, g, b = int(r), int(g), int(b)
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def make_cozy_pixel_art(im, target_w=32, target_h=32, max_colors=10,
                        bg_mode="alpha", add_outline=True, pixel_grid=20,
                        red_greenscreen=False):
    """Convert an image into cozy, palette-limited pixel art with warm ink outline."""
    im_rgba = im.convert("RGBA")
    arr = np.array(im_rgba)

    if bg_mode == "dark":
        is_bg = (arr[:, :, 0] < 35) & (arr[:, :, 1] < 35) & (arr[:, :, 2] < 35)
        arr[is_bg, 3] = 0
    elif bg_mode == "white":
        is_bg = (arr[:, :, 0] > 235) & (arr[:, :, 1] > 235) & (arr[:, :, 2] > 235)
        arr[is_bg, 3] = 0
    else:
        is_bg = arr[:, :, 3] <= 60
        arr[is_bg, 3] = 0

    im_rgba = Image.fromarray(arr, "RGBA")
    fg = ~is_bg

    # 1. Tight bounding box crop
    rows = np.where(np.any(fg, axis=1))[0]
    cols = np.where(np.any(fg, axis=0))[0]
    if len(rows) > 0 and len(cols) > 0:
        im_rgba = im_rgba.crop((cols[0], rows[0], cols[-1] + 1, rows[-1] + 1))

    # 2. Warm cozy saturation & gentle contrast boost (unless hand-drawn)
    if bg_mode != "white":
        rgb = im_rgba.convert("RGB")
        rgb = ImageEnhance.Color(rgb).enhance(1.35)
        rgb = ImageEnhance.Contrast(rgb).enhance(1.2)
        alpha = im_rgba.split()[3]
        im_rgba = Image.merge("RGBA", (*rgb.split(), alpha))

    # 3. Downscale to chunky pixel grid, then nearest-neighbor up to target canvas
    pad = 2 if add_outline else 0
    max_w, max_h = target_w - pad, target_h - pad
    w, h = im_rgba.size
    scale = min(max_w / w, max_h / h)
    new_w = max(4, int(round(w * scale)))
    new_h = max(4, int(round(h * scale)))

    if pixel_grid and bg_mode != "white":
        grid_scale = min(pixel_grid / w, pixel_grid / h)
        gw = max(4, int(round(w * grid_scale)))
        gh = max(4, int(round(h * grid_scale)))
        low = im_rgba.resize((gw, gh), Image.Resampling.BILINEAR)
        scaled = low.resize((new_w, new_h), Image.Resampling.NEAREST)
    else:
        scaled = im_rgba.resize((new_w, new_h), Image.Resampling.NEAREST if bg_mode == "white" else Image.Resampling.LANCZOS)

    canvas = Image.new("RGBA", (target_w, target_h), (0, 0, 0, 0))
    ox = (target_w - new_w) // 2
    oy = (target_h - new_h) // 2
    canvas.paste(scaled, (ox, oy), scaled)

    c_arr = np.array(canvas)
    mask = c_arr[:, :, 3] > 100

    # 4. Warm dark outline around silhouette
    if add_outline:
        mask_im = Image.fromarray(mask.astype(np.uint8) * 255, mode="L")
        dilated = np.array(mask_im.filter(ImageFilter.MaxFilter(3))) > 128
        outline = dilated & ~mask
    else:
        outline = np.zeros_like(mask, dtype=bool)

    # 5. Limited cozy color palette (no dither)
    fg_rgb = canvas.convert("RGB")
    if bg_mode != "white":
        q_arr = np.array(
            fg_rgb.quantize(colors=max_colors, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE).convert("RGB")
        )
    else:
        q_arr = np.array(fg_rgb)

    final_arr = np.full((target_h, target_w, 3), FUR_COLOR, dtype=np.uint8)
    if add_outline:
        final_arr[outline] = [28, 24, 30]
    final_arr[mask] = q_arr[mask]

    rgb565_data = []
    for y in range(target_h):
        for x in range(target_w):
            r, g, b = final_arr[y, x]
            if red_greenscreen and mask[y, x] and r > 170 and g < 85 and b < 85:
                rgb565_data.append(BUTTERFLY_WING_MASK)
                continue
            val = rgb_to_rgb565(r, g, b)
            if (mask[y, x] or outline[y, x]) and (val == FUR_RGB565 or (red_greenscreen and val == BUTTERFLY_WING_MASK)):
                val = 0x9CD4
            rgb565_data.append(val)
    return rgb565_data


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
    print("=== Generating Cozy Pixel Art Treats ===")
    sprites = []
    for filename, name in FOOD_IMAGES:
        filepath = os.path.join(UPLOAD_DIR, filename)
        if not os.path.exists(filepath):
            continue
        im = Image.open(filepath)
        data = make_cozy_pixel_art(
            im, TREAT_W, TREAT_H, max_colors=10,
            bg_mode="dark" if filename.endswith(".jpg") else "alpha",
            add_outline=True, pixel_grid=20
        )
        sprites.append((name, data))
        print(f"  food/{name}: {TREAT_W}x{TREAT_H}")

    sponge_path = os.path.join(UPLOAD_DIR, SPONGE_IMAGE[0])
    sponge_data = (
        make_cozy_pixel_art(Image.open(sponge_path), SPONGE_W, SPONGE_H, max_colors=8, pixel_grid=14)
        if os.path.exists(sponge_path)
        else [FUR_RGB565] * (SPONGE_W * SPONGE_H)
    )

    lines = [
        "// Auto-generated cozy pixel art treat & sponge sprites",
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
    print("\n=== Generating Cozy Pixel Art Fish & Rods ===")
    fish_files = sorted(f for f in os.listdir(FISH_RAW_DIR) if f.lower().endswith(".png"))[:5]
    fish_names = []
    lines = [
        "// Auto-generated cozy pixel art fish & fishing rod sprites",
        "#pragma once",
        "#include <Arduino.h>",
        "",
        f"#define FISH_SPRITE_W {FISH_W}",
        f"#define FISH_SPRITE_H {FISH_H}",
        f"#define ROD_SPRITE_W {ROD_W}",
        f"#define ROD_SPRITE_H {ROD_H}",
        f"#define NUM_FISH_TYPES {len(fish_files)}",
        f"#define COLOR_FISH_BG 0x{FUR_RGB565:04X}",
        "",
    ]
    for idx, fname in enumerate(fish_files):
        im = Image.open(os.path.join(FISH_RAW_DIR, fname))
        data = make_cozy_pixel_art(im, FISH_W, FISH_H, max_colors=10, bg_mode="alpha", add_outline=True, pixel_grid=20)
        vname = f"fish_sprite_{idx}"
        fish_names.append(vname)
        lines.extend(format_array(vname, data, FISH_W, FISH_H))
        print(f"  fish/{vname} <- {fname}")

    rod_idle = make_cozy_pixel_art(Image.open(os.path.join(UPLOAD_DIR, ROD_IDLE_IMAGE)), ROD_W, ROD_H, bg_mode="white", add_outline=False, pixel_grid=None)
    rod_bent = make_cozy_pixel_art(Image.open(os.path.join(UPLOAD_DIR, ROD_BENT_IMAGE)), ROD_W, ROD_H, bg_mode="white", add_outline=False, pixel_grid=None)
    lines.extend(format_array("rod_idle_sprite", rod_idle, ROD_W, ROD_H))
    lines.extend(format_array("rod_bent_sprite", rod_bent, ROD_W, ROD_H))

    lines.append("const uint16_t* const fish_sprites[NUM_FISH_TYPES] PROGMEM = {")
    for i, fn in enumerate(fish_names):
        lines.append(f"  {fn}{',' if i < len(fish_names) - 1 else ''}")
    lines.append("};\n")

    with open(os.path.join(INCLUDE_DIR, "fishing_sprites.h"), "w") as f:
        f.write("\n".join(lines))


def generate_bugs():
    print("\n=== Generating Bug Sprites (Fly + Butterfly w/ Red Mask) ===")
    fly_data = make_cozy_pixel_art(Image.open(os.path.join(UPLOAD_DIR, FLY_IMAGE)), BUG_W, BUG_H, bg_mode="white", add_outline=False, pixel_grid=None)
    bfly_data = make_cozy_pixel_art(Image.open(os.path.join(UPLOAD_DIR, BUTTERFLY_IMAGE)), BUG_W, BUG_H, bg_mode="white", add_outline=False, pixel_grid=None, red_greenscreen=True)
    lines = [
        "// Auto-generated bug sprites for Whack-a-Bug!",
        "#pragma once",
        "#include <Arduino.h>",
        "",
        f"#define BUG_SPRITE_W {BUG_W}",
        f"#define BUG_SPRITE_H {BUG_H}",
        f"#define COLOR_BUG_BG 0x{FUR_RGB565:04X}",
        f"#define BUTTERFLY_WING_MASK 0x{BUTTERFLY_WING_MASK:04X}",
        "",
    ]
    lines.extend(format_array("bug_fly_sprite", fly_data, BUG_W, BUG_H))
    lines.extend(format_array("bug_butterfly_sprite", bfly_data, BUG_W, BUG_H))
    with open(os.path.join(INCLUDE_DIR, "bug_sprites.h"), "w") as f:
        f.write("\n".join(lines))


if __name__ == "__main__":
    generate_treats()
    generate_fishing()
    generate_bugs()
    print("\nAll headers generated successfully!")
