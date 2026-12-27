// ============================================================
// LiwareElectron Gen1 Standard — 图库数据层 (Gallery)
// ------------------------------------------------------------
// 职责: SD 扫描 + 图片解码 → **屏幕坐标的全屏灰度缓冲** (0=黑, 255=白)
//   本文件不碰 display / 字体 / 配色: 怎么上屏完全由 main.cpp 决定
//   (抖动网点 / 硬件 4G / 时间灰度 8·16 级, 与「封面灰度」走同一套通路)。
//
// 支持格式:
//   jpg / jpeg  TJpgDec, 支持 1/2 ~ 1/8 内置降采样 (大图先降再采样, 兼顾速度)
//   png         pngle 流式解码 (RGBA → 灰度, 透明按白底混合)
//   bmp         24/32bit, BI_RGB 未压缩 (按行 seek, 只读需要的那几行)
//
// 缩放: 等比 "contain" —— 尽量铺满 296x128, 居中留白, **不裁剪**
// 旋转: rot = 0/1/2/3 → 0 / 90 / 180 / 270 度 (顺时针)
//   ★ 旋转会交换有效宽高, 所以 fit 必须按"旋转后的尺寸"算 (见 galFitCalc),
//     否则竖图旋转 90° 之后会被压扁。
//
// 坐标约定:
//   源图 (降采样后) 尺寸 srcW x srcH, 像素 (sx, sy)
//   → 旋转到"导出图"坐标 (rx, ry)
//   → 按 16.16 定点缩放到屏幕并居中 (ox/oy)
//   ★ 用**正映射 + 填方块**而不是逆映射: TJpgDec/pngle 都是流式输出,
//     只能按源像素往外推; 每个源像素填一个"够大"的方块, 放大时才不会有空洞。
// ============================================================
#ifndef LIWARE_GALLERY_H
#define LIWARE_GALLERY_H

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <tjpgd.h>
#include <pngle.h>

// 屏幕尺寸 (rotation 3 横屏) —— 与 main.cpp 的 296x128 一致
#define GAL_W        296
#define GAL_H        128
#define GAL_MAX      1024          // 最多收录张数 (2026-10 按产品要求 64 → 1024)
                                   //   表项 ~228B × 1024 ≈ 233KB, 整块放 PSRAM
                                   //   (单块 < 2MB, 不会撞 PSRAM 最大连续块限制)
#define GAL_NAME_LEN 64
#define GAL_PATH_LEN 160
#define GAL_BPP_ROW  (GAL_W / 8)   // 1bpp 行字节数 (37)

struct GalItem {
  char     name[GAL_NAME_LEN];     // 文件名 (含扩展名)
  char     path[GAL_PATH_LEN];     // 相对挂载点路径 (SD_MMC.open 用)
  uint32_t size;                   // 字节数
};

static GalItem* g_gal      = nullptr;
static int      g_galCount = 0;

// SD 按需上电钩子 (与 CoverArt.h 同一套做法: 主循环空闲会卸载卡省电)
typedef bool (*GalSdEnsureFn)();
static GalSdEnsureFn g_galSdEnsure = nullptr;

// ==================== 格式判定 / 挂载点剥离 ====================
// 扫描阶段按扩展名收录 (大小写不敏感); 解码阶段还会用**文件头魔数**复核,
// 所以扩展名写错、.jfif/.jpe 这类 JPEG 变体也能正常显示。
static const char* galFmtOf(const char* name) {
  const char* dot = strrchr(name, '.');
  if (!dot) return nullptr;
  if (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") ||
      !strcasecmp(dot, ".jpe") || !strcasecmp(dot, ".jfif")) return "JPG";
  if (!strcasecmp(dot, ".png"))  return "PNG";
  if (!strcasecmp(dot, ".bmp"))  return "BMP";
  return nullptr;
}

// File::path() 会带挂载点前缀 (/sdcard/Picture/a.jpg) → 去掉它
static String galRelPath(const String& full) {
  const String mp = String("/sdcard");
  if (full == mp) return String("/");
  if (full.startsWith(mp + "/")) return full.substring(mp.length());
  return full;
}

