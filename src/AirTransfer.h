// ============================================================
// LiwareElectron Gen1 Standard — 空中传输 (AirTransfer, 2026-11-05)
// ------------------------------------------------------------
//   设置页光标停在 Reload 上长按 MID → 进入"空中传输"页:
//     同一局域网内用浏览器打开设备 IP, 即可向设备推送/管理文件。
//
//   ★ 存储选择:
//       有 SD 卡 (CD=高) → 文件写到 SD 卡 (按扩展名自动归类)
//       无 SD 卡 (CD=低) → 文件写到机身存储 (SPIFFS)
//     SPIFFS 上限 3.5MB (4.875MB 分区: 留 20% + 0.5MB 给索引文件)。
//
//   ★ 上传超限: 页面拿到 /api/info 的 free 字段后, 若文件更大就弹
//     "该文件过大, 是否截断以便传输?" —— 选"是"用 File.slice() 截断再传,
//     选"否"跳过该文件。服务端也会再兜底 (超过剩余空间立即中止并删除半截文件)。
//
//   ★ 页面: 设备信息 / 机身存储占用 / 传输文件 / 文件管理 (列表·删除·格式化 SPIFFS)
// ============================================================
#ifndef AIRTRANSFER_H
#define AIRTRANSFER_H

#include <WebServer.h>
#include <WiFi.h>
#include <FS.h>
#include "Storage.h"

#define AIR_STORE_LIMIT   (3500u * 1024u)     // 机身存储可用上限 3.5MB

static WebServer g_airWeb(80);
static bool      g_airOn = false;
static char      g_airUpMsg[96] = "";

// 上传状态
static File     g_airUpFile;
static String   g_airUpPath;
static uint32_t g_airUpWritten = 0;
static uint32_t g_airUpLimit   = 0;
static bool     g_airUpTooBig  = false;
static bool     g_airUpFail    = false;

// 按扩展名归类 (方案 A)
static const char* airDirFor(const String& name) {
  String n = name;
  n.toLowerCase();
  if (n.endsWith(".txt") || n.endsWith(".epub") || n.endsWith(".md") ||
      n.endsWith(".log") || n.endsWith(".json") || n.endsWith(".csv")) return "/Novels";
  if (n.endsWith(".mp3") || n.endsWith(".flac") || n.endsWith(".wav") ||
      n.endsWith(".m4a") || n.endsWith(".aac") || n.endsWith(".ogg") || n.endsWith(".lrc")) return "/Music";
  if (n.endsWith(".png") || n.endsWith(".jpg") || n.endsWith(".jpeg") ||
      n.endsWith(".bmp") || n.endsWith(".gif") || n.endsWith(".webp")) return "/Pictures";
  if (n.endsWith(".lua")) return "/scripts";
  return "/";
}

static void airEnsureDirs(fs::FS* f) {
  if (!f) return;
  static const char* const DIRS[] = { "/Novels", "/Music", "/Pictures", "/scripts", "/bookinfo" };
  for (unsigned i = 0; i < sizeof(DIRS) / sizeof(DIRS[0]); i++)
    if (!f->exists(DIRS[i])) f->mkdir(DIRS[i]);
}

// ============================================================
// ★ 2026-11-06: SD 容量必须用 64 位。
//   fs::FS::totalBytes()/usedBytes() 在 ESP32 上返回 size_t(32 位), 32GB 卡
//   直接溢出 (实测显示"只剩 330MB"), 所以改用 FAT 层的 esp_vfs_fat_info()。
// ============================================================
static void airSdUsage(uint64_t* total, uint64_t* used) {
  *total = 0;
  *used  = 0;
  if (!stg::sdReady()) return;
  // ★ SDMMCFS::totalBytes()/usedBytes() 本身就是 uint64_t
  //   (fs::FS 基类返回 size_t = 32 位, 32GB 卡会溢出成几百 MB)。
  *total = SD_MMC.totalBytes();
  *used  = SD_MMC.usedBytes();
}

// 字节数 → "1.8MB" / "24.3GB"
static void airFmtCap(char* out, size_t n, uint64_t bytes) {
  if (bytes >= (1ULL << 30))
    snprintf(out, n, "%.1fGB", (double)bytes / 1073741824.0);
  else if (bytes >= (1ULL << 20))
    snprintf(out, n, "%.1fMB", (double)bytes / 1048576.0);
  else
    snprintf(out, n, "%.1fKB", (double)bytes / 1024.0);
}

