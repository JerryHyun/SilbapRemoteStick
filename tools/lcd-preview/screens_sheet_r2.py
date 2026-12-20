#!/usr/bin/env python3
"""Round-2 sheets: PNGs (1x, 4x) of every *-r2.ppm, sheet-idle-r2.png, sheet-flow-r2.png, sheet-portrait-r2.png.

usage: screens_sheet_r2.py <ppm dir> <out dir>"""
import glob
import os
import sys

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from screens_sheet import font, wrap  # noqa: E402

K, BEZ = 4, 8
BG, INK, MUTED, ACC, LINE = (22, 24, 28), (236, 236, 236), (150, 154, 162), (105, 138, 200), (70, 74, 82)

STATES = [("nobond", "연결 없음"), ("away", "연결 기록 있음, 앱 꺼짐"), ("app", "앱 연결됨"), ("wifi", "앱 연결됨 + Wi-Fi")]
LAYOUTS = [
    ("a", "A", "이름과 아이콘 위, ID 가운데, 아래 한 줄 (카드 또는 할 일)", True),
    ("b", "B", "왼쪽 이름과 ID, 오른쪽 상태 목록", False),
    ("c", "C", "카드가 주인공: 파일 수 크게, ID는 위, 이름은 아래", False),
]

FLOW = [
    ("첫 사용", [("boot", "전원 켬"), ("pair", "연결 대기 (B)"), ("code", "연결 코드"), ("wrong-code", "코드가 틀림"),
               ("connected", "연결됨")]),
    ("첫 사용: 시간이 다 될 때", [("pair-late", "연결 대기, 시간 거의 끝"), ("nobond", "시간 끝, 연결 없음"),
                         ("hold-pair", "버튼 2초 누르는 중"), ("idle-app", "앱 연결됨")]),
    ("매일 보내기", [("idle", "평소, 앱 꺼짐"), ("idle-app", "평소, 앱 연결됨"), ("receiving", "받는 중 (영문 이름)"),
                ("receiving-k", "받는 중 (한글 이름)"), ("done", "받기 끝")]),
    ("Wi-Fi", [("wifi-connecting", "Wi-Fi 연결 중"), ("wifi-ok", "Wi-Fi 연결됨 (새 알림)"), ("idle-wifi", "평소, Wi-Fi 켜짐"),
               ("wifi-failed", "Wi-Fi 연결 실패")]),
    ("카드", [("no-card", "카드 없음"), ("card-unreadable", "읽을 수 없는 카드"), ("card-readonly", "쓰기 잠긴 카드"),
            ("preparing", "카드 포맷 중"), ("busy-disk", "삭제나 이동 중")]),
    ("실패와 초기화", [("failed", "받기 실패"), ("error", "펌웨어 오류 번호"), ("hold-reset", "초기화 버튼 누르는 중")]),
]


def load(src, name):
    p = os.path.join(src, name + ".ppm")
    return Image.open(p).convert("RGB") if os.path.exists(p) else None


