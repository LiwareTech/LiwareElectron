// ============================================================
// LiwareElectron Gen1 Standard — 音乐内嵌封面解码 (CoverArt)
// ------------------------------------------------------------
// 流程:
//   1) 依据 MusicInfo 记录的 coverOff/Len, 从音乐文件里**流式**读图;
//   2) JPEG → TJpgDec (灰度输出 JD_FORMAT=2, 用内置 1/2/4/8 降采样先缩到
//             接近目标尺寸, 再就近采样到 COVER_W x COVER_H);
//      PNG  → pngle 流式解码, RGBA→灰度(透明按白底混合);
//   3) 得到 8bit 灰度缓冲 g_coverGray;
//   4) Bayer 抖动成 1bit 位图 g_coverBits, 供 display.drawBitmap 直接绘制:
//        fine=false → 2x2 Bayer (4 级灰度, 快, 切歌时的**局刷**用)
//        fine=true  → 4x4 Bayer (16 级灰度, 细, 停留 3s 后的**全刷**用)
//
// 屏幕是黑白电子纸, "灰度"是用抖动点阵模拟出来的。
// ============================================================
#ifndef COVERART_H
#define COVERART_H

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>   // heap_caps_malloc: 优先把大缓冲放进 PSRAM
#include <tjpgd.h>
#include <pngle.h>
#include "MusicMeta.h"

// 封面显示尺寸 (正方形) 与位图行跨距 (按字节对齐)
#define COVER_W       100
#define COVER_H       100
#define COVER_STRIDE  ((COVER_W + 7) / 8)      // 100 → 13 字节/行

// 两块缓冲的字节数 (100x100 灰度 = 10000 B, 抖动位图 = 1300 B)
#define COVER_GRAY_LEN  ((size_t)COVER_W * COVER_H)
#define COVER_BITS_LEN  ((size_t)COVER_STRIDE * COVER_H)

// ★ 缓冲优先放 **PSRAM** (板载 ESP-PSRAM64, 8MB), 拿不到就自动退回内部堆。
//   这样蓝牙协议栈与内部堆不会被封面解码挤爆; 后续音频数据也照这个模式放。
static uint8_t* g_coverGray = nullptr;       // 8bit 灰度
static uint8_t* g_coverBits = nullptr;       // 1bit 抖动结果

// ★★ SD 按需上电钩子 (2026-10-14) ★★
//   本文件是**直接** SD_MMC.open 的, 不经过 main.cpp 的 sdEnsure()。
//   而主循环现在会在空闲时把 SD 卡卸载并断电省电 (见 sdTick),
//   所以每次解码封面之前必须先确保卡是挂载状态, 否则会静默失败 (封面空白)。
typedef bool (*CoverSdEnsureFn)();
static CoverSdEnsureFn g_coverSdEnsure = nullptr;

// ★ 统一入口: 卡没挂就先按需上电 (2026-10-28)
//   封面缓存三兄弟 (exists / save / load) 原来都没走这个钩子 —— 曲库页空闲 60s
//   断电后, "预解码封面写 temp" 与 "读回 temp" 会静默失败 (表现为封面永远要现解,
//   或者刚生成的缓存读不出来), 而 coverDecode 本身是有钩子的, 所以现象很隐蔽。
static inline bool coverSdReady() {
  return (g_coverSdEnsure == nullptr) ? true : g_coverSdEnsure();
}

static bool coverBufInit() {
  if (g_coverGray && g_coverBits) return true;

  g_coverGray = (uint8_t*)heap_caps_malloc(COVER_GRAY_LEN, MALLOC_CAP_SPIRAM);
  g_coverBits = (uint8_t*)heap_caps_malloc(COVER_BITS_LEN, MALLOC_CAP_SPIRAM);

  if (!g_coverGray || !g_coverBits) {              // PSRAM 不可用 → 退回内部堆
    if (g_coverGray) { free(g_coverGray); g_coverGray = nullptr; }
    if (g_coverBits) { free(g_coverBits); g_coverBits = nullptr; }
    g_coverGray = (uint8_t*)malloc(COVER_GRAY_LEN);
    g_coverBits = (uint8_t*)malloc(COVER_BITS_LEN);
    Serial.println("[封面] 缓冲: 内部堆 (PSRAM 不可用)");
  } else {
    Serial.println("[封面] 缓冲: PSRAM");
  }

  if (g_coverGray) memset(g_coverGray, 255, COVER_GRAY_LEN);
  if (g_coverBits) memset(g_coverBits, 0,   COVER_BITS_LEN);
  return g_coverGray && g_coverBits;
}

