// ============================================================
// LiwareElectron Gen1 Standard — 音乐文件元数据解析 (MusicMeta)
// ------------------------------------------------------------
// 支持容器: MP3 (ID3v2.3 / v2.4) / FLAC (Vorbis Comment + PICTURE) / WAV
//
// 提取内容:
//   album / artist  : 专辑、歌手 (ID3: TALB/TPE1; FLAC: ALBUM/ARTIST)
//   durationSec     : 时长(秒)  —— FLAC 用 STREAMINFO, WAV 用 fmt/data,
//                     MP3 用首帧比特率按 CBR 估算
//   coverOff/Len/Fmt: **内嵌封面在文件中的位置与格式**, 只定位不解码,
//                     真正的解码由 main.cpp 用 TJpgDec / pngle 流式完成
//
// ★ 曲名不在这里处理:
//   按需求, 播放页第一行 = **文件名 + 扩展名**(如 堪解人间.mp3),
//   直接取路径 basename 即可, 不需要读 ID3 的标题标签。
//
// 说明: 所有读取都是「定位 + 按需读小块」, 不把整个文件读进内存。
// ============================================================
#ifndef MUSICMETA_H
#define MUSICMETA_H

#include <Arduino.h>
#include <FS.h>
#include <esp_heap_caps.h>   // heap_caps_malloc: MP3 时长估算的 4KB 缓冲放 PSRAM

struct MusicInfo {
  char     album[96];      // 专辑 (读不到则空串)
  char     artist[96];     // 歌手 (读不到则空串)
  uint32_t durationSec;    // 时长(秒), 0 = 未知
  bool     hasCover;       // 是否找到内嵌封面
  uint32_t coverOff;       // 封面图片数据的文件偏移
  uint32_t coverLen;       // 封面图片数据长度(字节)
  uint8_t  coverFmt;       // 0 = JPEG, 1 = PNG, 2 = 未知
  // ★ 规格信息 (0 = 未知) —— 供文件缓存与播放页「文件属性」行显示
  uint32_t sampleRate;     // 采样率 Hz (FLAC STREAMINFO / WAV fmt)
  uint8_t  bitsPerSample;  // 位深 16 / 24 (MP3 无此概念, 记 16)
};

