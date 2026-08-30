#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
make_test_wordbook.py — 生成 .liwarewords 测试词库 (格式规范 v1.0)
用法: python make_test_wordbook.py
输出: 高中英语选择性必修四单词.liwarewords (Big-Endian, UTF-8 无BOM)
"""
import struct

WORDS = [
    ("word / worded / worded",
     "英/wɜːd/ 美/wɜːrd/",
     "n. 单词；字；信息；话语；言语；说的话；保证；《圣经》；诺言；许诺",
     "vt. 措辞；用词",
     "int. (表示接受或同意别人刚说的话)就是，说得对",
     "复数 words; 单三 words; 现在进行时 wording;"),
    ("walk / walked / walked",
     "英/wɔːk/ 美/wɔːk/",
     "v. 走；步行；散步",
     "n. 散步；步行；人行道",
     "",
     "复数 walks; 单三 walks; 现在进行时 walking;"),
    ("apple / - / -",
     "英/ˈæpl/ 美/ˈæpl/",
     "n. 苹果；苹果树",
     "",
     "",
     "复数 apples;"),
    ("abandon / abandoned / abandoned",
     "英/əˈbændən/ 美/əˈbændən/",
     "vt. 放弃；抛弃；离弃",
     "n. 放任；狂热",
     "",
     "单三 abandons; 现在进行时 abandoning;"),
    ("book / booked / booked",
     "英/bʊk/ 美/bʊk/",
     "n. 书；书籍；卷",
     "vt. 预订；登记",
     "",
     "复数 books; 单三 books; 现在进行时 booking;"),
    ("zoo / - / -",
     "英/zuː/ 美/zuː/",
     "n. 动物园",
     "",
     "",
     "复数 zoos;"),
]

def build(filename, words):
    data = b""
    index = []
    for w in words:
        index.append(len(data))          # 相对数据区偏移
        for line in w:                    # 6 行固定
            raw = line.encode("utf-8")
            data += struct.pack(">H", len(raw)) + raw
    total = len(words)
    header = b"LWRD" + bytes([0x01]) + b"\x00\x00\x00"
    header += struct.pack(">I", total)
    header += struct.pack(">I", 16 + total * 4)
    with open(filename, "wb") as f:
        f.write(header)
        for off in index:
            f.write(struct.pack(">I", off))
        f.write(data)
    print(f"已生成 {filename}: {total} 词, {len(header)+total*4+len(data)} 字节")

if __name__ == "__main__":
    build("高中英语选择性必修四单词.liwarewords", WORDS)
