#!/usr/bin/env python3
"""Turns lcd_screens' PPMs into PNGs (1x and 4x) and the two owner sheets.

usage: screens_sheet.py <ppm dir> <out dir>

Needs Pillow and the Noto Sans CJK font that are already on the machine (no installs)."""
import glob
import os
import sys

from PIL import Image, ImageDraw, ImageFont

K = 4                       # sheet and upscale factor
BEZ = 8                     # black bezel around a panel
BG, INK, MUTED, ACC = (22, 24, 28), (236, 236, 236), (150, 154, 162), (105, 138, 200)

FLOW = [
    ("첫 사용", [("boot", "전원 켬"), ("pair", "연결 대기 (첫 전원)"), ("code", "연결 코드 6자리"),
               ("wrong-code", "코드가 틀림"), ("connected", "연결됨")]),
    ("첫 사용: 시간이 다 될 때", [("pair-late", "연결 대기, 시간 거의 끝"), ("nobond", "시간 끝, 연결 없음"),
                         ("hold-pair", "버튼 2초 누르는 중"), ("idle-app", "앱 연결됨")]),
    ("매일 보내기", [("idle", "평소, 앱 꺼짐"), ("idle-app", "평소, 앱 연결됨"), ("receiving", "파일 받는 중"),
                ("done", "받기 끝"), ("busy-disk", "삭제나 이동 중")]),
    ("Wi-Fi", [("wifi-connecting", "Wi-Fi 연결 중"), ("wifi-ok", "Wi-Fi 연결됨 (새 알림)"), ("idle-wifi", "평소, Wi-Fi 켜짐"),
               ("wifi-failed", "Wi-Fi 연결 실패")]),
    ("문제와 카드", [("no-card", "카드 없음"), ("card-unreadable", "읽을 수 없는 카드"), ("card-readonly", "쓰기 잠긴 카드"),
                ("preparing", "카드 포맷 중")]),
    ("실패와 초기화", [("failed", "받기 실패"), ("error", "펌웨어 오류 번호"), ("hold-reset", "초기화 버튼 누르는 중")]),
]

PAIRING = [
    ("연결 대기 화면 (전원을 켜자마자, 또는 버튼 2초 뒤)", "c-pair", [
        ("p-pair-a", "A", "블루투스 표시 + ID만", "가장 단순해요. 목록의 긴 이름 중 어느 줄인지는 ID 4자로만 찾아요.", False),
        ("p-pair-b", "B", "제품 이름 작게 + ID 크게", "목록에 뜨는 이름 그대로라 찾기 쉬워요. 이름 줄 글씨가 작아요.", True),
        ("p-pair-c", "C", "ID → 전파 → 폰 그림", "폰으로 연결하라는 뜻이 그림으로 보여요. ID가 작아지고 이름은 없어요.", False),
    ]),
    ("연결 없는 평소 화면 (5분이 지나 창이 닫힘)", "c-nobond", [
        ("p-nobond-a", "A", "ID + 버튼 누르기 → 블루투스", "할 일이 늘 보여요. ID가 조금 작아져요.", True),
        ("p-nobond-b", "B", "ID + 회색 블루투스 표시", "평소 화면과 거의 같아요. 무엇을 해야 하는지는 안 보여요.", False),
        ("p-nobond-c", "C", "ID와 안내 화면이 번갈아", "안내가 크게 보여요. 화면이 계속 바뀌어 산만하고 펌웨어 일이 커요.", False),
    ]),
]


def font(size, bold=False):
    name = "NotoSansCJK-Bold.ttc" if bold else "NotoSansCJK-Regular.ttc"
    path = next(iter(glob.glob("/usr/share/fonts/**/" + name, recursive=True)), None)
    return ImageFont.truetype(path, size, index=1)   # index 1 = KR


def load(src, name):
    p = os.path.join(src, name + ".ppm")
    return Image.open(p).convert("RGB") if os.path.exists(p) else None


