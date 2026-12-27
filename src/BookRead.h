// ============================================================
// LiwareElectron Gen1 Standard — 阅读引擎数据层 (BookRead)
// ------------------------------------------------------------
//   参考 Lite 版 (Electron/others/LiwareElectron Lite) 的阅读实现, 但针对本机
//   8MB PSRAM 重写: 页缓存固定 350 页整块放 PSRAM (Lite 需按堆碎片降级)。
//
//   三层缓存:
//     ① 页缓存 (PSRAM, 350 页 × ~564B ≈ 193KB)
//        存的是**排版结果** (7 行 × 80B 显示文本), 翻页命中 = 零 SD / 零排版。
//        窗口 = [anchor - 50, anchor + 300] (前 1/7 后 6/7, 向前读是主路径);
//        更新边界 = [anchor - 40, anchor + 280], 越界才整窗重载。
//     ② 索引缓存 (SD, /bookinfo/rd_<名字hash>_<size>_<mtime>_<字号>_v1.idx)
//        16B 头 + 5B/页 (页起始物理偏移 u32 + 行内显示行号 u8) + 章节表。
//        文件名 = 版本向量 (内容 size/mtime + 字号 + 布局版本), 任一变化自然失效,
//        不需要额外失效逻辑; 文件内容不变则索引永久复用。
//     ③ 进度 (NVS "bookrd", 键 p<文件名hash>): 打开书跳到上次页码,
//        翻页节流保存 (每 10 页) + 退出/关书强制保存。
//
//   排版: 逐字按像素宽度折行 (中文按全角 = fontH, ASCII 走 main.cpp 提供的
//   测宽回调, 与真实 u8g2 字体一致), 标点不悬挂。
//   ★ 字号 12/14/16 → 行高 13/15/18 → 每页 7/6/5 行, 索引名带字号, 切字号重建。
// ============================================================
#ifndef BOOKREAD_H
#define BOOKREAD_H

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <Preferences.h>
#include "GbkTable.h"     // ★ 2026-11-07: GB2312 → Unicode (ANSI 小说正文转码)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

