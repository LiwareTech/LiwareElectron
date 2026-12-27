// ============================================================
// LiwareElectron Gen1 Standard — LRC 歌词引擎
// ------------------------------------------------------------
// 文件位置: /Music/【歌曲同名】.lrc   (与音频文件同目录、同主名)
//
// 支持:
//   · [mm:ss.xx] / [mm:ss.xxx] / [mm:ss] 三种时间戳; 一行可挂多个时间戳
//   · 分词分页: 每页最多 LYR_ROWS 行, **不切断"密集组"**
//   · 密集组 = 连续若干句, 首句到末句时间跨度 < LYR_DENSE_MS (1500ms)
//       - 组内句数 ≤ LYR_ROWS: 正常排页, 只是竖条会跨多行 (双语歌词天然如此)
//       - 组内句数 >  LYR_ROWS: 该组**独占一页**, 显示为
//             首句 / 次句 / …… / 倒数第二句 / 末句, 竖条跨满 5 行
//   · 延迟补偿: 按"已播 + **实测局刷耗时**"取当前句, 画面就能在听到该句之前切好。
//     ★ 局刷耗时不再写死: 开机时实测 (见 main.cpp 的 GatedDisplay 计时), 之后每次
//       真实刷新还会继续校准 —— 同型号不同批次、不同温度的面板都能自己对上。
//     歌词一律走局刷, 不用全刷。
//
// ★ 全部歌词缓冲放 PSRAM (LYR_MAX × sizeof(LyricLine) ≈ 30KB), 不占内部 RAM。
// ============================================================
#ifndef LYRIC_H
#define LYRIC_H

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>

#define LYR_ROWS       5                                    // 播放页歌词可见行数
#define LYR_MAX        400                                  // 最多句数
#define LYR_TEXT_LEN   72                                   // 单句最大字节 (UTF-8)
#define LYR_DENSE_MS   1500u                                // 密集组判定: 首末跨度阈值
#define LYR_LEAD_MS    1230u                                // 局刷耗时的**兜底**值 (实测见 g_lyrLeadMs)
#define LYR_FULL_MS    3460u                                // 全刷耗时的兜底值 (实测见 g_lyrFullMs)
#define LYR_DELAY_MAX  5000                                 // 手动微调上限 (±ms)
#define LYR_DELAY_STEP 50                                   // 每次调整步进 (ms)

// ★★ 长句自动换行 (2026-10-19 按需求) ★★
//   歌词区可用宽度 = 296 - 左 14 - 右 6 = 276px。超过这个宽度的句子会**折成 2 行**,
//   而不是被截断成省略号; 分页也改成按"显示行"累加 (见 lyrBuildPages)。
//   宽度必须由 main.cpp 注入 (本文件不依赖字体库):
#define LYR_TEXT_W     276

typedef int (*LyrMeasureFn)(const char*);
static LyrMeasureFn g_lyrMeasure = nullptr;
static inline void lyrSetMeasure(LyrMeasureFn fn) { g_lyrMeasure = fn; }
// 没注入时按"每个字符 12px"粗估 (仅兜底, 正常运行时都会注入)
static inline int lyrWidth(const char* s) {
  if (!s) return 0;
  return g_lyrMeasure ? g_lyrMeasure(s) : (int)strlen(s) * 12;
}
// ★★ 同步基准 (2026-10-09 固化) ★★
//   这份 -1500ms 是**屏幕侧**的固有偏差 (音频从解码到出声有延迟, 而取句时间是按
//   解码产出帧数算的; 再加上电子纸局刷本身要 ~1.2s), 与具体歌曲无关 ——
//   所以它不该让用户去调: 实测以前必须把偏移按到 -1500ms, 画面才对得上。
//       最终取句位置 = 已播 + g_lyrLeadMs(实测局刷耗时) + LYR_SYNC_BASELINE_MS + 用户偏移
//   ★ 用户偏移 (g_lyricDelayMs = 屏幕上显示、也是写进存档的那个数) 以本基准为准:
//       0 = 不需要额外微调 (屏幕不显示偏移提示)。
#define LYR_SYNC_BASELINE_MS  (-1500)
#define LYR_DELAY_DEFAULT_MS  0          // 没有存档 → 用户偏移 0 (基准已内置在上面)
#define LYR_SYNC_PATH  "/Music/LyricSync.LiwareSystemFile"  // 各歌词的同步延迟存档

// ============================================================
// ★★ SD 互斥钩子 (2026-10-13 新增 —— 修"歌词页按 UP/DN 死机") ★★
// ------------------------------------------------------------
//   本文件要读 /Music/*.lrc, 还要**写** /Music/LyricSync.LiwareSystemFile。
//   而播放时音频任务 (FLAC 的预读任务 / MP3·WAV 的解码任务) 也在读同一张卡 ——
//   SD_MMC **不是线程安全的**: 两个任务同时下发 sdmmc 传输, 实测就是
//   "在歌词页按 UP/DN 直接死机"(sdmmc_read_blocks failed / 断言重启)。
//   Lyric.h 不该依赖 AudioCore, 所以这里只留两个函数指针, 由 main.cpp 在
//   setup() 里注入 ac::sdLock / ac::sdUnlock。**没注入时退化为老行为 (不加锁)**。
// ============================================================
typedef bool (*LyrSdLockFn)(uint32_t timeoutMs);
typedef void (*LyrSdUnlockFn)();

static LyrSdLockFn   g_lyrSdLock   = nullptr;
static LyrSdUnlockFn g_lyrSdUnlock = nullptr;

