#!/usr/bin/env python3
"""
Generate compact RGB565+A4 icon and proportional A4 font C assets for CatFishOS
from AOSP Apache-2.0 resources (/tmp/aosp_ref).
"""

import argparse
import os
from PIL import Image, ImageDraw, ImageFont


def quant_a4(val_0_255: int) -> int:
    return (val_0_255 * 15 + 127) // 255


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
    # Trim completely transparent borders slightly if icon has big mdpi outer padding?
    # Keep AOSP canvas proportions so launcher icons keep uniform optical size.
    px = rgba.load()
    pre = Image.new("RGBA", (w, h))
    ppx = pre.load()
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            ppx[x, y] = ((r * a + 127) // 255, (g * a + 127) // 255, (b * a + 127) // 255, a)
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


def build_font(ttf_path: str, px_size: int, c_name: str):
    font = ImageFont.truetype(ttf_path, px_size)
    ascent, descent = font.getmetrics()
    line_h = ascent + descent
    glyphs = []
    bitmap = []

    for code in range(0x20, 0x7F):
        ch = chr(code)
        adv = max(1, int(round(font.getlength(ch))))
        canvas = Image.new("L", (px_size * 2, px_size * 2), 0)
        draw = ImageDraw.Draw(canvas)
        # Draw at baseline (4, ascent + 2)
        bx, by = 4, 4
        draw.text((bx, by), ch, font=font, fill=255)
        bbox = canvas.getbbox()
        if bbox is None:
            glyphs.append((0, 0, 0, 0, 0, adv))
            continue
        x0, y0, x1, y1 = bbox
        gw = x1 - x0
        gh = y1 - y0
        x_off = x0 - bx
        y_off = y0 - by
        vals = []
        cpx = canvas.load()
        for yy in range(y0, y1):
            for xx in range(x0, x1):
                vals.append(quant_a4(cpx[xx, yy]))
        packed = pack_nibbles(vals)
        offset = len(bitmap)
        bitmap.extend(packed)
        glyphs.append((offset, gw, gh, x_off, y_off, adv))

    return {
        "name": c_name,
        "line_h": line_h,
        "ascent": ascent,
        "glyphs": glyphs,
        "bitmap": bitmap,
    }


def build_a4_icon(png_path: str, target_w: int, target_h: int, c_name: str):
    img = Image.open(png_path)
    if target_w <= 0 or target_h <= 0:
        target_w, target_h = img.size
        rgba = img.convert("RGBA")
    else:
        rgba = resize_premultiplied(img, target_w, target_h)
    px = rgba.load()
    vals = []
    for y in range(target_h):
        for x in range(target_w):
            vals.append(quant_a4(px[x, y][3]))
    return {
        "name": c_name,
        "w": target_w,
        "h": target_h,
        "a4": pack_nibbles(vals),
    }


def rgba_to_dict(rgba: Image.Image, target_w: int, target_h: int, c_name: str):
    px = rgba.load()
    rgb = []
    alphas = []
    for y in range(target_h):
        for x in range(target_w):
            r, g, b, a = px[x, y]
            rgb.append(rgb888_to_565(r, g, b))
            alphas.append(quant_a4(a))
    return {
        "name": c_name,
        "w": target_w,
        "h": target_h,
        "rgb565": rgb,
        "a4": pack_nibbles(alphas),
    }


def build_rgb565_icon(png_path: str, target_w: int, target_h: int, c_name: str):
    img = Image.open(png_path)
    rgba = resize_premultiplied(img, target_w, target_h)
    return rgba_to_dict(rgba, target_w, target_h, c_name)


def draw_rounded_tile(w: int, h: int, r: int, top_rgb, bot_rgb, border_rgb) -> Image.Image:
    im = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    # Shadow
    d.rounded_rectangle((8, 12, w - 8, h - 4), radius=r, fill=(0, 0, 0, 120))
    # Base gradient via horizontal bands masked to rounded rect
    grad = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gd = ImageDraw.Draw(grad)
    for y in range(8, h - 8):
        t = (y - 8) / max(1, (h - 17))
        col = tuple(int(top_rgb[i] * (1 - t) + bot_rgb[i] * t) for i in range(3)) + (255,)
        gd.line((8, y, w - 8, y), fill=col)
    mask = Image.new("L", (w, h), 0)
    md = ImageDraw.Draw(mask)
    md.rounded_rectangle((8, 8, w - 9, h - 9), radius=r, fill=255)
    im.paste(grad, (0, 0), mask)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((8, 8, w - 9, h - 9), radius=r, outline=border_rgb + (255,), width=4)
    # Top 1px highlight
    d.line((8 + r, 12, w - 9 - r, 12), fill=(255, 255, 255, 55), width=3)
    return im


def gen_wifi_a4_icon(size: int, level: int, is_settings: bool, c_name: str):
    """Generate 8x-supersampled Android 4.0 ICS / Holo Wi-Fi fan A4 icon."""
    s = size * 8
    im = Image.new("L", (s, s), 0)
    d = ImageDraw.Draw(im)
    cx = s / 2.0
    cy = s * (0.80 if is_settings else 0.81)
    ang0, ang1 = 225, 315
    if is_settings:
        dot_r = s * 0.105
        arc_specs = [(s * 0.255, s * 0.088), (s * 0.445, s * 0.088), (s * 0.635, s * 0.088)]
        d.ellipse((cx - dot_r, cy - dot_r, cx + dot_r, cy + dot_r), fill=255)
        for i, (rad, thick) in enumerate(arc_specs):
            if i < level:
                d.arc((cx - rad, cy - rad, cx + rad, cy + rad),
                      start=ang0, end=ang1, fill=255, width=max(1, int(round(thick))))
    else:
        dot_r = s * (0.115 if level >= 1 else 0.085)
        arc_specs = [(s * 0.275, s * 0.095), (s * 0.470, s * 0.095), (s * 0.665, s * 0.095)]
        d.ellipse((cx - dot_r, cy - dot_r, cx + dot_r, cy + dot_r), fill=255)
        for i, (rad, thick) in enumerate(arc_specs):
            if i < (level - 1):
                d.arc((cx - rad, cy - rad, cx + rad, cy + rad),
                      start=ang0, end=ang1, fill=255, width=max(1, int(round(thick))))
    small = im.resize((size, size), Image.Resampling.LANCZOS)
    px = small.load()
    vals = [quant_a4(px[x, y]) for y in range(size) for x in range(size)]
    return {"name": c_name, "w": size, "h": size, "a4": pack_nibbles(vals)}


def gen_sysmon_icon(c_name: str):
    s = 144
    im = draw_rounded_tile(s, s, 20, (34, 44, 58), (16, 21, 29), (86, 108, 134))
    d = ImageDraw.Draw(im)
    # Subtle oscilloscope grid
    for gx in (40, 72, 104):
        d.line((gx, 22, gx, 122), fill=(52, 74, 96, 110), width=2)
    for gy in (44, 72, 100):
        d.line((22, gy, 122, gy), fill=(52, 74, 96, 110), width=2)
    # Activity waveform
    pts = [(20, 82), (40, 82), (52, 98), (66, 38), (82, 108), (96, 62), (108, 82), (124, 82)]
    d.line(pts, fill=(51, 181, 229, 120), width=12, joint="curve")
    d.line(pts, fill=(153, 204, 0, 255), width=7, joint="curve")
    d.ellipse((102, 74, 118, 90), fill=(210, 255, 160, 255))
    return rgba_to_dict(resize_premultiplied(im, 36, 36), 36, 36, c_name)


def gen_console_icon(c_name: str):
    s = 144
    im = draw_rounded_tile(s, s, 18, (30, 36, 44), (16, 19, 24), (82, 92, 106))
    d = ImageDraw.Draw(im)
    # Title bar strip
    d.rounded_rectangle((12, 12, s - 13, 38), radius=10, fill=(54, 62, 74, 255))
    d.rectangle((12, 26, s - 13, 38), fill=(54, 62, 74, 255))
    for i, col in enumerate(((230, 90, 80, 255), (235, 185, 65, 255), (135, 200, 60, 255))):
        cx = 26 + i * 16
        d.ellipse((cx - 5, 20, cx + 5, 30), fill=col)
    # Prompt '>_'
    d.line([(28, 56), (56, 76), (28, 96)], fill=(153, 204, 0, 255), width=11, joint="curve")
    d.rectangle((66, 90, 112, 101), fill=(51, 181, 229, 255))
    return rgba_to_dict(resize_premultiplied(im, 36, 36), 36, 36, c_name)


def gen_calc_icon(c_name: str):
    s = 144
    im = draw_rounded_tile(s, s, 20, (56, 62, 70), (34, 38, 44), (96, 104, 116))
    d = ImageDraw.Draw(im)
    # 2x2 AOSP ICS calculator grid
    d.rounded_rectangle((16, 16, 68, 68), radius=8, fill=(76, 84, 94, 255))
    d.rounded_rectangle((76, 16, 128, 68), radius=8, fill=(76, 84, 94, 255))
    d.rounded_rectangle((16, 76, 68, 128), radius=8, fill=(76, 84, 94, 255))
    d.rounded_rectangle((76, 76, 128, 128), radius=8, fill=(0, 145, 205, 255))
    # '+'
    d.line((42, 27, 42, 57), fill=(242, 242, 242, 255), width=7)
    d.line((27, 42, 57, 42), fill=(242, 242, 242, 255), width=7)
    # '-'
    d.line((87, 42, 117, 42), fill=(242, 242, 242, 255), width=7)
    # 'x'
    d.line((29, 89, 55, 115), fill=(242, 242, 242, 255), width=7)
    d.line((55, 89, 29, 115), fill=(242, 242, 242, 255), width=7)
    # '='
    d.line((87, 94, 117, 94), fill=(255, 255, 255, 255), width=7)
    d.line((87, 110, 117, 110), fill=(255, 255, 255, 255), width=7)
    return rgba_to_dict(resize_premultiplied(im, 36, 36), 36, 36, c_name)


def gen_touch_icon(c_name: str):
    s = 144
    im = draw_rounded_tile(s, s, 20, (24, 34, 48), (12, 18, 28), (72, 108, 140))
    d = ImageDraw.Draw(im)
    cx, cy = s // 2, s // 2
    d.ellipse((cx - 42, cy - 42, cx + 42, cy + 42), outline=(51, 181, 229, 130), width=5)
    d.ellipse((cx - 26, cy - 26, cx + 26, cy + 26), outline=(51, 181, 229, 230), width=6)
    d.line((cx - 46, cy, cx - 14, cy), fill=(200, 238, 255, 200), width=4)
    d.line((cx + 14, cy, cx + 46, cy), fill=(200, 238, 255, 200), width=4)
    d.line((cx, cy - 46, cx, cy - 14), fill=(200, 238, 255, 200), width=4)
    d.line((cx, cy + 14, cx, cy + 46), fill=(200, 238, 255, 200), width=4)
    d.ellipse((cx - 10, cy - 10, cx + 10, cy + 10), fill=(235, 250, 255, 255))
    return rgba_to_dict(resize_premultiplied(im, 36, 36), 36, 36, c_name)


def fmt_u8(data: list[int]) -> str:
    lines = []
    for i in range(0, len(data), 16):
        chunk = ", ".join(f"0x{b:02X}U" for b in data[i : i + 16])
        lines.append(f"    {chunk},")
    return "\n".join(lines)


def fmt_u16(data: list[int]) -> str:
    lines = []
    for i in range(0, len(data), 12):
        chunk = ", ".join(f"0x{v:04X}U" for v in data[i : i + 12])
        lines.append(f"    {chunk},")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--aosp-dir", default="/tmp/aosp_ref")
    ap.add_argument("--out-dir", default="dwdtoolsrc/CatFishOS/src/ui")
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    fw_ics = os.path.join(args.aosp_dir, "fw_ics")

    fonts = [
        build_font(os.path.join(fw_ics, "data/fonts/Roboto-Regular.ttf"), 11, "g_font_ui_sm"),
        build_font(os.path.join(fw_ics, "data/fonts/Roboto-Regular.ttf"), 13, "g_font_ui_md"),
        build_font(os.path.join(fw_ics, "data/fonts/Roboto-Bold.ttf"), 14, "g_font_ui_bd"),
        build_font(os.path.join(fw_ics, "data/fonts/Roboto-Regular.ttf"), 22, "g_font_ui_xl"),
    ]

    settings_res = os.path.join(args.aosp_dir, "app_Settings/res/drawable-mdpi")
    sysui_res = os.path.join(fw_ics, "packages/SystemUI/res/drawable-mdpi")
    fw_mdpi = os.path.join(fw_ics, "core/res/res/drawable-mdpi")
    a4_icons = [
        build_a4_icon(os.path.join(fw_ics, "core/res/res/drawable-ldpi/stat_sys_battery_100.png"), 0, 0, "g_ic_stat_bat"),
        gen_wifi_a4_icon(18, 0, False, "g_ic_stat_wifi_0"),
        gen_wifi_a4_icon(18, 1, False, "g_ic_stat_wifi_1"),
        gen_wifi_a4_icon(18, 2, False, "g_ic_stat_wifi_2"),
        gen_wifi_a4_icon(18, 3, False, "g_ic_stat_wifi_3"),
        gen_wifi_a4_icon(18, 4, False, "g_ic_stat_wifi_4"),
        gen_wifi_a4_icon(24, 3, True, "g_ic_set_wifi"),
        build_a4_icon(os.path.join(fw_ics, "core/res/res/drawable-ldpi/stat_sys_data_usb.png"), 0, 0, "g_ic_stat_usb"),
        build_a4_icon(os.path.join(fw_mdpi, "ic_menu_search_holo_dark.png"), 20, 20, "g_ic_menu_search"),
        build_a4_icon(os.path.join(fw_mdpi, "ic_menu_refresh.png"), 20, 20, "g_ic_menu_refresh"),
        build_a4_icon(os.path.join(sysui_res, "ic_notify_quicksettings_normal.png"), 20, 20, "g_ic_notify_qs"),
        build_a4_icon(os.path.join(args.aosp_dir, "launcher_ics/res/drawable-mdpi/ic_home_all_apps_holo_dark.png"), 32, 32, "g_ic_all_apps"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_display.png"), 24, 24, "g_ic_set_display"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_battery.png"), 24, 24, "g_ic_set_battery"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_dock.png"), 24, 24, "g_ic_set_usb"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_date_time.png"), 24, 24, "g_ic_set_time"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_language.png"), 24, 24, "g_ic_set_input"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_storage.png"), 24, 24, "g_ic_set_storage"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_about.png"), 24, 24, "g_ic_set_about"),
        build_a4_icon(os.path.join(settings_res, "ic_settings_development.png"), 24, 24, "g_ic_qs_console"),
        build_a4_icon(os.path.join(settings_res, "ic_appwidget_settings_brightness_full_holo.png"), 24, 24, "g_ic_qs_brightness"),
        build_a4_icon(os.path.join(fw_mdpi, "ic_lock_idle_lock.png"), 24, 24, "g_ic_qs_lock"),
        build_a4_icon(os.path.join(fw_mdpi, "ic_lock_power_off.png"), 24, 24, "g_ic_qs_power"),
        build_a4_icon(os.path.join(fw_mdpi, "ic_lockscreen_unlock_normal.png"), 24, 24, "g_ic_lock_unlock"),
        build_a4_icon(os.path.join(fw_mdpi, "ic_lock_lock.png"), 20, 20, "g_ic_lock_padlock"),
        build_a4_icon(os.path.join(fw_mdpi, "ic_lock_ringer_on.png"), 20, 20, "g_ic_lock_sound"),
    ]

    rgba_icons = [
        build_rgb565_icon(os.path.join(args.aosp_dir, "development/apps/Development/res/mipmap-mdpi/ic_launcher_devtools.png"), 36, 36, "g_ic_app_sysmon"),
        gen_console_icon("g_ic_app_console"),
        build_rgb565_icon(os.path.join(args.aosp_dir, "app_Calculator/res/mipmap-mdpi/ic_launcher_calculator.png"), 36, 36, "g_ic_app_calc"),
        build_rgb565_icon(os.path.join(args.aosp_dir, "development/apps/GestureBuilder/res/drawable-mdpi/ic_gesturebuilder.png"), 36, 36, "g_ic_app_touch"),
        build_rgb565_icon(os.path.join(args.aosp_dir, "app_Settings/res/mipmap-mdpi/ic_launcher_settings.png"), 36, 36, "g_ic_app_settings"),
        build_rgb565_icon(os.path.join(args.aosp_dir, "app_DeskClock/res/mipmap-mdpi/ic_launcher_alarmclock.png"), 36, 36, "g_ic_app_clock"),
    ]

    h_path = os.path.join(args.out_dir, "ui_assets.h")
    c_path = os.path.join(args.out_dir, "ui_assets.c")

    with open(h_path, "w") as f:
        f.write(
            "/*\n"
            " * ui_assets.h - AOSP (Apache 2.0) proportional A4 Roboto fonts and quantized icons.\n"
            " * Auto-generated by tools/gen_ui_assets.py.\n"
            " */\n"
            "#ifndef CATFISHOS_UI_ASSETS_H\n"
            "#define CATFISHOS_UI_ASSETS_H\n\n"
            "#include <stdint.h>\n\n"
            "struct gfx_glyph {\n"
            "    uint16_t offset;\n"
            "    uint8_t  w;\n"
            "    uint8_t  h;\n"
            "    int8_t   x_off;\n"
            "    int8_t   y_off;\n"
            "    uint8_t  x_adv;\n"
            "};\n\n"
            "struct gfx_font {\n"
            "    uint8_t                line_h;\n"
            "    uint8_t                ascent;\n"
            "    const struct gfx_glyph *glyphs;\n"
            "    const uint8_t          *bitmap;\n"
            "};\n\n"
            "struct gfx_icon_a4 {\n"
            "    uint8_t        w;\n"
            "    uint8_t        h;\n"
            "    const uint8_t *a4;\n"
            "};\n\n"
            "struct gfx_icon_rgb565 {\n"
            "    uint8_t         w;\n"
            "    uint8_t         h;\n"
            "    const uint16_t *rgb565;\n"
            "    const uint8_t  *a4;\n"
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
            " * ui_assets.c - AOSP (Apache License 2.0) fonts & quantized icons.\n"
            " * Sources: Android Open Source Project android-4.0.4_r2.1 (Roboto TTF,\n"
            " * frameworks/base SystemUI & core drawables, Launcher2/Contacts/Mms/Browser/\n"
            " * Settings/DeskClock mdpi icons). Generated by tools/gen_ui_assets.py.\n"
            " */\n"
            '#include "ui_assets.h"\n\n'
        )
        for ft in fonts:
            nm = ft["name"]
            f.write(f"static const uint8_t {nm}_bmp[] = {{\n{fmt_u8(ft['bitmap'])}\n}};\n\n")
            f.write(f"static const struct gfx_glyph {nm}_glyphs[95] = {{\n")
            for off, gw, gh, xo, yo, adv in ft["glyphs"]:
                f.write(f"    {{ {off}U, {gw}U, {gh}U, {xo}, {yo}, {adv}U }},\n")
            f.write("};\n\n")
            f.write(
                f"const struct gfx_font {nm} = {{\n"
                f"    .line_h = {ft['line_h']}U, .ascent = {ft['ascent']}U,\n"
                f"    .glyphs = {nm}_glyphs, .bitmap = {nm}_bmp,\n"
                "};\n\n"
            )
        for ic in a4_icons:
            nm = ic["name"]
            f.write(f"static const uint8_t {nm}_a4[] = {{\n{fmt_u8(ic['a4'])}\n}};\n\n")
            f.write(
                f"const struct gfx_icon_a4 {nm} = {{ {ic['w']}U, {ic['h']}U, {nm}_a4 }};\n\n"
            )
        for ic in rgba_icons:
            nm = ic["name"]
            f.write(f"static const uint16_t {nm}_rgb[] = {{\n{fmt_u16(ic['rgb565'])}\n}};\n\n")
            f.write(f"static const uint8_t {nm}_a4[] = {{\n{fmt_u8(ic['a4'])}\n}};\n\n")
            f.write(
                f"const struct gfx_icon_rgb565 {nm} = {{\n"
                f"    {ic['w']}U, {ic['h']}U, {nm}_rgb, {nm}_a4\n}};\n\n"
            )

    total_bytes = (
        sum(len(ft["bitmap"]) + len(ft["glyphs"]) * 8 for ft in fonts)
        + sum(len(ic["a4"]) for ic in a4_icons)
        + sum(len(ic["rgb565"]) * 2 + len(ic["a4"]) for ic in rgba_icons)
    )
    print(f"[+] generated {h_path} & {c_path}: ~{total_bytes} B total assets")


if __name__ == "__main__":
    main()