// 机身存储已用 / 上限
static uint32_t airStoreUsed() {
  return stg::spiffsReady() ? (uint32_t)SPIFFS.usedBytes() : 0;
}
static uint32_t airStoreFree() {
  const uint32_t used = airStoreUsed();
  return (used < AIR_STORE_LIMIT) ? (AIR_STORE_LIMIT - used) : 0;
}

// ============================================================
// ★ 2026-11-05: 有 SD 卡时, 把机身存储 (SPIFFS) 里的内容复制到 SD 卡对应目录
//   —— 用户在无卡状态下用浏览器推过小说/音乐, 插回卡后这些文件要能在
//     正常的 SD 路径下被阅读/音乐模块读到。
//   ★ 不覆盖 SD 上已存在的同名文件 (以 SD 为准)。
// ============================================================
static void airSyncSpiffsToSd() {
  if (!stg::sdReady() || !stg::spiffsReady()) return;
  static const char* const DIRS[] = { "/Novels", "/Music", "/Pictures", "/scripts" };
  uint8_t* buf = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
  if (!buf) buf = (uint8_t*)malloc(4096);
  if (!buf) return;

  int copied = 0;
  for (unsigned di = 0; di < sizeof(DIRS) / sizeof(DIRS[0]); di++) {
    if (!SPIFFS.exists(DIRS[di])) continue;   // ★ 不存在就不 open (否则刷 E 日志)
    File d = SPIFFS.open(DIRS[di]);
    if (!d || !d.isDirectory()) { if (d) d.close(); continue; }
    if (!SD_MMC.exists(DIRS[di])) SD_MMC.mkdir(DIRS[di]);
    for (File f = d.openNextFile(); f; f = d.openNextFile()) {
      if (f.isDirectory()) { f.close(); continue; }
      String nm = f.name();
      const int sl = nm.lastIndexOf('/');
      if (sl >= 0) nm = nm.substring(sl + 1);
      const String src = String(DIRS[di]) + "/" + nm;
      if (!SD_MMC.exists(src.c_str())) {
        File o = SD_MMC.open(src.c_str(), FILE_WRITE);
        if (o) {
          size_t n;
          while ((n = f.read(buf, 4096)) > 0) o.write(buf, n);
          o.close();
          copied++;
        }
      }
      f.close();
    }
    d.close();
  }
  free(buf);
  if (copied) Serial.printf("[存储] 机身存储 → SD 卡: 已同步 %d 个文件\n", copied);
}

// ============================================================
// 凭证类补全: /SystemFiles 下的文本文件 (WiFi 配置等) 双向合并
//   · 以行去重: SD ∪ SPIFFS, 两边都写回合并结果;
//   · 只处理 .LiwareSystemFiles 文本; 二进制/大文件跳过。
// ============================================================
static String airReadAll(fs::FS* fsys, const char* path) {
  // ★ 2026-11-16: 先判断存在 —— SPIFFS 对不存在的文件 open() 会刷一条 E 日志
  if (!fsys || !fsys->exists(path)) return String();
  File h = fsys->open(path);
  if (!h) return String();
  String s = h.readString();
  h.close();
  return s;
}

static void airSyncCreds() {
  if (!stg::sdReady() || !stg::spiffsReady()) return;
  if (!SD_MMC.exists("/SystemFiles")) SD_MMC.mkdir("/SystemFiles");
  if (!SPIFFS.exists("/SystemFiles")) SPIFFS.mkdir("/SystemFiles");

  if (!SD_MMC.exists("/SystemFiles")) return;   // ★ 先判断, 避免 E 日志
  File d = SD_MMC.open("/SystemFiles");
  if (!d || !d.isDirectory()) { if (d) d.close(); return; }

  int merged = 0;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String nm = f.name();
    const int sl = nm.lastIndexOf('/');
    if (sl >= 0) nm = nm.substring(sl + 1);
    f.close();
    if (!nm.endsWith(".LiwareSystemFiles")) continue;

    const String p = String("/SystemFiles/") + nm;
    String sSd = airReadAll(&SD_MMC, p.c_str());
    String sSp = airReadAll(&SPIFFS, p.c_str());

    if (sSd.length() == 0 && sSp.length() == 0) continue;

    // 合并: 以 SD 为基础, 把 SPIFFS 里 SD 没有的行补进来
    String out = sSd;
    int start = 0;
    while (start < (int)sSp.length()) {
      int end = sSp.indexOf('\n', start);
      if (end < 0) end = sSp.length();
      String line = sSp.substring(start, end);
      line.trim();
      if (line.length() && out.indexOf(line) < 0) {
        if (out.length() && !out.endsWith("\n")) out += "\n";
        out += line;
        out += "\n";
      }
      start = end + 1;
    }

    if (out != sSd) {
      File o = SD_MMC.open(p.c_str(), FILE_WRITE);
      if (o) { o.print(out); o.close(); merged++; }
    }
    if (out != sSp) {
      File o = SPIFFS.open(p.c_str(), FILE_WRITE);
      if (o) { o.print(out); o.close(); merged++; }
    }
  }
  d.close();
  if (merged) Serial.printf("[存储] 凭证类已互补 %d 处 (/SystemFiles)\n", merged);
}

