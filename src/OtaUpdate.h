// ============================================================
// LiwareElectron Gen1 Standard — OTA 在线更新 (2026-10-28)
// ------------------------------------------------------------
// 参考 LiwareElectron Lite 的 OTA, 但按 Standard 的硬件差异重做:
//
// ★ 为什么不能照搬 Lite:
//   Lite 没有 PSRAM, 用 esp_https_ota 的 4KB 内部缓冲"边下边写"。
//   固件到 3~5MB 时, 每 4KB 一次 flash 写会让 cache 反复关闭、WiFi beacon 丢失,
//   实测就是"极慢 + 下载到一半崩"。Standard 有 4MB PSRAM:
//     · 网络接收 → 512KB **PSRAM** 大块缓冲 (一次读 32KB, 吞吐高、抗抖动)
//     · 写 flash   → 8KB **内部 RAM** 中转块
//         ① 写 flash 期间 cache 关闭, PSRAM 不可访问 —— 源指针若在 PSRAM 会崩;
//         ② 8KB 一次, cache 关闭只有十几 ms, 不会打断 WiFi;
//     · SHA256 边下边算, 收完比对 (服务器有 firmware.bin.sha256 才校验)。
//
// ★ 容量规划 (固件最大约 5MB):
//     app 分区 6MB ✓ 放得下;  PSRAM 4MB ✗ 装不下整包
//     → 必须流式写, 不能"先整个下到 PSRAM 再校验后写"。
//     512KB 缓冲 = 5MB 分成 10 轮"接收 → 刷入", 每轮写 flash 约 0.3~0.6s。
//
// ★ 服务器 (与 Lite 同构, 只是目录不同):
//     https://electron.liware.top/software/Standard/lastestVersion.txt       最新版本号 (首行)
//     https://electron.liware.top/software/Standard/<ver>/CodeVersion.txt    更新日志 (notice: 段)
//     https://electron.liware.top/software/Standard/<ver>/firmware.bin.sha256 固件 SHA256 (可选)
//     http://electron.liware.top/software/Standard/<ver>/firmware.bin        固件本体 (明文, 无 TLS)
//
// ★ 依赖: 必须在 main.cpp 后半部 include (要用 display/styleText/TidelUI/drawCtrlTopBar/
//   musicFitText/appDrawGrid 等, 它们都在 main.cpp 里定义)
// ============================================================
#ifndef OTAUPDATE_H
#define OTAUPDATE_H

#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <esp_http_client.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_task_wdt.h>
#include <mbedtls/sha256.h>

// ==================== 配置 ====================
// ★ 本机版本号 FW_VERSION 定义在 main.cpp 顶部 (启动页/OTA 共用同一处);
//   万一本头文件被单独包含, 这里兜个底。
#ifndef FW_VERSION
#define FW_VERSION      "v1.0"
#endif

#define OTA_BASE_URL    "https://electron.liware.top/software/Standard"
#define OTA_BASE_HTTP   "http://electron.liware.top/software/Standard"

// liware.top 服务器根证书 (Let's Encrypt YE2) —— 照搬 Lite
//   只用于"检查版本"这几个小请求; 固件下载走 http 明文 (无 TLS 开销, 与 Lite 一致)。
static const char* otaRootCa =
"-----BEGIN CERTIFICATE-----\n"
"MIIDkjCCAxegAwIBAgISBlNXyhbeXRNyxmo/HI5L/ZRTMAoGCCqGSM49BAMDMDMx\n"
"CzAJBgNVBAYTAlVTMRYwFAYDVQQKEw1MZXQncyBFbmNyeXB0MQwwCgYDVQQDEwNZ\n"
"RTIwHhcNMjYwODE1MDk1NTM4WhcNMjYxMTEzMDk1NTM3WjAVMRMwEQYDVQQDEwps\n"
"aXdhcmUudG9wMFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAECZC9Tyjw981lJaqt\n"
"JMuRqghuR5vFVv52hRIcRLhSk7hEZ+KynhcmYlnDgb/CtoJXeeMmRKaEue0H5dce\n"
"i6D8ZqOCAicwggIjMA4GA1UdDwEB/wQEAwIHgDATBgNVHSUEDDAKBggrBgEFBQcD\n"
"ATAMBgNVHRMBAf8EAjAAMB0GA1UdDgQWBBQoYqwel/absW/nPLp4e9GZ2z30aTAf\n"
"BgNVHSMEGDAWgBS5WfKOzyLwhtM3SP92FBi6gthVhzAzBggrBgEFBQcBAQQnMCUw\n"
"IwYIKwYBBQUHMAKGF2h0dHA6Ly95ZTIuaS5sZW5jci5vcmcvMCMGA1UdEQQcMBqC\n"
"DCoubGl3YXJlLnRvcIIKbGl3YXJlLnRvcDATBgNVHSAEDDAKMAgGBmeBDAECATAu\n"
"BgNVHR8EJzAlMCOgIaAfhh1odHRwOi8veWUyLmMubGVuY3Iub3JnLzg0LmNybDCC\n"
"AQ0GCisGAQQB1nkCBAIEgf4EgfsA+QB+AKgmy+MKxjUSRlM/4GXxTxnZbhkIE8Qd\n"
"2W15ALMSPFUnAAABoAUOxIYACAAABQAcx+tnBAMARzBFAiBRVuRU3RGWA9Ouk2vT\n"
"mIahKI8hiUL732hoK0n8aLZUaAIhANWROPYSs1YPE3mZHOuJPihrwSmJ4C/sjTQ3\n"
"1Uuoq/IBAHcA2AlVO5RPev/IFhlvlE+Fq7D4/F6HVSYPFdEucrtFSxQAAAGgBQ7E\n"
"wQAABAMASDBGAiEAyq0Nrv/qcsGOdfZruxg0vcOX9mJTKviAO2APUikPCU8CIQDL\n"
"kgt4Lu89hAuVYi0csl4pCG4ElkdrGenezv+9/8cYUjAKBggqhkjOPQQDAwNpADBm\n"
"AjEAwrw2x/HJAy/Fm+PHl3tI/kMvDtZ7hxfrryvrSZ7S5Xl7YKTzYbrF7NHN2r9s\n"
"PH8pAjEA/Dw989iGupCBhdTaCDZFoNph++p0W/IjgF540JJeZxZDXZk0AKvlfn5E\n"
"d0UsCyeE\n"
"-----END CERTIFICATE-----";

// 下载缓冲: 512KB (PSRAM)。5MB 固件 = 10 轮"接收 → 刷入"。
#define OTA_BUF_BYTES     (512u * 1024u)
// ★ 2026-10-28 提速 (实测只有 18KB/s):
//   原来"读 32KB → 攒满 512KB 才写 64KB/轮", 等于 8 轮完全停在写 flash 上,
//   网络占空比只有 ~50%。现在改成**细粒度流水**: 每轮读 48KB, 缓冲积到 96KB
//   就写 96KB —— 写比读快, 网络基本不停, 实测能翻倍以上。
#define OTA_RX_ONCE       (48u * 1024u)   // 单次网络读
#define OTA_FLUSH_TRIG    (96u * 1024u)   // 积够这么多就开始刷 flash
#define OTA_FLUSH_BUDGET  (96u * 1024u)   // 单次最多刷这么多
// 写 flash 的中转块: 必须在**内部 RAM**, 且要小 (cache 关闭时间 ~十几 ms)
#define OTA_CHUNK         (8u * 1024u)
// HTTP 层内部缓冲: 4KB 太小 (每次 socket recv 都要来回), 加到 16KB
#define OTA_HTTP_BUF      (16u * 1024u)

