#!/usr/bin/env python3
"""Final sheets: the firmware's own pictures (lcd_preview --final) under the approved r2 drawings, so every
deviation shows.  Writes sheet-flow-final.png, sheet-idle-final.png, sheet-portrait-final.png (and 1x / 4x PNGs).

usage: screens_sheet_final.py <final ppm dir> <r2 ppm dir> <out dir>"""
import glob
import os
import sys

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from screens_sheet import font, wrap  # noqa: E402
from screens_sheet_r2 import BG, INK, MUTED, ACC, K, BEZ, STATES, FLOW, heading, load, panel  # noqa: E402

FLOW_FINAL = [(t, [(k, c) for k, c in items if k != "nobond"] if t.startswith("첫 사용: 시간") else items)
              for t, items in FLOW]
FLOW_FINAL[2] = (FLOW_FINAL[2][0], [("idle-away" if k == "idle" else k, c) for k, c in FLOW_FINAL[2][1]])
FLOW_FINAL[1] = (FLOW_FINAL[1][0], [("pair-late", "연결 대기, 시간 거의 끝"), ("idle-nobond", "시간 끝, 연결 없음"),
                                    ("hold-pair", "버튼 2초 누르는 중"), ("idle-app", "앱 연결됨")])
R2_NAME = {"idle-nobond": "p-nobond-r2", "idle-away": "p-idle-r2"}


def flow_sheet(fin, r2, dst):
    pw, ph = 160 * K + 2 * BEZ, 80 * K + 2 * BEZ
    lab_w, gap, pad = 150, 36, 40
    cols = max(len(items) for _, items in FLOW_FINAL)
    cell_h = ph * 2 + 14 + 64
    W = pad * 2 + lab_w + cols * (pw + gap)
    H = pad + 90 + len(FLOW_FINAL) * (70 + cell_h) + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.text((pad, pad), "HoopLoop Stick 화면: 승인된 시안(위)과 펌웨어 렌더러(아래)", font=font(52, True), fill=INK)
    y = pad + 90
    for title, items in FLOW_FINAL:
        heading(d, pad, y, W - 2 * pad, title)
        y += 70
        d.text((pad, y + ph // 2), "시안", font=font(36, True), fill=MUTED, anchor="lm")
        d.text((pad, y + ph + 14 + ph // 2), "펌웨어", font=font(36, True), fill=ACC, anchor="lm")
        for i, (key, cap) in enumerate(items):
            x = pad + lab_w + i * (pw + gap)
            im.paste(panel(load(r2, R2_NAME.get(key, "p-%s-r2" % key))), (x, y))
            im.paste(panel(load(fin, "%s-final" % key)), (x, y + ph + 14))
            d.text((x + 4, y + ph * 2 + 24), cap, font=font(36), fill=INK)
        y += cell_h
    im.crop((0, 0, W, y + pad)).save(os.path.join(dst, "sheet-flow-final.png"))
    print("sheet-flow-final", W, y + pad)


def idle_sheet(fin, r2, dst):
    pw, ph = 160 * K + 2 * BEZ, 80 * K + 2 * BEZ
    lab_w, gap, pad = 150, 36, 40
    W = pad * 2 + lab_w + 4 * pw + 3 * gap
    H = pad + 100 + 50 + 2 * ph + 14 + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.text((pad, pad), "평소 화면 A, 상태 네 개: 시안(위)과 펌웨어(아래)", font=font(52, True), fill=INK)
    y = pad + 100
    d.text((pad, y + 50 + ph // 2), "시안", font=font(36, True), fill=MUTED, anchor="lm")
    d.text((pad, y + 50 + ph + 14 + ph // 2), "펌웨어", font=font(36, True), fill=ACC, anchor="lm")
    for i, (tag, cap) in enumerate(STATES):
        x = pad + lab_w + i * (pw + gap)
        d.text((x, y), cap, font=font(34, True), fill=INK)
        im.paste(panel(load(r2, "idle-a-%s-r2" % tag)), (x, y + 50))
        im.paste(panel(load(fin, "idle-%s-final" % tag)), (x, y + 50 + ph + 14))
    im.save(os.path.join(dst, "sheet-idle-final.png"))
    print("sheet-idle-final", W, H)


PORTRAIT = [("pair", "연결 대기 B", "portrait-pair-r2")] + \
    [("idle-%s" % t, c, "portrait-idle-%s-r2" % t) for t, c in STATES] + \
    [("code", "연결 코드", None), ("receiving", "받는 중", None), ("wifi-ok", "Wi-Fi 연결됨", None),
     ("card-unreadable", "읽을 수 없는 카드", None), ("preparing", "카드 포맷 중", None), ("hold-pair", "버튼 2초", None)]


def portrait_sheet(fin, r2, dst):
    pw, ph = 80 * K + 2 * BEZ, 160 * K + 2 * BEZ
    lab_w, gap, pad = 150, 32, 40
    per = 6
    rows = [PORTRAIT[:5], PORTRAIT[5:]]
    W = pad * 2 + lab_w + per * pw + (per - 1) * gap
    H = pad + 100 + (ph * 2 + 14 + 120) + (ph + 120) + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.text((pad, pad), "세로로 꽂았을 때 (80×160): 시안과 펌웨어", font=font(48, True), fill=INK)
    y = pad + 100
    d.text((pad, y + ph // 2), "시안", font=font(36, True), fill=MUTED, anchor="lm")
    d.text((pad, y + ph + 14 + ph // 2), "펌웨어", font=font(36, True), fill=ACC, anchor="lm")
    for i, (key, cap, r2name) in enumerate(rows[0]):
        x = pad + lab_w + i * (pw + gap)
        im.paste(panel(load(r2, r2name), 80, 160), (x, y))
        im.paste(panel(load(fin, "portrait-%s-final" % key), 80, 160), (x, y + ph + 14))
        for j, line in enumerate(wrap(d, cap, font(30), pw)):
            d.text((x, y + 2 * ph + 28 + j * 38), line, font=font(30), fill=INK)
    y += ph * 2 + 14 + 120
    d.text((pad, y + ph // 2), "펌웨어", font=font(36, True), fill=ACC, anchor="lm")
    for i, (key, cap, _) in enumerate(rows[1]):
        x = pad + lab_w + i * (pw + gap)
        im.paste(panel(load(fin, "portrait-%s-final" % key), 80, 160), (x, y))
        for j, line in enumerate(wrap(d, cap, font(30), pw)):
            d.text((x, y + ph + 14 + j * 38), line, font=font(30), fill=INK)
    im.save(os.path.join(dst, "sheet-portrait-final.png"))
    print("sheet-portrait-final", W, H)


def main():
    fin, r2, dst = sys.argv[1], sys.argv[2], sys.argv[3]
    for p in sorted(glob.glob(os.path.join(fin, "*-final.ppm"))):
        name = os.path.basename(p)[:-4]
        im = Image.open(p).convert("RGB")
        im.save(os.path.join(dst, name + ".png"))
        im.resize((im.width * K, im.height * K), Image.NEAREST).save(os.path.join(dst, name + "@4x.png"))
    flow_sheet(fin, r2, dst)
    idle_sheet(fin, r2, dst)
    portrait_sheet(fin, r2, dst)


if __name__ == "__main__":
    main()