def panel(img):
    """One panel at K x with its bezel; a dashed empty frame when there is no picture."""
    w, h = 160 * K + 2 * BEZ, 80 * K + 2 * BEZ
    t = Image.new("RGB", (w, h), (0, 0, 0))
    d = ImageDraw.Draw(t)
    d.rectangle([0, 0, w - 1, h - 1], outline=(70, 74, 82), width=2)
    if img is None:
        d.text((w // 2, h // 2), "지금은 없는 화면", font=font(30), fill=(110, 110, 110), anchor="mm")
    else:
        t.paste(img.resize((160 * K, 80 * K), Image.NEAREST), (BEZ, BEZ))
    return t


def wrap(d, text, f, width):
    lines, cur = [], ""
    for word in text.split(" "):
        nxt = (cur + " " + word).strip()
        if d.textlength(nxt, font=f) <= width:
            cur = nxt
        else:
            lines.append(cur)
            cur = word
    lines.append(cur)
    return lines


def flow_sheet(src, dst):
    pw, ph = 160 * K + 2 * BEZ, 80 * K + 2 * BEZ
    lab_w, gap, pad = 120, 36, 40
    cols = max(len(items) for _, items in FLOW)
    cell_h = ph * 2 + 14 + 64
    W = pad * 2 + lab_w + cols * (pw + gap)
    H = pad + 90 + sum(70 + cell_h for _ in FLOW) + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    f_t, f_h, f_c, f_l = font(52, True), font(40, True), font(36), font(36, True)
    d.text((pad, pad), "HoopLoop Remote Stick 화면: 지금(위)과 제안(아래)", font=f_t, fill=INK)
    y = pad + 90
    for title, items in FLOW:
        d.text((pad, y), title, font=f_h, fill=INK)
        d.line([pad, y + 56, W - pad, y + 56], fill=(70, 74, 82), width=2)
        y += 70
        d.text((pad, y + ph // 2), "지금", font=f_l, fill=MUTED, anchor="lm")
        d.text((pad, y + ph + 14 + ph // 2), "제안", font=f_l, fill=ACC, anchor="lm")
        for i, (key, cap) in enumerate(items):
            x = pad + lab_w + i * (pw + gap)
            cur, prop = load(src, "c-" + key), load(src, "p-" + key)
            im.paste(panel(cur), (x, y))
            im.paste(panel(prop), (x, y + ph + 14))
            same = cur is not None and prop is not None and cur.tobytes() == prop.tobytes()
            d.text((x + 4, y + ph * 2 + 24), cap + ("  (그대로)" if same else ""), font=f_c, fill=INK)
        y += cell_h
    im.crop((0, 0, W, y + pad)).save(os.path.join(dst, "sheet-flow.png"))
    print("sheet-flow", W, y + pad)


def pairing_sheet(src, dst):
    pw, ph = 160 * K + 2 * BEZ, 80 * K + 2 * BEZ
    gap, pad = 40, 40
    W = pad * 2 + 4 * pw + 3 * gap
    f_t, f_h, f_n, f_c, f_s = font(52, True), font(40, True), font(34, True), font(30), font(28)
    row_h = 70 + 50 + ph + 200
    H = pad + 90 + len(PAIRING) * row_h + pad
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.text((pad, pad), "고를 화면 두 곳: 지금과 시안 A, B, C", font=f_t, fill=INK)
    y = pad + 90
    for title, cur, variants in PAIRING:
        d.text((pad, y), title, font=f_h, fill=INK)
        d.line([pad, y + 56, W - pad, y + 56], fill=(70, 74, 82), width=2)
        y += 70
        cells = [(cur, "지금", "", "", False)] + [(n, l, s, t, r) for n, l, s, t, r in variants]
        for i, (name, label, short, trade, rec) in enumerate(cells):
            x = pad + i * (pw + gap)
            head = label + ("  추천" if rec else "")
            d.text((x, y), head, font=f_n, fill=ACC if rec else (INK if i else MUTED))
            im.paste(panel(load(src, name)), (x, y + 50))
            if rec:
                d.rectangle([x - 6, y + 44, x + pw + 5, y + 50 + ph + 5], outline=ACC, width=5)
            ty = y + 50 + ph + 16
            if i == 0:
                d.text((x, ty), "시간(m:ss)만 크게" if "pair" in name else "연결된 평소 화면과 똑같음", font=f_c, fill=MUTED)
                continue
            d.text((x, ty), short, font=f_c, fill=INK)
            for j, line in enumerate(wrap(d, trade, f_s, pw)):
                d.text((x, ty + 44 + j * 38), line, font=f_s, fill=MUTED)
        y += 50 + ph + 200
    im.crop((0, 0, W, y + pad)).save(os.path.join(dst, "sheet-pairing.png"))
    print("sheet-pairing", W, y + pad)


def main():
    src, dst = sys.argv[1], sys.argv[2]
    os.makedirs(dst, exist_ok=True)
    for p in sorted(glob.glob(os.path.join(src, "*.ppm"))):
        name = os.path.basename(p)[:-4]
        im = Image.open(p).convert("RGB")
        im.save(os.path.join(dst, name + ".png"))
        im.resize((160 * K, 80 * K), Image.NEAREST).save(os.path.join(dst, name + "@4x.png"))
    flow_sheet(src, dst)
    pairing_sheet(src, dst)


if __name__ == "__main__":
    main()