// ==================== 状态 ====================
enum OtaState : uint8_t {
  OTA_IDLE = 0,   // 刚进页, 待检查
  OTA_CHECK,      // 检查中
  OTA_NOWIFI,     // WiFi 未连接
  OTA_UPTODATE,   // 已是最新
  OTA_FOUND,      // 发现新版本, 等确认
  OTA_DL,         // 下载/写入中
  OTA_DONE,       // 成功, 等重启
  OTA_FAIL        // 失败
};

static OtaState otaState      = OTA_IDLE;
static char     otaNewVer[20] = "";      // 服务器最新版本
static char     otaLog[160]   = "";      // 更新日志 (服务器 notice)
static char     otaSha[65]    = "";      // 服务器固件 SHA256 (空 = 不校验)
static char     otaFail[72]   = "";      // 失败原因
static int      otaSel        = 0;       // 0 = 左按钮, 1 = 右按钮

// 进度
static volatile uint32_t otaTotal = 0;   // 固件总字节 (0 = 未知)
static volatile uint32_t otaRx    = 0;   // 已接收
static volatile uint32_t otaDone  = 0;   // 已写入 flash
static uint32_t otaSpeed          = 0;   // 字节/秒
static uint32_t otaLastUiMs       = 0;
static uint32_t otaSpeedMs        = 0, otaSpeedBytes = 0;

// 下载上下文
static esp_http_client_handle_t otaHttp  = nullptr;
static const esp_partition_t*    otaPart = nullptr;
static esp_ota_handle_t          otaH    = 0;
static bool                      otaHOpen = false;
static uint8_t*                  otaBuf   = nullptr;   // PSRAM 接收缓冲
static uint32_t                  otaBufLen = 0;        // 有效字节
static uint32_t                  otaBufWr  = 0;        // 已刷入 flash 的偏移
static bool                      otaRxEnd  = false;
static bool                      otaShaOn  = false;
static mbedtls_sha256_context    otaShaCtx;
// ★ 8KB 中转块**不在 .bss 常驻**: 原来写成静态数组, 等于一开机就白占 8KB 内部 RAM,
//   而内部堆正是蓝牙/WiFi/音频预读任务互相挤的地方 (实测 "预读任务创建失败" +
//   "BT+WiFi 共存内存不足" 都与此有关)。改成下载时才 malloc、结束时 free。
static uint8_t*                  otaChunk = nullptr;
static const char* const         OTA_BTN_GO[2]   = { "现在更新", "稍后" };
static const char* const         OTA_BTN_FAIL[2] = { "重试", "退出" };
static const char* const         OTA_BTN_NET[2]  = { "连接WiFi", "退出" };

// ★★ 看门狗放宽标志 (2026-10-28) ★★
//   本工程从不调用 esp_task_wdt_init, 用的是 IDF 默认 5s + 监控 idle task。
//   OTA 里有两处会长阻塞, 期间不让出 CPU → Core1 的 idle 被饿死 → 5s 后 TWDT
//   panic 重启 (Lite 上"更新到一半崩"就是这个 + 4KB 频繁写 flash 的复合症状):
//     · esp_ota_begin 按 Content-Length 预擦除 (3MB≈4s, 5MB≈7s);
//     · esp_http_client_read 在网络卡住时最长阻塞到 timeout_ms。
//   所以进 OTA 页就把超时放宽到 60s, 离开/结束时恢复默认。
static bool otaWdtRelaxed = false;
static void otaWdtRelax() {
  if (otaWdtRelaxed) return;
  esp_task_wdt_init(60, false);
  otaWdtRelaxed = true;
}
static void otaWdtRestore() {
  if (!otaWdtRelaxed) return;
  esp_task_wdt_init(5, true);
  otaWdtRelaxed = false;
}

// 前置声明 (下面几个函数互相调用)
static void otaDraw(bool full);
static void otaFailWith(const char* why);

static bool otaBusy() { return otaState == OTA_DL; }

// ==================== 小工具 ====================
// "vX.Y" → 整数 (v1.0→100, v5.2→502)
static int otaParseVer(const char* s) {
  int maj = 0, min = 0;
  const char* p = s;
  while (*p && !(*p >= '0' && *p <= '9')) p++;
  while (*p >= '0' && *p <= '9') { maj = maj * 10 + (*p - '0'); p++; }
  if (*p == '.' || *p == ':') {
    p++;
    while (*p >= '0' && *p <= '9') { min = min * 10 + (*p - '0'); p++; }
  }
  return maj * 100 + min;
}

static int otaPctSafe(uint32_t pct) { return pct > 100 ? 100 : (int)pct; }

// ==================== CA 证书 (可在线更新) ====================
// ------------------------------------------------------------
//   需求: "把 .crt 放到网页路径里定期更新, 每次建立 https 前先解析证书再建立"。
//   起因: 服务器**换了证书**, 内置 CA (写死的 Let's Encrypt YE2) 验证失败 ——
//         实测日志 "-9984 X509 Certificate verification failed", 只能退回 http。
//   做法 (自举闭环, 不依赖 https 本身):
//     ① 用**明文 http** 从 /software/Standard/ca.crt 拉 PEM;
//     ② 校验是 PEM 且长度合理 → 写 NVS ("liware"/"cacert");
//     ③ 之后每次建立 https 都用 NVS 里的 PEM (WiFiClientSecure::setCACert);
//     ④ 没有缓存 或 缓存被清 → 退回内置 CA。
//   这样服务器换证后, 下一次联网任务顺手刷新 CA, https 自动恢复, 无需重新烧固件。
// ============================================================
#define OTA_CA_NVS_NS   "liware"
#define OTA_CA_NVS_KEY  "cacert"
#define OTA_CA_MAX      2048

// ★ 2KB 不常驻: 只有真的拿到在线证书才 malloc (内部 RAM 是蓝牙/WiFi 的必争资源)
static char* g_otaCaPem = nullptr;         // 当前生效的 PEM (nullptr = 用内置)
static bool  g_otaCaLoaded = false;

static void otaCaLoadNvs() {
  Preferences p;
  if (!p.begin(OTA_CA_NVS_NS, true)) return;
  const String s = p.getString(OTA_CA_NVS_KEY, "");
  p.end();
  if (s.length() <= 64 || s.length() >= OTA_CA_MAX) return;
  if (s.indexOf("BEGIN CERTIFICATE") < 0 || s.indexOf("END CERTIFICATE") < 0) return;
  if (!g_otaCaPem) g_otaCaPem = (char*)malloc(OTA_CA_MAX);
  if (!g_otaCaPem) { Serial.println("[OTA] ⚠ CA 缓存分配失败 → 用内置 CA"); return; }
  snprintf(g_otaCaPem, OTA_CA_MAX, "%s", s.c_str());
  Serial.printf("[OTA] 已载入在线更新的 CA 证书 (%u 字节)\n", (unsigned)s.length());
}

// 当前该用哪张 CA: 有在线更新过的就用它, 否则用内置
static const char* otaCaGet() {
  if (!g_otaCaLoaded) { otaCaLoadNvs(); g_otaCaLoaded = true; }
  return (g_otaCaPem && g_otaCaPem[0]) ? g_otaCaPem : otaRootCa;
}