static inline void lyrSetSdGuard(LyrSdLockFn lockFn, LyrSdUnlockFn unlockFn) {
  g_lyrSdLock   = lockFn;
  g_lyrSdUnlock = unlockFn;
}

// ★★ SD 按需上电钩子 (2026-10-14) ★★
//   主循环现在会在空闲时把 SD 卡卸载并断电省电 (见 main.cpp 的 sdTick),
//   而本文件是**直接** SD_MMC.open 的 → 每次访问前都必须先确保卡已挂载,
//   否则 .lrc 会静默读不到 (表现为"有歌词文件却不显示")。
typedef bool (*LyrSdEnsureFn)();
static LyrSdEnsureFn g_lyrSdEnsure = nullptr;
static inline void lyrSetSdEnsure(LyrSdEnsureFn f) { g_lyrSdEnsure = f; }
static inline bool lyrEnsureSd() { return g_lyrSdEnsure ? g_lyrSdEnsure() : true; }

// 作用域内自动持锁。held=false = 超时没拿到锁 → 调用方必须**放弃这次 SD 操作**。
struct LyrSdGuard {
  bool held;
  explicit LyrSdGuard(uint32_t ms = 1000) : held(g_lyrSdLock ? g_lyrSdLock(ms) : true) {}
  ~LyrSdGuard() { if (held && g_lyrSdUnlock) g_lyrSdUnlock(); }
  LyrSdGuard(const LyrSdGuard&) = delete;
  LyrSdGuard& operator=(const LyrSdGuard&) = delete;
};

// ★ 实测刷新耗时 (开机测一次, 之后每次真实刷新继续校准)
//   提前量 = 局刷耗时: 局刷要 ~1.2s 才把画面换好, 所以取句要提前这么多,
//   否则用户听到那一句时屏幕上还是上一句。
static uint16_t g_lyrLeadMs = LYR_LEAD_MS;   // 歌词提前量 (= 实测局刷耗时)
static uint16_t g_lyrFullMs = LYR_FULL_MS;   // 实测全刷耗时 (记录; 供参考/后续使用)

static inline void lyrSetPartMs(uint16_t ms) { if (ms >= 150 && ms <= 8000) g_lyrLeadMs = ms; }
static inline void lyrSetFullMs(uint16_t ms) { if (ms >= 150 && ms <= 8000) g_lyrFullMs  = ms; }

struct LyricLine {
  uint32_t t;                       // 起始毫秒
  char     text[LYR_TEXT_LEN];
};

// 一页的描述
struct LyricPage {
  int  first;                       // 起始句索引
  int  count;                       // 本页覆盖多少句 (合并页 = 整组句数)
  bool merged;                      // true = 大密集组合并显示
  int  shown;                       // 实际显示行数 (合并页 = LYR_ROWS)
};

static LyricLine*  g_lrc       = nullptr;   // PSRAM
static LyricPage*  g_lrcPages  = nullptr;   // PSRAM
static int         g_lrcCount  = 0;
static int         g_lrcPageN  = 0;
static char        g_lrcPath[180] = { 0 };
static bool        g_lrcLoaded = false;
static uint32_t    g_lrcSize   = 0;    // .lrc 字节数 (写同步文件时要记进去)
// ★ 用户偏移 (以 LYR_SYNC_BASELINE_MS 为基准): 正 = 歌词提前显示, 负 = 往后挪。
//   0 = 基准已经对上了, 不需要微调。默认值见 LYR_DELAY_DEFAULT_MS。
//   在歌词页短按 UP/DN 调整 (步进 LYR_DELAY_STEP), 并写入 LYR_SYNC_PATH。
static int16_t     g_lyricDelayMs = LYR_DELAY_DEFAULT_MS;
// ★ 批量模式: 合并执行 (一次局刷内攒了 N 次 ±步进) 期间**不每步都写盘**,
//   由 main.cpp 在批量结束后调 lyrDelayBatch(false) 统一落盘一次。
static bool        g_lyrDelayBatch = false;

