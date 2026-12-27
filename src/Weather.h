// ============================================================
// Weather.h — 天气数据 (和风 / 心知, 2026-11-15)
// ------------------------------------------------------------
//   · 两家的响应都是 HTTPS + gzip (和风强制 gzip);
//     ★ 2026-11-17: gzip 改用 **ArduinoUZlib** (uzlib) 解压, JSON 改用
//       **ArduinoJson** 解析 —— 不再用工程里那套手写 strstr 解析器。
//       两个库都 vendored 在 lib/ 下 (见 lib/ArduinoUZlib/PATCH.md)。
//   · 服务端返回的字段名两套不同 → 解析后统一进 WxData;
//   · 缓存文件: SD 根目录 /WeatherData.LiwareSystemFiles (key=value 文本);
//   · 更新策略:
//       主界面: 联网时每 20 分钟一次; 点天气组件立即请求 (距上次 ≥3 分钟);
//       天气页: 每次进入请求一次 (距上次 ≥10 分钟);
//       请求中界面显示"正在请求中"。
//   · 经纬度: 优先用配置里的 Location (城市名/ID/经纬度); 城市名查不到时
//     可以退到配网/传输页收集的手机定位 (这里先留出 locFallback 字段)。
// ============================================================
#ifndef WEATHER_H
#define WEATHER_H

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <esp_heap_caps.h>
#include <ArduinoUZlib.h>   // ★ 2026-11-17: gzip 解压 (替代原 GzipDecode.h)
#include <ArduinoJson.h>    // ★ 2026-11-17: JSON 解析 (7.4.3, 替代手写 strstr)
#include "Storage.h"

// ★ 2026-11-17: 解压后 JSON 的长度上限。和风 now/3d 解压后各 ~1~2KB,
//   心知 daily 也 ~2KB, 12KB 足够宽松; 同时避免坏数据让库申请超大缓冲。
#define WX_MAX_JSON   12288

#define WX_CACHE_FILE   "/WeatherData.LiwareSystemFiles"
#define WX_MIN_INTERVAL_MS   (30UL * 1000UL)           // ★ 2026-11-16: 手动刷新最短 30 秒
// ★ 2026-11-18: 数据 15 分钟有效 → 自动刷新间隔从 20 分钟缩到 10 分钟,
//   保证在线时首页几乎不会出现"过期/离线"。
#define WX_AUTO_INTERVAL_MS  (10UL * 60UL * 1000UL)    // 主界面自动刷新
#define WX_PAGE_INTERVAL_MS  (10UL * 60UL * 1000UL)    // 天气页刷新最短间隔
#define WX_HTTP_TIMEOUT_MS   9000

struct WxDay {
  char    date[12];
  char    text[24];
  int16_t tmin, tmax;
};

struct WxData {
  bool     valid;
  char     prov[8];          // "qq" / "sx"
  char     city[40];
  char     dateText[20];     // "11月15日"
  int16_t  temp;
  int16_t  feels;
  char     text[32];         // 天气现象
  char     code[8];
  int16_t  tmin, tmax;       // 今日高低温
  char     windDir[16];
  char     windSpd[16];      // "3m/s" 或 "3级"
  char     desc[48];         // 文字叙述 (text 字段)
  char     updateAt[20];     // 显示用: "13:38" / "昨日"
  char     updRaw[32];       // API 原始更新时间 (和风 updateTime / 心知 last_update)
  WxDay    days[3];
};

// ★ 2026-11-17: 和风「每小时天气」(24h) 列表项 —— UI 按列表显示:
//   时间 | 本地化天气现象 | 温度 | 降水概率 | 风向风力
struct WxHour {
  char    time[6];      // "15:00"
  char    day[4];       // 跨天标记: "" = 今天, "明" = 次日
  int16_t temp;
  uint8_t pop;          // 降水概率 %
  char    text[24];     // condition.text (lang=zh)
  char    windDir[16];
  uint8_t windScale;
};
#define WX_HOUR_MAX 24
static WxHour   g_wxHours[WX_HOUR_MAX];
static uint8_t  g_wxHourCount = 0;
static char     g_wxHourUpd[20] = "";    // 显示用更新时间 "13:35" / "昨日"
static uint32_t g_wxHourAt = 0;          // 上次成功请求 (millis)
static char     g_wxHourProv[8] = "";    // 数据来源 ("qq")

static WxData     g_wxData;