// ============================================================
// 阅读进度: SPIFFS ↔ SD 同名进度文件, 取 mtime 较新的覆盖较旧的;
//   较旧那份的页码 → 追加到书签文件 (原位置不丢)。
// ============================================================
static void airSyncProgress() {
  if (!stg::sdReady() || !stg::spiffsReady()) return;
  if (!SD_MMC.exists("/Novels/Temp")) SD_MMC.mkdir("/Novels/Temp");
  if (!SPIFFS.exists("/Novels/Temp")) SPIFFS.mkdir("/Novels/Temp");
  if (!SD_MMC.exists("/Novels/BookMark")) SD_MMC.mkdir("/Novels/BookMark");
  if (!SPIFFS.exists("/Novels/BookMark")) SPIFFS.mkdir("/Novels/BookMark");

  if (!SD_MMC.exists("/Novels/Temp")) return;   // ★ 先判断, 避免 E 日志
  File d = SD_MMC.open("/Novels/Temp");
  if (!d || !d.isDirectory()) { if (d) d.close(); return; }

  int fixed = 0, marks = 0;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    String nm = f.name();
    const int sl = nm.lastIndexOf('/');
    if (sl >= 0) nm = nm.substring(sl + 1);
    const time_t tSd = f.getLastWrite();
    f.close();
    if (!nm.endsWith(".LiwareSystemFiles")) continue;

    const String p = String("/Novels/Temp/") + nm;
    if (!SPIFFS.exists(p.c_str())) {
      // SPIFFS 没有 → 直接复制过去
      File in = SD_MMC.open(p.c_str());
      if (!in) continue;
      File out = SPIFFS.open(p.c_str(), FILE_WRITE);
      if (out) { out.write(in); out.close(); fixed++; }
      in.close();
      continue;
    }

    File fSp = SPIFFS.open(p.c_str());
    const time_t tSp = fSp ? fSp.getLastWrite() : 0;
    if (fSp) fSp.close();
    if (tSp == tSd) continue;

    // 较旧的那份 → 取页码, 加书签; 然后用较新的覆盖
    const bool sdNewer = (tSd > tSp);
    fs::FS* oldFs = sdNewer ? (fs::FS*)&SPIFFS : (fs::FS*)&SD_MMC;
    fs::FS* newFs = sdNewer ? (fs::FS*)&SD_MMC : (fs::FS*)&SPIFFS;
    String content = airReadAll(oldFs, p.c_str());

    // 解析 LWREAD1 格式: 第 3 行是页码
    uint32_t oldPage = 0;
    {
      int ln = 0, start = 0;
      while (start < (int)content.length() && ln < 3) {
        int end = content.indexOf('\n', start);
        if (end < 0) end = content.length();
        if (ln == 2) { oldPage = (uint32_t)content.substring(start, end).toInt(); break; }
        ln++;
        start = end + 1;
      }
    }

    // 写书签 (按书名字段: 第 2 行 = 文件名)
    if (oldPage > 0) {
      String bookName;
      {
        int ln = 0, start = 0;
        while (start < (int)content.length() && ln < 2) {
          int end = content.indexOf('\n', start);
          if (end < 0) end = content.length();
          if (ln == 1) { bookName = content.substring(start, end); break; }
          ln++;
          start = end + 1;
        }
      }
      if (bookName.length()) {
        // 书名去扩展名
        int dot = bookName.lastIndexOf('.');
        String base = (dot > 0) ? bookName.substring(0, dot) : bookName;
        const String bmPath = String("/Novels/BookMark/") + base + ".LiwareSystemFiles";
        for (int k = 0; k < 2; k++) {
          fs::FS* f2 = (k == 0) ? (fs::FS*)&SD_MMC : (fs::FS*)&SPIFFS;
          String bm = airReadAll(f2, bmPath.c_str());
          char line[16];
          snprintf(line, sizeof(line), "%u", (unsigned)oldPage);
          if (bm.indexOf(line) < 0) {
            if (!bm.length()) bm = "LWBM1\n";
            bm += line;
            bm += "\n";
            File o = f2->open(bmPath.c_str(), FILE_WRITE);
            if (o) { o.print(bm); o.close(); marks++; }
          }
        }
      }
    }

    // 用较新的覆盖较旧的
    String newContent = airReadAll(newFs, p.c_str());
    if (newContent.length()) {
      File o = oldFs->open(p.c_str(), FILE_WRITE);
      if (o) { o.print(newContent); o.close(); fixed++; }
    }
  }
  d.close();
  if (fixed || marks)
    Serial.printf("[存储] 阅读进度: 新覆盖旧 %d 处, 旧位置加书签 %d 处\n", fixed, marks);
}