// ==================== 内存 ====================
static bool lyrAlloc() {
  if (!g_lrc)
    g_lrc = (LyricLine*)heap_caps_malloc(sizeof(LyricLine) * LYR_MAX, MALLOC_CAP_SPIRAM);
  if (!g_lrc)
    g_lrc = (LyricLine*)malloc(sizeof(LyricLine) * LYR_MAX);
  if (!g_lrcPages)
    g_lrcPages = (LyricPage*)heap_caps_malloc(sizeof(LyricPage) * (LYR_MAX + 1), MALLOC_CAP_SPIRAM);
  if (!g_lrcPages)
    g_lrcPages = (LyricPage*)malloc(sizeof(LyricPage) * (LYR_MAX + 1));
  // ★ 分配失败必须**说出来** (2026-10-19): 原来这里是静默 return false,
  //   表现成"明明有 .lrc 却永远进不去歌词页, 而且串口一句日志都没有" ——
  //   实际是把账记在了 lyrLoad() 头上, 完全看不出是内存不够。
  if (!g_lrc || !g_lrcPages) {
    Serial.printf("[歌词] ✗ 缓冲分配失败: 行 %u B + 页 %u B; PSRAM 空闲 %u B, 内部堆 %u B\n",
                  (unsigned)(sizeof(LyricLine) * LYR_MAX),
                  (unsigned)(sizeof(LyricPage) * (LYR_MAX + 1)),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return false;
  }
  return true;
}

// ==================== 时间戳 ====================
// 解析这些写法 (调用时 p 指向 '[' 之后):
//     [mm:ss]           无毫秒
//     [mm:ss.xx]        标准 LRC (两位 = 百分秒)
//     [mm:ss.xxx]       三位 = 毫秒
//     [mm:ss:xx]        ★ 2026-10-19 新增: 用**冒号**做小数分隔
//                       一些编辑器/歌词站导出成 [00:03:18] 这种, 两位仍是 10ms 单位
//                       (3.18s); 以前只认 '.', 这种文件会**整份解析失败**(0 句),
//                       表现为"有 .lrc 却进不去歌词页"。
//     [m:ss.xx]         分钟一位也支持
// 成功返回毫秒数并把 *end 指到 ']' 之后; 失败返回 0 且 *end = nullptr
static uint32_t lyrParseTag(const char* p, const char** end) {
  *end = nullptr;
  const char* q = p;
  if (*q < '0' || *q > '9') return 0;                     // 不是时间戳 ([ar:...] 之类)
  uint32_t mm = 0, ss = 0, frac = 0, fracDigits = 0;
  while (*q >= '0' && *q <= '9') { mm = mm * 10 + (uint32_t)(*q - '0'); q++; }
  if (*q != ':') return 0;
  q++;
  if (*q < '0' || *q > '9') return 0;
  while (*q >= '0' && *q <= '9') { ss = ss * 10 + (uint32_t)(*q - '0'); q++; }
  // ★ 小数部分: '.' 和 ':' 都接受 (见上面说明)
  if (*q == '.' || *q == ':') {
    q++;
    while (*q >= '0' && *q <= '9' && fracDigits < 3) {
      frac = frac * 10 + (uint32_t)(*q - '0'); q++; fracDigits++;
    }
    while (*q >= '0' && *q <= '9') q++;                    // 多余位数丢掉
  }
  if (*q != ']') return 0;
  q++;
  while (fracDigits < 3) { frac *= 10; fracDigits++; }      // 归一化到毫秒
  *end = q;
  return (mm * 60u + ss) * 1000u + frac;
}

// ==================== 载入 ====================
static void lyrClear() {
  g_lrcCount  = 0;
  g_lrcPageN  = 0;
  g_lrcLoaded = false;
  g_lrcPath[0] = 0;
}

static bool lyrReady() { return g_lrcLoaded && g_lrcCount > 0; }
static int  lyrCount() { return g_lrcCount; }
static const char* lyrPath() { return g_lrcPath; }

// 按时间排序 (LRC 可能乱序, 双语行会同时刻)
static void lyrSort() {
  for (int i = 0; i < g_lrcCount - 1; i++)
    for (int j = i + 1; j < g_lrcCount; j++)
      if (g_lrc[i].t > g_lrc[j].t) {
        LyricLine tmp = g_lrc[i]; g_lrc[i] = g_lrc[j]; g_lrc[j] = tmp;
      }
}

// ==================== 长句折行 ====================
// 第 i 句占几行 (1 或 2): 超过歌词区宽度就折成两行
static int lyrWrapLines(int i) {
  if (i < 0 || i >= g_lrcCount) return 1;
  return (lyrWidth(g_lrc[i].text) > LYR_TEXT_W) ? 2 : 1;
}

// 取第 i 句的第 seg 段文本 (seg 0 = 前段, 1 = 后段)
//   ★ 不折行时: seg 0 返回整句, seg 1 返回空串。
//   ★ 折行点按 UTF-8 字符边界贪心找, 保证不会把一个汉字劈成两半。
static void lyrWrapSeg(const char* t, int seg, char* out, size_t n) {
  if (!out || n == 0) return;
  out[0] = 0;
  if (!t || !t[0]) return;

  if (lyrWidth(t) <= LYR_TEXT_W) {          // 一句话装得下 → 不分段
    if (seg == 0) snprintf(out, n, "%s", t);
    return;
  }

  const size_t len = strlen(t);
  size_t cut = len;
  char   tmp[LYR_TEXT_LEN];
  snprintf(tmp, sizeof(tmp), "%s", t);
  for (size_t k = 1; k < len; k++) {
    if (((uint8_t)t[k] & 0xC0) == 0x80) continue;      // 不是字符首 → 跳过
    tmp[k] = 0;
    if (lyrWidth(tmp) > LYR_TEXT_W) { cut = k; break; }
    tmp[k] = t[k];
  }
  if (cut == 0)    cut = len;
  if (cut >= len)  cut = len;

  // ★★ 断行位置优化 (2026-10-19 按需求) ★★
  //   ① 优先在**空格**处断开 (中英/日英混排时更自然);
  //   ② 没有合适的空格 → 把断点**前移 2 个字符**:
  //      实测字形左右留白会让"刚好等于 LYR_TEXT_W"的那一行仍有一两个字溢出屏幕边缘,
  //      退两格就能留出余量。
  {
    size_t sp = 0;
    for (size_t k = 1; k < cut; ) {
      if (t[k] == ' ') { sp = k; k += 1; continue; }
      if (k + 2 < cut && (uint8_t)t[k] == 0xE3 &&
          (uint8_t)t[k + 1] == 0x80 && (uint8_t)t[k + 2] == 0x80) {  // 全角空格
        sp = k; k += 3; continue;
      }
      k++;
    }
    if (sp > 0 && sp * 2 >= cut) {          // 空格位置至少在后半段才采用
      cut = sp;
    } else if (cut > 1) {
      for (int n = 0; n < 2 && cut > 1; n++) {
        cut--;
        while (cut > 1 && ((uint8_t)t[cut] & 0xC0) == 0x80) cut--;
      }
    }
  }

  if (seg == 0) {
    const size_t m = (cut < n) ? cut : (n - 1);
    memcpy(out, t, m);
    out[m] = 0;
  } else {
    snprintf(out, n, "%s", t + cut);
  }
}

// 分页: 不切断密集组; 大密集组独占一页
//   ★ 2026-10-19: 改成按**显示行数**分页 (超长句会折成 2 行), 不再是按句数
static void lyrBuildPages() {
  g_lrcPageN = 0;
  int i = 0;
  while (i < g_lrcCount && g_lrcPageN <= LYR_MAX) {
    // 从 i 起的密集组长度
    int dense = 1;
    while (i + dense < g_lrcCount &&
           g_lrc[i + dense].t - g_lrc[i].t < LYR_DENSE_MS) dense++;

    LyricPage& pg = g_lrcPages[g_lrcPageN];
    if (dense > LYR_ROWS) {                                // 大密集组 → 独占一页
      pg.first = i; pg.count = dense; pg.merged = true; pg.shown = LYR_ROWS;
      i += dense;
    } else {                                               // 正常页 (按行数装填)
      int  cnt = 0, lines = 0;
      bool previewed = false;     // 页尾是否放了"下一组的首句预览" (下一页会重复它)

      while (i + cnt < g_lrcCount) {
        const int add = lyrWrapLines(i + cnt);
        if (cnt > 0 && lines + add > LYR_ROWS) break;       // 真的放不下 → 收工
        lines += add;
        cnt++;
        if (lines >= LYR_ROWS) break;                       // 本页已满

        // ★★ 双语歌词: 同一时间戳(密集组)的几句必须同页 (2026-10-19) ★★
        //   算出从"下一句"开始的整组要占多少行:
        //     · 整组能放进本页剩余 → 继续装;
        //     · 放不下 → 若本页还有空行能放下**组首句**, 就把它补在页尾当预览,
        //       下一页从组首**重复**开始 (用户要求: 宁可重复一句, 也不拆开组);
        //     · 连组首都放不下 → 本页到此为止, 整组留给下一页。
        if (i + cnt < g_lrcCount) {
          int nd = 0, ndLines = 0;
          while (i + cnt + nd < g_lrcCount) {
            if (nd > 0 && g_lrc[i + cnt + nd].t - g_lrc[i + cnt + nd - 1].t >= LYR_DENSE_MS) break;
            ndLines += lyrWrapLines(i + cnt + nd);
            nd++;
          }
          if (nd > 0 && lines + ndLines > LYR_ROWS) {
            const int fl = lyrWrapLines(i + cnt);           // 组首句占几行
            if (fl > 0 && lines + fl <= LYR_ROWS) {
              lines += fl;
              cnt++;
              previewed = true;
            }
            break;
          }
        }
      }

      if (cnt <= 0)   cnt = 1;
      if (lines <= 0) lines = lyrWrapLines(i);
      pg.first = i; pg.count = cnt; pg.merged = false; pg.shown = lines;
      // ★ 预览过 → 下一页从"组首"开始 (也就是把本页最后一句重复一次)
      i += previewed ? (cnt - 1) : cnt;
      if (i <= (int)pg.first) i = pg.first + 1;             // 保险: 必须前进
    }
    g_lrcPageN++;
  }
}

// ★ 定义在后面的查询区, 这里先声明: lyrLoad() 收尾时要读回这首歌词的同步延迟
static int16_t lyrSyncLoad(const char* lrcFullPath);

// ==================== 歌词文件名的宽松匹配 (2026-10-19) ====================
//   背景: 从网上下载/手工改名的歌词, 文件名常与歌曲差一点**看不见**的东西 ——
//     多一个空格、全角括号「（）」vs 半角「()」、全角「＆」vs「&」…
//   stg::open(精确同名) 打不开时, 这里做两件事:
//     ① 诊断: 打印"要找的名字"(带引号, 空格可见) + 同目录里的 .lrc 候选;
//     ② 宽松匹配: 归一化 (去空白 + 全角 ASCII 转半角) 后再比一次, 命中就直接用。
static void lyrDirOf(const char* path, char* out, size_t n) {
  const char* slash = strrchr(path, '/');
  size_t len = slash ? (size_t)(slash - path) + 1 : 0;
  if (len == 0 || n == 0) { if (n) snprintf(out, n, "/"); return; }
  if (len >= n) len = n - 1;
  memcpy(out, path, len);
  out[len] = 0;
}

// 归一化: 去掉空格/制表符, 全角空格 (U+3000) 与全角 ASCII (U+FF01..U+FF5E) 转半角
static void lyrNormName(const char* in, char* out, size_t n) {
  if (!out || n == 0) return;
  size_t o = 0;
  const uint8_t* p = (const uint8_t*)in;
  while (*p && o + 1 < n) {
    if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x80) { p += 3; continue; }  // 全角空格
    if (p[0] == 0xEF && p[1] == 0xBC && p[2] >= 0x81 && p[2] <= 0xBF) {      // U+FF01..FF3F
      out[o++] = (char)(0x20 + (p[2] - 0x80)); p += 3; continue;
    }
    if (p[0] == 0xEF && p[1] == 0xBD && p[2] >= 0x80 && p[2] <= 0x9E) {      // U+FF40..FF5E
      out[o++] = (char)(0x40 + (p[2] - 0x80)); p += 3; continue;
    }
    if (*p == ' ' || *p == '\t') { p++; continue; }                          // 半角空白
    out[o++] = (char)*p++;
  }
  out[o] = 0;
}

