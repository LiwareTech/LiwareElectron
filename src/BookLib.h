// ============================================================
// LiwareElectron Gen1 Standard — 「我的书库」数据层 (BookLib)
// ------------------------------------------------------------
//   目录   : /Novels (只扫这一层, 不递归子目录)
//   格式   : .txt / .md / .csv (扩展名大小写不敏感)
//   书名   : 文件名去扩展名
//   排序   : 固定「最近阅读优先」, **没有排序设置项**
//            /bookinfo/ReadOrder.LiwareSysFile 记录  序号|文件名|
//              · 读过的   → 按序号**倒序** (最近读的排最前)
//              · 没读过的 → 按文件名升序排在后
//   迁移   : 卡根目录的 .txt 由开机整理任务搬进 /Novels (md/csv 不搬)
//   上限   : BOOK_MAX = 512 本; BookItem ~264B × 512 ≈ 135KB → PSRAM
//
//   ★ 这个文件只做数据 (扫描/排序/顺序文件/删除/迁移), 不碰 display/字体;
//     列表与设置页的绘制全在 main.cpp (与 Gallery.h / WordCard.h 的分层一致)。
// ============================================================
#ifndef BOOKLIB_H
#define BOOKLIB_H

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>

#define BOOK_DIR         "/Novels"
#define BOOK_INFO_DIR    "/bookinfo"
#define BOOK_ORDER_FILE  "/bookinfo/ReadOrder.LiwareSysFile"
#define BOOK_ORDER_TAG   "#LiwareReadOrder"
#define BOOK_MAX         512
#define BOOK_NAME_MAX    96
#define BOOK_PATH_MAX    160