// ★ 2026-11-18: 天气数据有效期 —— 默认 15 分钟。
//   · 首页: 15 分钟内继续显示; 过期后显示"【天气离线】"。
//   · 天气页: 过期后仍显示缓存数据, 但标题"天气"后加"[过期]"。
//   · 同步时间落缓存(ts=...), 重启后仍能判断是否过期。
#define WX_VALID_SEC (15UL * 60UL)
static uint32_t g_wxSyncEpoch = 0;   // 上次成功同步的 Unix 时间 (0=未知)
static uint32_t g_wxSyncMs    = 0;   // 本次开机的同步时刻 (millis, 0=未同步)

static uint32_t wxNowEpoch() {
  if (!g_timeValid || g_now.tm_year <= 0) return 0;
  struct tm t = g_now;
  return (uint32_t)mktime(&t);
}

static bool wxDataFresh() {
  if (!g_wxData.valid) return false;
  const uint32_t now = wxNowEpoch();
  if (g_wxSyncEpoch && now) {
    if (now < g_wxSyncEpoch) return true;     // 时钟被回拨 → 当作刚同步, 不误判过期
    return (uint32_t)(now - g_wxSyncEpoch) < WX_VALID_SEC;
  }
  if (g_wxSyncMs)
    return (uint32_t)(millis() - g_wxSyncMs) < WX_VALID_SEC * 1000UL;
  // 没有可靠时间基准: 开机 15 分钟内先当"新鲜" (离线也能看一会儿), 之后算过期
  return millis() < WX_VALID_SEC * 1000UL;
}
// ★ 2026-11-16: 上次使用的提供商 (优先请求它) + 城市名缓存
static char       g_wxPreferred[8] = "";
static void wxLoadPreferred() {
  if (!g_prefsReady) return;
  const String s = g_prefs.getString("wxProv", "");
  snprintf(g_wxPreferred, sizeof(g_wxPreferred), "%s", s.c_str());
  if (g_wxPreferred[0]) Serial.printf("[天气] 首选提供商: %s\n", g_wxPreferred);
}
static void wxSavePreferred(const char* prov) {
  if (!g_prefsReady || !prov || !prov[0]) return;
  snprintf(g_wxPreferred, sizeof(g_wxPreferred), "%s", prov);
  g_prefs.putString("wxProv", prov);
}
static bool       g_wxFetching = false;
static uint32_t   g_wxLastAt   = 0;     // 上次成功请求 (millis)
static uint32_t   g_wxAutoAt   = 0;     // 下次自动刷新时刻
static char       g_wxStatus[24] = "";  // 主界面组件上显示的临时状态

// ---------------- JSON (ArduinoJson) ----------------
// ★ 2026-11-17: 原来的手写 strstr 取值 (wxFindKey / wxPickStr / wxPickNum /
//   wxSubObj) 全部换掉。典型用法:
//     JsonDocument doc;
//     if (!wxJsonParse(doc, json, "和风 now")) return false;
//     const int t = wxNum(doc["now"]["temp"]);
//   ★ 和风 / 心知的数值字段都是**字符串** ("12"/"0"), 所以 wxNum() 同时接受
//     数字与数字字符串; 字段缺失 / null → 返回默认值, 不会串台。
static bool wxJsonParse(JsonDocument& doc, const String& json, const char* tag) {
  const DeserializationError err = deserializeJson(doc, json.c_str());
  if (err) {
    Serial.printf("[天气] ✗ %s JSON 解析失败: %s (%u 字节)\n",
                  tag, err.c_str(), (unsigned)json.length());
    return false;
  }
  return true;
}

// 数字 / 数字字符串 / 浮点 → int; 缺失或 null → def
static int wxNum(JsonVariantConst v, int def = 0) {
  if (v.is<int>())   return v.as<int>();
  if (v.is<float>()) return (int)v.as<float>();
  if (v.is<const char*>()) {
    const char* s = v.as<const char*>();
    if (s && s[0]) return atoi(s);
  }
  return def;
}

// 字符串字段 → 固定缓冲 (带截断保护); 缺失 → def
static void wxStr(JsonVariantConst v, char* out, size_t n, const char* def = "") {
  const char* s = v.is<const char*>() ? v.as<const char*>() : nullptr;
  snprintf(out, n, "%s", (s && s[0]) ? s : def);
}