// ==================== 小工具 ====================
static inline uint32_t mmBE32(const uint8_t* b) {
  return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
         ((uint32_t)b[2] << 8)  |  (uint32_t)b[3];
}
static inline uint32_t mmBE24(const uint8_t* b) {
  return ((uint32_t)b[0] << 16) | ((uint32_t)b[1] << 8) | (uint32_t)b[2];
}
static inline uint32_t mmLE32(const uint8_t* b) {
  return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
         ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
// ID3v2 的长度字段是 syncsafe: 每字节只用低 7 位
static inline uint32_t mmSyncSafe32(const uint8_t* b) {
  return ((uint32_t)(b[0] & 0x7F) << 21) | ((uint32_t)(b[1] & 0x7F) << 14) |
         ((uint32_t)(b[2] & 0x7F) << 7)  |  (uint32_t)(b[3] & 0x7F);
}

// UTF-16 (BE/LE) → UTF-8; 只处理 BMP, 代理对按单码位近似
static void mmUtf16ToUtf8(char* dst, size_t dstSize, const uint8_t* src,
                          size_t srcLen, bool bigEndian) {
  size_t o = 0;
  for (size_t i = 0; i + 1 < srcLen && o + 4 < dstSize; i += 2) {
    uint16_t cp = bigEndian ? (uint16_t)((src[i] << 8) | src[i + 1])
                            : (uint16_t)((src[i + 1] << 8) | src[i]);
    if (cp == 0) break;
    if (cp < 0x80) {
      dst[o++] = (char)cp;
    } else if (cp < 0x800) {
      dst[o++] = (char)(0xC0 | (cp >> 6));
      dst[o++] = (char)(0x80 | (cp & 0x3F));
    } else {
      dst[o++] = (char)(0xE0 | (cp >> 12));
      dst[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
      dst[o++] = (char)(0x80 | (cp & 0x3F));
    }
  }
  dst[o] = 0;
}

// 解析 ID3v2 文本帧: 第 1 字节是编码, 其余是文本
static void mmCopyTagText(char* dst, size_t dstSize, const uint8_t* p, size_t len) {
  dst[0] = 0;
  if (len < 2) return;

  const uint8_t enc = p[0];
  p++;
  len--;

  if (enc == 3) {                       // UTF-8
    size_t n = 0;
    while (n < len && n + 1 < dstSize && p[n] != 0) { dst[n] = (char)p[n]; n++; }
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\r' || dst[n - 1] == '\n')) n--;
    dst[n] = 0;
  } else if (enc == 1) {                // UTF-16 + BOM
    bool be = true;
    if (len >= 2 && p[0] == 0xFF && p[1] == 0xFE)      { be = false; p += 2; len -= 2; }
    else if (len >= 2 && p[0] == 0xFE && p[1] == 0xFF) { be = true;  p += 2; len -= 2; }
    mmUtf16ToUtf8(dst, dstSize, p, len, be);
  } else if (enc == 2) {                // UTF-16BE (无 BOM)
    mmUtf16ToUtf8(dst, dstSize, p, len, true);
  } else {                              // 0 = ISO-8859-1 → UTF-8
    size_t o = 0;
    for (size_t i = 0; i < len && p[i] != 0 && o + 3 < dstSize; i++) {
      uint8_t c = p[i];
      if (c < 0x80) {
        dst[o++] = (char)c;
      } else {
        dst[o++] = (char)(0xC0 | (c >> 6));
        dst[o++] = (char)(0x80 | (c & 0x3F));
      }
    }
    dst[o] = 0;
  }
}

// 依据图片数据前 4 字节判定封面格式
static uint8_t mmSniffImage(const uint8_t* b, size_t n) {
  if (n >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return 0;   // JPEG
  if (n >= 4 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G') return 1; // PNG
  return 2;
}

// 记录封面位置, 并读前几字节判定格式
static void mmSetCover(File& f, MusicInfo& info, uint32_t off, uint32_t len) {
  if (len == 0) return;
  uint8_t sig[4] = { 0 };
  if (!f.seek(off)) {
    Serial.printf("[曲库] ⚠ 封面定位失败 off=%u len=%u\n", (unsigned)off, (unsigned)len);
    return;
  }
  int n = f.read(sig, 4);
  if (n <= 0) {
    Serial.printf("[曲库] ⚠ 封面签名读取失败 off=%u\n", (unsigned)off);
    return;
  }

  info.hasCover = true;
  info.coverOff = off;
  info.coverLen = len;
  info.coverFmt = mmSniffImage(sig, (size_t)n);
}

// ==================== MP3: ID3v2 ====================
static bool mmParseId3v2(File& f, MusicInfo& info, uint32_t& audioStart) {
  uint8_t h[10];
  f.seek(0);
  if (f.read(h, 10) != 10) return false;
  if (h[0] != 'I' || h[1] != 'D' || h[2] != '3') return false;

  const uint8_t  ver     = h[3];
  const uint32_t tagSize = mmSyncSafe32(h + 6);
  const uint32_t end     = 10 + tagSize;      // 标签总结束位置
  audioStart = end;

  uint32_t pos = 10;
  uint8_t  fh[10];

  while (pos + 10 <= end) {
    if (!f.seek(pos)) break;
    if (f.read(fh, 10) != 10) break;
    if (fh[0] == 0) break;                    // 填充区, 结束

    const uint32_t fsz = (ver >= 4) ? mmSyncSafe32(fh + 4) : mmBE32(fh + 4);
    if (fsz == 0 || pos + 10 + fsz > end) break;

    char id[5] = { (char)fh[0], (char)fh[1], (char)fh[2], (char)fh[3], 0 };

    if (!strcmp(id, "TALB") || !strcmp(id, "TPE1")) {
      uint8_t buf[512];
      const size_t n = (fsz < sizeof(buf)) ? fsz : sizeof(buf);
      if (f.seek(pos + 10) && f.read(buf, n) == (int)n) {
        if (!strcmp(id, "TALB")) mmCopyTagText(info.album,  sizeof(info.album),  buf, n);
        else                     mmCopyTagText(info.artist, sizeof(info.artist), buf, n);
      }
    } else if (!strcmp(id, "APIC") && !info.hasCover) {
      // APIC: 编码(1) MIME\0 图片类型(1) 描述\0 图片数据
      uint8_t buf[512];
      const size_t n = (fsz < sizeof(buf)) ? fsz : sizeof(buf);
      if (f.seek(pos + 10) && f.read(buf, n) == (int)n) {
        const uint8_t enc = buf[0];
        size_t i = 1;
        while (i < n && buf[i] != 0) i++;     // 跳过 MIME
        i++;                                  // 跳过 '\0'
        if (i < n) i++;                       // 跳过图片类型
        if (enc == 1 || enc == 2) {           // 描述为 UTF-16: 双字节 0 结尾
          while (i + 1 < n && !(buf[i] == 0 && buf[i + 1] == 0)) i += 2;
          i += 2;
        } else {                              // 单字节 0 结尾
          while (i < n && buf[i] != 0) i++;
          i++;
        }
        if (i < n) mmSetCover(f, info, pos + 10 + (uint32_t)i, fsz - (uint32_t)i);
      }
    }
    pos += 10 + fsz;
  }
  return true;
}

// MP3 时长: 找第一个有效帧头, 按 CBR 比特率估算
static void mmMp3Duration(File& f, uint32_t audioStart, uint32_t fileSize,
                          MusicInfo& info) {
  static const uint16_t BR_V1L3[16] = { 0, 32, 40, 48, 56, 64, 80, 96,
                                        112, 128, 160, 192, 224, 256, 320, 0 };
  static const uint16_t BR_V2L3[16] = { 0, 8, 16, 24, 32, 40, 48, 56,
                                        64, 80, 96, 112, 128, 144, 160, 0 };

  if (audioStart >= fileSize) return;

  // ★ 4KB 缓冲放 **PSRAM**: 既不能占 loopTask 的 8KB 栈 (实测触发 Stack canary
  //   复位 —— 它是这条调用链上最大的栈上数组), 也不该常驻内部 RAM
  //   (内部 RAM 要留给蓝牙栈)。解析是单线程串行的, static 无并发问题。
  static uint8_t* buf = nullptr;
  if (!buf) {
    buf = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (uint8_t*)malloc(4096);
    if (!buf) return;
  }
  if (!f.seek(audioStart)) return;
  const int n = f.read(buf, 4096);
  if (n <= 0) return;

  for (int i = 0; i + 4 <= n; i++) {
    if (buf[i] != 0xFF || (buf[i + 1] & 0xE0) != 0xE0) continue;

    const uint8_t b1 = buf[i + 1], b2 = buf[i + 2];
    const int verBits = (b1 >> 3) & 0x03;     // 3=MPEG1, 2=MPEG2, 0=MPEG2.5
    const int layer   = (b1 >> 1) & 0x03;     // 1 = Layer III
    const int brIdx   = (b2 >> 4) & 0x0F;
    const int srIdx   = (b2 >> 2) & 0x03;
    if (layer != 1 || brIdx == 0 || brIdx == 15 || srIdx == 3) continue;

    const uint16_t br = (verBits == 3) ? BR_V1L3[brIdx] : BR_V2L3[brIdx];
    if (br == 0) continue;

    const uint32_t bytes = fileSize - audioStart;
    info.durationSec = (uint32_t)((uint64_t)bytes * 8 / ((uint64_t)br * 1000));
    return;
  }
}

// ==================== FLAC ====================
static bool mmParseFlac(File& f, MusicInfo& info) {
  // ★★ 2026-10-22: 改为**一次读 64KB 到 PSRAM 缓冲再解析** ★★
  //   实测: 不管卡上文件系统是否修好, 设备在 "VORBIS_COMMENT 之后 seek 到
  //   下一块块头再 read 4 字节" 时几乎必失败 (日志 pos=4180/4209/4217/5053…,
  //   其中 4209 用读卡器完全正常) —— 如果是坏块不会所有歌都失败在同一位置。
  //   这是反复 seek + 小读在 SD_MMC 驱动上的兼容性问题;
  //   FLAC 的元数据块都在文件前几十 KB 内, 一次顺序读进来解析, 彻底避开它。
  static uint8_t* mbuf = nullptr;
  static const uint32_t MBUF_SIZE = 65536;
  if (!mbuf) {
    mbuf = (uint8_t*)heap_caps_malloc(MBUF_SIZE, MALLOC_CAP_SPIRAM);
    if (!mbuf) mbuf = (uint8_t*)malloc(MBUF_SIZE);
  }
  if (!mbuf) return false;

  f.seek(0);
  const int got = f.read(mbuf, MBUF_SIZE);
  if (got < 8) return false;
  if (memcmp(mbuf, "fLaC", 4) != 0) return false;

  const uint32_t avail = (uint32_t)got;
  uint32_t pos = 4;

  while (pos + 4 <= avail) {
    const uint8_t  b0   = mbuf[pos];
    const bool     last = (b0 & 0x80) != 0;
    const uint8_t  type = b0 & 0x7F;
    const uint32_t len  = mmBE24(mbuf + pos + 1);
    const uint32_t d    = pos + 4;                 // 块数据起点

    if (type == 0 && len >= 34 && d + 34 <= avail) {          // STREAMINFO
      const uint8_t* si = mbuf + d;
      const uint32_t sr = ((uint32_t)si[10] << 12) | ((uint32_t)si[11] << 4) |
                          ((uint32_t)si[12] >> 4);
      // STREAMINFO 的位布局: sample rate(20) | (ch-1)(3) | (bps-1)(5) | total(36)
      const uint8_t bps = (uint8_t)((((si[12] & 0x01) << 4) | (si[13] >> 4)) + 1);
      const uint64_t total = ((uint64_t)(si[13] & 0x0F) << 32) |
                             ((uint64_t)si[14] << 24) | ((uint64_t)si[15] << 16) |
                             ((uint64_t)si[16] << 8)  |  (uint64_t)si[17];
      if (sr > 0) { info.durationSec = (uint32_t)(total / sr); info.sampleRate = sr; }
      if (bps >= 4 && bps <= 32) info.bitsPerSample = bps;
    } else if (type == 4 && d + 8 <= avail) {                 // VORBIS_COMMENT
      // 布局: vendorLen(4) vendor[vendorLen] count(4) [ len(4) "KEY=value" ]*
      // ★★ 2026-10-22 修复: count 在 **vendor 之后** (d+4+vendorLen), 旧代码
      //   从 d+4 读 —— 读到的是 vendor 字符串前 4 字节 (例如 "refe" =
      //   0x65666572), 数值巨大。旧版靠 `k < 64` 兜底才碰巧能解析;
      //   这次加了 count 合理性校验, 那个巨大值直接把整个 VORBIS_COMMENT
      //   挡掉 → 专辑/歌手变成 "-"。这里把 count 的位置改对。
      const uint32_t vendorLen = mmLE32(mbuf + d);
      const uint32_t blockEnd  = d + len;
      const uint32_t countPos  = d + 4 + vendorLen;
      uint32_t count = 0;
      if (vendorLen < len && countPos + 4 <= blockEnd && countPos + 4 <= avail)
        count = mmLE32(mbuf + countPos);

      uint32_t p = d + 8 + vendorLen;
      if (vendorLen < len) {
        for (uint32_t k = 0; k < count && k < 64; k++) {
          if (p + 4 > blockEnd || p + 4 > avail) break;
          const uint32_t sl = mmLE32(mbuf + p);
          if (sl == 0) { p += 4; continue; }
          if (p + 4 + sl > blockEnd || p + 4 + sl > avail) break;
          const char* e = (const char*)(mbuf + p + 4);
          // ★ 2026-10-22: 超长值**截断复制**, 不再"放不下就丢弃", 也不再直接跳过。
          //   实测: 有的歌 ARTIST 是 "ぬぬぬ…/初音ミク/ずんだもん/四国めたん"
          //   这种超长串 (>96 字节), 旧代码 `if (n < sizeof)` 不成立 → 歌手变成 "-"。
          //   现在按 UTF-8 字符边界截断到缓冲上限; 超长 LYRICS 之类不匹配前缀, 自然跳过。
          if (sl >= 7 && !strncasecmp(e, "ALBUM=", 6) && info.album[0] == 0) {
            uint32_t n = sl - 6;
            if (n > sizeof(info.album) - 1) {
              n = sizeof(info.album) - 1;
              while (n > 0 && ((uint8_t)e[6 + n] & 0xC0) == 0x80) n--;   // 回退到完整字符
            }
            memcpy(info.album, e + 6, n);
            info.album[n] = 0;
          } else if (sl >= 8 && !strncasecmp(e, "ARTIST=", 7) && info.artist[0] == 0) {
            uint32_t n = sl - 7;
            if (n > sizeof(info.artist) - 1) {
              n = sizeof(info.artist) - 1;
              while (n > 0 && ((uint8_t)e[7 + n] & 0xC0) == 0x80) n--;
            }
            memcpy(info.artist, e + 7, n);
            info.artist[n] = 0;
          }
          p += 4 + sl;
        }
      }
    } else if (type == 6 && !info.hasCover && d + 8 <= avail) { // PICTURE
      const uint32_t mimeLen = mmBE32(mbuf + d + 4);
      uint32_t p = d + 8 + mimeLen;                            // = descLen 的位置
      if (p + 4 <= avail) {
        const uint32_t descLen = mmBE32(mbuf + p);
        p += 4 + descLen;                                      // p = W 的位置
        if (p + 20 <= avail) {
          const uint32_t dataLen = mmBE32(mbuf + p + 16);
          const uint32_t dataOff = p + 20;
          // 图片签名在缓冲内 → 直接识别, 连一次 seek 都不用
          if (dataOff + 4 <= avail) {
            info.hasCover = true;
            info.coverOff = dataOff;
            info.coverLen = dataLen;
            info.coverFmt = mmSniffImage(mbuf + dataOff, 4);
          } else {
            mmSetCover(f, info, dataOff, dataLen);
          }
        }
      }
    }

    pos = d + len;
    if (last) break;
  }
  return true;
}

// ==================== WAV ====================
static bool mmParseWav(File& f, MusicInfo& info) {
  uint8_t h[12];
  f.seek(0);
  if (f.read(h, 12) != 12) return false;
  if (memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) return false;

  uint32_t pos = 12;
  uint32_t byteRate = 0, dataSize = 0;
  uint8_t  ch[8];

  while (f.seek(pos) && f.read(ch, 8) == 8) {
    const uint32_t sz = mmLE32(ch + 4);

    if (!memcmp(ch, "fmt ", 4)) {
      uint8_t fmt[16];
      if (f.seek(pos + 8) && f.read(fmt, 16) == 16) {
        byteRate = mmLE32(fmt + 8);
        info.sampleRate    = mmLE32(fmt + 4);                      // 采样率 Hz
        info.bitsPerSample = (uint8_t)(fmt[14] | (fmt[15] << 8));  // 位深
      }
    } else if (!memcmp(ch, "data", 4)) {
      dataSize = sz;
      break;
    }
    pos += 8 + sz + (sz & 1);            // chunk 按偶数字节对齐
  }

  if (byteRate > 0 && dataSize > 0) info.durationSec = dataSize / byteRate;
  return true;
}

// ==================== 统一入口 ====================
// ★★ 2026-10-28: SD 按需上电钩子 ★★
// ------------------------------------------------------------
//   现象 (串口实录):
//       [SD] 空闲 60 秒 → 卸载并断电 (省电)          ← 人停在选歌页, 卡被断电
//       [按键] 短按 MID (页 3)                        ← 打开某一首
//       [E][vfs_api.cpp:24] open(): File system is not mounted
//       [曲库] ⚠ 元数据解析失败, 稍后重试: 66CCFF.mp3
//       [曲库] 解析: 66CCFF.mp3 → 66CCFF/- -- -- 0s 封面:无
//   原因: sdTick() 的"空闲断电"在**选歌页**是允许断电的 (只保护播放/歌词/设置页),
//   而本文件是**直接** SD_MMC.open 读文件头, 不像 Lyric / CoverArt / Gallery /
//   WordCard / BookRead 那样挂了 sdEnsure() 钩子 → 卡没挂时必然打不开。
//   后果不只是"显示 -- --": 时长=0 会让离线模式的"播完自动切歌"永远不触发,
//   封面信息也没有 → 播放页走"无需封面"分支, 这张专辑图就一直出不来。
//   而且这次失败之后**没人会再补解析** (resolved 保持 false, 只有下次重新打开
//   这首歌才会再试一次)。
//   → 所以这里像其它模块一样先确保卡挂载 (已挂载时立即返回, 零开销)。
// ------------------------------------------------------------
typedef bool (*MmSdEnsureFn)();
static MmSdEnsureFn g_mmSdEnsure = nullptr;
static void mmSetSdEnsure(MmSdEnsureFn f) { g_mmSdEnsure = f; }

// 依据扩展名分派解析器; 失败也返回 false, 但 info 已填默认值
static bool musicReadMeta(const char* path, MusicInfo& info) {
  memset(&info, 0, sizeof(info));

  // ★ 读文件头之前先确保卡已挂载 (空闲断电后重新上电约 0.6s; 已挂载时是立即返回)
  if (g_mmSdEnsure && !g_mmSdEnsure()) {
    Serial.printf("[曲库] SD 未就绪 → 本次不解析: %s\n", path);
    return false;
  }

  File f = stg::open(path, FILE_READ);
  if (!f) return false;

  const uint32_t fileSize = f.size();
  const char* dot = strrchr(path, '.');
  bool ok = false;

  if (dot && !strcasecmp(dot, ".mp3")) {
    uint32_t audioStart = 0;
    if (mmParseId3v2(f, info, audioStart)) { /* 有 ID3 */ }
    else audioStart = 0;                       // 无 ID3: 从头找帧
    mmMp3Duration(f, audioStart, fileSize, info);
    ok = true;
  } else if (dot && !strcasecmp(dot, ".flac")) {
    ok = mmParseFlac(f, info);
  } else if (dot && !strcasecmp(dot, ".wav")) {
    ok = mmParseWav(f, info);
  }

  f.close();
  return ok;
}

#endif  // MUSICMETA_H
