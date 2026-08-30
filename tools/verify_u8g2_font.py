#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""验证 u8g2 新字体格式理解: 从 u8g2_fonts.c 提取 unifont_t_latin 数据并解码字符"""
import re, sys

def parse_font_bytes(path, font_name):
    txt = open(path, 'r', encoding='utf-8', errors='replace').read()
    m = re.search(r'const uint8_t ' + font_name + r'\[\d+\][^{]*=\s*((?:"[^"]*"\s*)+);', txt, re.S)
    if not m:
        raise SystemExit('font not found')
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', m.group(1))
    out = bytearray()
    for p in parts:
        i = 0
        while i < len(p):
            c = p[i]
            if c == '\\':
                nxt = p[i+1]
                if nxt in '01234567':
                    j = i+1
                    while j < len(p) and j < i+4 and p[j] in '01234567':
                        j += 1
                    out.append(int(p[i+1:j], 8) & 0xFF)
                    i = j
                elif nxt == 'x':
                    out.append(int(p[i+2:i+4], 16) & 0xFF)
                    i += 4
                else:
                    out.append(ord(nxt))
                    i += 2
            else:
                # 原样字节 (UTF-8 序列)
                if ord(c) < 128:
                    out.append(ord(c)); i += 1
                else:
                    # 多字节 UTF-8: 逐个编码
                    for b in c.encode('utf-8'):
                        out.append(b)
                    i += 1
    return bytes(out)

class BitReader:
    def __init__(self, data):
        self.d = data; self.pos = 0; self.bit = 0
    def read(self, cnt):
        val = 0
        for i in range(cnt):
            val |= ((self.d[self.pos] >> self.bit) & 1) << i
            self.bit += 1
            if self.bit >= 8:
                self.bit = 0; self.pos += 1
        return val
    def tell(self):
        return self.pos * 8 + self.bit

def decode_glyph(data, info):
    r = BitReader(data)
    w = r.read(info['bpw']); h = r.read(info['bph'])
    x = r.read(info['bpx']) - (1 << (info['bpx']-1))
    y = r.read(info['bpy']) - (1 << (info['bpy']-1))
    d = r.read(info['bpd']) - (1 << (info['bpd']-1))
    bitmap = [[0]*w for _ in range(h)]
    if w > 0:
        cx = 0; cy = 0
        while True:
            a = r.read(info['bp0']); b = r.read(info['bp1'])
            while True:
                # 画 a 个 0 游程
                n = a
                while n > 0:
                    take = min(n, w - cx)
                    # 0 像素 (留白)
                    cx += take; n -= take
                    if cx >= w: cx = 0; cy += 1
                # 画 b 个 1 游程
                n = b
                while n > 0:
                    take = min(n, w - cx)
                    for k in range(take):
                        if cy < h: bitmap[cy][cx+k] = 1
                    cx += take; n -= take
                    if cx >= w: cx = 0; cy += 1
                if r.read(1) == 0:
                    break
            if cy >= h:
                break
    return w, h, x, y, d, bitmap

def find_glyph(font, info, enc):
    pos = 23
    if 0x61 <= enc <= 0x7A:
        pos += info['lower']
    elif 0x41 <= enc <= 0x5A:
        pos += info['upper']
    # 顺序搜索
    while True:
        e = font[pos]
        size = font[pos+1]
        if size == 0:
            return None
        if e == enc:
            return font[pos+2:pos+size]
        pos += size

def main():
    path = r'C:\Users\ycy21\Desktop\LiwareTech\Liware_ESP32_EPDtest\lib\U8g2\src\clib\u8g2_fonts.c'
    font = parse_font_bytes(path, 'u8g2_font_unifont_t_latin')
    print('font bytes:', len(font))
    info = {
        'cnt': font[0], 'mode': font[1], 'bp0': font[2], 'bp1': font[3],
        'bpw': font[4], 'bph': font[5], 'bpx': font[6], 'bpy': font[7], 'bpd': font[8],
        'upper': (font[17] << 8) | font[18], 'lower': (font[19] << 8) | font[20],
        'unicode': (font[21] << 8) | font[22],
    }
    print('info:', info)
    for ch in ['A', 'a', '!', '5', 'm']:
        enc = ord(ch)
        g = find_glyph(font, info, enc)
        if not g:
            print(ch, 'not found')
            continue
        w, h, x, y, d, bm = decode_glyph(g, info)
        print(f'--- {ch!r} enc=0x{enc:02X} w={w} h={h} x={x} y={y} d={d}')
        for row in bm:
            print(''.join('#' if p else '.' for p in row))

if __name__ == '__main__':
    main()