// ==================== 列表缓冲 (PSRAM 优先) ====================
static bool galBufInit() {
  if (g_gal) return true;
  const size_t need = sizeof(GalItem) * (size_t)GAL_MAX;
  g_gal = (GalItem*)heap_caps_malloc(need, MALLOC_CAP_SPIRAM);
  if (g_gal) {
    Serial.printf("[图库] 列表: PSRAM (%u 字节, %d 张)\n", (unsigned)need, GAL_MAX);
  } else {                                    // PSRAM 不可用 → 退回内部堆
    g_gal = (GalItem*)malloc(need);
    Serial.printf("[图库] 列表: 内部堆 (%u 字节, PSRAM 不可用)\n", (unsigned)need);
  }
  return g_gal != nullptr;
}

// 离开图库时把列表表还给 PSRAM (1024 张 ≈ 233KB, 不该在阅读/音乐时白占)
static void galBufRelease() {
  if (g_gal) { free(g_gal); g_gal = nullptr; }
  g_galCount = 0;
  Serial.println("[图库] 列表表已释放 (PSRAM)");
}

// ==================== 扫描 ====================
static void galAdd(const char* rel, const char* name, uint32_t size) {
  if (g_galCount >= GAL_MAX) return;
  GalItem& it = g_gal[g_galCount++];
  snprintf(it.name, sizeof(it.name), "%s", name);
  snprintf(it.path, sizeof(it.path), "%s", rel);
  it.size = size;
}

static void galScanDir(const char* dir, int depth) {
  if (g_galCount >= GAL_MAX) return;

  File d = stg::open(dir);
  if (!d || !d.isDirectory()) { if (d) d.close(); return; }

  File f = d.openNextFile();
  while (f && g_galCount < GAL_MAX) {
    const String name = f.name();
    const String rel  = galRelPath(String(f.path()));

    if (f.isDirectory()) {
      if (depth > 0 && !name.startsWith(".")) galScanDir(rel.c_str(), depth - 1);
    } else if (!name.startsWith(".") && galFmtOf(name.c_str())) {
      galAdd(rel.c_str(), name.c_str(), (uint32_t)f.size());
    }
    f.close();
    f = d.openNextFile();
  }
  d.close();
}

// 扫描 /Picture (再兜底几个常见目录名 / 卡根)。返回收录张数。
static int galCmpByName(const void* a, const void* b) {
  return strcasecmp(((const GalItem*)a)->name, ((const GalItem*)b)->name);
}

static int galScan() {
  g_galCount = 0;
  if (!galBufInit()) return 0;
  if (g_galSdEnsure && !g_galSdEnsure()) {
    Serial.println("[图库] ⚠ SD 未就绪, 无法扫描");
    return 0;
  }

  galScanDir("/Picture", 3);          // 支持 /Picture/2024/xxx.jpg 这类层级
  if (!g_galCount) galScanDir("/picture", 3);
  if (!g_galCount) galScanDir("/Pictures", 3);
  if (!g_galCount) galScanDir("/Image", 3);
  if (!g_galCount) galScanDir("/", 0);

  // 按文件名排序 (2026-10: 上限提到 1024 张, 冒泡 O(n²) 最坏 52 万次比较
  // 会明显拖慢进图库, 改用 qsort; 文件名唯一, 不要求稳定排序)
  qsort(g_gal, (size_t)g_galCount, sizeof(GalItem), galCmpByName);
  return g_galCount;
}

// ==================== 几何: contain + 旋转 (16.16 定点) ====================
struct GalFit {
  int      srcW, srcH;   // 源尺寸 (JPEG 是降采样之后的尺寸)
  int      rot;          // 0..3
  int      ew, eh;       // 旋转后的有效宽高
  int      ox, oy;       // 屏幕居中偏移
  int      dw, dh;       // 屏幕上的显示宽高
  uint32_t sc;           // 缩放系数 (16.16: 源像素 → 屏幕像素)
};