// ==================== JPEG (TJpgDec) ====================
struct CoverSrc {
  File*    f;
  uint32_t base;     // 封面数据在文件中的起始偏移
  uint32_t len;      // 封面数据总长
  uint32_t pos;      // 已消费字节
  uint16_t srcW;     // 解码后的实际宽 (降采样后)
  uint16_t srcH;
};

static CoverSrc g_csrc;
static JDEC     g_jd;
// ★ TJpgDec 工作区 3.5KB → **PSRAM** (内部 RAM 要留给蓝牙栈: A2DP 建链时
//   Bluedroid 要 malloc 一批 hash_map 条目, 拿不到就直接断言重启)。
static uint8_t* g_tjWork = nullptr;

static bool coverWorkAlloc() {
  if (g_tjWork) return true;
  g_tjWork = (uint8_t*)heap_caps_malloc(TJPGD_WORKSPACE_SIZE, MALLOC_CAP_SPIRAM);
  if (!g_tjWork) g_tjWork = (uint8_t*)malloc(TJPGD_WORKSPACE_SIZE);
  Serial.printf("[封面] TJpgDec 工作区 %u 字节 → %s\n",
                (unsigned)TJPGD_WORKSPACE_SIZE, g_tjWork ? "PSRAM" : "分配失败");
  return g_tjWork != nullptr;
}

// TJpgDec 输入回调: 只在 [base, base+len) 区间内取数据
static size_t caRead(JDEC* jd, uint8_t* buf, size_t ndata) {
  CoverSrc* s = (CoverSrc*)jd->device;
  if (s->pos >= s->len) return 0;
  if (ndata > s->len - s->pos) ndata = s->len - s->pos;

  if (!buf) {                          // 跳过 ndata 字节
    s->pos += (uint32_t)ndata;
    s->f->seek(s->base + s->pos);
    return ndata;
  }
  const int n = s->f->read(buf, ndata);
  if (n > 0) s->pos += (uint32_t)n;
  return (n > 0) ? (size_t)n : 0;
}

// TJpgDec 输出回调: 灰度像素 → 就近采样写入 g_coverGray
static int caDraw(JDEC* jd, void* bitmap, JRECT* rect) {
  CoverSrc* s = (CoverSrc*)jd->device;
  const uint8_t* p = (const uint8_t*)bitmap;

  for (uint16_t y = rect->top; y <= rect->bottom; y++) {
    const int dy = (int)y * COVER_H / s->srcH;
    for (uint16_t x = rect->left; x <= rect->right; x++) {
      const int dx = (int)x * COVER_W / s->srcW;
      if (dx >= 0 && dx < COVER_W && dy >= 0 && dy < COVER_H)
        g_coverGray[dy * COVER_W + dx] = *p;
      p++;
    }
  }
  return 1;
}

// ==================== PNG (pngle) ====================
static pngle_t* g_pngle   = nullptr;
static bool     g_pngDone = false;
static uint16_t g_pngW = 1, g_pngH = 1;

static void caPngInit(pngle_t* p, uint32_t w, uint32_t h) {
  g_pngW = (w > 0) ? (uint16_t)w : 1;
  g_pngH = (h > 0) ? (uint16_t)h : 1;
}
static void caPngDone(pngle_t* p) { g_pngDone = true; }

static void caPngDraw(pngle_t* p, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      const uint8_t rgba[4]) {
  // RGBA → 灰度; 半透明/透明部分与白色背景混合
  const uint8_t a   = rgba[3];
  const int     lum = (77 * rgba[0] + 150 * rgba[1] + 29 * rgba[2]) >> 8;
  const int     v   = (a >= 255) ? lum : ((lum * a + 255 * (255 - a)) / 255);

  const int dx = (int)x * COVER_W / g_pngW;
  const int dy = (int)y * COVER_H / g_pngH;
  if (dx >= 0 && dx < COVER_W && dy >= 0 && dy < COVER_H)
    g_coverGray[dy * COVER_W + dx] = (uint8_t)v;
}

