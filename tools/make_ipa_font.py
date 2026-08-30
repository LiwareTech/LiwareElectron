#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
make_ipa_font.py — 生成 u8g2 格式国际音标(IPA)字体 (12px)
字体源: Windows 自带 Lucida Sans Unicode (l_10646.ttf, 完整 IPA 覆盖)
输出:   IPA_12.c (u8g2 新字体格式: 23字节头 + 编码表 + RLE glyph)
用法:   python make_ipa_font.py [输出路径]
"""
import sys, os
from PIL import Image, ImageDraw, ImageFont

FONT_SRC = r"C:\Windows\Fonts\l_10646.ttf"
FONT_PX = 12          # 字高 12px, 与 wqy12 一致
FONT_NAME = "u8g2_font_IPA_12"
OUT_C = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "src", "IPA_12.c")

# 字符集: IPA 扩展 U+0250-02AF + 修饰字母 U+02B0-02FF
CHARS = list(range(0x250, 0x2B0)) + list(range(0x2B0, 0x300))

class BitWriter:
    def __init__(self):
        self.bits = []
    def write(self, val, cnt):
        for i in range(cnt):
            self.bits.append((val >> i) & 1)
    def bytes(self):
        out = bytearray()
        for i in range(0, len(self.bits), 8):
            b = 0
            for j in range(8):
                if i + j < len(self.bits):
                    b |= self.bits[i + j] << j
            out.append(b)
        return bytes(out)

def render_glyph(font, ch):
    """渲染字符, 返回 (w, h, x, y, d, bitmap_rows) 与 u8g2 字段语义"""
    # 先测 ink 边界 (anchor ls: (0,0)=基线, ink 可能在负坐标区)
    tmp = Image.new("L", (8, 8), 255)
    tdr = ImageDraw.Draw(tmp)
    bbox = tdr.textbbox((0, 0), ch, font=font, anchor="ls")
    x0, y0, x1, y1 = bbox
    w = x1 - x0
    h = y1 - y0
    if w <= 0 or h <= 0:
        return None
    # 平移到正坐标再渲染
    ox, oy = 4 - x0, 4 - y0
    img = Image.new("L", (w + 16, h + 16), 255)
    dr = ImageDraw.Draw(img)
    dr.text((ox, oy), ch, font=font, fill=0, anchor="ls")
    px = img.load()
    rows = []
    for yy in range(h):
        row = []
        for xx in range(w):
            row.append(1 if px[ox + x0 + xx, oy + y0 + yy] < 128 else 0)
        rows.append(row)
    advance = font.getlength(ch)
    return (w, h, x0, -y0 - h, round(advance), rows)   # y = -y0 - h (顶部到基线 = h+y)

def max_run_length(rows):
    """返回 (最大0游程, 最大1游程) — 游程跨行连续"""
    pixels = [p for row in rows for p in row]
    m0 = m1 = 0
    j = 0
    n = len(pixels)
    while j < n:
        c = pixels[j]
        k = j
        while k < n and pixels[k] == c:
            k += 1
        if c == 0:
            m0 = max(m0, k - j)
        else:
            m1 = max(m1, k - j)
        j = k
    return m0, m1

def bits_for(v):
    b = 0
    while (1 << b) <= v:
        b += 1
    return max(1, b)

def encode_rle(rows, w, h, bp0, bp1, bw):
    """位图 → (a,b,cont) 段流, 写入给定的 BitWriter (与头部字段同一连续位流)"""
    pixels = [p for row in rows for p in row]
    # 游程化 (交替 0/1, 从 0 游程开始)
    runs = []
    j = 0
    n = len(pixels)
    while j < n:
        c = pixels[j]
        k = j
        while k < n and pixels[k] == c:
            k += 1
        runs.append((c, k - j))
        j = k
    # 转 (a,b) 对
    pairs = []
    idx = 0
    while idx < len(runs):
        if runs[idx][0] == 1:
            a = 0
            b = runs[idx][1]
            idx += 1
        else:
            a = runs[idx][1]
            idx += 1
            b = runs[idx][1] if idx < len(runs) else 0
            idx += 1
        pairs.append((a, b))
    # 合并相同连续对
    segs = []
    for p in pairs:
        if segs and segs[-1][0] == p[0] and segs[-1][1] == p[1]:
            segs[-1][2] += 1
        else:
            segs.append([p[0], p[1], 1])
    for a, b, rep in segs:
        bw.write(a, bp0)
        bw.write(b, bp1)
        for _ in range(rep - 1):
            bw.write(1, 1)
        bw.write(0, 1)

def main():
    if not os.path.exists(FONT_SRC):
        print("字体源不存在:", FONT_SRC)
        sys.exit(1)
    font = ImageFont.truetype(FONT_SRC, FONT_PX)
    ascent, descent = font.getmetrics()

    glyphs = []          # (enc, data)
    missing = []
    notdef = None        # 参考缺失字形
    for cp in CHARS:
        ch = chr(cp)
        g = render_glyph(font, ch)
        if g is None:
            missing.append(cp)
            continue
        # 缺失检测: 与 .notdef 渲染比较 (Lucida 的 notdef 是方框)
        if notdef is None:
            ng = render_glyph(font, "\ufffd")
            notdef = ng
        if ng and g[0] == ng[0] and g[1] == ng[1] and g[5] == ng[5]:
            missing.append(cp)
            continue
        glyphs.append((cp, g))

    glyphs.sort(key=lambda t: t[0])
    print(f"IPA 字符: 共 {len(CHARS)} 个, 包含 {len(glyphs)} 个, 缺失 {len(missing)} 个")
    if missing:
        print("缺失:", " ".join(f"U+{c:04X}" for c in missing))

    # ---- 参数 ----
    max_w = max(g[0] for _, g in glyphs)
    max_h = max(g[1] for _, g in glyphs)
    # 游程位宽: 按全部字符的最大跨行游程计算 (连续空行会合并出长0游程)
    m0 = max(max_run_length(g[5])[0] for _, g in glyphs)
    m1 = max(max_run_length(g[5])[1] for _, g in glyphs)
    bp0 = bits_for(m0)
    bp1 = bits_for(m1)
    bpw = bits_for(max_w)
    bph = bits_for(max_h)
    bpx = 4   # x: -8..7
    bpy = 5   # y: -16..15
    bpd = 5   # d: -16..15
    print(f"游程位宽: bp0={bp0}(max0={m0}) bp1={bp1}(max1={m1})")
    min_x = min(g[2] for _, g in glyphs)
    min_y = min(g[3] for _, g in glyphs)
    ascent_A = max(ascent, 10)
    descent_g = -descent

    # ---- 编码 glyph 列表 (unicode 表) ----
    glyph_blobs = []
    for cp, g in glyphs:
        w, h, x, y, d, rows = g
        bw = BitWriter()
        bw.write(w, bpw)
        bw.write(h, bph)
        bw.write(x + (1 << (bpx - 1)), bpx)   # 偏置编码
        bw.write(y + (1 << (bpy - 1)), bpy)
        bw.write(d + (1 << (bpd - 1)), bpd)
        encode_rle(rows, w, h, bp0, bp1, bw)   # 与头部同一连续位流
        body = bw.bytes()
        blob = (cp).to_bytes(2, 'big') + bytes([len(body) + 3]) + body
        glyph_blobs.append(blob)

    # ---- 组装: 23 字节头 + 空ASCII表 + 空A表 + 空a表 + unicode查找表 + glyph列表 ----
    head = bytearray(23)
    head[0] = len(glyphs)
    head[1] = 0                    # bbx_mode: proportional
    head[2] = bp0
    head[3] = bp1
    head[4] = bpw
    head[5] = bph
    head[6] = bpx
    head[7] = bpy
    head[8] = bpd
    head[9] = max_w
    head[10] = max_h
    head[11] = min_x & 0xFF
    head[12] = min_y & 0xFF
    head[13] = ascent_A
    head[14] = descent_g & 0xFF
    head[15] = ascent_A
    head[16] = descent_g & 0xFF
    # 位宽范围检查
    for name, v, lo, hi in (("x", min_x, -8, 7), ("y", min_y, -16, 15),
                            ("d", max(g[4] for _, g in glyphs), -16, 15)):
        if not (lo <= v <= hi):
            print(f"警告: {name}={v} 超出 {lo}..{hi} 范围")
    # 布局
    body = bytearray()
    pos = 0
    empty_table = bytes([0, 0])            # (enc=0, size=0) 结束
    base_table = empty_table               # 0x20-0x40 区 (空)
    upper_table = empty_table              # 'A'-'Z' 区 (空)
    lower_table = empty_table              # 'a'-'z' 区 (空)
    body += base_table
    head[17] = ((pos + len(base_table)) >> 8) & 0xFF
    head[18] = (pos + len(base_table)) & 0xFF   # start_pos_upper_A 相对 base+23
    pos += len(base_table)
    body += upper_table
    head[19] = ((pos + len(upper_table)) >> 8) & 0xFF
    head[20] = (pos + len(upper_table)) & 0xFF   # start_pos_lower_a
    pos += len(upper_table)
    body += lower_table
    head[21] = ((pos + len(lower_table)) >> 8) & 0xFF
    head[22] = (pos + len(lower_table)) & 0xFF   # start_pos_unicode
    pos += len(lower_table)
    # unicode 查找表: 每项 (offset u16BE 增量, enc u16BE) + 哨兵 (0, 0xFFFF)
    # 注意: u8g2 解码端逐项累加 offset (font += offset_i), 所以存的是增量
    lookup_len = 4 * (len(glyphs) + 1)
    for i, blob in enumerate(glyph_blobs):
        off = lookup_len if i == 0 else len(glyph_blobs[i - 1])
        body += off.to_bytes(2, 'big')
        body += glyphs[i][0].to_bytes(2, 'big')
    body += (0).to_bytes(2, 'big') + (0xFFFF).to_bytes(2, 'big')   # 哨兵
    for blob in glyph_blobs:
        body += blob
    body += bytes([0, 0, 0])     # glyph 列表结束 (enc=0x0000, size=0)

    # 校验: u8g2_GetFontSize 逻辑
    font_bytes = bytes(head) + bytes(body)
    print(f"字体大小: {len(font_bytes)} 字节")

    # ---- 输出 .c ----
    lines = []
    lines.append("// ============================================================")
    lines.append(f"// {FONT_NAME} — 国际音标(IPA) 12px 位图字体 (u8g2 新格式)")
    lines.append("// 来源: Lucida Sans Unicode (l_10646.ttf), 由 make_ipa_font.py 生成")
    lines.append(f"// 字符: {len(glyphs)} 个 (U+0250-U+02FF); 缺失 {len(missing)} 个: "
                 + (" ".join(f"U+{c:04X}" for c in missing) if missing else "无"))
    lines.append("// ============================================================")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("#ifndef U8G2_FONT_SECTION")
    lines.append("#define U8G2_FONT_SECTION(name)")
    lines.append("#endif")
    lines.append("")
    lines.append(f"const uint8_t {FONT_NAME}[] U8G2_FONT_SECTION(\"{FONT_NAME}\") = ")
    # 头部 23 字节以转义字符串形式输出 (与 bdfconv 风格一致)
    esc = []
    for b in font_bytes[:23]:
        if b == 0:
            esc.append("\\0")
        elif 32 <= b < 127 and b != 92 and b != 34:
            esc.append(chr(b))
        else:
            esc.append("\\" + format(b, 'o'))
    lines.append('  "' + ''.join(esc) + '"')
    # 数据区: 与 u8g2 官方字体一致, 全部用八进制转义字符串 (相邻字符串自动拼接)
    data = font_bytes[23:]
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        lines.append('  "' + ''.join("\\" + format(b, '03o') for b in chunk) + '"')
    lines.append(";")
    with open(OUT_C, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print("已生成:", os.path.abspath(OUT_C))

    # ---- 自校验: 重新解码对比 ----
    from verify_u8g2_font import decode_glyph as u8g2_decode
    info = {
        'bp0': bp0, 'bp1': bp1, 'bpw': bpw, 'bph': bph,
        'bpx': bpx, 'bpy': bpy, 'bpd': bpd,
        'upper': (head[17] << 8) | head[18], 'lower': (head[19] << 8) | head[20],
        'unicode': (head[21] << 8) | head[22],
    }
    # 用 u8g2 的 unicode 查找逻辑找 glyph
    def find_unicode(fontb, info, enc):
        pos = 23 + info['unicode']
        tbl = pos
        fpos = pos
        while True:
            off = (fontb[tbl] << 8) | fontb[tbl + 1]
            e = (fontb[tbl + 2] << 8) | fontb[tbl + 3]
            fpos += off
            tbl += 4
            if e >= enc:
                break
        while True:
            e = (fontb[fpos] << 8) | fontb[fpos + 1]
            if e == 0:
                return None
            if e == enc:
                return fontb[fpos + 3:fpos + fontb[fpos + 2]]
            fpos += fontb[fpos + 2]
    bad = 0
    for cp, g in glyphs:
        gd = find_unicode(font_bytes, info, cp)
        if gd is None:
            print(f"  !! {cp:04X} 未找到"); bad += 1; continue
        w, h, x, y, d, bm = u8g2_decode(gd, info)
        if (w, h, d) != (g[0], g[1], g[4]) or bm != g[5]:
            print(f"  !! {cp:04X} 解码不一致"); bad += 1
    print(f"自校验: {'通过' if bad == 0 else f'{bad} 个失败'}")

if __name__ == "__main__":
    main()
