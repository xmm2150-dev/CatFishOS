#!/usr/bin/env python3
"""
Generate compact packed-A4 Roboto fonts and CM13 / Material icons for CatFishOS.

Inputs (Apache 2.0):
  - Roboto-Regular.ttf, Roboto-Medium.ttf, Roboto-Light.ttf
  - CyanogenMod 13.0 (cm-13.0) launcher PNGs (Settings, DeskClock, Calculator,
    FMRadio, AudioFX, Terminal)
  - Material Design Icons 3.0.1 SVGs (rasterized with rsvg-convert)
"""

import argparse
import os
import subprocess
import tempfile
from PIL import Image, ImageDraw, ImageFont


def quant_a4(val: int) -> int:
    return (val * 15 + 127) // 255


def rgb888_to_565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def pack_nibbles(vals: list[int]) -> list[int]:
    out = []
    for i in range(0, len(vals), 2):
        lo = vals[i] & 0x0F
        hi = (vals[i + 1] & 0x0F) if (i + 1) < len(vals) else 0
        out.append(lo | (hi << 4))
    return out


def resize_premultiplied(img: Image.Image, target_w: int, target_h: int) -> Image.Image:
    rgba = img.convert("RGBA")
    if rgba.size == (target_w, target_h):
        return rgba
    w, h = rgba.size
    px = rgba.load()
    pre = Image.new("RGBA", (w, h))
    ppx = pre.load()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            ppx[x, y] = (
                (r * a + 127) // 255,
                (g * a + 127) // 255,
                (b * a + 127) // 255,
                a,
            )
    resized = pre.resize((target_w, target_h), Image.Resampling.LANCZOS)
    rpx = resized.load()
    out = Image.new("RGBA", (target_w, target_h))
    opx = out.load()
    for y in range(target_h):
        for x in range(target_w):
            r, g, b, a = rpx[x, y]
            if a > 0:
                opx[x, y] = (
                    min(255, (r * 255 + a // 2) // a),
                    min(255, (g * 255 + a // 2) // a),
                    min(255, (b * 255 + a // 2) // a),
                    a,
                )
            else:
                opx[x, y] = (0, 0, 0, 0)
    return out


def render_svg_alpha(svg_path: str, size: int) -> Image.Image:
    big = size * 4
    with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tmp:
        tmp_path = tmp.name
    try:
        subprocess.run(
            ["rsvg-convert", "-w", str(big), "-h", str(big), svg_path, "-o", tmp_path],
            check=True,
        )
        im = Image.open(tmp_path).convert("RGBA")
        im = resize_premultiplied(im, size, size)
        return im.split()[3]
    finally:
        if os.path.exists(tmp_path):
            os.unlink(tmp_path)


def make_material_badge(svg_path: str, bg_hex: tuple[int, int, int],
                        fold_hex: tuple[int, int, int], shape: str = "circle") -> Image.Image:
    """Create a 72x72 Material 1 launcher icon badge matching CM13 optical size."""
    s = 72
    im = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    dr = ImageDraw.Draw(im)
    # Subtle drop shadow
    if shape == "circle":
        dr.ellipse((4, 6, 68, 70), fill=(0, 0, 0, 64))
        dr.ellipse((4, 4, 68, 68), fill=bg_hex + (255,))
        # Bottom half subtle shade (classic Material 5-6 long-shadow feel)
        shade = Image.new("RGBA", (s, s), (0, 0, 0, 0))
        sd = ImageDraw.Draw(shade)
        sd.pieslice((4, 4, 68, 68), 0, 180, fill=fold_hex + (90,))
        im = Image.alpha_composite(im, shade)
        # Top crisp highlight arc
        dr = ImageDraw.Draw(im)
        dr.arc((4, 4, 68, 68), 200, 340, fill=(255, 255, 255, 70), width=1)
    else:
        dr.rounded_rectangle((6, 8, 66, 68), radius=8, fill=(0, 0, 0, 64))
        dr.rounded_rectangle((6, 6, 66, 66), radius=8, fill=bg_hex + (255,))
        dr.rounded_rectangle((6, 36, 66, 66), radius=8, fill=fold_hex + (120,))
        dr.rectangle((6, 36, 66, 44), fill=fold_hex + (120,))

    glyph = render_svg_alpha(svg_path, 38)
    # Soft glyph drop shadow
    sh = Image.new("RGBA", (38, 38), (0, 0, 0, 0))
    sh.putalpha(glyph.point(lambda p: (p * 70) // 255))
    im.alpha_composite(sh, (17, 19))
    fg = Image.new("RGBA", (38, 38), (255, 255, 255, 255))
    fg.putalpha(glyph)
    im.alpha_composite(fg, (17, 17))
    return im


def build_font(ttf_path: str, px_size: int, c_name: str, charset: str | None = None):
    font = ImageFont.truetype(ttf_path, px_size)
    ascent, descent = font.getmetrics()
    line_h = ascent + descent
    chars = list(charset) if charset is not None else [chr(c) for c in range(0x20, 0x7F)]
    glyphs = []
    bitmap_bytes = []

    for ch in chars:
        adv = max(1, int(round(font.getlength(ch))))
        cw = px_size * 2 + 8
        ch_h = line_h + 16
        canvas = Image.new("L", (cw, ch_h), 0)
        draw = ImageDraw.Draw(canvas)
        bx, by = 4, 4
        draw.text((bx, by), ch, font=font, fill=255)
        bbox = canvas.getbbox()
        if bbox is None:
            glyphs.append((ord(ch), 0, 0, 0, 0, 0, adv))
            continue
        x0, y0, x1, y1 = bbox
        gw = x1 - x0
        gh = y1 - y0
        xo = x0 - bx
        yo = y0 - by
        crop = canvas.crop(bbox)
        raw = [quant_a4(p) for p in crop.getdata()]
        packed = pack_nibbles(raw)
        off = len(bitmap_bytes)
        assert off <= 0xFFFF, f"font {c_name} bitmap overflow ({off})"
        assert -128 <= xo <= 127 and -128 <= yo <= 127, f"glyph {ch!r} offset out of int8 range ({xo}, {yo})"
        bitmap_bytes.extend(packed)
        glyphs.append((ord(ch), off, gw, gh, xo, yo, adv))

    return {
        "name": c_name,
        "line_h": line_h,
        "ascent": ascent,
        "glyphs": glyphs,
        "bitmap": bitmap_bytes,
        "contiguous": charset is None,
    }


def make_a4_icon(alpha_img: Image.Image, c_name: str):
    w, h = alpha_img.size
    raw = [quant_a4(p) for p in alpha_img.getdata()]
    return {"name": c_name, "w": w, "h": h, "a4": pack_nibbles(raw)}


def make_rgba_icon(img: Image.Image, size: int, c_name: str):
    im = resize_premultiplied(img, size, size)
    px = list(im.getdata())
    rgb = [rgb888_to_565(r, g, b) for r, g, b, _ in px]
    a4 = pack_nibbles([quant_a4(a) for _, _, _, a in px])
    return {"name": c_name, "w": size, "h": size, "rgb565": rgb, "a4": a4}


def make_wifi_bars(level: int, size: int = 16) -> Image.Image:
    """Crisp Material Design 1 stepped Wi-Fi arc wedge (4x supersampled)."""
    big = size * 4
    im = Image.new("L", (big, big), 0)
    dr = ImageDraw.Draw(im)
    cx, cy = big // 2, int(big * 0.80)
    max_r = int(big * 0.66)
    # Full wedge background faint, filled wedge bright (exact Android 5-7 style)
    box = (cx - max_r, cy - max_r, cx + max_r, cy + max_r)
    dr.pieslice(box, 226, 314, fill=76)
    if level > 0:
        r = int(max_r * (level / 4.0))
        b2 = (cx - r, cy - r, cx + r, cy + r)
        dr.pieslice(b2, 226, 314, fill=255)
    return im.resize((size, size), Image.Resampling.LANCZOS)


def fmt_u8(data: list[int], cols: int = 16) -> str:
    lines = []
    for i in range(0, len(data), cols):
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in data[i:i + cols]) + ",")
    return "\n".join(lines)


def fmt_u16(data: list[int], cols: int = 10) -> str:
    lines = []
    for i in range(0, len(data), cols):
        lines.append("    " + ", ".join(f"0x{w:04X}" for w in data[i:i + cols]) + ",")
    return "\n".join(lines)


def main():
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser()
    ap.add_argument(
        "--ref",
        default=os.path.join(repo_root, "assets", "cm13_ref"),
        help="Directory with CM13 fonts, PNGs, and SVGs (default: assets/cm13_ref)",
    )
    ap.add_argument(
        "--out-dir",
        default=os.path.join(repo_root, "src", "ui"),
        help="Output directory (default: src/ui)",
    )
    args = ap.parse_args()

    ref = args.ref
    svg_dir = os.path.join(ref, "icons", "svg")
    png_dir = os.path.join(ref, "icons")
    os.makedirs(args.out_dir, exist_ok=True)

    f_reg = os.path.join(ref, "Roboto-Regular.ttf")
    f_med = os.path.join(ref, "Roboto-Medium.ttf")
    f_lgt = os.path.join(ref, "Roboto-Light.ttf")

    fonts = [
        build_font(f_reg, 11, "g_font_sm"),
        build_font(f_reg, 13, "g_font_md"),
        build_font(f_med, 14, "g_font_bd"),
        build_font(f_reg, 22, "g_font_lg", "0123456789:.-+*/=%() MHzkKmVErCxo"),
        build_font(f_lgt, 44, "g_font_clock", "0123456789:.- "),
    ]

    a4_icons = [
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "arrow_back.svg"), 18), "g_ic_back"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "refresh.svg"), 16), "g_ic_refresh"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "settings.svg"), 16), "g_ic_settings"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "wifi.svg"), 16), "g_ic_wifi"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "wifi_off.svg"), 16), "g_ic_wifi_off"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "usb.svg"), 13), "g_ic_usb"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "brightness.svg"), 16), "g_ic_bright"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "theme.svg"), 16), "g_ic_theme"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "vol_off.svg"), 16), "g_ic_mute"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "vol_up.svg"), 16), "g_ic_vol"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "power.svg"), 16), "g_ic_power"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "flash_on.svg"), 16), "g_ic_flash"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "memory.svg"), 16), "g_ic_cpu"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "lock.svg"), 20), "g_ic_lock"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "lock_open.svg"), 20), "g_ic_lock_open"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "info.svg"), 16), "g_ic_info"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "backspace.svg"), 16), "g_ic_bs"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "check.svg"), 16), "g_ic_check"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "phone.svg"), 16), "g_ic_phone"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "bat_std.svg"), 16), "g_ic_bat"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "bat_chg.svg"), 13), "g_ic_stat_bat_chg"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "bat_full.svg"), 13), "g_ic_stat_bat_full"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "expand_more.svg"), 16), "g_ic_expand_more"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "expand_less.svg"), 16), "g_ic_expand_less"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "chevron_right.svg"), 16), "g_ic_chevron"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "play_arrow.svg"), 20), "g_ic_play"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "pause.svg"), 20), "g_ic_pause"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "skip_prev.svg"), 18), "g_ic_prev"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "skip_next.svg"), 18), "g_ic_next"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "notifications.svg"), 16), "g_ic_notif"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "tune.svg"), 16), "g_ic_tune"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "developer.svg"), 16), "g_ic_dev"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "radio.svg"), 16), "g_ic_radio"),
        make_a4_icon(render_svg_alpha(os.path.join(svg_dir, "speaker.svg"), 16), "g_ic_speaker"),
        make_a4_icon(make_wifi_bars(0, 14), "g_ic_stat_wifi_0"),
        make_a4_icon(make_wifi_bars(1, 14), "g_ic_stat_wifi_1"),
        make_a4_icon(make_wifi_bars(2, 14), "g_ic_stat_wifi_2"),
        make_a4_icon(make_wifi_bars(3, 14), "g_ic_stat_wifi_3"),
        make_a4_icon(make_wifi_bars(4, 14), "g_ic_stat_wifi_4"),
    ]

    launcher_size = 36
    rgba_icons = [
        make_rgba_icon(Image.open(os.path.join(png_dir, "ic_launcher_settings.png")), launcher_size, "g_ic_app_settings"),
        make_rgba_icon(Image.open(os.path.join(png_dir, "ic_launcher_clock.png")), launcher_size, "g_ic_app_clock"),
        make_rgba_icon(make_material_badge(os.path.join(svg_dir, "memory.svg"), (0, 121, 107), (0, 77, 64), "circle"), launcher_size, "g_ic_app_sysmon"),
        make_rgba_icon(Image.open(os.path.join(png_dir, "ic_launcher_term.png")), launcher_size, "g_ic_app_console"),
        make_rgba_icon(Image.open(os.path.join(png_dir, "ic_launcher_calc.png")), launcher_size, "g_ic_app_calc"),
        make_rgba_icon(make_material_badge(os.path.join(svg_dir, "touch.svg"), (0, 151, 167), (0, 96, 100), "circle"), launcher_size, "g_ic_app_touch"),
        make_rgba_icon(Image.open(os.path.join(png_dir, "ic_launcher_fm.png")), launcher_size, "g_ic_app_fmradio"),
        make_rgba_icon(Image.open(os.path.join(png_dir, "ic_launcher_audio.png")), launcher_size, "g_ic_app_audio"),
    ]

    h_path = os.path.join(args.out_dir, "ui_assets.h")
    c_path = os.path.join(args.out_dir, "ui_assets.c")

    with open(h_path, "w") as f:
        f.write(
            "/*\n"
            " * ui_assets.h - Packed-A4 Roboto fonts and Material/CM13 icons.\n"
            " * Generated by tools/gen_ui_assets.py (Apache 2.0 assets).\n"
            " */\n"
            "#ifndef CATFISHOS_UI_ASSETS_H\n"
            "#define CATFISHOS_UI_ASSETS_H\n\n"
            "#include <stdint.h>\n\n"
            "struct gfx_glyph {\n"
            "    uint16_t offset;\n"
            "    uint8_t  code;\n"
            "    uint8_t  w;\n"
            "    uint8_t  h;\n"
            "    int8_t   x_off;\n"
            "    int8_t   y_off;\n"
            "    uint8_t  x_adv;\n"
            "};\n\n"
            "struct gfx_font {\n"
            "    uint8_t                 line_h;\n"
            "    uint8_t                 ascent;\n"
            "    uint8_t                 count;\n"
            "    uint8_t                 ascii_fast; /* 1 = code-0x20 direct index */\n"
            "    const struct gfx_glyph *glyphs;\n"
            "    const uint8_t          *bitmap;     /* packed 4-bit nibbles */\n"
            "};\n\n"
            "struct gfx_icon_a4 {\n"
            "    uint8_t        w;\n"
            "    uint8_t        h;\n"
            "    const uint8_t *a4; /* packed 4-bit nibbles */\n"
            "};\n\n"
            "struct gfx_icon_rgb565 {\n"
            "    uint8_t         w;\n"
            "    uint8_t         h;\n"
            "    const uint16_t *rgb565;\n"
            "    const uint8_t  *a4; /* packed 4-bit nibbles */\n"
            "};\n\n"
        )
        for ft in fonts:
            f.write(f"extern const struct gfx_font {ft['name']};\n")
        f.write("\n")
        for ic in a4_icons:
            f.write(f"extern const struct gfx_icon_a4 {ic['name']};\n")
        f.write("\n")
        for ic in rgba_icons:
            f.write(f"extern const struct gfx_icon_rgb565 {ic['name']};\n")
        f.write("\n#endif /* CATFISHOS_UI_ASSETS_H */\n")

    with open(c_path, "w") as f:
        f.write(
            "/*\n"
            " * ui_assets.c - Packed-A4 Roboto fonts and Material/CM13 icons.\n"
            " * Sources (Apache License 2.0): Roboto TTF, Material Design Icons 3.0.1,\n"
            " * and CyanogenMod 13.0 (cm-13.0) Settings/DeskClock/Calculator/FMRadio/\n"
            " * AudioFX/Terminal launcher icons. Generated by tools/gen_ui_assets.py.\n"
            " */\n"
            '#include "ui_assets.h"\n\n'
        )
        for ft in fonts:
            nm = ft["name"]
            f.write(f"static const uint8_t {nm}_bmp[] = {{\n{fmt_u8(ft['bitmap'])}\n}};\n\n")
            f.write(f"static const struct gfx_glyph {nm}_glyphs[{len(ft['glyphs'])}] = {{\n")
            for code, off, gw, gh, xo, yo, adv in ft["glyphs"]:
                f.write(f"    {{ {off}U, {code}U, {gw}U, {gh}U, {xo}, {yo}, {adv}U }},\n")
            f.write("};\n\n")
            fast = 1 if ft["contiguous"] else 0
            f.write(
                f"const struct gfx_font {nm} = {{\n"
                f"    .line_h = {ft['line_h']}U, .ascent = {ft['ascent']}U,\n"
                f"    .count = {len(ft['glyphs'])}U, .ascii_fast = {fast}U,\n"
                f"    .glyphs = {nm}_glyphs, .bitmap = {nm}_bmp,\n"
                "};\n\n"
            )
        for ic in a4_icons:
            nm = ic["name"]
            f.write(f"static const uint8_t {nm}_a4[] = {{\n{fmt_u8(ic['a4'])}\n}};\n\n")
            f.write(f"const struct gfx_icon_a4 {nm} = {{ {ic['w']}U, {ic['h']}U, {nm}_a4 }};\n\n")
        for ic in rgba_icons:
            nm = ic["name"]
            f.write(f"static const uint16_t {nm}_rgb[] = {{\n{fmt_u16(ic['rgb565'])}\n}};\n\n")
            f.write(f"static const uint8_t {nm}_a4[] = {{\n{fmt_u8(ic['a4'])}\n}};\n\n")
            f.write(
                f"const struct gfx_icon_rgb565 {nm} = {{\n"
                f"    {ic['w']}U, {ic['h']}U, {nm}_rgb, {nm}_a4\n}};\n\n"
            )

    font_b = sum(len(ft["bitmap"]) + len(ft["glyphs"]) * 8 for ft in fonts)
    a4_b = sum(len(ic["a4"]) for ic in a4_icons)
    rgba_b = sum(len(ic["rgb565"]) * 2 + len(ic["a4"]) for ic in rgba_icons)
    print(f"[+] fonts={font_b} B, a4_icons={a4_b} B, rgba_icons={rgba_b} B, total={font_b + a4_b + rgba_b} B")
    for ft in fonts:
        print(f"    {ft['name']}: {len(ft['bitmap'])} B bmp + {len(ft['glyphs']) * 8} B glyphs (lh={ft['line_h']}, asc={ft['ascent']})")


if __name__ == "__main__":
    main()