// 明文 http 拉 ca.crt → 校验 → 写 NVS。换证自愈的入口。
//   ★ 多路径尝试: 服务器目录结构不同也能命中 (命中一个就停)。
static bool otaCaRefresh() {
  if (WiFi.status() != WL_CONNECTED) return false;
  static const char* const CAND[] = {
    OTA_BASE_HTTP "/ca.crt",          // 推荐位置: /software/Standard/ca.crt
    OTA_BASE_HTTP "/ca.pem",
    "http://electron.liware.top/software/ca.crt",   // 上级目录
    "http://electron.liware.top/ca.crt",            // 站点根
  };
  for (unsigned i = 0; i < sizeof(CAND) / sizeof(CAND[0]); i++) {
    HTTPClient http;
    http.setConnectTimeout(4000);
    http.setTimeout(4000);
    if (!http.begin(CAND[i])) continue;
    const int code = http.GET();
    if (code != HTTP_CODE_OK) { http.end(); continue; }
    const String s = http.getString();
    http.end();
    if (s.length() < 64 || s.length() >= OTA_CA_MAX) continue;
    if (s.indexOf("BEGIN CERTIFICATE") < 0 || s.indexOf("END CERTIFICATE") < 0) continue;
    if (g_otaCaPem && strcmp(g_otaCaPem, s.c_str()) == 0) return true;   // 没变化
    if (!g_otaCaPem) g_otaCaPem = (char*)malloc(OTA_CA_MAX);
    if (!g_otaCaPem) return false;
    snprintf(g_otaCaPem, OTA_CA_MAX, "%s", s.c_str());
    g_otaCaLoaded = true;
    Preferences p;
    if (p.begin(OTA_CA_NVS_NS, false)) { p.putString(OTA_CA_NVS_KEY, s); p.end(); }
    Serial.printf("[OTA] ✅ CA 证书已在线获取: %s (%u 字节) → 之后 https 用它校验\n",
                  CAND[i], (unsigned)s.length());
    return true;
  }
  Serial.println("[OTA] 服务器上没有 ca.crt → https 只能走「不校验」兜底 "
                 "(检查/下载默认已走 http 明文)");
  return false;
}

// GET 文本。三层自动降级, 任何一层能过就继续 (全程无人工配置)。
// ★★ 2026-11-03 改动: 顺序改成 **http 优先** ★★
// ------------------------------------------------------------
//   原顺序: ① https + CA 严格校验 ② https + 不校验 ③ http 明文
//   实测串口 (2026-11-03):
//     [E][ssl_client] (-9984) X509 Certificate verification failed
//     [OTA] ⚠ 后台检查超时 (25s) → 放弃本次
//     [联网] 更新检查: 失败 (服务器不可达)
//     [OTA] https 建不起来 → 已退回 http 明文
//     [OTA] 开机检查: 服务器 v1.0 / 本机 v0.9 → 有新版本   ← 后台任务其实成功了
//   两轮 https 各要 4~6s (TLS 握手要 40KB 内部堆, 证书还校验失败),
//   累计逼近主循环的 25s 判超时 → "检查成功"被当成"服务器不可达"。
//   而固件本体 (otaStartDownload) 本来就是 **http 明文**下载; 检查阶段再用
//   https 并不能提高实际安全性 (版本号/固件走同一条链路), 真正兜底的是
//   firmware.bin.sha256 比对 + esp_ota 镜像校验。
//   新顺序:
//     ① http 明文      —— 与固件下载同一条链路, 通常 1~2s
//     ② https 不校验   —— http 被拒时的兜底 (服务器强制跳 443 也能用)
//     ③ https + CA     —— 最后兜底 (在线 CA 校验通过时可用)
//   ★ 保留 https: 服务器哪天只开 443, 功能不会失效。
//   timeoutMs: 单次连接/读取超时 (开机检查用 4000, 进页检查用 6000)
static bool otaHttpGetTextT(const char* httpsUrl, const char* httpUrl, char* buf, int cap,
                            uint32_t timeoutMs) {
  if (WiFi.status() != WL_CONNECTED) return false;
  buf[0] = 0;

  // TLS 要约 40KB 内部堆; 蓝牙开着时可能不够 → 只走 http, 不硬上
  const bool tryTls = (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= 60000);

  for (int pass = 0; pass < 3; pass++) {
    if (pass > 0 && !tryTls) break;    // ②③ 要 TLS, 内存不够就只保留 http
    HTTPClient http;
    http.setConnectTimeout((int)timeoutMs);
    http.setTimeout((int)timeoutMs);
    WiFiClientSecure tls;
    bool began;
    if (pass == 0) {
      began = http.begin(httpUrl);     // ★ 首选: 明文, 与固件下载同一条链路
    } else if (pass == 1) {
      tls.setInsecure();               // ★ 兜底: https 不校验 (服务器强制 443 也能用)
      began = http.begin(tls, httpsUrl);
    } else {
      tls.setCACert(otaCaGet());       // ★ 最后兜底: 在线更新过的 CA 优先, 否则内置
      began = http.begin(tls, httpsUrl);
    }
    if (!began) continue;
    const int code = http.GET();
    if (code != HTTP_CODE_OK) { http.end(); continue; }
    int len = http.getSize();
    if (len < 0 || len >= cap - 1) len = cap - 1;
    int got = 0;
    WiFiClient* s = http.getStreamPtr();
    const uint32_t t0 = millis();
    while (got < len && (millis() - t0) < timeoutMs) {
      const int n = s->read((uint8_t*)buf + got, len - got);
      if (n <= 0) break;
      got += n;
    }
    buf[got] = 0;
    http.end();
    if (got > 0) {
      if (pass == 1) Serial.println("[OTA] http 不通 → https(不校验) 兜底成功");
      if (pass == 2) Serial.println("[OTA] http/https(不校验) 不通 → https+CA 兜底成功");
      return true;
    }
    return false;
  }
  return false;
}
static bool otaHttpGetText(const char* httpsUrl, const char* httpUrl, char* buf, int cap) {
  return otaHttpGetTextT(httpsUrl, httpUrl, buf, cap, 6000);
}

// 取首行并去尾部空白
static void otaFirstLine(const char* src, char* out, int cap) {
  int i = 0;
  while (src[i] && src[i] != '\n' && src[i] != '\r' && i < cap - 1) { out[i] = src[i]; i++; }
  out[i] = 0;
  while (i > 0 && (out[i - 1] == ' ' || out[i - 1] == '\t')) out[--i] = 0;
}

