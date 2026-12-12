#!/usr/bin/env python3
"""Inspect O2NDRAW1 captures. End-of-capture texture pixels need not be the
values seen by an earlier draw. Pixel reports an integer-coordinate texel,
not a filtered shader sample. Export supports R8, R16F, RG16F, RGBA16F,
RG11B10F, RGBA8, RGBX8, BGRA8 and BGRX8. Other formats are not guessed."""
import argparse
import binascii
import math
import struct
import sys
import zlib
from pathlib import Path

def entries(path):
    with open(path, 'rb') as f:
        if f.read(8) != b'O2NDRAW1':
            raise ValueError('not an O2NDRAW1 dump')
        while header := f.read(8):
            if len(header) != 8:
                raise ValueError('truncated entry header')
            tag, size = struct.unpack('<II', header)
            data = f.read(size)
            if len(data) != size:
                raise ValueError('truncated entry')
            yield tag, data


def texture(data):
    slot, w, rows, h, fmt, bw, bh, bpb, fw, fh, flags, _, gpu = struct.unpack_from('<12IQ', data)
    return dict(slot=slot, width=w, rows=rows, height=h, format=fmt, bw=bw, bh=bh,
                bpb=bpb, full_width=fw, full_height=fh, flags=flags, gpu=gpu, pixels=data[56:])


def export(t, dest):
    w, h, fmt, pixels = t['width'], t['rows'], t['format'], t['pixels']
    if not h:
        raise ValueError('texture has no readback')
    if fmt in (0x25, 0x38, 0x6d, 0x37, 0x99, 0x9a, 0x9b, 0x9c):
        rgba = bytearray(pixels[:w*h*4])
        for i in range(0, len(rgba), 4):
            if fmt in (0x99, 0x9a, 0x9b, 0x9c):
                rgba[i], rgba[i+2] = rgba[i+2], rgba[i]
            if fmt in (0x6d, 0x37, 0x99, 0x9b):
                rgba[i+3] = 255
    elif fmt == 1:
        rgba = bytes(c for v in pixels[:w*h] for c in (v, v, v, 255))
    elif fmt in (0x05, 0x11):
        channels = 1 if fmt == 0x05 else 2
        rgba = bytearray(w*h*4)
        for i, values in enumerate(struct.iter_unpack('<' + 'e'*channels, pixels[:w*h*2*channels])):
            values = [max(0, min(255, round(v*255))) if math.isfinite(v) else 0 for v in values]
            rgba[i*4:i*4+4] = bytes((values[0], values[-1], values[-1], 255))
    elif fmt == 0x29:
        rgba = bytearray(w*h*4)
        for i, (v,) in enumerate(struct.iter_unpack('<e', pixels[:w*h*8])):
            rgba[i] = max(0, min(255, round(v*255))) if math.isfinite(v) else 0
    elif fmt == 0x3f:
        def uf(v, mantissa):
            exp, m = v >> mantissa, v & ((1 << mantissa) - 1)
            if exp == 31:
                return 0
            value = math.ldexp(m / (1 << mantissa) + (1 if exp else 0), (exp or 1) - 15)
            return max(0, min(255, round(value * 255)))
        rgba = bytearray(w*h*4)
        for i, (v,) in enumerate(struct.iter_unpack('<I', pixels[:w*h*4])):
            rgba[i*4:i*4+4] = bytes((uf(v & 2047, 6), uf((v >> 11) & 2047, 6),
                                      uf(v >> 22, 5), 255))
    else:
        raise ValueError(f'PNG export unsupported for NVN format 0x{fmt:x} ({t["bw"]}x{t["bh"]}, {t["bpb"]} bytes/block)')
    def chunk(kind, payload):
        return struct.pack('>I', len(payload)) + kind + payload + struct.pack('>I', binascii.crc32(kind + payload))
    rows = b''.join(b'\0' + rgba[y*w*4:(y+1)*w*4] for y in range(h))
    dest.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))