// 同目录里列出 .lrc (最多 8 个), 只用于诊断打印
static void lyrDiagListLrc(const char* dir) {
  File d = stg::open(dir);
  if (!d || !d.isDirectory()) { if (d) d.close(); return; }
  int shown = 0;
  File f = d.openNextFile();
  while (f && shown < 8) {
    const String nm = f.name();
    f.close();
    String low = nm; low.toLowerCase();
    if (low.endsWith(".lrc")) {
      Serial.printf("[歌词]   同目录候选: \"%s\"\n", nm.c_str());
      shown++;
    }
    f = d.openNextFile();
  }
  d.close();
  if (shown == 0) Serial.println("[歌词]   (该目录下没有 .lrc 文件)");
}

// 归一化匹配: 命中则把完整路径写进 out
static bool lyrFindLoose(const char* wantFull, char* out, size_t n) {
  char dir[96], normWant[96];
  lyrDirOf(wantFull, dir, sizeof(dir));
  const char* slash = strrchr(wantFull, '/');
  lyrNormName(slash ? slash + 1 : wantFull, normWant, sizeof(normWant));

  File d = stg::open(dir);
  if (!d || !d.isDirectory()) { if (d) d.close(); return false; }
  bool ok = false;
  File f = d.openNextFile();
  while (f) {
    const String nm = f.name();
    f.close();
    String low = nm; low.toLowerCase();
    if (low.endsWith(".lrc")) {
      char cand[96];
      lyrNormName(nm.c_str(), cand, sizeof(cand));
      if (strcasecmp(cand, normWant) == 0) {
        snprintf(out, n, "%s%s", dir, nm.c_str());
        ok = true;
        break;
      }
    }
    f = d.openNextFile();
  }
  d.close();
  return ok;
}

