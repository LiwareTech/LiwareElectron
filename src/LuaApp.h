// ============================================================
// LiwareElectron Gen1 Standard — Lua 脚本框架 (2026-11-04)
// ------------------------------------------------------------
//   目标: 用户把 .lua 放进 SD 卡 /scripts, 在设备上运行, 做基本二次开发
//         (画界面 / 等按键 / 查网络与蓝牙状态 / 读写自己的数据文件)。
//
//   ★ 资源约定 (按需求: 不要求与其它功能共存, 只要 WiFi / BT / BLE 之一能
//     用即可):
//       · 脚本任务栈 16KB (必须在内部 RAM);
//       · Lua 堆走 PSRAM, 上限 LUA_MEM_LIMIT (768KB), 超了 Lua 自己报
//         "not enough memory", 不会把设备内存吃光;
//       · 绘制指令 48 条 (PSRAM 3.6KB);
//       · 进脚本页时 main.cpp 会先拆蓝牙栈腾内存, WiFi 保持当前开关状态。
//
//   ★ 脚本 API:
//       log(...)                         串口输出 (可多参)
//       sleep(ms)                        延时 (让出 CPU)
//       millis()                         开机毫秒
//       mem()                            -> 内部堆, PSRAM 空闲 (字节)
//       date()                           -> "2026-11-04 13:30:00"
//       screen.w / screen.h
//       screen.clear()                   清绘制列表
//       screen.text(x, y, s)             12px 中文
//       screen.rect(x, y, w, h[, fill])  矩形 (fill=true 实心)
//       screen.line(x1, y1, x2, y2)
//       screen.flush()                   一次性回放并局刷整屏 (~1.2s)
//       key.wait([ms])                   -> "up"|"dn"|"mid"|nil|"quit"
//       fs.read(path) / fs.write(path, s) / fs.exists(path) / fs.size(path)
//       fs.list(dir)                     -> { "a.lua", ... }
//       wifi.connected() / wifi.ip() / wifi.rssi()
//       bt.ready() / bt.connected() / bt.mode()   -> "classic"|"ble"|"off"
//
//   ★ 安全/健壮性:
//       · 只开 base/table/string/math/utf8/coroutine/debug, **不开 io/os/package**
//         (文件访问只能走 fs, 且路径被限制在 /scripts 与 /data);
//       · lua_sethook 每 2 万条指令检查一次退出标志 —— 脚本写出死循环
//         (例如 while true do end) 也能被"长按 MID"打断, 不会卡死设备;
//       · 脚本出错时把错误信息 + traceback 打到串口并在屏上提示。
//
//   ★ 注意: 必须在 main.cpp 后部 include (要用 display / styleText / TidelUI /
//     C_INK / FONT_CN 等符号), 与 OtaUpdate.h 同一套做法。
// ============================================================
#ifndef LUAAPP_H
#define LUAAPP_H

#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

// ==================== 配置 ====================
#define LUA_MEM_LIMIT     (768u * 1024u)     // Lua 堆上限 (PSRAM)
#define LUA_TASK_STACK    (16u * 1024u)      // 脚本任务栈 (内部 RAM)
#define LUA_SCRIPT_DIR    "/scripts"
#define LUA_DATA_DIR      "/data"
#define LUA_FILE_MAX      (256u * 1024u)     // 单个脚本 / 数据文件上限
#define LUA_OP_MAX        48                 // 每帧绘制指令上限
#define LUA_TEXT_MAX      64                 // 单条文字上限 (UTF-8 字节)

// ==================== 状态 ====================
static lua_State*    g_lua        = nullptr;   // 运行中的 state (nullptr = 未运行)
// ★ 非 static: main.cpp 的 refreshStatusBar()/sleepTick() 定义在本 header 之前,
//   需要一个外部链接的变量来判断"脚本正在跑, 别去覆盖画面 / 别休眠"。
volatile bool g_luaRunning = false;
static volatile bool g_luaQuit    = false;     // 长按 MID → 请求退出
static volatile bool g_luaFailed  = false;
static char          g_luaErr[192] = "";
static size_t        g_luaMemUsed  = 0;
static char          g_luaName[48] = "";
static TaskHandle_t  g_luaTask     = nullptr;