// ★ 2026-11-10: 双向互补 (两边缺的都补上; 同名以先存在的为准, 不覆盖)
static void airSyncBoth() {
  // ★ 2026-11-15 按需求:
  //   · 其余文件: **只 SPIFFS → SD** (SD 内容太多, 不再反向整目录补全);
  //   · 凭证类 (/SystemFiles, WiFi 等): 双向补全;
  //   · 阅读进度: 新的覆写旧的, 旧位置追加书签。
  airSyncSpiffsToSd();
  airSyncCreds();
  airSyncProgress();
}

// ---------------- 设备信息 ----------------
static void airInfoJson(String& out) {
  const bool sd = stg::sdReady();
  uint64_t sdTotal = 0, sdUsed = 0;
  if (sd) airSdUsage(&sdTotal, &sdUsed);
  const uint64_t sdFree = (sdTotal > sdUsed) ? (sdTotal - sdUsed) : 0;
  const uint64_t upTotal = millis() / 1000;
  out = "{";
  out += "\"ver\":\"" FW_VERSION "\",";
  out += "\"soc\":" + String((int)temperatureRead()) + ",";
  out += "\"uptime\":" + String((unsigned long)upTotal) + ",";
  out += "\"sd\":" + String(sd ? 1 : 0) + ",";
  // ★ 64 位: 用 double 输出 (JSON 数字, JS 在 2^53 内精确)
  out += "\"sdTotal\":" + String((double)sdTotal, 0) + ",";
  out += "\"sdUsed\":" + String((double)sdUsed, 0) + ",";
  out += "\"storeUsed\":" + String((unsigned long)airStoreUsed()) + ",";
  out += "\"storeLimit\":" + String((unsigned long)AIR_STORE_LIMIT) + ",";
  out += "\"free\":" + String((double)(sd ? sdFree : (uint64_t)airStoreFree()), 0) + ",";
  out += "\"target\":\"" + String(sd ? "SD" : "SPIFFS") + "\"";
  out += "}";
}

// ---------------- 文件列表 ----------------
static void airListJson(const String& dir, String& out) {
  fs::FS* f = stg::fsys();
  out = "[";
  if (f) {
    File d = f->open(dir);
    if (d && d.isDirectory()) {
      bool first = true;
      for (File e = d.openNextFile(); e; e = d.openNextFile()) {
        if (e.isDirectory()) { e.close(); continue; }
        if (!first) out += ",";
        first = false;
        String nm = e.name();
        const int sl = nm.lastIndexOf('/');
        if (sl >= 0) nm = nm.substring(sl + 1);
        out += "{\"n\":\"" + nm + "\",\"s\":" + String((unsigned long)e.size()) + "}";
        e.close();
      }
      d.close();
    }
  }
  out += "]";
}

// ---------------- 上传 ----------------
static void airUploadFinish(bool ok) {
  if (g_airUpFile) {
    g_airUpFile.close();
  }
  if (!ok && g_airUpPath.length()) stg::remove(g_airUpPath.c_str());
  g_airUpFile = File();
  g_airUpPath = "";
  g_airUpWritten = 0;
}