// ★ 2026-11-17: 原始更新时间 → 显示文本。
//   和风 "2026-11-17T13:35+08:00" / 心知 ISO8601 → 今天 "13:35", 不是今天 "昨日"。
static void wxFormatUpdateRaw(const char* raw, char* out, size_t n) {
  int y = 0, mo = 0, da = 0;
  if (raw && sscanf(raw, "%d-%d-%d", &y, &mo, &da) == 3) {
    const bool today = (g_now.tm_year > 0) && (y == g_now.tm_year + 1900) &&
                       (mo == g_now.tm_mon + 1) && (da == g_now.tm_mday);
    if (today) {
      const char* t = strchr(raw, 'T');
      if (t && strlen(t) >= 6) snprintf(out, n, "%.5s", t + 1);
      else snprintf(out, n, "%02d:%02d", g_now.tm_hour, g_now.tm_min);
    } else {
      snprintf(out, n, "昨日");
    }
    return;
  }
  snprintf(out, n, "%02d:%02d", g_now.tm_hour, g_now.tm_min);
}

// "2026-11-17" → "11月17日" (天气页标题用)
static void wxDateTextFromYmd(const char* ymd, char* out, size_t n) {
  int y = 0, mo = 0, da = 0;
  if (ymd && sscanf(ymd, "%d-%d-%d", &y, &mo, &da) == 3)
    snprintf(out, n, "%d月%d日", mo, da);
}

// ---------------- HTTP (HTTPS + gzip) ----------------
// ★ 2026-11-16: 调试用 hex dump (前 1KB)
static void wxHexDump(const char* tag, const uint8_t* p, size_t n) {
  const size_t m = (n < 1024) ? n : 1024;
  Serial.printf("[天气] %s (%u 字节, 显示前 %u):\n", tag, (unsigned)n, (unsigned)m);
  char line[32 * 3 + 8];
  for (size_t i = 0; i < m; i += 32) {
    int o = 0;
    for (size_t k = 0; k < 32 && i + k < m; k++)
      o += snprintf(line + o, sizeof(line) - (size_t)o, "%02X ", p[i + k]);
    Serial.println(line);
  }
}

static bool wxHttpGet(const String& url, String& out) {
  if (WiFi.status() != WL_CONNECTED) return false;
  out = "";

  WiFiClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  http.setConnectTimeout(WX_HTTP_TIMEOUT_MS);
  http.setTimeout(WX_HTTP_TIMEOUT_MS);
  if (!http.begin(tls, url)) { Serial.println("[天气] ✗ http.begin 失败"); return false; }
  http.addHeader("Accept-Encoding", "gzip");
  http.addHeader("Accept", "application/json");
  const int code = http.GET();
  if (code != 200) {
    Serial.printf("[天气] ✗ HTTP %d (%s)\n", code, url.c_str());
    http.end();
    return false;
  }

  const int contentLen = http.getSize();
  uint8_t* in = (uint8_t*)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM);
  if (!in) in = (uint8_t*)malloc(8192);
  if (!in) { http.end(); return false; }

  WiFiClient* stream = http.getStreamPtr();
  size_t n = 0;
  const uint32_t t0 = millis();
  while (n < 8190 && (uint32_t)(millis() - t0) < WX_HTTP_TIMEOUT_MS) {
    const size_t avail = stream ? stream->available() : 0;
    if (avail == 0) {
      if (!http.connected()) break;
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    const int r = stream->read(in + n, (avail < (8190 - n)) ? avail : (8190 - n));
    if (r <= 0) break;
    n += (size_t)r;
    if (contentLen > 0 && n >= (size_t)contentLen) break;
  }
  http.end();

  if (n == 0) { free(in); Serial.println("[天气] ✗ 读不到响应体"); return false; }

  // ★★ 2026-11-17: gzip 解压改用 ArduinoUZlib (vendored 在 lib/ArduinoUZlib) ★★
  //   库内部按 gzip 尾部 ISIZE 分配输出缓冲, 所以先自己校验一遍再喂给它:
  //   gzip 头 10 字节 + 尾部 8 字节, 总长至少 18; ISIZE 必须落在合理范围。
  if (n > 2 && in[0] == 0x1F && in[1] == 0x8B) {
    if (n < 18) {
      Serial.printf("[天气] ✗ gzip 数据太短 (%u 字节)\n", (unsigned)n);
      free(in);
      return false;
    }
    const uint32_t isize = (uint32_t)in[n - 4]
                         | ((uint32_t)in[n - 3] << 8)
                         | ((uint32_t)in[n - 2] << 16)
                         | ((uint32_t)in[n - 1] << 24);
    if (isize == 0 || isize > WX_MAX_JSON) {
      Serial.printf("[天气] ✗ gzip ISIZE 异常: %u (上限 %u)\n",
                    (unsigned)isize, (unsigned)WX_MAX_JSON);
      free(in);
      return false;
    }

    uint8_t* outBuf = nullptr;
    uint32_t outLen = 0;
    const int32_t rc = ArduinoUZlib::decompress(in, (uint32_t)n, outBuf, outLen);
    if (rc <= 0 || !outBuf) {
      Serial.printf("[天气] ✗ gzip 解压失败 (rc=%d, in=%u)\n", (int)rc, (unsigned)n);
      if (n >= 10)
        Serial.printf("[天气] gzip 头: %02X %02X %02X %02X %02X %02X %02X %02X | %02X %02X\n",
                      in[0], in[1], in[2], in[3], in[4], in[5], in[6], in[7], in[8], in[9]);
      wxHexDump("gzip 原始", in, (n < 64) ? n : 64);
      free(outBuf);              // 库失败时已置空, 这里只是兜底
      free(in);
      return false;
    }
    out = String((char*)outBuf); // 库已在末尾补 '\0'
    free(outBuf);
    free(in);
    Serial.printf("[天气] ✓ 响应 %u 字节 (解压后 %u)\n",
                  (unsigned)n, (unsigned)outLen);
    return out.length() > 0;
  }

  // 非 gzip (两家 API 都强制 gzip, 这里只作兜底): 原样当文本
  {
    const size_t len = (n > (size_t)WX_MAX_JSON) ? (size_t)WX_MAX_JSON : n;
    out.reserve(len + 1);
    for (size_t i = 0; i < len; i++) out += (char)in[i];
    free(in);
    Serial.printf("[天气] ✓ 响应 %u 字节 (未压缩)\n", (unsigned)n);
    return out.length() > 0;
  }
}