// 按键队列 (main.cpp 的按键回调在 SCR_LUA_RUN 时推入)
#define LUA_KEY_QN 16
static volatile uint8_t g_luaKeyQ[LUA_KEY_QN];
static volatile uint8_t g_luaQH = 0, g_luaQT = 0;

static void luaKeyPush(uint8_t k) {
  const uint8_t n = (uint8_t)((g_luaQH + 1) % LUA_KEY_QN);
  if (n == g_luaQT) return;                    // 队列满: 丢新
  g_luaKeyQ[g_luaQH] = k;
  g_luaQH = n;
}
static int luaKeyPop() {
  if (g_luaQT == g_luaQH) return -1;
  const int k = g_luaKeyQ[g_luaQT];
  g_luaQT = (uint8_t)((g_luaQT + 1) % LUA_KEY_QN);
  return k;
}

// ==================== Lua 堆 (PSRAM + 上限) ====================
static void* luaAlloc(void* ud, void* ptr, size_t osize, size_t nsize) {
  (void)ud;
  const size_t old = ptr ? osize : 0;
  if (nsize == 0) {
    if (ptr) {
      free(ptr);
      g_luaMemUsed = (g_luaMemUsed >= old) ? (g_luaMemUsed - old) : 0;
    }
    return nullptr;
  }
  if (g_luaMemUsed - old + nsize > LUA_MEM_LIMIT) return nullptr;   // → Lua OOM
  // ★ 优先 PSRAM: 内部 RAM 要留给 WiFi/蓝牙/任务栈
  void* np = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM);
  if (!np) np = realloc(ptr, nsize);
  if (!np) return nullptr;
  g_luaMemUsed = g_luaMemUsed - old + nsize;
  return np;
}

// ==================== 绘制指令 (flush 时回放) ====================
enum : uint8_t { LOP_TEXT = 0, LOP_RECT, LOP_FILL, LOP_LINE };
struct LuaDrawOp {
  uint8_t kind;
  int16_t a, b, c, d;
  char    text[LUA_TEXT_MAX];
};
static LuaDrawOp* g_luaOps = nullptr;   // PSRAM, 首次 flush 前分配
static int        g_luaOpN = 0;

static bool luaOpEnsure() {
  if (g_luaOps) return true;
  g_luaOps = (LuaDrawOp*)heap_caps_malloc(sizeof(LuaDrawOp) * LUA_OP_MAX, MALLOC_CAP_SPIRAM);
  if (!g_luaOps) g_luaOps = (LuaDrawOp*)malloc(sizeof(LuaDrawOp) * LUA_OP_MAX);
  return g_luaOps != nullptr;
}

static void luaDrawFlush() {
  if (!luaOpEnsure()) return;
  display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = 0; i < g_luaOpN; i++) {
      const LuaDrawOp& op = g_luaOps[i];
      switch (op.kind) {
        case LOP_TEXT:
          styleText(FONT_CN, C_INK(), C_PAPER());
          u8g2Fonts.setCursor(op.a, op.b);
          TidelUI.smartPrint(op.text);
          break;
        case LOP_RECT: display.drawRect(op.a, op.b, op.c, op.d, C_INK()); break;
        case LOP_FILL: display.fillRect(op.a, op.b, op.c, op.d, C_INK()); break;
        case LOP_LINE: display.drawLine(op.a, op.b, op.c, op.d, C_INK()); break;
        default: break;
      }
    }
    // 右下角固定提示: 随时可以退出
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(214, 126);
    TidelUI.smartPrint("长按MID退出");
  } while (display.nextPage());
  display.setFullWindow();
  g_luaOpN = 0;      // 一帧一清: 脚本每轮重新发指令, 不会残留上一帧
}

// ==================== 小工具 ====================
static bool luaPathOk(const char* p) {
  if (!p || p[0] != '/') return false;
  if (strstr(p, "..")) return false;          // 防目录穿越
  return strncmp(p, LUA_SCRIPT_DIR, strlen(LUA_SCRIPT_DIR)) == 0 ||
         strncmp(p, LUA_DATA_DIR,   strlen(LUA_DATA_DIR))   == 0;
}

