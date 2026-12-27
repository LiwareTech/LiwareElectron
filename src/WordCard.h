// ============================================================
// LiwareElectron Gen1 Standard — 电子单词卡 数据层 (WordCard)
// ------------------------------------------------------------
// 移植自 LiwareElectron Lite 的「单词」功能, 但**数据层按本机硬件重写**:
//   Lite 是 512KB RAM 无 PSRAM → 只能"载 16B 头 + 索引表 + 逐条 seek";
//   本机有 8MB PSRAM → 把**整本词库一次性读进 PSRAM**, 翻页/跳转/核对
//   全部零 SD 读取 (Lite 每页都要 seek 6 次, 页切换有可见延迟)。
//
// 词库格式 .liwarewords v3 (兼容 v1; 见 tools/liwarewords-tool/LiwareWords格式规范_v3.md):
//   v3: 32B 头 + (N+1)×u32LE 索引 + 记录区 (CRC32 + 长度表 + 边界强校验)
//   v1: 16B 头 + N×u32BE 索引 + 记录区 (兼容路径, 单条损坏只降级该条)
//   记录 = 6 × (u16 长度 + 文本), 行序: 原形/音标/释义①②③/其他形式(词族)
//
// 掌握状态 .lwstate: /wordinfo/<词库全名>.lwstate
//   12B 头 (L W S T, ver u8, total u16BE, weakCnt u32BE, pad) + 位图(total 字节)
//   ★ 位图从偏移 12 开始 (Lite 写入布局). Lite 的读取端把 version 当 u16 读,
//     导致 total 错位 —— 这里按**写入布局**正确解析。
// ============================================================
#ifndef WORDCARD_H
#define WORDCARD_H

#include <Arduino.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <algorithm>      // std::stable_sort

namespace wc {

// ---------------- 常量 ----------------
#define WC_DIR          "/Words"        // 词库目录
#define WC_INFO_DIR     "/wordinfo"     // 状态/学习设置目录
#define WC_ACTIVE_FILE  "/wordinfo/Active.LiwareSysFile"   // 正背诵词库
#define WC_MAX_WORDS    8192            // 单文件词数上限
#define WC_LINE_MAX     256             // 单行缓冲
#define WC_NAME_MAX     160
#define WC_MAX_BOOKS    1024            // 最多扫出多少个词库 (2026-10 按产品要求 64 → 1024)
                                        //   BookEntry ~168B × 1024 ≈ 172KB → **必须放 PSRAM**
                                        //   (放 .bss 会吃掉 172KB 内部 RAM, 蓝牙栈立刻不够)
#define WC_REC_MAX      16384           // 单条记录文本上限 (6 行合计, 防御)

// 文件头
#define WC_HDR_SIZE     16
#define WC_MAGIC_0      'L'
#define WC_MAGIC_1      'W'
#define WC_MAGIC_2      'R'
#define WC_MAGIC_3      'D'
#define WC_STATE_MAGIC  0x4C575354u     // 'LWST'

// ---------------- ★ v3 格式 (自定, 强化校验) ----------------
// v1 的问题: 头部字段与索引表没有互相校验, 一旦索引/DataStart 被写坏,
//   解析就会错位 (实测遇到"索引越界 → 所有词都指向第 1 条")。
// v3 的设计目标: **任何一处损坏都能被精确检出, 且不会静默错位**。
//
//   32 字节头 (全部小端 = ESP32 原生序, 省掉字节序换算):
//     +0  u32  magic 'LWWD' (0x4457574C)
//     +4  u16  version = 3
//     +6  u16  flags (保留 0)
//     +8  u32  totalWords
//     +12 u32  dataStart = 32 + (totalWords+1)*4
//     +16 u32  dataBytes  (记录区总字节)
//     +20 u32  crc32(记录区全部字节)
//     +24 8B   reserved
//
//   索引表: (totalWords+1) 个 u32 小端
//     idx[i]   = 第 i 条记录相对 dataStart 的偏移; idx[totalWords] = 记录区总长
//     → 每条记录的**边界可独立校验** (idx[i+1] >= idx[i]), 越界立刻能发现
//
//   记录: 12 字节长度表 + 文本
//     6 × u16 小端长度, 紧跟 6 段文本 (UTF-8, 无 NUL, 长度可为 0)
#define WC3_HDR_SIZE    32
#define WC3_MAGIC       0x4457574Cu     // 'LWWD' 小端读出
#define WC3_VER         3

// CRC32 (与 HTML 生成端 table 版本一致: 多项式 0xEDB88320, init 0xFFFFFFFF, 末尾取反)
static uint32_t wcCrc32(const uint8_t* p, uint32_t n, uint32_t crc = 0xFFFFFFFFu) {
  for (uint32_t i = 0; i < n; i++) {
    crc ^= p[i];
    for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1)));
  }
  return crc;
}
static inline uint32_t wcCrc32End(uint32_t crc) { return crc ^ 0xFFFFFFFFu; }

// 排序方式
#define WC_SORT_FILE    0               // 按文件顺序
#define WC_SORT_ALPHA   1               // 按字母顺序
#define WC_SORT_RANDOM  2               // 乱序

static const char* const SORT_NAMES[3] = { "按文件顺序", "按字母顺序", "乱序" };

// ---------------- 数据 ----------------
// 词库列表项
struct BookEntry {
  char     filename[WC_NAME_MAX];   // 含扩展名的文件名
  uint32_t totalWords;              // 词数; 0 = 损坏/超限
  uint16_t mastered;                // 已掌握数
  bool     started;                 // 有有效状态文件
};

static BookEntry* g_books = nullptr;     // 词库列表 (PSRAM, scanBooks 里按需分配 ~172KB)
static int       g_bookCount = 0;
static int       g_bookSel   = 0;         // 列表光标
static int       g_bookScroll = 0;        // 列表首行

// ---- 当前打开的词库 (全部缓冲放 PSRAM) ----
static bool      g_open       = false;
static char      g_name[WC_NAME_MAX] = { 0 };   // 当前词库文件名
static uint32_t  g_total      = 0;              // 词数
static uint32_t  g_dataStart  = 0;              // 记录区起始偏移