// ---------------- 和风 ----------------
// ★ 2026-11-16: 和风的 now 不返回城市名 → 用 GeoAPI 反查一次, 结果缓存到 NVS。
static void wxResolveQqCity() {
  if (g_wxData.city[0]) return;
  if (g_prefsReady) {
    const String c = g_prefs.getString("wxQCity", "");
    if (c.length()) {
      snprintf(g_wxData.city, sizeof(g_wxData.city), "%s", c.c_str());
      return;
    }
  }
  if (!g_wx.qqLoc[0] || !g_wx.qqKey[0]) return;
  String url = "https://geoapi.qweather.com/v2/city/lookup?location=";
  url += g_wx.qqLoc;
  url += "&key=";
  url += g_wx.qqKey;
  url += "&lang=zh";
  String j;
  if (!wxHttpGet(url, j)) return;

  // ★ 2026-11-17: 改用 ArduinoJson —— GeoAPI 结构:
  //   {"code":"200","location":[{"name":"北京","id":"101010100",...}]}
  JsonDocument doc;
  if (!wxJsonParse(doc, j, "和风 CityLookup")) return;
  JsonArrayConst locs = doc["location"].as<JsonArrayConst>();
  if (locs.isNull() || locs.size() == 0) return;
  wxStr(locs[0]["name"], g_wxData.city, sizeof(g_wxData.city));
  if (g_wxData.city[0]) {
    Serial.printf("[天气] 和风城市反查: %s\n", g_wxData.city);
    if (g_prefsReady) g_prefs.putString("wxQCity", g_wxData.city);
  }
}