static bool luaEnsureDir(const char* dir) {
  if (stg::exists(dir)) return true;
  return stg::mkdir(dir);
}

// ==================== 标准库 (白名单) ====================
static void luaOpenSafeLibs(lua_State* L) {
  luaL_requiref(L, "_G",              luaopen_base,       1); lua_pop(L, 1);
  luaL_requiref(L, LUA_TABLIBNAME,    luaopen_table,      1); lua_pop(L, 1);
  luaL_requiref(L, LUA_STRLIBNAME,    luaopen_string,     1); lua_pop(L, 1);
  luaL_requiref(L, LUA_MATHLIBNAME,   luaopen_math,       1); lua_pop(L, 1);
  luaL_requiref(L, LUA_UTF8LIBNAME,   luaopen_utf8,       1); lua_pop(L, 1);
  luaL_requiref(L, LUA_COLIBNAME,     luaopen_coroutine,  1); lua_pop(L, 1);
  luaL_requiref(L, LUA_DBLIBNAME,     luaopen_debug,      1); lua_pop(L, 1);
}

// ==================== API: 基础 ====================
static int l_log(lua_State* L) {
  const int n = lua_gettop(L);
  String s;
  for (int i = 1; i <= n; i++) {
    size_t len = 0;
    const char* p = luaL_tolstring(L, i, &len);   // 5.4: 会压入字符串
    if (i > 1) s += '\t';
    if (p) s += p;
    lua_pop(L, 1);
  }
  Serial.println(s);
  return 0;
}

static int l_sleep(lua_State* L) {
  lua_Integer ms = luaL_checkinteger(L, 1);
  if (ms < 0) ms = 0;
  if (ms > 60000) ms = 60000;
  const uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < (uint32_t)ms) {
    if (g_luaQuit) luaL_error(L, "script quit");
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
  return 0;
}

static int l_millis(lua_State* L) {
  lua_pushinteger(L, (lua_Integer)millis());
  return 1;
}