// 载入与音频同名的 .lrc
//   ★ 整个函数 (读 .lrc + 读回同步存档) 都持 SD 锁: 播放中切歌时音频任务
//     可能还在收尾读卡, 这里是并发点之一。(调用方 musicPlayOpen 已经先
//     ac::stopSync(), 正常情况下锁是空的, 不会有额外等待。)
static bool lyrLoad(const char* audioPath) {
  lyrClear();
  if (!audioPath) return false;
  if (!lyrAlloc()) {                       // ★ 内部已经打印了内存详情
    Serial.println("[歌词] ✗ 歌词缓冲不可用 → 本次不载入");
    return false;
  }

  // ★ 2026-10-24: 默认仍是"与歌曲同目录的同名 .lrc" (本产品默认布局);
  //   另外**兼容**另一款 MP3 产品的布局: 歌词统一放根目录 /lyrics/<同名>.lrc。
  //   查找顺序: 同目录 .lrc → /lyrics/<同名>.lrc
  snprintf(g_lrcPath, sizeof(g_lrcPath), "%s", audioPath);
  {
    char* dot = strrchr(g_lrcPath, '.');
    if (dot && (size_t)(dot - g_lrcPath) + 5 < sizeof(g_lrcPath)) strcpy(dot, ".lrc");
    else if (strlen(g_lrcPath) + 5 < sizeof(g_lrcPath))           strcat(g_lrcPath, ".lrc");
    else {
      Serial.printf("[歌词] ✗ 路径太长 (%u B), 无法拼出 .lrc 名\n", (unsigned)strlen(g_lrcPath));
      g_lrcPath[0] = 0;
      return false;
    }
  }

  // 后备: /lyrics/<同名>.lrc (取音频文件名, 去目录与扩展名)
  char altPath[180] = { 0 };
  {
    const char* b = strrchr(audioPath, '/');
    b = b ? b + 1 : audioPath;
    char baseName[96];
    snprintf(baseName, sizeof(baseName), "%s", b);
    char* d = strrchr(baseName, '.');
    if (d) *d = 0;
    snprintf(altPath, sizeof(altPath), "/lyrics/%s.lrc", baseName);
  }

  LyrSdGuard lk;                                   // ★ SD 互斥 (拿不到就放弃本次载入)
  if (!lk.held) {
    Serial.println("[歌词] ⚠ SD 访问超时 → 本次不载入歌词");
    g_lrcPath[0] = 0;
    return false;
  }
  if (!lyrEnsureSd()) {                            // ★ 卡可能已被空闲断电 → 按需上电
    Serial.println("[歌词] ⚠ SD 未就绪 → 本次不载入歌词");
    g_lrcPath[0] = 0;
    return false;
  }

  // ★ 先 exists 再 open (2026-10-19): 没有 .lrc 时直接 open 会让 VFS 打一条
  //   "[E][vfs_api.cpp] ... does not exist, no permits for creation" 的 ERROR,
  //   和"文件就在那儿却打不开"混在一起很难分辨。
  File f;
  if (stg::exists(g_lrcPath)) f = stg::open(g_lrcPath, FILE_READ);
  // ★ 同目录没有 → 再试 /lyrics/<同名>.lrc (兼容另一款 MP3 产品的布局)
  if (!f && altPath[0] && stg::exists(altPath)) {
    snprintf(g_lrcPath, sizeof(g_lrcPath), "%s", altPath);
    f = stg::open(g_lrcPath, FILE_READ);
    if (f) Serial.printf("[歌词] 使用 /lyrics 歌词: %s\n", g_lrcPath);
  }
  if (!f) {
    // ① 诊断: 打印"要找的名字"(引号包住, 空格/全角看得见) + 同目录候选
    const char* base = strrchr(g_lrcPath, '/');
    base = base ? base + 1 : g_lrcPath;
    Serial.printf("[歌词] 无同名歌词, 要找的是: \"%s\" (%u 字节)\n",
                  base, (unsigned)strlen(base));
    char dir[96];
    lyrDirOf(g_lrcPath, dir, sizeof(dir));
    lyrDiagListLrc(dir);

    // ② 宽松匹配: 去掉空白 + 全角转半角 后再比一次
    char loose[sizeof(g_lrcPath)];
    if (lyrFindLoose(g_lrcPath, loose, sizeof(loose))) {
      Serial.printf("[歌词] ✓ 宽松匹配成功 (忽略空白/全角半角): %s\n", loose);
      snprintf(g_lrcPath, sizeof(g_lrcPath), "%s", loose);
      f = stg::open(g_lrcPath, FILE_READ);
    }
    if (!f) {
      Serial.println("[歌词] ✗ 仍然没有可用的 .lrc (把上面「要找」与「候选」逐字对比一下)");
      g_lrcPath[0] = 0;
      return false;
    }
  }
  g_lrcSize = (uint32_t)f.size();                  // 记下大小 (同步文件里要写)

  char line[300];
  int  n = 0;
  while (f.available() && n < LYR_MAX) {
    int len = 0;
    while (f.available() && len < (int)sizeof(line) - 1) {
      const int c = f.read();
      if (c < 0 || c == '\n') break;
      if (c == '\r') continue;
      line[len++] = (char)c;
    }
    line[len] = 0;
    if (len == 0) continue;

    // 一行可挂多个 [mm:ss.xx] 前缀
    const char* p = line;
    uint32_t    ts[8];
    int         nt = 0;
    while (*p == '[' && nt < 8) {
      const char* e = nullptr;
      const uint32_t t = lyrParseTag(p + 1, &e);
      if (!e) break;                                       // 不是时间戳 (如 [ar:...]) → 当元数据丢掉
      ts[nt++] = t;
      p = e;
    }
    if (nt == 0) continue;                                 // 纯元数据行

    while (*p == ' ' || *p == '\t') p++;
    if (!*p) continue;

    for (int i = 0; i < nt && n < LYR_MAX; i++) {
      g_lrc[n].t = ts[i];
      snprintf(g_lrc[n].text, LYR_TEXT_LEN, "%s", p);
      n++;
    }
  }
  f.close();

  g_lrcCount = n;
  if (n == 0) {
    // ★ 文件打开了却一句都没解析出来 → 明确说出来 (2026-10-19)
    Serial.printf("[歌词] ✗ %s 能打开 (%u 字节) 但解析出 0 句 —— "
                  "每行需要 [mm:ss.xx] 时间戳前缀\n", g_lrcPath, (unsigned)g_lrcSize);
    g_lrcPath[0] = 0;
    return false;
  }

  lyrSort();
  lyrBuildPages();
  g_lrcLoaded = true;
  g_lyricDelayMs = lyrSyncLoad(g_lrcPath);        // ★ 读回这首歌词上次调好的同步延迟
  Serial.printf("[歌词] %s → %d 句 / %d 页 | 同步延迟 %+dms\n",
                g_lrcPath, g_lrcCount, g_lrcPageN, (int)g_lyricDelayMs);
  return true;
}