static void galFitCalc(GalFit& f, int sw, int sh, int rot) {
  f.srcW = (sw > 0) ? sw : 1;
  f.srcH = (sh > 0) ? sh : 1;
  f.rot  = ((rot % 4) + 4) % 4;

  f.ew = (f.rot & 1) ? f.srcH : f.srcW;
  f.eh = (f.rot & 1) ? f.srcW : f.srcH;

  // scale = min(296/ew, 128/eh) —— 取"更小的那个"才能整体塞进屏幕
  const uint32_t sx = (uint32_t)(((uint64_t)GAL_W << 16) / (uint64_t)f.ew);
  const uint32_t sy = (uint32_t)(((uint64_t)GAL_H << 16) / (uint64_t)f.eh);
  f.sc = (sx < sy) ? sx : sy;
  if (f.sc < 1) f.sc = 1;

  f.dw = (int)(((uint64_t)f.ew * f.sc) >> 16);
  f.dh = (int)(((uint64_t)f.eh * f.sc) >> 16);
  if (f.dw < 1) f.dw = 1;
  if (f.dh < 1) f.dh = 1;
  f.ox = (GAL_W - f.dw) / 2;
  f.oy = (GAL_H - f.dh) / 2;
}

// 源像素 (sx,sy) → 屏幕填一块 (放大时填满, 缩小时至少覆盖 1 像素)
static inline void galPutPixel(uint8_t* dst, const GalFit& f, int sx, int sy, uint8_t g) {
  int rx, ry;
  switch (f.rot) {
    case 1:  rx = f.srcH - 1 - sy; ry = sx;                break;  // 90°  顺时针
    case 2:  rx = f.srcW - 1 - sx; ry = f.srcH - 1 - sy;   break;  // 180°
    case 3:  rx = sy;              ry = f.srcW - 1 - sx;   break;  // 270°
    default: rx = sx;              ry = sy;                break;  // 0°
  }
  if (rx < 0 || ry < 0) return;

  const int x0 = f.ox + (int)(((uint64_t)rx * f.sc) >> 16);
  const int y0 = f.oy + (int)(((uint64_t)ry * f.sc) >> 16);
  int x1 = f.ox + (int)(((uint64_t)(rx + 1) * f.sc) >> 16);
  int y1 = f.oy + (int)(((uint64_t)(ry + 1) * f.sc) >> 16);
  if (x1 <= x0) x1 = x0 + 1;
  if (y1 <= y0) y1 = y0 + 1;
  if (x0 >= GAL_W || y0 >= GAL_H) return;
  if (x1 > GAL_W) x1 = GAL_W;
  if (y1 > GAL_H) y1 = GAL_H;

  for (int y = y0; y < y1; y++) {
    uint8_t* p = dst + (size_t)y * GAL_W + x0;
    for (int x = x0; x < x1; x++) *p++ = g;
  }
}

// 该源行是否会有像素落到屏幕上 (BMP 按行读时用来跳过无关行)
static inline bool galRowVisible(const GalFit& f, int sy) {
  if (f.rot == 0 || f.rot == 2) {
    const int ry = (f.rot == 0) ? sy : (f.srcH - 1 - sy);
    const int y0 = f.oy + (int)(((uint64_t)ry * f.sc) >> 16);
    const int y1 = f.oy + (int)(((uint64_t)(ry + 1) * f.sc) >> 16);
    return (y1 > 0) && (y0 < GAL_H);
  }
  // rot 1/3: 源行决定的是"屏幕列"
  const int rx = (f.rot == 1) ? (f.srcH - 1 - sy) : sy;
  const int x0 = f.ox + (int)(((uint64_t)rx * f.sc) >> 16);
  const int x1 = f.ox + (int)(((uint64_t)(rx + 1) * f.sc) >> 16);
  return (x1 > 0) && (x0 < GAL_W);
}

// ==================== 解码上下文 ====================
static uint8_t* g_galDst     = nullptr;   // 目标: 全屏灰度 (296x128)
static GalFit   g_galFit;                 // 本次的 fit 参数
static int      g_galRotCur  = 0;         // 本次的旋转 (PNG 的 init 回调要用)

