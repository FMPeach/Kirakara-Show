import struct
import sys
import zlib
from pathlib import Path


def paeth(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def read_png_rgba(path):
    raw = Path(path).read_bytes()
    if raw[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"Not a PNG file: {path}")
    pos = 8
    width = height = bit_depth = color_type = 0
    idat = bytearray()
    while pos < len(raw):
        length, chunk_type = struct.unpack(">I4s", raw[pos : pos + 8])
        data = raw[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if chunk_type == b"IHDR":
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", data)
            if bit_depth != 8 or interlace != 0 or color_type not in (2, 6):
                raise ValueError(f"Unsupported PNG format in {path}: depth={bit_depth} type={color_type}")
        elif chunk_type == b"IDAT":
            idat.extend(data)
        elif chunk_type == b"IEND":
            break
    bpp = 4 if color_type == 6 else 3
    stride = width * bpp
    decompressed = zlib.decompress(bytes(idat))
    out = bytearray(width * height * 4)
    prev = bytearray(stride)
    idx = 0
    for y in range(height):
        flt = decompressed[idx]
        idx += 1
        row = bytearray(decompressed[idx : idx + stride])
        idx += stride
        if flt == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 0xFF
        elif flt == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 0xFF
        elif flt == 3:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif flt == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + paeth(a, b, c)) & 0xFF
        elif flt != 0:
            raise ValueError(f"Unsupported PNG filter {flt}")
        prev = row
        dst_base = y * width * 4
        if bpp == 4:
            out[dst_base : dst_base + width * 4] = row
        else:
            for x in range(width):
                s = x * 3
                d = dst_base + x * 4
                out[d] = row[s]
                out[d + 1] = row[s + 1]
                out[d + 2] = row[s + 2]
                out[d + 3] = 255
    return width, height, bytes(out)


def write_png_rgba(path, width, height, rgba):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    rows = bytearray()
    stride = width * 4
    for y in range(height):
        rows.append(0)
        rows.extend(rgba[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(rows), 6)) + chunk(b"IEND", b"")
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_bytes(png)


def analyze_foreground(width, height, rgba):
    bg_r, bg_g, bg_b = rgba[0], rgba[1], rgba[2]
    min_x, min_y = width, height
    max_x, max_y = -1, -1
    fg_count = 0
    bg_count = 0
    bright = dark = colored = upper_band = lower_band = 0
    mask = bytearray(width * height)
    for y in range(height):
        row_off = y * width * 4
        m_row = y * width
        for x in range(width):
            o = row_off + x * 4
            r, g, b = rgba[o], rgba[o + 1], rgba[o + 2]
            if abs(r - bg_r) <= 2 and abs(g - bg_g) <= 2 and abs(b - bg_b) <= 2:
                bg_count += 1
                continue
            mask[m_row + x] = 1
            fg_count += 1
            if x < min_x:
                min_x = x
            if x > max_x:
                max_x = x
            if y < min_y:
                min_y = y
            if y > max_y:
                max_y = y
            if r > 190 and g > 190 and b > 190:
                bright += 1
            if r < 35 and g < 35 and b < 35:
                dark += 1
            if (g > r + 35 and b > r + 20) or (r > b + 35 and b > g + 20) or (b > r + 35 and b > g + 35):
                colored += 1
            if 350 <= y < 535:
                upper_band += 1
            if 535 <= y < 690:
                lower_band += 1
    bbox = (min_x, min_y, max_x, max_y) if fg_count else None
    dom_sig = (
        width == 1280
        and height == 720
        and 7 <= bg_r <= 11
        and 83 <= bg_g <= 87
        and bg_b <= 2
        and bg_count > (width * height * 3 // 4)
        and fg_count > 1000
        and bright > 1000
        and colored > 100
        and upper_band > 1000
        and lower_band > 1000
    )
    return {
        "bg": (bg_r, bg_g, bg_b),
        "fg": fg_count,
        "bbox": bbox,
        "bright": bright,
        "dark": dark,
        "colored": colored,
        "upper_band": upper_band,
        "lower_band": lower_band,
        "dom_parity_signature": dom_sig,
        "mask": mask,
    }


def compare_images(path_a, path_b, diff_out=None):
    wa, ha, pa = read_png_rgba(path_a)
    wb, hb, pb = read_png_rgba(path_b)
    if (wa, ha) != (wb, hb):
        raise ValueError(f"Dimension mismatch: {(wa, ha)} vs {(wb, hb)}")
    sa = analyze_foreground(wa, ha, pa)
    sb = analyze_foreground(wb, hb, pb)

    total = wa * ha
    sum_abs = 0
    max_diff = 0
    diff_pixels = 0
    inter = 0
    union = 0
    diff_rgba = bytearray(total * 4) if diff_out else None

    ma = sa["mask"]
    mb = sb["mask"]
    for i in range(total):
        in_a = ma[i]
        in_b = mb[i]
        if in_a and in_b:
            inter += 1
        if in_a or in_b:
            union += 1
        o = i * 4
        dr = abs(pa[o] - pb[o])
        dg = abs(pa[o + 1] - pb[o + 1])
        db = abs(pa[o + 2] - pb[o + 2])
        d = max(dr, dg, db)
        sum_abs += dr + dg + db
        if d > max_diff:
            max_diff = d
        if d > 2:
            diff_pixels += 1
        if diff_rgba is not None:
            diff_rgba[o] = min(255, dr * 5)
            diff_rgba[o + 1] = min(255, dg * 5)
            diff_rgba[o + 2] = min(255, db * 5)
            diff_rgba[o + 3] = 255

    if diff_out and diff_rgba is not None:
        write_png_rgba(diff_out, wa, ha, bytes(diff_rgba))

    iou = (inter / union) if union else 1.0
    mae = sum_abs / (total * 3.0)
    bbox_delta = None
    if sa["bbox"] and sb["bbox"]:
        bbox_delta = tuple(sb["bbox"][k] - sa["bbox"][k] for k in range(4))

    print(f"A: {path_a}")
    print(f"   fg={sa['fg']} bbox={sa['bbox']} dom_sig={sa['dom_parity_signature']}")
    print(f"B: {path_b}")
    print(f"   fg={sb['fg']} bbox={sb['bbox']} dom_sig={sb['dom_parity_signature']}")
    print(f"DIFF: mae={mae:.4f}/255 max_ch={max_diff} diff_px(>2)={diff_pixels}/{total} ({100.0 * diff_pixels / total:.3f}%) fg_iou={iou:.4f} bbox_delta={bbox_delta}")
    if diff_out:
        print(f"DIFF_PNG: {diff_out}")


def main():
    if len(sys.argv) < 3 or len(sys.argv) > 4:
        print("Usage: python3 tools/compare_render_frames.py <ref.png> <cand.png> [diff5x.png]")
        sys.exit(2)
    diff_out = sys.argv[3] if len(sys.argv) == 4 else None
    compare_images(sys.argv[1], sys.argv[2], diff_out)


if __name__ == "__main__":
    main()
