import sys
from PIL import Image, ImageFilter
im = Image.open(sys.argv[1]).convert('L')
W, H = im.size
bl = im.filter(ImageFilter.GaussianBlur(18))
px, pb = im.load(), bl.load()
rows = []
for i in range(17):
    x = min(W - 4, max(3, i * 60))
    prof = []
    for y in range(H):
        v = sum(px[xx, y] for xx in range(x - 3, x + 4)) / 7.0
        b = sum(pb[xx, y] for xx in range(x - 3, x + 4)) / 7.0
        prof.append(v - b)
    pk = [(prof[y], y) for y in range(130, H - 60) if prof[y] > 1.5 and prof[y] >= max(prof[y - 4:y + 5])]
    pk = sorted(pk, reverse=True)[:6]
    rows.append(sorted(y for _, y in pk))
for i, r in enumerate(rows):
    print(i * 60, r)