// 最近一次解码的**图片实际显示矩形** (屏幕坐标)
//   给 main.cpp 用: 对比度之类的处理只该作用在图片上, 不能把四周留白也拉灰。
//   解码失败 / 还没解码时全为 0。
static int g_galDispX = 0, g_galDispY = 0, g_galDispW = 0, g_galDispH = 0;

// ---- TJpgDec 工作区 (3.5KB) → PSRAM ----
static uint8_t* g_galWork = nullptr;
static bool galWorkAlloc() {
  if (g_galWork) return true;
  g_galWork = (uint8_t*)heap_caps_malloc(TJPGD_WORKSPACE_SIZE, MALLOC_CAP_SPIRAM);
  if (!g_galWork) g_galWork = (uint8_t*)malloc(TJPGD_WORKSPACE_SIZE);
  if (!g_galWork) Serial.println("[图库] ✗ TJpgDec 工作区分配失败");
  return g_galWork != nullptr;
}

// ★ 释放 TJpgDec 工作区 (2026-10-19): 离开图库时与灰度缓冲一起还回 PSRAM
static void galWorkRelease() {
  if (g_galWork) { free(g_galWork); g_galWork = nullptr; }
}

// ==================== JPEG (TJpgDec) ====================
struct GalSrc { File* f; uint32_t len, pos; };
static GalSrc g_galSrc;
static JDEC   g_galJd;

static size_t galJpegRead(JDEC* jd, uint8_t* buf, size_t n) {
  GalSrc* s = (GalSrc*)jd->device;
  if (!s || !s->f) return 0;
  if (s->pos >= s->len) return 0;
  if (n > s->len - s->pos) n = s->len - s->pos;

  if (!buf) {                       // 跳过 n 字节
    s->pos += (uint32_t)n;
    s->f->seek(s->pos);
    return n;
  }
  const int r = s->f->read(buf, n);
  if (r <= 0) return 0;
  s->pos += (uint32_t)r;
  return (size_t)r;
}

// 输出回调: 灰度块 → 逐像素正映射到屏幕
static int galJpegOut(JDEC* jd, void* bmp, JRECT* rect) {
  if (!g_galDst) return 0;
  const uint8_t* p = (const uint8_t*)bmp;
  for (uint16_t y = rect->top; y <= rect->bottom; y++)
    for (uint16_t x = rect->left; x <= rect->right; x++)
      galPutPixel(g_galDst, g_galFit, (int)x, (int)y, *p++);
  return 1;
}

static bool galDecodeJpeg(File& f, int rot, uint8_t* dst) {
  if (!galWorkAlloc()) return false;

  g_galDst = dst;
  g_galSrc.f   = &f;
  g_galSrc.len = (uint32_t)f.size();
  g_galSrc.pos = 0;
  f.seek(0);

  JRESULT r = jd_prepare(&g_galJd, galJpegRead, g_galWork, TJPGD_WORKSPACE_SIZE, &g_galSrc);
  if (r != JDR_OK) {
    Serial.printf("[图库] JPEG 头解析失败 (err=%d, %ux%u)\n", (int)r,
                  (unsigned)g_galJd.width, (unsigned)g_galJd.height);
    return false;
  }

  // 降采样档: 让降采样后的最大边仍 >= 屏幕宽 (296) —— 既不浪费也不糊。
  //   ★ 必须先定档再算 fit: fit 用的是**降采样后**的尺寸。
  int scale = 0;
  const int maxSide = ((int)g_galJd.width > (int)g_galJd.height)
                        ? (int)g_galJd.width : (int)g_galJd.height;
  while (scale < 3 && (maxSide >> (scale + 1)) >= GAL_W) scale++;

  int sw = (int)g_galJd.width  >> scale;
  int sh = (int)g_galJd.height >> scale;
  if (sw < 1) sw = 1;
  if (sh < 1) sh = 1;
  galFitCalc(g_galFit, sw, sh, rot);

  r = jd_decomp(&g_galJd, galJpegOut, (uint8_t)scale);
  if (r != JDR_OK) {
    Serial.printf("[图库] JPEG 解码失败 (err=%d)\n", (int)r);
    return false;
  }
  return true;
}

// ==================== PNG (pngle) ====================
static pngle_t* g_galPng     = nullptr;
static bool     g_galPngDone = false;