static void airHandleUpload() {
  HTTPUpload& up = g_airWeb.upload();

  if (up.status == UPLOAD_FILE_START) {
    g_airUpTooBig = false;
    g_airUpFail   = false;
    g_airUpWritten = 0;
    g_airUpPath = "";
    g_airUpFile = File();

    fs::FS* f = stg::fsys();
    if (!f) { g_airUpFail = true; snprintf(g_airUpMsg, sizeof(g_airUpMsg), "存储未就绪"); return; }
    airEnsureDirs(f);

    String name = up.filename;
    const int sl = name.lastIndexOf('/');
    if (sl >= 0) name = name.substring(sl + 1);
    if (name.length() == 0) { g_airUpFail = true; return; }

    // 剩余空间: SD 用真实剩余; SPIFFS 用 3.5MB 上限 - 已用
    // ★ 2026-11-06: 64 位算剩余, 再钳到 uint32 (单文件不可能超过 4GB)
    uint64_t freeB64 = 0;
    if (stg::usingSpiffs()) {
      freeB64 = airStoreFree();
    } else if (stg::sdReady()) {
      uint64_t st = 0, su = 0;
      airSdUsage(&st, &su);
      freeB64 = (st > su) ? (st - su) : 0;
    }
    const uint32_t freeB = (freeB64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)freeB64;
    g_airUpLimit = freeB;

    // 服务端兜底: 浏览器给了 totalSize 且明显超限 → 直接拒
    if (up.totalSize > freeB) {
      g_airUpTooBig = true;
      snprintf(g_airUpMsg, sizeof(g_airUpMsg), "文件过大 (%u > %u)",
               (unsigned)up.totalSize, (unsigned)freeB);
      return;
    }

    String path = String(airDirFor(name)) + "/" + name;
    g_airUpPath = path;
    g_airUpFile = f->open(path.c_str(), FILE_WRITE);
    if (!g_airUpFile) { g_airUpFail = true; snprintf(g_airUpMsg, sizeof(g_airUpMsg), "无法创建文件"); }
    return;
  }

  if (up.status == UPLOAD_FILE_WRITE) {
    if (g_airUpTooBig || g_airUpFail || !g_airUpFile) return;
    // 边写边卡上限 (浏览器可能没给 totalSize)
    if (g_airUpWritten + up.currentSize > g_airUpLimit) {
      g_airUpTooBig = true;
      airUploadFinish(false);
      return;
    }
    const size_t w = g_airUpFile.write(up.buf, up.currentSize);
    g_airUpWritten += (uint32_t)w;
    if (w != up.currentSize) { g_airUpFail = true; airUploadFinish(false); }
    // ★ 2026-12-11: 每 5 秒报一次进度 + 实时速率, 用来确认提速是否生效
    {
      static uint32_t s_t0 = 0, s_b0 = 0;
      const uint32_t nowMs = millis() ? millis() : 1;
      if (!s_t0) { s_t0 = nowMs; s_b0 = 0; }
      if ((uint32_t)(nowMs - s_t0) >= 5000UL) {
        const uint32_t dt = nowMs - s_t0;
        const uint32_t db = g_airUpWritten - s_b0;
        Serial.printf("[空中传输] 已收 %u KB / 速率 %u KB/s\n",
                      (unsigned)(g_airUpWritten >> 10),
                      (unsigned)((dt ? (db * 1000ULL / dt) : 0) >> 10));
        s_t0 = nowMs;
        s_b0 = g_airUpWritten;
      }
    }
    return;
  }

  if (up.status == UPLOAD_FILE_END) {
    if (g_airUpTooBig || g_airUpFail || !g_airUpFile) { airUploadFinish(false); return; }
    g_airUpFile.close();
    g_airUpFile = File();
    Serial.printf("[空中传输] 已上传 %s (%u 字节)\n", g_airUpPath.c_str(), (unsigned)g_airUpWritten);
    snprintf(g_airUpMsg, sizeof(g_airUpMsg), "已保存 %u 字节", (unsigned)g_airUpWritten);
    g_airUpPath = "";
    return;
  }

  if (up.status == UPLOAD_FILE_ABORTED) {
    airUploadFinish(false);
    snprintf(g_airUpMsg, sizeof(g_airUpMsg), "上传中止");
  }
}

