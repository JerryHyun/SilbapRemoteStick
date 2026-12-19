#!/usr/bin/env python3
"""Turns lcd_mock's PPM files into 6x PNGs, a labelled contact sheet and sheet.html.

usage: mock_sheet.py <ppm dir> <out dir> [scale=6]

Single PNGs use the standard library only (to_png.py's writer).  The labelled sheet.png needs Pillow and a CJK font
that are already on the machine; without them only sheet.html (plain table, relative paths) is written."""
import glob
import html
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from to_png import read_ppm, scale, write_png  # noqa: E402

ROWS = [
    ("지금", [("now_pair", "연결 대기 (지금): 전파 + 남은 시간 숫자"), ("now_idle", "평소 화면 (지금): 연결된 앱이 없어도 같은 그림"),
            ("now_idle_app", "참고: 앱이 연결돼 있을 때 (바뀌지 않음)")]),
    ("연결 대기", [("pair_a", "연결 대기 A: 스틱 ID → 전파 → 폰, 아래 줄이 남은 시간"),
               ("pair_b", "연결 대기 B: 파란 고리가 남은 시간, 안에 전파 → 폰"),
               ("pair_c", "연결 대기 C: 평소 화면 그대로 + 폰으로 가는 점, 아래 줄이 남은 시간")]),
    ("연결 전 평소 화면", [("nobond_a", "연결 전 A: ID + 줄 그은 폰 (연결된 폰 없음)"),
                    ("nobond_b", "연결 전 B: ID + 버튼 길게 누르기 표시"),
                    ("nobond_c", "연결 전 C: ID 아래에 버튼 길게 누르기 → 폰")]),
]
TAGS = [("t100", "100 %"), ("t40", "40 %"), ("t05", "5 %")]
IDS = ["WW8M", "R2W9"]


def upright(path):
    """One PPM as the picture a person sees: the portrait one (r1) turned back upright."""
    w, h, rgb = read_ppm(path)
    if not path.endswith("_r1.ppm"):
        return w, h, rgb
    px = [rgb[i:i + 3] for i in range(0, len(rgb), 3)]
    out = [px[x * w + (w - 1 - y)] for y in range(w) for x in range(h)]
    return h, w, b"".join(out)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    k = int(sys.argv[3]) if len(sys.argv) > 3 else 6
    os.makedirs(dst, exist_ok=True)
    small = {}
    for path in sorted(glob.glob(os.path.join(src, "*.ppm"))):
        name = os.path.basename(path)[:-4]
        w, h, rgb = upright(path)
        write_png(os.path.join(dst, name + ".png"), *scale(w, h, rgb, k))
        small[name] = (w, h, rgb)

    # sheet.html: every picture, 2x of the panel, captions in Korean
    out = ["<!doctype html><meta charset=utf-8><title>HoopLoop Stick 화면 시안</title>",
           "<style>body{background:#16181c;color:#e8e8e8;font:15px sans-serif;margin:24px}"
           "img{image-rendering:pixelated;border:6px solid #2a2d33;border-radius:6px;margin:4px;vertical-align:top}"
           "h2{margin:28px 0 4px}h3{font-weight:normal;color:#bbb;margin:14px 0 2px}small{color:#888}</style>",
           "<h1>HoopLoop Stick 화면 시안</h1><p>실제 펌웨어 그리기 코드로 그린 160×80 화면입니다. 가로와 세로, ID는 가장 넓은 WW8M과 보통 R2W9.</p>"]
    for title, items in ROWS:
        out.append("<h2>%s</h2>" % html.escape(title))
        for key, cap in items:
            out.append("<h3>%s</h3>" % html.escape(cap))
            for sid in IDS:
                tags = TAGS if ("%s_%s_t100_r0" % (key, sid)) in small else [("still", "")]
                for rot in (0, 1):
                    for tag, lab in tags:
                        n = "%s_%s_%s_r%d" % (key, sid, tag, rot)
                        w, h, _ = small[n]
                        out.append('<img src="%s.png" width=%d height=%d title="%s %s">' % (n, w * 2, h * 2, sid, lab))
                out.append("<br>")
    open(os.path.join(dst, "sheet.html"), "w", encoding="utf-8").write("\n".join(out))

    try:
        from PIL import Image, ImageDraw, ImageFont
        font_path = next(p for p in glob.glob("/usr/share/fonts/**/*CJK*", recursive=True) if "Sans" in p and "Regular" in p)
    except (ImportError, StopIteration):
        print("no Pillow or CJK font: sheet.html only")
        return
    f_big, f_cap, f_tag = (ImageFont.truetype(font_path, s, index=1) for s in (30, 22, 15))   # index 1 = KR
    Z, PAD, BEZ = 2, 24, 5                         # the sheet shows the panel at 2x
    lw, pw = 160 * Z + 2 * BEZ, 80 * Z + 2 * BEZ   # one landscape / portrait tile with its bezel
    lh, ph = pw, lw
    # one block per item: [3 landscape stacked] [3 portrait side by side], for one ID; the second ID beside it
    block_w = lw + 16 + 3 * (pw + 10)
    W = PAD * 2 + 2 * block_w + 40
    blocks = sum(len(items) for _, items in ROWS)
    H = PAD + sum(56 for _ in ROWS) + blocks * (36 + max(3 * (lh + 22), ph + 22) + 18) + PAD
    im = Image.new("RGB", (W, H), (22, 24, 28))
    d = ImageDraw.Draw(im)

    def tile(name, x, y, label):
        w, h, rgb = small[name]
        t = Image.frombytes("RGB", (w, h), rgb).resize((w * Z, h * Z), Image.NEAREST)
        d.rectangle([x, y, x + w * Z + 2 * BEZ - 1, y + h * Z + 2 * BEZ - 1], fill=(0, 0, 0), outline=(58, 62, 70))
        im.paste(t, (x + BEZ, y + BEZ))
        if label:
            d.text((x + 2, y + h * Z + 2 * BEZ + 1), label, font=f_tag, fill=(140, 144, 152))

    y = PAD
    for title, items in ROWS:
        d.text((PAD, y), title, font=f_big, fill=(255, 255, 255))
        d.line([PAD, y + 44, W - PAD, y + 44], fill=(70, 74, 82))
        y += 56
        for key, cap in items:
            d.text((PAD, y), cap, font=f_cap, fill=(225, 225, 225))
            y += 36
            moves = ("%s_%s_t100_r0" % (key, IDS[0])) in small
            tags = TAGS if moves else [("still", "")]
            for n_id, sid in enumerate(IDS):
                x0 = PAD + n_id * (block_w + 40)
                for i, (tag, lab) in enumerate(tags):
                    tile("%s_%s_%s_r0" % (key, sid, tag), x0, y + i * (lh + 22), ("남은 시간 " + lab) if lab else "")
                    tile("%s_%s_%s_r1" % (key, sid, tag), x0 + lw + 16 + i * (pw + 10), y, lab)
            y += max(len(tags) * (lh + 22), ph + 22) + 18
    im.crop((0, 0, W, y + PAD)).save(os.path.join(dst, "sheet.png"))
    print("wrote", dst, "sheet", W, y + PAD)


if __name__ == "__main__":
    main()