static bool wxFetchQq(WxData& d) {
  if (!g_wx.qqLoc[0] || !g_wx.qqKey[0]) return false;
  String base = "https://";
  base += g_wx.qqHost[0] ? g_wx.qqHost : "devapi.qweather.com";
  const String q = "?location=" + String(g_wx.qqLoc) + "&key=" + String(g_wx.qqKey) +
                   "&lang=zh&unit=m";

  String nowJson;
  if (!wxHttpGet(base + "/v7/weather/now" + q, nowJson)) return false;

  WxData t;
  memset(&t, 0, sizeof(t));
  snprintf(t.prov, sizeof(t.prov), "qq");

  {  // ★ 作用域: JsonDocument 出块即释放, 解析 3d 时不同时占两份内存
    JsonDocument doc;
    if (!wxJsonParse(doc, nowJson, "和风 now")) return false;
    // 和风: {"code":"200","updateTime":"2026-11-17T13:35+08:00","now":{...}}
    wxStr(doc["code"], t.code, sizeof(t.code));
    if (strcmp(t.code, "200") != 0) {
      Serial.printf("[天气] 和风 now code=%s\n", t.code);
      return false;
    }
    wxStr(doc["updateTime"], t.updRaw, sizeof(t.updRaw));

    JsonObjectConst now = doc["now"].as<JsonObjectConst>();
    if (now.isNull()) { Serial.println("[天气] 和风 now 字段缺失"); return false; }
    t.temp  = (int16_t)wxNum(now["temp"]);
    t.feels = (int16_t)wxNum(now["feelsLike"], t.temp);
    wxStr(now["text"], t.text, sizeof(t.text));
    wxStr(now["windDir"], t.windDir, sizeof(t.windDir));
    snprintf(t.windSpd, sizeof(t.windSpd), "%d级", wxNum(now["windScale"]));
    if (t.text[0]) snprintf(t.desc, sizeof(t.desc), "%s", t.text);
  }

  // 3 天预报 (失败不影响 now 的数据)
  String dJson;
  if (wxHttpGet(base + "/v7/weather/3d" + q, dJson)) {
    JsonDocument doc;
    if (wxJsonParse(doc, dJson, "和风 3d")) {
      // {"code":"200","daily":[{"fxDate":"...","tempMax":"12",...}, ...]}
      JsonArrayConst daily = doc["daily"].as<JsonArrayConst>();
      int i = 0;
      for (JsonObjectConst day : daily) {
        if (i >= 3) break;
        WxDay& dd = t.days[i];
        wxStr(day["fxDate"], dd.date, sizeof(dd.date));
        wxStr(day["textDay"], dd.text, sizeof(dd.text));
        dd.tmax = (int16_t)wxNum(day["tempMax"]);
        dd.tmin = (int16_t)wxNum(day["tempMin"]);
        i++;
      }
      if (t.days[0].date[0]) {
        t.tmax = t.days[0].tmax;
        t.tmin = t.days[0].tmin;
      }
    }
  }
  // ★ 2026-11-17: 天气页标题的日期 —— 用 daily[0].fxDate (3d 失败则退回 updateTime)
  if (t.days[0].date[0]) wxDateTextFromYmd(t.days[0].date, t.dateText, sizeof(t.dateText));
  else                   wxDateTextFromYmd(t.updRaw, t.dateText, sizeof(t.dateText));

  g_wxSyncEpoch = wxNowEpoch();          // ★ 2026-11-18: 15 分钟有效期起点
  g_wxSyncMs    = millis();

  t.valid = true;
  g_wxData = t;
  wxResolveQqCity();            // ★ 2026-11-16: 反查城市名 (只查一次, 结果进 NVS)
  return true;
}

// ---------------- 和风: 每小时天气 (24h) ----------------
// ★ 2026-11-17 新增: 天气页点击 MID 进入的列表页数据。
//   API: GET /v7/weather/24h, 字段: fxTime/temp/text/pop/windDir/windScale。
//   只支持和风 (心知的小时级 API 要付费版, 这里不做)。
static bool wxFetchQqHourly() {
  if (!g_wx.qqLoc[0] || !g_wx.qqKey[0]) return false;
  String base = "https://";
  base += g_wx.qqHost[0] ? g_wx.qqHost : "devapi.qweather.com";
  const String q = "?location=" + String(g_wx.qqLoc) + "&key=" + String(g_wx.qqKey) +
                   "&lang=zh&unit=m";

  String json;
  if (!wxHttpGet(base + "/v7/weather/24h" + q, json)) return false;

  JsonDocument doc;
  if (!wxJsonParse(doc, json, "和风 24h")) return false;
  char code[8] = "";
  wxStr(doc["code"], code, sizeof(code));
  if (strcmp(code, "200") != 0) {
    Serial.printf("[天气] 和风 24h code=%s\n", code);
    return false;
  }
  char upd[32] = "";
  wxStr(doc["updateTime"], upd, sizeof(upd));
  JsonArrayConst hourly = doc["hourly"].as<JsonArrayConst>();
  if (hourly.isNull()) return false;

  WxHour tmp[WX_HOUR_MAX];
  memset(tmp, 0, sizeof(tmp));
  int n = 0;
  char firstDate[12] = "";
  for (JsonObjectConst h : hourly) {
    if (n >= WX_HOUR_MAX) break;
    char fx[32] = "";
    wxStr(h["fxTime"], fx, sizeof(fx));
    const char* tp = strchr(fx, 'T');
    if (!tp || strlen(tp) < 6) continue;          // "2026-11-17T15:00+08:00"
    snprintf(tmp[n].time, sizeof(tmp[n].time), "%.5s", tp + 1);   // "15:00"
    if (!firstDate[0]) snprintf(firstDate, sizeof(firstDate), "%.10s", fx);
    else if (strncmp(fx, firstDate, 10) != 0)
      snprintf(tmp[n].day, sizeof(tmp[n].day), "明");
    tmp[n].temp = (int16_t)wxNum(h["temp"]);
    wxStr(h["text"], tmp[n].text, sizeof(tmp[n].text));
    tmp[n].pop = (uint8_t)wxNum(h["pop"]);
    wxStr(h["windDir"], tmp[n].windDir, sizeof(tmp[n].windDir));
    tmp[n].windScale = (uint8_t)wxNum(h["windScale"]);
    n++;
  }
  if (n == 0) return false;

  memcpy(g_wxHours, tmp, sizeof(WxHour) * (size_t)n);
  g_wxHourCount = (uint8_t)n;
  g_wxHourAt = millis();
  snprintf(g_wxHourProv, sizeof(g_wxHourProv), "qq");
  wxFormatUpdateRaw(upd, g_wxHourUpd, sizeof(g_wxHourUpd));
  Serial.printf("[天气] 和风 24h 就绪: %d 条 (更新 %s)\n", n, g_wxHourUpd);
  return true;
}

