"""Shrinks the screenshots to 256 colours (a third of the size, no visible change).

python3 -I shrink.py <in dir> <out dir>
"""
import os
import sys

from PIL import Image

src, dst = sys.argv[1], sys.argv[2]
os.makedirs(dst, exist_ok=True)
for f in sorted(os.listdir(src)):
    if not f.endswith('.png'):
        continue
    im = Image.open(os.path.join(src, f)).convert('RGB')
    im.quantize(colors=256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE).save(os.path.join(dst, f), optimize=True)
    print(f, os.path.getsize(os.path.join(src, f)) // 1024, '->', os.path.getsize(os.path.join(dst, f)) // 1024, 'KB')