namespace bk {

struct BookItem {
  char     name[BOOK_NAME_MAX];   // 文件名 (含扩展名)
  char     path[BOOK_PATH_MAX];   // 相对挂载点路径 (SD_MMC.remove/open 用)
  uint32_t size;                  // 字节数
  uint32_t mtime;                 // 修改时间 (阅读索引的版本向量之一)
  uint32_t order;                 // 阅读序号 (0 = 从没读过)
};

// ==================== 设置项 ====================
// ★ 这里用 const 而不是 #define: main.cpp 里全部以 bk::XXX 访问,
//   宏会被预处理器展开成 bk::5 这样的非法 token (编译报 "expected unqualified-id")。
// 阅读超时时间: 无操作多久进入休眠 (优先级高于系统默认的休眠设置)
static const uint8_t BOOK_SLEEP_N = 5;
static const uint16_t BOOK_SLEEP_SEC[BOOK_SLEEP_N] = { 30, 60, 120, 300, 600 };
static const char* const BOOK_SLEEP_NAME[BOOK_SLEEP_N] = { "30s", "1min", "2min", "5min", "10min" };

// 屏幕断电时间: 无操作多久关掉 EPD 电源 (必须 <= 阅读超时)
static const uint8_t BOOK_OFF_N = 5;
static const uint16_t BOOK_OFF_SEC[BOOK_OFF_N] = { 30, 60, 90, 120, 300 };
static const char* const BOOK_OFF_NAME[BOOK_OFF_N] = { "30s", "60s", "90s", "2min", "5min" };

// 刷新频次: 阈值的含义 = **最大连续局刷次数**, 累计到该值就整屏全刷一次消残影
//   极速 24/24/15、中档 12/6/5、保守 6/3/3  (列表 / 卡片 / 阅读)
static const uint8_t BOOK_REF_N = 3;
static const char* const BOOK_REF_NAME[BOOK_REF_N] = { "极速", "中档", "保守" };
static const uint8_t BOOK_REF_LIST[BOOK_REF_N] = { 24, 12, 6 };
static const uint8_t BOOK_REF_CARD[BOOK_REF_N] = { 24, 6, 3 };
static const uint8_t BOOK_REF_READ[BOOK_REF_N] = { 15, 5, 3 };   // 阅读页连续局刷上限

// 书库风格
static const uint8_t BOOK_STYLE_LIST = 0;
static const uint8_t BOOK_STYLE_CARD = 1;
static const char* const BOOK_STYLE_NAME[2] = { "列表式", "卡片式" };

struct BookSet {
  uint8_t sleepIdx;   // BOOK_SLEEP_* 下标
  uint8_t offIdx;     // BOOK_OFF_* 下标
  uint8_t refIdx;     // BOOK_REF_* 下标
  uint8_t style;      // BOOK_STYLE_*
};

// ★ 默认值: 超时 2min / 断电 2min / 刷新「保守」(列表 6 页一全刷, 与需求
//   "5 页内局刷"最接近) / 列表式
static BookSet     g_set    = { 2, 3, 2, BOOK_STYLE_LIST };
static BookItem*   g_books  = nullptr;
static int         g_bookN  = 0;

// ---------------- 小工具 ----------------
// 按挂载点前缀剥掉 File::path() 的 "/sdcard"
static String bookRelPath(const String& full) {
  const String mp = String("/sdcard");
  if (full == mp) return String("/");
  if (full.startsWith(mp + "/")) return full.substring(mp.length());
  return full;
}

// 扩展名判定: txt / md / csv
static const char* bookFmtOf(const char* name) {
  const char* dot = strrchr(name, '.');
  if (!dot) return nullptr;
  if (!strcasecmp(dot, ".txt")) return "txt";
  if (!strcasecmp(dot, ".md"))  return "md";
  if (!strcasecmp(dot, ".csv")) return "csv";
  return nullptr;
}

// 书名 = 文件名去扩展名
static void bookTitleOf(const char* name, char* out, size_t n) {
  snprintf(out, n, "%s", name);
  char* dot = strrchr(out, '.');
  if (dot && dot != out) *dot = 0;
}

// 大小显示: B / KB / MB —— KB/MB 保留一位小数 (四舍五入, 如 2.4MB)
static void bookSizeStr(uint32_t sz, char* out, size_t n) {
  if (sz < 1024u)                  snprintf(out, n, "%uB",  (unsigned)sz);
  else if (sz < 1024u * 1024u)     snprintf(out, n, "%.1fKB", (double)sz / 1024.0);
  else                             snprintf(out, n, "%.1fMB", (double)sz / (1024.0 * 1024.0));
}

static bool bookBufEnsure() {
  if (g_books) return true;
  g_books = (BookItem*)heap_caps_malloc(sizeof(BookItem) * (size_t)BOOK_MAX, MALLOC_CAP_SPIRAM);
  if (!g_books) g_books = (BookItem*)malloc(sizeof(BookItem) * (size_t)BOOK_MAX);
  if (g_books) Serial.printf("[书库] 列表: PSRAM (%u 字节, %d 本位)\n",
                             (unsigned)(sizeof(BookItem) * (size_t)BOOK_MAX), BOOK_MAX);
  return g_books != nullptr;
}

static void bookBufRelease() {
  if (g_books) { free(g_books); g_books = nullptr; }
  g_bookN = 0;
  Serial.println("[书库] 列表已释放 (PSRAM)");
}

// 读一行 (丢弃 \r), 返回是否有内容
static bool bookReadLine(File& f, char* out, size_t n) {
  size_t i = 0;
  while (true) {
    int c = f.read();
    if (c < 0) break;
    if (c == '\n') break;
    if (c == '\r') continue;
    if (i + 1 < n) out[i++] = (char)c;
  }
  out[i] = 0;
  return i > 0;
}

static int bookFind(const char* name) {
  for (int i = 0; i < g_bookN; i++)
    if (!strcmp(g_books[i].name, name)) return i;
  return -1;
}

// ---------------- 阅读顺序文件 ----------------
// 格式:  #LiwareReadOrder|v1|
//        序号|文件名|
//   ★ 序号只增不减, 打开一本书 = 给它一个 max+1; 读取时按序号倒序排。
static void bookOrderLoad() {
  for (int i = 0; i < g_bookN; i++) g_books[i].order = 0;

  File f = stg::open(BOOK_ORDER_FILE, FILE_READ);
  if (!f) return;

  char line[BOOK_NAME_MAX + 24];
  bookReadLine(f, line, sizeof(line));            // 头行 (不校验内容, 兼容手改)
  while (bookReadLine(f, line, sizeof(line))) {
    char* bar = strchr(line, '|');
    if (!bar) continue;
    *bar = 0;
    const uint32_t ord = (uint32_t)strtoul(line, nullptr, 10);
    char* nm = bar + 1;
    char* bar2 = strchr(nm, '|');
    if (bar2) *bar2 = 0;
    if (!ord || !nm[0]) continue;
    const int idx = bookFind(nm);
    if (idx >= 0) g_books[idx].order = ord;
  }
  f.close();
}

static bool bookOrderWrite() {
  if (!stg::exists(BOOK_INFO_DIR)) stg::mkdir(BOOK_INFO_DIR);
  File f = stg::open(BOOK_ORDER_FILE, FILE_WRITE);
  if (!f) {
    Serial.println("[书库] ⚠ 阅读顺序写入失败");
    return false;
  }
  f.printf("%s|v1|\n", BOOK_ORDER_TAG);
  int n = 0;
  for (int i = 0; i < g_bookN; i++) {
    if (!g_books[i].order) continue;
    f.printf("%u|%s|\n", (unsigned)g_books[i].order, g_books[i].name);
    n++;
  }
  f.close();
  Serial.printf("[书库] 阅读顺序已保存 (%d 本读过)\n", n);
  return true;
}

// 打开一本书时调用: 给它新的最大序号 (最近阅读优先)
static void bookOrderTouch(const char* name) {
  const int idx = bookFind(name);
  if (idx < 0) return;
  uint32_t maxO = 0;
  for (int i = 0; i < g_bookN; i++)
    if (g_books[i].order > maxO) maxO = g_books[i].order;
  g_books[idx].order = maxO + 1;
  bookOrderWrite();
  Serial.printf("[书库] 标记最近阅读: %s (序号 %u)\n", name, (unsigned)g_books[idx].order);
}

// ---------------- 排序: 最近阅读优先 ----------------
static int bookCmp(const void* a, const void* b) {
  const BookItem* x = (const BookItem*)a;
  const BookItem* y = (const BookItem*)b;
  if (x->order && y->order) {
    if (x->order != y->order) return (x->order > y->order) ? -1 : 1;
    return strcasecmp(x->name, y->name);
  }
  if (x->order) return -1;      // 读过的永远在没读过的前面
  if (y->order) return 1;
  return strcasecmp(x->name, y->name);
}

// ---------------- 扫描 ----------------
// 返回: -1 = SD/目录不可用 (UI 显示专用提示页); >=0 = 收录本数
static int bookScan() {
  g_bookN = 0;
  if (!bookBufEnsure()) return -1;

  File d = stg::open(BOOK_DIR);
  if (!d || !d.isDirectory()) {
    if (d) d.close();
    return -1;
  }

  File f = d.openNextFile();
  while (f && g_bookN < BOOK_MAX) {
    const String name = f.name();
    if (f.isDirectory() || name.startsWith(".") || !bookFmtOf(name.c_str())) {
      f.close();
      f = d.openNextFile();
      continue;
    }
    BookItem& b = g_books[g_bookN++];
    snprintf(b.name, sizeof(b.name), "%s", name.c_str());
    snprintf(b.path, sizeof(b.path), "%s", bookRelPath(String(f.path())).c_str());
    b.size  = (uint32_t)f.size();
    b.mtime = (uint32_t)f.getLastWrite();
    b.order = 0;
    f.close();
    f = d.openNextFile();
  }
  d.close();

  bookOrderLoad();
  qsort(g_books, (size_t)g_bookN, sizeof(BookItem), bookCmp);

  Serial.printf("[书库] 扫描到 %d 本 (/Novels, 最近阅读优先)\n", g_bookN);
  return g_bookN;
}

// ---------------- 删除 ----------------
static bool bookDelete(int idx) {
  if (idx < 0 || idx >= g_bookN) return false;
  char name[BOOK_NAME_MAX];
  snprintf(name, sizeof(name), "%s", g_books[idx].name);

  if (!stg::remove(g_books[idx].path)) {
    Serial.printf("[书库] ✗ 删除失败: %s\n", g_books[idx].path);
    return false;
  }
  for (int i = idx; i < g_bookN - 1; i++) g_books[i] = g_books[i + 1];
  g_bookN--;
  bookOrderWrite();                 // 顺序文件里也把这本书去掉
  Serial.printf("[书库] 已删除: %s (剩 %d 本)\n", name, g_bookN);
  return true;
}

// ---------------- 卡根目录 .txt 迁移 ----------------
// 开机整理: 根目录的 txt 搬进 /Novels (只搬 txt; md/csv 不动)
static int bookMigrateRootTxt() {
  if (!stg::exists(BOOK_DIR)) stg::mkdir(BOOK_DIR);

  char names[24][BOOK_NAME_MAX];
  int n = 0;
  File root = stg::open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f && n < 24; f = root.openNextFile()) {
    if (!f.isDirectory()) {
      const char* nm = f.name();
      const size_t len = strlen(nm);
      if (nm[0] != '.' && len > 4 && !strcasecmp(nm + len - 4, ".txt"))
        snprintf(names[n++], BOOK_NAME_MAX, "%s", nm);
    }
    f.close();
  }
  root.close();

  int moved = 0;
  for (int i = 0; i < n; i++) {
    char src[BOOK_NAME_MAX + 4], dst[BOOK_PATH_MAX];
    snprintf(src, sizeof(src), "/%s", names[i]);
    snprintf(dst, sizeof(dst), BOOK_DIR "/%s", names[i]);
    if (stg::rename(src, dst)) {
      moved++;
      Serial.printf("[书库] 根目录 txt 已迁移: %s → %s\n", src, dst);
    }
  }
  return moved;
}

}  // namespace bk

#endif  // BOOKLIB_H