def panel(img, w=160, h=80):
    W, H = w * K + 2 * BEZ, h * K + 2 * BEZ
    t = Image.new("RGB", (W, H), (0, 0, 0))
    d = ImageDraw.Draw(t)
    d.rectangle([0, 0, W - 1, H - 1], outline=LINE, width=2)
    if img is None:
        d.text((W // 2, H // 2), "지금은 없는 화면", font=font(30), fill=(110, 110, 110), anchor="mm")
    else:
        t.paste(img.resize((w * K, h * K), Image.NEAREST), (BEZ, BEZ))
    return t


def heading(d, x, y, w, text):
    d.text((x, y), text, font=font(40, True), fill=INK)
    d.line([x, y + 56, x + w, y + 56], fill=LINE, width=2)


def idle_sheet(src, dst):
    pw, ph = 160 * K + 2 * BEZ, 80 * K + 2 * BEZ
    gap, pad = 36, 40
    W = pad * 2 + 4 * pw + 3 * gap
    rows = len(LAYOUTS) + 1
    H = pad + 100 + rows * (70 + 50 + ph + 70) + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.text((pad, pad), "평소 화면 세 가지, 상태 네 개씩 (ID는 모든 스틱 흰색)", font=font(52, True), fill=INK)
    y = pad + 100
    for key, label, desc, rec in LAYOUTS:
        heading(d, pad, y, W - 2 * pad, "%s%s: %s" % (label, "  추천" if rec else "", desc))
        y += 70
        for i, (tag, cap) in enumerate(STATES):
            x = pad + i * (pw + gap)
            d.text((x, y), cap, font=font(34, True), fill=ACC if rec else INK)
            im.paste(panel(load(src, "idle-%s-%s-r2" % (key, tag))), (x, y + 50))
            if rec:
                d.rectangle([x - 6, y + 44, x + pw + 5, y + 50 + ph + 5], outline=ACC, width=4)
        y += 50 + ph + 70
    heading(d, pad, y, W - 2 * pad, "연결 대기: B (결정) 와 B2 (폰 그림 추가)")
    y += 70
    for i, (name, cap) in enumerate([("p-pair-r2", "B, 결정"), ("p-pair-b2-r2", "B2: ID 한 단계 작게 + 폰으로 가는 점")]):
        x = pad + i * (pw + gap)
        d.text((x, y), cap, font=font(34, True), fill=INK)
        im.paste(panel(load(src, name)), (x, y + 50))
    y += 50 + ph + 70
    im.crop((0, 0, W, y + pad)).save(os.path.join(dst, "sheet-idle-r2.png"))
    print("sheet-idle-r2", W, y + pad)


def flow_sheet(src, dst):
    pw, ph = 160 * K + 2 * BEZ, 80 * K + 2 * BEZ
    lab_w, gap, pad = 120, 36, 40
    cols = max(len(items) for _, items in FLOW)
    cell_h = ph * 2 + 14 + 64
    W = pad * 2 + lab_w + cols * (pw + gap)
    H = pad + 90 + len(FLOW) * (70 + cell_h) + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.text((pad, pad), "HoopLoop Stick 화면 2차: 지금(위)과 제안(아래)", font=font(52, True), fill=INK)
    y = pad + 90
    for title, items in FLOW:
        heading(d, pad, y, W - 2 * pad, title)
        y += 70
        d.text((pad, y + ph // 2), "지금", font=font(36, True), fill=MUTED, anchor="lm")
        d.text((pad, y + ph + 14 + ph // 2), "제안", font=font(36, True), fill=ACC, anchor="lm")
        for i, (key, cap) in enumerate(items):
            x = pad + lab_w + i * (pw + gap)
            im.paste(panel(load(src, "c-%s-r2" % key)), (x, y))
            im.paste(panel(load(src, "p-%s-r2" % key)), (x, y + ph + 14))
            d.text((x + 4, y + ph * 2 + 24), cap, font=font(36), fill=INK)
        y += cell_h
    im.crop((0, 0, W, y + pad)).save(os.path.join(dst, "sheet-flow-r2.png"))
    print("sheet-flow-r2", W, y + pad)


def portrait_sheet(src, dst):
    pw, ph = 80 * K + 2 * BEZ, 160 * K + 2 * BEZ
    gap, pad = 40, 40
    items = [("portrait-pair-r2", "연결 대기 B")] + [("portrait-idle-%s-r2" % t, c) for t, c in STATES]
    W = pad * 2 + len(items) * pw + (len(items) - 1) * gap
    H = pad + 100 + 60 + ph + 140 + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.text((pad, pad), "세로로 꽂았을 때 (80×160): 연결 대기 B, 평소 A", font=font(48, True), fill=INK)
    y = pad + 100
    for i, (name, cap) in enumerate(items):
        x = pad + i * (pw + gap)
        im.paste(panel(load(src, name), 80, 160), (x, y))
        for j, line in enumerate(wrap(d, cap, font(32), pw)):
            d.text((x, y + ph + 16 + j * 40), line, font=font(32), fill=INK)
    im.save(os.path.join(dst, "sheet-portrait-r2.png"))
    print("sheet-portrait-r2", W, H)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    for p in sorted(glob.glob(os.path.join(src, "*-r2.ppm"))):
        name = os.path.basename(p)[:-4]
        im = Image.open(p).convert("RGB")
        im.save(os.path.join(dst, name + ".png"))
        im.resize((im.width * K, im.height * K), Image.NEAREST).save(os.path.join(dst, name + "@4x.png"))
    idle_sheet(src, dst)
    flow_sheet(src, dst)
    portrait_sheet(src, dst)


if __name__ == "__main__":
    main()