// ---------------- 页面 ----------------
static String airPageHtml() {
  String h;
  h.reserve(4096);
  h += F("<!DOCTYPE html><html lang=zh><head><meta charset=utf-8>"
         "<meta name=viewport content='width=device-width,initial-scale=1'>"
         "<title>LiwareElectron 空中传输</title><style>"
         "body{font-family:system-ui,-apple-system,'Segoe UI',sans-serif;margin:0;background:#f3f4f6;color:#111}"
         ".wrap{max-width:760px;margin:0 auto;padding:16px}"
         "h1{font-size:18px;margin:8px 0 16px}"
         ".card{background:#fff;border-radius:12px;padding:14px 16px;margin-bottom:12px;box-shadow:0 1px 3px rgba(0,0,0,.08)}"
         ".row{display:flex;justify-content:space-between;padding:4px 0;font-size:14px}"
         ".k{color:#555}.v{font-weight:600}"
         ".bar{height:14px;background:#e5e7eb;border-radius:7px;overflow:hidden;margin:8px 0}"
         ".bar>i{display:block;height:100%;background:#111;width:0}"
         ".drop{border:2px dashed #cbd5e1;border-radius:12px;padding:26px;text-align:center;cursor:pointer;background:#fafafa}"
         ".drop.on{border-color:#111;background:#f0f0f0}"
         "button{border:0;border-radius:8px;padding:9px 14px;font-size:14px;background:#111;color:#fff;cursor:pointer}"
         "button.ghost{background:#e5e7eb;color:#111}"
         "ul{list-style:none;margin:0;padding:0}li{display:flex;justify-content:space-between;align-items:center;"
         "padding:8px 0;border-bottom:1px solid #eee;font-size:14px}"
         ".del{color:#dc2626;cursor:pointer;background:none;padding:4px 8px}"
         ".muted{color:#6b7280;font-size:12px}"
         "</style></head><body><div class=wrap>"
         "<h1>LiwareElectron Gen1 Standard · 空中传输</h1>");

  h += F("<div class=card><div style='font-weight:700;margin-bottom:6px'>设备信息</div>"
         "<div class=row><span class=k>系统版本</span><span class=v id=ver>-</span></div>"
         "<div class=row><span class=k>SoC 温度</span><span class=v id=soc>-</span></div>"
         "<div class=row><span class=k>开机时长</span><span class=v id=up>-</span></div>"
         "<div class=row><span class=k>SD 卡</span><span class=v id=sd>-</span></div>"
         "</div>");

  // ★ 2026-11-06 按需求: SD 卡也显示存储分析条 (仅插入时显示)
  h += F("<div class=card id=sdCard style='display:none'>"
         "<div style='font-weight:700'>SD 卡</div>"
         "<div class=bar><i id=sdBar></i></div>"
         "<div class=row><span class=k id=sdTxt>-</span><span class=v id=sdPct>-</span></div>"
         "</div>");

  h += F("<div class=card><div style='font-weight:700'>机身存储</div>"
         "<div class=bar><i id=bar></i></div>"
         "<div class=row><span class=k id=storeTxt>-</span><span class=v id=target>-</span></div>"
         "<div class=muted>上限 3.5MB（预留 20% + 0.5MB 给索引文件）</div></div>");

  h += F("<div class=card><div style='font-weight:700;margin-bottom:8px'>传输文件</div>"
         "<div class=drop id=drop>"
         "<div style='font-size:30px'>📁</div><div style='margin-top:6px'>点此上传文件 / 拖拽到这里</div>"
         "<div class=muted id=hint>有 SD 卡时优先写入 SD，否则写入机身存储</div>"
         "</div><input id=file type=file multiple hidden>"
         "<div id=prog class=muted style='margin-top:8px'></div></div>");

  // ★ 2026-11-15: 天气请求设置入口
  h += F("<div class=card><div style='font-weight:700'>天气请求</div>"
         "<div class=muted>配置和风 / 心知天气的 API（免费版支持：天气实况、"
         "逐日预报、生活指数、城市搜索）</div>"
         "<div style='margin-top:10px'><a href='/weather' "
         "style='display:inline-block;background:#111;color:#fff;padding:9px 14px;"
         "border-radius:8px;text-decoration:none;font-size:14px'>设置天气请求</a></div>"
         "</div>");

  h += F("<div class=card><div style='display:flex;justify-content:space-between;align-items:center'>"
         "<div style='font-weight:700'>文件管理</div>"
         "<div><button class=ghost id=fmt>格式化 SPIFFS</button></div></div>"
         "<div id=list class=muted style='margin-top:8px'>加载中…</div></div>");

  // JS
  h += F("<script>"
         "const $=id=>document.getElementById(id);"
         "let info={};"
         "function fmtB(n){n=Number(n)||0;if(n<1024)return n+' B';"
         "if(n<1048576)return (n/1024).toFixed(1)+' KB';"
         "if(n<1073741824)return (n/1048576).toFixed(1)+' MB';"
         "return (n/1073741824).toFixed(1)+' GB';}"
         "function upTxt(s){const h=Math.floor(s/3600),m=Math.floor(s%3600/60),x=s%60;"
         "return (h?h+'h':'')+m+'m'+x+'s';}"
         "async function loadInfo(){"
         "try{const r=await fetch('/api/info');info=await r.json();}catch(e){return;}"
         "$('ver').textContent=info.ver||'-';$('soc').textContent=(info.soc||0)+'°C';"
         "$('up').textContent=upTxt(info.uptime||0);"
         "$('sd').textContent=info.sd?('已插入 · '+fmtB(info.sdTotal-info.sdUsed)+' 可用'):'未插入';"
         "$('target').textContent=info.sd?'→ SD 卡':'→ 机身存储';"
         "const pct=Math.min(100,(info.storeUsed/info.storeLimit)*100);"
         "$('bar').style.width=pct.toFixed(1)+'%';"
         "$('storeTxt').textContent='机身存储 '+fmtB(info.storeUsed)+' / '+fmtB(info.storeLimit);"
         "$('hint').textContent=info.sd?'将写入 SD 卡':'将写入机身存储 (剩余 '+fmtB(info.free)+')';"
         "if(info.sd){const p=info.sdTotal?Math.min(100,info.sdUsed/info.sdTotal*100):0;"
         "$('sdCard').style.display='';"
         "$('sdBar').style.width=p.toFixed(1)+'%';"
         "$('sdTxt').textContent='已用 '+fmtB(info.sdUsed)+' / '+fmtB(info.sdTotal);"
         "$('sdPct').textContent=p.toFixed(1)+'%';}"
         "else{$('sdCard').style.display='none';}"
         "}"
         "async function loadList(dir){"
         "const el=$('list');el.textContent='加载中…';"
         "try{const r=await fetch('/api/list?dir='+encodeURIComponent(dir));const a=await r.json();"
         "if(!a.length){el.textContent='(空)';return;}"
         "el.textContent='';const ul=document.createElement('ul');"
         "a.forEach(f=>{const li=document.createElement('li');"
         "const sp=document.createElement('span');sp.textContent=f.n+'  ';"
         "const sz=document.createElement('span');sz.className='muted';sz.textContent=fmtB(f.s);"
         "const b=document.createElement('button');b.className='del';b.textContent='删除';"
         "b.onclick=async()=>{if(!confirm('删除 '+f.n+' ?'))return;"
         "await fetch('/api/delete?dir='+encodeURIComponent(dir)+'&name='+encodeURIComponent(f.n));loadAll();};"
         "li.appendChild(sp);li.appendChild(sz);li.appendChild(b);ul.appendChild(li);});el.appendChild(ul);}"
         "catch(e){el.textContent='加载失败';}}"
         "const DIRS=['/Novels','/Music','/Pictures','/scripts','/'];"
         "function loadAll(){const box=$('list');box.textContent='';"
         "DIRS.forEach(d=>{const t=document.createElement('div');t.style.fontWeight='700';"
         "t.style.marginTop='8px';t.textContent=d;box.appendChild(t);"
         "const dv=document.createElement('div');dv.id='d_'+d;box.appendChild(dv);"
         "fetch('/api/list?dir='+encodeURIComponent(d)).then(r=>r.json()).then(a=>{"
         "if(!a.length){dv.className='muted';dv.textContent='(空)';return;}"
         "dv.className='';const ul=document.createElement('ul');"
         "a.forEach(f=>{const li=document.createElement('li');"
         "const nm=document.createElement('span');nm.textContent=f.n;"
         "const sz=document.createElement('span');sz.className='muted';sz.textContent=fmtB(f.s);"
         "const b=document.createElement('button');b.className='del';b.textContent='删除';"
         "b.onclick=async()=>{if(!confirm('删除 '+f.n+' ?'))return;"
         "await fetch('/api/delete?dir='+encodeURIComponent(d)+'&name='+encodeURIComponent(f.n));loadAll();};"
         "li.appendChild(nm);li.appendChild(sz);li.appendChild(b);ul.appendChild(li);});dv.appendChild(ul);});});}"
         "async function uploadOne(file){"
         "return new Promise(resolve=>{"
         "let blob=file;"
         "if(file.size>info.free){"
         "if(!confirm('该文件过大，是否截断以便传输？\\n文件 '+fmtB(file.size)+'，可用 '+fmtB(info.free))){resolve();return;}"
         "blob=file.slice(0,info.free);}"
         "const fd=new FormData();fd.append('f',blob,file.name);"
         "const xhr=new XMLHttpRequest();xhr.open('POST','/upload');"
         "xhr.upload.onprogress=e=>{if(e.lengthComputable)$('prog').textContent=file.name+' '+Math.round(e.loaded/e.total*100)+'%';};"
         "xhr.onload=()=>{$('prog').textContent=file.name+' 完成';resolve();};"
         "xhr.onerror=()=>{$('prog').textContent=file.name+' 失败';resolve();};"
         "xhr.send(fd);});}"
         "async function uploadFiles(fs){"
         "for(const f of fs){await uploadOne(f);}"
         "$('prog').textContent='';await loadInfo();loadAll();}"
         "$('drop').onclick=()=>$('file').click();"
         "$('file').onchange=e=>uploadFiles([...e.target.files]);"
         "['dragenter','dragover'].forEach(t=>$('drop').addEventListener(t,e=>{e.preventDefault();$('drop').classList.add('on');}));"
         "['dragleave','drop'].forEach(t=>$('drop').addEventListener(t,e=>{e.preventDefault();$('drop').classList.remove('on');}));"
         "$('drop').addEventListener('drop',e=>{if(e.dataTransfer.files.length)uploadFiles([...e.dataTransfer.files]);});"
         "$('fmt').onclick=async()=>{if(!confirm('格式化机身存储(SPIFFS)？所有文件会丢失'))return;"
         "await fetch('/api/format');await loadInfo();loadAll();};"
         "loadInfo();loadAll();setInterval(loadInfo,5000);"
         "</script></div></body></html>");
  return h;
}