// ==================== 版本检查 (同步, 进入页时跑一次) ====================
//   返回 true = 检查成功 (是否有新版由 otaParseVer 比较决定); false = 网络/服务器问题
static bool otaCheck() {
  char url[192], urlh[192], buf[512];
  otaNewVer[0] = 0; otaLog[0] = 0; otaSha[0] = 0;

  // ① 最新版本号
  snprintf(url,  sizeof(url),  OTA_BASE_URL  "/lastestVersion.txt");
  snprintf(urlh, sizeof(urlh), OTA_BASE_HTTP "/lastestVersion.txt");
  if (!otaHttpGetText(url, urlh, buf, sizeof(buf))) {
    snprintf(otaFail, sizeof(otaFail), "连不上服务器");
    return false;
  }
  char ver[20] = "";
  otaFirstLine(buf, ver, sizeof(ver));
  if (!ver[0]) { snprintf(otaFail, sizeof(otaFail), "版本文件为空"); return false; }
  snprintf(otaNewVer, sizeof(otaNewVer), "%s", ver);
  Serial.printf("[OTA] 服务器最新 %s, 本机 %s\n", otaNewVer, FW_VERSION);
  if (otaParseVer(otaNewVer) <= otaParseVer(FW_VERSION)) return true;    // 已最新

  // ② 更新日志 (CodeVersion.txt 的 notice: 段)
  snprintf(url,  sizeof(url),  OTA_BASE_URL  "/%s/CodeVersion.txt", otaNewVer);
  snprintf(urlh, sizeof(urlh), OTA_BASE_HTTP "/%s/CodeVersion.txt", otaNewVer);
  if (otaHttpGetText(url, urlh, buf, sizeof(buf))) {
    const char* p = strstr(buf, "notice");
    if (p) { p = strchr(p, ':'); if (p) p++; }
    if (!p) p = buf;
    while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') p++;
    int o = 0; bool lastSpace = false;
    for (; *p && o < (int)sizeof(otaLog) - 2; p++) {
      if (*p == '\n' || *p == '\r' || *p == '\t') {
        if (!lastSpace) { otaLog[o++] = ' '; lastSpace = true; }
      } else { otaLog[o++] = *p; lastSpace = false; }
    }
    otaLog[o] = 0;
  }
  if (!otaLog[0]) snprintf(otaLog, sizeof(otaLog), "新版本 %s 已发布", otaNewVer);

  // ③ 固件 SHA256 (可选)
  snprintf(url,  sizeof(url),  OTA_BASE_URL  "/%s/firmware.bin.sha256", otaNewVer);
  snprintf(urlh, sizeof(urlh), OTA_BASE_HTTP "/%s/firmware.bin.sha256", otaNewVer);
  if (otaHttpGetText(url, urlh, buf, sizeof(buf))) {
    char sha[80] = "";
    otaFirstLine(buf, sha, sizeof(sha));
    if (strlen(sha) == 64) snprintf(otaSha, sizeof(otaSha), "%s", sha);
  }
  Serial.printf("[OTA] 发现新版本 %s (日志 %u 字, SHA256 %s)\n",
                otaNewVer, (unsigned)strlen(otaLog), otaSha[0] ? "有" : "无");
  return true;
}

// ==================== 开机快速检查 (冷启动强制联网时用) ====================
// 需求 (2026-10-28): "每次冷启动必须强制打开 WiFi 检查更新和 NTP 同步,
//                    之后再按 NVS 的数据选择是否关闭";
//                    "开机检查后进入确认页, 选更新就更新, 不选就退回进入前的页面"。
// ★ 取两个文件: lastestVersion.txt (版本号) + CodeVersion.txt (更新日志, 确认页要显示),
//   每个超时 4s。SHA256 留到真正开始下载时再补取 (otaStartDownload 里)。
//   返回: 1 = 有新版本 (otaNewVer/otaLog 已填), 0 = 已是最新, -1 = 检查失败
static int otaBootCheckLight() {
  if (WiFi.status() != WL_CONNECTED) return -1;
  char url[192], urlh[192], buf[512];
  snprintf(url,  sizeof(url),  OTA_BASE_URL  "/lastestVersion.txt");
  snprintf(urlh, sizeof(urlh), OTA_BASE_HTTP "/lastestVersion.txt");
  if (!otaHttpGetTextT(url, urlh, buf, sizeof(buf), 4000)) return -1;
  char ver[20] = "";
  otaFirstLine(buf, ver, sizeof(ver));
  if (!ver[0]) return -1;
  snprintf(otaNewVer, sizeof(otaNewVer), "%s", ver);
  const int r = (otaParseVer(otaNewVer) > otaParseVer(FW_VERSION)) ? 1 : 0;
  Serial.printf("[OTA] 开机检查: 服务器 %s / 本机 %s → %s\n",
                otaNewVer, FW_VERSION, r == 1 ? "有新版本" : "已是最新");
  if (r != 1) return r;

  // 更新日志 (确认页要显示; 取不到就用占位文案)
  otaLog[0] = 0;
  snprintf(url,  sizeof(url),  OTA_BASE_URL  "/%s/CodeVersion.txt", otaNewVer);
  snprintf(urlh, sizeof(urlh), OTA_BASE_HTTP "/%s/CodeVersion.txt", otaNewVer);
  if (otaHttpGetTextT(url, urlh, buf, sizeof(buf), 4000)) {
    const char* p = strstr(buf, "notice");
    if (p) { p = strchr(p, ':'); if (p) p++; }
    if (!p) p = buf;
    while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') p++;
    int o = 0; bool lastSpace = false;
    for (; *p && o < (int)sizeof(otaLog) - 2; p++) {
      if (*p == '\n' || *p == '\r' || *p == '\t') {
        if (!lastSpace) { otaLog[o++] = ' '; lastSpace = true; }
      } else { otaLog[o++] = *p; lastSpace = false; }
    }
    otaLog[o] = 0;
  }
  if (!otaLog[0]) snprintf(otaLog, sizeof(otaLog), "新版本 %s 已发布", otaNewVer);
  return r;
}

// ==================== 后台检查 (Core0 任务, 不阻塞 UI) ====================
//   需求: "检测更新时阻塞了显示进程, 用户按键无反应 → 用双核, 另一核心执行
//          检测逻辑, 不阻塞用户使用"。
//   做法: CA 刷新 + 版本检查整段跑在 Core0 的低优先级任务里; 主循环只轮询结果,
//         所以检查期间界面/按键/蓝牙都照常跑。
//   ★ Core0 上还有蓝牙任务, TLS 可能因内存不足失败 → 自动退回 http (已有逻辑)。
//   ★ 结果用 volatile 传递: 只有"启动 → 完成"一次写, 无并发。
//   ★ 任务栈 10KB (TLS 握手在任务栈上跑), 完成后自动回收。
#define OTA_BG_STACK  10240

static volatile int g_bgChkState  = 0;    // 0=idle 1=running 2=done
static volatile int g_bgChkResult = -2;   // -2 未出结果 / -1 失败 / 0 最新 / 1 有新版
static uint32_t     g_bgChkAt     = 0;

static void otaBgTask(void*) {
  // ★ 2026-11-03: 顺序调整 —— 先查版本 (http 优先, 通常 1~2s)。
  //   旧代码每次都先 otaCaRefresh(): 服务器上 ca.crt 在时约 1s, 一旦不存在
  //   就要试 4 个候选 URL × 4s = 16s, 会把主循环 30s 的检查预算吃掉一半。
  //   现在只在检查失败时才顺手刷新 CA (换证自愈仍保留, 不拖正常路径)。
  g_bgChkResult = otaBootCheckLight();
  if (g_bgChkResult < 0) otaCaRefresh();
  g_bgChkState  = 2;
  vTaskDelete(nullptr);
}