def pixel(t, x, y):
    if not 0 <= x < t['width'] or not 0 <= y < t['rows']:
        raise ValueError('pixel is outside the captured rows')
    bw, bh, bpb = t['bw'], t['bh'], t['bpb']
    offset = ((y // bh) * ((t['width'] + bw - 1) // bw) + x // bw) * bpb
    data = t['pixels'][offset:offset+bpb]
    fmt = t['format']
    if bw != 1 or bh != 1:
        return f'compressed block ({x // bw},{y // bh}): {data.hex()}'
    if fmt in (0x05, 0x11, 0x29):
        return str(struct.unpack('<' + 'e' * (bpb // 2), data))
    if fmt in (0x0a, 0x16, 0x2e, 0x34):
        return str(struct.unpack('<' + 'f' * (bpb // 4), data))
    if fmt == 0x35:
        value, = struct.unpack('<I', data)
        return f'depth={(value & 0xffffff) / 0xffffff} stencil={value >> 24}'
    if fmt == 0x36:
        depth, stencil = struct.unpack('<fI', data)
        return f'depth={depth} stencil={stencil & 255}'
    if fmt in (1, 0x0d, 0x25, 0x37, 0x38, 0x6d, 0x99, 0x9a, 0x9b, 0x9c):
        values = list(data)
        if fmt in (0x99, 0x9a, 0x9b, 0x9c):
            values[0], values[2] = values[2], values[0]
        if fmt in (0x37, 0x6d, 0x99, 0x9b):
            values[3] = 255
        floats = [v / 255.0 for v in values]
        if fmt in (0x37, 0x38, 0x9b, 0x9c):
            floats[:3] = [v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4 for v in floats[:3]]
        return f'raw={data.hex()} normalized={tuple(floats)}'
    if fmt == 0x3f:
        v, = struct.unpack('<I', data)
        def unpack_float(value, bits):
            exponent, mantissa = value >> bits, value & ((1 << bits) - 1)
            if exponent == 31:
                return math.nan if mantissa else math.inf
            return math.ldexp(mantissa / (1 << bits) + bool(exponent), (exponent or 1) - 15)
        return str((unpack_float(v & 2047, 6), unpack_float((v >> 11) & 2047, 6),
                    unpack_float(v >> 22, 5)))
    return f'raw: {data.hex()}'


def tsnap():
    p = argparse.ArgumentParser(description='List target snapshot surfaces and nonfinite counts; inspect texels around a coordinate.')
    p.add_argument('file', type=Path)
    p.add_argument('--tex', type=int, help='texture slot to inspect')
    p.add_argument('--at', help='texel coordinate X,Y')
    p.add_argument('--radius', type=int, default=0, help='neighbourhood radius')
    a = p.parse_args(sys.argv[2:])
    if a.radius < 0:
        p.error('radius must be nonnegative')
    if (a.tex is None) != (a.at is None):
        p.error('--tex and --at must be provided together')
    if a.at is not None:
        try:
            x, y = map(int, a.at.split(','))
        except ValueError:
            p.error('--at must be X,Y')
    with a.file.open('rb') as f:
        header = f.read(48)
        if len(header) != 48:
            raise ValueError('truncated target snapshot header')
        magic, key, present, record, queue, count, entry_size, seen = struct.unpack('<8s3Q4I', header)
        if magic != b'O2NTSNP1' or entry_size != 80:
            raise ValueError('unsupported target snapshot header')
        print(f'shader={key:016x} present={present} queue={queue} record={record} entries={count} seen={seen}')
        for _ in range(count):
            raw = f.read(entry_size)
            if len(raw) != entry_size:
                raise ValueError('truncated target snapshot entry')
            kind, tex, role, slot, fmt, dk, w, h, layers, level, layer, bpp, row, layout, skipped, _, gpu, size = struct.unpack('<16I2Q', raw)
            data = f.read(size)
            if len(data) != size:
                raise ValueError('truncated target snapshot data')
            if kind == 3:
                print(f'UBO stage={role} slot={slot} gpu=0x{gpu:x} bytes={size} skipped={skipped} data={data.hex()}')
                continue
            phase = {1: 'before', 2: 'after'}.get(kind, f'kind={kind}')
            if not skipped and (layout != 0 or row != w*bpp or size != row*h):
                raise ValueError('unsupported or malformed surface layout')
            t = dict(slot=tex, width=w, rows=h, height=h, format=fmt, bw=1, bh=1, bpb=bpp, pixels=data)
            nan_count = inf_count = 0
            code = {0x05: 'e', 0x11: 'e', 0x29: 'e', 0x0a: 'f', 0x16: 'f', 0x2e: 'f', 0x34: 'f'}.get(fmt)
            if not skipped and code:
                for (value,) in struct.iter_unpack('<' + code, data):
                    nan_count += math.isnan(value)
                    inf_count += math.isinf(value)
                counts = f'nan_components={nan_count} inf_components={inf_count}'
            elif not skipped and fmt == 0x36:
                for depth, _ in struct.iter_unpack('<fI', data):
                    nan_count += math.isnan(depth)
                    inf_count += math.isinf(depth)
                counts = f'nan_components={nan_count} inf_components={inf_count}'
            elif not skipped and fmt == 0x3f:
                for (value,) in struct.iter_unpack('<I', data):
                    for component, mantissa in ((value & 2047, 6), ((value >> 11) & 2047, 6), (value >> 22, 5)):
                        if component >> mantissa == 31:
                            if component & ((1 << mantissa) - 1):
                                nan_count += 1
                            else:
                                inf_count += 1
                counts = f'nan_components={nan_count} inf_components={inf_count}'
            else:
                counts = 'nan_counts=unavailable' if skipped else 'nan_counts=not_applicable' if fmt in (1, 0x0d, 0x25, 0x35, 0x37, 0x38, 0x6d, 0x99, 0x9a, 0x9b, 0x9c) else 'nan_counts=not_checked'
            print(f'{phase} tex={tex} role={role} {w}x{h} fmt=0x{fmt:x} dk={dk} level={level} layer={layer} gpu=0x{gpu:x} bytes={size} skipped={skipped} {counts}')
            if tex == a.tex and not skipped:
                for yy in range(max(0, y-a.radius), min(h, y+a.radius+1)):
                    for xx in range(max(0, x-a.radius), min(w, x+a.radius+1)):
                        print(f'  ({xx},{yy}) {pixel(t, xx, yy)}')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('dump', type=Path)
    p.add_argument('command', choices=('records', 'draws', 'targets', 'shaders', 'textures', 'pixel', 'export'))
    p.add_argument('--slot', type=int, help='texture slot to export or inspect')
    p.add_argument('--x', type=int, help='texel x')
    p.add_argument('--y', type=int, help='texel y')
    p.add_argument('--output', type=Path, help='PNG output path')
    a = p.parse_args()
    if a.command == 'pixel' and (a.x is None or a.y is None):
        p.error('pixel requires --x and --y')
    found = False
    for tag, data in entries(a.dump):
        if tag == 1:
            queue, op, present, record = struct.unpack_from('<IIQQ', data)
            text = data[24:].rstrip(b'\0').decode('utf-8', 'replace')
            name = text.removeprefix('before start: ').split(':', 1)[0].lower()
            select = (a.command == 'records' or
                      a.command == 'draws' and 'draw' in name or
                      a.command == 'targets' and ('target' in name or 'clear' in name or 'copy' in name or 'resolve' in name) or
                      a.command == 'shaders' and ('program' in name or 'shader' in name))
            if select:
                print(f'{present:6} q{queue} {record:10} {text}')
        elif tag == 4:
            t = texture(data)
            if a.command == 'textures':
                print(f"slot={t['slot']} {t['width']}x{t['height']} rows={t['rows']} fmt=0x{t['format']:x} block={t['bw']}x{t['bh']}/{t['bpb']} full={t['full_width']}x{t['full_height']} flags=0x{t['flags']:x} gpu=0x{t['gpu']:x}")
            elif a.command == 'export' and t['slot'] == a.slot:
                if found:
                    raise ValueError('slot appears more than once; export is ambiguous')
                if not a.output:
                    p.error('export requires --output')
                export(t, a.output)
                found = True
            elif a.command == 'pixel' and a.slot is not None and t['slot'] == a.slot:
                print(f"slot={t['slot']} {pixel(t, a.x, a.y)}")
    if a.command == 'export' and not found:
        raise ValueError('texture slot not found; specify --slot')


if __name__ == '__main__':
    try:
        tsnap() if len(sys.argv) > 1 and sys.argv[1] == 'tsnap' else main()
    except (ValueError, OSError, ImportError) as e:
        sys.exit(str(e))