static void galPngInit(pngle_t* p, uint32_t w, uint32_t h) {
  galFitCalc(g_galFit, (int)w, (int)h, g_galRotCur);
}

static void galPngDone(pngle_t* p) { g_galPngDone = true; }

static void galPngDraw(pngle_t* p, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                       const uint8_t rgba[4]) {
  if (!g_galDst) return;
  // RGBA → 灰度; 半透明/透明按白底混合
  const uint8_t a   = rgba[3];
  const int     lum = (77 * rgba[0] + 150 * rgba[1] + 29 * rgba[2]) >> 8;
  const int     v   = (a >= 255) ? lum : ((lum * (int)a + 255 * (255 - (int)a)) / 255);
  galPutPixel(g_galDst, g_galFit, (int)x, (int)y, (uint8_t)v);
}

static bool galDecodePng(File& f, int rot, uint8_t* dst) {
  g_galDst    = dst;
  g_galRotCur = ((rot % 4) + 4) % 4;

  g_galPng = pngle_new();
  if (!g_galPng) { Serial.println("[图库] ✗ pngle 分配失败"); return false; }
  g_galPngDone = false;
  pngle_set_init_callback(g_galPng, galPngInit);
  pngle_set_draw_callback(g_galPng, galPngDraw);
  pngle_set_done_callback(g_galPng, galPngDone);

  f.seek(0);
  uint8_t  buf[1024];
  uint32_t remain = (uint32_t)f.size();
  while (!g_galPngDone && remain > 0) {
    const size_t want = (remain < sizeof(buf)) ? remain : sizeof(buf);
    const int    n    = f.read(buf, want);
    if (n <= 0) break;
    remain -= (uint32_t)n;
    if (pngle_feed(g_galPng, buf, (size_t)n) == -1) break;
  }
  const bool ok = g_galPngDone;
  pngle_destroy(g_galPng);
  g_galPng = nullptr;
  return ok;
}

// ==================== BMP (24/32bit, BI_RGB 未压缩) ====================
static inline uint16_t galRd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t galRd32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool galDecodeBmp(File& f, int rot, uint8_t* dst) {
  uint8_t hdr[54];
  f.seek(0);
  if (f.read(hdr, 54) != 54) return false;
  if (hdr[0] != 'B' || hdr[1] != 'M') return false;

  const uint32_t offBits = galRd32(hdr + 10);
  const int32_t  bw      = (int32_t)galRd32(hdr + 18);
  const int32_t  bhRaw   = (int32_t)galRd32(hdr + 22);
  const uint16_t bpp     = galRd16(hdr + 28);
  const uint32_t comp    = galRd32(hdr + 30);

  if (bpp != 24 && bpp != 32) {
    Serial.printf("[图库] BMP 只支持 24/32bit (此图 %ubit)\n", (unsigned)bpp);
    return false;
  }
  if (comp != 0) {
    Serial.printf("[图库] BMP 是压缩格式 (comp=%u), 不支持\n", (unsigned)comp);
    return false;
  }

  const int  W       = (int)(bw < 0 ? -bw : bw);
  const int  H       = (int)(bhRaw < 0 ? -bhRaw : bhRaw);
  const bool topDown = (bhRaw < 0);
  if (W <= 0 || H <= 0) return false;
  if (W > 8192) { Serial.printf("[图库] BMP 太宽 (%d), 跳过\n", W); return false; }

  const int      bpx      = bpp / 8;
  const uint32_t rowBytes = (uint32_t)(((W * bpx + 3) / 4) * 4);

  uint8_t* row = (uint8_t*)heap_caps_malloc(rowBytes, MALLOC_CAP_SPIRAM);
  if (!row) row = (uint8_t*)malloc(rowBytes);
  if (!row) { Serial.println("[图库] ✗ BMP 行缓冲分配失败"); return false; }

  g_galDst = dst;
  galFitCalc(g_galFit, W, H, rot);

  for (int sy = 0; sy < H; sy++) {
    if (!galRowVisible(g_galFit, sy)) continue;      // 缩小 / 旋转后大量行用不上
    const int      fileRow = topDown ? sy : (H - 1 - sy);
    const uint32_t off     = offBits + (uint32_t)fileRow * rowBytes;
    if (!f.seek(off)) break;
    if (f.read(row, rowBytes) != (int)rowBytes) break;

    for (int sx = 0; sx < W; sx++) {
      const uint8_t* p = row + (size_t)sx * bpx;
      const int lum = (77 * p[2] + 150 * p[1] + 29 * p[0]) >> 8;   // BGR → 灰度
      galPutPixel(g_galDst, g_galFit, sx, sy, (uint8_t)lum);
    }
  }

  free(row);
  return true;
}