static uint8_t*  g_buf        = nullptr;        // ★ 整本词库文本 → PSRAM
static uint32_t  g_bufLen     = 0;              // buf 有效字节数
static uint32_t  g_bufCap     = 0;
static uint32_t* g_off6       = nullptr;        // [i*6+r] 第 i 词第 r 行在 buf 中的偏移
static uint8_t*  g_len6       = nullptr;        // [i*6+r] 该行长度 (截断到 255)
static bool      g_rowsReady  = false;          // off6/len6 是否已建立

static uint16_t* g_order      = nullptr;        // 显示序 → 原序号
static uint8_t*  g_first      = nullptr;        // 显示序的首字母 (仅字母排序时有意义)
static uint8_t*  g_weak       = nullptr;        // 磁盘待掌握位图 (按原序号)
static uint8_t*  g_weakNew    = nullptr;        // 本次标记的待掌握
static uint8_t   g_sort       = WC_SORT_FILE;
static uint32_t  g_pos        = 0;              // 当前显示序位置
static bool      g_dictate    = false;          // 背诵模式
static bool      g_revealed   = false;          // 本词是否已露出
static bool      g_infoDirty  = false;          // 掌握状态变了, 主界面需要刷新

// 当前词的行文本 (给 UI 用; 由 wordLoadCurrent / wordLoadAt 填充)
static char      g_line[6][WC_LINE_MAX];
static uint16_t  g_lineLen[6] = { 0 };
static uint32_t  g_lineIdx   = 0xFFFFFFFFu;     // g_line 属于哪个词 (原序号)

// 正背诵词库信息 (主界面显示"已掌握/总数")
static char      g_activeName[WC_NAME_MAX] = { 0 };
static uint32_t  g_activeTotal    = 0;
static uint32_t  g_activeMastered = 0;

// ---------------- 小工具 ----------------
static inline uint16_t rdU16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline uint32_t rdU32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// PSRAM 优先分配 (失败回退内部堆)
static void* wcAlloc(size_t n) {
  void* p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  return p;
}

// 由词库文件名得到状态文件路径: /wordinfo/<全名>.lwstate
//   ★ 注意是**追加**扩展名 (与 Lite 磁盘上的实际文件一致)
static void statePath(const char* filename, char* out, size_t n) {
  snprintf(out, n, WC_INFO_DIR "/%s.lwstate", filename);
}

static void ensureInfoDir() {
  if (!stg::exists(WC_INFO_DIR)) stg::mkdir(WC_INFO_DIR);
}

// ---------------- SD 挂载钩子 ----------------
// 数据层不能直接调 main.cpp 里的 sdEnsure() (定义在后面), 由 setup 里挂上。
//   主程序的 sdEnsure(): 给 SD 上电 → 等 500ms 让卡初始化 → SD_MMC.begin() 挂载。
//   不挂也可以, 但那样 SD 没上电/没挂载时会出现
//   "vfs_api.cpp: exists(): File system is not mounted"。
typedef bool (*WcSdEnsureFn)();
static WcSdEnsureFn g_sdEnsureHook = nullptr;

static bool sdIsMounted() {
  if (!g_sdEnsureHook) return true;      // 没挂钩子就假定已挂载 (由调用方保证)
  return g_sdEnsureHook();
}