// ==================== 查询 ====================
// 已播 elapsedMs 时应该显示到第几句 (-1 = 还没到第一句)
// ★ 提前 g_lyrLeadMs (= 实测局刷耗时), 再叠加**屏幕侧固有基准** LYR_SYNC_BASELINE_MS,
//   最后才是用户微调 g_lyricDelayMs (屏幕上显示/存档里保存的就是它)。
static int lyrCurIdx(uint32_t elapsedMs) {
  if (!g_lrcLoaded || g_lrcCount <= 0) return -1;
  // 用 64 位算, 免得负延迟时下溢
  int64_t t = (int64_t)elapsedMs + (int64_t)g_lyrLeadMs
            + (int64_t)LYR_SYNC_BASELINE_MS + (int64_t)g_lyricDelayMs;
  if (t < 0) t = 0;
  const uint32_t tt = (uint32_t)t;
  int idx = -1;
  for (int i = 0; i < g_lrcCount; i++) {
    if (g_lrc[i].t <= tt) idx = i;
    else                 break;
  }
  return idx;
}

// ==================== 同步延迟存档 (LyricSync.LiwareSystemFile) ====================
//   格式 (UTF-8 文本, 每行一条):  歌词文件名|文件大小|用户偏移ms
//       #v2
//       堪解人间.lrc|0.7KB|-100ms
//       羡人间.lrc|0.6KB|+0ms
//   调整延迟时整份重写 (条目少、文件小, 简单可靠优先)。
//
//   ★ 版本标记 (2026-10-09): 第一行 "#v2" = 存档里的值已经是**新基准**口径
//     (0 = 不用微调, 屏幕也显示 0)。老存档没有这一行 —— 那里面记的是旧口径
//     (用户当时把 -1500 当成手动补偿按进去的), 所以读/写时要把老值整体平移
//     -LYR_SYNC_BASELINE_MS (= +1500) **一次**, 并在下一次写入时补上标记。
//     ★ 不平移的话, 已调好的歌会被算两遍基准 → 偏 1.5s, 而步进只有 50ms,
//       手动按回来要按 30 下。
#define LYR_SYNC_MARKER  "#v2"

// 存档第一行是不是版本标记 (老存档 → false)
static bool lyrSyncHasMarker(File& f) {
  f.seek(0);
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.length() == 0) continue;
    return l.startsWith(LYR_SYNC_MARKER);
  }
  return false;
}