// ---------------- 心知 ----------------
static bool wxFetchSx(WxData& d) {
  if (!g_wx.sxLoc[0] || !g_wx.sxKey[0]) return false;
  const String base = "https://api.seniverse.com/v3";
  const String q = "?key=" + String(g_wx.sxKey) + "&location=" + String(g_wx.sxLoc) +
                   "&language=zh-Hans&unit=c";

  String nowJson;
  if (!wxHttpGet(base + "/weather/now.json" + q, nowJson)) return false;

  WxData t;
  memset(&t, 0, sizeof(t));
  snprintf(t.prov, sizeof(t.prov), "sx");

  {  // ★ 作用域: JsonDocument 出块即释放, 解析 daily 时不同时占两份内存
    JsonDocument doc;
    if (!wxJsonParse(doc, nowJson, "心知 now")) return false;
    // 心知: {"results":[{"location":{...},"now":{...},"last_update":"..."}]}
    JsonArrayConst results = doc["results"].as<JsonArrayConst>();
    if (results.isNull() || results.size() == 0) {
      Serial.println("[天气] 心知 results 缺失");
      return false;
    }
    JsonObjectConst r = results[0].as<JsonObjectConst>();
    wxStr(r["last_update"], t.updRaw, sizeof(t.updRaw));

    JsonObjectConst now = r["now"].as<JsonObjectConst>();
    if (now.isNull()) { Serial.println("[天气] 心知 now 字段缺失"); return false; }
    t.temp  = (int16_t)wxNum(now["temperature"]);
    t.feels = (int16_t)wxNum(now["feels_like"], t.temp);
    wxStr(now["text"], t.text, sizeof(t.text));
    wxStr(now["code"], t.code, sizeof(t.code));
    if (t.text[0]) snprintf(t.desc, sizeof(t.desc), "%s", t.text);

    // 城市名
    wxStr(r["location"]["name"], t.city, sizeof(t.city));
  }

  String dJson;
  if (wxHttpGet(base + "/weather/daily.json" + q + "&days=3", dJson)) {
    JsonDocument doc;
    if (wxJsonParse(doc, dJson, "心知 daily")) {
      // {"results":[{"daily":[{"date":"...","text_day":"...","high":"12",...}]}]}
      JsonArrayConst results = doc["results"].as<JsonArrayConst>();
      if (!results.isNull() && results.size() > 0) {
        JsonArrayConst daily = results[0]["daily"].as<JsonArrayConst>();
        int i = 0;
        for (JsonObjectConst day : daily) {
          if (i >= 3) break;
          WxDay& dd = t.days[i];
          wxStr(day["date"], dd.date, sizeof(dd.date));
          wxStr(day["text_day"], dd.text, sizeof(dd.text));
          dd.tmax = (int16_t)wxNum(day["high"]);
          dd.tmin = (int16_t)wxNum(day["low"]);
          i++;
        }
        if (t.days[0].date[0]) {
          t.tmax = t.days[0].tmax;
          t.tmin = t.days[0].tmin;
        }
      }
    }
  }
  // ★ 2026-11-17: 天气页标题的日期
  if (t.days[0].date[0]) wxDateTextFromYmd(t.days[0].date, t.dateText, sizeof(t.dateText));
  else                   wxDateTextFromYmd(t.updRaw, t.dateText, sizeof(t.dateText));

  g_wxSyncEpoch = wxNowEpoch();          // ★ 2026-11-18: 15 分钟有效期起点
  g_wxSyncMs    = millis();

  t.valid = true;
  g_wxData = t;
  return true;
}