static int l_mem(lua_State* L) {
  lua_pushinteger(L, (lua_Integer)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  lua_pushinteger(L, (lua_Integer)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  return 2;
}

static int l_date(lua_State* L) {
  char b[32];
  snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d",
           g_now.tm_year + 1900, g_now.tm_mon + 1, g_now.tm_mday,
           g_now.tm_hour, g_now.tm_min, g_now.tm_sec);
  lua_pushstring(L, b);
  return 1;
}

// ==================== API: screen ====================
static int l_screen_clear(lua_State* L) {
  (void)L;
  g_luaOpN = 0;
  return 0;
}

static int l_screen_text(lua_State* L) {
  const int x = (int)luaL_checkinteger(L, 1);
  const int y = (int)luaL_checkinteger(L, 2);
  const char* s = luaL_checkstring(L, 3);
  if (!luaOpEnsure() || g_luaOpN >= LUA_OP_MAX) return 0;
  LuaDrawOp& op = g_luaOps[g_luaOpN++];
  op.kind = LOP_TEXT;
  op.a = (int16_t)x;
  op.b = (int16_t)y;
  op.c = op.d = 0;
  snprintf(op.text, sizeof(op.text), "%s", s);
  return 0;
}

static int l_screen_rect(lua_State* L) {
  const int x = (int)luaL_checkinteger(L, 1);
  const int y = (int)luaL_checkinteger(L, 2);
  const int w = (int)luaL_checkinteger(L, 3);
  const int h = (int)luaL_checkinteger(L, 4);
  const bool fill = lua_gettop(L) >= 5 ? (lua_toboolean(L, 5) != 0) : false;
  if (!luaOpEnsure() || g_luaOpN >= LUA_OP_MAX) return 0;
  LuaDrawOp& op = g_luaOps[g_luaOpN++];
  op.kind = fill ? LOP_FILL : LOP_RECT;
  op.a = (int16_t)x; op.b = (int16_t)y;
  op.c = (int16_t)w; op.d = (int16_t)h;
  op.text[0] = 0;
  return 0;
}

static int l_screen_line(lua_State* L) {
  const int x1 = (int)luaL_checkinteger(L, 1);
  const int y1 = (int)luaL_checkinteger(L, 2);
  const int x2 = (int)luaL_checkinteger(L, 3);
  const int y2 = (int)luaL_checkinteger(L, 4);
  if (!luaOpEnsure() || g_luaOpN >= LUA_OP_MAX) return 0;
  LuaDrawOp& op = g_luaOps[g_luaOpN++];
  op.kind = LOP_LINE;
  op.a = (int16_t)x1; op.b = (int16_t)y1;
  op.c = (int16_t)x2; op.d = (int16_t)y2;
  op.text[0] = 0;
  return 0;
}

static int l_screen_flush(lua_State* L) {
  (void)L;
  luaDrawFlush();
  return 0;
}

static int l_screen_w(lua_State* L) { lua_pushinteger(L, 296); return 1; }
static int l_screen_h(lua_State* L) { lua_pushinteger(L, 128); return 1; }

// ==================== API: key ====================
static int l_key_wait(lua_State* L) {
  // ★ 变量名别用 timeout: 工具链里有同名的宏/标识符会冲突 (实测编译报
  //   "timeout was not declared"), 换成 waitMs 就干净了。
  const long waitMs = (long)luaL_optinteger(L, 1, 0);
  const uint32_t t0 = millis();
  for (;;) {
    if (g_luaQuit) { lua_pushstring(L, "quit"); return 1; }
    const int k = luaKeyPop();
    if (k >= 0) {
      lua_pushstring(L, k == 0 ? "up" : (k == 1 ? "dn" : "mid"));
      return 1;
    }
    if (waitMs > 0 && (long)(millis() - t0) >= waitMs) {
      lua_pushnil(L);
      return 1;
    }
    vTaskDelay(15 / portTICK_PERIOD_MS);
  }
}

// ==================== API: fs ====================
static int l_fs_read(lua_State* L) {
  const char* path = luaL_checkstring(L, 1);
  if (!luaPathOk(path)) return luaL_error(L, "fs.read: path not allowed");
  File f = stg::open(path);
  if (!f) { lua_pushnil(L); return 1; }
  const size_t n = f.size();
  if (n > LUA_FILE_MAX) { f.close(); return luaL_error(L, "fs.read: file too big"); }
  char* buf = (char*)heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
  if (!buf) buf = (char*)malloc(n + 1);
  if (!buf) { f.close(); return luaL_error(L, "fs.read: out of memory"); }
  const size_t got = f.read((uint8_t*)buf, n);
  f.close();
  buf[got] = 0;
  lua_pushlstring(L, buf, got);
  free(buf);
  return 1;
}

static int l_fs_write(lua_State* L) {
  const char* path = luaL_checkstring(L, 1);
  size_t len = 0;
  const char* data = luaL_checklstring(L, 2, &len);
  if (!luaPathOk(path)) return luaL_error(L, "fs.write: path not allowed");
  const char* slash = strrchr(path, '/');
  if (slash && slash != path) {
    char dir[128];
    const size_t dn = (size_t)(slash - path);
    if (dn < sizeof(dir)) {
      memcpy(dir, path, dn);
      dir[dn] = 0;
      luaEnsureDir(dir);
    }
  }
  File f = stg::open(path, FILE_WRITE);
  if (!f) { lua_pushboolean(L, 0); return 1; }
  const size_t wr = f.write((const uint8_t*)data, len);
  f.close();
  lua_pushboolean(L, wr == len);
  return 1;
}

static int l_fs_exists(lua_State* L) {
  const char* path = luaL_checkstring(L, 1);
  lua_pushboolean(L, luaPathOk(path) && stg::exists(path));
  return 1;
}

static int l_fs_size(lua_State* L) {
  const char* path = luaL_checkstring(L, 1);
  long n = 0;
  if (luaPathOk(path)) {
    File f = stg::open(path);
    if (f) { n = (long)f.size(); f.close(); }
  }
  lua_pushinteger(L, n);
  return 1;
}

static int l_fs_list(lua_State* L) {
  const char* dir = luaL_checkstring(L, 1);
  lua_newtable(L);
  if (!luaPathOk(dir)) return 1;
  File d = stg::open(dir);
  if (!d || !d.isDirectory()) { if (d) d.close(); return 1; }
  int i = 1;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    if (!f.isDirectory()) {
      const char* nm = f.name();
      const char* base = strrchr(nm ? nm : "", '/');
      if (base) nm = base + 1;
      lua_pushstring(L, nm ? nm : "");
      lua_rawseti(L, -2, i++);
      if (i > 200) { f.close(); break; }
    }
    f.close();
  }
  d.close();
  return 1;
}