// 查某个歌词的偏移; 没记录返回默认值
static int16_t lyrSyncLoad(const char* lrcFullPath) {
  if (!lrcFullPath || !lrcFullPath[0]) return 0;
  const char* base = strrchr(lrcFullPath, '/');
  base = base ? base + 1 : lrcFullPath;

  File f = stg::open(LYR_SYNC_PATH, FILE_READ);
  if (!f) return 0;

  // ★ 老存档 (没有版本标记) → 里面的值要按新基准平移一次
  const bool legacy = !lyrSyncHasMarker(f);
  f.seek(0);                                       // 不管有没有标记都回到文件头

  char line[256];
  int16_t out = LYR_DELAY_DEFAULT_MS;              // ★ 没有存档 → 用户偏移 0 (基准已内置)
  while (f.available()) {
    int len = 0;
    while (f.available() && len < (int)sizeof(line) - 1) {
      const int c = f.read();
      if (c < 0 || c == '\n') break;
      if (c == '\r') continue;
      line[len++] = (char)c;
    }
    line[len] = 0;
    if (len == 0) continue;
    if (line[0] == '#') continue;                  // ★ 版本标记 / 注释行

    char* p1 = strchr(line, '|');                  // 文件名|...
    if (!p1) continue;
    *p1 = 0;
    if (strcmp(line, base) != 0) continue;         // 不是这一首
    char* p2 = strchr(p1 + 1, '|');                // ...|大小|偏移
    if (!p2) continue;
    out = (int16_t)atoi(p2 + 1);                   // "-600ms" → -600
    if (legacy) out = (int16_t)(out - LYR_SYNC_BASELINE_MS);   // ★ 老口径 → 新口径
    break;
  }
  f.close();

  if (out >  LYR_DELAY_MAX) out =  LYR_DELAY_MAX;
  if (out < -LYR_DELAY_MAX) out = -LYR_DELAY_MAX;
  return out;
}

// 写入/更新某个歌词的偏移。整份读出 → 丢掉同名旧行 → 追加新行 → 写回。
//   ★ 顺便完成"老存档一次性迁移": 老文件没有 #v2 标记 → 把带过来的老条目也按新基准
//     平移一次, 并补上标记; 之后读到的都已经是新口径, 不会再平移。
static bool lyrSyncSave(const char* lrcFullPath, uint32_t lrcBytes, int16_t delayMs) {
  if (!lrcFullPath || !lrcFullPath[0]) return false;
  const char* base = strrchr(lrcFullPath, '/');
  base = base ? base + 1 : lrcFullPath;

  // ★★ 这里是"歌词页按 UP/DN 死机"的现场 ★★
  //   这条路径由按键直接触发 (短按 UP/DN → lyrDelayAdjust → 本函数), 属于
  //   主循环上下文; 而此刻音频任务正在读同一张卡 → 必须过 SD 互斥。
  LyrSdGuard lk;
  if (!lk.held) {
    Serial.println("[歌词] ⚠ SD 访问超时 → 本次不写同步存档 (内存值已生效)");
    return false;
  }
  if (!lyrEnsureSd()) {                        // ★ 卡可能已被空闲断电 → 按需上电
    Serial.println("[歌词] ⚠ SD 未就绪 → 本次不写同步存档 (内存值已生效)");
    return false;
  }

  String out;
  out += LYR_SYNC_MARKER "\n";                    // ★ 版本标记必须在第一行
  File f = stg::open(LYR_SYNC_PATH, FILE_READ);
  if (f) {
    const bool legacy = !lyrSyncHasMarker(f);
    f.seek(0);
    while (f.available()) {
      String line = f.readStringUntil('\n');
      line.trim();
      if (line.length() == 0) continue;
      if (line[0] == '#') continue;                                    // 标记/注释行丢弃重写
      const int bar = line.indexOf('|');
      if (bar <= 0) { out += line; out += '\n'; continue; }            // 解析不了的整行原样保留
      const String name = line.substring(0, bar);
      if (name == String(base)) continue;                              // 丢掉本首旧条目
      const int bar2 = line.indexOf('|', bar + 1);
      if (legacy && bar2 > 0) {
        // ★ 老口径 → 新口径: 值平移 -LYR_SYNC_BASELINE_MS; 中间那个大小字段原样保留
        const String sizeField = line.substring(bar + 1, bar2);
        const int32_t v = (int32_t)atoi(line.c_str() + bar2 + 1) - (int32_t)LYR_SYNC_BASELINE_MS;
        char nb[192];
        snprintf(nb, sizeof(nb), "%s|%s|%+dms\n", name.c_str(), sizeField.c_str(), (int)v);
        out += nb;
      } else {
        out += line;
        out += '\n';
      }
    }
    f.close();
  }

  char nb[192];
  snprintf(nb, sizeof(nb), "%s|%.1fKB|%+dms\n",
           base, (double)lrcBytes / 1024.0, (int)delayMs);
  out += nb;

  File w = stg::open(LYR_SYNC_PATH, FILE_WRITE);
  if (!w) {
    Serial.println("[歌词] ⚠ 同步延迟文件无法写入");
    return false;
  }
  w.print(out);
  w.close();
  return true;
}