// ---------------- 缓存 ----------------
static void wxCacheSave() {
  if (!g_wxData.valid) return;
  File f = stg::open(WX_CACHE_FILE, FILE_WRITE);
  if (!f) return;
  f.print("LWX1\n");
  f.printf("ts=%u\n",     (unsigned)g_wxSyncEpoch);   // ★ 2026-11-18: 同步时刻(判断15分钟有效期)
  f.printf("prov=%s\n",   g_wxData.prov);
  f.printf("city=%s\n",   g_wxData.city);
  f.printf("date=%s\n",   g_wxData.dateText);
  f.printf("temp=%d\n",   (int)g_wxData.temp);
  f.printf("feels=%d\n",  (int)g_wxData.feels);
  f.printf("text=%s\n",   g_wxData.text);
  f.printf("tmin=%d\n",   (int)g_wxData.tmin);
  f.printf("tmax=%d\n",   (int)g_wxData.tmax);
  f.printf("wdir=%s\n",   g_wxData.windDir);
  f.printf("wspd=%s\n",   g_wxData.windSpd);
  f.printf("desc=%s\n",   g_wxData.desc);
  f.printf("upd=%s\n",    g_wxData.updateAt);
  for (int i = 0; i < 3; i++)
    f.printf("d%d=%s|%s|%d|%d\n", i, g_wxData.days[i].date, g_wxData.days[i].text,
             (int)g_wxData.days[i].tmin, (int)g_wxData.days[i].tmax);
  f.close();
  Serial.println("[天气] 缓存已写入 " WX_CACHE_FILE);
}

static void wxCacheLoad() {
  // ★ 2026-11-16: 先判断存在 —— 直接 open(FILE_READ) 不存在的文件会刷 E 日志
  if (!stg::exists(WX_CACHE_FILE)) return;
  File f = stg::open(WX_CACHE_FILE, FILE_READ);
  if (!f) return;
  char line[128];
  int ln = 0;
  WxData t;
  memset(&t, 0, sizeof(t));
  while (f.available()) {
    int i = 0;
    while (f.available() && i < (int)sizeof(line) - 1) {
      const int c = f.read();
      if (c < 0 || c == '\n') break;
      line[i++] = (char)c;
    }
    line[i] = 0;
    ln++;
    if (ln == 1) { if (strcmp(line, "LWX1") != 0) { f.close(); return; } continue; }
    char* eq = strchr(line, '=');
    if (!eq) continue;
    *eq = 0;
    const char* k = line;
    const char* v = eq + 1;
    if      (!strcmp(k, "prov")) snprintf(t.prov, sizeof(t.prov), "%s", v);
    else if (!strcmp(k, "city")) snprintf(t.city, sizeof(t.city), "%s", v);
    else if (!strcmp(k, "date")) snprintf(t.dateText, sizeof(t.dateText), "%s", v);
    else if (!strcmp(k, "temp")) t.temp = (int16_t)atoi(v);
    else if (!strcmp(k, "feels")) t.feels = (int16_t)atoi(v);
    else if (!strcmp(k, "text")) snprintf(t.text, sizeof(t.text), "%s", v);
    else if (!strcmp(k, "tmin")) t.tmin = (int16_t)atoi(v);
    else if (!strcmp(k, "tmax")) t.tmax = (int16_t)atoi(v);
    else if (!strcmp(k, "wdir")) snprintf(t.windDir, sizeof(t.windDir), "%s", v);
    else if (!strcmp(k, "wspd")) snprintf(t.windSpd, sizeof(t.windSpd), "%s", v);
    else if (!strcmp(k, "desc")) snprintf(t.desc, sizeof(t.desc), "%s", v);
    else if (!strcmp(k, "upd"))  snprintf(t.updateAt, sizeof(t.updateAt), "%s", v);
    else if (!strcmp(k, "ts"))   g_wxSyncEpoch = (uint32_t)strtoul(v, nullptr, 10);
    else if (k[0] == 'd' && k[1] >= '0' && k[1] <= '2') {
      const int di = k[1] - '0';
      char* p1 = strchr((char*)v, '|');
      if (p1) {
        *p1 = 0;
        snprintf(t.days[di].date, sizeof(t.days[di].date), "%s", v);
        char* p2 = p1 + 1;
        char* p3 = strchr(p2, '|');
        if (p3) {
          *p3 = 0;
          snprintf(t.days[di].text, sizeof(t.days[di].text), "%s", p2);
          char* p4 = strchr(p3 + 1, '|');
          if (p4) {
            *p4 = 0;
            t.days[di].tmin = (int16_t)atoi(p3 + 1);
            t.days[di].tmax = (int16_t)atoi(p4 + 1);
          }
        }
      }
    }
  }
  f.close();
  if (t.temp || t.text[0]) {
    t.valid = true;
    g_wxData = t;
    Serial.printf("[天气] 缓存载入: %s %d°C %s\n", t.city, (int)t.temp, t.text);
  }
}

