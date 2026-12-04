#!/usr/bin/env python3
"""Decode linear BC1/BC3 level zero; Pillow writes RGBA, otherwise RGB PPM.

Example: dxt_to_png.py raw.bin out.png --width 1024 --height 1024 --format DXT5
Morton mode interleaves block coordinates, omitting exhausted dimension bits;
this trial layout requires power-of-two block dimensions. PPM drops alpha.
"""
import argparse
from pathlib import Path
import struct


def morton(x, y, width, height):
    value = bit = 0
    for i in range(max(width, height).bit_length() - 1):
        for coord, extent in ((x, width), (y, height)):
            if (1 << i) < extent:
                value |= ((coord >> i) & 1) << bit
                bit += 1
    return value


def decode(data, width, height, fmt, swizzle=False):
    bc3 = fmt.upper() in ('BC3', 'DXT5')
    if fmt.upper() not in ('BC1', 'DXT1', 'BC3', 'DXT5'):
        raise ValueError('format must be BC1/DXT1 or BC3/DXT5')
    if width <= 0 or height <= 0:
        raise ValueError('dimensions must be positive')
    bw, bh = (width + 3) // 4, (height + 3) // 4
    size = 16 if bc3 else 8
    if len(data) < bw * bh * size:
        raise ValueError(f'need {bw * bh * size} bytes, got {len(data)}')
    if swizzle and (bw & (bw - 1) or bh & (bh - 1)):
        raise ValueError('Morton block dimensions must be powers of two')
    out = bytearray(width * height * 4)
    for by in range(bh):
        for bx in range(bw):
            index = morton(bx, by, bw, bh) if swizzle else by * bw + bx
            block = data[index * size:(index + 1) * size]
            alpha = [255] * 16
            if bc3:
                a, b = block[:2]
                table = [a, b]
                if a > b:
                    table += [((7 - i) * a + i * b) // 7 for i in range(1, 7)]
                else:
                    table += [((5 - i) * a + i * b) // 5 for i in range(1, 5)] + [0, 255]
                bits = int.from_bytes(block[2:8], 'little')
                alpha = [table[(bits >> (3 * i)) & 7] for i in range(16)]
                block = block[8:]
            c0, c1, bits = struct.unpack('<HHI', block)
            def rgb(c):
                r, g, b = c >> 11, (c >> 5) & 63, c & 31
                return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))
            colors = [rgb(c0), rgb(c1)]
            if c0 > c1 or bc3:
                colors += [tuple((2 * a + b) // 3 for a, b in zip(*colors)),
                           tuple((a + 2 * b) // 3 for a, b in zip(*colors))]
            else:
                colors += [tuple((a + b) // 2 for a, b in zip(*colors)), (0, 0, 0)]
            for i in range(16):
                x, y = bx * 4 + i % 4, by * 4 + i // 4
                if x >= width or y >= height:
                    continue
                c = (bits >> (2 * i)) & 3
                a = 0 if not bc3 and c0 <= c1 and c == 3 else alpha[i]
                at = (y * width + x) * 4
                out[at:at + 4] = bytes((*colors[c], a))
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('input', type=Path)
    ap.add_argument('output', type=Path)
    ap.add_argument('--width', type=int, required=True)
    ap.add_argument('--height', type=int, required=True)
    ap.add_argument('--format', required=True, type=str.upper, choices=('BC1', 'BC3', 'DXT1', 'DXT5'))
    ap.add_argument('--swizzle-morton', action='store_true')
    args = ap.parse_args()
    try:
        rgba = decode(args.input.read_bytes(), args.width, args.height, args.format, args.swizzle_morton)
        try:
            from PIL import Image
        except ImportError:
            output = args.output.with_suffix('.ppm')
            rgb = bytearray()
            for i in range(0, len(rgba), 4):
                rgb.extend(rgba[i:i + 3])
            output.write_bytes(f'P6\n{args.width} {args.height}\n255\n'.encode() + rgb)
        else:
            output = args.output
            Image.frombytes('RGBA', (args.width, args.height), rgba).save(output)
        print(output)
    except (ValueError, OSError) as exc:
        ap.error(str(exc))


if __name__ == '__main__':
    main()
