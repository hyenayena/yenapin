#!/usr/bin/env python3
"""Builds main/emoji/emoji.bin from the Noto Emoji PNGs (googlefonts/noto-emoji, 2D/png/72; Apache 2.0).

Usage: tools/emoji.py <noto-emoji checkout> [size]

Only the standard library: PNG decoding (zlib + scanline filters), area-average downscaling with premultiplied
alpha, and LVGL's RGB565A8 layout. One image per single code point at or above U+00A0; sequences (skin tones,
ZWJ families, flags, keycaps) are folded to their first emoji by the pin module before they reach the device.

emoji.bin, little endian:
  "YEMJ"  u16 count  u16 size
  count x u32 code point, ascending
  count x image: size*size RGB565 (u16), then size*size alpha (u8)
"""
import os
import re
import struct
import sys
import zlib

NAME = re.compile(r"^emoji_u([0-9a-f]+)\.png$")


def read_png(path):
	with open(path, "rb") as f:
		data = f.read()
	if data[:8] != b"\x89PNG\r\n\x1a\n":
		raise ValueError(f"{path}: not a PNG")
	pos, idat, w = 8, [], 0
	while pos < len(data):
		n, kind = struct.unpack(">I4s", data[pos : pos + 8])
		chunk = data[pos + 8 : pos + 8 + n]
		pos += 12 + n
		if kind == b"IHDR":
			w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", chunk)
			if depth != 8 or ctype != 6 or interlace != 0:
				raise ValueError(f"{path}: only 8-bit RGBA, not interlaced")
		elif kind == b"IDAT":
			idat.append(chunk)
		elif kind == b"IEND":
			break
	raw = zlib.decompress(b"".join(idat))
	bpp, stride = 4, w * 4
	rows, prev, at = [], bytearray(stride), 0
	for _ in range(h):
		ft = raw[at]
		line = bytearray(raw[at + 1 : at + 1 + stride])
		at += 1 + stride
		for i in range(stride):
			a = line[i - bpp] if i >= bpp else 0
			b = prev[i]
			c = prev[i - bpp] if i >= bpp else 0
			if ft == 1:
				line[i] = (line[i] + a) & 255
			elif ft == 2:
				line[i] = (line[i] + b) & 255
			elif ft == 3:
				line[i] = (line[i] + ((a + b) >> 1)) & 255
			elif ft == 4:
				p = a + b - c
				pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
				line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
		rows.append(line)
		prev = line
	return w, h, rows


def downscale(w, h, rows, size):
	"""Area average into size x size, premultiplied so transparent edges do not darken."""
	out = []
	sx, sy = w / size, h / size
	for oy in range(size):
		y0, y1 = oy * sy, (oy + 1) * sy
		for ox in range(size):
			x0, x1 = ox * sx, (ox + 1) * sx
			r = g = b = a = area = 0.0
			for y in range(int(y0), min(h, int(-(-y1 // 1)))):
				wy = min(y + 1, y1) - max(y, y0)
				if wy <= 0:
					continue
				row = rows[y]
				for x in range(int(x0), min(w, int(-(-x1 // 1)))):
					wx = min(x + 1, x1) - max(x, x0)
					if wx <= 0:
						continue
					k = wx * wy
					pa = row[x * 4 + 3] / 255.0
					r += row[x * 4] * pa * k
					g += row[x * 4 + 1] * pa * k
					b += row[x * 4 + 2] * pa * k
					a += pa * k
					area += k
			alpha = a / area if area else 0.0
			if a > 0:
				r, g, b = r / a, g / a, b / a
			out.append((round(r), round(g), round(b), round(alpha * 255)))
	return out


def rgb565a8(pixels):
	color = b"".join(struct.pack("<H", ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)) for r, g, b, _ in pixels)
	alpha = bytes(a for _, _, _, a in pixels)
	return color + alpha


def main():
	if len(sys.argv) < 2:
		sys.exit(__doc__)
	src = os.path.join(sys.argv[1], "2D", "png", "72")
	size = int(sys.argv[2]) if len(sys.argv) > 2 else 22
	cps = sorted(int(m.group(1), 16) for m in map(NAME.match, os.listdir(src)) if m and int(m.group(1), 16) >= 0xA0)
	here = os.path.dirname(os.path.abspath(__file__))
	out_path = os.path.join(here, "..", "main", "emoji", "emoji.bin")
	os.makedirs(os.path.dirname(out_path), exist_ok=True)
	images = []
	for i, cp in enumerate(cps):
		w, h, rows = read_png(os.path.join(src, f"emoji_u{cp:04x}.png"))
		images.append(rgb565a8(downscale(w, h, rows, size)))
		if i % 200 == 0:
			print(f"{i}/{len(cps)}", file=sys.stderr)
	with open(out_path, "wb") as f:
		f.write(b"YEMJ" + struct.pack("<HH", len(cps), size))
		f.write(b"".join(struct.pack("<I", cp) for cp in cps))
		f.write(b"".join(images))
	print(f"{len(cps)} emoji, {size}px, {os.path.getsize(out_path)} bytes -> {os.path.relpath(out_path)}")


if __name__ == "__main__":
	main()
