#!/usr/bin/env python3
"""
Convert JPEG/PNG photos into compact 4-color BC1 (4x4 block, 0.5 B/px) C arrays
for CatFishOS photo wallpapers.

Usage:
    python3 tools/gen_wallpaper.py --size 240x320 \
        --out src/ui/ui_wallpaper_assets.c \
        photo.jpg:"Scottish Fold":"Cat"

Note: X-GOLD 215 (PMB8815) devices ship with multiple LCD resolutions
(e.g. 240x320, 240x400, 320x480, 320x240). Pass --size WxH matching the target
board (multiples of 4); ui_wallpaper.c scales/aspect-fills any asset to ctx->w x ctx->h.
"""

from __future__ import annotations

import argparse
import math
import os
import re
import struct
import sys

import numpy as np
from PIL import Image, ImageOps


def rgb888_to_565_np(rgb: np.ndarray) -> np.ndarray:
    r = np.clip(np.rint(rgb[..., 0] * 31.0 / 255.0), 0, 31).astype(np.uint16)
    g = np.clip(np.rint(rgb[..., 1] * 63.0 / 255.0), 0, 63).astype(np.uint16)
    b = np.clip(np.rint(rgb[..., 2] * 31.0 / 255.0), 0, 31).astype(np.uint16)
    return (r << 11) | (g << 5) | b


def rgb565_to_888_val(c: int) -> np.ndarray:
    r = (c >> 11) & 0x1F
    g = (c >> 5) & 0x3F
    b = c & 0x1F
    return np.array([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], dtype=np.float32)


def interp_565_third(ca: int, cb: int) -> int:
    """Exact match for C decoder: ((2 * a + b + 1) * 21846) >> 16."""
    ra, ga, ba = (ca >> 11) & 0x1F, (ca >> 5) & 0x3F, ca & 0x1F
    rb, gb, bb = (cb >> 11) & 0x1F, (cb >> 5) & 0x3F, cb & 0x1F
    r = ((ra * 2 + rb + 1) * 21846) >> 16
    g = ((ga * 2 + gb + 1) * 21846) >> 16
    b = ((ba * 2 + bb + 1) * 21846) >> 16
    return (r << 11) | (g << 5) | b


def palette_4(c0: int, c1: int) -> np.ndarray:
    return np.stack([
        rgb565_to_888_val(c0),
        rgb565_to_888_val(c1),
        rgb565_to_888_val(interp_565_third(c0, c1)),
        rgb565_to_888_val(interp_565_third(c1, c0)),
    ], axis=0)


def encode_bc1_4color(rgb: np.ndarray) -> tuple[bytes, float]:
    """Encode HxW (multiple of 4) float32 RGB image into 4-color BC1 blocks."""
    h, w, _ = rgb.shape
    assert (w & 3) == 0 and (h & 3) == 0, "Dimensions must be multiples of 4"
    out = bytearray()
    dec = np.zeros_like(rgb)
    w_lut = np.array([1.0, 0.0, 2.0 / 3.0, 1.0 / 3.0], dtype=np.float32)

    for by in range(0, h, 4):
        for bx in range(0, w, 4):
            blk = rgb[by:by + 4, bx:bx + 4].reshape(16, 3)
            mean = blk.mean(axis=0)
            xc = blk - mean
            cov = xc.T @ xc
            _, vecs = np.linalg.eigh(cov)
            axis = vecs[:, -1]
            proj = xc @ axis
            c0 = int(rgb888_to_565_np(mean + float(proj.max()) * axis))
            c1 = int(rgb888_to_565_np(mean + float(proj.min()) * axis))

            best_err = float("inf")
            best = (c0, c1, np.zeros(16, dtype=np.int64), palette_4(c0, c1))
            for _ in range(3):
                pal = palette_4(c0, c1)
                dists = ((blk[:, None, :] - pal[None, :, :]) ** 2).sum(axis=2)
                idx = dists.argmin(axis=1)
                err = float(dists[np.arange(16), idx].sum())
                if err < best_err:
                    best_err = err
                    best = (c0, c1, idx.copy(), pal)
                w0 = w_lut[idx]
                w1 = 1.0 - w0
                a00 = float(np.dot(w0, w0))
                a01 = float(np.dot(w0, w1))
                a11 = float(np.dot(w1, w1))
                det = a00 * a11 - a01 * a01
                if det <= 1e-4:
                    break
                b0 = (w0[:, None] * blk).sum(axis=0)
                b1 = (w1[:, None] * blk).sum(axis=0)
                nc0 = int(rgb888_to_565_np((a11 * b0 - a01 * b1) / det))
                nc1 = int(rgb888_to_565_np((-a01 * b0 + a00 * b1) / det))
                if nc0 == c0 and nc1 == c1:
                    break
                c0, c1 = nc0, nc1

            bc0, bc1, bidx, bpal = best
            bits = 0
            for i in range(16):
                bits |= int(bidx[i]) << (2 * i)
            out += struct.pack("<HHI", bc0, bc1, bits)
            dec[by:by + 4, bx:bx + 4] = bpal[bidx].reshape(4, 4, 3)

    mse = float(np.mean((rgb - dec) ** 2))
    psnr = 99.9 if mse == 0.0 else 10.0 * math.log10((255.0 ** 2) / mse)
    return bytes(out), psnr