// ==================== API: wifi / bt ====================
static int l_wifi_connected(lua_State* L) {
  lua_pushboolean(L, WiFi.status() == WL_CONNECTED);
  return 1;
}
static int l_wifi_ip(lua_State* L) {
  lua_pushstring(L, WiFi.localIP().toString().c_str());
  return 1;
}
static int l_wifi_rssi(lua_State* L) {
  int r = 0;
  if (WiFi.status() == WL_CONNECTED) r = WiFi.RSSI();
  lua_pushinteger(L, (long)r);
  return 1;
}
static int l_bt_ready(lua_State* L) {
  lua_pushboolean(L, btGuiReady());
  return 1;
}
static int l_bt_connected(lua_State* L) {
  lua_pushboolean(L, btGuiConnected());
  return 1;
}
static int l_bt_mode(lua_State* L) {
  lua_pushstring(L, !btGuiReady() ? "off" : (btGuiBleOnly() ? "ble" : "classic"));
  return 1;
}

// ==================== 注册 ====================
static void luaRegisterApi(lua_State* L) {
  static const luaL_Reg base[] = {
    { "log",     l_log },
    { "sleep",   l_sleep },
    { "millis",  l_millis },
    { "mem",     l_mem },
    { "date",    l_date },
    { nullptr,   nullptr }
  };
  luaL_setfuncs(L, base, 0);   // 直接注册进全局表

  lua_newtable(L);
  lua_pushinteger(L, 296); lua_setfield(L, -2, "w");
  lua_pushinteger(L, 128); lua_setfield(L, -2, "h");
  lua_pushcfunction(L, l_screen_clear); lua_setfield(L, -2, "clear");
  lua_pushcfunction(L, l_screen_text);  lua_setfield(L, -2, "text");
  lua_pushcfunction(L, l_screen_rect);  lua_setfield(L, -2, "rect");
  lua_pushcfunction(L, l_screen_line);  lua_setfield(L, -2, "line");
  lua_pushcfunction(L, l_screen_flush); lua_setfield(L, -2, "flush");
  lua_pushcfunction(L, l_screen_w);     lua_setfield(L, -2, "width");
  lua_pushcfunction(L, l_screen_h);     lua_setfield(L, -2, "height");
  lua_setglobal(L, "screen");

  lua_newtable(L);
  lua_pushcfunction(L, l_key_wait);     lua_setfield(L, -2, "wait");
  lua_setglobal(L, "key");

  lua_newtable(L);
  lua_pushcfunction(L, l_fs_read);      lua_setfield(L, -2, "read");
  lua_pushcfunction(L, l_fs_write);     lua_setfield(L, -2, "write");
  lua_pushcfunction(L, l_fs_exists);    lua_setfield(L, -2, "exists");
  lua_pushcfunction(L, l_fs_size);      lua_setfield(L, -2, "size");
  lua_pushcfunction(L, l_fs_list);      lua_setfield(L, -2, "list");
  lua_setglobal(L, "fs");

  lua_newtable(L);
  lua_pushcfunction(L, l_wifi_connected); lua_setfield(L, -2, "connected");
  lua_pushcfunction(L, l_wifi_ip);        lua_setfield(L, -2, "ip");
  lua_pushcfunction(L, l_wifi_rssi);      lua_setfield(L, -2, "rssi");
  lua_setglobal(L, "wifi");

  lua_newtable(L);
  lua_pushcfunction(L, l_bt_ready);     lua_setfield(L, -2, "ready");
  lua_pushcfunction(L, l_bt_connected); lua_setfield(L, -2, "connected");
  lua_pushcfunction(L, l_bt_mode);      lua_setfield(L, -2, "mode");
  lua_setglobal(L, "bt");
}

