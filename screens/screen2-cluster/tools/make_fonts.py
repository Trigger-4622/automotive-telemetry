#!/usr/bin/env python3
"""Generate anti-aliased 4-bpp Rajdhani motorsport fonts with tabular numerals
for screen2-cluster (src/ui/RaceFonts.h and src/ui/RaceFonts.c).

Uses lv_font_conv against OFL-licensed Rajdhani SemiBold & Bold (Google Fonts)
and normalises U+0030..U+0039 ('0'..'9') to uniform pixel advance widths so
live telemetry readouts never jitter horizontally.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
OUT_H = os.path.join(ROOT, "src", "ui", "RaceFonts.h")
OUT_C = os.path.join(ROOT, "src", "ui", "RaceFonts.c")

URLS = {
    "SemiBold": "https://github.com/google/fonts/raw/main/ofl/rajdhani/Rajdhani-SemiBold.ttf",
    "Bold":     "https://github.com/google/fonts/raw/main/ofl/rajdhani/Rajdhani-Bold.ttf",
}

# Full UI ASCII + degree (U+00B0) + plus-minus (U+00B1)
FULL_RANGE = "0x20-0x7E,0xB0,0xB1"
# Large numeric/telemetry faces: digits, sign/separators, units, and gear letters
TELEM_SYMS = " 0123456789+-.,:/%°ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
HERO_SYMS  = " 0123456789+-.,:/%°PRNDMSLkmh"

FACES = [
    # (c_name, weight, px, range_arg, symbols_arg, fallback_font)
    ("lv_font_rajdhani_14", "SemiBold", 14, FULL_RANGE, None,       "lv_font_montserrat_14"),
    ("lv_font_rajdhani_18", "Bold",     18, FULL_RANGE, None,       "lv_font_montserrat_16"),
    ("lv_font_rajdhani_24", "Bold",     24, FULL_RANGE, None,       "lv_font_montserrat_24"),
    ("lv_font_rajdhani_32", "Bold",     32, FULL_RANGE, None,       "lv_font_montserrat_32"),
    ("lv_font_rajdhani_44", "Bold",     44, None,       TELEM_SYMS, "lv_font_montserrat_40"),
    ("lv_font_rajdhani_64", "Bold",     64, None,       HERO_SYMS,  "lv_font_montserrat_48"),
    ("lv_font_rajdhani_96", "Bold",     96, None,       HERO_SYMS,  "lv_font_montserrat_48"),
]


def find_conv(work):
    for p in ("/tmp/fontgen/node_modules/.bin/lv_font_conv", shutil.which("lv_font_conv")):
        if p and os.path.exists(p):
            return [p]
    subprocess.run(["npm", "--prefix", work, "install", "--no-save", "lv_font_conv@1.5.3"], check=True)
    return [os.path.join(work, "node_modules", ".bin", "lv_font_conv")]


def ensure_ttf(work, weight):
    cached = os.path.join("/tmp/fontgen", f"Rajdhani-{weight}.ttf")
    if os.path.exists(cached):
        return cached
    dst = os.path.join(work, f"Rajdhani-{weight}.ttf")
    if not os.path.exists(dst):
        urllib.request.urlretrieve(URLS[weight], dst)
    return dst


def make_tabular_and_namespace(src, name, fallback):
    """Normalise '0'..'9' advance widths to an exact integer pixel width and
    prefix static tables so all faces can live cleanly in one translation unit."""
    # Order of glyphs in glyph_bitmap matches glyph_dsc[1..N].
    codepoints = [int(m.group(1), 16) for m in re.finditer(r"/\*\s*U\+([0-9A-Fa-f]+)\b", src)]
    dsc_block = re.search(r"(static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc\[\]\s*=\s*\{)(.*?)(\n\};)",
                          src, re.S)
    if not dsc_block:
        raise RuntimeError(f"{name}: glyph_dsc not found")

    row_re = re.compile(
        r"\{\.bitmap_index\s*=\s*(\d+),\s*\.adv_w\s*=\s*(\d+),\s*\.box_w\s*=\s*(\d+),"
        r"\s*\.box_h\s*=\s*(\d+),\s*\.ofs_x\s*=\s*(-?\d+),\s*\.ofs_y\s*=\s*(-?\d+)\}"
    )
    rows = [list(map(int, m.groups())) for m in row_re.finditer(dsc_block.group(2))]
    if len(rows) != len(codepoints) + 1:
        raise RuntimeError(f"{name}: {len(rows)} glyph_dsc rows vs {len(codepoints)} bitmaps")

    digit_ids = [i + 1 for i, cp in enumerate(codepoints) if 0x30 <= cp <= 0x39]
    if len(digit_ids) == 10:
        max_adv = max(rows[i][1] for i in digit_ids)
        tab_adv = (max_adv + 15) & ~15   # exact whole-pixel advance (16 subpx = 1 px)
        for i in digit_ids:
            old_adv = rows[i][1]
            shift_px = int(round((tab_adv - old_adv) / 32.0))
            rows[i][1] = tab_adv
            rows[i][4] += shift_px

    out_rows = ["    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0} /* reserved */"]
    for b_idx, adv, bw, bh, ox, oy in rows[1:]:
        out_rows.append(
            f"    {{.bitmap_index = {b_idx}, .adv_w = {adv}, .box_w = {bw}, "
            f".box_h = {bh}, .ofs_x = {ox}, .ofs_y = {oy}}}"
        )
    src = src[:dsc_block.start(2)] + "\n" + ",\n".join(out_rows) + src[dsc_block.end(2):]

    # Strip boilerplate #include/#ifdef guards and namespace static identifiers.
    body = re.split(r"/\*-----------------\s*\n\s*\*\s*BITMAPS", src, maxsplit=1)[1]
    body = "/*-----------------\n *    BITMAPS" + body
    body = re.sub(r"#endif\s*/\*#if\s+\w+\*/\s*$", "", body.strip()) + "\n"
    body = body.replace(".fallback = NULL,", f".fallback = &{fallback},")
    pfx = name + "_"
    for ident in ("glyph_bitmap", "glyph_dsc", "unicode_list_0", "unicode_list_1",
                  "unicode_list_2", "glyph_id_ofs_list_0", "glyph_id_ofs_list_1",
                  "cmaps", "cache", "font_dsc"):
        body = re.sub(r"(?<!\.)\b" + ident + r"\b", pfx + ident, body)
    return body


def main():
    with tempfile.TemporaryDirectory() as work:
        conv = find_conv(work)
        chunks = [
            "/**",
            " * @file RaceFonts.c",
            " * @brief Generated by tools/make_fonts.py - Rajdhani SemiBold/Bold 4-bpp",
            " *        anti-aliased LVGL fonts with tabular digit widths.",
            " *        Font license: SIL Open Font License 1.1 (Rajdhani, Indian Type Foundry).",
            " */",
            '#include "RaceFonts.h"',
            "",
        ]
        for cname, weight, px, rng, syms, fallback in FACES:
            ttf = ensure_ttf(work, weight)
            tmp_c = os.path.join(work, f"{cname}.c")
            cmd = conv + [
                "--font", ttf,
                "--size", str(px),
                "--bpp", "4",
                "--format", "lvgl",
                "--no-compress",
                "--no-kerning",
                "--lv-include", "lvgl.h",
                "--lv-font-name", cname,
                "-o", tmp_c,
            ]
            if rng:
                cmd += ["-r", rng]
            if syms:
                cmd += ["--symbols", syms]
            subprocess.run(cmd, check=True)
            raw = open(tmp_c, encoding="utf-8").read()
            chunks.append(f"/* ==================== {cname} ({weight} {px}px) ==================== */")
            chunks.append(make_tabular_and_namespace(raw, cname, fallback))

        with open(OUT_C, "w", encoding="utf-8") as fh:
            fh.write("\n".join(chunks))

        hdr = [
            "/**",
            " * @file RaceFonts.h",
            " * @brief Rajdhani motorsport font family (4-bpp anti-aliased, tabular numerals).",
            " */",
            "#pragma once",
            "#include <lvgl.h>",
            "",
            "#ifdef __cplusplus",
            'extern "C" {',
            "#endif",
            "",
        ]
        for cname, _, _, _, _, _ in FACES:
            hdr.append(f"extern const lv_font_t {cname};")
        hdr += [
            "",
            "#ifdef __cplusplus",
            "}",
            "#endif",
            "",
        ]
        with open(OUT_H, "w", encoding="utf-8") as fh:
            fh.write("\n".join(hdr))

    print(f"Wrote {OUT_H} and {OUT_C} ({os.path.getsize(OUT_C) // 1024} KB source)")


if __name__ == "__main__":
    main()