// ==================== 解码入口 ====================
// 按路径解码到 dst (必须是 GAL_W*GAL_H 的灰度缓冲)。失败时 dst 保持纯白。
static bool galDecodePath(const char* path, int rot, uint8_t* dst) {
  if (!path || !dst) return false;
  memset(dst, 255, (size_t)GAL_W * GAL_H);
  g_galDispX = g_galDispY = g_galDispW = g_galDispH = 0;   // 先清, 成功后再填

  if (g_galSdEnsure && !g_galSdEnsure()) {
    Serial.println("[图库] ⚠ SD 未就绪, 跳过解码");
    return false;
  }

  File f = stg::open(path, FILE_READ);
  if (!f) { Serial.printf("[图库] 打开失败: %s\n", path); return false; }

  // ★ 先按**文件头魔数**判格式 (扩展名写错 / 大写 / .jfif 也能正确解码),
  //   魔数不认识时才退回按扩展名。
  uint8_t magic[4] = { 0, 0, 0, 0 };
  f.seek(0);
  const int mn = (int)f.read(magic, 4);
  f.seek(0);

  const char* dot = strrchr(path, '.');
  bool ok = false;
  const uint32_t t0 = millis();
  const bool isJpegMagic = (mn >= 2 && magic[0] == 0xFF && magic[1] == 0xD8);
  const bool isPngMagic  = (mn == 4 && magic[0] == 0x89 && magic[1] == 0x50 &&
                            magic[2] == 0x4E && magic[3] == 0x47);
  const bool isBmpMagic  = (mn >= 2 && magic[0] == 'B' && magic[1] == 'M');

  if (isJpegMagic) {
    ok = galDecodeJpeg(f, rot, dst);
  } else if (isPngMagic) {
    ok = galDecodePng(f, rot, dst);
  } else if (isBmpMagic) {
    ok = galDecodeBmp(f, rot, dst);
  } else if (dot && (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") ||
                     !strcasecmp(dot, ".jpe") || !strcasecmp(dot, ".jfif"))) {
    ok = galDecodeJpeg(f, rot, dst);              // 兜底: 按扩展名
  } else if (dot && !strcasecmp(dot, ".png")) {
    ok = galDecodePng(f, rot, dst);
  } else if (dot && !strcasecmp(dot, ".bmp")) {
    ok = galDecodeBmp(f, rot, dst);
  } else {
    Serial.printf("[图库] 不认识的格式: %s (魔数 %02X %02X %02X %02X)\n",
                  path, magic[0], magic[1], magic[2], magic[3]);
  }
  f.close();

  // ★ 记录图片在屏幕上的实际矩形 (对比度等处理只作用于图片, 不碰四周留白)
  if (ok) {
    g_galDispX = g_galFit.ox;
    g_galDispY = g_galFit.oy;
    g_galDispW = g_galFit.dw;
    g_galDispH = g_galFit.dh;
  }

  Serial.printf("[图库] 解码 %s (%d°): %s, %lums, 显示区 %dx%d@(%d,%d)\n",
                path, ((rot % 4) + 4) % 4 * 90,
                ok ? "成功" : "失败", (unsigned long)(millis() - t0),
                g_galDispW, g_galDispH, g_galDispX, g_galDispY);
  return ok;
}

static bool galDecode(int idx, int rot, uint8_t* dst) {
  if (idx < 0 || idx >= g_galCount) return false;
  return galDecodePath(g_gal[idx].path, rot, dst);
}

#endif  // LIWARE_GALLERY_H