namespace rd {

// 阅读区 (与 main.cpp 阅读页布局一致): 顶部 20 是顶栏, 112 以下底部状态栏
// ★ 这里用 const 而不是 #define: main.cpp 里以 rd::XXX 访问,
//   宏会被预处理器展开成 rd::20 这样的非法 token (编译报 expected unqualified-id)。
static const int RD_AREA_TOP    = 20;
static const int RD_AREA_BOTTOM = 112;
static const int RD_SCREEN_W    = 296;
static const int RD_MARGIN_X    = 4;
static const int RD_MAX_LINES   = 7;     // 12px 字号时的最大行数
static const int RD_LINE_BYTES  = 80;    // 单行显示文本上限 (UTF-8 字节)

// 页缓存窗口
static const uint16_t RD_WINDOW     = 350;
static const uint8_t  RD_BACK_RATIO = 7;    // 前 1/7 (≈50 页), 后 6/7
static const uint8_t  RD_EDGE_BACK  = 40;   // 更新边界: anchor-40
static const uint16_t RD_EDGE_FWD   = 290;  // 更新边界: anchor+290

// ★ 整窗读完后"立刻卸载 SD 断电"的钩子 (main.cpp 注入 sdForceOffNow):
//   用户要求"读完这 350 页立刻卸卡关电, 不看 60 秒空闲计时"。
static void (*g_rdSdIdleHook)() = nullptr;
static void rdSetSdIdleHook(void (*fn)()) { g_rdSdIdleHook = fn; }
// ★ 读页前"确保 SD 上电"的钩子 (main.cpp 注入 sdEnsure):
//   卡会被空闲断电, 断电后直接 open 会 "File system is not mounted" → 页面读取失败。
static bool (*g_rdSdEnsureHook)() = nullptr;
static void rdSetSdEnsureHook(bool (*fn)()) { g_rdSdEnsureHook = fn; }
static bool rdEnsureSd() { return g_rdSdEnsureHook ? g_rdSdEnsureHook() : true; }

// ★★ 2026-11-05: SD 访问锁钩子 ★★
//   页缓存现在有"后台填充任务"(Core0) 和"主循环按需读页"两条路径, 还可能撞上
//   音频解码任务 —— SD_MMC 不是线程安全的。这里注入 AudioCore 的全局 SD 锁,
//   让所有文件访问串行化。
static bool (*g_rdSdLockHook)(uint32_t ms) = nullptr;
static void (*g_rdSdUnlockHook)() = nullptr;
static void rdSetSdLockHooks(bool (*lk)(uint32_t), void (*ul)()) {
  g_rdSdLockHook = lk;
  g_rdSdUnlockHook = ul;
}
struct RdSdGuard {
  bool held;
  explicit RdSdGuard(uint32_t ms = 3000) {
    held = g_rdSdLockHook ? g_rdSdLockHook(ms) : true;
  }
  ~RdSdGuard() { if (held && g_rdSdUnlockHook) g_rdSdUnlockHook(); }
  RdSdGuard(const RdSdGuard&) = delete;
  RdSdGuard& operator=(const RdSdGuard&) = delete;
};

// ★★ 2026-10-28: 章节上限 300 → 6000 (全本显示) ★★
//   原来只收 300 章, 长篇连载 (动辄上千章) 的目录只能显示前 300 条 ——
//   用户看到的就是"目录里没有后面那些章节"。
//   Chapter = 4B(page) + 64B(title) = 68B → 6000 章约 408KB, **全部放 PSRAM**
//   (见 rdChapterEnsure), 内部 RAM 一分不占; 阅读时音频那 2.1MB 早已归还,
//   PSRAM 有 ~3.9MB 可用, 408KB 完全够。
//   ★ 章节是在建分页索引时**顺带**收集的 (本来就要顺序扫一遍文本), 提速为零成本,
//     所以不需要"只扫当前位置 ±150 章"的窗口方案 —— 直接收全本更简单也不会漏。
static const uint16_t RD_MAX_CHAPTERS = 6000;
static const uint8_t  RD_LAYOUT_VER   = 4;   // ★ v4: rdReadLine 返回长度修复后分页变化, 旧索引强制重建
static const uint32_t RD_INDEX_MAGIC  = 0x58444952u;   // 'RIDX' (小端 "RIDX" 作为 u32)

struct ReadPage {
  char    lines[RD_MAX_LINES][RD_LINE_BYTES];
  uint8_t lineCount;
};

struct Chapter {
  uint32_t page;
  char     title[64];
};

struct ReadBook {
  char     filename[96];
  char     path[160];
  uint32_t size;
  uint32_t mtime;
  uint32_t totalPages;
  uint32_t currentPage;
  uint16_t chapterCount;
  uint8_t  fontH;         // 12 / 14 / 16
  uint8_t  lineH;         // 13 / 15 / 18
  uint8_t  linesPerPage;  // 7 / 6 / 5
  uint8_t  indent;        // 0 = 不缩进 (图1 排版无缩进)
  uint8_t  enc;           // ★ 2026-11-07: 正文编码 (RD_ENC_UTF8 / RD_ENC_GBK)
};

// ★ 2026-11-07: 正文编码
#define RD_ENC_UTF8  0
#define RD_ENC_GBK   1

static ReadBook g_book;
static ReadPage* g_cache = nullptr;
static int       g_cacheSize = 0;
static uint32_t  g_cacheStart = 0, g_cacheEnd = 0;
static bool      g_cacheValid = false;
static uint32_t  g_anchor = 0;

// ★ 章节表放 PSRAM (2026-10-22: 不再常驻内部 RAM; 2026-10-28 上限提到 2000 章,
//   约 136KB —— 仍在 PSRAM, 内部 RAM 一分不占)。
//   进入阅读/建索引时 rdChapterEnsure() 分配, 退出书库 (rdReleaseCache) 时释放。
static Chapter*  g_chapters = nullptr;
static uint16_t  g_chapterN = 0;

static bool rdChapterEnsure() {
  if (g_chapters) return true;
  g_chapters = (Chapter*)heap_caps_malloc(sizeof(Chapter) * (size_t)RD_MAX_CHAPTERS, MALLOC_CAP_SPIRAM);
  if (!g_chapters) g_chapters = (Chapter*)malloc(sizeof(Chapter) * (size_t)RD_MAX_CHAPTERS);
  if (!g_chapters) Serial.println("[阅读] ✗ 章节表分配失败");
  return g_chapters != nullptr;
}

// ASCII 测宽回调 (main.cpp 用真实 u8g2 字体预计算后注入; nullptr 时按 fontH/2+1 近似)
static int (*g_asciiW)(uint8_t c) = nullptr;

// 索引构建状态 (main.cpp 用任务驱动)
static File      g_buildIn, g_buildOut;
static uint32_t  g_buildTotal = 0, g_buildDone = 0;
static uint32_t  g_buildPages = 0;
static bool      g_building = false, g_buildOk = false;
// ★ 阅读正在访问 SD (读页/重建窗口) 的标志 —— main.cpp 的 sdTick 用它判断
//   "绝对不能断电"。实测: 大书构建/读窗期间主循环 idle 60s, sdTick 直接
//   SD_MMC.end() → sdmmc_host_wait_for_event 0x107 → assert 崩溃重启。
static volatile bool g_readBusy = false;
struct RdBusyGuard {
  RdBusyGuard()  { g_readBusy = true; }
  ~RdBusyGuard() { g_readBusy = false; }
};
static uint32_t  g_buildPageStart = 0;
static uint8_t   g_buildLineOff = 0;
static uint32_t  g_buildLinesInPage = 0;
static bool      g_buildFirstLine = true;
static uint16_t  g_buildChapters = 0;
static char      g_buildIdxPath[64];

// 进度 (NVS)
static Preferences g_nv;
static bool        g_nvReady = false;
static uint32_t    g_lastSavedPage = 0xFFFFFFFFu;

// ---------------- 小工具 ----------------
static inline uint32_t rdFnv32(const char* s) {
  uint32_t h = 2166136261u;
  while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h;
}

static inline int rdUtf8Len(uint8_t c) {
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  if ((c & 0xF8) == 0xF0) return 4;
  return 1;
}

// ★ 2026-12-15: 英文断词用 (ASCII 字母或数字)
static inline bool rdIsAsciiAlnum(uint8_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

static void rdSetLayout(uint8_t fontH, uint8_t lineH, int (*asciiW)(uint8_t)) {
  g_book.fontH  = fontH;
  g_book.lineH  = lineH;
  g_book.linesPerPage = (uint8_t)((RD_AREA_BOTTOM - RD_AREA_TOP) / lineH);
  g_asciiW = asciiW;
}

static uint32_t rdLayoutTag() {
  uint32_t h = 2166136261u;
  uint8_t b[4] = { g_book.fontH, g_book.lineH, g_book.indent, RD_LAYOUT_VER };
  for (int i = 0; i < 4; i++) { h ^= b[i]; h *= 16777619u; }
  // ★ 2026-11-07: GBK(ANSI) 正文的分页与 UTF-8 不同 → tag 里掺一个标记。
  //   只让 GBK 书重建索引; UTF-8 书的旧索引继续有效 (不必全库重做)。
  if (g_book.enc == RD_ENC_GBK) { h ^= 0x47424B31u; h *= 16777619u; }
  return h;
}

// 索引文件: 文件名 hash + **内容大小** + 字号 + 布局版本
// ★ 2026-10-22 按需求去掉 mtime: FAT 的 mtime 在网络拷贝/断电后经常变化,
//   一变化索引名就不同 → 每次打开都"无有效索引 → 重新构建"。
//   现在用"文件名 hash + 字节大小"标识同一本书: 文件被替换(大小变了)才失效。
static void rdIndexPath(char* out, size_t n) {
  snprintf(out, n, "/bookinfo/rd_%08x_%u_%d_v%d.idx",
           (unsigned)rdFnv32(g_book.filename), (unsigned)g_book.size,
           (int)g_book.fontH, RD_LAYOUT_VER);
}

// ★★ 2026-11-03 新增: 删除本书的索引文件 (重置本书 / 重置缓存) ★★
//   allFonts = true  → 删本书**所有字号**的索引 (重置本书: 全量重做)
//   allFonts = false → 只删**当前字号**的索引   (重置缓存: 只重做这一份)
//   索引名 rd_<书名hash>_<size>_<fontH>_v<ver>.idx, 用前缀
//   rd_<hash>_<size>_ 就能精确圈定"本书", 不会误删别的书。
//   返回实际删除个数。
static int rdDeleteIndexFiles(bool allFonts) {
  if (g_building) { Serial.println("[阅读] 索引正在构建中, 跳过删除"); return 0; }
  if (!g_book.filename[0]) return 0;
  if (!stg::exists("/bookinfo")) return 0;

  char prefix[48];
  snprintf(prefix, sizeof(prefix), "rd_%08x_%u_",
           (unsigned)rdFnv32(g_book.filename), (unsigned)g_book.size);
  const size_t plen = strlen(prefix);

  char curName[64] = "";
  if (!allFonts) {
    rdIndexPath(curName, sizeof(curName));
    const char* b = strrchr(curName, '/');
    if (b) memmove(curName, b + 1, strlen(b + 1) + 1);
  }

  char victim[16][64];
  int vn = 0;
  File dir = stg::open("/bookinfo");
  if (dir && dir.isDirectory()) {
    for (File f = dir.openNextFile(); f && vn < 16; f = dir.openNextFile()) {
      const char* nm = f.name();
      if (nm && !f.isDirectory()) {
        const char* base = strrchr(nm, '/');
        if (base) nm = base + 1;
        const bool hit = allFonts ? (!strncmp(nm, prefix, plen))
                                  : (!strcmp(nm, curName));
        if (hit) snprintf(victim[vn++], sizeof(victim[vn]), "/bookinfo/%s", nm);
      }
      f.close();
    }
    dir.close();
  }

  int n = 0;
  for (int i = 0; i < vn; i++) if (stg::remove(victim[i])) n++;
  Serial.printf("[阅读] 删除索引 %d 个 (%s)\n", n,
                allFonts ? "本书全部字号" : "仅当前字号(缓存)");
  return n;
}

// ---------------- 折行 (按像素宽度) ----------------
static bool rdIsPunct(const char* s, int len) {
  if (len == 1) {
    char c = s[0];
    return c == '.' || c == '!' || c == '?' || c == ';' || c == ',' || c == ':' ||
           c == '"' || c == '\'' || c == ')' || c == ']' || c == '}';
  }
  if (len == 3) {
    uint32_t v = ((uint32_t)(uint8_t)s[0] << 16) | ((uint32_t)(uint8_t)s[1] << 8) | (uint32_t)(uint8_t)s[2];
    switch (v) {
      case 0xE38082: case 0xEFBC81: case 0xEFBC9F: case 0xEFBC9B: case 0xEFBC8C:
      case 0xE38081: case 0xE280A6: case 0xE3808B: case 0xE38091: case 0xE3808F:
      case 0xE2809D: case 0xE28099:
        return true;
    }
  }
  return false;
}

static int rdCharWidth(uint8_t c) {
  if (c < 0x80) return g_asciiW ? g_asciiW(c) : (g_book.fontH / 2 + 1);
  return g_book.fontH;    // 中文/日文/韩文/全角标点: 全角等宽
}

// ★ 2026-12-15: 英文断词 —— 行尾被切开的是英文单词时, 往前找空格/连字符;
//   找不到就前移 1 字符并在行尾补 '-'。由 rdWrap 置位, takeLine 消费。
static bool g_rdHyphen = false;

// 返回本显示行的结束位置 (从 start 开始, 最多 maxW 像素)
static int rdWrap(const char* s, int len, int start, int maxW) {
  g_rdHyphen = false;
  if (start >= len) return start;
  int pos = start, curW = 0;
  int lastGood = start, lastCharPos = start;
  while (pos < len) {
    int cl = rdUtf8Len((uint8_t)s[pos]);
    if (pos + cl > len) cl = len - pos;
    const int w = rdCharWidth((uint8_t)s[pos]);
    if (curW + w > maxW) break;
    curW += w;
    lastGood = pos + cl;
    lastCharPos = pos;
    pos += cl;
  }
  if (lastGood == start && pos > start) lastGood = pos;
  // 标点不悬挂: 下一字符是标点且本行还有字 → 把最后一字挪到下一行
  if (lastGood < len) {
    int cl = rdUtf8Len((uint8_t)s[lastGood]);
    if (lastGood + cl > len) cl = len - lastGood;
    if (rdIsPunct(s + lastGood, cl) && lastCharPos > start) lastGood = lastCharPos;
  }
  // ★ 2026-12-15 按需求: 英文断词。
  //   换行处前后都是 ASCII 字母/数字 (英文单词被硬切开) →
  //   往前找最近的 ' ' 或 '-', 在那里换行; 找不到就前移 1 字符并补 '-'。
  if (lastGood < len && lastGood > start &&
      rdIsAsciiAlnum((uint8_t)s[lastGood - 1]) &&
      rdIsAsciiAlnum((uint8_t)s[lastGood])) {
    int k = lastGood;
    while (k > start && s[k - 1] != ' ' && s[k - 1] != '-') k--;
    if (k > start && (s[k - 1] == ' ' || s[k - 1] == '-')) {
      lastGood = k;
    } else if (lastGood - 1 > start) {
      // ★ 2026-12-15: 把最后一个字符移到下一行开头, 空出的位置放 '-'
      //   宽度不够 (连字符比被移走的字符宽) 就继续前移, 保证行不超宽
      const int hyW = rdCharWidth((uint8_t)'-');
      int removed = 0;
      while (lastGood > start + 1) {
        lastGood--;
        removed += rdCharWidth((uint8_t)s[lastGood]);
        if (curW - removed + hyW <= maxW) break;
      }
      g_rdHyphen = true;
    }
  }
  // ★ 2026-12-16 按需求: 行内标记不能跨行 —— <sub>/<sup>/^{}/_{} 若被断点切开,
  //   渲染时 strstr 找不到闭合标签就只能显示原文。这里把断点回退到未闭合标记的起点。
  {
    int p = start;
    int open = -1;
    while (p < lastGood) {
      if (s[p] == '<' && p + 5 <= len &&
          (strncmp(s + p, "<sub>", 5) == 0 || strncmp(s + p, "<sup>", 5) == 0)) {
        open = p; p += 5; continue;
      }
      if (s[p] == '<' && p + 6 <= len &&
          (strncmp(s + p, "</sub>", 6) == 0 || strncmp(s + p, "</sup>", 6) == 0)) {
        open = -1; p += 6; continue;
      }
      if ((s[p] == '^' || s[p] == '_') && p + 1 < len && s[p + 1] == '{') {
        open = p; p += 2; continue;
      }
      if (s[p] == '}' && open >= 0) { open = -1; p++; continue; }
      p++;
    }
    if (open > start && open < lastGood) lastGood = open;
  }
  return lastGood;
}

// 读一行 (批量读 + 缺字映射)
// 映射 ——/― → "--", · → ".", 全角空格 → 空格: 都是 u8g2 内置字体缺字,
// 不映射会渲染成 "?" 或宽度错乱。索引构建与正文渲染共用这一份, 保证宽度一致。
//
// ★★ 2026-10-22: 行缓冲改为 **4KB PSRAM** (原来栈上 1152 字节) ★★
//   实测有的 TXT 整本书就一两行 (没有换行, 全靠默认折行), 1152 字节装不下
//   → 每次截断并把剩余读到行尾丢弃 → 2.1KB 的书只剩 3 页 (丢了大半内容),
//   页面还会出现 "???" 这样的残片。4KB 能覆盖正常的长段落;
//   真的超长行最后也只丢行尾 (且构建/渲染共用同一缓冲, 分页保持一致)。
static char* rdLineBuf() {
  static char* buf = nullptr;
  if (!buf) {
    buf = (char*)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (char*)malloc(4096);
  }
  return buf;
}
static const int RD_LINEBUF_CAP = 4096;

// ★★ 2026-11-07: ANSI(GBK) 正文支持 ★★
//   GBK 一个字 2 字节, 转成 UTF-8 最多 3 字节 → 输出缓冲按 1.5 倍留。
//   与 rdLineBuf 一样放 PSRAM (内部 RAM 紧张)。
static char* rdXcodeBuf() {
  static char* buf = nullptr;
  if (!buf) {
    const int cap = RD_LINEBUF_CAP * 3 / 2 + 8;
    buf = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (char*)malloc(cap);
    if (!buf) Serial.println("[阅读] ✗ 转码缓冲分配失败");
  }
  return buf;
}
static const int RD_XCODE_CAP = RD_LINEBUF_CAP * 3 / 2 + 8;

// GBK/GB2312 → UTF-8; 返回输出字节数 (不含结尾 0)
static int rdGbkToUtf8(const char* in, int inLen, char* out, int outCap) {
  int o = 0;
  for (int i = 0; i < inLen; ) {
    const uint8_t c = (uint8_t)in[i];
    if (c < 0x80) {
      if (o + 1 >= outCap) break;
      out[o++] = (char)c;
      i++;
      continue;
    }
    uint16_t uni = (uint16_t)'?';
    if (i + 1 >= inLen) break;                  // 行尾半个字 → 丢弃
    const uint8_t c2 = (uint8_t)in[i + 1];
    if (c >= 0xA1 && c <= 0xF7 && c2 >= 0xA1 && c2 <= 0xFE) {
      const uint16_t v = kGbkToUni[(size_t)(c - 0xA1) * 94 + (size_t)(c2 - 0xA1)];
      if (v) uni = v;
    }
    if (o + 3 >= outCap) break;
    if (uni < 0x80) {
      out[o++] = (char)uni;
    } else if (uni < 0x800) {
      out[o++] = (char)(0xC0 | (uni >> 6));
      out[o++] = (char)(0x80 | (uni & 0x3F));
    } else {
      out[o++] = (char)(0xE0 | (uni >> 12));
      out[o++] = (char)(0x80 | ((uni >> 6) & 0x3F));
      out[o++] = (char)(0x80 | (uni & 0x3F));
    }
    i += 2;
  }
  out[o] = '\0';
  return o;
}

// 打开书时检测正文编码:
//   · 出现非法 UTF-8 首字节/续字节 → GBK
//   · 全部合法但没有 UTF-8 汉字 (纯 ASCII 或 GBK 恰好都合法) → 纯 ASCII 视为 UTF-8,
//     否则 GBK
static uint8_t rdDetectEnc(const char* path) {
  File f = stg::open(path);
  if (!f) return RD_ENC_UTF8;
  uint8_t buf[2048];
  const size_t n = f.read(buf, sizeof(buf));
  f.close();
  if (n == 0) return RD_ENC_UTF8;

  int cjk = 0;
  bool high = false;
  for (size_t i = 0; i < n; ) {
    const uint8_t c = buf[i];
    if (c < 0x80) { i++; continue; }
    high = true;
    int len = 0;
    if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    else return RD_ENC_GBK;                    // 0x80~0xBF 作首字节 → 不是 UTF-8
    if (i + (size_t)len > n) break;            // 末尾截断, 不算错
    for (int k = 1; k < len; k++)
      if ((buf[i + k] & 0xC0) != 0x80) return RD_ENC_GBK;
    if (len == 3) {
      const uint32_t cp = ((uint32_t)(c & 0x0F) << 12) |
                          ((uint32_t)(buf[i + 1] & 0x3F) << 6) |
                          (uint32_t)(buf[i + 2] & 0x3F);
      if (cp >= 0x4E00 && cp <= 0x9FFF) cjk++;   // CJK 统一汉字
    }
    i += (size_t)len;
  }
  if (!high) return RD_ENC_UTF8;               // 纯 ASCII: 两种编码一样
  return cjk > 0 ? RD_ENC_UTF8 : RD_ENC_GBK;
}

// ★★ 2026-10-22 关键修复: 返回"本行有效字节数" (0 = 空行/EOF) ★★
//   旧实现返回的是 bool (out > 0), 而调用方 rdBuildChunk()/rdReadPageAt()
//   把返回值当 **lineLen** 用 → lineLen 恒为 1 → 每行只处理第一个字节,
//   于是页面全是 "?"、2.1KB 的书只剩 3 页 (实际只解析了几十个字节)。
//   Lite 的 idxReadLineBuf() 返回的就是长度, 这里保持一致。
// ★ 2026-11-07: utf8=false (GBK 正文) 时不做 UTF-8 标点替换/截断修正,
//   否则会把 GBK 双字节误当成 UTF-8 序列改写。
static int rdReadLine(File& f, char* buf, int cap, bool utf8 = true) {
  int total = 0;
  char chunk[256];
  while (true) {
    int n = f.read((uint8_t*)chunk, sizeof(chunk));
    if (n <= 0) break;
    char* nl = (char*)memchr(chunk, '\n', n);
    if (nl) {
      int len  = (int)(nl - chunk);
      int keep = n - len - 1;
      int take = (len < cap - 1 - total) ? len : (cap - 1 - total);
      if (take > 0) { memcpy(buf + total, chunk, take); total += take; }
      if (keep > 0) f.seek(f.position() - keep);
      break;
    }
    int take = (n < cap - 1 - total) ? n : (cap - 1 - total);
    if (take > 0) { memcpy(buf + total, chunk, take); total += take; }
    // ★★ 2026-10-22 修复: 行比缓冲还长时, 必须**继续读到行尾并丢弃**,
    //   否则下一次调用会从行中间开始读 → 后面每一行都错位, 满屏乱码。
    if (total >= cap - 1) {
      char tmp[256];
      while (true) {
        int m = f.read((uint8_t*)tmp, sizeof(tmp));
        if (m <= 0) break;
        char* p = (char*)memchr(tmp, '\n', m);
        if (p) {
          const int k = m - (int)(p - tmp) - 1;
          if (k > 0) f.seek(f.position() - k);
          break;
        }
      }
      break;
    }
  }
  int out = 0;
  if (utf8) {
    for (int i = 0; i < total; i++) {
      uint8_t c = (uint8_t)buf[i];
      if (c == '\r') continue;
      if (c == 0xE2 && i + 2 < total && (uint8_t)buf[i + 1] == 0x80 &&
          ((uint8_t)buf[i + 2] == 0x94 || (uint8_t)buf[i + 2] == 0x95)) {
        buf[out++] = '-'; buf[out++] = '-'; i += 2; continue;
      }
      if (c == 0xC2 && i + 1 < total && (uint8_t)buf[i + 1] == 0xB7) {
        buf[out++] = '.'; i += 1; continue;
      }
      if (c == 0xE3 && i + 2 < total && (uint8_t)buf[i + 1] == 0x80 && (uint8_t)buf[i + 2] == 0x80) {
        buf[out++] = ' '; i += 2; continue;
      }
      buf[out++] = (char)c;
    }
  } else {
    for (int i = 0; i < total; i++) {
      uint8_t c = (uint8_t)buf[i];
      if (c == '\r') continue;
      buf[out++] = (char)c;
    }
  }
  // 超长行被截断: 丢掉行尾半个 UTF-8 字符
  if (utf8 && total >= cap - 1) {
    int j = out;
    while (j > 0 && ((uint8_t)buf[j - 1] & 0xC0) == 0x80) j--;
    if (j > 0 && (uint8_t)buf[j - 1] >= 0xC0) {
      int need = rdUtf8Len((uint8_t)buf[j - 1]);
      if (out - (j - 1) < need) out = j - 1;
    }
  }
  buf[out] = '\0';
  return out;              // ★ 返回长度 (调用方当 lineLen 用), 不再返回 bool
}

// ---------------- 章节检测 ----------------
static bool rdIsNumeral(const char* s, int len) {
  if (len == 1 && s[0] >= '0' && s[0] <= '9') return true;
  if (len == 3) {
    uint32_t v = ((uint32_t)(uint8_t)s[0] << 16) | ((uint32_t)(uint8_t)s[1] << 8) | (uint32_t)(uint8_t)s[2];
    switch (v) {
      case 0xE99BB6: case 0xE4B880: case 0xE4BA8C: case 0xE4B889: case 0xE59B9B:
      case 0xE4BA94: case 0xE585AD: case 0xE4B883: case 0xE585AB: case 0xE4B99D:
      case 0xE58D81: case 0xE799BE: case 0xE58D83: case 0xE4B887: case 0xE4B8A4:
        return true;
    }
  }
  return false;
}

// "第X章/回/节/卷/篇/集/部" 开头的行
static bool rdIsChapter(const char* s, int len) {
  int i = 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;
  if (len - i < 3) return false;
  if ((uint8_t)s[i] != 0xE7 || (uint8_t)s[i + 1] != 0xAC || (uint8_t)s[i + 2] != 0xAC) return false;  // 第
  i += 3;
  int digits = 0;
  while (i < len) {
    int cl = rdUtf8Len((uint8_t)s[i]);
    if (i + cl > len) cl = len - i;
    if (rdIsNumeral(s + i, cl)) { digits++; i += cl; continue; }
    if (digits > 0 && cl == 3) {
      uint32_t v = ((uint32_t)(uint8_t)s[i] << 16) | ((uint32_t)(uint8_t)s[i + 1] << 8) | (uint32_t)(uint8_t)s[i + 2];
      if (v == 0xE7ABA0 || v == 0xE59B9E || v == 0xE88A82 || v == 0xE58DB7 ||
          v == 0xE7AF87 || v == 0xE99B86 || v == 0xE983A8) return true;   // 章回节卷篇集部
    }
    break;
  }
  return false;
}

// ---------------- 打开 / 索引 ----------------
static bool rdOpenBook(const char* path, const char* filename, uint32_t size, uint32_t mtime) {
  // ★★ 2026-10-22 修复: 原来这里 memset 整个 g_book, 把 readApplyFont()
  //   刚设好的排版 (fontH/lineH/linesPerPage) 一并清零 → linesPerPage=0
  //   → rdReadPageAt() 的两个循环条件 `lineCount < 0` 全不成立 → 每页都空,
  //   正文显示"页面读取失败" (实测日志: 成功0, 首行读了 56 字节却 0 行)。
  //   现在只重置"书"的信息, 排版字段保留。
  const uint8_t keepFontH = g_book.fontH;
  const uint8_t keepLineH = g_book.lineH;
  const uint8_t keepLpp   = g_book.linesPerPage;
  const uint8_t keepIndent = g_book.indent;
  memset(&g_book, 0, sizeof(g_book));
  g_book.fontH        = keepFontH;
  g_book.lineH        = keepLineH;
  g_book.linesPerPage = keepLpp;
  g_book.indent       = keepIndent;
  snprintf(g_book.filename, sizeof(g_book.filename), "%s", filename);
  snprintf(g_book.path, sizeof(g_book.path), "%s", path);
  g_book.size  = size;
  g_book.mtime = mtime;
  // ★ 2026-11-07: 自动检测正文编码 (UTF-8 / ANSI GBK)
  g_book.enc = rdDetectEnc(path);
  Serial.printf("[阅读] 正文编码: %s\n", g_book.enc == RD_ENC_GBK ? "ANSI(GBK)" : "UTF-8");
  g_chapterN = 0;
  g_cacheValid = false;
  g_cacheStart = g_cacheEnd = 0;
  g_anchor = 0;
  return true;
}

// 读取索引头与章节表; false = 需要重建
static bool rdLoadIndex() {
  if (!rdChapterEnsure()) return false;
  char path[64];
  rdIndexPath(path, sizeof(path));
  File f = stg::open(path);
  if (!f) {
    Serial.printf("[阅读] 索引不存在: %s\n", path);
    return false;
  }

  uint32_t magic = 0, tp = 0, cc = 0, tag = 0;
  if (f.read((uint8_t*)&magic, 4) != 4 || f.read((uint8_t*)&tp, 4) != 4 ||
      f.read((uint8_t*)&cc, 4) != 4 || f.read((uint8_t*)&tag, 4) != 4) {
    Serial.printf("[阅读] 索引头不完整: %s (size=%u)\n", path, (unsigned)f.size());
    f.close();
    return false;
  }
  const uint32_t fsz = f.size();
  // ★ 失败原因必须打出来, 否则只能看到"每次都在构建索引", 无从下手
  if (magic != RD_INDEX_MAGIC) {
    Serial.printf("[阅读] 索引 magic 不匹配: %08X\n", (unsigned)magic);
    f.close();
    return false;
  }
  if (tag != rdLayoutTag()) {
    Serial.printf("[阅读] 索引 tag 不匹配: %08X vs %08X (字号/缩进/版本变了)\n",
                  (unsigned)tag, (unsigned)rdLayoutTag());
    f.close();
    return false;
  }
  if (tp == 0 || 16ull + (uint64_t)tp * 5 > fsz) {
    Serial.printf("[阅读] 索引页数异常: tp=%u size=%u\n", (unsigned)tp, (unsigned)fsz);
    f.close();
    return false;
  }
  if (cc > RD_MAX_CHAPTERS) cc = RD_MAX_CHAPTERS;

  g_book.totalPages   = tp;
  g_book.chapterCount = (uint16_t)cc;
  g_chapterN = 0;

  if (cc && f.seek(16ull + (uint64_t)tp * 5)) {
    for (uint32_t i = 0; i < cc && i < RD_MAX_CHAPTERS; i++) {
      uint32_t pg = 0;
      uint8_t  tl = 0;
      if (f.read((uint8_t*)&pg, 4) != 4) break;
      if (f.read(&tl, 1) != 1) break;
      if (tl > 63) tl = 63;
      g_chapters[i].page = pg;
      g_chapters[i].title[0] = 0;
      size_t got = tl ? f.read((uint8_t*)g_chapters[i].title, tl) : 0;
      g_chapters[i].title[got] = 0;
      g_chapterN++;
    }
  }
  f.close();
  return g_book.totalPages > 0;
}

// 启动分片构建 (主循环调用; 之后由任务反复调 rdBuildChunk)
static bool rdBuildStart() {
  if (!rdChapterEnsure()) return false;
  if (!stg::exists("/bookinfo")) stg::mkdir("/bookinfo");
  g_buildIn = stg::open(g_book.path);
  if (!g_buildIn) return false;
  if (g_buildIn.size() == 0) { g_buildIn.close(); return false; }

  rdIndexPath(g_buildIdxPath, sizeof(g_buildIdxPath));
  g_buildOut = stg::open(g_buildIdxPath, FILE_WRITE);
  if (!g_buildOut) { g_buildIn.close(); return false; }

  const uint32_t magic = RD_INDEX_MAGIC, zero = 0, tag = rdLayoutTag();
  g_buildOut.write((uint8_t*)&magic, 4);
  g_buildOut.write((uint8_t*)&zero, 4);      // totalPages 占位
  g_buildOut.write((uint8_t*)&zero, 4);      // chapterCount 占位
  g_buildOut.write((uint8_t*)&tag, 4);

  g_buildTotal = g_buildIn.size();
  g_buildDone  = 0;
  g_buildPages = 0;
  g_buildLinesInPage = 0;
  g_buildFirstLine = true;
  g_buildChapters = 0;
  g_chapterN = 0;
  g_building = true;
  g_buildOk  = false;
  Serial.printf("[阅读] 开始构建索引: %s (%u 字节)\n", g_book.filename, (unsigned)g_buildTotal);
  return true;
}

// 处理一片 (~64KB), 返回 true = 全部完成
static bool rdBuildChunk() {
  if (!g_building) return true;
  const int maxW = RD_SCREEN_W - 2 * RD_MARGIN_X - (g_book.indent ? g_book.fontH * 2 : 0);
  const uint32_t chunkStart = g_buildIn.position();
  char* lineBuf = rdLineBuf();
  if (!lineBuf) return true;

  while (g_buildIn.available() && (g_buildIn.position() - chunkStart) < 65536) {
    const uint32_t lineStart = g_buildIn.position();
    int len = rdReadLine(g_buildIn, lineBuf, RD_LINEBUF_CAP, g_book.enc == RD_ENC_UTF8);
    char* lb = lineBuf;
    // ★ 2026-11-07: GBK 正文 → 先转成 UTF-8 再排版 (与读页共用同一套逻辑)
    if (g_book.enc == RD_ENC_GBK && len > 0) {
      char* xb = rdXcodeBuf();
      if (xb) { len = rdGbkToUtf8(lineBuf, len, xb, RD_XCODE_CAP); lb = xb; }
    }

    // 章节检测 (构建时顺带完成, 打开时不必再扫正文)
    if (len > 0 && g_buildChapters < RD_MAX_CHAPTERS && rdIsChapter(lb, len)) {
      Chapter& c = g_chapters[g_buildChapters];
      c.page = g_buildPages;
      snprintf(c.title, sizeof(c.title), "%s", lb);
      g_buildChapters++;
    }

    int pos = 0;
    uint8_t dispIdx = 0;
    while (pos < len) {
      const int end = rdWrap(lb, len, pos, maxW);
      if (end <= pos) break;
      if (g_buildLinesInPage == 0 && g_buildFirstLine) {
        g_buildPageStart = lineStart;
        g_buildLineOff   = dispIdx;      // 页可能从物理行中间的显示行开始
        g_buildFirstLine = false;
      }
      dispIdx++;
      g_buildLinesInPage++;
      if (g_buildLinesInPage >= g_book.linesPerPage) {
        uint8_t rec[5];
        memcpy(rec, &g_buildPageStart, 4);
        rec[4] = g_buildLineOff;
        g_buildOut.write(rec, 5);
        g_buildPages++;
        g_buildLinesInPage = 0;
        g_buildFirstLine = true;
      }
      pos = end;
    }
  }
  g_buildDone = g_buildIn.position();

  if (g_buildIn.available()) return false;   // 还有下一片

  // ---- 收尾: 补最后一页 → 回填头 → 追加章节表 ----
  if (g_buildLinesInPage > 0) {
    uint8_t rec[5];
    memcpy(rec, &g_buildPageStart, 4);
    rec[4] = g_buildLineOff;
    g_buildOut.write(rec, 5);
    g_buildPages++;
  }
  g_buildOut.seek(4);
  g_buildOut.write((uint8_t*)&g_buildPages, 4);
  uint32_t cc = g_buildChapters;
  g_buildOut.write((uint8_t*)&cc, 4);
  uint32_t tag = rdLayoutTag();
  g_buildOut.write((uint8_t*)&tag, 4);

  g_buildOut.seek(16ull + (uint64_t)g_buildPages * 5);
  for (uint16_t i = 0; i < g_buildChapters; i++) {
    g_buildOut.write((uint8_t*)&g_chapters[i].page, 4);
    uint8_t tl = 0;
    while (tl < 63 && g_chapters[i].title[tl]) tl++;
    g_buildOut.write(&tl, 1);
    g_buildOut.write((uint8_t*)g_chapters[i].title, tl);
  }
  g_buildOut.close();
  g_buildIn.close();

  g_book.totalPages   = g_buildPages;
  g_book.chapterCount = g_buildChapters;
  g_chapterN = g_buildChapters;
  g_buildDone = g_buildTotal;
  g_building = false;
  g_buildOk  = (g_buildPages > 0);
  Serial.printf("[阅读] 索引构建完成: %u 页, 章节 %u\n",
                (unsigned)g_buildPages, (unsigned)g_buildChapters);
  return true;
}

// ---------------- 页缓存 ----------------
// ★★ 2026-11-05 改成"先读当前页 ±3, 其余页后台填" ★★
//   旧实现: 进阅读页 / 跨窗口时**一次性同步读 350 页** (每页 2 次 open),
//   实测 1~2 秒, 期间界面完全不响应。现在:
//     · 同步只读 anchor±RD_FAST_SPAN 页 → 第一屏立刻能画出来;
//     · 剩下的页由 Core0 的后台任务 (rdCacheTask) 慢慢填, 不挡主循环;
//     · 用户翻到还没填的页 → 当场同步读**那一页** (几十 ms), 不再整窗重读。
static const int RD_FAST_SPAN = 3;          // 先读 ±3 页

static uint8_t*          g_cacheState = nullptr;  // 每页: 0=空 1=填充中 2=就绪
static SemaphoreHandle_t g_rdMu       = nullptr;  // 保护 g_cache / g_cacheState
static TaskHandle_t      g_rdTask     = nullptr;
static volatile bool     g_rdTaskRun  = false;

static bool rdMuTake(uint32_t ms = 2000) {
  if (!g_rdMu) return true;
  return xSemaphoreTake(g_rdMu, pdMS_TO_TICKS(ms)) == pdTRUE;
}
static void rdMuGive() { if (g_rdMu) xSemaphoreGive(g_rdMu); }

static bool rdAllocCache() {
  if (g_cache) return true;
  if (!g_rdMu) g_rdMu = xSemaphoreCreateMutex();
  const int sizes[] = { RD_WINDOW, 220, 150, 100, 70, 50 };
  for (int s : sizes) {
    void* p = heap_caps_malloc((size_t)s * sizeof(ReadPage), MALLOC_CAP_SPIRAM);
    if (!p) p = (void*)heap_caps_malloc((size_t)s * sizeof(ReadPage), MALLOC_CAP_8BIT);
    if (!p) continue;
    uint8_t* st = (uint8_t*)heap_caps_malloc((size_t)s, MALLOC_CAP_SPIRAM);
    if (!st) st = (uint8_t*)malloc((size_t)s);
    if (!st) { free(p); continue; }
    memset(st, 0, (size_t)s);
    g_cache      = (ReadPage*)p;
    g_cacheState = st;
    g_cacheSize  = s;
    g_cacheValid = false;
    Serial.printf("[阅读] 页缓存: %d 页 (%u KB, PSRAM) + 状态位 %dB\n",
                  s, (unsigned)((size_t)s * sizeof(ReadPage) / 1024), s);
    return true;
  }
  Serial.println("[阅读] ✗ 页缓存分配失败 (PSRAM 不足)");
  return false;
}

static void rdReleaseCache() {
  // ★ 先停后台填充任务 (它可能正在写 g_cache), 再释放缓冲
  g_rdTaskRun = false;
  for (int i = 0; i < 1000 && g_rdTask; i++) vTaskDelay(1);
  if (g_cache) { free(g_cache); g_cache = nullptr; Serial.println("[阅读] 页缓存已释放 (PSRAM)"); }
  if (g_cacheState) { free(g_cacheState); g_cacheState = nullptr; }
  g_cacheSize = 0;
  g_cacheValid = false;
  g_cacheStart = g_cacheEnd = 0;
  g_anchor = 0;
  // ★ 章节表 (20KB, PSRAM/内部堆) 也一起释放: 退出书库到主界面后不再需要
  if (g_chapters) { free(g_chapters); g_chapters = nullptr; }
  g_chapterN = 0;
}

// 从已定位的正文文件读一页: 第一物理行跳过 lineOffset 个显示行, 之后继续取
static bool rdReadPageAt(File& txt, uint8_t lineOffset, ReadPage& page) {
  page.lineCount = 0;
  const int maxW = RD_SCREEN_W - 2 * RD_MARGIN_X - (g_book.indent ? g_book.fontH * 2 : 0);
  const int L = g_book.linesPerPage;
  char* lineBuf = rdLineBuf();
  if (!lineBuf) return false;

  auto takeLine = [&](const char* lb, int lineLen, int& pos) -> bool {
    if (pos >= lineLen) return false;
    const int end = rdWrap(lb, lineLen, pos, maxW);
    if (end <= pos) return false;
    int clen = end - pos;
    if (clen >= RD_LINE_BYTES - 1) {
      clen = RD_LINE_BYTES - 1;
      while (clen > 0 && ((uint8_t)lb[pos + clen] & 0xC0) == 0x80) clen--;
      if (clen > 0 && (uint8_t)lb[pos + clen - 1] >= 0xC0) {
        int j = clen - 1;
        while (j > 0 && ((uint8_t)lb[pos + j - 1] & 0xC0) == 0x80) j--;
        if ((uint8_t)lb[pos + j] >= 0xC0) {
          int need = rdUtf8Len((uint8_t)lb[pos + j]);
          if (clen - j < need) clen = j;
        }
      }
      if (clen <= 0) return false;
    }
    memcpy(page.lines[page.lineCount], lb + pos, clen);
    // ★ 2026-12-15: 英文单词被硬切开且找不到空格/连字符 → 行尾补 '-' 连字符
    if (g_rdHyphen && clen < RD_LINE_BYTES - 1) {
      page.lines[page.lineCount][clen] = '-';
      clen++;
    }
    page.lines[page.lineCount][clen] = '\0';
    page.lineCount++;
    pos = end;
    return true;
  };

  char* xb = (g_book.enc == RD_ENC_GBK) ? rdXcodeBuf() : nullptr;
  // ★ 2026-11-07: GBK 正文 → 读一行转一行 (索引/页缓存里的偏移仍是原始文件偏移)
  auto readLine = [&](int& outLen) -> const char* {
    outLen = rdReadLine(txt, lineBuf, RD_LINEBUF_CAP, g_book.enc == RD_ENC_UTF8);
    if (xb && outLen > 0) {
      outLen = rdGbkToUtf8(lineBuf, outLen, xb, RD_XCODE_CAP);
      return xb;
    }
    return lineBuf;
  };

  int lineLen = 0;
  const char* lb = readLine(lineLen);
  int pos = 0;
  uint8_t skipped = 0;
  while (pos < lineLen && page.lineCount < L) {
    const int end = rdWrap(lb, lineLen, pos, maxW);
    if (end <= pos) break;
    if (skipped < lineOffset) { skipped++; pos = end; continue; }
    if (!takeLine(lb, lineLen, pos)) pos = end;
  }
  while (page.lineCount < L && txt.available()) {
    lb = readLine(lineLen);
    pos = 0;
    while (pos < lineLen && page.lineCount < L) {
      if (!takeLine(lb, lineLen, pos)) break;
    }
  }
  return page.lineCount > 0;
}

// 从 SD 读一页 —— 与 Lite 的 readPageFromSD() 相同:
//   每页 **open 索引 → seek → 读 5 字节 → close**, 再 **open 正文 → seek → 读页 → close**。
//   实测这台 SD_MMC 上"共用一个句柄连续 seek"会偶发读到错位内容 (乱码/丢页),
//   每页重新 open 虽然慢一点, 但稳定 (350 页窗口约多花 1~2s, 只在窗口重建时发生)。
static bool rdReadPageFromSD(uint32_t pageNum, ReadPage& page) {
  RdBusyGuard busy;          // ★ 期间 sdTick 绝不允许断电
  RdSdGuard   sd;            // ★ 与音频/主循环/后台填充串行化 SD 访问
  if (!sd.held) return false;
  char idxPath[64];
  rdIndexPath(idxPath, sizeof(idxPath));
  File idx = stg::open(idxPath);
  if (!idx) return false;
  if (!idx.seek(16ull + (uint64_t)pageNum * 5)) { idx.close(); return false; }
  uint32_t phy = 0;
  uint8_t  off = 0;
  if (idx.read((uint8_t*)&phy, 4) != 4 || idx.read(&off, 1) != 1) { idx.close(); return false; }
  idx.close();

  File txt = stg::open(g_book.path);
  if (!txt) return false;
  bool ok = false;
  if (txt.seek(phy)) ok = rdReadPageAt(txt, off, page);
  txt.close();
  return ok;
}

// ---------------- 后台填充任务 (Core0) ----------------
//   优先级 1 (最低): 只在主循环/音频都空闲时吃 SD 带宽, 绝不抢 UI。
//   填充顺序: 先 anchor 之后 (用户翻页的主方向), 再 anchor 之前。
static void rdCacheTask(void*) {
  Serial.printf("[阅读] 缓存填充任务启动 (Core%d)\n", xPortGetCoreID());
  while (g_rdTaskRun) {
    if (!g_cacheValid || !g_cache || !g_cacheState) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    int idx = -1;
    if (rdMuTake(100)) {
      for (uint32_t p = g_anchor + 1; p <= g_cacheEnd && idx < 0; p++) {
        if (p < g_cacheStart) continue;
        const uint32_t k = p - g_cacheStart;
        if (k < (uint32_t)g_cacheSize && g_cacheState[k] == 0) idx = (int)k;
      }
      if (idx < 0) {
        for (int32_t p = (int32_t)g_anchor - 1; p >= (int32_t)g_cacheStart; p--) {
          const uint32_t k = (uint32_t)p - g_cacheStart;
          if (k < (uint32_t)g_cacheSize && g_cacheState[k] == 0) { idx = (int)k; break; }
        }
      }
      if (idx >= 0) g_cacheState[idx] = 1;     // 占位, 主循环别抢
      rdMuGive();
    }
    if (idx < 0) { vTaskDelay(pdMS_TO_TICKS(50)); continue; }   // 窗口已填满

    const uint32_t page = g_cacheStart + (uint32_t)idx;
    ReadPage pg;
    const bool ok = rdReadPageFromSD(page, pg);
    if (!ok) memset(&pg, 0, sizeof(pg));

    if (rdMuTake(200)) {
      // ★ 期间主循环可能重设了窗口 (翻到窗口外) → 对不上就丢弃这次结果
      if (g_cacheValid && g_cacheStart + (uint32_t)idx == page) {
        g_cache[idx]      = pg;
        g_cacheState[idx] = 2;
      }
      rdMuGive();
    }
    vTaskDelay(1);
  }
  g_rdTask = nullptr;
  vTaskDelete(nullptr);
}

static void rdCacheTaskEnsure() {
  if (g_rdTask || g_rdTaskRun) return;
  g_rdTaskRun = true;
  if (xTaskCreatePinnedToCore(rdCacheTask, "rdCache", 4096, nullptr, 1, &g_rdTask, 0) != pdPASS) {
    g_rdTaskRun = false;
    g_rdTask    = nullptr;
    Serial.println("[阅读] ⚠ 缓存填充任务创建失败 (退回按需读页)");
  }
}

// 整窗重设: 以 anchor 为基准 (前 1/7 后 6/7)。
// ★ 2026-11-05: 只**同步**读 anchor±3 页, 其余交给后台任务;
//   重叠区里已就绪的页直接搬过来, 不重读。
static bool rdRebuildWindow(uint32_t anchor) {
  if (!rdEnsureSd()) return false;          // ★ 卡可能被空闲断电 → 先上电
  if (!g_cache && !rdAllocCache()) return false;
  if (g_book.totalPages == 0) return false;
  if (anchor >= g_book.totalPages) anchor = g_book.totalPages - 1;

  const int back = g_cacheSize / RD_BACK_RATIO;
  uint32_t newStart = (anchor >= (uint32_t)back) ? anchor - back : 0;
  uint32_t newEnd   = newStart + g_cacheSize - 1;
  if (newEnd >= g_book.totalPages) newEnd = g_book.totalPages - 1;

  const uint32_t ovStart = (g_cacheValid && g_cacheStart > newStart) ? g_cacheStart : newStart;
  const uint32_t ovEnd   = (g_cacheValid && g_cacheEnd < newEnd) ? g_cacheEnd : newEnd;
  const bool haveOv = g_cacheValid && ovEnd >= ovStart;

  uint32_t keptCount = 0;
  if (rdMuTake(500)) {
    // ★ 搬移重叠页 (连同状态)。按偏移方向决定遍历顺序, 避免自己覆盖自己。
    if (haveOv) {
      const bool fwd = (newStart <= g_cacheStart);   // dst >= src → 从后往前搬
      if (fwd) {
        for (uint32_t p = ovEnd + 1; p-- > ovStart; ) {
          if (p < g_cacheStart || p > g_cacheEnd) continue;
          const uint32_t dst = p - newStart, src = p - g_cacheStart;
          if (dst == src) continue;
          g_cache[dst]      = g_cache[src];
          g_cacheState[dst] = g_cacheState[src];
        }
      } else {
        for (uint32_t p = ovStart; p <= ovEnd; p++) {
          if (p < g_cacheStart || p > g_cacheEnd) continue;
          const uint32_t dst = p - newStart, src = p - g_cacheStart;
          if (dst == src) continue;
          g_cache[dst]      = g_cache[src];
          g_cacheState[dst] = g_cacheState[src];
        }
      }
      for (uint32_t p = ovStart; p <= ovEnd; p++)
        if (p >= g_cacheStart && p <= g_cacheEnd &&
            g_cacheState[p - newStart] == 2) keptCount++;
    }
    // 重叠区之外的状态一律清零 (新窗口里这些页还没读)
    for (uint32_t k = 0; k <= newEnd - newStart; k++) {
      const uint32_t p = newStart + k;
      const bool keep = haveOv && p >= ovStart && p <= ovEnd &&
                        p >= g_cacheStart && p <= g_cacheEnd;
      if (!keep) g_cacheState[k] = 0;
    }
    g_cacheStart = newStart;
    g_cacheEnd   = newEnd;
    g_cacheValid = true;
    g_anchor     = anchor;
    rdMuGive();
  }

  // ★ 只同步读"第一屏": anchor ± RD_FAST_SPAN (越界钳制)
  const uint32_t s0 = (anchor > (uint32_t)RD_FAST_SPAN) ? anchor - RD_FAST_SPAN : 0;
  uint32_t s1 = anchor + RD_FAST_SPAN;
  if (s1 >= g_book.totalPages) s1 = g_book.totalPages - 1;

  uint32_t readCount = 0, okCount = 0;
  for (uint32_t p = s0; p <= s1; p++) {
    const uint32_t k = p - g_cacheStart;
    if (k >= (uint32_t)g_cacheSize) continue;
    bool need = true;
    if (rdMuTake(200)) {
      need = (g_cacheState[k] != 2);
      if (need) g_cacheState[k] = 1;
      rdMuGive();
    }
    if (!need) continue;
    ReadPage pg;
    const bool ok = rdReadPageFromSD(p, pg);
    if (ok) okCount++;
    else    memset(&pg, 0, sizeof(pg));
    readCount++;
    if (rdMuTake(200)) {
      g_cache[k]      = pg;
      g_cacheState[k] = 2;
      rdMuGive();
    }
    if (p == anchor) {
      if (!ok) Serial.println("[阅读] ⚠ 当前页读取失败 (open/seek/read)");
      else {
        char hx[3 * 16 + 4] = { 0 };
        for (int i = 0; i < 16 && pg.lines[0][i]; i++)
          snprintf(hx + i * 3, 4, "%02X ", (uint8_t)pg.lines[0][i]);
        Serial.printf("[阅读] 当前页首行(lines=%u): %s\n", (unsigned)pg.lineCount, hx);
      }
    }
  }

  // ★ 其余页交给后台填 (不阻塞 UI)
  rdCacheTaskEnsure();

  Serial.printf("[阅读] 窗口重设: [%u..%u] anchor=%u 首屏同步读%u页(成功%u) "
                "复用%u页 → 其余后台填充\n",
                (unsigned)newStart, (unsigned)newEnd, (unsigned)anchor,
                (unsigned)readCount, (unsigned)okCount, (unsigned)keptCount);
  return true;
}

// 取一页: 命中已填页直接返回; 未填则**只读这一页** (不再整窗重读)。
static bool rdGetPage(uint32_t page, ReadPage& out) {
  if (page >= g_book.totalPages) return false;
  if (!g_cacheValid || page < g_cacheStart || page > g_cacheEnd) {
    if (!rdRebuildWindow(page)) return false;
  }
  if (page < g_cacheStart || page > g_cacheEnd) return false;

  const uint32_t idx = page - g_cacheStart;
  bool ready = false;
  if (rdMuTake(1000)) {
    if (g_cacheState[idx] == 2) { out = g_cache[idx]; ready = true; }
    else                        g_cacheState[idx] = 1;   // 占位, 后台别抢
    rdMuGive();
  }
  if (ready) return out.lineCount > 0;

  ReadPage pg;
  const bool ok = rdReadPageFromSD(page, pg);
  if (!ok) memset(&pg, 0, sizeof(pg));
  if (rdMuTake(1000)) {
    g_cache[idx]      = pg;
    g_cacheState[idx] = 2;
    rdMuGive();
  }
  out = pg;
  return out.lineCount > 0;
}

// 翻页后是否需要整窗重载 (按 anchor 的内缩边界判断)
static bool rdNeedRebuild() {
  if (!g_cacheValid) return true;
  if (g_anchor >= RD_EDGE_BACK && g_book.currentPage < g_anchor - RD_EDGE_BACK) return true;
  if (g_anchor + RD_EDGE_FWD < g_book.totalPages && g_book.currentPage > g_anchor + RD_EDGE_FWD) return true;
  return false;
}

// ★ 2026-10-23: 按"字符位置"保位用 —— 读某页在正文中的物理字节偏移 / 反查 phy 所在页
static uint32_t rdPagePhy(uint32_t page) {
  if (page >= g_book.totalPages) return 0;
  char p[64];
  rdIndexPath(p, sizeof(p));
  File f = stg::open(p);
  if (!f) return 0;
  uint32_t phy = 0;
  if (!f.seek(16ull + (uint64_t)page * 5) || f.read((uint8_t*)&phy, 4) != 4) phy = 0;
  f.close();
  return phy;
}

// ★★ 2026-11-03: 改成二分查找 ★★
//   旧实现逐页 seek+read 索引表: 实测 39471 页的书要读近 4 万次 SD,
//   耗时十几秒到几十秒, 期间没有喂看门狗 → 默认 5 秒 TWDT 直接 panic
//   重启。这就是"改字号/重新排版有概率崩溃"的主因。
//   索引里的物理偏移天然单调递增, 二分 ~16 次读取即可定位。
// ★★ 2026-11-05: 返回值改 int32_t —— 失败(索引打不开/二分读失败/一个都没匹配到)
//   返回 **-1**。原来一律返回 0, 调用方分不清"真的在第 1 页"和"查不到",
//   查不到时会把页码设成 0 (表现: 切字号后跳回开头, 而不是按比例落位)。
static int32_t rdPageForPhy(uint32_t target) {
  char p[64];
  rdIndexPath(p, sizeof(p));
  File f = stg::open(p);
  if (!f) return -1;
  const uint32_t tp = g_book.totalPages;
  if (tp == 0) { f.close(); return -1; }

  uint32_t lo = 0, hi = tp - 1, best = 0;
  bool found = false;
  uint32_t steps = 0;
  while (lo <= hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    uint32_t phy = 0;
    if (!f.seek(16ull + (uint64_t)mid * 5) || f.read((uint8_t*)&phy, 4) != 4) break;
    if (phy <= target) {
      best = mid;
      found = true;
      lo = mid + 1;
    } else {
      if (mid == 0) break;          // 防 uint 下溢死循环
      hi = mid - 1;
    }
    if ((++steps & 0x1F) == 0) esp_task_wdt_reset();
  }
  f.close();
  return found ? (int32_t)best : -1;
}

// ---------------- 进度 (NVS) ----------------
static void rdNvBegin() {
  if (g_nvReady) return;
  g_nv.begin("bookrd", false);
  g_nvReady = true;
}

static void rdProgressKey(char* out, size_t n) {
  snprintf(out, n, "p%08x", (unsigned)rdFnv32(g_book.filename));
}

// ★★ 2026-11-04 按需求重做: 进度以**卡内文件**为准 ★★
// ------------------------------------------------------------
//   旧实现只读 NVS (键 = 书名 hash, 只有页码, 没有总页数)。两个后果:
//     · 换字号/缩进后总页数变了, 但 NVS 里还是旧排版的页码 → 直接跳错位置
//       (这就是"有些书换字号后页码不对");
//     · NVS 不区分存储卡 → 换卡后仍按旧卡的页码恢复。
//   现在:
//     · 读 /Novels/Temp/<书名>.LiwareSystemFiles (格式 LWREAD1 / 文件名 /
//       当前页 / 总页数, 本来就是 readWriteProgressFiles() 写的);
//     · 文件里的总页数 != 当前 totalPages → 按比例映射:
//         newPage = page * totalPages / total
//     · 卡内没有这个文件 (新卡 / 换卡 / 第一次读) → **第 1 页**,
//       不再回退 NVS —— NVS 是跨卡的, 回退就会把别的卡的进度带进来。
// ------------------------------------------------------------
static bool rdProgressReadCard(uint32_t* page, uint32_t* total) {
  *page = 0;
  *total = 0;
  if (!g_book.filename[0]) return false;
  if (!rdEnsureSd()) return false;
  char path[200];
  snprintf(path, sizeof(path), "/Novels/Temp/%s.LiwareSystemFiles", g_book.filename);
  File f = stg::open(path);
  if (!f) return false;

  char line[192];
  int  ln = 0;
  uint32_t pg = 0, tp = 0;
  bool ok = false;
  while (f.available() && ln < 8) {
    const size_t n = f.readBytesUntil('\n', line, sizeof(line) - 1);
    line[n] = 0;
    size_t e = n;
    while (e > 0 && (line[e - 1] == '\r' || line[e - 1] == ' ' || line[e - 1] == '\t')) line[--e] = 0;
    if (ln == 1) {                          // 第二行必须是本书文件名
      if (strcmp(line, g_book.filename) != 0) { f.close(); return false; }
    } else if (ln == 2) {
      pg = (uint32_t)strtoul(line, nullptr, 10);
    } else if (ln == 3) {
      tp = (uint32_t)strtoul(line, nullptr, 10);
      ok = true;
    }
    ln++;
  }
  f.close();
  if (!ok) return false;
  *page = pg;
  *total = tp;
  return true;
}

static void rdProgressLoad() {
  uint32_t page = 0, total = 0;
  const bool haveFile = rdProgressReadCard(&page, &total);

  if (!haveFile) {
    g_book.currentPage = 0;
    g_lastSavedPage    = 0;
    Serial.printf("[阅读] 卡内无进度文件 → 从第 1 页开始: %s\n", g_book.filename);
    return;
  }

  // ★ 总页数变了 = 字号/缩进/排版版本变了 → 按比例换算到当前排版
  if (total > 0 && g_book.totalPages > 0 && total != g_book.totalPages) {
    uint64_t np = (uint64_t)page * g_book.totalPages / total;
    if (np >= g_book.totalPages) np = g_book.totalPages - 1;
    Serial.printf("[阅读] 排版变化(总页数 %u→%u): 第 %u 页 → 第 %u 页\n",
                  (unsigned)total, (unsigned)g_book.totalPages,
                  (unsigned)(page + 1), (unsigned)(np + 1));
    page = (uint32_t)np;
  }
  if (g_book.totalPages && page >= g_book.totalPages) page = g_book.totalPages - 1;

  g_book.currentPage = page;
  g_lastSavedPage    = page;
  Serial.printf("[阅读] 进度(卡内): %s → 第 %u/%u 页\n", g_book.filename,
                (unsigned)(g_book.currentPage + 1), (unsigned)g_book.totalPages);
}

static void rdProgressSave(bool force = false) {
  rdNvBegin();
  if (!force && g_book.currentPage == g_lastSavedPage) return;
  // ★ 2026-10-22: 不再每翻一页写一次 NVS (flash 磨损) ——
  //   真正的持久化由 main.cpp 的进度链控制:
  //     · 每 50 页 → RTCRAM (深睡保持)
  //     · 每 100 页 → 带书名写一次 NVS
  //     · 休眠 / 退出阅读 / 重新排版 → force=true 强制写
  if (force) {
    char k[16];
    rdProgressKey(k, sizeof(k));
    g_nv.putUInt(k, g_book.currentPage);
  }
  g_lastSavedPage = g_book.currentPage;
}

// ★★ 2026-11-03 新增: 清除本书进度 (重置本书 → 从首页开始) ★★
static void rdProgressClear() {
  rdNvBegin();
  char k[16];
  rdProgressKey(k, sizeof(k));
  g_nv.remove(k);
  // ★ 2026-11-04: 卡内进度文件现在是读进度的唯一来源 —— 不清掉它,
  //   "重置本书"之后重新打开又会按旧文件跳回原页码。
  if (g_book.filename[0] && rdEnsureSd()) {
    char path[200];
    snprintf(path, sizeof(path), "/Novels/Temp/%s.LiwareSystemFiles", g_book.filename);
    if (stg::exists(path)) stg::remove(path);
  }
  g_book.currentPage = 0;
  g_lastSavedPage    = 0;
  Serial.printf("[阅读] 已清除本书进度 (NVS + 卡内文件): %s\n", g_book.filename);
}

// ---------------- 章节 ----------------
static const char* rdChapterAt(uint32_t page) {
  if (!g_chapters) return nullptr;
  const char* t = nullptr;
  for (uint16_t i = 0; i < g_chapterN; i++) {
    if (g_chapters[i].page <= page) t = g_chapters[i].title;
    else break;
  }
  return t;
}

}  // namespace rd

#endif  // BOOKREAD_H
