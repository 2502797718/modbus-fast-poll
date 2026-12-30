"""生成 Modbus 高速抄表上位机图标（多尺寸 .ico）

设计思路：
- 主体：深蓝渐变圆角方块（工控/仪表风格）
- 图形：示波器脉冲波形 + 采样点，体现「高频轮询」
- 多尺寸：16/24/32/48/64/128/256
"""
from PIL import Image, ImageDraw, ImageFont
import os

OUT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'resources')
ICO_PATH = os.path.join(OUT_DIR, 'modbus_fast_poll.ico')
PNG_PATH = os.path.join(OUT_DIR, 'modbus_fast_poll_256.png')

os.makedirs(OUT_DIR, exist_ok=True)

SIZE = 256
IMG = Image.new('RGBA', (SIZE, SIZE), (0, 0, 0, 0))
D = ImageDraw.Draw(IMG)

BG_TOP = (30, 58, 95)
BG_BOTTOM = (14, 30, 51)
RADIUS = 44

for y in range(SIZE):
    t = y / SIZE
    r = int(BG_TOP[0] * (1 - t) + BG_BOTTOM[0] * t)
    g = int(BG_TOP[1] * (1 - t) + BG_BOTTOM[1] * t)
    b = int(BG_TOP[2] * (1 - t) + BG_BOTTOM[2] * t)
    D.line([(0, y), (SIZE, y)], fill=(r, g, b, 255))

mask = Image.new('L', (SIZE, SIZE), 0)
md = ImageDraw.Draw(mask)
md.rounded_rectangle([0, 0, SIZE - 1, SIZE - 1], radius=RADIUS, fill=255)
IMG.putalpha(mask)

D.rounded_rectangle([3, 3, SIZE - 4, SIZE - 4], radius=RADIUS - 3,
                    outline=(90, 140, 200, 180), width=2)

# 背景网格（示波器刻度感）
for x in range(40, SIZE - 30, 32):
    D.line([(x, 40), (x, 186)], fill=(120, 160, 210, 36), width=1)
for y in range(56, 190, 32):
    D.line([(32, y), (SIZE - 32, y)], fill=(120, 160, 210, 36), width=1)

# 脉冲波形（阶跃 + 尖峰）
wave = [
    (32, 150), (70, 150), (70, 110), (104, 110), (104, 150), (132, 150),
    (132, 72), (160, 72), (160, 150), (190, 150), (190, 118), (224, 118),
]
D.line(wave, fill=(77, 208, 225, 255), width=7, joint='curve')

# 采样点
for pt in [(70, 110), (132, 72), (190, 118)]:
    D.ellipse([pt[0] - 7, pt[1] - 7, pt[0] + 7, pt[1] + 7], fill=(255, 179, 0, 255))

# 下方文字 MFP
text = 'MFP'
font = None
for fp in [
    r'C:\Windows\Fonts\msyhbd.ttc',
    r'C:\Windows\Fonts\arialbd.ttf',
    r'C:\Windows\Fonts\arial.ttf',
]:
    if os.path.exists(fp):
        try:
            font = ImageFont.truetype(fp, 44)
            break
        except Exception:
            continue
if font is None:
    font = ImageFont.load_default()

bbox = D.textbbox((0, 0), text, font=font)
tw = bbox[2] - bbox[0]
tx = (SIZE - tw) / 2 - bbox[0]
ty = 208 - bbox[1]
D.text((tx + 2, ty + 2), text, font=font, fill=(0, 0, 0, 140))
D.text((tx, ty), text, font=font, fill=(235, 242, 250, 255))

# 底部强调条
D.rounded_rectangle([70, 238, SIZE - 70, 243], radius=2, fill=(255, 179, 0, 255))

IMG.save(PNG_PATH, 'PNG')
sizes = [16, 24, 32, 48, 64, 128, 256]
IMG.save(ICO_PATH, format='ICO', sizes=[(s, s) for s in sizes])

with Image.open(ICO_PATH) as chk:
    actual_sizes = sorted(chk.info.get('sizes', set()))
print('PNG:', PNG_PATH, os.path.getsize(PNG_PATH), 'bytes')
print('ICO:', ICO_PATH, os.path.getsize(ICO_PATH), 'bytes')
print('ICO 内含尺寸:', actual_sizes)