// ==================== 解码入口 ====================
// 成功返回 true 并填好 g_coverGray; 失败则 g_coverGray 保持纯白
static bool coverDecode(const char* path, const MusicInfo& info) {
  if (!coverBufInit()) return false;
  // ★ 卡可能已被空闲断电 → 先按需上电挂载 (失败就直接退出, 别去 open 一个没挂载的卷)
  if (g_coverSdEnsure && !g_coverSdEnsure()) {
    Serial.println("[封面] ⚠ SD 未就绪, 跳过封面解码");
    return false;
  }
  memset(g_coverGray, 255, COVER_GRAY_LEN);            // 默认白底
  if (!info.hasCover || info.coverFmt == 2) return false;

  File f = stg::open(path, FILE_READ);
  if (!f) return false;

  bool ok = false;

  if (info.coverFmt == 0) {                            // ---------- JPEG ----------
    g_csrc.f    = &f;
    g_csrc.base = info.coverOff;
    g_csrc.len  = info.coverLen;
    g_csrc.pos  = 0;
    f.seek(info.coverOff);

    if (!coverWorkAlloc()) { f.close(); return false; }
    JRESULT r = jd_prepare(&g_jd, caRead, g_tjWork, TJPGD_WORKSPACE_SIZE, &g_csrc);
    if (r == JDR_OK) {
      // 用内置降采样先把尺寸压到 >= COVER_W 的最小一档, 再就近采样, 兼顾速度与画质
      int scale = 0;
      uint16_t w = g_jd.width, h = g_jd.height;
      while (scale < 3 && (w >> (scale + 1)) >= COVER_W) scale++;

      g_csrc.srcW = (uint16_t)(w >> scale);
      g_csrc.srcH = (uint16_t)(h >> scale);
      if (g_csrc.srcW == 0) g_csrc.srcW = 1;
      if (g_csrc.srcH == 0) g_csrc.srcH = 1;

      r = jd_decomp(&g_jd, caDraw, (uint8_t)scale);
      ok = (r == JDR_OK);
    }
  } else {                                             // ---------- PNG ----------
    g_pngle = pngle_new();
    if (g_pngle) {
      g_pngDone = false;
      g_pngW = g_pngH = 1;
      pngle_set_init_callback(g_pngle, caPngInit);
      pngle_set_draw_callback(g_pngle, caPngDraw);
      pngle_set_done_callback(g_pngle, caPngDone);

      f.seek(info.coverOff);
      uint8_t  buf[1024];
      uint32_t remain = info.coverLen;
      while (!g_pngDone && remain > 0) {
        const size_t want = (remain < sizeof(buf)) ? remain : sizeof(buf);
        const int    n    = f.read(buf, want);
        if (n <= 0) break;
        remain -= (uint32_t)n;
        if (pngle_feed(g_pngle, buf, (size_t)n) == -1) break;
      }
      ok = g_pngDone;
      pngle_destroy(g_pngle);
      g_pngle = nullptr;
    }
  }

  f.close();
  return ok;
}

// ==================== 抖动成 1bit 位图 ====================
static const uint8_t BAYER2[2][2] = { { 0, 2 }, { 3, 1 } };
static const uint8_t BAYER4[4][4] = {
  {  0,  8,  2, 10 },
  { 12,  4, 14,  6 },
  {  3, 11,  1,  9 },
  { 15,  7, 13,  5 }
};