// ---------------- 路由 ----------------
static void airWebBegin() {
  if (g_airOn) return;
  g_airWeb.on("/", HTTP_GET, []() {
    g_airWeb.send(200, "text/html; charset=utf-8", airPageHtml());
  });

  g_airWeb.on("/api/info", HTTP_GET, []() {
    String j;
    airInfoJson(j);
    g_airWeb.send(200, "application/json", j);
  });

  g_airWeb.on("/api/list", HTTP_GET, []() {
    String dir = g_airWeb.arg("dir");
    if (!dir.startsWith("/")) dir = "/";
    String j;
    airListJson(dir, j);
    g_airWeb.send(200, "application/json", j);
  });

  g_airWeb.on("/api/delete", HTTP_GET, []() {
    String dir = g_airWeb.arg("dir");
    String nm  = g_airWeb.arg("name");
    if (!dir.startsWith("/") || nm.length() == 0 || nm.indexOf('/') >= 0) {
      g_airWeb.send(400, "application/json", "{\"ok\":0}");
      return;
    }
    const String path = dir + "/" + nm;
    const bool ok = stg::remove(path.c_str());
    Serial.printf("[空中传输] 删除 %s → %s\n", path.c_str(), ok ? "OK" : "失败");
    g_airWeb.send(200, "application/json", ok ? "{\"ok\":1}" : "{\"ok\":0}");
  });

  // ★ 2026-11-15: 天气请求设置 (与配网页共用同一份表单/存储)
  g_airWeb.on("/weather", HTTP_GET, []() {
    g_airWeb.send(200, "text/html; charset=utf-8", wxFormHtml());
  });
  g_airWeb.on("/weather/save", HTTP_POST, []() { wxHandleSave(g_airWeb); });

  g_airWeb.on("/api/format", HTTP_GET, []() {
    Serial.println("[空中传输] 格式化 SPIFFS");
    bool ok = false;
    if (stg::spiffsReady()) {
      SPIFFS.end();
      ok = SPIFFS.begin(true);
    }
    g_airWeb.send(200, "application/json", ok ? "{\"ok\":1}" : "{\"ok\":0}");
  });

  g_airWeb.on("/upload", HTTP_POST,
    []() {   // 收尾 (上传回调已经处理完文件, 这里只回状态)
      if (g_airUpTooBig) {
        g_airWeb.send(413, "application/json", "{\"ok\":0,\"err\":\"toolarge\"}");
      } else if (g_airUpFail) {
        g_airWeb.send(500, "application/json", "{\"ok\":0,\"err\":\"io\"}");
      } else {
        g_airWeb.send(200, "application/json", "{\"ok\":1}");
      }
    },
    airHandleUpload);

  g_airWeb.begin();
  g_airOn = true;
  Serial.printf("[空中传输] Web 服务已启动: http://%s/\n",
                WiFi.localIP().toString().c_str());
}

static void airWebEnd() {
  if (!g_airOn) return;
  g_airWeb.stop();
  g_airOn = false;
  Serial.println("[空中传输] Web 服务已停止");
}

static void airWebTick() {
  if (!g_airOn) return;
  // ★ 2026-12-11: 一轮主循环里多跑几次 handleClient。
  //   WebServer 每次 handleClient 只消费请求体的一小块 (≤1436B, 即一个 TCP MSS),
  //   吞吐 = 块大小 ÷ 主循环周期。多跑几次能让一次循环把已到达的数据全部收掉。
  for (int i = 0; i < 8; i++) g_airWeb.handleClient();
}

#endif  // AIRTRANSFER_H