// 小端读取 (v3 用; v1 是大端)
static inline uint16_t rdU16LE(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rdU32LE(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// ---------------- 文件头 ----------------
// 同时支持两种格式, 成功返回 true 并给出词数:
//   v3 = 'LWWD' + ver 3   (小端, 带 CRC/长度表, 强校验)
//   v1 = 'LWRD' + ver 1   (大端, 旧工具格式, 兼容保留)
//
// ★★ 判定只有这一份实现, scanBooks() 与 readHeader() 都必须走它 ★★
//   曾经 scanBooks() 自己写了一份"只认 v1"的判断 (h[0..3]=='LWRD' && h[4]==0x01),
//   于是**所有 v3 词库在列表页就被判成 totalWords=0** → 显示"文件损坏",
//   按 MID 打开时也被 openSelectedBook() 拒绝 ——
//   实测故障: 合法 v3 文件 (CRC/索引/长度表全部自洽) 一样打不开。
static bool parseHeaderBytes(const uint8_t* h, size_t got, uint32_t& total, uint32_t& dataStart) {
  total = 0; dataStart = 0;
  if (got < WC_HDR_SIZE) return false;

  // --- v3: 'LWWD' + ver 3 (小端) ---
  if (got >= WC3_HDR_SIZE && rdU32LE(h) == WC3_MAGIC && rdU16LE(h + 4) == WC3_VER) {
    const uint32_t t = rdU32LE(h + 8);
    if (t == 0 || t > WC_MAX_WORDS) return false;
    total     = t;
    dataStart = rdU32LE(h + 12);
    return true;
  }
  // --- v1: 'LWRD' + ver 1 (大端) ---
  if (h[0] == WC_MAGIC_0 && h[1] == WC_MAGIC_1 &&
      h[2] == WC_MAGIC_2 && h[3] == WC_MAGIC_3 && h[4] == 0x01) {
    const uint32_t t = rdU32(h + 8);
    if (t == 0 || t > WC_MAX_WORDS) return false;
    total     = t;
    dataStart = rdU32(h + 12);
    return true;
  }
  return false;
}

static bool readHeader(const char* path, uint32_t& total, uint32_t& dataStart) {
  total = 0; dataStart = 0;
  File f = stg::open(path, FILE_READ);
  if (!f) return false;
  uint8_t h[WC3_HDR_SIZE];
  const size_t got = f.read(h, WC3_HDR_SIZE);
  f.close();
  return parseHeaderBytes(h, got, total, dataStart);
}

// ---------------- 掌握状态 .lwstate ----------------
// 按**写入布局**解析: 4 magic + 1 ver + 2 total + 4 weakCnt + 1 pad + bitmap@12
static bool loadStateRaw(const char* filename, uint8_t* weakOut, uint32_t total) {
  char path[WC_NAME_MAX + 32];
  statePath(filename, path, sizeof(path));
  File f = stg::open(path, FILE_READ);
  if (!f) return false;

  uint8_t h[12];
  const bool hdrOk = (f.read(h, 12) == 12);
  bool ok = false;
  if (hdrOk && rdU32(h) == WC_STATE_MAGIC && h[4] == 0x01 && rdU16(h + 5) == (uint16_t)total) {
    if (!weakOut || f.read(weakOut, total) == (int)total) ok = true;
  }
  f.close();
  return ok;
}

// 某个词库的"已掌握/总数"; started=true 表示状态文件有效
static void masteredOf(const char* filename, uint32_t total, uint16_t& mastered, bool& started) {
  mastered = 0; started = false;
  if (total == 0 || total > WC_MAX_WORDS) return;
  uint8_t* tmp = (uint8_t*)wcAlloc(total);
  if (!tmp) return;
  if (loadStateRaw(filename, tmp, total)) {
    uint32_t weak = 0;
    for (uint32_t i = 0; i < total; i++) if (tmp[i]) weak++;
    started  = true;
    mastered = (weak >= total) ? 0 : (uint16_t)(total - weak);
  }
  free(tmp);
}

// 写状态: weakNew 覆盖 weak 后落盘 (本次没按 MID 的词 = 过关清零)
// ============================================================
// ★★ 词库设置文件 WordData (2026-10-14 按需求新增) ★★
// ------------------------------------------------------------
//   需求原文: "单词排序顺序和单词页数需要写入 /Words/WordData.liwareSystemFiles,
//              存储每组词库的页数、排序顺序等, 另外保存目前正在学习的词库名称,
//              方便保存设置 (同时只能开启一个学习词库)"。
//   文件是**纯文本**, 现场可以直接插读卡器查看/手改:
//       #LiwareWordData|v1|
//       active|<正在学习的词库文件名>|
//       <词库文件名>|sort|<0..2>|pos|<词序号>|dictate|<0|1>|
//     · sort    = 0 按文件顺序 / 1 按字母 / 2 随机 (与 SORT_NAMES 一一对应)
//     · pos     = 上次读到"显示序"的第几个词 —— 也就是位置/页数; 换排序会让
//                 顺序整体变掉, 所以只在 sort 一致时才恢复它。
//     · dictate = 上次是否在背诵模式
//     · active 那行与旧的 /wordinfo/Active.LiwareSysFile 等价 (旧文件保留以兼容),
//       新文件才是"全套设置"的落点。
//   ★ 写盘时机: 改设置 / 关书 / 退出单词卡 / 即将休眠 —— 翻词只在内存里更新并置
//     脏标记, 免得每翻一个词就动一次 SD (那既慢又费电)。
// ============================================================
#define WC_DATA_FILE  WC_DIR "/WordData.liwareSystemFiles"

struct WcMeta {
  char     name[WC_NAME_MAX];
  uint8_t  sort;
  uint32_t pos;
  uint8_t  dictate;
};
// ★ 这张表放 **PSRAM**: 64 条 × 168 字节 ≈ 10.7KB, 直接做静态数组会把
//   dram0_0_seg 顶爆 (实测 "region dram0_0_seg overflowed by 7424 bytes")。
//   本工程的老规矩: 大缓冲一律 PSRAM, 内部 RAM 留给蓝牙栈。
static WcMeta* g_meta      = nullptr;
static int     g_metaN     = 0;
static bool    g_metaLoaded = false;
static bool    g_metaDirty  = false;

static WcMeta* metaEnsure() {
  if (g_meta) return g_meta;
  g_meta = (WcMeta*)wcAlloc(sizeof(WcMeta) * WC_MAX_BOOKS);
  if (!g_meta) Serial.println("[单词] ✗ WordData 设置表分配失败");
  return g_meta;
}

static WcMeta* metaFind(const char* name) {
  if (!name || !name[0] || !g_meta) return nullptr;
  for (int i = 0; i < g_metaN; i++)
    if (!strcmp(g_meta[i].name, name)) return &g_meta[i];
  return nullptr;
}

// 更新/新增一条 (只改内存 + 置脏, 不写盘)
static void metaTouch(const char* name, uint8_t sort, uint32_t pos, uint8_t dictate) {
  if (!name || !name[0] || !metaEnsure()) return;
  WcMeta* m = metaFind(name);
  if (!m) {
    if (g_metaN >= WC_MAX_BOOKS) return;
    m = &g_meta[g_metaN++];
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->sort = sort; m->pos = pos; m->dictate = dictate;
    g_metaDirty = true;
    return;
  }
  if (m->sort == sort && m->pos == pos && m->dictate == dictate) return;
  m->sort = sort; m->pos = pos; m->dictate = dictate;
  g_metaDirty = true;
}

// 把"当前打开的词库"的状态并进表 (关书 / 退出 / 休眠前调; 纯内存操作)
static void metaStoreCurrent() {
  if (!g_open || !g_name[0]) return;
  metaTouch(g_name, g_sort, g_pos, g_dictate ? 1 : 0);
}

static bool metaSave() {
  if (!g_metaLoaded || !g_meta) return false;
  if (!sdIsMounted()) return false;
  File f = stg::open(WC_DATA_FILE, FILE_WRITE);
  if (!f) {
    Serial.println("[单词] ✗ WordData 写入失败");
    return false;
  }
  f.print("#LiwareWordData|v1|\n");
  f.printf("active|%s|\n", g_activeName);
  for (int i = 0; i < g_metaN; i++) {
    f.printf("%s|sort|%u|pos|%u|dictate|%u|\n",
             g_meta[i].name, (unsigned)g_meta[i].sort,
             (unsigned)g_meta[i].pos, (unsigned)g_meta[i].dictate);
  }
  f.close();
  g_metaDirty = false;
  Serial.printf("[单词] WordData 已存: %d 条, active=%s\n",
                g_metaN, g_activeName[0] ? g_activeName : "(无)");
  return true;
}

// 落盘入口 (先把当前状态并进表, 再按需写) —— 关书/退出/休眠都调它
static bool metaSaveAll() {
  metaStoreCurrent();
  if (!g_metaDirty) return true;
  return metaSave();
}

static void metaLoad() {
  if (g_metaLoaded) return;
  g_metaLoaded = true;
  g_metaN = 0;
  if (!metaEnsure()) return;
  if (!sdIsMounted()) return;

  File f = stg::open(WC_DATA_FILE, FILE_READ);
  if (!f) {
    Serial.println("[单词] 无 WordData (首次运行), 全部用默认设置");
    return;
  }

  while (f.available()) {
    String ln = f.readStringUntil('\n');
    ln.trim();
    if (ln.length() < 3 || ln[0] == '#') continue;

    if (ln.startsWith("active|")) {
      String v = ln.substring(7);
      const int p = v.indexOf('|');
      if (p >= 0) v = v.substring(0, p);
      v.trim();
      if (v.length() > 0 && v.length() < WC_NAME_MAX)
        snprintf(g_activeName, sizeof(g_activeName), "%s", v.c_str());
      continue;
    }
    if (g_metaN >= WC_MAX_BOOKS) continue;

    // <name>|sort|N|pos|N|dictate|N|
    const int p0 = ln.indexOf('|');
    if (p0 <= 0) continue;
    WcMeta& m = g_meta[g_metaN];
    snprintf(m.name, sizeof(m.name), "%s", ln.substring(0, p0).c_str());
    m.sort = WC_SORT_FILE; m.pos = 0; m.dictate = 0;

    int p = p0 + 1;
    while (p > 0 && p < (int)ln.length()) {
      const int e = ln.indexOf('|', p);
      if (e < 0) break;
      const String key = ln.substring(p, e);
      const int    v0  = e + 1;
      const int    v1  = ln.indexOf('|', v0);
      const String val = (v1 < 0) ? ln.substring(v0) : ln.substring(v0, v1);
      if      (key == "sort")    m.sort    = (uint8_t)val.toInt();
      else if (key == "pos")     m.pos     = (uint32_t)val.toInt();
      else if (key == "dictate") m.dictate = (uint8_t)val.toInt();
      if (v1 < 0) break;
      p = v1 + 1;
    }
    if (m.name[0]) g_metaN++;
  }
  f.close();
  Serial.printf("[单词] WordData 已载入: %d 条, active=%s\n",
                g_metaN, g_activeName[0] ? g_activeName : "(无)");
}

// ---------------- 学习状态位图 ----------------
static bool saveState() {
  if (!g_open || !g_weak || !g_weakNew) return false;
  memcpy(g_weak, g_weakNew, g_total);
  ensureInfoDir();

  uint32_t weak = 0;
  for (uint32_t i = 0; i < g_total; i++) if (g_weak[i]) weak++;

  char path[WC_NAME_MAX + 32];
  statePath(g_name, path, sizeof(path));
  File f = stg::open(path, FILE_WRITE);
  if (!f) {
    Serial.printf("[单词] ✗ 状态文件写入失败: %s\n", path);
    return false;
  }
  uint8_t h[12] = { 0 };
  h[0] = 'L'; h[1] = 'W'; h[2] = 'S'; h[3] = 'T';
  h[4] = 0x01;
  h[5] = (uint8_t)(g_total >> 8);  h[6] = (uint8_t)(g_total & 0xFF);
  h[7] = (uint8_t)(weak >> 24);    h[8] = (uint8_t)(weak >> 16);
  h[9] = (uint8_t)(weak >> 8);     h[10] = (uint8_t)(weak & 0xFF);
  // h[11] = pad 0
  f.write(h, 12);
  f.write(g_weak, g_total);
  f.close();
  Serial.printf("[单词] 状态已保存: %s 待掌握 %u/%u\n", path, (unsigned)weak, (unsigned)g_total);
  return true;
}

// ---------------- 扫描词库 ----------------
static int wcCmpBook(const void* a, const void* b) {
  return strcasecmp(((const BookEntry*)a)->filename, ((const BookEntry*)b)->filename);
}

static int scanBooks() {
  g_bookCount = 0;
  if (!sdIsMounted()) {                 // ★ 先给 SD 上电并挂载
    Serial.println("[单词] ✗ SD 卡未就绪");
    return 0;
  }
  if (!stg::exists(WC_DIR)) stg::mkdir(WC_DIR);

  // 列表表放 PSRAM (1024 条 × ~168B ≈ 172KB; 内部 RAM 留给蓝牙/音频)
  if (!g_books) {
    g_books = (BookEntry*)wcAlloc(sizeof(BookEntry) * (size_t)WC_MAX_BOOKS);
    if (!g_books) {
      Serial.println("[单词] ✗ 词库列表分配失败 (PSRAM 不足)");
      return 0;
    }
    Serial.printf("[单词] 列表表: %u 字节 (%d 个词库位)\n",
                  (unsigned)(sizeof(BookEntry) * (size_t)WC_MAX_BOOKS), WC_MAX_BOOKS);
  }

  File dir = stg::open(WC_DIR);
  if (!dir || !dir.isDirectory()) {
    Serial.println("[单词] ✗ 无法打开 /Words");
    return 0;
  }

  for (File e = dir.openNextFile(); e && g_bookCount < WC_MAX_BOOKS; e = dir.openNextFile()) {
    if (e.isDirectory()) { e.close(); continue; }
    const char* p = e.name();
    const char* base = strrchr(p, '/');
    base = base ? base + 1 : p;

    const char* dot = strrchr(base, '.');
    if (!dot || strcasecmp(dot, ".liwarewords") != 0) { e.close(); continue; }

    BookEntry& b = g_books[g_bookCount];
    memset(&b, 0, sizeof(b));
    snprintf(b.filename, sizeof(b.filename), "%s", base);

    // 头里的词数 (用已打开的句柄读, 省一次 open)
    //   ★ 必须读满 32 字节并走 parseHeaderBytes() —— v3 头是 32 字节,
    //     只读 16 字节 / 只认 v1 魔数会把所有 v3 词库误判成"文件损坏"。
    uint8_t h[WC3_HDR_SIZE];
    uint32_t t = 0, ds = 0;
    if (e.seek(0) && e.read(h, WC3_HDR_SIZE) == WC3_HDR_SIZE &&
        parseHeaderBytes(h, WC3_HDR_SIZE, t, ds)) {
      b.totalWords = t;
    } else {
      b.totalWords = 0;
    }
    e.close();

    if (b.totalWords > 0) masteredOf(b.filename, b.totalWords, b.mastered, b.started);
    g_bookCount++;
  }
  dir.close();

  // 按文件名升序 (2026-10: 上限 64 → 1024, 插入排序的 O(n²) 内存搬移太重, 改 qsort)
  qsort(g_books, (size_t)g_bookCount, sizeof(BookEntry), wcCmpBook);
  Serial.printf("[单词] 扫描到 %d 个词库\n", g_bookCount);
  return g_bookCount;
}

// 离开单词卡时把两张表还给 PSRAM:
//   词库列表 1024×~168B ≈ 172KB + 设置表 1024×~168B ≈ 172KB。
//   ★ 调它之前必须已经 metaSaveAll() (wordAppExit 的顺序就是先存后放)。
static void releaseBooks() {
  if (g_books) { free(g_books); g_books = nullptr; }
  g_bookCount = 0;
  if (g_meta)  { free(g_meta);  g_meta  = nullptr; }
  g_metaN = 0;
  g_metaLoaded = false;
  Serial.println("[单词] 词库表已释放 (PSRAM)");
}

static void closeBook() {
  // ★ 关书前把"读到哪个词 / 什么排序 / 是否在背诵"并进设置表 (纯内存, 不写盘;
  //   真正的落盘由 metaSaveAll() 在改设置/退出/休眠时做)
  metaStoreCurrent();
  if (g_buf)    { free(g_buf);    g_buf = nullptr; }
  if (g_off6)   { free(g_off6);   g_off6 = nullptr; }
  if (g_len6)   { free(g_len6);   g_len6 = nullptr; }
  if (g_order)  { free(g_order);  g_order = nullptr; }
  if (g_first)  { free(g_first);  g_first = nullptr; }
  if (g_weak)   { free(g_weak);   g_weak = nullptr; }
  if (g_weakNew){ free(g_weakNew);g_weakNew = nullptr; }
  g_open = false; g_rowsReady = false; g_total = 0; g_bufLen = 0; g_bufCap = 0;
  g_name[0] = 0; g_pos = 0; g_dictate = false; g_revealed = false;
  g_lineIdx = 0xFFFFFFFFu;
}

// ---------------- 排序 ----------------
// 取某词第 1 行"第一个单词"的前 n 字节作为排序键 (不足补 0)
//   第一个单词 = 行首到首个 ' ' 或 '/' 或 '\t' 之前
static void firstWordKey(uint32_t idx, uint8_t* out, int n) {
  memset(out, 0, n);
  const uint32_t off = g_off6[idx * 6 + 0];
  const uint32_t len = g_len6[idx * 6 + 0];
  int k = 0;
  for (uint32_t i = 0; i < len && k < n; i++) {
    const uint8_t c = g_buf[off + i];
    if (c == ' ' || c == '/' || c == '\t') break;
    out[k++] = c;
  }
}

static void buildAlphaOrder() {
  if (!g_off6 || !g_len6 || !g_order) return;

  // 先把 order 重置为恒等
  for (uint32_t i = 0; i < g_total; i++) g_order[i] = (uint16_t)i;

  // 朴素插入排序是 O(n²) (8192² = 6700 万次比较) 太慢, 用 std::stable_sort:
  //   每次比较临时取 8 字节键, 比较次数 O(n log n)
  std::stable_sort(g_order, g_order + g_total, [](uint16_t a, uint16_t b) {
    uint8_t xa[8], xb[8];
    firstWordKey(a, xa, 8);
    firstWordKey(b, xb, 8);
    return memcmp(xa, xb, 8) < 0;
  });

  // 首字母表 (供"跳转至"用): a-z, 其它 0x7F
  if (g_first) {
    for (uint32_t i = 0; i < g_total; i++) {
      const uint32_t idx = g_order[i];
      const uint32_t off = g_off6[idx * 6 + 0];
      uint8_t c = (g_len6[idx * 6 + 0] > 0) ? g_buf[off] : 0;
      if (c >= 'A' && c <= 'Z') c = (uint8_t)(c - 'A' + 'a');
      g_first[i] = (c >= 'a' && c <= 'z') ? c : 0x7F;
    }
  }
}

static void shuffleOrder() {
  if (!g_order) return;
  for (uint32_t i = 0; i < g_total; i++) g_order[i] = (uint16_t)i;
  if (g_total < 2) return;
  for (uint32_t i = g_total - 1; i > 0; i--) {
    const uint32_t j = esp_random() % (i + 1);
    const uint16_t t = g_order[i]; g_order[i] = g_order[j]; g_order[j] = t;
  }
}

static void applySort() {
  if (!g_order) return;
  if (g_sort == WC_SORT_ALPHA)       buildAlphaOrder();
  else if (g_sort == WC_SORT_RANDOM) shuffleOrder();
  else for (uint32_t i = 0; i < g_total; i++) g_order[i] = (uint16_t)i;
  if (g_pos >= g_total) g_pos = g_total ? g_total - 1 : 0;
  g_revealed = false;
}

// ---------------- 打开 / 解析 ----------------
// 把整本词库读进 PSRAM 并建立行索引
// ============================================================
// ★ v3 格式载入 ('LWWD'): 小端 + CRC32 + 长度表 + 边界索引
//   hdr 为已读出的 32 字节文件头; idx 为已读出的 (total+1) 个 u32
//   返回 false 时已把 g_* 清干净 (可安全重试)
// ============================================================
static bool loadAllV3(File& f, uint32_t total, const uint8_t* hdr, const uint32_t* idx) {
  const uint32_t fileSize   = (uint32_t)f.size();
  const uint32_t dataStart  = rdU32LE(hdr + 12);
  const uint32_t dataBytes  = rdU32LE(hdr + 16);
  const uint32_t crcExpect  = rdU32LE(hdr + 20);

  // ---- 头自洽性校验 (三处互证, 任一处不符直接判定损坏) ----
  const uint32_t stdStart = WC3_HDR_SIZE + (total + 1u) * 4u;
  const uint32_t stdBytes = (fileSize > dataStart) ? (fileSize - dataStart) : 0;
  if (dataStart != stdStart) {
    Serial.printf("[单词] ✗ v3 头不一致: dataStart=%u 应为 %u\n",
                  (unsigned)dataStart, (unsigned)stdStart);
    return false;
  }
  if (dataBytes != stdBytes) {
    Serial.printf("[单词] ✗ v3 文件长度不符: 头声明 %u 字节, 实际 %u\n",
                  (unsigned)dataBytes, (unsigned)stdBytes);
    return false;
  }
  if (idx[total] != dataBytes) {                   // 索引表末项 = 记录区总长
    Serial.printf("[单词] ✗ v3 索引表末项 %u ≠ 记录区长度 %u\n",
                  (unsigned)idx[total], (unsigned)dataBytes);
    return false;
  }
  // 索引单调不减 (每条边界可校验)
  for (uint32_t i = 0; i < total; i++) {
    if (idx[i + 1] < idx[i] || idx[i + 1] > dataBytes) {
      Serial.printf("[单词] ✗ v3 索引表非单调 (第 %u 项)\n", (unsigned)(i + 1));
      return false;
    }
  }

  // ---- 读入记录区 ----
  const uint32_t n = dataBytes;
  g_buf = (uint8_t*)wcAlloc(n ? n : 1);
  if (!g_buf) {
    Serial.printf("[单词] ✗ 记录区缓冲分配失败 (需 %u 字节)\n", (unsigned)n);
    return false;
  }
  if (n && !(f.seek(dataStart) && f.read(g_buf, n) == (int)n)) {
    Serial.println("[单词] ✗ 记录区读取失败");
    return false;
  }
  g_bufCap = n;

  // ---- CRC32 校验 (整本完整性, 损坏立刻可见) ----
  const uint32_t crc = wcCrc32End(wcCrc32(g_buf, n));
  if (crc != crcExpect) {
    Serial.printf("[单词] ✗ CRC32 校验失败: 文件 0x%08X, 实算 0x%08X → 词库损坏, 请重新生成\n",
                  (unsigned)crcExpect, (unsigned)crc);
    return false;
  }

  // ---- 行索引 ----
  g_off6 = (uint32_t*)wcAlloc((size_t)total * 6 * sizeof(uint32_t));
  g_len6 = (uint8_t*)wcAlloc((size_t)total * 6);
  if (!g_off6 || !g_len6) {
    Serial.printf("[单词] ✗ 行索引分配失败 (total=%u)\n", (unsigned)total);
    return false;
  }

  uint32_t off = 0;
  for (uint32_t i = 0; i < total; i++) {
    const uint32_t recLen = idx[i + 1] - idx[i];
    if (recLen < 12) {
      Serial.printf("[单词] ✗ 第 %u 条记录过短 (%u 字节)\n", (unsigned)(i + 1), (unsigned)recLen);
      return false;
    }
    const uint8_t* rec = g_buf + idx[i];

    // 先校验长度表自洽 (6 行合计 + 12 == 本条记录长度)
    uint32_t sum = 0;
    for (int r = 0; r < 6; r++) sum += rdU16LE(rec + r * 2);
    if (sum + 12u != recLen) {
      Serial.printf("[单词] ✗ 第 %u 条长度表不自洽: 6 行合计 %u + 12 ≠ 记录 %u\n",
                    (unsigned)(i + 1), (unsigned)sum, (unsigned)recLen);
      return false;
    }

    // ★ 不做任何搬移: g_off6 直接指向记录区内的文本位置。
    //   (原地搬移会覆盖后面尚未解析的记录 —— 这是必须避免的坑)
    uint32_t p = idx[i] + 12;
    for (int r = 0; r < 6; r++) {
      const uint16_t L = rdU16LE(rec + r * 2);
      g_off6[i * 6 + r] = p;
      g_len6[i * 6 + r] = (uint8_t)L;
      off += L;
      p   += L;
    }
  }
  g_bufLen    = off;
  g_rowsReady = true;
  Serial.printf("[单词] v3 载入完成: %u 词, 文本 %u 字节 / 记录区 %u 字节, CRC32 0x%08X ✓\n",
                (unsigned)total, (unsigned)off, (unsigned)n, (unsigned)crc);
  return true;
}

//   返回 false 时已把 g_* 清干净 (可安全重试)
static bool loadAllIntoPsram(File& f, uint32_t total) {
  g_bufCap = (uint32_t)f.size();
  if (g_bufCap < WC_HDR_SIZE) {
    Serial.printf("[单词] ✗ 文件过小: %u 字节\n", (unsigned)g_bufCap);
    return false;
  }

  // ---- 1) 读索引表 (total × u32BE, 存的是"相对记录区"的偏移) ----
  uint32_t* idxTab = (uint32_t*)wcAlloc((size_t)total * 4);
  if (!idxTab) {
    Serial.println("[单词] ✗ 索引表分配失败");
    return false;
  }
  if (!f.seek(WC_HDR_SIZE) || f.read((uint8_t*)idxTab, total * 4) != (int)(total * 4)) {
    Serial.println("[单词] ✗ 索引表读取失败");
    free(idxTab);
    return false;
  }
  // 索引值只做统计, **绝不能改写**:
  //   之前把越界项兜底成 0, 结果所有坏索引都指向第 1 条记录,
  //   界面表现就是"从某个词开始全部显示成第一个单词"。
  uint32_t badIdx = 0, firstBad = 0xFFFFFFFFu;
  for (uint32_t i = 0; i < total; i++) {
    if (idxTab[i] >= g_bufCap) {
      if (firstBad == 0xFFFFFFFFu) firstBad = i;
      badIdx++;
    }
  }
  if (badIdx) {
    Serial.printf("[单词] ⚠ 索引表有 %u 个越界项 (首个在第 %u 个) → 这些词将留空\n",
                  (unsigned)badIdx, (unsigned)(firstBad + 1));
  }

  // ---- 2) 分配文本缓冲 + 行索引 ----
  g_buf = (uint8_t*)wcAlloc(g_bufCap);
  if (!g_buf) {
    Serial.printf("[单词] ✗ 词库缓冲分配失败 (需 %u 字节, PSRAM 不足?)\n", (unsigned)g_bufCap);
    free(idxTab);
    return false;
  }
  g_off6 = (uint32_t*)wcAlloc((size_t)total * 6 * sizeof(uint32_t));
  g_len6 = (uint8_t*)wcAlloc((size_t)total * 6);
  if (!g_off6 || !g_len6) {
    Serial.printf("[单词] ✗ 行索引分配失败 (total=%u)\n", (unsigned)total);
    free(idxTab);
    return false;
  }
  Serial.printf("[单词] 文件 %u 字节, 记录区起点 %u, 索引表止于 %u\n",
                (unsigned)g_bufCap, (unsigned)g_dataStart, (unsigned)(16 + total * 4));

  // ---- 3) 逐条按【索引表绝对偏移】读取 ----
  //   ★ 不再顺序读: 记录之间若有异常间距/填充, 顺序读会整本错位;
  //     按索引表 seek 到每条自己的起点, 逐条独立, 互不影响。
  uint32_t n = 0;
  uint32_t bad = 0;
  for (uint32_t i = 0; i < total; i++) {
    const uint32_t abs = g_dataStart + idxTab[i];
    if (abs + 12u > g_bufCap) {                   // 连 6 个长度都放不下
      if (bad < 3) Serial.printf("[单词] ⚠ 第 %u 词起点越界 (%u), 跳过\n",
                                 (unsigned)(i + 1), (unsigned)abs);
      bad++;
      for (int r = 0; r < 6; r++) { g_off6[i * 6 + r] = n; g_len6[i * 6 + r] = 0; }
      continue;
    }
    if (!f.seek(abs)) {
      Serial.printf("[单词] ✗ 第 %u 词 seek 失败 (%u)\n", (unsigned)(i + 1), (unsigned)abs);
      free(idxTab); return false;
    }
    for (int r = 0; r < 6; r++) {
      uint8_t lb[2];
      if (f.read(lb, 2) != 2) {
        if (bad < 3) Serial.printf("[单词] ⚠ 第 %u 词 第 %d 行: 读长度失败, 置空\n",
                                   (unsigned)(i + 1), r + 1);
        bad++;
        g_off6[i * 6 + r] = n; g_len6[i * 6 + r] = 0;
        break;
      }
      const uint16_t len  = rdU16(lb);
      uint16_t       keep = (len < (WC_LINE_MAX - 1)) ? len : (WC_LINE_MAX - 1);

      if (i == 0 && r == 0) {
        Serial.printf("[单词] 首条第1行: len=%u (记录区起点 %u)\n",
                      (unsigned)len, (unsigned)g_dataStart);
      }

      if (keep > 0) {
        if (n + keep > g_bufCap) {                // 越过文件尾 → 截断而不是整本失败
          keep = (uint16_t)(g_bufCap - n);
          if (bad < 3) {
            Serial.printf("[单词] ⚠ 第 %u 词 第 %d 行: 文本越界, 截断为 %u\n",
                          (unsigned)(i + 1), r + 1, (unsigned)keep);
            bad++;
          }
        }
        const int got = (keep > 0) ? f.read(g_buf + n, keep) : 0;
        if (got != (int)keep) {
          if (bad < 3) Serial.printf("[单词] ⚠ 第 %u 词 第 %d 行: 读文本失败, 置空\n",
                                     (unsigned)(i + 1), r + 1);
          bad++;
          g_off6[i * 6 + r] = n; g_len6[i * 6 + r] = 0;
          break;
        }
        g_off6[i * 6 + r] = n;
        g_len6[i * 6 + r] = (uint8_t)keep;
        n += keep;
      } else {
        g_off6[i * 6 + r] = n;
        g_len6[i * 6 + r] = 0;
      }
    }
  }
  free(idxTab);
  g_bufLen    = n;
  g_rowsReady = true;
  Serial.printf("[单词] 载入完成: %u 词, 文本 %u/%u 字节%s\n",
                (unsigned)total, (unsigned)n, (unsigned)g_bufCap,
                bad ? " (有条目降级)" : "");
  return true;
}

// 打开词库; 成功返回 true
static bool openBook(const char* filename, bool dictate) {
  closeBook();
  if (!sdIsMounted()) {                 // ★ 确保 SD 已上电挂载
    Serial.println("[单词] ✗ SD 卡未就绪, 无法打开词库");
    return false;
  }

  char path[WC_NAME_MAX + 32];
  snprintf(path, sizeof(path), WC_DIR "/%s", filename);

  File f = stg::open(path, FILE_READ);
  if (!f) {
    Serial.printf("[单词] ✗ 打开失败: %s\n", path);
    return false;
  }

  // ---- 读文件头, 判定 v3 / v1 ----
  uint8_t h[WC3_HDR_SIZE];
  const size_t gotHdr = f.read(h, WC3_HDR_SIZE);
  if (gotHdr < WC_HDR_SIZE) {
    Serial.println("[单词] ✗ 词库文件损坏 (头不完整)");
    f.close();
    return false;
  }

  bool isV3 = false;
  uint32_t total = 0;
  if (gotHdr >= WC3_HDR_SIZE && rdU32LE(h) == WC3_MAGIC && rdU16LE(h + 4) == WC3_VER) {
    isV3  = true;
    total = rdU32LE(h + 8);
    g_dataStart = rdU32LE(h + 12);
  } else if (h[0] == 'L' && h[1] == 'W' && h[2] == 'R' && h[3] == 'D' && h[4] == 0x01) {
    total = rdU32(h + 8);
    g_dataStart = rdU32(h + 12);
  } else {
    Serial.printf("[单词] ✗ 词库文件损坏 (魔数不符: %02X %02X %02X %02X)\n",
                  h[0], h[1], h[2], h[3]);
    f.close();
    return false;
  }
  if (total == 0 || total > WC_MAX_WORDS) {
    Serial.printf("[单词] ✗ 词库文件损坏 (词数 %u 越界)\n", (unsigned)total);
    f.close();
    return false;
  }

  snprintf(g_name, sizeof(g_name), "%s", filename);
  g_total = total;

  // ---- v1: 校验 DataStartOffset (旧格式字段可能被写坏) ----
  uint32_t* idxV3 = nullptr;
  if (!isV3) {
    const uint32_t stdStart = 16u + total * 4u;
    if (g_dataStart < stdStart || g_dataStart > stdStart + 64u) {
      Serial.printf("[单词] ⚠ v1 DataStart 字段异常: 文件写 %u, 公式应为 %u → 用公式值\n",
                    (unsigned)g_dataStart, (unsigned)stdStart);
      g_dataStart = stdStart;
    } else if (g_dataStart != stdStart) {
      Serial.printf("[单词] 注: DataStart=%u (公式 %u, 差 %d 字节, 按文件值读)\n",
                    (unsigned)g_dataStart, (unsigned)stdStart,
                    (int)(g_dataStart - stdStart));
    }
  } else {
    // ---- v3: 读 (total+1) 个 u32 索引项 ----
    idxV3 = (uint32_t*)wcAlloc((size_t)(total + 1) * 4);
    if (!idxV3) {
      Serial.println("[单词] ✗ v3 索引表分配失败");
      f.close();
      return false;
    }
    if (!f.seek(WC3_HDR_SIZE) ||
        f.read((uint8_t*)idxV3, (total + 1) * 4) != (int)((total + 1) * 4)) {
      Serial.println("[单词] ✗ v3 索引表读取失败");
      free(idxV3);
      f.close();
      return false;
    }
  }

  // 顺序表 / 首字母表 / 状态位图
  g_order   = (uint16_t*)wcAlloc((size_t)total * sizeof(uint16_t));
  g_first   = (uint8_t*)wcAlloc(total);
  g_weak    = (uint8_t*)wcAlloc(total);
  g_weakNew = (uint8_t*)wcAlloc(total);
  if (!g_order || !g_first || !g_weak || !g_weakNew) {
    Serial.println("[单词] ✗ 索引/状态分配失败");
    f.close();
    closeBook();
    return false;
  }
  memset(g_weak, 0, total);
  memset(g_weakNew, 0, total);
  memset(g_first, 0x7F, total);
  loadStateRaw(g_name, g_weak, total);        // 无状态文件就保持全 0

  // ★ 整本载入 PSRAM (按格式分流)
  const bool loadOk = isV3 ? loadAllV3(f, total, h, idxV3)
                           : loadAllIntoPsram(f, total);
  if (idxV3) { free(idxV3); idxV3 = nullptr; }
  if (!loadOk) {
    f.close();
    closeBook();
    return false;
  }
  f.close();

  g_pos       = 0;
  g_revealed  = false;
  g_dictate   = dictate;
  g_open      = true;
  // ★★ 恢复这本词库上次的设置 (2026-10-14) ★★
  //   排序必须先恢复再 applySort(); 位置 pos 则要等显示序建好之后才能用
  //   (pos 是"显示序里的第几个词", 换了排序含义就变了, 所以只认 sort 一致的情况)。
  const WcMeta* m = metaFind(g_name);
  if (m && m->sort <= WC_SORT_RANDOM) g_sort = m->sort;
  applySort();
  if (m && m->sort == g_sort && m->pos > 0 && m->pos < g_total) {
    g_pos = m->pos;
    Serial.printf("[单词] 恢复上次位置: 第 %u/%u 词\n",
                  (unsigned)(g_pos + 1), (unsigned)g_total);
  }
  Serial.printf("[单词] 已打开《%s》%u 词, 排序=%s\n",
                g_name, (unsigned)g_total, SORT_NAMES[g_sort]);
  return true;
}

// 取第 i 个**原序号**词的第 r 行文本 (从 PSRAM 取, 零 SD 访问)
static const char* rowPtr(uint32_t idx, int r, uint16_t& lenOut) {
  if (!g_open || !g_rowsReady || idx >= g_total || r < 0 || r >= 6) {
    lenOut = 0; return "";
  }
  const uint32_t off = g_off6[idx * 6 + r];
  const uint16_t len = g_len6[idx * 6 + r];
  lenOut = len;
  if (len == 0) return "";
  // 行文本以 NUL 结尾? 为了能当 C 字符串用, 这里确保 buf 里每条文本后面
  //   不一定是 NUL —— 所以调用方必须用 lenOut, 不能依赖 strlen。
  return (const char*)(g_buf + off);
}

// 把第 i 个词 (原序号) 的 6 行拷进 g_line 并补 NUL
static void loadLines(uint32_t idx) {
  for (int r = 0; r < 6; r++) {
    uint16_t len = 0;
    const char* p = rowPtr(idx, r, len);
    if (len > WC_LINE_MAX - 1) len = WC_LINE_MAX - 1;
    if (len > 0) memcpy(g_line[r], p, len);
    g_line[r][len] = 0;
    g_lineLen[r]   = len;
  }
}

// 载入当前显示位置的词
static bool loadCurrent() {
  if (!g_open || g_order == nullptr || g_pos >= g_total) return false;
  const uint32_t idx = g_order[g_pos];
  if (g_lineIdx != idx) {
    loadLines(idx);
    g_lineIdx = idx;
  }
  return true;
}

// 载入显示序第 pos 个词 (不改 g_pos, 供核对页逐行取用)
static bool loadAt(uint32_t pos) {
  if (!g_open || !g_order || pos >= g_total) return false;
  loadLines(g_order[pos]);
  g_lineIdx = g_order[pos];
  return true;
}

static uint32_t curIndex() { return (g_order && g_pos < g_total) ? g_order[g_pos] : 0; }
static bool isWeakNew(uint32_t displayPos) {
  if (!g_weakNew || displayPos >= g_total) return false;
  return g_weakNew[g_order[displayPos]] != 0;
}
static bool isWeakOld(uint32_t displayPos) {
  if (!g_weak || displayPos >= g_total) return false;
  return g_weak[g_order[displayPos]] != 0;
}

// 显示名 = 文件名去掉 .liwarewords
static void displayName(char* out, size_t n) {
  snprintf(out, n, "%s", g_name);
  char* dot = strrchr(out, '.');
  if (dot) *dot = 0;
}

// 结束背诵: 状态落盘
static void finishDictate() {
  if (!g_open) return;
  if (g_dictate) saveState();
  g_dictate  = false;
  g_infoDirty = true;
}

// 主界面用: 读"正背诵词库"并算已掌握数
static void refreshActiveInfo() {
  g_activeName[0] = 0; g_activeTotal = 0; g_activeMastered = 0;
  if (!sdIsMounted()) return;           // ★ 主界面随时可能调它, 先确保 SD 就绪

  File f = stg::open(WC_ACTIVE_FILE, FILE_READ);
  if (!f) return;
  String s = f.readStringUntil('\n');
  f.close();
  s.trim();
  if (s.length() == 0 || s.length() >= WC_NAME_MAX) return;
  snprintf(g_activeName, sizeof(g_activeName), "%s", s.c_str());

  char path[WC_NAME_MAX + 32];
  snprintf(path, sizeof(path), WC_DIR "/%s", g_activeName);
  uint32_t total = 0, ds = 0;
  if (!readHeader(path, total, ds)) { g_activeName[0] = 0; return; }
  g_activeTotal = total;

  uint16_t mastered = 0; bool started = false;
  masteredOf(g_activeName, total, mastered, started);
  g_activeMastered = started ? mastered : 0;
}

// 设置"开始学习"开关: on=写 Active 文件, off=删除
static bool setActiveBook(const char* filename, bool on) {
  if (!sdIsMounted()) return false;     // ★ 确保 SD 就绪
  if (!on) {
    stg::remove(WC_ACTIVE_FILE);
    g_activeName[0] = 0; g_activeTotal = 0; g_activeMastered = 0;
    g_infoDirty = true;
    return true;
  }
  ensureInfoDir();
  File f = stg::open(WC_ACTIVE_FILE, FILE_WRITE);
  if (!f) return false;
  f.print(filename);
  f.print('\n');
  f.close();
  snprintf(g_activeName, sizeof(g_activeName), "%s", filename);
  refreshActiveInfo();
  g_infoDirty = true;
  return true;
}

}  // namespace wc

#endif  // WORDCARD_H