// fine = false : 2x2 Bayer → 4 级灰度 (快, 局刷)
// fine = true  : 4x4 Bayer → 16 级灰度 (细, 全刷)
//
// ★ 方向 (易错): g_coverGray 里 0=黑 / 255=白, 而这里的 1 表示**落墨**
//   (drawBitmap 用墨色画"1"位)。所以必须先取反: 越黑(g 越小) → ink 越大
//   → 越容易超过阈值 → 越容易落墨。直接拿 g 去比阈值会让整张封面反色。
static void coverBuildBits(bool fine) {
  if (!coverBufInit()) return;
  memset(g_coverBits, 0, COVER_BITS_LEN);

  for (int y = 0; y < COVER_H; y++) {
    for (int x = 0; x < COVER_W; x++) {
      const uint8_t g   = g_coverGray[y * COVER_W + x];   // 0=黑 .. 255=白
      const uint8_t ink = (uint8_t)(255 - g);             // 0=白(不落墨) .. 255=满墨
      const bool    on  = fine ? ((ink >> 4) > BAYER4[y & 3][x & 3])
                               : ((ink >> 6) > BAYER2[y & 1][x & 1]);
      if (on) g_coverBits[y * COVER_STRIDE + (x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
    }
  }
}

// ==================== 预解码缓存 (2026-10-19 按需求) ====================
//   目的: 切歌时不再重新解码 JPEG/PNG —— 直接把已经缩放到 COVER_W x COVER_H 的
//   8bit 灰度读回来 (10KB), 省掉这一段的 SD 读 + 解码耗时。
//   位置: /Music/temp/<相对路径派生名>.LiwareSystemFile
//     · 子目录用 '_' 连起来, 避免 temp 里再建层级;
//     · 扩展名换成 .LiwareSystemFile, 于是不会被曲库扫描当成音频。
//
//   文件格式 (二进制, 小端):
//     "LGRAY1\n"              8 字节魔数
//     album\0 artist\0        两段 UTF-8 (空串就是一个 \0)
//     uint16 w, uint16 h      应为 COVER_W x COVER_H
//     w*h 字节灰度             0=黑 255=白
//   ★ 头里的专辑/歌手只用于核对该缓存属于这首; 真正的元数据仍以 FlieCache 为准。

// /Music/A/B/x.flac  →  /Music/temp/A_B_x.LiwareSystemFile
//   派生不出名字时 out 置空串 (调用方据此跳过)。
static void coverTempPath(const char* audioPath, char* out, size_t n) {
  if (!out || n == 0) return;
  out[0] = 0;
  if (!audioPath || !audioPath[0]) return;

  const char* p = audioPath;
  const char* m = strstr(p, "Music/");       // 去掉挂载点/目录前缀
  if (m) p = m + 6;
  else if (*p == '/') p++;

  const char* dot = strrchr(p, '.');
  const size_t len = dot ? (size_t)(dot - p) : strlen(p);
  if (len == 0) return;

  char base[120];
  size_t o = 0;
  for (size_t i = 0; i < len && o + 1 < sizeof(base); i++) {
    char c = p[i];
    if (c == '/' || c == '\\') c = '_';
    base[o++] = c;
  }
  base[o] = 0;
  if (o == 0) return;
  snprintf(out, n, "/Music/temp/%s.LiwareSystemFile", base);
}

static bool coverTempExists(const char* audioPath) {
  char path[200];
  coverTempPath(audioPath, path, sizeof(path));
  if (!path[0]) return false;
  if (!coverSdReady()) return false;               // ★ 卡没挂 → 当作"没有缓存"
  return stg::exists(path);
}

// 把当前 g_coverGray 落盘 (info 里的专辑/歌手一起写进去做核对)
static bool coverTempSave(const char* audioPath, const MusicInfo& info) {
  if (!coverBufInit() || !g_coverGray) return false;
  char path[200];
  coverTempPath(audioPath, path, sizeof(path));
  if (!path[0]) return false;
  if (!coverSdReady()) return false;               // ★ 卡没挂 → 放弃这次落盘

  if (!stg::exists("/Music/temp")) stg::mkdir("/Music/temp");

  File f = stg::open(path, FILE_WRITE);
  if (!f) { Serial.printf("[封面] ⚠ 写缓存失败: %s\n", path); return false; }

  f.write((const uint8_t*)"LGRAY1\n", 8);
  const char* al = info.album[0]  ? info.album  : "";
  const char* ar = info.artist[0] ? info.artist : "";
  f.write((const uint8_t*)al, strlen(al) + 1);
  f.write((const uint8_t*)ar, strlen(ar) + 1);
  const uint8_t hdr[4] = {
    (uint8_t)(COVER_W & 0xFF), (uint8_t)((COVER_W >> 8) & 0xFF),
    (uint8_t)(COVER_H & 0xFF), (uint8_t)((COVER_H >> 8) & 0xFF)
  };
  f.write(hdr, 4);
  f.write(g_coverGray, COVER_GRAY_LEN);
  f.close();
  return true;
}

// 读回 g_coverGray。格式/尺寸不对就返回 false (调用方会退回真解码)。
static bool coverTempLoad(const char* audioPath) {
  if (!coverBufInit() || !g_coverGray) return false;
  char path[200];
  coverTempPath(audioPath, path, sizeof(path));
  if (!path[0]) return false;

  // ★ 先判断存在再 open (2026-10-19): 缓存还没生成时直接 SD_MMC.open 会让 VFS
  //   打一条 "[E][vfs_api.cpp] ... does not exist, no permits for creation",
  //   看起来像出错, 其实只是"首次还没缓存"。exists 是纯 stat, 便宜。
  if (!coverSdReady()) return false;               // ★ 卡没挂 → 缓存读不到, 让调用方去解码
  if (!stg::exists(path)) return false;

  File f = stg::open(path, FILE_READ);
  if (!f) return false;

  bool ok = false;
  do {
    char magic[8];
    if (f.read((uint8_t*)magic, 8) != 8) break;
    if (memcmp(magic, "LGRAY1\n", 7) != 0) break;

    // 跳过 album\0 artist\0
    bool bad = false;
    for (int i = 0; i < 2 && !bad; i++) {
      bool term = false;
      while (f.available()) { if (f.read() == 0) { term = true; break; } }
      if (!term) bad = true;
    }
    if (bad) break;

    uint8_t hdr[4] = { 0, 0, 0, 0 };
    if (f.read(hdr, 4) != 4) break;
    const int w = hdr[0] | (hdr[1] << 8);
    const int h = hdr[2] | (hdr[3] << 8);
    if (w != COVER_W || h != COVER_H) break;

    if (f.read(g_coverGray, COVER_GRAY_LEN) != (int)COVER_GRAY_LEN) break;
    ok = true;
  } while (0);

  f.close();
  return ok;
}

#endif  // COVERART_H