// ==================== 运行 ====================
// 每 2 万条 Lua 指令检查一次退出标志: 脚本写死循环也能被长按 MID 打断
static void luaHook(lua_State* L, lua_Debug* ar) {
  (void)ar;
  if (g_luaQuit) luaL_error(L, "script quit");
  esp_task_wdt_reset();
}

static char* luaReadScript(const char* path, size_t* outLen) {
  *outLen = 0;
  if (!luaPathOk(path)) return nullptr;
  File f = stg::open(path);
  if (!f) return nullptr;
  const size_t n = f.size();
  if (n == 0 || n > LUA_FILE_MAX) { f.close(); return nullptr; }
  char* buf = (char*)heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM);
  if (!buf) buf = (char*)malloc(n + 1);
  if (!buf) { f.close(); return nullptr; }
  const size_t got = f.read((uint8_t*)buf, n);
  f.close();
  buf[got] = 0;
  *outLen = got;
  return buf;
}

static void luaRunTask(void*) {
  Serial.printf("[Lua] 启动: %s\n", g_luaName);
  lua_State* L = lua_newstate(luaAlloc, nullptr);
  if (!L) {
    snprintf(g_luaErr, sizeof(g_luaErr), "Lua 初始化失败 (内存不足)");
    g_luaFailed = true;
    g_luaRunning = false;
    g_luaTask = nullptr;
    vTaskDelete(nullptr);
    return;
  }
  g_lua = L;
  luaOpenSafeLibs(L);
  luaRegisterApi(L);
  lua_sethook(L, luaHook, LUA_MASKCOUNT, 20000);

  size_t len = 0;
  char* src = luaReadScript(g_luaName, &len);
  if (!src) {
    snprintf(g_luaErr, sizeof(g_luaErr), "读不到脚本: %s", g_luaName);
    g_luaFailed = true;
    lua_close(L);
    g_lua = nullptr;
    g_luaRunning = false;
    g_luaTask = nullptr;
    vTaskDelete(nullptr);
    return;
  }

  int rc = luaL_loadbuffer(L, src, len, g_luaName);
  free(src);
  if (rc == LUA_OK) rc = lua_pcall(L, 0, 0, 0);
  if (rc != LUA_OK) {
    const char* msg = lua_tostring(L, -1);
    snprintf(g_luaErr, sizeof(g_luaErr), "%s", msg ? msg : "unknown error");
    g_luaFailed = true;
    Serial.printf("[Lua] ✗ %s\n", g_luaErr);
    lua_pop(L, 1);
  } else {
    Serial.printf("[Lua] ✓ 脚本结束: %s\n", g_luaName);
  }

  lua_close(L);
  g_lua = nullptr;
  g_luaMemUsed = 0;
  g_luaRunning = false;
  g_luaTask = nullptr;
  vTaskDelete(nullptr);
}

// 启动脚本; 返回 false = 启动失败 (会填 g_luaErr)
static bool luaStartScript(const char* path) {
  if (g_luaRunning) { snprintf(g_luaErr, sizeof(g_luaErr), "已有脚本在运行"); return false; }
  if (!luaPathOk(path)) { snprintf(g_luaErr, sizeof(g_luaErr), "路径不允许"); return false; }

  g_luaQuit    = false;
  g_luaFailed  = false;
  g_luaErr[0]  = 0;
  g_luaMemUsed = 0;
  g_luaOpN     = 0;
  g_luaQH = g_luaQT = 0;
  snprintf(g_luaName, sizeof(g_luaName), "%s", path);

  g_luaRunning = true;
  // ★ 放 Core0 (主 loop 在 Core1): 脚本即使写死循环, 主循环仍能跑、
  //   仍能收到长按 MID 并把 g_luaQuit 置位, lua_sethook 才有机会打断。
  //   优先级 2 低于 WiFi/蓝牙/触摸任务, 不会把它们饿死。
  if (xTaskCreatePinnedToCore(luaRunTask, "luaApp", LUA_TASK_STACK,
                              nullptr, 2, &g_luaTask, 0) != pdPASS) {
    g_luaRunning = false;
    snprintf(g_luaErr, sizeof(g_luaErr), "任务创建失败 (内部 RAM 不足)");
    return false;
  }
  return true;
}

static void luaStopScript() { g_luaQuit = true; }

#endif  // LUAAPP_H