// ★ 2026-11-16: 更新时间显示: 今天只显示 HH:MM; 不是今天 → "昨日"
static void wxFormatUpdateAt(WxData& d) {
  wxFormatUpdateRaw(d.updRaw, d.updateAt, sizeof(d.updateAt));
}

// ★ 2026-11-18: 手动切换提供商后, 把"当前显示的这家"落成默认:
//   写 NVS (wxProv) + 落盘当前天气缓存。否则重启后又会回到上一次自动请求的
//   那家 —— 表现就是"天气页手动切到和风, 重启后首页/天气页还是心知"。
static void wxPersistCurrentProv() {
  if (!g_wxData.valid || !g_wxData.prov[0]) return;
  wxSavePreferred(g_wxData.prov);
  wxCacheSave();
}

// ---------------- 请求 (统一入口) ----------------
static bool wxFetch(bool manual) {
  if (g_wxFetching) return false;
  if (WiFi.status() != WL_CONNECTED) { snprintf(g_wxStatus, sizeof(g_wxStatus), "无网络"); return false; }

  g_wxFetching = true;
  snprintf(g_wxStatus, sizeof(g_wxStatus), "正在请求中");
  Serial.printf("[天气] 开始请求 (%s)\n", manual ? "手动" : "自动");

  // ★★ 2026-11-18 按需求: 自动请求**只打默认提供商**, 失败也不再换另一家 ★★
  //   默认 = NVS 里的 wxProv (手动切换/成功请求时会写); 没保存过就取已启用的第一家。
  //   这样"心知为默认"时绝不会去请求和风, 省调用次数; 手动 UP/DN 切换仍可换家。
  const bool prefQq = (g_wxPreferred[0] == 0) ? (g_wx.qqOn || !g_wx.sxOn)
                                              : (strcmp(g_wxPreferred, "qq") == 0);
  bool ok = false;
  if (prefQq) {
    if (g_wx.qqOn)      ok = wxFetchQq(g_wxData);
    else if (g_wx.sxOn) ok = wxFetchSx(g_wxData);   // 默认那家没启用 → 只能用另一家
  } else {
    if (g_wx.sxOn)      ok = wxFetchSx(g_wxData);
    else if (g_wx.qqOn) ok = wxFetchQq(g_wxData);
  }
  if (ok) wxSavePreferred(g_wxData.prov);   // 记住这次用的提供商

  // ★ 2026-11-16: 无论成功/失败都记请求时刻, 并统一排下一次自动重试。
  //   失败时如果不动 g_wxAutoAt, 主循环下一轮就会立刻再请求 (9 秒一次死循环)。
  g_wxLastAt = millis();
  // ★ 2026-11-18: 失败 5 分钟后就重试 (而不是等满 10 分钟) —— 15 分钟有效期
  //   内还有机会补上, 不至于刚过 15 分钟就"离线"。
  g_wxAutoAt = millis() + (ok ? WX_AUTO_INTERVAL_MS : 5UL * 60UL * 1000UL);
  if (ok) {
    // 更新时间格式 (今天 HH:MM / 昨日)
    wxFormatUpdateAt(g_wxData);
    wxCacheSave();
    snprintf(g_wxStatus, sizeof(g_wxStatus), "已更新");
    if (g_wxRefreshMainHook) g_wxRefreshMainHook();   // ★ 主界面天气行局刷
  } else {
    snprintf(g_wxStatus, sizeof(g_wxStatus), "请求失败");
  }
  g_wxFetching = false;
  Serial.printf("[天气] 请求结束: %s\n", ok ? "成功" : "失败");
  return ok;
}

static const char* wxProvName(const char* prov) {
  return (prov && !strcmp(prov, "sx")) ? "心知天气" : "和风天气";
}

#endif  // WEATHER_H