def parse_spec(spec: str, default_license: str) -> tuple[str, str, str, str]:
    parts = spec.split(":")
    path = parts[0]
    base = os.path.splitext(os.path.basename(path))[0]
    name = parts[1] if len(parts) >= 2 and parts[1] else base
    short_name = parts[2] if len(parts) >= 3 and parts[2] else name[:8]
    license_str = parts[3] if len(parts) >= 4 and parts[3] else default_license
    return path, name, short_name, license_str


def c_ident(name: str) -> str:
    return re.sub(r"[^a-z0-9_]+", "_", name.lower()).strip("_") or "wp"


def format_bytes(data: bytes, indent: str = "    ", cols: int = 16) -> str:
    lines = []
    for i in range(0, len(data), cols):
        chunk = data[i:i + cols]
        lines.append(indent + ", ".join(f"0x{b:02x}U" for b in chunk) + ",")
    return "\n".join(lines)


def main() -> int:
    ap = argparse.ArgumentParser(description="Encode photo wallpapers as 4-color BC1 C assets.")
    ap.add_argument("--size", default="240x320", help="Target WxH (multiples of 4), default 240x320")
    ap.add_argument("--license", default="CC0 1.0 (Public Domain)", help="Default free license string")
    ap.add_argument("--out", default="src/ui/ui_wallpaper_assets.c", help="Output C file path")
    ap.add_argument("photos", nargs="+", help="Photo specs: path[:Display Name[:ShortName[:License]]]")
    args = ap.parse_args()

    m = re.fullmatch(r"(\d+)x(\d+)", args.size.lower())
    if not m:
        print(f"error: invalid --size {args.size!r}, expected WxH", file=sys.stderr)
        return 1
    tw, th = int(m.group(1)), int(m.group(2))
    if tw < 4 or th < 4 or (tw & 3) != 0 or (th & 3) != 0:
        print("error: --size dimensions must be >= 4 and multiples of 4", file=sys.stderr)
        return 1

    entries = []
    chunks = [
        "/* Auto-generated by tools/gen_wallpaper.py - do not edit by hand. */",
        '#include "ui_priv.h"',
        "",
    ]

    for idx, spec in enumerate(args.photos):
        path, name, short_name, license_str = parse_spec(spec, args.license)
        im = ImageOps.exif_transpose(Image.open(path)).convert("RGB")
        im_fit = ImageOps.fit(im, (tw, th), method=Image.Resampling.LANCZOS, centering=(0.5, 0.5))
        arr = np.asarray(im_fit, dtype=np.float32)
        bc1, psnr = encode_bc1_4color(arr)
        avg = arr.mean(axis=(0, 1))
        swatch = int(rgb888_to_565_np(avg))
        sym = f"s_wp_{idx}_{c_ident(short_name)}_bc1"
        print(f"[+] {path} -> {tw}x{th} BC1: {len(bc1)} B, PSNR={psnr:.2f} dB, swatch=0x{swatch:04X}, lic={license_str}")
        chunks.append(f"/* Source: {os.path.basename(path)} ({im.size[0]}x{im.size[1]} -> {tw}x{th} BC1, {psnr:.2f} dB, {license_str}) */")
        chunks.append(f"static const uint8_t {sym}[{len(bc1)}] = {{")
        chunks.append(format_bytes(bc1))
        chunks.append("};")
        chunks.append("")
        entries.append((name, short_name, license_str, tw, th, swatch, sym))

    chunks.append("const struct ui_wallpaper_photo g_ui_wallpapers[] = {")
    for name, short_name, license_str, w, h, swatch, sym in entries:
        chunks.append("    {")
        chunks.append(f'        .name = "{name}",')
        chunks.append(f'        .short_name = "{short_name}",')
        chunks.append(f'        .license = "{license_str}",')
        chunks.append(f"        .width = {w}U,")
        chunks.append(f"        .height = {h}U,")
        chunks.append(f"        .swatch = 0x{swatch:04X}U,")
        chunks.append(f"        .bc1 = {sym},")
        chunks.append("    },")
    chunks.append("};")
    chunks.append("")
    chunks.append(f"const uint32_t g_ui_wallpaper_count = {len(entries)}U;")
    chunks.append("")

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("\n".join(chunks))
    print(f"[+] Wrote {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