// 调整延迟 (限幅 + 存盘)。delta 单位 ms。返回调整后的值。
static int16_t lyrDelayAdjust(int delta) {
  int32_t v = (int32_t)g_lyricDelayMs + delta;
  if (v >  LYR_DELAY_MAX) v =  LYR_DELAY_MAX;
  if (v < -LYR_DELAY_MAX) v = -LYR_DELAY_MAX;
  if (v == (int32_t)g_lyricDelayMs) return g_lyricDelayMs;    // 已到边界, 不写盘
  g_lyricDelayMs = (int16_t)v;
  // ★ 批量模式 (合并执行) 期间跳过写盘 —— 攒 10 次就写 10 次 SD 太浪费, 结束时统一写
  if (g_lrcPath[0] && !g_lyrDelayBatch) lyrSyncSave(g_lrcPath, g_lrcSize, g_lyricDelayMs);
  return g_lyricDelayMs;
}

// 批量模式开关: 关闭时把当前值落盘一次 (在 main.cpp 的合并执行前后成对调用)
static inline void lyrDelayBatch(bool on) {
  g_lyrDelayBatch = on;
  if (!on && g_lrcPath[0]) lyrSyncSave(g_lrcPath, g_lrcSize, g_lyricDelayMs);
}

// 第 lineIdx 句落在第几页 (-1 = 无)
static int lyrPageOf(int lineIdx) {
  if (lineIdx < 0) return -1;
  for (int i = 0; i < g_lrcPageN; i++) {
    const LyricPage& pg = g_lrcPages[i];
    if (lineIdx >= pg.first && lineIdx < pg.first + pg.count) return i;
  }
  return g_lrcPageN > 0 ? g_lrcPageN - 1 : -1;
}

// 某页第 row 个显示行的文本 (合并页中间用省略号)
//   ★ 2026-10-19: 正常页按"显示行"遍历 (长句折成 2 行); 折行段的文本放在
//     一个静态缓冲里返回 —— 调用方都是"取到就立刻拷贝/打印", 所以安全。
static const char* lyrRowText(int pageIdx, int row) {
  static char segBuf[LYR_TEXT_LEN];
  if (pageIdx < 0 || pageIdx >= g_lrcPageN) return nullptr;
  const LyricPage& pg = g_lrcPages[pageIdx];
  if (row < 0 || row >= pg.shown) return nullptr;

  if (pg.merged) {                                   // 合并页: 不折行, 保持原样
    if (row == 2) return "……";
    if (row < 2)  return (pg.first + row < g_lrcCount) ? g_lrc[pg.first + row].text : nullptr;
    const int back = LYR_ROWS - 1 - row;             // 0 / 1
    const int idx  = pg.first + pg.count - 1 - back;
    return (idx < g_lrcCount) ? g_lrc[idx].text : nullptr;
  }

  int r = 0;
  for (int k = 0; k < pg.count; k++) {
    const int idx = pg.first + k;
    if (idx >= g_lrcCount) break;
    const int nl = lyrWrapLines(idx);
    if (row < r + nl) {
      lyrWrapSeg(g_lrc[idx].text, row - r, segBuf, sizeof(segBuf));
      return segBuf;
    }
    r += nl;
  }
  return nullptr;
}

// 某页第 row 个显示行对应的"句索引" (-1 = 省略号行)
static int lyrRowLine(int pageIdx, int row) {
  if (pageIdx < 0 || pageIdx >= g_lrcPageN) return -1;
  const LyricPage& pg = g_lrcPages[pageIdx];
  if (row < 0 || row >= pg.shown) return -1;
  if (pg.merged) {
    if (row == 2)   return -1;
    if (row < 2)    return pg.first + row;
    return pg.first + pg.count - 1 - (LYR_ROWS - 1 - row);
  }
  int r = 0;
  for (int k = 0; k < pg.count; k++) {
    const int idx = pg.first + k;
    const int nl  = lyrWrapLines(idx);
    if (row < r + nl) return idx;
    r += nl;
  }
  return -1;
}

// 当前句在第 pageIdx 页里对应的竖条行范围 [r0, r1] (-1 = 本页没有)
//   正常页: 覆盖"当前句所属密集组"的全部**显示行** (双语/多句同时刻 → 跨多行;
//           长句折行时该句本身占 2 行, 也一并覆盖)
//   合并页: 覆盖整页 5 行
static void lyrBarRows(int pageIdx, int lineIdx, int& r0, int& r1) {
  r0 = r1 = -1;
  if (pageIdx < 0 || pageIdx >= g_lrcPageN || lineIdx < 0) return;
  const LyricPage& pg = g_lrcPages[pageIdx];
  if (lineIdx < pg.first || lineIdx >= pg.first + pg.count) return;

  if (pg.merged) { r0 = 0; r1 = LYR_ROWS - 1; return; }

  // 该句在组内的起止 (组 = 相邻跨度 < LYR_DENSE_MS)
  int a = lineIdx, b = lineIdx;
  while (a - 1 >= pg.first && g_lrc[a].t - g_lrc[a - 1].t < LYR_DENSE_MS) a--;
  while (b + 1 < pg.first + pg.count && g_lrc[b + 1].t - g_lrc[b].t < LYR_DENSE_MS) b++;

  // 按"显示行"累加, 找出组首/组尾各占哪几行
  int r = 0, ra = -1, rb = -1;
  for (int k = 0; k < pg.count; k++) {
    const int idx = pg.first + k;
    const int nl  = lyrWrapLines(idx);
    if (idx >= a && idx <= b) {
      if (ra < 0) ra = r;
      rb = r + nl - 1;
    }
    r += nl;
  }
  if (ra < 0) return;
  r0 = ra;
  r1 = rb;
  if (r0 < 0) r0 = 0;
  if (r1 >= pg.shown) r1 = pg.shown - 1;
}

#endif  // LYRIC_H
