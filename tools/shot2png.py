"""Turn the screenshots in an Archy Radio USB log (press p on the device) into PNGs.
Usage: python3 shot2png.py log.txt out-prefix [scale]   (every shot in the log: out-prefix1.png, 2...)"""
import re, sys
from PIL import Image

# The canvas palette from main.cpp (enum Pal order).
PAL = [(8, 8, 10), (200, 200, 200), (130, 130, 130), (0, 170, 160),
       (0, 90, 96), (235, 235, 235), (220, 80, 70), (40, 44, 48)]
PAL += [(0, 0, 0)] * (16 - len(PAL))

text = open(sys.argv[1], "rb").read().decode("ascii", "replace")
head = list(re.finditer(r"SHOT (\d+) (\d+) (\d+)", text))
if not head: sys.exit("no SHOT header")
scale = int(sys.argv[3]) if len(sys.argv) > 3 else 3
for k, m in enumerate(head, 1):
    w, h, n = map(int, m.groups())
    end = head[k].start() if k < len(head) else len(text)
    buf = bytearray(n)
    seen = set()
    for off, hx in re.findall(r"S([0-9a-f]{4}):([0-9a-f]+)", text[m.end():end]):
        off = int(off, 16)
        want = min(48, n - off)
        if len(hx) != want * 2: continue  # a log line cut into it
        buf[off:off + want] = bytes.fromhex(hx)
        seen.add(off)
    missing = [o for o in range(0, n, 48) if o not in seen]
    if missing: print(f"shot {k}: {len(missing)} lines missing, skipped"); continue
    img = Image.new("RGB", (w, h))
    px = img.load()
    stride = (w + 1) // 2
    for y in range(h):
        for x in range(w):
            b = buf[y * stride + x // 2]
            px[x, y] = PAL[(b >> 4) if x % 2 == 0 else (b & 15)]
    out = f"{sys.argv[2]}{k}.png"
    img.resize((w * scale, h * scale), Image.NEAREST).save(out)
    print("saved", out)