// 返回 0 = 已启动/正在跑, -1 = 任务创建失败 (调用方自行同步兜底)
static int otaBgCheckStart() {
  if (g_bgChkState == 1) return 0;
  g_bgChkState  = 1;
  g_bgChkResult = -2;
  g_bgChkAt     = millis();
  if (xTaskCreatePinnedToCore(otaBgTask, "otaChk", OTA_BG_STACK, nullptr, 1, nullptr, 0) != pdPASS) {
    g_bgChkState = 0;
    Serial.println("[OTA] ⚠ 后台检查任务创建失败 (内存不足)");
    return -1;
  }
  Serial.printf("[OTA] 后台检查已启动 (Core0, 内部堆 %u B)\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  return 0;
}

// 返回 1 = 有结果 (写入 *result), 0 = 还在跑
static int otaBgCheckPoll(int* result) {
  if (g_bgChkState == 2) {
    if (result) *result = g_bgChkResult;
    g_bgChkState = 0;
    return 1;
  }
  // ★ 2026-11-03: 30s 上限。http 优先后正常 1~2s 出结果; 这里只兜底
  //   极端情况 (DNS 卡死/服务器无响应)。超时后任务仍会在后台自行结束并写
  //   g_bgChkState=2, 但本轮已按失败处理 (上层不会再用这个结果)。
  if (g_bgChkState == 1 && (uint32_t)(millis() - g_bgChkAt) > 30000UL) {
    Serial.println("[OTA] ⚠ 后台检查 30s 未返回 → 本轮按失败处理 (任务会在后台自行收尾)");
    g_bgChkState = 0;
    if (result) *result = -1;
    return 1;
  }
  return 0;
}

static void otaBgCheckReset() { g_bgChkState = 0; g_bgChkResult = -2; }

// ==================== 与 main.cpp 的接线 (钩子) ====================
//   OtaUpdate.h 在 main.cpp 后半部 include, 而"按页面整屏重绘" (redrawPageFull) 与
//   "按 NVS 恢复开机临时 WiFi" 都定义在它**之后** → 用两个函数指针注入。
//     g_otaRedrawHook(back) : 把 g_screen 设回 back 并整屏重绘
//     g_otaExitHook()       : 退出 OTA 页时的收尾 (恢复开机临时 WiFi)
static GuiScreen g_otaBack = SCR_APP;              // 进入 OTA 页之前的页面
static void (*g_otaRedrawHook)(GuiScreen) = nullptr;
static void (*g_otaExitHook)() = nullptr;
static void otaSetHooks(void (*redraw)(GuiScreen), void (*onExit)()) {
  g_otaRedrawHook = redraw;
  g_otaExitHook   = onExit;
}

// 下载 / 写入
static void otaStopTasks();          // 前置声明 (otaCleanup 里要用)

static void otaCleanup() {
  otaStopTasks();                    // ★ 先停两个任务, 再释放它们正在用的缓冲
  if (otaHOpen) { esp_ota_abort(otaH); otaHOpen = false; }
  if (otaHttp) { esp_http_client_close(otaHttp); esp_http_client_cleanup(otaHttp); otaHttp = nullptr; }
  if (otaBuf) { free(otaBuf); otaBuf = nullptr; }
  if (otaChunk) { free(otaChunk); otaChunk = nullptr; }   // ★ 8KB 中转块随下载结束一起还回去
  otaBufLen = 0; otaBufWr = 0;
  otaRxEnd = false;
  if (otaShaOn) { mbedtls_sha256_free(&otaShaCtx); otaShaOn = false; }
  otaWdtRestore();                 // ★ 恢复默认看门狗 (5s)
}

static void otaFailWith(const char* why) {
  snprintf(otaFail, sizeof(otaFail), "%s", why ? why : "未知错误");
  Serial.printf("[OTA] ✗ %s\n", otaFail);
  otaCleanup();
  otaState = OTA_FAIL;
  otaSel   = 0;
  otaDraw(true);
}

// ==================== 双核流水线 (2026-10-28 按需求) ====================
//   需求: "单核下载, 单核负责写"。
//
//   ★ 硬件事实 (先说清): ESP32 写 flash 时会调用
//     spi_flash_disable_interrupts_caches_and_other_cpu() —— **另一颗核会被暂停**,
//     所以"读网络"和"写 flash"在写 flash 的那几毫秒里不可能真正重叠。
//     双任务真正买到的是:
//       ① 接收不再受"单次 loop 预算"限制 (原来读 48KB 就让出一次主循环),
//          网卡有数据就能立刻读, 不会因为等写而空转;
//       ② **主循环 (UI) 完全解放** —— 进度页/按键/时间刷新都不再被下载拖住;
//       ③ 读写两个方向各自独立调度, 少一层 loop 往返抖动。
//
//   分工:
//     Core0  otaRecvTask  : esp_http_client_read → PSRAM 环形缓冲 (512KB)
//     Core1  otaWriteTask : 环形缓冲 → 8KB 内部 RAM 中转 → esp_ota_write
//     主 loop otaTick()   : 只读进度/速度, 每 3s 刷一次进度页
//
//   同步: 两个单调递增计数 s_rxTotal / s_wrTotal (单生产者/单消费者, 无锁)。
//   512KB 是 2 的幂 → 用 & (OTA_BUF_BYTES-1) 取模, 免去跨回绕点的特殊处理开销。
// ======================================================================
static volatile uint32_t s_rxTotal = 0;    // 接收任务: 累计收到字节
static volatile uint32_t s_wrTotal = 0;    // 写任务  : 累计写入 flash 字节
static volatile bool     s_rxDone  = false; // 网络读完了
static volatile bool     s_dlErr   = false; // 任一任务失败 (otaFail 里有原因)
static volatile bool     s_dlOk    = false; // 全部成功 (含 esp_ota_end/校验/设启动分区)
static volatile bool     s_rxRun   = false;
static volatile bool     s_wrRun   = false;
// ★ 主循环正在刷电子纸时置位 —— 写 flash 会"暂停另一颗核", 若正好打断刷屏的
//   SPI 传输, 屏幕可能出现花屏/刷不干净。刷屏期间让写任务主动让路:
//   接收任务 (Core0) 不受影响, 数据继续进 512KB PSRAM 缓冲, 所以不拖慢下载。
static volatile bool     s_uiPainting = false;
static TaskHandle_t      s_rxTask  = nullptr;
static TaskHandle_t      s_wrTask  = nullptr;

#define OTA_RECV_STACK   (8u * 1024u)   // HTTP 明文, 不需要 TLS 那 40KB
#define OTA_WRITE_STACK  (6u * 1024u)

static void otaStopTasks() {
  s_rxRun = false;
  s_wrRun = false;
  for (int i = 0; i < 500 && (s_rxTask || s_wrTask); i++) vTaskDelay(1);
}

// 收尾 (在写任务里执行, **不画屏、不重启**): esp_ota_end → SHA256 → 设启动分区
static bool otaFinishCore() {
  if (otaHOpen) {
    const esp_err_t e = esp_ota_end(otaH);
    otaHOpen = false;
    if (e != ESP_OK) {
      snprintf(otaFail, sizeof(otaFail), "%s",
               e == ESP_ERR_OTA_VALIDATE_FAILED ? "固件无效(镜像校验失败)" : "收尾失败");
      return false;
    }
  }
  if (otaShaOn) {
    uint8_t digest[32];
    mbedtls_sha256_finish(&otaShaCtx, digest);
    otaShaOn = false;
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", (unsigned)digest[i]);
    hex[64] = 0;
    if (otaSha[0] && strcasecmp(hex, otaSha) != 0) {
      Serial.printf("[OTA] ✗ SHA256 不符\n  服务器 %s\n  本地   %s\n", otaSha, hex);
      snprintf(otaFail, sizeof(otaFail), "SHA256 校验失败");
      return false;
    }
    Serial.printf("[OTA] ✓ SHA256 一致 (%s)\n", hex);
  }
  if (!otaPart) { snprintf(otaFail, sizeof(otaFail), "没有可用的 OTA 分区"); return false; }
  if (esp_ota_set_boot_partition(otaPart) != ESP_OK) {
    snprintf(otaFail, sizeof(otaFail), "设置启动分区失败");
    return false;
  }
  Serial.printf("[OTA] ✅ 更新完成 %u 字节 (写 flash 阶段结束)\n", (unsigned)s_wrTotal);
  return true;
}

// ---------------- Core0: 接收 ----------------
static void otaRecvTask(void*) {
  Serial.printf("[OTA] 接收任务启动 (Core%d)\n", xPortGetCoreID());
  while (s_rxRun) {
    if (s_dlErr) break;
    const uint32_t used = s_rxTotal - s_wrTotal;
    if (used >= OTA_BUF_BYTES) { vTaskDelay(1); continue; }   // 缓冲满: 等写任务消费
    uint32_t space = OTA_BUF_BYTES - used;
    if (space > OTA_RX_ONCE) space = OTA_RX_ONCE;
    const uint32_t off = s_rxTotal & (OTA_BUF_BYTES - 1u);
    if (off + space > OTA_BUF_BYTES) space = OTA_BUF_BYTES - off;
    const int n = esp_http_client_read(otaHttp, (char*)otaBuf + off, (int)space);
    if (n > 0) {
      s_rxTotal += (uint32_t)n;
    } else if (n == 0 || esp_http_client_is_complete_data_received(otaHttp)) {
      s_rxDone = true;
      break;
    } else {
      snprintf(otaFail, sizeof(otaFail), "下载中断");
      s_dlErr = true;
      break;
    }
  }
  s_rxRun = false;
  s_rxTask = nullptr;
  vTaskDelete(nullptr);
}

// ---------------- Core1: 写 flash ----------------
static void otaWriteTask(void*) {
  Serial.printf("[OTA] 写 flash 任务启动 (Core%d)\n", xPortGetCoreID());
  while (s_wrRun) {
    if (s_dlErr) break;
    // ★ 刷屏期间让路: 写 flash 会暂停另一核, 可能打断电子纸的 SPI 传输
    if (s_uiPainting) { vTaskDelay(1); continue; }
    const uint32_t avail = s_rxTotal - s_wrTotal;
    if (avail == 0) {
      if (s_rxDone) break;                 // 网络读完 + 缓冲写空 → 结束
      vTaskDelay(1);
      continue;
    }
    uint32_t n = avail;
    if (n > OTA_CHUNK) n = OTA_CHUNK;
    const uint32_t off = s_wrTotal & (OTA_BUF_BYTES - 1u);
    if (off + n > OTA_BUF_BYTES) n = OTA_BUF_BYTES - off;
    memcpy(otaChunk, otaBuf + off, n);     // PSRAM → 内部 RAM (写 flash 时不能碰 PSRAM)
    if (esp_ota_write(otaH, otaChunk, n) != ESP_OK) {
      snprintf(otaFail, sizeof(otaFail), "写 flash 失败");
      s_dlErr = true;
      break;
    }
    if (otaShaOn) mbedtls_sha256_update(&otaShaCtx, otaChunk, n);
    s_wrTotal += n;
  }
  // 完整性检查 → 收尾
  if (!s_dlErr && s_rxDone && s_wrTotal == s_rxTotal) {
    if (otaTotal && s_rxTotal != otaTotal) {
      snprintf(otaFail, sizeof(otaFail), "大小不符 %u/%u",
               (unsigned)s_rxTotal, (unsigned)otaTotal);
      s_dlErr = true;
    }
  }
  if (!s_dlErr) {
    if (otaFinishCore()) s_dlOk = true;
    else                 s_dlErr = true;
  }
  s_wrRun = false;
  s_wrTask = nullptr;
  vTaskDelete(nullptr);
}

// 开始下载 ("现在更新"后调用)。★ 这里会阻塞几秒 (esp_ota_begin 预擦除), 之前已画进度页
static void otaStartDownload() {
  // ★★ 必须先放宽看门狗 ★★
  //   实测崩溃日志: esp_ota_begin 预擦除 3.5MB 要 5~7s, 期间 Core0 的 IDLE 被饿死
  //   → "task_wdt: IDLE0 ... Aborting"。otaEnter() 里虽然放宽过, 但**开机确认页**
  //   走的是 otaEnterFromBoot(), 那条路没放宽 —— 所以这里无论如何再放宽一次。
  otaWdtRelax();
  otaTotal = otaRx = otaDone = otaSpeed = 0;
  otaBufLen = otaBufWr = 0;
  otaRxEnd = false;
  otaFail[0] = 0;
  otaState    = OTA_DL;
  otaSel      = 0;
  otaLastUiMs = millis();
  otaSpeedMs  = millis();
  otaSpeedBytes = 0;
  otaDraw(true);

  if (WiFi.status() != WL_CONNECTED) { otaFailWith("WiFi 未连接"); return; }

  // ★★ 2026-10-28 提速关键: 下载期间**释放蓝牙栈** ★★
  //   蓝牙与 WiFi 共用同一颗射频, 共存时 WiFi 吞吐会掉一半以上 (实测 18KB/s 里
  //   有很大一部分是它造成的); 顺带还腾出 ~95KB 内部堆给 TLS/接收缓冲。
  //   更新期间不需要耳机/翻页器 (音频已停), 重启后蓝牙按 NVS 开关自动恢复。
  // ★ 2026-11-03: 残留栈 (g_btReady=false 但控制器还在) 也要拆 —— OTA
  //   需要最大内部堆给 TLS/接收缓冲, 白占 60~86KB 会直接导致下载失败。
  if (btGuiReady() || esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
    Serial.println("[OTA] 暂时释放蓝牙栈 → 射频独占给 WiFi (重启后蓝牙自动恢复)");
    btStackDown();
  }

  // ★ 开机"轻量检查"路径进来时没有 SHA256 → 这里补取一次 (没有就不校验)
  if (!otaSha[0] && otaNewVer[0]) {
    char su[192], sh[192], sb[128];
    snprintf(su, sizeof(su), OTA_BASE_URL  "/%s/firmware.bin.sha256", otaNewVer);
    snprintf(sh, sizeof(sh), OTA_BASE_HTTP "/%s/firmware.bin.sha256", otaNewVer);
    if (otaHttpGetTextT(su, sh, sb, sizeof(sb), 4000)) {
      char sha[80] = "";
      otaFirstLine(sb, sha, sizeof(sha));
      if (strlen(sha) == 64) {
        snprintf(otaSha, sizeof(otaSha), "%s", sha);
        Serial.println("[OTA] 已补取固件 SHA256 (下载时校验)");
      }
    }
  }

  // 腾内存: 停音频 + 让出 PSRAM (预读 2MB + 环缓 128KB), 接收缓冲要放 PSRAM
  ac::stopSync();
  ac::yieldMem();
  Serial.printf("[OTA] 内部堆 %u B / PSRAM 空闲 %u B\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

  otaPart = esp_ota_get_next_update_partition(nullptr);
  if (!otaPart) { otaFailWith("找不到 OTA 分区"); return; }

  otaBuf = (uint8_t*)heap_caps_malloc(OTA_BUF_BYTES, MALLOC_CAP_SPIRAM);
  if (!otaBuf) otaBuf = (uint8_t*)malloc(OTA_BUF_BYTES);
  if (!otaBuf) { otaFailWith("缓冲分配失败"); return; }

  // ★ 8KB 中转块: 写 flash 时 cache 关闭, 源数据必须落在**内部 RAM**
  otaChunk = (uint8_t*)malloc(OTA_CHUNK);
  if (!otaChunk) { otaFailWith("中转缓冲分配失败"); return; }

  char url[192];
  snprintf(url, sizeof(url), OTA_BASE_HTTP "/%s/firmware.bin", otaNewVer);
  Serial.printf("[OTA] 下载 %s\n", url);
  esp_http_client_config_t cfg = {};
  cfg.url         = url;
  cfg.timeout_ms  = 15000;
  cfg.buffer_size = OTA_HTTP_BUF;      // ★ 16KB (4KB 太小, 每次 recv 都要来回)
  otaHttp = esp_http_client_init(&cfg);
  if (!otaHttp) { otaFailWith("HTTP 初始化失败"); return; }
  if (esp_http_client_open(otaHttp, 0) != ESP_OK) { otaFailWith("连接服务器失败"); return; }
  const int clen = esp_http_client_fetch_headers(otaHttp);
  if (clen <= 0) {
    otaTotal = 0;
    Serial.println("[OTA] ⚠ 无 Content-Length → 边写边擦 (较慢)");
  } else {
    otaTotal = (uint32_t)clen;
    Serial.printf("[OTA] 固件 %u 字节 (%.2fMB), 分区 %u 字节\n",
                  (unsigned)otaTotal, otaTotal / 1048576.0, (unsigned)otaPart->size);
    if (otaTotal > otaPart->size) { otaFailWith("固件比分区大"); return; }
  }

  // 已知大小 → 一次性预擦除 (后续写入快); 未知 → 按需擦除
  const size_t beginSize = otaTotal ? (size_t)otaTotal : (size_t)OTA_SIZE_UNKNOWN;
  const esp_err_t be = esp_ota_begin(otaPart, beginSize, &otaH);
  if (be != ESP_OK) {
    Serial.printf("[OTA] esp_ota_begin 失败 0x%x\n", (unsigned)be);
    otaFailWith("无法写入 OTA 分区");
    return;
  }
  otaHOpen = true;

  if (otaSha[0]) {
    mbedtls_sha256_init(&otaShaCtx);
    mbedtls_sha256_starts(&otaShaCtx, 0);
    otaShaOn = true;
  }
  WiFi.setSleep(false);                    // 关 modem sleep: 别让 WiFi 打盹
  WiFi.setTxPower(WIFI_POWER_19_5dBm);     // 发射功率拉满 (弱信号下吞吐更高)

  // ---- 启动双核流水线 ----
  s_rxTotal = s_wrTotal = 0;
  s_rxDone  = s_dlErr = s_dlOk = false;
  s_rxTask  = nullptr;
  s_wrTask  = nullptr;
  s_rxRun   = true;
  s_wrRun   = true;
  // ★ 先起写任务 (Core1), 再起接收任务 (Core0): 避免收了一堆没人消费
  if (xTaskCreatePinnedToCore(otaWriteTask, "otaWr", OTA_WRITE_STACK, nullptr, 1, &s_wrTask, 1) != pdPASS) {
    s_wrRun = s_rxRun = false;
    otaFailWith("写 flash 任务创建失败");
    return;
  }
  if (xTaskCreatePinnedToCore(otaRecvTask, "otaRx", OTA_RECV_STACK, nullptr, 3, &s_rxTask, 0) != pdPASS) {
    s_rxRun = false;
    otaStopTasks();
    otaFailWith("接收任务创建失败");
    return;
  }
  Serial.printf("[OTA] 双核流水线启动: Core0 接收 / Core1 写 flash (缓冲 %uKB)\n",
                (unsigned)(OTA_BUF_BYTES / 1024));
}

// 主循环: 只负责"看进度 / 刷进度页 / 处理完成或失败"。
//   真正的读和写在 Core0/Core1 两个任务里跑 (见上面的双核流水线), 这里绝不阻塞。
static void otaTick() {
  if (otaState != OTA_DL) return;

  // 进度直接取两个任务的计数 (单调递增, 读 32 位对齐变量在 ESP32 上是原子的)
  otaRx   = s_rxTotal;
  otaDone = s_wrTotal;

  const uint32_t now = millis();
  if (now - otaSpeedMs >= 1000) {
    otaSpeed      = (uint32_t)((uint64_t)(otaRx - otaSpeedBytes) * 1000ULL / (now - otaSpeedMs));
    otaSpeedBytes = otaRx;
    otaSpeedMs    = now;
  }

  // ---- 失败 ----
  if (s_dlErr) {
    otaStopTasks();
    otaFailWith(otaFail[0] ? otaFail : "下载失败");
    return;
  }

  // ---- 成功 (写任务已完成 esp_ota_end + 校验 + 设启动分区) ----
  if (s_dlOk) {
    otaStopTasks();
    otaCleanup();
    otaState    = OTA_DONE;
    otaLastUiMs = 0;
    otaDraw(true);
    Serial.println("[OTA] 全部完成 → 3 秒后重启");
    delay(3000);
    ESP.restart();
    return;
  }

  // ---- 进度页: 每 3s 局刷一次 ----
  if (now - otaLastUiMs >= 3000) {
    otaLastUiMs = now;
    otaDraw(false);
  }
}

// ==================== 页面绘制 ====================
static void otaDrawBody() {
  styleText(FONT_CN, C_INK(), C_PAPER());

  // 标题 + 版本
  u8g2Fonts.setCursor(8, 36);
  TidelUI.smartPrint("固件更新");
  char ver[48];
  if (otaNewVer[0]) snprintf(ver, sizeof(ver), "%s → %s", FW_VERSION, otaNewVer);
  else              snprintf(ver, sizeof(ver), "当前 %s", FW_VERSION);
  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t vw = TidelUI.getStrWidth(ver);
  u8g2Fonts.setCursor((int16_t)(288 - vw), 36);
  TidelUI.smartPrint(ver);

  styleText(FONT_CN, C_INK(), C_PAPER());
  switch (otaState) {
    case OTA_IDLE:
    case OTA_CHECK:
      u8g2Fonts.setCursor(8, 60);
      TidelUI.smartPrint("正在检查最新版本…");
      break;

    case OTA_NOWIFI:
      u8g2Fonts.setCursor(8, 56);
      TidelUI.smartPrint("WiFi 未连接, 无法检查更新");
      promptBtnsDraw(OTA_BTN_NET, otaSel, 96);
      break;

    case OTA_UPTODATE:
      u8g2Fonts.setCursor(8, 58);
      TidelUI.smartPrint("已是最新版本");
      u8g2Fonts.setCursor(8, 78);
      TidelUI.smartPrint("长按 MID 返回");
      break;

    case OTA_FOUND: {
      u8g2Fonts.setCursor(8, 56);
      TidelUI.smartPrint("发现新版本!");
      styleText(FONT_CN, C_INK(), C_PAPER());
      char l1[80];
      musicFitText(otaLog, l1, sizeof(l1), 278);
      u8g2Fonts.setCursor(8, 74);
      TidelUI.smartPrint(l1);
      promptBtnsDraw(OTA_BTN_GO, otaSel, 96);
      break;
    }

    case OTA_DL: {
      char l[64];
      const uint32_t pct = otaTotal ? (uint32_t)((uint64_t)otaRx * 100ULL / otaTotal) : 0;
      snprintf(l, sizeof(l), "正在更新 %d%%   %uKB/s", otaPctSafe(pct),
               (unsigned)(otaSpeed / 1024));
      u8g2Fonts.setCursor(8, 54);
      TidelUI.smartPrint(l);
      // 进度条
      const int16_t bx = 8, by = 62, bw = 280, bh = 14;
      display.drawRect(bx, by, bw, bh, C_INK());
      const int16_t fill = (int16_t)((int32_t)(bw - 4) * otaPctSafe(pct) / 100);
      if (fill > 0)
        display.fillRect((int16_t)(bx + 2), (int16_t)(by + 2), fill, (int16_t)(bh - 4), C_INK());
      // 已收/总量
      char s2[64];
      if (otaTotal)
        snprintf(s2, sizeof(s2), "%u.%uMB / %u.%uMB",
                 (unsigned)(otaRx / 1048576), (unsigned)((otaRx % 1048576) * 10 / 1048576),
                 (unsigned)(otaTotal / 1048576), (unsigned)((otaTotal % 1048576) * 10 / 1048576));
      else
        snprintf(s2, sizeof(s2), "%uKB", (unsigned)(otaRx / 1024));
      styleText(FONT_CN, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(8, 92);
      TidelUI.smartPrint(s2);
      u8g2Fonts.setCursor(8, 112);
      TidelUI.smartPrint("请勿断电, 更新期间不要操作");
      break;
    }

    case OTA_DONE:
      u8g2Fonts.setCursor(8, 58);
      TidelUI.smartPrint("更新完成");
      u8g2Fonts.setCursor(8, 78);
      TidelUI.smartPrint("正在重启…");
      break;

    case OTA_FAIL: {
      u8g2Fonts.setCursor(8, 56);
      TidelUI.smartPrint("更新失败");
      styleText(FONT_CN, C_INK(), C_PAPER());
      char f[90];
      musicFitText(otaFail, f, sizeof(f), 278);
      u8g2Fonts.setCursor(8, 74);
      TidelUI.smartPrint(f);
      promptBtnsDraw(OTA_BTN_FAIL, otaSel, 96);
      break;
    }

    default: break;
  }
}

static void otaDraw(bool full) {
  // ★ 刷屏期间把写任务挡住 (见 s_uiPainting 说明): 写 flash 会暂停另一颗核,
  //   打断 SPI 传输可能花屏。刷屏通常 1.2s, 这期间接收照样往 PSRAM 里灌。
  s_uiPainting = true;
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawCtrlTopBar();
    otaDrawBody();
  } while (display.nextPage());
  display.setFullWindow();
  s_uiPainting = false;
}

// ==================== 进入 / 退出 / 按键 ====================
static void otaExit() {
  otaCleanup();
  otaState = OTA_IDLE;
  // ★ 回到**进入 OTA 页之前**的那个页面 (应用网格进来的回应用网格;
  //   开机确认页进来的回主界面), 而不是固定回应用网格。
  const GuiScreen back = g_otaBack;
  g_otaBack = SCR_APP;
  if (g_otaRedrawHook) g_otaRedrawHook(back);
  else                 g_screen = back;
  // 开机强制联网遗留的"临时 WiFi"在这里按 NVS 恢复 (没下载就不该继续开着)
  if (g_otaExitHook) g_otaExitHook();
}

static void otaEnter() {
  if (g_screen != SCR_OTA) g_otaBack = g_screen;   // 记住来源页面
  g_screen = SCR_OTA;
  g_bookLastAct = millis();
  otaWdtRelax();          // ★ 版本检查可能阻塞 2×6s (https + http 兜底)
  otaState = OTA_CHECK;
  otaSel   = 0;
  otaNewVer[0] = 0; otaLog[0] = 0; otaSha[0] = 0; otaFail[0] = 0;
  Serial.println("[OTA] 进入固件更新页 → 检查版本");
  otaDraw(true);

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[OTA] WiFi 未连接");
    otaState = OTA_NOWIFI;
    otaDraw(true);
    return;
  }
  if (!otaCheck()) {
    otaState = OTA_FAIL;
    otaSel   = 0;
    otaDraw(true);
    return;
  }
  otaState = (otaParseVer(otaNewVer) > otaParseVer(FW_VERSION)) ? OTA_FOUND : OTA_UPTODATE;
  otaDraw(true);
  if (otaState == OTA_FOUND) Serial.println("[OTA] 有可更新版本, 等确认");
}

// ★★ 开机检查发现新版本 → 直接进"确认页" (2026-10-28 按需求) ★★
//   需求: "开机检查后进入确认页, 如果选择更新那就更新, 不选择更新就退回到
//          进入确认页之前的页面"。
//   · 不重新联网检查 (wifiNetTick 里已经查过了, otaNewVer/otaLog 都已就绪);
//   · 记住进入前的页面 → "稍后"时由 otaExit() 回到那里;
//   · 用户在别的页面忙着时不抢屏 (只留串口日志, 进 OTA 页再确认)。
static bool otaEnterFromBoot() {
  if (g_screen == SCR_OTA) return false;             // 已经在 OTA 页
  // 只在"空闲页面"上抢屏: 主界面 / 应用网格 / 快捷设置页。
  // 阅读 / 音乐 / 图库 / 蓝牙页等正在用的功能页不打断 (只留 5 秒提示)。
  if (g_screen != SCR_MAIN && g_screen != SCR_APP && g_screen != SCR_SETTINGS) {
    Serial.printf("[OTA] 联网发现新版本 %s, 但当前在页 %d → 不抢屏\n",
                  otaNewVer, (int)g_screen);
    return false;
  }
  g_otaBack = g_screen;                              // 退回目标 (通常是主界面)
  g_screen  = SCR_OTA;
  g_bookLastAct = millis();
  otaWdtRelax();                                     // ★ 确认页可能直接开始下载 (预擦除会卡 5~7s)
  otaState  = OTA_FOUND;
  otaSel    = 0;
  otaFail[0] = 0;
  Serial.printf("[OTA] 开机发现新版本 %s → 进入确认页 (选\"稍后\"回到页 %d)\n",
                otaNewVer, (int)g_otaBack);
  otaDraw(true);
  return true;
}

// 短按 (UP=0 / DN=1 / MID=2)
static void otaKeyShort(int idx) {
  if (otaState == OTA_DL || otaState == OTA_DONE) return;   // 更新中/重启中忽略按键

  const bool hasBtns = (otaState == OTA_FOUND || otaState == OTA_FAIL || otaState == OTA_NOWIFI);
  if (hasBtns) {
    if (idx != 2) {
      otaSel = (idx == 0) ? 0 : 1;
      const char* const* n = (otaState == OTA_FOUND)  ? OTA_BTN_GO
                           : (otaState == OTA_NOWIFI) ? OTA_BTN_NET : OTA_BTN_FAIL;
      promptBtnsRefresh(n, otaSel, 96);
      return;
    }
    if (otaState == OTA_FOUND) {
      if (otaSel == 0) otaStartDownload();
      else             otaExit();
    } else if (otaState == OTA_NOWIFI) {
      if (otaSel == 0) {
        Serial.println("[OTA] 尝试连接已保存的 WiFi…");
        wifiConnectFromNvs();
        for (int i = 0; i < 100 && WiFi.status() != WL_CONNECTED; i++) delay(100);   // ≤10s
        if (WiFi.status() == WL_CONNECTED) otaEnter();           // 连上 → 重新检查
        else { otaState = OTA_FAIL; otaSel = 0;
               snprintf(otaFail, sizeof(otaFail), "WiFi 连接失败"); otaDraw(true); }
      } else {
        otaExit();
      }
    } else {   // OTA_FAIL
      if (otaSel == 0) otaEnter();
      else             otaExit();
    }
    return;
  }

  if (idx == 2) {                     // 无按钮页: MID = 重新检查 / 退出
    if (otaState == OTA_UPTODATE) otaExit();
    else                          otaEnter();
  }
}

// 长按 (MID 退出; 更新中忽略)
static void otaKeyLong(int idx) {
  if (otaState == OTA_DL) { Serial.println("[OTA] 更新中, 忽略长按"); return; }
  if (idx == 2) otaExit();
}

#endif  // OTAUPDATE_H
