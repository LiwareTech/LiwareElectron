// ============================================================
// LiwareElectron Gen1 Standard — 蓝牙核心 (BtCore)
// ------------------------------------------------------------
// 从 modules/BTremote/main.cpp **整段提取**的蓝牙栈, 包含:
//   蓝牙初始化 / 经典蓝牙 inquiry + BLE 扫描轮转 / 设备表(按地址+链路去重)
//   A2DP Source + AVRCP Target / GATTC + esp_hidh / 连接与断开 / SDP 探测
// 保留原文件的串口打印 (便于诊断), 但**不含**其串口 CLI 与 setup/loop。
//
// ★ 原文件顶部那个覆盖 Arduino weak btInUse() 的强符号也一并带过来了,
//   没有它 esp_bt_controller_init() 会永远返回 0x103 (详见原文件注释)。
//
// GUI 侧要用的入口见文件末尾「GUI 接口」一节。
// ============================================================


// ★ include guard: main.cpp 与 BtGui.h 都会包含本文件, 少了它所有符号会重复定义
#ifndef BTCORE_H
#define BTCORE_H

#include <Arduino.h>            // setup()/loop()/Serial

#include <esp_bt.h>
#include <esp_bt_main.h>
#include <esp_bt_device.h>
#include <esp_gap_bt_api.h>     // 经典蓝牙: inquiry / 配对
#include <esp_gap_ble_api.h>    // BLE: 扫描
#include <esp_gattc_api.h>      // BLE: GATT 客户端
#include <esp_a2dp_api.h>       // 经典蓝牙: A2DP Source (建立链路)
#include <esp_avrc_api.h>       // 经典蓝牙: AVRCP Target (抓按键)
#include <esp_hidh.h>           // BLE: HID Host (订阅 HID INPUT 报告)
#include <esp_hidh_bluedroid.h> // BLE: esp_hidh_dev_open()
#include <esp_hidh_gattc.h>     // BLE: esp_hidh_gattc_event_handler()
#include <esp_heap_caps.h>
#include <Preferences.h>        // ★ 记住上次连上的音频设备 (耳机断连后不广播, 只能主动回连)

#include <ctype.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

// ============================================================
// ★★★ 必须放在这里: 覆盖 Arduino 核心的 weak btInUse()  ★★★
// ------------------------------------------------------------
// 现象: esp_bt_controller_init() 无论如何都返回 ESP_ERR_INVALID_STATE (0x103)。
//
// 根因 (对固件反汇编逐条确认):
//   1) Arduino 核心里有**两个** weak 定义:
//        cores/esp32/esp32-hal-bt.c:20    bool btInUse(){ return true;  }
//        cores/esp32/esp32-hal-misc.c:215 bool btInUse(){ return false; }
//      链接器实际选中的是**返回 false** 的那个 (实测:
//        401b00e8 <btInUse>: movi.n a2, 0 ; retw.n)
//   2) initArduino() 在 setup() **之前**执行:
//        if (!btInUse()) esp_bt_controller_mem_release(ESP_BT_MODE_BTDM);
//   3) 于是 BT 控制器内存被**永久释放**, 之后 esp_bt_controller_init()
//      直接 return 0x103。
//
// 解决: 在 sketch 里提供一个**强符号** btInUse()。
//       注意必须是 C 链接 (核心是 .c 编译的, 符号名不加修饰)。
// ============================================================
extern "C" bool btInUse() { return true; }

// ============================================================
// 1. 配置常量
// ============================================================
#define BT_LOCAL_NAME   "Liware-PageTurner-Test"

#define MAX_DEV         32        // 设备列表上限 (经典 + BLE 合并计数)

// ---- 扫描轮转 (经典蓝牙与 BLE 抢射频, 必须交替) ----
#define CLS_INQ_LEN     8         // 经典 inquiry 长度 (1.28s 单位 → 10.24s)
#define CLS_SCAN_MS     8000      // 经典蓝牙扫描窗口 (ms)
#define BLE_SCAN_MS     4000      // BLE 扫描窗口 (ms)
#define LIST_PRINT_MS   10000UL   // 列表周期刷新 (需求: 类似旧固件的 10s)
#define LIST_DIRTY_MS   600UL     // 发现新设备后延迟重印列表 (避免打字被打断)

// ---- 连接超时 ----
#define HID_OPEN_TIMEOUT_MS  15000UL   // BLE 连上后等 HID 服务打开的上限

#define KEYQ_LEN        16

// ============================================================
// 2. 状态
// ============================================================
enum BtState : uint8_t { BT_OFF = 0, BT_SCANNING, BT_CONNECTING, BT_CONNECTED };
enum Radio   : uint8_t { RADIO_CLASSIC = 0, RADIO_BLE };

struct BtDev {
  uint8_t  addr[6];
  uint8_t  addrType;      // BLE 地址类型 (经典蓝牙忽略)
  char     name[64];
  int8_t   rssi;
  bool     hasName;
  Radio    radio;
};
static BtDev g_devs[MAX_DEV];
static int   g_devCount = 0;

// ★ 连接成功 → 置位, 由主循环把"上次连上的设备"落盘 (回连用)。
//   定义提前放在这里: 连接事件回调 (文件后部之前的几处) 就要置位它。
static volatile bool g_peerSavePending = false;

static volatile BtState g_btState = BT_OFF;
static volatile Radio   g_connRadio = RADIO_CLASSIC;

// ★★ 2026-10-21 共存: 经典与 BLE 的连接状态**分开记** ★★
//   背景: BTDM 控制器本来就允许"耳机(A2DP) + 翻页器(BLE)"同时连接, 但旧代码
//   只有一个 g_btState: BLE 连上会置 CONNECTED, 经典回连就以为"已经连了"而不试;
//   反之亦然。拆成两个独立标志后, 两类链路互不阻塞。
//     g_clsConn       经典 A2DP 已连接 (音频)
//     g_bleConn       BLE raw 通道已订阅完成 (翻页器)
//     g_bleConnecting BLE 正在连接 (不占用 g_btState, 经典连接时也能并发)
static volatile bool g_clsConn       = false;
static volatile bool g_bleConn       = false;
static volatile bool g_bleConnecting = false;
// ★★ 2026-11-02 新增: BLE 底层链路"未收尾"标志 ★★
//   g_bleConnecting / g_bleLinkUp 是**软件层**的连接意图, 回连 20s 超时会把它们
//   清掉; 但控制器里的 LE create-connection / GATTC 链路并不因此消失。
//   g_bleOpenPending = esp_ble_gattc_open() 已发出、CONNECT/DISCONNECT 事件还没回来。
//   拆栈 (bluedroid/controller deinit) 前必须把它和 g_connId 一起看:
//   底层还挂着链路就 deinit → BTC 访问已释放的链路 → Core0 LoadProhibited (0x6c)。
static volatile bool g_bleOpenPending = false;
// ★ 2026-11-03: "内部堆不足 → 拒绝连接" 标志。
//   BtCore 里不碰 GUI, 由 main.cpp 的蓝牙页检测它并弹窗提示用户。
static volatile bool g_btMemBlocked = false;
// ★ 2026-11-03: 拆栈前的收尾钩子 (main.cpp 注入: 停 SPP/GAIA)。
//   SPP 是跑在 Bluedroid 之上的 profile, 自己有 SDP 记录 + RFCOMM 通道;
//   直接 bluedroid_deinit 而不先 esp_spp_deinit, 内部结构会残留在
//   被释放的内存上 —— 和 "拆栈时 BLE 链路未收尾" 是同一类风险。
static void (*g_btPreDownHook)() = nullptr;
static void btSetPreDownHook(void (*fn)()) { g_btPreDownHook = fn; }
// ★ 2026-10-22: 区分"用户主动断开"和"对端断开" —— 对端断开要立刻自动回连,
//   否则翻页器省电断链后只能等下次开机或手动进蓝牙页才恢复。
static volatile bool g_disconnectByUser = false;
static void btReconnectOnPeerDisconnect();   // 定义见回连区 (需要访问 g_reconn*)

// ★ 挂起的"升级双模"请求 (2026-10-21 按需求):
//   BLE 正在连接时**不硬拆栈**, 先把请求挂起; 等本轮尝试出结果 (成功/失败)
//   后, 在下一次回连尝试开始**之前**由主循环执行拆栈 → 重建双模 → 进经典页。
static volatile bool g_pendingUpgrade = false;
// 双模页回连时优先经典音频 (用户从音乐引导进来 = 最想要音频)
static bool g_reconnPreferBt = false;
static uint8_t g_peerAddr[6] = { 0 };
static uint8_t g_clsAddr[6]  = { 0 };   // ★ 经典链路自己的地址 (g_peerAddr 会被 BLE 连接覆盖)
static uint8_t g_peerAddrType = 0;
static char    g_peerName[64] = "";
// ★ BLE 自动回连成功钩子 (main.cpp 注入: 显示"连接成功"弹窗)
static void (*g_bleConnHook)(const char* name) = nullptr;
static void bleSetConnHook(void (*fn)(const char*)) { g_bleConnHook = fn; }
// ★ 经典蓝牙连上钩子 (main.cpp 注入: 设备名含 MOONDROP → 自动启动 SPP)
static void (*g_clsConnHook)(const char* name) = nullptr;
static void btSetClsConnHook(void (*fn)(const char*)) { g_clsConnHook = fn; }
// ★★ 自动回连"彻底失败"钩子 (2026-10-28) ★★
//   在 btReconnectTick() 判定"每台设备都试满 4 次、本轮再无可试设备"时调用一次。
//   main.cpp 注入 (AutoBLEMode): 翻页器发起的音频模式 → 退回主界面并关BT开BLE。
//   ★ 只置标志, 真正动作留给主循环 (这里是蓝牙状态机内部, 不要重入 GUI)。
static void (*g_reconnDeadHook)() = nullptr;
static void btSetReconnDeadHook(void (*fn)()) { g_reconnDeadHook = fn; }

static bool     g_btReady = false;
static bool     g_bleScanning = false;      // BLE 扫描进行中
// ★ 控制器是否只开了 CLASSIC_BT (没有 BLE 协议栈) —— scanTick 据此跳过 BLE 扫描
static bool     g_ctrlClassicOnly = false;
static bool     g_discActive = false;       // 经典 inquiry 进行中
static unsigned long g_clsAt = 0;           // 经典窗口起点
static unsigned long g_bleAt = 0;           // BLE 窗口起点
static volatile unsigned long g_connAt = 0; // 连接建立时刻 (超时用)
static volatile bool g_connDone = false;    // 本次连接是否已成功建立

// GATTC
static const esp_gatt_if_t GATT_IF_NONE = (esp_gatt_if_t)0xFF;
static esp_gatt_if_t g_gattcIf = GATT_IF_NONE;

// 按键事件 (BT 回调 → loop): 文本在回调里拼好, 由 loop 统一打印
struct KeyEv {
  char text[64];
};
static QueueHandle_t g_keyQ = nullptr;

// ============================================================
// ★ 翻页器按键事件 (摇杆遥控器 → 主循环 UI) —— 2026-10-20 新增
// ------------------------------------------------------------
// 来源: BLE raw 通知里的 7 字节摇杆报告 (见 gattcCb 的 NOTIFY 分支,
//       这套检测逻辑照搬 modules/BTremote)。
// 键位: 上/下/中/左/右。左/右 = LE / RI, 按需求**只做检测 + 标志位**,
//       暂不产生 UI 动作。
//
// ★ 短按/长按判定 (按需求):
//     1s 内同一键连续两次  → 一次长按
//     1s 内只有一次        → 一次短按
//   判定放在 ptKeyTick() 里 (主循环调用); 蓝牙回调线程只调 ptKeySignal()
//   记账, 绝不在协议栈上下文里做 GUI 动作。
// ============================================================
enum PtKey : uint8_t { PT_NONE = 0, PT_UP, PT_DN, PT_MI, PT_LE, PT_RI };

#define PT_DOUBLE_MS 1000UL        // 双击判定时间窗 (需求: 1s)
#define PT_KEY_QN    8

struct PtKeyEv { uint8_t key; uint8_t isLong; };
static volatile PtKeyEv g_ptQ[PT_KEY_QN];
static volatile uint8_t g_ptQH = 0, g_ptQT = 0;

static volatile uint8_t  g_ptPendKey = PT_NONE;   // 待判定的单击
static volatile uint32_t g_ptPendAt  = 0;
// ★ LE / RI 预留标志: 按下置位、松开复位 (UI 暂不消费, 后续功能直接用)
static volatile bool g_ptLeDown = false;
static volatile bool g_ptRiDown = false;
// ★ 2026-10-22: 拍照键 = 立刻休眠。协议栈回调里只能置标志, 真正休眠在主循环。
static volatile bool g_ptShotPending = false;

static void ptPush(uint8_t k, bool lng) {
  const uint8_t n = (uint8_t)((g_ptQH + 1) % PT_KEY_QN);
  if (n == g_ptQT) return;                          // 队满: 丢新 (极端情况)
  g_ptQ[g_ptQH].key    = k;
  g_ptQ[g_ptQH].isLong = lng ? 1 : 0;
  g_ptQH = n;
}

static bool ptPop(uint8_t& k, bool& lng) {          // 只在主循环调用
  if (g_ptQT == g_ptQH) return false;
  k   = g_ptQ[g_ptQT].key;
  lng = g_ptQ[g_ptQT].isLong != 0;
  g_ptQT = (uint8_t)((g_ptQT + 1) % PT_KEY_QN);
  return true;
}

// 蓝牙回调线程调用: 收到一次"按下"沿
static void ptKeySignal(uint8_t k) {
  if (k == PT_NONE) return;
  if (k == PT_LE) { g_ptLeDown = true; return; }    // 预留: 只置标志, 不处理
  if (k == PT_RI) { g_ptRiDown = true; return; }    // 预留: 只置标志, 不处理

  const uint32_t now = millis();
  if (g_ptPendKey == k && (uint32_t)(now - g_ptPendAt) <= PT_DOUBLE_MS) {
    g_ptPendKey = PT_NONE;                          // 1s 内第二次 → 一次长按
    ptPush(k, true);
    return;
  }
  if (g_ptPendKey != PT_NONE) ptPush(g_ptPendKey, false);   // 换了键: 上一个算短按
  g_ptPendKey = k;
  g_ptPendAt  = now;
}

// 松开沿: 复位 LE/RI 标志 (上/下/中不依赖松开事件)
static void ptKeyReleaseAll() {
  g_ptLeDown = false;
  g_ptRiDown = false;
}

// 主循环调用: 单击后 1s 内没有第二次 → 判定为一次短按
static void ptKeyTick() {
  if (g_ptPendKey == PT_NONE) return;
  if ((uint32_t)(millis() - g_ptPendAt) <= PT_DOUBLE_MS) return;
  const uint8_t k = g_ptPendKey;
  g_ptPendKey = PT_NONE;
  ptPush(k, false);
}

static inline bool ptLeDown() { return g_ptLeDown; }
static inline bool ptRiDown() { return g_ptRiDown; }
// ★ esp_hidh 是否已初始化 —— 它的 gattc 事件处理器内部要用自己的队列,
//   未初始化就转发会 xQueueGenericSend(NULL) 直接断言重启 (真机踩过)。
static volatile bool  g_hidhReady = false;

// ============================================================
// ★ BLE HID Host (esp_hidh) 开关 —— 默认**关闭**
// ------------------------------------------------------------
// 音乐固件只用**经典蓝牙 A2DP** 推流, 不需要 esp_hidh。而 esp_hidh 在这块板上
// 实测有两个坑:
//   1) 它注册 GATTC 客户端时的回调进来时, 自身队列还没建好
//      → xQueueSend(NULL) 断言重启 (已用 g_hidhReady 挡住);
//   2) 初始化本身会**长时间不返回** —— 真机卡在 esp_hidh_init() 里,
//      导致 btInit() 出不来、蓝牙页永远画不出来。
// ★ 2026-10-20 起翻页器**不需要**它: 摇杆翻页器的报告映射解析本来就会失败,
//   改走 GATT 原始订阅 (g_rawMode, 见 btBleTick / gattcCb), 因此保持 0 即可。
// ============================================================
#ifndef BT_ENABLE_HIDH
#define BT_ENABLE_HIDH 0
#endif

// 统计
static volatile uint32_t g_reports = 0;      // 收到的原始报告总数
static volatile uint32_t g_keyHits = 0;      // 识别出键位的次数
static volatile uint32_t g_btnCount = 0;     // 按键 (按下) 次数

// 列表重印
static volatile bool g_listDirty = false;
static unsigned long g_listDirtyAt = 0;
static unsigned long g_lastListPrint = 0;

// 去重: 同一次按键的重复报告不重复打印
static uint8_t g_prevKey = 0;
static int     g_timeoutWarned = 0;

// BLE: 物理链路建立后, 需要在**主循环**(Core1)里调 esp_hidh_dev_open() 把设备
// 交给 HID Host 去查找服务+订阅报告。不能在 BT 回调里调: 那个函数内部会
// 阻塞等 GATTC 回调的信号量, 在 BTC 任务里阻塞会把整个蓝牙栈卡住。
static volatile bool g_bleLinkUp = false;    // 物理链路已建立
static volatile int  g_hidOpenTries = 0;     // 已尝试 open 的次数
static volatile bool g_bleWantConnect = false;   // 待发起的 BLE 连接
static volatile bool g_scanStopWait = false;     // 已请求停扫描, 等 STOP 完成事件
static volatile bool g_onClassic = false;        // 本次连接是经典蓝牙还是 BLE
static volatile bool g_bonded = false;           // 本次链路配对是否成功
static volatile int  g_cacheCleaned = 0;
static esp_hidh_dev_t* g_hidDev = nullptr;       // 已打开的 HID 设备句柄
static unsigned long g_linkUpAt = 0;             // 链路建立时刻 (配对超时兜底)

// ---- 兜底方案: 绕开 HID 解析, 自己订阅所有能通知的特征 ----
// 背景: 本板实测 esp_hidh 解析对端报告映射时崩在
//   "hid_report_map malloc failed" → 报告映射为空 → 不订阅任何报告 → 按键无输出。
// 于是直接在 GATT 层订阅: 凡是带 NOTIFY/INDICATE 的特征, 全写 CCCD=0x0001,
// 收到什么就原样打印 —— 对"看翻页器按键是什么"这个需求已经足够。
static volatile bool g_rawMode = false;
static volatile bool g_rawAwaitSearch = false;
static uint16_t g_connId = 0xFFFF;
static uint16_t g_rawSubCount = 0;
static uint32_t g_rawHandleMask[8] = { 0 };      // 已订阅句柄去重 (256*8 位)

// ---- 订阅失败重试: 0xC=INSUF_KEY_SIZE 这类失败等配对真正把密钥协商到位后可重试 ----
#define RAW_RETRY_MAX 4
struct RawRetry { uint16_t cccd; uint16_t charHandle; uint8_t kind; uint8_t n; };
static RawRetry g_rawRetry[8];
static int g_rawRetryN = 0;
static unsigned long g_rawRetryAt = 0;

static void rawRetryAdd(uint16_t cccd, uint16_t ch, uint8_t kind) {
  if (g_rawRetryN < (int)(sizeof(g_rawRetry) / sizeof(g_rawRetry[0]))) {
    g_rawRetry[g_rawRetryN].cccd = cccd;
    g_rawRetry[g_rawRetryN].charHandle = ch;
    g_rawRetry[g_rawRetryN].kind = kind;
    g_rawRetry[g_rawRetryN].n = 0;
    g_rawRetryN++;
  }
}

static void rawRetryTick() {
  if (!g_rawRetryN || g_connId == 0xFFFF) return;
  if ((long)(millis() - g_rawRetryAt) < 400) return;
  g_rawRetryAt = millis();
  for (int i = 0; i < g_rawRetryN; i++) {
    RawRetry* r = &g_rawRetry[i];
    if (r->n >= RAW_RETRY_MAX) { Serial.printf("[RAW] 放弃订阅 handle=0x%04X (已重试 %u 次)\n", r->charHandle, r->n); continue; }
    uint8_t v[2] = { r->kind, 0x00 };
    esp_err_t e = esp_ble_gattc_write_char_descr(
        g_gattcIf, g_connId, r->cccd, sizeof(v), v,
        ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NO_MITM);
    r->n++;
    if (e != ESP_OK) {
      Serial.printf("[RAW] 重试[%u] 订阅 handle=0x%04X: 请求失败 %s\n",
                    (unsigned)r->n, r->charHandle, esp_err_to_name(e));
    } else {
      Serial.printf("[RAW] 重试[%u] 订阅 handle=0x%04X: 已发出, 等结果…\n",
                    (unsigned)r->n, r->charHandle);
    }
  }
}

static void printDeviceList();
static int  devFindOrAdd(const uint8_t* bda, Radio r, uint8_t addrType,
                         int8_t rssi, const uint8_t* eir, int eirLen);
static void devSetName(const uint8_t* bda, Radio r, const char* name);
static void devSetRssi(const uint8_t* bda, Radio r, int8_t rssi);

// ============================================================
// 3. 小工具
// ============================================================
static void fmtMac(const uint8_t* a, char* out, size_t n) {
  snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X",
           a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void hexStr(const uint8_t* d, uint16_t len, char* out, size_t n) {
  size_t o = 0;
  if (!n) return;
  for (uint16_t i = 0; i < len; i++) {
    if (o + 4 >= n) break;
    o += (size_t)snprintf(out + o, n - o, "%s%02X", i ? " " : "", d[i]);
  }
  out[o] = 0;
}

static bool addrEq(const uint8_t* a, const uint8_t* b) { return !memcmp(a, b, 6); }

// EIR / AD 结构里取完整或短名字 (经典蓝牙和 BLE 的编码方式一样)
static bool eirName(const uint8_t* eir, int eirLen, char* out, size_t n) {
  if (!eir || eirLen <= 0) return false;
  int i = 0;
  while (i < eirLen) {
    uint8_t len = eir[i];
    if (len == 0) break;
    if (i + 1 + len > eirLen) break;
    uint8_t type = eir[i + 1];
    if (type == ESP_BLE_AD_TYPE_NAME_CMPL || type == ESP_BLE_AD_TYPE_NAME_SHORT ||
        type == ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME || type == ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME) {
      int sl = len - 1;
      if (sl > (int)n - 1) sl = (int)n - 1;
      memcpy(out, eir + i + 2, sl);
      out[sl] = 0;
      return sl > 0;
    }
    i += len + 1;
  }
  return false;
}

static const char* radioName(Radio r) { return r == RADIO_BLE ? "BLE " : "经典"; }
static const char* stateName(BtState s) {
  switch (s) {
    case BT_CONNECTED:  return "已连接";
    case BT_CONNECTING: return "连接中";
    case BT_SCANNING:   return "扫描中";
    default:            return "未启动";
  }
}

// 把一行输出塞进队列 (BT 回调线程调用) —— 连接后的"输出"统一由 loop 打印
static void postKey(const char* text) {
  if (!g_keyQ) { Serial.println(text); return; }
  KeyEv ev;
  snprintf(ev.text, sizeof(ev.text), "%s\n", text);
  if (xQueueSend(g_keyQ, &ev, 0) != pdTRUE) Serial.println(text);   // 队列满则直接打
}

// ============================================================
// 3b. 设备表 (经典蓝牙 / BLE 共用, 按 [地址+链路] 去重)
// ============================================================
static int devFindOrAdd(const uint8_t* bda, Radio r, uint8_t addrType,
                        int8_t rssi, const uint8_t* eir, int eirLen) {
  for (int i = 0; i < g_devCount; i++)
    if (g_devs[i].radio == r && addrEq(g_devs[i].addr, bda)) return i;

  // ---- 先解析新设备的名字: 它决定这个新设备"值不值得"占一个位置 ----
  char newName[64] = { 0 };
  const bool newHasName = (eir && eirLen > 0) && eirName(eir, eirLen, newName, sizeof(newName));

  if (g_devCount >= MAX_DEV) {
    // ★ 表满 → 淘汰"无名 + 同类型里信号最弱"的那一个 (别让一堆匿名设备把表塞死:
    //   满了以后如果只丢弃新设备, 用户真正想连的目标就永远进不来)。
    int victim = -1;
    for (int i = 0; i < g_devCount; i++) {
      const BtDev& c = g_devs[i];
      if (c.hasName || c.radio != r) continue;                     // 有名字的不动; 只在同类型里挑
      if (victim < 0 || c.rssi < g_devs[victim].rssi) victim = i;   // 挑信号最弱的
    }
    if (victim < 0) return -1;                                      // 表里全是有名字的 → 丢弃新设备
    if (!newHasName && g_devs[victim].rssi >= rssi) return -1;      // 新的还不如旧的 → 丢弃
    const int8_t victimRssi = g_devs[victim].rssi;
    g_devs[victim] = g_devs[g_devCount - 1];                        // 用表尾填坑 (显示按 RSSI 排序)
    g_devCount--;
    Serial.printf("[扫描] 表满 → 淘汰无名弱信号设备 (rssi %d) 给新设备让位\n", (int)victimRssi);
  }

  BtDev& d = g_devs[g_devCount];
  memset(&d, 0, sizeof(d));
  memcpy(d.addr, bda, 6);
  d.radio = r;
  d.addrType = addrType;
  d.rssi = rssi;
  if (newHasName) {
    snprintf(d.name, sizeof(d.name), "%s", newName);
    d.hasName = true;
  }

  if (g_devCount == 0)
    Serial.println("\n[扫描] 发现第一批设备:");   // GUI 固件不用"输入序号"那套 CLI 用语
  g_listDirty = true;
  g_listDirtyAt = millis();
  return g_devCount++;
}

// ★ 2026-10-22: 把"已连接设备"放进设备表 ——
//   扫描不到已连接的耳机 (连上后它不再广播), 列表里就永远看不到它,
//   用户以为"没显示已连接设备"。连接成功时主动加一行 (已存在则更新名字)。
static void devEnsureConnected(const uint8_t* bda, Radio r, uint8_t addrType, const char* name) {
  if (!bda) return;
  for (int i = 0; i < g_devCount; i++) {
    if (g_devs[i].radio == r && addrEq(g_devs[i].addr, bda)) {
      if (name && name[0] && !g_devs[i].hasName) {
        snprintf(g_devs[i].name, sizeof(g_devs[i].name), "%s", name);
        g_devs[i].hasName = true;
      }
      g_listDirty = true;
      g_listDirtyAt = millis();
      return;
    }
  }
  if (g_devCount >= MAX_DEV) return;
  BtDev& d = g_devs[g_devCount];
  memset(&d, 0, sizeof(d));
  memcpy(d.addr, bda, 6);
  d.radio    = r;
  d.addrType = addrType;
  d.rssi     = -60;
  if (name && name[0]) {
    snprintf(d.name, sizeof(d.name), "%s", name);
    d.hasName = true;
  }
  g_devCount++;
  g_listDirty = true;
  g_listDirtyAt = millis();
  Serial.printf("[BT页] 已连接设备加入列表: %s\n", (name && name[0]) ? name : "(无名)");
}

// ★ 清空设备表 —— 每次进蓝牙页都调: 重新扫, 免得被上次的残留(和一堆过期条目)塞满
static void btDevClear() {
  if (g_devCount == 0) return;
  Serial.printf("[扫描] 清空设备表 (%d → 0), 重新扫描\n", g_devCount);
  g_devCount = 0;
  g_listDirty = true;
  g_listDirtyAt = millis();
}

static void devSetName(const uint8_t* bda, Radio r, const char* name) {
  if (!name || !*name) return;
  for (int i = 0; i < g_devCount; i++) {
    if (g_devs[i].radio == r && addrEq(g_devs[i].addr, bda)) {
      if (!g_devs[i].hasName) {
        snprintf(g_devs[i].name, sizeof(g_devs[i].name), "%s", name);
        g_devs[i].hasName = true;
        g_listDirty = true;
        g_listDirtyAt = millis();
      }
      return;
    }
  }
}

static void devSetRssi(const uint8_t* bda, Radio r, int8_t rssi) {
  for (int i = 0; i < g_devCount; i++) {
    if (g_devs[i].radio == r && addrEq(g_devs[i].addr, bda)) {
      g_devs[i].rssi = rssi;
      return;
    }
  }
}

// ============================================================
// 4. 按键映射表
// ------------------------------------------------------------
// 拿不到键位命名时, 只打印原始输出 —— 对着原始数据自己往里加一行即可。
// ============================================================
// ============================================================
// 4b. 经典蓝牙 SDP: 服务名 + 设备类型 (查清对端到底声明了什么)
// ------------------------------------------------------------
// 为什么需要它: 本框架预编译的 Bluedroid **没有**经典 HID Host
//   (sdkconfig: CONFIG_BT_HID_ENABLED is not set, libbt.a 里 17 个
//    HID 目标文件都是无符号空壳), 所以本机无法当经典 HID 主机。
//   SDP 探测能直接告诉我们对端声明了 HID(0x1124)/A2DP Sink(0x110B)/
//   AVRCP(0x110E) 中的哪些, 从而确定该走哪条链路。
// ============================================================
static const char* sdpUuidName(uint16_t u) {
  switch (u) {
    case 0x1124: return "HID (经典 HID 设备)";
    case 0x110B: return "AudioSink (A2DP 接收端)";
    case 0x110E: return "AVRCP Target";
    case 0x110C: return "AVRCP Controller";
    case 0x110A: return "AudioSource";
    case 0x1108: return "Headset (HSP)";
    case 0x111E: return "Handsfree (HFP)";
    case 0x111F: return "Handsfree AG";
    case 0x1101: return "SerialPort (SPP)";
    case 0x112F: return "Phonebook (PBAP)";
    case 0x1105: return "OBEX ObjectPush";
    case 0x1106: return "OBEX FileTransfer";
    case 0x1112: return "Headset AG";
    case 0x1200: return "PnP Information";
    case 0x1800: return "BLE: Generic Access";
    case 0x1801: return "BLE: Generic Attribute";
    case 0x180A: return "BLE: Device Information";
    case 0x1812: return "BLE: HID over GATT";
    default:     return nullptr;
  }
}

// 设备主类型 (来自 Class of Device)
static const char* codName(uint32_t cod) {
  const uint32_t major = (cod >> 8) & 0x1F;
  switch (major) {
    case 0: return "杂项";
    case 1: return "电脑";
    case 2: return "手机";
    case 3: return "网络设备";
    case 4: return "音视频 (耳机/音箱)";
    case 5: return "外设 (键鼠/翻页器)";
    case 6: return "影像";
    case 7: return "可穿戴";
    case 8: return "玩具";
    case 9: return "健康";
    default: return "未知";
  }
}

static const char* probeStateText(uint8_t s) {
  switch (s) {
    case 1: return "查询中";
    case 2: return "已完成";
    case 3: return "失败";
    default: return "未查询";
  }
}
static volatile uint8_t g_probeState = 0;
static char g_probeName[64] = "";
static void printProbeResult();

// ---- 经典蓝牙 AVRCP passthrough 键码 (esp_avrc_pt_cmd_t) ----
static const char* avrcKeyName(uint8_t c) {
  switch (c) {
    case ESP_AVRC_PT_CMD_SELECT:      return "选择";
    case ESP_AVRC_PT_CMD_UP:          return "上键";
    case ESP_AVRC_PT_CMD_DOWN:        return "下键";
    case ESP_AVRC_PT_CMD_LEFT:        return "左键";
    case ESP_AVRC_PT_CMD_RIGHT:       return "右键";
    case ESP_AVRC_PT_CMD_RIGHT_UP:    return "右上";
    case ESP_AVRC_PT_CMD_RIGHT_DOWN:  return "右下";
    case ESP_AVRC_PT_CMD_LEFT_UP:     return "左上";
    case ESP_AVRC_PT_CMD_LEFT_DOWN:   return "左下";
    case ESP_AVRC_PT_CMD_ROOT_MENU:   return "主菜单";
    case ESP_AVRC_PT_CMD_SETUP_MENU:  return "设置菜单";
    case ESP_AVRC_PT_CMD_CONT_MENU:   return "内容菜单";
    case ESP_AVRC_PT_CMD_FAV_MENU:    return "收藏菜单";
    case ESP_AVRC_PT_CMD_EXIT:        return "退出";
    case ESP_AVRC_PT_CMD_0:           return "数字0";
    case ESP_AVRC_PT_CMD_1:           return "数字1";
    case ESP_AVRC_PT_CMD_2:           return "数字2";
    case ESP_AVRC_PT_CMD_3:           return "数字3";
    case ESP_AVRC_PT_CMD_4:           return "数字4";
    case ESP_AVRC_PT_CMD_5:           return "数字5";
    case ESP_AVRC_PT_CMD_6:           return "数字6";
    case ESP_AVRC_PT_CMD_7:           return "数字7";
    case ESP_AVRC_PT_CMD_8:           return "数字8";
    case ESP_AVRC_PT_CMD_9:           return "数字9";
    case ESP_AVRC_PT_CMD_DOT:         return "小数点";
    case ESP_AVRC_PT_CMD_ENTER:       return "中键/确定";
    case ESP_AVRC_PT_CMD_CLEAR:       return "清除";
    case ESP_AVRC_PT_CMD_CHAN_UP:     return "频道+";
    case ESP_AVRC_PT_CMD_CHAN_DOWN:   return "频道-";
    case ESP_AVRC_PT_CMD_PREV_CHAN:   return "上一频道";
    case ESP_AVRC_PT_CMD_SOUND_SEL:   return "音效选择";
    case ESP_AVRC_PT_CMD_INPUT_SEL:   return "输入选择";
    case ESP_AVRC_PT_CMD_DISP_INFO:   return "显示信息";
    case ESP_AVRC_PT_CMD_HELP:        return "帮助";
    case ESP_AVRC_PT_CMD_PAGE_UP:     return "上翻页";
    case ESP_AVRC_PT_CMD_PAGE_DOWN:   return "下翻页";
    case ESP_AVRC_PT_CMD_POWER:       return "电源";
    case ESP_AVRC_PT_CMD_VOL_UP:      return "音量+";
    case ESP_AVRC_PT_CMD_VOL_DOWN:    return "音量-";
    case ESP_AVRC_PT_CMD_MUTE:        return "静音";
    case ESP_AVRC_PT_CMD_PLAY:        return "播放";
    case ESP_AVRC_PT_CMD_STOP:        return "停止";
    case ESP_AVRC_PT_CMD_PAUSE:       return "暂停";
    case ESP_AVRC_PT_CMD_RECORD:      return "录制";
    case ESP_AVRC_PT_CMD_REWIND:      return "快退";
    case ESP_AVRC_PT_CMD_FAST_FORWARD:return "快进";
    case ESP_AVRC_PT_CMD_EJECT:       return "弹出";
    case ESP_AVRC_PT_CMD_FORWARD:     return "下一曲/后翻";
    case ESP_AVRC_PT_CMD_BACKWARD:    return "上一曲/前翻";
    case ESP_AVRC_PT_CMD_ANGLE:       return "角度";
    case ESP_AVRC_PT_CMD_SUBPICT:     return "字幕";
    default:                          return nullptr;
  }
}

// ---- BLE HID 键盘页 (Usage Page 0x07) ----
static const char* hidKeyboardName(uint8_t u) {
  switch (u) {
    case 0x28: return "中键/确定";   // Enter
    case 0x29: return "退出";        // Esc
    case 0x2A: return "退格";        // Backspace
    case 0x2B: return "Tab";
    case 0x2C: return "空格";        // Space
    case 0x4B: return "上翻页";      // Page Up
    case 0x4E: return "下翻页";      // Page Down
    case 0x4F: return "右键";        // Right Arrow
    case 0x50: return "左键";        // Left Arrow
    case 0x51: return "下键";        // Down Arrow
    case 0x52: return "上键";        // Up Arrow
    case 0x58: return "中键/确定";   // Keypad Enter
    default:   return nullptr;
  }
}

// ---- BLE HID 消费者页 (Usage Page 0x0C) ----
static const char* hidConsumerName(uint16_t u) {
  switch (u) {
    case 0x30: return "电源";
    case 0x40: return "菜单";
    case 0x41: return "中键/确定";   // Menu Pick
    case 0x42: return "上键";        // Menu Up
    case 0x43: return "下键";        // Menu Down
    case 0x44: return "左键";        // Menu Left
    case 0x45: return "右键";        // Menu Right
    case 0x48: return "上一频道";
    case 0x49: return "下一频道";
    case 0x60: return "上键";        // 0x0060
    case 0x61: return "下键";        // 0x0061
    case 0x6F: return "亮度+";
    case 0x70: return "亮度-";
    case 0xB0: return "播放";        // Play
    case 0xB1: return "暂停";        // Pause
    case 0xB2: return "录制";        // Record
    case 0xB3: return "快进";        // Fast Forward
    case 0xB4: return "快退";        // Rewind
    case 0xB5: return "下一曲";      // Scan Next Track
    case 0xB6: return "上一曲";      // Scan Previous Track
    case 0xB7: return "停止";        // Stop
    case 0xCD: return "播放/暂停";   // Play/Pause
    case 0xE2: return "静音";        // Mute
    case 0xE9: return "音量+";       // Volume Increment
    case 0xEA: return "音量-";       // Volume Decrement
    default:   return nullptr;
  }
}

// ============================================================
// 5. 按键打印 (统一出口)
// ------------------------------------------------------------
// 需求原文: "只要连接后有输出, 就打印到串口, 如果匹配到合适的键值,
//            就在输出后面加上 " - 【键位】""
// 所以: 识别不出键位 → 只打印原始输出; 识别得出 → 原始输出 + " - 键位"。
// ============================================================
static void printKeyLine(const char* prefix, const char* raw, const char* key, bool pressed) {
  char line[128];
  if (key && *key)
    snprintf(line, sizeof(line), "%s%s  -  %s%s", prefix, raw, key, pressed ? "  (按下)" : "");
  else
    snprintf(line, sizeof(line), "%s%s", prefix, raw);
  postKey(line);
}

// ============================================================
// 6. AVRCP Target (经典蓝牙按键) —— BT 回调线程
// ============================================================
// ★★ 耳机 / 线控按键 → 本机动作 ★★
//   耳机上的 播放 · 暂停 · 上一曲 · 下一曲 · 音量± 都通过 AVRCP passthrough 上报。
//   回调里**只记命令**(极短), 真正的动作 (切歌 / 调音量 / 暂停) 交给主循环
//   btAvrcTick() 执行 —— 在蓝牙回调上下文里做 GUI/音频操作会重入。
enum AvrcCmd : uint8_t { AVC_NONE = 0, AVC_PLAY, AVC_PAUSE, AVC_STOP, AVC_NEXT, AVC_PREV };

static bool             g_avrcTgUp = false;         // AVRCP 通道是否已建立

// ============================================================
// ★★ AVRCP 传输控制命令队列 (2026-10-13 修复"对端控制不能用") ★★
// ------------------------------------------------------------
//       g_avrcCmd = AVC_PAUSE;
//   而消费者在**主循环**里 —— 主循环经常被整屏刷新占住 1.2~3.4s (灰度刷新 3~6s),
//   这段时间耳机连按几下, 后到的命令会把先到的**直接覆盖掉**:
//   实测感受就是"耳机上的暂停/上一曲/下一曲按了没反应"(其实只丢剩最后一次),
//   而且按 PAUSE 之后又被随后的 NEXT 覆盖, 用户就以为对端控制完全失效。
//   现在改成 8 深的 SPSC 环形队列: 生产者 = BTC 回调线程, 消费者 = 主循环,
//   两个下标各自单写者, 8 位对齐读写原子 → 无锁且不丢命令。
// ============================================================
#define AVRC_CMD_QN 8
static volatile uint8_t g_avrcQ [AVRC_CMD_QN] = { 0 };
static volatile uint8_t g_avrcQH = 0;               // 生产者写指针
static volatile uint8_t g_avrcQT = 0;               // 消费者读指针

static void avrcCmdPush(uint8_t c) {                // 只在 BTC 回调线程调用
  if (c == AVC_NONE) return;
  const uint8_t h = g_avrcQH;
  const uint8_t n = (uint8_t)((h + 1) % AVRC_CMD_QN);
  if (n == g_avrcQT) return;                        // 队满: 丢这一条 (极端情况)
  g_avrcQ[h] = c;
  g_avrcQH   = n;
}

static uint8_t avrcCmdPop() {                       // 只在主循环调用
  if (g_avrcQT == g_avrcQH) return AVC_NONE;
  const uint8_t c = g_avrcQ[g_avrcQT];
  g_avrcQT = (uint8_t)((g_avrcQT + 1) % AVRC_CMD_QN);
  return c;
}

// ★ 本机当前真实的播放状态 (STOPPED / PLAYING / PAUSED), 由 main.cpp 实现。
//   用于回复对端的 RegisterNotification —— 见下面 REGISTER_NOTIFICATION_EVT。
static uint8_t avrcLocalPlaybackStatus();
// ★ 前向声明: 定义在下面 avrcTgSetup() 之前, 但 TG 连接事件回调要先用到它。
static void avrcTgApplyAllowed();
static volatile int8_t  g_avrcVol  = 0;             // 音量键累计 (±1/次, 上限 ±10)
static volatile bool    g_avrcAbsVolPending = false;
static volatile uint8_t g_avrcAbsVol = 0;           // 0..127 (部分 TWS 只发绝对音量)
static volatile bool    g_avrcCtUp = false;         // CT 通道已建立 (音量同步需要)
static uint8_t          g_avrcTl   = 0;             // AVRCP transaction label (0..15 循环)

// 把"播放状态 / 曲目变化"通知回耳机 (耳机端的播放图标、曲目名才不会乱)
static void avrcSendPlayStatus(uint8_t playback) {
  if (!g_avrcTgUp) return;
  esp_avrc_rn_param_t rn;
  memset(&rn, 0, sizeof(rn));
  rn.playback = (esp_avrc_playback_stat_t)playback;
  esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_PLAY_STATUS_CHANGE, ESP_AVRC_RN_RSP_CHANGED, &rn);
}

static void avrcSendTrackChange() {
  if (!g_avrcTgUp) return;
  esp_avrc_rn_param_t rn;
  memset(&rn, 0, sizeof(rn));
  esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_TRACK_CHANGE, ESP_AVRC_RN_RSP_CHANGED, &rn);
}

static void avrcTgCb(esp_avrc_tg_cb_event_t event, esp_avrc_tg_cb_param_t* param) {
  switch (event) {
    case ESP_AVRC_TG_CONNECTION_STATE_EVT:
      g_avrcTgUp = param->conn_stat.connected;
      Serial.printf("[AVRCP] TG 连接: %s\n", g_avrcTgUp ? "已建立" : "已断开");
      // ★★ 2026-10-14 修复"耳机端暂停/切歌按了没反应" ★★
      //   每次 TG 通道建立后重新下发一次 passthrough 白名单。耳机是在**连接之后**
      //   才做能力协商 (GetCapabilities) 的, 把白名单压在这里下发最贴近协商时刻,
      //   同时也覆盖"重连后协议栈内部状态被重置"的情况。失败不影响主流程
      //   (avrcTgSetup() 启动时已设过一次), 但串口会看到原因。
      if (g_avrcTgUp) avrcTgApplyAllowed();
      break;

    case ESP_AVRC_TG_PASSTHROUGH_CMD_EVT: {
      uint8_t code  = param->psth_cmd.key_code;
      bool    press = (param->psth_cmd.key_state == ESP_AVRC_PT_CMD_STATE_PRESSED);
      const char* name = avrcKeyName(code);

      g_reports++;
      if (name) g_keyHits++;
      if (name && press && code != g_prevKey) g_btnCount++;
      g_prevKey = press ? code : 0;

      char raw[24];
      snprintf(raw, sizeof(raw), "%02X %02X", code, param->psth_cmd.key_state);
      printKeyLine("[AVRCP] ", raw, name, press);

      // ★ 只记命令, 动作由主循环执行 (见 main.cpp 的 btAvrcTick)
      //   ★★ 2026-10-13: 改用队列推送 —— 单槽位会被后续按键覆盖 (丢命令)。
      if (press) {
        switch (code) {
          case ESP_AVRC_PT_CMD_PLAY:         avrcCmdPush(AVC_PLAY);  break;
          case ESP_AVRC_PT_CMD_PAUSE:        avrcCmdPush(AVC_PAUSE); break;
          case ESP_AVRC_PT_CMD_STOP:         avrcCmdPush(AVC_STOP);  break;
          case ESP_AVRC_PT_CMD_FORWARD:
          case ESP_AVRC_PT_CMD_FAST_FORWARD: avrcCmdPush(AVC_NEXT);  break;
          case ESP_AVRC_PT_CMD_BACKWARD:
          case ESP_AVRC_PT_CMD_REWIND:       avrcCmdPush(AVC_PREV);  break;
          case ESP_AVRC_PT_CMD_VOL_UP:       if (g_avrcVol <  10) g_avrcVol++; break;
          case ESP_AVRC_PT_CMD_VOL_DOWN:     if (g_avrcVol > -10) g_avrcVol--; break;
          case ESP_AVRC_PT_CMD_MUTE:         avrcCmdPush(AVC_PAUSE); break;  // 静音键按暂停处理
          default: break;
        }
      }
      break;
    }

    case ESP_AVRC_TG_REMOTE_FEATURES_EVT:
      Serial.printf("[AVRCP] 对端特性: feat=0x%X ct_flag=0x%X\n",
                    (unsigned)param->rmt_feats.feat_mask,
                    (unsigned)param->rmt_feats.ct_feat_flag);
      break;

    case ESP_AVRC_TG_SET_ABSOLUTE_VOLUME_CMD_EVT:
      // ★ 很多 TWS 耳机只发"绝对音量"(0..127) 而不发 VOL_UP/VOL_DOWN ——
      //   不处理的话, 在耳机上滑音量条本机毫无反应。
      g_avrcAbsVol        = param->set_abs_vol.volume;
      g_avrcAbsVolPending = true;
      break;

    case ESP_AVRC_TG_REGISTER_NOTIFICATION_EVT: {
      // 耳机订阅通知 → 先回 INTERIM ("已受理"), 之后有变化再发 CHANGED
      const uint8_t eid = param->reg_ntf.event_id;
      esp_avrc_rn_param_t rn;
      memset(&rn, 0, sizeof(rn));
      if (eid == ESP_AVRC_RN_PLAY_STATUS_CHANGE) {
        // ★★ 2026-10-13 修复"对端暂停键不管用" ★★
        //   这里原来**硬编码 STOPPED**: 耳机/手机订阅播放状态时被告知"播放器已停止",
        //   于是对端认为无歌可暂停 (有些设备把暂停键变成"播放"语义, 有些干脆把
        //   暂停键灰掉), 表现就是"对端控制不能用"。必须回**真实的**播放状态。
        rn.playback = (esp_avrc_playback_stat_t)avrcLocalPlaybackStatus();
        esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_PLAY_STATUS_CHANGE, ESP_AVRC_RN_RSP_INTERIM, &rn);
      } else if (eid == ESP_AVRC_RN_TRACK_CHANGE) {
        esp_avrc_tg_send_rn_rsp(ESP_AVRC_RN_TRACK_CHANGE, ESP_AVRC_RN_RSP_INTERIM, &rn);
      }
      break;
    }

    default:
      break;
  }
}

// AVRCP **CT** (Controller) 回调 —— 只用来观察"控制通道"是否建立。
//   ★ 按键本身是 **TG** 侧收的 (见 avrcTgCb), 但 CT 也必须 init **并注册回调**:
//     旧的初始化只调了 esp_avrc_ct_init() 而没注册回调, 与可用的测试模块
//     (modules/BTAudio/main.cpp) 不一致 —— 那边耳机按键正常, 主固件全无响应。
static void avrcCtCb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t* param) {
  if (event == ESP_AVRC_CT_CONNECTION_STATE_EVT) {
    g_avrcCtUp = param->conn_stat.connected;
    Serial.printf("[AVRCP] CT 通道: %s\n", g_avrcCtUp ? "已连接" : "已断开");
  }
}

// ★ 2026-10-23: 把本机音量同步到耳机端 (AVRCP 1.4 Absolute Volume)。
//   设备端调音量 → 通过 CT 发送 SetAbsoluteVolume, 耳机自己的音量条/提示音也跟着动。
//   返回 false = 未连接 / 对端不支持绝对音量 (老的 AVRCP 1.3 耳机常见)。
static bool btSetAbsVolume(uint8_t vol127) {
  if (vol127 > 127) vol127 = 127;
  if (!g_clsConn) return false;
  const uint8_t tl = g_avrcTl;
  g_avrcTl = (uint8_t)((g_avrcTl + 1) & 0x0F);
  esp_err_t e = esp_avrc_ct_send_set_absolute_volume_cmd(tl, vol127);
  if (e == ESP_OK) {
    Serial.printf("[AVRCP] 音量同步到耳机: %u/127\n", (unsigned)vol127);
    return true;
  }
  Serial.printf("[AVRCP] 音量同步失败: %s\n", esp_err_to_name(e));
  return false;
}

// ============================================================
// ★★ passthrough 命令白名单 (2026-10-14 修复 "耳机端暂停/切歌不能用") ★★
// ------------------------------------------------------------
// 现象 (串口实录):
//     [AVRCP] 放行全部按键: ESP_ERR_NOT_SUPPORTED
//     之后耳机上按暂停/上一曲/下一曲, 串口**一条 [AVRCP] 键位行都没有** ——
//     命令根本没进到 avrcTgCb() 的 PASSTHROUGH_CMD_EVT。
//
// 根因: 旧实现是
//     esp_avrc_psth_bit_mask_t psth;
//     memset(&psth, 0xFF, sizeof(psth));      // ← 整个位图全部置 1
//     esp_avrc_tg_set_psth_cmd_filter(...);
//   而 AVRCP 的 passthrough 键码是**稀疏**定义的 (0x41 音量+ … 0x4C 上一曲,
//   0x50 角度, 0x51 字幕), 0x00~0x40 / 0x47 / 0x4D~0x4F / 0x52~0xFF 全是未分配
//   或保留码。按 esp_avrc_api.h 的契约, cmd_set 里只要包含**一个**不受支持的
//   命令, 整个调用就返回 ESP_ERR_NOT_SUPPORTED (协议栈侧由
//   bta_avrc_co.c 的 bta_avrc_co_cmd_allowed 逐位校验)。
//   → 白名单始终为空 → 耳机能力协商时问不到 PLAY/PAUSE/FORWARD/BACKWARD,
//     很多 TWS 干脆不发这些按键; 即使发了也被协议栈挡下。
//   对照: modules/BTAudio/main.cpp (注释里那个"耳机按键正常"的测试模块) 用的是
//         memset(0) + 逐个 SET 有效键码 —— 同一套 API, 只是位图不同。
//
// 所以: 必须先清零, 再显式列出规范内键码; 并**检查返回值** (旧代码没有检查,
//       失败是静默的, 这正是它能带着这个 bug 跑这么久的原因)。
// ============================================================
static esp_avrc_psth_bit_mask_t g_avrcPsthMask;     // 已构造的白名单 (连接时重发用)

static void avrcTgApplyAllowed() {
  const esp_err_t e =
      esp_avrc_tg_set_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD, &g_avrcPsthMask);
  if (e == ESP_OK)
    Serial.println("[AVRCP] ✅ 按键白名单已下发 (播放/暂停/停止/上下曲/快进快退/音量)");
  else
    Serial.printf("[AVRCP] ⚠ 按键白名单下发失败: %s (0x%X)\n", esp_err_to_name(e), (int)e);
}

static void avrcTgSetup() {
  // ---- 1) passthrough 白名单: 清零 + 逐个 SET 有效键码 ----
  memset(&g_avrcPsthMask, 0, sizeof(g_avrcPsthMask));
  const esp_avrc_pt_cmd_t keys[] = {
    ESP_AVRC_PT_CMD_PLAY,         // 0x44 播放
    ESP_AVRC_PT_CMD_STOP,         // 0x45 停止
    ESP_AVRC_PT_CMD_PAUSE,        // 0x46 暂停
    ESP_AVRC_PT_CMD_FORWARD,      // 0x4B 下一曲
    ESP_AVRC_PT_CMD_BACKWARD,     // 0x4C 上一曲
    ESP_AVRC_PT_CMD_FAST_FORWARD, // 0x49 快进 (部分耳机用它当"下一曲")
    ESP_AVRC_PT_CMD_REWIND,       // 0x48 快退 (部分耳机用它当"上一曲")
    ESP_AVRC_PT_CMD_VOL_UP,       // 0x41 音量+
    ESP_AVRC_PT_CMD_VOL_DOWN,     // 0x42 音量-
    ESP_AVRC_PT_CMD_MUTE,         // 0x43 静音 (本机按暂停处理)
  };
  for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
    esp_avrc_psth_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &g_avrcPsthMask, keys[i]);
  avrcTgApplyAllowed();

  // ---- 2) 通知事件能力: 没有这一步, 耳机端不会订阅, 播放图标/曲目名也就不会更新 ----
  esp_avrc_rn_evt_cap_mask_t allowed, want;
  memset(&allowed, 0, sizeof(allowed));
  memset(&want, 0, sizeof(want));
  if (esp_avrc_tg_get_rn_evt_cap(ESP_AVRC_RN_CAP_ALLOWED_EVT, &allowed) == ESP_OK) {
    const esp_avrc_rn_event_ids_t ids[] = {
      ESP_AVRC_RN_PLAY_STATUS_CHANGE, ESP_AVRC_RN_TRACK_CHANGE
    };
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
      if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &allowed, ids[i]))
        esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_SET, &want, ids[i]);
      else
        Serial.printf("[AVRCP] 本机 TG 不支持通知事件 0x%02X (已跳过)\n", (unsigned)ids[i]);
    }
    esp_err_t se = esp_avrc_tg_set_rn_evt_cap(&want);
    Serial.printf("[AVRCP] 通知事件能力: %s\n", se == ESP_OK ? "OK" : esp_err_to_name(se));
  } else {
    Serial.println("[AVRCP] 读取通知事件能力失败 (跳过)");
  }
}

// ============================================================
// 7. BLE HID Host 回调 (BLE 按键) —— 事件线程
// ============================================================
static void hidhCb(void* handler_args, esp_event_base_t base, int32_t id, void* event_data) {
  esp_hidh_event_t event = (esp_hidh_event_t)id;
  esp_hidh_event_data_t* p = (esp_hidh_event_data_t*)event_data;

  switch (event) {
    case ESP_HIDH_OPEN_EVENT:
      if (p->open.status == ESP_OK && p->open.dev) {
        const uint8_t* bda = esp_hidh_dev_bda_get(p->open.dev);
        char mac[20] = "--";
        if (bda) fmtMac(bda, mac, sizeof(mac));
        esp_hid_usage_t usage = esp_hidh_dev_usage_get(p->open.dev);
        const char* dn = esp_hidh_dev_name_get(p->open.dev);
        Serial.printf("\n[HID] 设备打开: %s (%s) | 厂商 %s | 用法 %s\n",
                      (dn && *dn) ? dn : "(无名)",
                      mac,
                      esp_hidh_dev_manufacturer_get(p->open.dev),
                      esp_hid_usage_str(usage));

        // 用法是 GENERIC / 名字也读不到 → 报告映射没解析成功 (实测报
        // "hid_report_map malloc failed"), 这种情况下 HID Host 不会订阅任何
        // 报告, 按键必然没输出。此时改走原始订阅兜底。
        if (usage == ESP_HID_USAGE_GENERIC || !dn || !*dn) {
          Serial.println("[HID] ⚠ 报告映射未解析成功 (用法 GENERIC), 改走原始订阅兜底");
          g_rawMode = true;
          g_rawAwaitSearch = true;
          esp_ble_gattc_search_service(g_gattcIf, g_connId, nullptr);
        } else {
          Serial.println("[HID] 输入报告订阅完成, 现在按翻页器按键即可看到输出");
          g_btState = BT_CONNECTED;
          g_connDone = true;
          g_peerSavePending = true;      // ★ 连上了 → 记住它, 以后可以主动回连
        }
        g_hidDev = p->open.dev;
      } else {
        Serial.printf("\n[HID] ❌ 打开失败 (0x%X): 该设备可能不是标准 BLE HID 翻页器\n",
                      (unsigned)p->open.status);
        Serial.println("       0x91=GATT_ERROR 多为对端服务表异常/配对未完成; 本固件会自动清缓存重试一次");
      }
      break;

    case ESP_HIDH_INPUT_EVENT: {
      g_reports++;
      char raw[3 * 64 + 4];
      hexStr(p->input.data, p->input.length, raw, sizeof(raw));

      const char* name = nullptr;
      uint16_t hitCode = 0;          // 命中的键码 (键盘页=usage, 消费者页=16位用法)
      if (p->input.usage == ESP_HID_USAGE_KEYBOARD) {
        // 键盘报告: [修饰键][保留][键码...]
        for (uint16_t i = 2; i < p->input.length; i++) {
          uint8_t c = p->input.data[i];
          if (c == 0 || (c >= 0xE0 && c <= 0xE7)) continue;   // 修饰键单独占位, 跳过
          const char* n = hidKeyboardName(c);
          if (n) { name = n; hitCode = c; break; }
        }
      } else {
        // 消费者报告: 16 位小端用法
        uint16_t u = 0;
        if (p->input.length >= 2)
          u = (uint16_t)p->input.data[0] | ((uint16_t)p->input.data[1] << 8);
        else if (p->input.length == 1)
          u = p->input.data[0];
        if (u) { name = hidConsumerName(u); hitCode = u; }
      }

      // 判定是"按下"还是"松开": 报告全 0 = 松开; 用来给统计去重, 不影响打印
      bool anyByte = false;
      for (uint16_t i = 0; i < p->input.length; i++)
        if (p->input.data[i]) { anyByte = true; break; }
      bool pressed = (name != nullptr) && anyByte;

      if (pressed) {
        g_keyHits++;
        if ((uint8_t)hitCode != g_prevKey) g_btnCount++;   // 同一次按住只算一次
        g_prevKey = (uint8_t)hitCode;
      } else {
        g_prevKey = 0;
      }

      char line[160];
      snprintf(line, sizeof(line), "id=%u: %s", (unsigned)p->input.report_id, raw);
      printKeyLine("[HID] ", line, name, pressed);
      break;
    }

    case ESP_HIDH_CLOSE_EVENT:
      Serial.println("\n[HID] 设备已关闭");
      esp_hidh_dev_free(p->close.dev);
      g_hidDev = nullptr;
      g_btState = BT_SCANNING;
      g_connDone = false;
      g_bleLinkUp = false;
      g_hidOpenTries = 0;
      g_peerAddr[0] = 0;
      break;

    case ESP_HIDH_BATTERY_EVENT:
      Serial.printf("[HID] 电量 %u%%\n", (unsigned)p->battery.level);
      break;

    default:
      break;
  }
}

// ============================================================
// 8. BLE GAP 扫描
// ============================================================
static esp_ble_scan_params_t g_bleScanParams = {
  BLE_SCAN_TYPE_ACTIVE,
  BLE_ADDR_TYPE_PUBLIC,
  BLE_SCAN_FILTER_ALLOW_ALL,
  0x0050,   // interval 50ms
  0x0030,   // window   30ms
  BLE_SCAN_DUPLICATE_DISABLE,
};

// ★ 扫描退避时刻 (同步失败与**异步失败**共用):
//   双模下经典 inquiry 与 BLE 扫描会互相顶掉 —— esp_ble_gap_start_scanning() 同步返回 OK,
//   但随后 SCAN_START_COMPLETE 回调报 status=1。旧代码只对"同步失败"退避, 异步失败没退避,
//   于是 scanTick 每轮都再试 → 串口刷屏 (实测连着几十条 "[BLE] 启动扫描失败: 1")。
static unsigned long g_bleScanNextTryAt = 0;
// ★ 连续启动失败计数: 栈被释放后 esp_ble_gap_start_scanning() 会一直返回
//   ESP_ERR_INVALID_STATE, 旧代码每 5s 重试一次 → 串口无限刷屏。
static uint8_t g_bleScanFailN = 0;

// EIR / AD 里取完整或短名字
static void bleGapCb(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* param) {
  switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
      if (param->scan_param_cmpl.status == ESP_BT_STATUS_SUCCESS)
        esp_ble_gap_start_scanning(0);   // 0 = 一直扫, 由固件自己 stop
      else
        Serial.printf("[BLE] 扫描参数设置失败: %d\n", (int)param->scan_param_cmpl.status);
      break;

    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
      g_bleScanning = (param->scan_start_cmpl.status == ESP_BT_STATUS_SUCCESS);
      if (!g_bleScanning) {
        g_bleScanNextTryAt = millis() + 5000;   // ★ 异步失败同样退避 5s (否则刷屏 + 白耗电)
        if (g_bleScanFailN < 255) g_bleScanFailN++;
        Serial.printf("[BLE] 启动扫描失败: %d (第 %u 次, 5s 后重试)\n",
                      (int)param->scan_start_cmpl.status, (unsigned)g_bleScanFailN);
        // ★★ 连续失败 = 控制器已不可用 (典型: WiFi 腾内存拆了蓝牙栈) ★★
        //   停掉重试并把 g_btReady 落下, 蓝牙页下次进来会重新初始化;
        //   否则这里每 5s 一条 ESP_ERR_INVALID_STATE, 永远刷下去。
        if (g_bleScanFailN >= 6) {
          Serial.println("[BLE] ⚠ 连续 6 次启动失败 → 停止重试 (蓝牙栈可能已被释放)");
          g_btReady = false;
          g_btState = BT_OFF;
        }
      } else {
        g_bleScanNextTryAt = 0;
        g_bleScanFailN = 0;
      }
      break;

    case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
      g_bleScanning = false;
      if (g_scanStopWait) {
        g_scanStopWait = false;
        // ★ 停扫描的目的就是给连接让路: 这里必须把"待发起连接"立起来,
        //   否则 btConnectAddr() 里"扫描中"的分支永远等不到连接 (2026-10-20 补)
        g_bleWantConnect = true;
        Serial.println("[BLE] 扫描已停, 现在发起连接");
      }
      break;

    // ---- 配对: 对端请求安全等级 → 同意; 配对结果一定要打出来 ----
    case ESP_GAP_BLE_SEC_REQ_EVT:
      Serial.println("[BLE] 对端请求安全等级 → 同意加密");
      esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
      break;

    case ESP_GAP_BLE_AUTH_CMPL_EVT: {
      esp_ble_auth_cmpl_t* a = &param->ble_security.auth_cmpl;
      char mac[20]; fmtMac(a->bd_addr, mac, sizeof(mac));
      if (a->success) {
        g_bonded = true;
        Serial.printf("[BLE] ✅ 配对成功: %s (auth_mode=0x%X, key_type=%u)\n",
                      mac, (unsigned)a->auth_mode, (unsigned)a->key_type);
      } else {
        g_bonded = false;
        Serial.printf("[BLE] ❌ 配对失败: %s (reason=0x%X, auth_mode=0x%X)\n",
                      mac, (unsigned)a->fail_reason, (unsigned)a->auth_mode);
        Serial.println("       常见原因: 对端要求键盘/确认配对, 或本次 auth_mode 不匹配");
      }
      break;
    }

    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:
      Serial.printf("[BLE] 对端显示配对码: %06u (请在翻页器上确认)\n",
                    (unsigned)param->ble_security.key_notif.passkey);
      break;

    case ESP_GAP_BLE_NC_REQ_EVT:
      Serial.printf("[BLE] 数字比对请求: %06u → 自动确认\n",
                    (unsigned)param->ble_security.key_notif.passkey);
      esp_ble_confirm_reply(param->ble_security.key_notif.bd_addr, true);
      break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT:
      if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) {
        // 只收可连接的广播 (翻页器就是靠这包被发现的)
        if (param->scan_rst.ble_evt_type == ESP_BLE_EVT_CONN_ADV ||
            param->scan_rst.ble_evt_type == ESP_BLE_EVT_CONN_DIR_ADV ||
            param->scan_rst.ble_evt_type == ESP_BLE_EVT_SCAN_RSP) {
          devFindOrAdd(param->scan_rst.bda, RADIO_BLE, param->scan_rst.ble_addr_type,
                       param->scan_rst.rssi,
                       (const uint8_t*)param->scan_rst.ble_adv,
                       param->scan_rst.adv_data_len + param->scan_rst.scan_rsp_len);
        }
      }
      break;

    default:
      break;
  }
}

// ============================================================
// 9. 经典蓝牙 GAP (inquiry / 配对)
// ============================================================
static void gapCb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t* param) {
  switch (event) {
    case ESP_BT_GAP_DISC_RES_EVT: {
      // 先按地址登记 (名字/RSSI 可能分散在同一次上报的多个属性里)
      devFindOrAdd(param->disc_res.bda, RADIO_CLASSIC, 0, 0, nullptr, 0);

      char nm[64] = "";
      bool hasName = false;
      int8_t rssi = 0;
      for (int i = 0; i < param->disc_res.num_prop; i++) {
        esp_bt_gap_dev_prop_t* p = &param->disc_res.prop[i];
        if (p->type == ESP_BT_GAP_DEV_PROP_BDNAME && p->val && p->len > 0) {
          int sl = p->len < (int)sizeof(nm) - 1 ? p->len : (int)sizeof(nm) - 1;
          memcpy(nm, p->val, sl);
          nm[sl] = 0;
          hasName = true;
        } else if (p->type == ESP_BT_GAP_DEV_PROP_RSSI && p->val) {
          rssi = *(int8_t*)p->val;
        } else if (p->type == ESP_BT_GAP_DEV_PROP_EIR && p->val && p->len > 0 && !hasName) {
          if (eirName((const uint8_t*)p->val, p->len, nm, sizeof(nm))) hasName = true;
        } else if (p->type == ESP_BT_GAP_DEV_PROP_COD && p->val && p->len >= 3) {
          // ★ Class of Device: 一眼看出对端是"外设(键盘/翻页器)"还是"音视频(耳机)"
          const uint8_t* c = (const uint8_t*)p->val;
          uint32_t cod = (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16);
          static uint8_t s_lastCod[6] = { 0 };
          static uint32_t s_lastCodVal = 0xFFFFFFFF;
          if (memcmp(s_lastCod, param->disc_res.bda, 6) != 0 || s_lastCodVal != cod) {
            memcpy(s_lastCod, param->disc_res.bda, 6);
            s_lastCodVal = cod;
            Serial.printf("[经典] 设备类型 CoD=0x%06X → %s\n", (unsigned)cod, codName(cod));
          }
        }
      }
      if (hasName) devSetName(param->disc_res.bda, RADIO_CLASSIC, nm);
      if (rssi)    devSetRssi(param->disc_res.bda, RADIO_CLASSIC, rssi);
      break;
    }

    // ---- SDP: 对端声明的服务列表 (判断该走 HID 还是 A2DP/AVRCP 的关键) ----
    case ESP_BT_GAP_RMT_SRVCS_EVT:
      g_probeState = (param->rmt_srvcs.stat == ESP_BT_STATUS_SUCCESS) ? 2 : 3;
      {
        char mac[20]; fmtMac(param->rmt_srvcs.bda, mac, sizeof(mac));
        Serial.printf("\n[SDP] %s 共 %d 条服务记录 (状态 %d)\n",
                      mac, param->rmt_srvcs.num_uuids, (int)param->rmt_srvcs.stat);
        bool hasHid = false, hasSink = false;
        for (int i = 0; i < param->rmt_srvcs.num_uuids; i++) {
          esp_bt_uuid_t* u = &param->rmt_srvcs.uuid_list[i];
          if (u->len == ESP_UUID_LEN_16) {
            uint16_t v = u->uuid.uuid16;
            const char* n = sdpUuidName(v);
            Serial.printf("       · 0x%04X  %s\n", v, n ? n : "(未收录)");
            if (v == 0x1124) hasHid = true;
            if (v == 0x110B) hasSink = true;
          } else if (u->len == ESP_UUID_LEN_128) {
            Serial.print("       · 128bit: ");
            for (int k = 0; k < 16; k++) Serial.printf("%02X", u->uuid.uuid128[k]);
            Serial.println();
          }
        }
        Serial.println("       ── 结论 ──");
        if (hasHid)
          Serial.println("       ★ 对端声明了 HID(0x1124) → 它是经典蓝牙 HID 设备。");
        if (hasSink)
          Serial.println("       ★ 对端声明了 A2DP Sink(0x110B) → 当前 A2DP+AVRCP 链路可用。");
        if (hasHid && !hasSink)
          Serial.println("       ⚠ 只有 HID 没有 A2DP: 本框架的 Bluedroid 没编经典 HID Host");
        if (!hasHid && !hasSink)
          Serial.println("       ⚠ 既没 HID 也没 A2DP Sink: 经典蓝牙按键这条路走不通, 请走 BLE");
      }
      printProbeResult();
      break;

    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT: {
      char mac[20]; fmtMac(param->acl_conn_cmpl_stat.bda, mac, sizeof(mac));
      Serial.printf("[经典] ACL 链路: %s (status=0x%X)\n", mac,
                    (unsigned)param->acl_conn_cmpl_stat.stat);
      break;
    }

    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
      g_discActive = (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED);
      break;

    case ESP_BT_GAP_AUTH_CMPL_EVT:
      Serial.printf("[BT] 配对%s: %s\n",
                    param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS ? "成功" : "失败",
                    param->auth_cmpl.device_name);
      break;

    case ESP_BT_GAP_PIN_REQ_EVT: {
      esp_bt_pin_code_t pin = { '1', '2', '3', '4' };
      Serial.println("[BT] 旧式配对请求 → 回 PIN 1234");
      esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
      break;
    }

    case ESP_BT_GAP_CFM_REQ_EVT:
      Serial.printf("[BT] SSP 数字比对: %06u → 自动确认\n", (unsigned)param->cfm_req.num_val);
      esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
      break;

    default:
      break;
  }
}

// ============================================================
// 10. A2DP Source (经典蓝牙) —— 链路 + **音频推流**
// ------------------------------------------------------------
// ★ 音频数据回调由 sketch 注入, 这样 BtCore 不依赖具体音频实现:
//     在 btInit() 之前设 g_a2dDataCb = ac::a2dpDataCb;   (见 AudioCore.h)
//   没注入时只建立链路、不推流 (老行为, 纯按键嗅探用)。
//   连上之后启动媒体通道 (MEDIA_CTRL_START), 音频流才会真正跑起来;
//   启动失败会在主循环里重试 (见 btMediaTick)。
// ============================================================
static esp_a2d_source_data_cb_t g_a2dDataCb    = nullptr;  // 由 sketch 注入
static volatile bool            g_mediaStarted = false;
static volatile bool            g_needMediaStart = false;

// 主循环调用: 媒体通道没起来就重试 (对端偶发拒绝 START 时很常见)
// ★ 限流 500ms: 免得失败时刷屏。
static void btMediaTick() {
  if (!g_a2dDataCb) return;

  // ★★ 2026-10-21 修复 "BLE 连上就重启" ★★
  //   g_btState == BT_CONNECTED 是经典/BLE 共用的"已连接"状态。BLE 翻页器
  //   连上后也会变成 CONNECTED, 而 BLE-only 初始化根本没有 A2DP —— 这里若
  //   继续调 esp_a2d_media_ctrl(), 协议栈内部访问未初始化的 a2dp 结构:
  //       Core 0 panic (LoadProhibited), EXCVADDR=0x0000000c, 无限重启。
  //   所以必须先确认"本次链路是经典 A2DP"。
  if (!g_onClassic || g_connRadio != RADIO_CLASSIC) {
    g_mediaStarted   = false;
    g_needMediaStart = false;
    return;
  }

  if (g_btState != BT_CONNECTED) { g_mediaStarted = false; g_needMediaStart = false; return; }
  if (g_mediaStarted && !g_needMediaStart) return;

  static unsigned long lastTry = 0;
  if (millis() - lastTry < 500) return;
  lastTry = millis();

  const esp_err_t e = esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
  if (e == ESP_OK) {
    g_mediaStarted   = true;
    g_needMediaStart = false;
    Serial.println("[BT] ✅ 媒体通道已启动 (可以推流了)");
  } else {
    Serial.printf("[BT] 启动媒体通道失败: %s (稍后重试)\n", esp_err_to_name(e));
  }
}

static void a2dpCb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t* param) {
  switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT:
      switch (param->conn_stat.state) {
        case ESP_A2D_CONNECTION_STATE_DISCONNECTED:
          Serial.printf("\n[BT] A2DP 已断开 (原因 %d, 内部堆 %u KB)\n",
                        (int)param->conn_stat.disc_rsn,
                        (unsigned)(esp_get_free_heap_size() / 1024));
          // ★ 共存: A2DP 断开就是经典链路断了, 无条件清标志 (不看 g_connRadio,
          //   它可能已被后来的 BLE 连接改成 RADIO_BLE)
          g_clsConn  = false;
          g_btState  = BT_SCANNING;
          g_connDone = false;
          break;
        case ESP_A2D_CONNECTION_STATE_CONNECTING:
          Serial.println("\n[BT] A2DP 连接中…");
          break;
        case ESP_A2D_CONNECTION_STATE_CONNECTED: {
          char mac[20]; fmtMac(param->conn_stat.remote_bda, mac, sizeof(mac));
          Serial.printf("\n[BT] ✅ 经典蓝牙已连接: %s (%s)\n",
                        g_peerName[0] ? g_peerName : "?", mac);
          g_clsConn  = true;
          // ★ 经典地址单独保存: g_peerAddr 之后可能被 BLE 连接覆盖,
          //   列表里"哪一行是已连接的经典设备"要用这个地址匹配。
          memcpy(g_clsAddr, param->conn_stat.remote_bda, 6);
          // ★ 已连接设备必须出现在列表里 (连上后它不再广播, 扫描不到)
          devEnsureConnected(param->conn_stat.remote_bda, RADIO_CLASSIC, 0, g_peerName);
          g_btState  = BT_CONNECTED;
          g_connDone = true;
          g_connAt = millis();
          g_peerSavePending = true;    // ★ 连上了 → 记住它 (断连后耳机不广播也能回连)
          // ★ 2026-11-03: 这里紧接着就会发生 Bluedroid 的 hash_map/SDP 分配,
          //   打一行真实内部堆, 万一还是 OOM, 下次能直接看到还差多少。
          Serial.printf("[BT] 连接后内部堆 %u 字节 (Bluedroid 还要写 hash_map/SDP)\n",
                        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
          // ★ 有音频回调就只**标记**待启动 —— 真正的 START 放到主循环
          //   (btMediaTick) 里做: 在蓝牙回调上下文里直接调 A2DP API 容易
          //   与建链流程重入 (而且此刻 L2CAP 安全流程还没走完)。
          if (g_a2dDataCb) {
            g_needMediaStart = true;
            Serial.println("[BT] 已连接 → 待主循环启动媒体通道");
          } else {
            Serial.println("[BT] 等待 AVRCP 通道建立 (未注入音频回调, 不推流)");
          }
          // ★ 经典设备连上 → 通知上层 (设备名含 MOONDROP 时自动启动 SPP/GAIA)
          if (g_clsConnHook) g_clsConnHook(g_peerName);
          break;
        }
        case ESP_A2D_CONNECTION_STATE_DISCONNECTING:
          Serial.println("\n[BT] A2DP 断开中…");
          break;
        default:
          break;
      }
      break;

    case ESP_A2D_AUDIO_STATE_EVT:
      Serial.printf("[BT] 音频流状态: %s\n",
                    param->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED ? "STARTED" :
                    param->audio_stat.state == ESP_A2D_AUDIO_STATE_STOPPED ? "STOPPED" : "SUSPENDED");
      // 流被挂起/停止 (对端暂停后恢复等) 且仍在连接态 → 重新拉起媒体通道
      if (g_a2dDataCb && param->audio_stat.state != ESP_A2D_AUDIO_STATE_STARTED
          && g_btState == BT_CONNECTED) {
        g_needMediaStart = true;
      }
      break;

    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
      // 对端拒绝 START 时不放弃, 交给 btMediaTick() 重试
      if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_START &&
          param->media_ctrl_stat.status != ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
        g_mediaStarted   = false;
        g_needMediaStart = true;
      }
      break;

    default:
      break;
  }
}

// ============================================================
// 11. GATTC (BLE 连接) —— 事件转交给 esp_hidh
// ============================================================
// ---- 原始订阅: 遍历服务 → 特征 → CCCD, 把能通知的全订上 ----
static bool rawSeen(uint16_t h) { return (g_rawHandleMask[h >> 5] >> (h & 31)) & 1u; }
static void rawMark(uint16_t h) { g_rawHandleMask[h >> 5] |= (1u << (h & 31)); }

static void rawSubscribeAll() {
  if (g_gattcIf == GATT_IF_NONE || g_connId == 0xFFFF) {
    Serial.println("[RAW] ⚠ 还没连上, 无法订阅");
    return;
  }
  esp_gattc_service_elem_t svcs[16];
  uint16_t nSvc = 16;
  esp_gatt_status_t st = esp_ble_gattc_get_service(g_gattcIf, g_connId, nullptr, svcs, &nSvc, 0);
  Serial.printf("[RAW] 服务发现: status=0x%X, 共 %u 个服务\n", (unsigned)st, (unsigned)nSvc);
  if (st != ESP_GATT_OK) return;

  // ---- 第一遍: 列出所有特征 + 做 HID 握手 (读报告映射 / 写协议模式) ----
  uint16_t mapChar = 0, protoChar = 0;
  int found = 0;
  for (uint16_t s = 0; s < nSvc; s++) {
    esp_gattc_char_elem_t chars[24];
    uint16_t nCh = 24;
    if (esp_ble_gattc_get_all_char(g_gattcIf, g_connId, svcs[s].start_handle,
                                   svcs[s].end_handle, chars, &nCh, 0) != ESP_GATT_OK)
      continue;

    for (uint16_t c = 0; c < nCh; c++) {
      uint16_t ch16 = 0;
      const char* nm = "";
      if (chars[c].uuid.len == ESP_UUID_LEN_16) {
        ch16 = chars[c].uuid.uuid.uuid16;
        switch (ch16) {
          case ESP_GATT_UUID_HID_REPORT_MAP: nm = "HID报告映射"; mapChar = chars[c].char_handle; break;
          case ESP_GATT_UUID_HID_PROTO_MODE: nm = "HID协议模式"; protoChar = chars[c].char_handle; break;
          case ESP_GATT_UUID_HID_REPORT:     nm = "HID报告";    break;
          case 0x2A05: nm = "服务变更"; break;
          case 0x2A19: nm = "电量"; break;
        }
      }
      const bool canNotify = (chars[c].properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY) != 0;
      const bool canIndic  = (chars[c].properties & ESP_GATT_CHAR_PROP_BIT_INDICATE) != 0;
      const bool canRead   = (chars[c].properties & ESP_GATT_CHAR_PROP_BIT_READ) != 0;
      const bool canWrite  = (chars[c].properties & ESP_GATT_CHAR_PROP_BIT_WRITE) != 0;
      Serial.printf("[RAW]   特征 handle=0x%04X uuid=0x%04X %s%s%s%s%s%s\n",
                    chars[c].char_handle, ch16, nm,
                    canRead ? " R" : "", canWrite ? " W" : "",
                    canNotify ? " N" : "", canIndic ? " I" : "",
                    (chars[c].properties & ESP_GATT_CHAR_PROP_BIT_WRITE_NR) ? " WNR" : "");

      // 只订阅能通知的
      if (!canNotify && !canIndic) continue;

      // CCCD 就是该特征的下一个描述符 (0x2902)
      esp_gattc_descr_elem_t descrs[8];
      uint16_t nD = 8;
      esp_gatt_status_t ds = esp_ble_gattc_get_all_descr(g_gattcIf, g_connId,
                                                         chars[c].char_handle, descrs, &nD, 0);
      uint16_t cccd = 0;
      if (ds == ESP_GATT_OK) {
        for (uint16_t d = 0; d < nD; d++) {
          if (descrs[d].uuid.len == ESP_UUID_LEN_16 &&
              descrs[d].uuid.uuid.uuid16 == ESP_GATT_UUID_CHAR_CLIENT_CONFIG) {
            cccd = descrs[d].handle;
            break;
          }
        }
      }
      if (!cccd) cccd = chars[c].char_handle + 1;   // 兜底: CCCD 紧随特征值声明

      if (rawSeen(cccd)) continue;
      uint8_t v[2] = { (uint8_t)(canNotify ? 0x01 : 0x02), 0x00 };
      esp_err_t we = esp_ble_gattc_write_char_descr(
          g_gattcIf, g_connId, cccd, sizeof(v), v,
          ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NO_MITM);
      esp_err_t re = esp_ble_gattc_register_for_notify(g_gattcIf, g_peerAddr, chars[c].char_handle);
      // 注意: write(带RSP) 只是"已发出", 真正结果在 WRITE_DESCR_EVT 里
      // (例如 0xC INSUF_KEY_SIZE 会延迟到达)。这里只登记去重掩码。
      // 重试: 由 WRITE_DESCR_EVT 失败时把该句柄加入重试表 (见该事件处理)
      rawMark(cccd);
      rawMark(chars[c].char_handle);
      found++;
      Serial.printf("[RAW]     → 已发出 CCCD 0x%04X = %02X 00 (write=%s reg=%s), 等结果…\n",
                    cccd, v[0], esp_err_to_name(we), esp_err_to_name(re));
    }
  }

  // ---- 第二遍: HID 主机握手 (许多 HID 设备不发报告, 直到主机做完这些) ----
  //  ① 读 Report Map (0x2A4B) —— 内容会通过 READ_EVT 打出来, 看映射是否畸形
  //  ② 写 Protocol Mode (0x2A4E) = 0x01 (Report Protocol) —— 切到报告模式
  if (mapChar) {
    esp_err_t e = esp_ble_gattc_read_char(g_gattcIf, g_connId, mapChar, ESP_GATT_AUTH_REQ_NONE);
    Serial.printf("[RAW] 读 HID 报告映射 (handle=0x%04X): %s → 内容见 READ 事件\n",
                  mapChar, esp_err_to_name(e));
  } else {
    Serial.println("[RAW] ⚠ 没找到 Report Map 特征 (0x2A4B)");
  }
  if (protoChar) {
    uint8_t pv = 0x01;   // 1 = Report Protocol (报告模式)
    esp_err_t e = esp_ble_gattc_write_char(g_gattcIf, g_connId, protoChar,
                                           sizeof(pv), &pv, ESP_GATT_WRITE_TYPE_RSP,
                                           ESP_GATT_AUTH_REQ_NONE);
    Serial.printf("[RAW] 写 HID 协议模式=报告模式 (handle=0x%04X): %s\n",
                  protoChar, esp_err_to_name(e));
  } else {
    Serial.println("[RAW] ⚠ 没找到 Protocol Mode 特征 (0x2A4E) —— 很多设备没有, 不影响");
  }

  g_rawSubCount = (uint16_t)found;
  Serial.printf("[RAW] 共订阅 %d 个可通知特征 —— 现在按翻页器按键, 原始数据会直接打出来\n", found);
  if (found == 0) {
    Serial.println("[RAW] ⚠ 一个都没订上, 对端可能没有可通知特征");
  } else {
    g_btState = BT_CONNECTED;      // 兜底路径也算"连上了", 让超时诊断停下来
    g_connDone = true;
    g_connAt = millis();
    g_peerSavePending = true;      // ★ 连上了 → 记住它, 以后可以主动回连
  }
}

static void gattcCb(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                    esp_ble_gattc_cb_param_t* param) {
  switch (event) {
    case ESP_GATTC_REG_EVT:
      if (param->reg.status == ESP_GATT_OK) {
        g_gattcIf = gattc_if;
        Serial.printf("[BLE] GATTC 已注册 (if=%d)\n", (int)gattc_if);
      } else {
        Serial.printf("[BLE] GATTC 注册失败: 0x%X\n", (unsigned)param->reg.status);
      }
      break;

    case ESP_GATTC_CONNECT_EVT: {
      // 我们注册的客户端是 g_gattcIf (4); esp_hidh_init 自己又注册了一个 (5),
      // 对同一物理链路也会收到 CONNECT, 会重复打印 → 只处理自己那个
      if (gattc_if != g_gattcIf) {
        // 仍转交给 HID Host 维护它的设备表 (未初始化则忽略)
        if (g_hidhReady) esp_hidh_gattc_event_handler(event, gattc_if, param);
        break;
      }
      char mac[20]; fmtMac(param->connect.remote_bda, mac, sizeof(mac));
      Serial.printf("\n[BLE] 物理链路已建立: %s (conn_id=%u, addr_type=%d)\n",
                    mac, (unsigned)param->connect.conn_id,
                    (int)param->connect.ble_addr_type);
      // ★ 只是置位: 真正的加密/HID open 放到 loop() 里做 (见 g_bleLinkUp 的说明)
      memcpy(g_peerAddr, param->connect.remote_bda, 6);
      g_connId = param->connect.conn_id;
      g_bleLinkUp = true;
      g_bleOpenPending = false;          // ★ open 请求已经有结果了 (链路已建立)
      // ★★ 2026-10-22 修: 新链路建立时**强制**把 connecting 置回 true ★★
      //   并发起过两次连接 (回连 + 手动) 时, 旧链路的 DISCONNECT 事件会把
      //   g_bleConnecting 清成 false, 于是新链路建好后 btBleTick 不推进加密/
      //   服务订阅 → 20s 后报"没完成服务订阅"、连接失败。
      g_bleConnecting = true;
      g_linkUpAt = millis();
      break;
    }

    case ESP_GATTC_DISCONNECT_EVT: {
      Serial.printf("\n[BLE] 链路断开 (原因 %d)\n", (int)param->disconnect.reason);
      // ★★ 只处理"当前链路"的断开 ★★
      //   并发连接时旧链路的 DISCONNECT 会晚到; 它不能把新链路的
      //   g_bleLinkUp / g_bleConnecting 清掉 (否则新链路永远不推进)。
      if (g_connId != 0xFFFF && param->disconnect.conn_id != g_connId) {
        Serial.printf("[BLE] 忽略旧链路断开 (conn_id=%u, 当前=%u)\n",
                      (unsigned)param->disconnect.conn_id, (unsigned)g_connId);
        break;
      }
      // ★ 先记下断开前的状态: 是"已连上后被对端断开"还是"连接过程失败"
      const bool wasConnected = g_bleConn;
      const bool byUser       = g_disconnectByUser;
      g_disconnectByUser = false;
      ptKeyReleaseAll();                       // ★ 断开: 清掉 LE/RI 按下标志
      g_bleLinkUp     = false;
      g_bleConn       = false;
      g_bleConnecting = false;
      g_hidDev = nullptr;
      g_connId = 0xFFFF;
      g_bleOpenPending = false;        // ★ 断开 = open/建链流程有了最终结果
      g_rawRetryN = 0;
      memset(g_rawHandleMask, 0, sizeof(g_rawHandleMask));
      g_rawSubCount = 0;
      if (g_connRadio == RADIO_BLE) {
        g_connDone = false;
        if (g_bleWantConnect) {
          // 清缓存后的自动重连: 由主循环重发链路 (BLE 用自己的 connecting 标志)
          g_bleConnecting = true;
          g_connAt = millis();
        }
        // ★ 对端主动断开 (遥控器省电/走远) → 重新武装并快速回连
        if (wasConnected && !byUser) btReconnectOnPeerDisconnect();
        // 经典还连着就保持 CONNECTED, 否则回到空闲扫描
        g_btState = g_clsConn ? BT_CONNECTED : BT_SCANNING;
      }
      break;
    }

    case ESP_GATTC_SEARCH_CMPL_EVT:
      Serial.printf("[BLE] 服务发现完成 (status=0x%X)\n", (unsigned)param->search_cmpl.status);
      if (g_rawAwaitSearch) {
        g_rawAwaitSearch = false;
        rawSubscribeAll();
        // ★ raw 通道就绪 = 翻页器可用: 标记 BLE 已连接并记住回连
        g_bleConn       = true;
        g_bleConnecting = false;
        g_connDone      = true;
        g_peerSavePending = true;
        // ★ 已连接设备放进列表 (连上后它不再广播, 扫描不到但它必须显示 [已连接])
        devEnsureConnected(g_peerAddr, RADIO_BLE, g_peerAddrType, g_peerName);
        // 经典已连 → 保持 CONNECTED; 否则回到空闲扫描态 (BLE 状态看 g_bleConn)
        g_btState = g_clsConn ? BT_CONNECTED : BT_SCANNING;
        Serial.println("[BLE] 原始订阅已就绪 → 翻页器已连接");
        if (g_bleConnHook) g_bleConnHook(g_peerName);   // ★ BLE 连上 → 弹窗
      }
      break;

    case ESP_GATTC_NOTIFY_EVT: {
      uint8_t* d = param->notify.value;
      uint16_t n = param->notify.value_len;
      char hex[3 * 64 + 4];
      hexStr(d, n, hex, sizeof(hex));
      g_reports++;

      // ============================================================
      // 键位判定: 这台 SelfieCom 翻页器发的是"模拟摇杆"格式 7 字节:
      //   byte[0]=0x07  byte[1]=0x07/0x08  byte[2..5]=16位X/Y采样
      //   byte[6]=0x01按下 / 0x00松开
      // 每次按键设备从固定"起始位置"连续采样(渐变), 所以只在按下瞬间
      // (byte[6] 由 0→1 的那一帧) 用首帧特征查表判定, 按住期间的中间帧
      // 只打印原始数据不重复判定。
      // ============================================================
      const char* name = nullptr;
      bool pressed = (n >= 7) && (d[6] == 0x01);
      static bool rawWasDown = false;
      bool isDown = pressed;
      bool edgeDown = isDown && !rawWasDown;   // 刚按下那一帧
      if (!isDown) { rawWasDown = false; ptKeyReleaseAll(); }   // 松开沿: 清 LE/RI 标志

      if (n >= 7 && edgeDown) {
        uint8_t b1 = d[1], b2 = d[2], b3 = d[3], b4 = d[4];
        if (b1 == 0x08) {
          name = "拍照键";
        } else if (b2 == 0x70 && b4 == 0x70) {
          name = "中键";
        } else if (b2 == 0x70 && b4 == 0x80) {
          name = "上键";
        } else if (b2 == 0x70 && b4 == 0x28) {
          name = "下键";
        } else if (b4 == 0x87 && b3 >= 0x0C) {
          name = "左键";
        } else if (b4 == 0x87 && b3 < 0x0C) {
          name = "右键";
        } else {
          name = nullptr;   // 未知首帧 → 只打原始数据
        }
        if (name) {
          g_keyHits++;
          g_btnCount++;      // 每次按下算一次
          Serial.printf("[RAW] handle=0x%04X: %s  -  %s  (按下)\n",
                        param->notify.handle, hex, name);
          // ★ 拍照键 = 立刻休眠: 只置标志 (协议栈上下文不能做 GUI/深睡)
          if (!strcmp(name, "拍照键")) {
            g_ptShotPending = true;
            rawWasDown = true;
            break;
          }
          // ★ 翻页器按键 → 统一事件 (1s 双击 = 长按; LE/RI 只置标志)
          if      (!strcmp(name, "上键")) ptKeySignal(PT_UP);
          else if (!strcmp(name, "下键")) ptKeySignal(PT_DN);
          else if (!strcmp(name, "中键")) ptKeySignal(PT_MI);
          else if (!strcmp(name, "左键")) ptKeySignal(PT_LE);
          else if (!strcmp(name, "右键")) ptKeySignal(PT_RI);
          rawWasDown = true;
          break;   // 判定完这一帧就完了, 中间帧交给下面 else 打印
        }
      }

      // 中间帧 / 松开帧 / 未知: 只打印原始数据
      char line[160];
      snprintf(line, sizeof(line), "handle=0x%04X: %s", param->notify.handle, hex);
      postKey(line);
      break;
    }

    case ESP_GATTC_READ_CHAR_EVT: {
      // 读 Report Map (0x2A4B) 的结果 —— 原样打印, 看映射是否畸形
      uint16_t rHandle = param->read.handle;
      uint8_t* v = param->read.value;
      uint16_t vn = param->read.value_len;
      char hex[3 * 200 + 8];
      hexStr(v, vn, hex, sizeof(hex));
      Serial.printf("[RAW] 读结果 handle=0x%04X (%u 字节): %s\n", rHandle, (unsigned)vn, hex);
      if (vn >= 200) Serial.println("[RAW]   (映射很长, 只打印了前 200 字节)");
      // 顺手判断映射是否包含键盘/消费者用法
      bool kb=false, cc=false;
      for (uint16_t i=0;i<vn;i++){
        if (v[i]==0x05){ if (i+1<vn && v[i+1]==0x07) kb=true; if (i+1<vn && v[i+1]==0x0C) cc=true; }
      }
      Serial.printf("[RAW]   映射含键盘页(07)? %s   含消费者页(0C)? %s\n",
                    kb?"是":"否", cc?"是":"否");
      break;
    }

    case ESP_GATTC_REG_FOR_NOTIFY_EVT:
      Serial.printf("[RAW] 通知注册结果 handle=0x%04X status=0x%X\n",
                    (unsigned)param->reg_for_notify.handle,
                    (unsigned)param->reg_for_notify.status);
      break;

    case ESP_GATTC_WRITE_CHAR_EVT:
      Serial.printf("[RAW] 特征写结果 handle=0x%04X status=0x%X\n",
                    (unsigned)param->write.handle,
                    (unsigned)param->write.status);
      break;

    case ESP_GATTC_WRITE_DESCR_EVT: {
      uint16_t wHandle = param->write.handle;
      if (param->write.status == ESP_GATT_OK) {
        // 成功 → 从重试表移除 (有则移, 没有也不报错)
        for (int i = 0; i < g_rawRetryN; i++) {
          if (g_rawRetry[i].cccd == wHandle) {
            g_rawRetry[i] = g_rawRetry[g_rawRetryN - 1];
            g_rawRetryN--;
            break;
          }
        }
        Serial.printf("[RAW] CCCD 写入成功 (handle=0x%04X)\n", wHandle);
      } else {
        Serial.printf("[RAW] ⚠ CCCD 写入被拒 (handle=0x%04X, status=0x%X)\n",
                      wHandle, (unsigned)param->write.status);
        // 仅对"值得重试"的失败入重试表: 密钥不足(0xC)/加密不足(0xF)/临时失败
        if (param->write.status == ESP_GATT_INSUF_KEY_SIZE ||
            param->write.status == ESP_GATT_INSUF_ENCRYPTION) {
          bool in = false;
          for (int i = 0; i < g_rawRetryN; i++)
            if (g_rawRetry[i].cccd == wHandle) { in = true; break; }
          if (!in) {
            // kind: 该句柄对应 NOTIFY 还是 INDICATE 无从反推, 统一按 0x01 (notify)
            rawRetryAdd(wHandle, wHandle, 0x01);
          }
          Serial.println("      0xC/0xF = 密钥/加密不足 → 自动重试 (配对密钥协商到位即可通过)");
        }
      }
      break;
    }

    default:
      break;
  }

  // ★ 需要转交给 HID Host 的事件: 若已走原始订阅兜底, 就不再转发
  //   (HID Host 对这台设备报告映射解析失败, 转发只会刷 "received for
  //    unknown device" 的报错, 且不会产生任何有用的 HID 事件)
  // ★ 必须确认 esp_hidh 已初始化: esp_ble_gattc_app_register() 会**同步**触发
  //   REG_EVT 回调, 那一刻 hidh 还没 init, 转发进去就是 xQueueSend(NULL) → 断言重启。
  if (!g_rawMode && g_hidhReady) {
    esp_hidh_gattc_event_handler(event, gattc_if, param);
  }
}

// ============================================================
// 12. 初始化
// ============================================================
static bool btStep(esp_err_t e, const char* what) {
  if (e == ESP_OK) { Serial.printf("[BT] %s … OK\n", what); return true; }
  Serial.printf("[BT] ⚠ %s 失败: %s (0x%X)\n", what, esp_err_to_name(e), (int)e);
  return false;
}

// ============================================================
// ★★ 2026-11-02 新增: 拆栈 / 切模式前, 把 BLE 链路收尾干净 ★★
// ------------------------------------------------------------
//   崩溃现场 (串口):
//     [回连] 本次尝试超过 20 秒没结果 → 记为一次失败
//     [BT页] BLE 本轮尝试已结束 → 拆栈, 重建经典蓝牙并进入蓝牙页
//     [BT] 释放蓝牙栈 (释放前内部堆 59940 字节)
//     Guru Meditation ... Core 0 panic'ed (LoadProhibited)  EXCVADDR=0x6c
//   根因: btReconnectTick() 的超时分支只清了**软件标志** g_bleConnecting /
//     g_bleLinkUp, 底层却还挂着东西 ——
//       · 链路其实已经建立 (g_connId != 0xFFFF), 只是服务订阅没完成;
//       · 或者 esp_ble_gattc_open() 已发出, CONNECT 事件还没回来。
//     紧接着 btStackDown() 直接 bluedroid_deinit + controller_deinit,
//     BTC 任务在已释放的链路上继续跑 → Core 0 LoadProhibited。
//   所以: deinit 之前必须以**底层状态** (g_connId / g_bleLinkUp /
//     g_bleOpenPending) 为准把链路关掉并等 DISCONNECT 事件落地;
//     等不到就放弃本次拆栈 (返回 false), 由上层挂起后退避重试。
//   —— 宁可多等一轮, 也绝不在还挂着链路时拆栈。
// ============================================================
static bool btBleQuiesce(uint32_t timeoutMs) {
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) {
    g_bleOpenPending = false;
    return true;
  }

  // ① 扫描还在跑 → 先停 (扫描中 deinit 同样会崩), 等 STOP 完成事件
  if (g_bleScanning || g_scanStopWait) {
    esp_ble_gap_stop_scanning();
    g_scanStopWait = false;
    const uint32_t ts = millis();
    while (g_bleScanning && (uint32_t)(millis() - ts) < 500UL) delay(10);
  }

  // ② 底层还有没有链路 / 待建链路
  const bool pending = (g_connId != 0xFFFF) || g_bleLinkUp || g_bleOpenPending;
  if (!pending) return true;

  if (g_gattcIf != GATT_IF_NONE && g_connId != 0xFFFF) {
    Serial.printf("[BT] 拆栈前: 关闭残留 BLE 链路 (conn_id=%u), 等待断开…\n",
                  (unsigned)g_connId);
    esp_ble_gattc_close(g_gattcIf, g_connId);
  } else if (g_bleOpenPending) {
    Serial.println("[BT] 拆栈前: 取消还在建立中的 BLE 链路, 等待结果…");
    esp_ble_gap_disconnect(g_peerAddr);
  }

  // ★ 2026-11-02: 关闭/取消请求可能被忙着的 BTC 丢掉一次 —— 定期重发,
  //   直到底层真正收尾 (或超时放弃)。
  const uint32_t t0 = millis();
  uint32_t lastReq = millis();
  while (((g_connId != 0xFFFF) || g_bleLinkUp || g_bleOpenPending) &&
         (uint32_t)(millis() - t0) < timeoutMs) {
    if ((uint32_t)(millis() - lastReq) >= 600UL) {
      lastReq = millis();
      if (g_gattcIf != GATT_IF_NONE && g_connId != 0xFFFF) {
        esp_ble_gattc_close(g_gattcIf, g_connId);
      } else if (g_bleOpenPending) {
        esp_ble_gap_disconnect(g_peerAddr);
      }
    }
    delay(10);
  }

  if ((g_connId != 0xFFFF) || g_bleLinkUp || g_bleOpenPending) {
    Serial.printf("[BT] ⚠ BLE 链路仍未收尾 (conn_id=%u, linkUp=%d, openPending=%d)"
                  " → 放弃本次拆栈\n",
                  (unsigned)g_connId, (int)g_bleLinkUp, (int)g_bleOpenPending);
    return false;
  }
  delay(60);   // 让 BTC 把 DISCONNECT 之后的清理跑完
  Serial.println("[BT] BLE 链路已收尾 → 可以安全拆栈");
  return true;
}


// ============================================================
// 释放蓝牙协议栈 (2026-10-15)
// ------------------------------------------------------------
//   内部 RAM 一直占着。之后再开 WiFi, 事件任务就创建不出来:
//       WiFiGeneric.cpp: _start_network_event_task(): Network Event Task Start Failed
//   紧跟着 WiFi.scanNetworks() 返回 -2 (WIFI_SCAN_FAILED)。
//   这个函数把栈真正拆掉, 内存还给堆; 下次要用蓝牙时 btInit() 会重新建
//   (它本来就是按 esp_bt_controller_get_status() 分状态走的, 重新 init 约 1 秒)。
//   顺序有讲究: 必须先关 bluedroid 再 disable/deinit 控制器, 反过来会失败。
// ============================================================
static bool btStackDown() {
  Serial.printf("[BT] 释放蓝牙栈 (释放前内部堆 %u 字节)\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

  // ★ 2026-11-03: 先让上层收掉依赖 Bluedroid 的 profile (SPP/GAIA),
  //   再做 bluedroid_deinit —— 顺序反了会把 profile 内部结构留在已释放内存上。
  if (g_btPreDownHook) g_btPreDownHook();

  // ★★ 2026-10-21 修复 "BLE 连接中拆栈 → Core 0 LoadProhibited" ★★
  //   实测 (升级双模): BLE 正在 CONNECTING 时调 esp_ble_gap_disconnect(),
  //   BTC 任务随后仍会访问未完成的链路 → Core 0 panic (EXCVADDR=0x6c)。
  //   正确做法: **先等这次连接流程自己结束**;
  //     · 成功 → 用 gattc_close 安全断开并等 DISCONNECT 事件;
  //     · 超时还在连 → 放弃本次拆栈 (返回 false), 由上层提示稍后重试。
  if (g_bleConnecting) {
    Serial.println("[BT] 拆栈前: BLE 正在连接, 等待本次连接结束…");
    const uint32_t t0 = millis();
    while (g_bleConnecting && (uint32_t)(millis() - t0) < 2500UL) delay(20);
    if (g_bleConnecting) {
      Serial.println("[BT] ⚠ BLE 仍在连接中 → 放弃本次拆栈 (请稍后再试)");
      return false;
    }
  }

  // ★★ 2026-11-02 修复 "BLE 回连超时后拆栈 → Core 0 LoadProhibited (0x6c)" ★★
  //   超时只清软件标志是不够的: 底层可能还留着 GATTC 链路或 pending 的
  //   LE create-connection。这里以**底层状态**为准收尾; 收不干净就放弃本次拆栈
  //   (返回 false), 由上层挂起后退避重试。
  //   ⚠ 前提条件不再用 g_btReady: "g_btReady=false 但栈还在"的残留场景同样要收尾。
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
    if (g_discActive) { esp_bt_gap_cancel_discovery(); g_discActive = false; delay(60); }
    if (!btBleQuiesce(2500UL)) return false;

    // 已连上的经典链路
    if (g_clsConn) {
      esp_a2d_source_disconnect(g_clsAddr[0] ? g_clsAddr : g_peerAddr);
      Serial.println("[BT] 拆栈前: 已请求断开 A2DP 链路, 等待…");
      const uint32_t t2 = millis();
      while (g_clsConn && (uint32_t)(millis() - t2) < 1500UL) delay(20);
    }
    delay(100);   // 再给事件任务一点收尾时间
  }

  if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_ENABLED) {
    esp_bluedroid_disable();
    delay(30);
  }
  if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_UNINITIALIZED) {
    esp_bluedroid_deinit();
    delay(30);
  }
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
    esp_bt_controller_disable();
    delay(30);
  }
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
    esp_bt_controller_deinit();
    delay(30);
  }

  Serial.printf("[BT] 蓝牙栈已释放, 控制器状态 = %d (0=IDLE), 内部堆 %u 字节\n",
                (int)esp_bt_controller_get_status(),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

  // ★★ 2026-10-21 修复: 栈拆掉后必须把运行时状态一起复位 ★★
  //   实测 BUG (串口日志):
  //     [回连] 第 1/12 次 → 试第 1/2 台 IN糖 (BT)…
  //     [BT] 发起连接失败: ESP_ERR_INVALID_STATE
  //     [BT] 启动经典蓝牙扫描失败: ESP_ERR_INVALID_STATE
  //     [BLE] 启动扫描失败: ESP_ERR_INVALID_STATE (每 5s 无限刷屏)
  //   根因: WiFi 腾内存时调了 btStackDown(), 但 g_btReady 仍为 true、
  //   g_btState 仍停在 SCANNING/CONNECTED、自动回连也还武装着 → 上层继续
  //   对着已释放的控制器发 API。这里一次性复位, 让上层知道"栈没了"。
  g_btReady        = false;
  g_btState        = BT_OFF;
  g_clsConn        = false;
  g_bleConn        = false;
  g_bleConnecting  = false;
  g_bleOpenPending = false;
  g_btMemBlocked   = false;
  g_connId         = 0xFFFF;      // ★ 栈已拆: 旧 conn_id / 接口不能留给下一次初始化
  g_gattcIf        = GATT_IF_NONE;
  g_ctrlClassicOnly = false;
  g_connDone       = false;
  g_discActive     = false;
  g_bleScanning    = false;
  g_bleLinkUp      = false;
  g_bleWantConnect = false;
  g_scanStopWait   = false;
  g_hidDev         = nullptr;
  g_peerSavePending = false;
  g_rawMode        = false;
  g_rawAwaitSearch = false;
  // ★ 2026-11-03: A2DP / 配对 / raw 订阅的运行态也要一起清。
  //   g_onClassic 特别关键: 拆栈重建为"仅 BLE"后它若还是 true,
  //   BLE 翻页器一连上 (g_btState=CONNECTED), btMediaTick() 就会去调
  //   esp_a2d_media_ctrl() —— 而纯 BLE 栈根本没有 A2DP, 直接 LoadProhibited
  //   (就是 2026-10-21 那条 "BLE 连上就重启, EXCVADDR=0x0c").
  g_onClassic      = false;
  g_mediaStarted   = false;
  g_needMediaStart = false;
  g_bonded         = false;
  g_linkUpAt       = 0;
  g_timeoutWarned  = 0;
  g_cacheCleaned   = 0;
  g_rawRetryN      = 0;
  g_rawSubCount    = 0;
  memset(g_rawHandleMask, 0, sizeof(g_rawHandleMask));
  memset(g_clsAddr, 0, sizeof(g_clsAddr));   // ★ 旧链路地址不留到下一次初始化
  g_hidOpenTries   = 0;
  g_bleScanFailN   = 0;
  g_bleScanNextTryAt = 0;
  ptKeyReleaseAll();
  return true;
}
static bool btInit() {
  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  cfg.mode = ESP_BT_MODE_BTDM;   // ★ 经典蓝牙 + BLE 同时开 (双模)
  g_ctrlClassicOnly = false;

  Serial.printf("[BT] 控制器状态 = %d (0=IDLE 1=INITED 2=ENABLED), 目标模式 = BTDM\n",
                (int)esp_bt_controller_get_status());

  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
    Serial.println("[BT] 控制器已 ENABLED, 跳过 init/enable");
  } else {
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
      if (!btStep(esp_bt_controller_init(&cfg), "esp_bt_controller_init")) return false;
      unsigned long t0 = millis();
      while (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
        delay(10);
        if (millis() - t0 > 3000) {
          Serial.println("[BT] ⚠ 等待控制器离开 IDLE 超时");
          return false;
        }
      }
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
      if (!btStep(esp_bt_controller_enable(ESP_BT_MODE_BTDM),
                  "esp_bt_controller_enable(BTDM)")) return false;
    }
  }
  Serial.printf("[BT] 控制器状态 = %d (应为 2=ENABLED)\n",
                (int)esp_bt_controller_get_status());

  if (!btStep(esp_bluedroid_init(), "esp_bluedroid_init")) return false;
  if (!btStep(esp_bluedroid_enable(), "esp_bluedroid_enable")) return false;

  // ---- 经典蓝牙 ----
  if (!btStep(esp_bt_gap_register_callback(gapCb), "esp_bt_gap_register_callback")) return false;
  if (!btStep(esp_bt_dev_set_device_name(BT_LOCAL_NAME), "esp_bt_dev_set_device_name")) return false;

  esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE;   // Just Works, 免输入配对码
  esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &iocap, sizeof(uint8_t));
  esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_VARIABLE, 0, nullptr);
  esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);

  // ★★ AVRCP 初始化顺序 (2026-10-10 修正 —— 之前耳机按键全无响应) ★★
  //   对齐**可用的测试模块** modules/BTAudio/main.cpp (那边 暂停/上下曲 正常):
  //       ct_init + ct_register_callback  →  a2d_register/source_init  →  tg_init + tg_cb + tg_setup
  //   实测那种顺序下耳机端 暂停/上一曲/下一曲/音量 全部无响应 (AVRCP 侧收不到 passthrough)。
  btStep(esp_avrc_ct_init(), "esp_avrc_ct_init");
  btStep(esp_avrc_ct_register_callback(avrcCtCb), "esp_avrc_ct_register_callback");

  if (!btStep(esp_a2d_register_callback(a2dpCb), "esp_a2d_register_callback")) return false;
  if (!btStep(esp_a2d_source_init(), "esp_a2d_source_init")) return false;
  // ★ 音频数据回调: sketch 注入 AudioCore 的回调后, 这里把"推流"能力接上
  if (g_a2dDataCb) {
    if (!btStep(esp_a2d_source_register_data_callback(g_a2dDataCb),
                "esp_a2d_source_register_data_callback")) return false;
    Serial.println("[BT] A2DP 推流回调已注册");
  }

  // AVRCP **TG** (Target): 耳机按键就是从这里上报 —— 必须在 A2DP 初始化**之后**
  btStep(esp_avrc_tg_init(), "esp_avrc_tg_init");
  btStep(esp_avrc_tg_register_callback(avrcTgCb), "esp_avrc_tg_register_callback");
  avrcTgSetup();

  // ---- BLE ----
  if (!btStep(esp_ble_gap_register_callback(bleGapCb), "esp_ble_gap_register_callback")) return false;
  if (!btStep(esp_ble_gattc_register_callback(gattcCb), "esp_ble_gattc_register_callback")) return false;
  if (!btStep(esp_ble_gattc_app_register(0x55), "esp_ble_gattc_app_register")) return false;

  esp_ble_gap_set_scan_params(&g_bleScanParams);

  // BLE 配对: Just Works + **绑定 + 完整密钥分发**
  //   · 实测这台翻页器的 HID 报告特征 (2A4D) 要求链路密钥长度 ≥16,
  //     而之前的 initKey/rspKey=0 只建了最小长度(7)的临时加密链路,
  //     导致订阅时被拒: ESP_GATT_INSUF_KEY_SIZE (0xC)。
  //   · 0x0F = 分发 LTK(ENC) | IRK(ID) | CSRK(SIGN) | LINK — 让配对把 128 位
  //     长密钥真正存下来, 之后用这个密钥加密链路。
  esp_ble_auth_req_t authReq = ESP_LE_AUTH_BOND;    // 绑定, 无 MITM (Just Works)
  esp_ble_io_cap_t   bleIocap = ESP_IO_CAP_NONE;
  uint8_t keySize = 16;        // 请求的最大密钥长度 (双方协商, 通常取 16)
  uint8_t initKey = 0x0F;      // 要求对端分发的密钥: LTK|IRK|CSRK
  uint8_t rspKey  = 0x0F;      // 我方会分发的密钥: LTK|IRK|CSRK
  esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &authReq, sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &bleIocap, sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &keySize, sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &initKey, sizeof(uint8_t));
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &rspKey, sizeof(uint8_t));

#if BT_ENABLE_HIDH
  esp_hidh_config_t hidCfg;
  memset(&hidCfg, 0, sizeof(hidCfg));
  hidCfg.callback = hidhCb;
  hidCfg.event_stack_size = 4096;
  const esp_err_t hidErr = esp_hidh_init(&hidCfg);
  btStep(hidErr, "esp_hidh_init (BLE HID Host)");
  g_hidhReady = (hidErr == ESP_OK);   // ★ 只有初始化成功才允许转发 gattc 事件
#else
  g_hidhReady = false;                // 不初始化 → 永不把 gattc 事件转发给 hidh
  Serial.println("[BT] 跳过 esp_hidh (BLE 翻页器走 GATT 原始订阅)");
#endif

  Serial.printf("[BT] 本机名称: %s\n", BT_LOCAL_NAME);
  Serial.println("[BT] 控制器就绪, 可以开始扫描");
  return true;
}

// ============================================================
// ★ 经典蓝牙专用初始化 (2026-10-21, 内存收紧)
// ------------------------------------------------------------
// 与 btInit() 的唯一区别: 控制器只开 **ESP_BT_MODE_CLASSIC_BT**,
// 完全不注册/初始化 BLE 协议栈 (GAP / GATTC / 安全参数 / hidh)。
//   · 可用内部 RAM 只有 ~384KB, BTDM 会把 BLE 那一份也常驻;
//   · A2DP / AVRCP 都属于 BR/EDR, 不依赖 BLE。
// 设置页的 BT/BLE 已经互斥, 所以这里可以放心只开经典。
// ============================================================
static bool btInitClassicOnly() {
  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  cfg.mode = ESP_BT_MODE_CLASSIC_BT;
  g_ctrlClassicOnly = true;

  Serial.printf("[BT] 控制器状态 = %d (0=IDLE 1=INITED 2=ENABLED), 目标模式 = CLASSIC\n",
                (int)esp_bt_controller_get_status());

  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
    Serial.println("[BT] 控制器已 ENABLED, 跳过 init/enable");
  } else {
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
      if (!btStep(esp_bt_controller_init(&cfg), "controller_init(CLASSIC)")) return false;
      unsigned long t0 = millis();
      while (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
        delay(10);
        if (millis() - t0 > 3000) {
          Serial.println("[BT] ⚠ 等待控制器离开 IDLE 超时");
          return false;
        }
      }
    }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_INITED) {
      if (!btStep(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT),
                  "controller_enable(CLASSIC)")) return false;
    }
  }
  Serial.printf("[BT] 控制器状态 = %d (应为 2=ENABLED)\n",
                (int)esp_bt_controller_get_status());

  if (!btStep(esp_bluedroid_init(), "esp_bluedroid_init")) return false;
  if (!btStep(esp_bluedroid_enable(), "esp_bluedroid_enable")) return false;

  // ---- 经典蓝牙 ----
  if (!btStep(esp_bt_gap_register_callback(gapCb), "esp_bt_gap_register_callback")) return false;
  if (!btStep(esp_bt_dev_set_device_name(BT_LOCAL_NAME), "esp_bt_dev_set_device_name")) return false;

  esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE;
  esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &iocap, sizeof(uint8_t));
  esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_VARIABLE, 0, nullptr);
  esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);

  btStep(esp_avrc_ct_init(), "esp_avrc_ct_init");
  btStep(esp_avrc_ct_register_callback(avrcCtCb), "esp_avrc_ct_register_callback");

  if (!btStep(esp_a2d_register_callback(a2dpCb), "esp_a2d_register_callback")) return false;
  if (!btStep(esp_a2d_source_init(), "esp_a2d_source_init")) return false;
  if (g_a2dDataCb) {
    if (!btStep(esp_a2d_source_register_data_callback(g_a2dDataCb),
                "esp_a2d_source_register_data_callback")) return false;
    Serial.println("[BT] A2DP 推流回调已注册");
  }

  btStep(esp_avrc_tg_init(), "esp_avrc_tg_init");
  btStep(esp_avrc_tg_register_callback(avrcTgCb), "esp_avrc_tg_register_callback");
  avrcTgSetup();

  // 纯经典模式: BLE 侧完全不初始化
  g_hidhReady = false;
  g_gattcIf   = GATT_IF_NONE;
  Serial.println("[BT] 经典蓝牙模式已启动 (不初始化 BLE 协议栈)");
  return true;
}

// ============================================================
// 13. 扫描轮转 (经典 inquiry ↔ BLE scan)
// ============================================================
static void startClassicInquiry() {
  if (g_discActive) return;
  esp_err_t e = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, CLS_INQ_LEN, 0);
  if (e != ESP_OK) {
    Serial.printf("[BT] 启动经典蓝牙扫描失败: %s\n", esp_err_to_name(e));
    g_clsAt = millis();   // 失败也要走完窗口, 避免死循环刷屏
    return;
  }
  g_clsAt = millis();
  Serial.println("\n[扫描] 经典蓝牙 inquiry 开始 (8s)…");
}

// ★ 2026-11-06: 发起扫描后 2 秒内不再发起。
//   esp_ble_gap_start_scanning() 同步返回 ESP_OK、但异步回调可能是 status=1
//   (控制器忙/射频没准备好)。这 2 秒里 g_bleScanning 还是 false, scanTick
//   每轮都会再调一次 → 实测 1 秒内连发 3 次 "扫描开始", 然后全是失败回调,
//   最终屏幕上什么都扫不到。
static unsigned long g_bleScanStartAt = 0;

static void startBleScan() {
  if (g_bleScanning) return;
  // ★★ 2026-10-22 修: BLE 连接中 / 链路已建立时**不能扫描** ★★
  //   BLE 控制器同时只能做一件事: 发起连接后 start_scanning 会返回 ESP_FAIL,
  if (g_bleConnecting || g_bleLinkUp) { g_bleAt = millis(); return; }
  // ★ 失败必须退避: 双模下经典 inquiry 与 BLE 扫描共存时 start_scanning 会
  //   返回 INVALID_STATE, 或在**异步回调**里报失败 (见 g_bleScanNextTryAt 注释);
  //   两条路共用一个退避时刻, 否则 scanTick 会无限重试 → 串口刷屏刷到失控。
  if (g_bleScanNextTryAt && (long)(millis() - g_bleScanNextTryAt) < 0) { g_bleAt = millis(); return; }
  if (g_bleScanStartAt && (uint32_t)(millis() - g_bleScanStartAt) < 2000UL) { g_bleAt = millis(); return; }
  g_bleScanStartAt = millis();
  esp_err_t e = esp_ble_gap_start_scanning(0);
  if (e != ESP_OK) {
    g_bleScanNextTryAt = millis() + 5000;      // 5s 内不再重试
    g_bleAt = millis();
    Serial.printf("[BLE] 启动扫描失败: %s (5s 后重试)\n", esp_err_to_name(e));
    return;
  }
  g_bleAt = millis();
  Serial.println("[扫描] BLE 扫描开始 (4s)…");
}

// 扫描轮转: 空闲态时按窗口时长在两种扫描之间切换
static void scanTick() {
  if (g_btState == BT_CONNECTING || g_btState == BT_CONNECTED) return;
  if (g_btState == BT_OFF) g_btState = BT_SCANNING;

  unsigned long now = millis();

  // ★★ 纯经典模式: 控制器没有 BLE 协议栈 → 只轮转经典 inquiry ★★
  //   (旧逻辑会在 8s 后 startBleScan(), 在 CLASSIC_BT 下必然失败并刷屏)
  if (g_ctrlClassicOnly) {
    if (g_discActive && now - g_clsAt >= CLS_SCAN_MS) {
      esp_bt_gap_cancel_discovery();
      g_discActive = false;
    }
    if (!g_discActive) { g_clsAt = now; startClassicInquiry(); }
    return;
  }

  if (g_discActive && now - g_clsAt >= CLS_SCAN_MS) {
    esp_bt_gap_cancel_discovery();
    g_discActive = false;
    g_bleAt = now;
    startBleScan();
    return;
  }
  if (g_bleScanning && now - g_bleAt >= BLE_SCAN_MS) {
    esp_ble_gap_stop_scanning();
    g_bleScanning = false;
    g_clsAt = now;
    startClassicInquiry();
    return;
  }
  if (!g_discActive && !g_bleScanning) {
    // 两个都没在跑 (刚开机 / 刚断开): 从经典蓝牙开始
    if (g_clsAt == 0 || now - g_clsAt >= CLS_SCAN_MS) { g_clsAt = now; startClassicInquiry(); }
    else                                              { g_bleAt = now; startBleScan(); }
  }
}

// ============================================================
// 14. 设备列表
// ============================================================
static void printDeviceList() {
  int n = g_devCount;
  Serial.println();
  Serial.printf("扫描到的蓝牙设备：%d 台 (经典蓝牙 8s / BLE 4s 交替扫描)\n", n);
  if (n == 0) {
    Serial.println("  (暂无, 请让翻页器进入配对/广播状态; 列表每 10s 刷新)");
  } else {
    Serial.println("  序号  类型   名称                            MAC                 RSSI");
    for (int i = 0; i < n; i++) {
      char mac[20]; fmtMac(g_devs[i].addr, mac, sizeof(mac));
      const char* mark = "";
      if (g_btState == BT_CONNECTED && addrEq(g_devs[i].addr, g_peerAddr)) mark = "  ← 已连接";
      else if (g_btState == BT_CONNECTING && addrEq(g_devs[i].addr, g_peerAddr)) mark = "  ← 连接中";
      Serial.printf("  [%2d]  %s  %-30s  %s  %4d%s\n", i + 1, radioName(g_devs[i].radio),
                    g_devs[i].hasName ? g_devs[i].name : "(未知设备)",
                    mac, (int)g_devs[i].rssi, mark);
    }
  }
  Serial.print("请输入设备序号连接 (l=重列 r=重扫 p<序号>=查服务 d=断开 s=统计 i=状态 h=帮助): ");
}

// ============================================================
// 14b. SDP 服务探测 —— 查清对端到底声明了哪些服务
// ------------------------------------------------------------
// 目的: 一开始只知道"它是个翻页器", 不知道该走经典 HID / AVRCP / BLE。
//   用 esp_bt_gap_get_remote_services() 拉一次对端 SDP 记录就能定下来:
//     · 有 0x1124 HID  且 无 0x110B → 是经典 HID 设备 (本框架连不了, 请走 BLE)
//     · 有 0x110B A2DP Sink        → 当前 A2DP+AVRCP 链路可用
//     · 两个都没有                  → 经典蓝牙这条路不通, 只能走 BLE
// ============================================================
static volatile bool g_probePending = false;

static void printProbeResult() {
  Serial.printf("[SDP] 状态: %s%s\n", probeStateText(g_probeState),
                g_probeName[0] ? "  " : "");
}

static void btProbeServices(int idx) {
  if (idx < 0 || idx >= g_devCount) { Serial.println("[SDP] 序号超出范围"); return; }

  // 未指定序号时: 有经典蓝牙条目就挑第一条
  if (idx < 0 || g_devs[idx].radio != RADIO_CLASSIC) {
    int k = -1;
    for (int i = 0; i < g_devCount; i++)
      if (g_devs[i].radio == RADIO_CLASSIC) { k = i; break; }
    if (k < 0) {
      Serial.println("[SDP] 列表里还没有经典蓝牙设备 (等一轮 8s 经典扫描, 或用 Ble 那条序号)");
      return;
    }
    if (idx >= 0)
      Serial.printf("[SDP] [%d] 是 BLE 条目 (无 SDP), 改用经典蓝牙 [%d]\n", idx + 1, k + 1);
    idx = k;
  }

  char mac[20]; fmtMac(g_devs[idx].addr, mac, sizeof(mac));
  snprintf(g_probeName, sizeof(g_probeName), "%s", g_devs[idx].hasName ? g_devs[idx].name : mac);
  g_probeState = 1;
  Serial.printf("[SDP] 正在查询 [%d] %s (%s) 的服务列表…\n", idx + 1, g_probeName, mac);

  if (g_discActive) { esp_bt_gap_cancel_discovery(); g_discActive = false; }
  esp_err_t e = esp_bt_gap_get_remote_services(g_devs[idx].addr);
  if (e != ESP_OK) {
    g_probeState = 3;
    Serial.printf("[SDP] 发起查询失败: %s (对端可能没上电/不在范围内)\n", esp_err_to_name(e));
  }
}

// ============================================================
// 15. 连接
// ============================================================
// ★ 按地址连接 —— 经典蓝牙 A2DP 只需要 BDA, **不要求对端在广播**。
//   这正是"回连耳机"的基础: 很多耳机断开后就不再广播了, 扫描列表里根本
//   发现不了它, 但我们记住地址就能直接建链。
static void btConnectAddr(const uint8_t* bda, Radio r, uint8_t addrType, const char* name) {
  // ★ 栈已被释放 (WiFi 腾内存) 时不要再发连接请求: 只会得到 ESP_ERR_INVALID_STATE
  if (!g_btReady || esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) {
    Serial.println("[BT] 蓝牙栈未就绪, 忽略本次连接请求");
    g_btState = BT_OFF;
    return;
  }

  // ★★ 2026-11-03 修复 "A2DP 一连上就 assert hash_map_set" ★★
  //   实测: [BT] ✅ 经典蓝牙已连接 → 紧接着
  //         assert failed: hash_map_set hash_map.c:129 (data != NULL) → 重启
  //   根因: 链路建立后 Bluedroid 还要为本次连接分配一批内部 RAM
  //   (btc_dev 的 hash_map / SDP 服务记录 / AVRCP + A2DP 通道), 内部堆见底时
  //   osi_malloc 返回 NULL, Bluedroid 直接 assert —— 上层**无法捕获**。
  //   所以"能不能连"必须先看内部堆: 不够就拒绝并让界面提示用户关掉 WiFi,
  //   绝不允许带着几 KB 余量去建链。
  //   阈值按链路类型分档:
  //     经典 A2DP: 24KB —— 建链后 Bluedroid 要分配 hash_map + SDP + AV/AVRCP 通道;
  //     BLE raw  : 12KB —— 只有 GATTC/L2CAP/服务发现, 需求小得多。
  //   统一用 24KB 会误杀"BLE 栈刚好起来、剩 18KB"的正常场景 (翻页器连不上)。
  {
    const uint32_t needConnHeap = (r == RADIO_BLE) ? 12000UL : 24000UL;
    const uint32_t heapNow = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (heapNow < needConnHeap) {
      Serial.printf("[BT] ⚠ 内部堆仅 %u 字节 (< %u, %s) → 放弃本次连接\n",
                    (unsigned)heapNow, (unsigned)needConnHeap,
                    (r == RADIO_BLE) ? "BLE" : "经典");
      Serial.println("[BT]   连接建立后协议栈还要分配 hash_map/SDP 记录, "
                     "内存不足会直接 assert 重启; 请先关闭 Wi-Fi 再试");
      g_btMemBlocked = true;
      g_btState = g_clsConn ? BT_CONNECTED : BT_SCANNING;
      return;
    }
    Serial.printf("[BT] 连接前内部堆 %u 字节 (连接后协议栈还要分配 hash_map/SDP)\n",
                  (unsigned)heapNow);
  }
  // ★★ 2026-10-21 内存约束: BT/BLE **不能共存** ★★
  //   可用内部 RAM 只有 ~384KB, 两类链路同时在线会挤爆。
  //   连接目标之前先把另一类断开, 并等状态落地 (最多 1.2s)。
  if (r == RADIO_BLE && g_clsConn) {
    Serial.println("[BT] 互斥: 先断开经典音频链路…");
    // ★ 2026-11-03: 经典链路的地址在 g_clsAddr —— g_peerAddr 此时已经被
    //   BLE 目标覆盖, 拿它去断 A2DP 会断错/断不掉。
    esp_a2d_source_disconnect(g_clsAddr[0] ? g_clsAddr : g_peerAddr);
    const uint32_t t0 = millis();
    while (g_clsConn && (uint32_t)(millis() - t0) < 1200UL) delay(20);
  } else if (r == RADIO_CLASSIC && g_bleConn) {
    Serial.println("[BT] 互斥: 先断开 BLE 链路…");
    if (g_gattcIf != GATT_IF_NONE && g_connId != 0xFFFF) esp_ble_gattc_close(g_gattcIf, g_connId);
    const uint32_t t0 = millis();
    while (g_bleConn && (uint32_t)(millis() - t0) < 1200UL) delay(20);
  }

  char mac[20]; fmtMac(bda, mac, sizeof(mac));
  memcpy(g_peerAddr, bda, 6);
  g_peerAddrType = addrType;
  g_connRadio = r;
  snprintf(g_peerName, sizeof(g_peerName), "%s", (name && name[0]) ? name : mac);
  g_prevKey = 0;
  g_connDone = false;
  g_timeoutWarned = 0;
  g_bonded = false;
  g_cacheCleaned = 0;
  g_hidOpenTries = 0;
  g_bleLinkUp = false;
  g_btState = BT_CONNECTING;
  g_connAt = millis();

  if (r == RADIO_BLE) {
    // ★★ 2026-10-22: 手动/回连并发保护 ★★
    //   用户手动点连接时, 回连流程可能刚发起过一次链路 (g_bleConnecting=true)。
    //   两个连接请求同时挂在控制器上 → 前一个被取消 (reason 256)、后一个
    //   也可能失败。这里先取消旧的尝试, 让新请求独占控制器。
    if (g_bleConnecting || g_bleLinkUp) {
      Serial.println("[BLE] 取消上一次连接尝试 (新连接优先)");
      if (g_gattcIf != GATT_IF_NONE) esp_ble_gattc_close(g_gattcIf, g_connId);
      g_bleConnecting = false;
      g_bleLinkUp     = false;
      g_connDone      = false;
      delay(120);
    }
    // ★ 共存: BLE 用自己的 connecting 标志; 经典已连时不要覆盖 g_btState
    g_bleConnecting = true;
    if (g_clsConn) g_btState = BT_CONNECTED;   // 耳机仍连着, 界面状态不降级
    // ---- BLE: 先彻底停掉扫描 (等 STOP 完成事件), 再由主循环发起连接 ----
    // 不能在扫描还没停干净时就开链路: 实测会收到两次 CONNECT_EVT,
    // HID Host 会因为"设备还没登记"而报 OPEN received for unknown device。
    g_onClassic = false;
    // ★ 每次新连接都清掉上一次的 raw 状态 (否则会沿用旧句柄/旧订阅掩码)
    g_rawMode        = false;
    g_rawAwaitSearch = false;
    g_rawRetryN      = 0;
    memset(g_rawHandleMask, 0, sizeof(g_rawHandleMask));
    Serial.printf("[BLE] 正在连接 %s (%s, addr_type=%d)…\n", g_peerName, mac, (int)addrType);
    if (g_discActive) { esp_bt_gap_cancel_discovery(); g_discActive = false; }
    if (g_bleScanning) {
      g_scanStopWait = true;
      esp_ble_gap_stop_scanning();
    } else {
      g_bleWantConnect = true;   // 扫描已停, 直接连
    }
  } else {
    // ---- 经典蓝牙: A2DP Source 建链 (与旧固件一致) ----
    g_onClassic = true;
    if (g_discActive) esp_bt_gap_cancel_discovery();
    Serial.printf("[BT] 正在连接 %s (%s)…\n", g_peerName, mac);
    esp_err_t e = esp_a2d_source_connect((uint8_t*)bda);
    if (e != ESP_OK) {
      Serial.printf("[BT] 发起连接失败: %s\n", esp_err_to_name(e));
      g_btState = BT_SCANNING;
      startClassicInquiry();
    }
  }
}

static void btConnectTo(int idx) {
  if (idx < 0 || idx >= g_devCount) { Serial.println("[BT] 序号超出范围"); return; }
  const BtDev& d = g_devs[idx];
  char mac[20]; fmtMac(d.addr, mac, sizeof(mac));
  Serial.printf("[BT] 连接 [%d] %s (%s)\n", idx + 1, d.hasName ? d.name : mac, mac);
  if (d.radio == RADIO_CLASSIC)
    Serial.println("[BT] 提示: 若对端不是音频/AVRCP 设备, A2DP 可能失败; 按键仍由 AVRCP 通道上报");
  btConnectAddr(d.addr, d.radio, d.addrType, d.hasName ? d.name : nullptr);
}

// ============================================================
// 16. ★ 记住上次连上的音频设备 + 主动回连
// ------------------------------------------------------------
//   需求背景: 连上某个耳机后一旦断开, 耳机就不再广播了 —— 扫描列表里找不到它,
//   只能由我们**按地址主动去连**。所以: 连上时把地址存 NVS, 断开后定时重试,
//   进入蓝牙页时也直接尝试回连。
// ============================================================
#define BT_PEER_NS          "liware"
// ★★ 2026-10-19: 回连设备从 1 台扩到 3 台 (按最近连接顺序滚动保存) ★★
//   新格式是 3 条定长记录的 blob; 旧版单设备 key 仍能读出来, 自动迁移成第 1 条。
#define BT_PEERS_KEY        "btpeers"         // 3 × sizeof(BtPeerRec) = 192 字节
#define BT_BLE_PEERS_KEY    "blepeers"        // ★ BLE 翻页器回连列表 (与耳机列表分开存)
#define BT_PEER_KEY         "btpeer"          // (旧版) 6 字节地址
#define BT_PEER_RADIO_KEY   "btpeerradio"
#define BT_PEER_TYPE_KEY    "btpeertype"
#define BT_PEER_NAME_KEY    "btpeername"
#define BT_PEER_MAX         3                 // ★ 最多记 3 台
#define BT_RECONNECT_PER_DEVICE 4             // ★ 每台设备最多主动重试几次 (按需求: 4 次)
#define BT_RECONNECT_GAP_MS 6000UL            // 每次重试间隔
// ★ 单次尝试的超时: 万一对端不给 A2DP 断开事件, 状态会永远卡在 CONNECTING,
//   重试计数就再也不会前进 (日志里"一直 1/12"的另一种死法)。
#define BT_RECONNECT_TRY_MS 20000UL

// 一条回连记录 (定长 64 字节: 6 + 1 + 1 + 56)
struct BtPeerRec {
  uint8_t addr[6];
  uint8_t type;
  uint8_t radio;          // Radio 枚举值
  char    name[56];
};

static BtPeerRec g_peers[BT_PEER_MAX];    // [0] = 最近连上的那台
static int       g_peerN = 0;             // 有效条数 (0..BT_PEER_MAX)

// ★★ BLE 翻页器的回连列表 —— 与经典蓝牙耳机列表**完全分开** (需求 2026-10-20) ★★
//   耳机回连靠 A2DP 地址; 翻页器回连靠 BLE 地址 + addr_type。两者混在一起时,
//   "删除某台回连设备"会误删另一类记录, 所以用独立数组 + 独立 NVS key 存。
static BtPeerRec g_blePeers[BT_PEER_MAX];
static int       g_blePeerN = 0;
// 纯 BLE 连接页: 只允许回连 BLE 列表 (由 BtGui 设置)
static bool      g_reconnBleOnly = false;
// ★ 开机自动回连专用: 即使处于双模, 也**只试 BLE 列表**, 不主动连 BT 设备
//   (2026-10-21 需求: 翻页器要随时可用, 但不能因为开机就把耳机链路抢起来)
static bool      g_reconnOnlyBle = false;

// 兼容字段: 始终同步成"最近连上的那台" (= g_peers[0]), 老代码还在用
static uint8_t  g_savedPeerAddr[6]  = { 0 };
static uint8_t  g_savedPeerType     = 0;
static Radio    g_savedPeerRadio    = RADIO_CLASSIC;
static char     g_savedPeerName[64] = { 0 };
static bool     g_savedPeerValid    = false;
static bool     g_reconnArmed       = false;      // true = 未连接时自动回连
static uint8_t  g_reconnTries       = 0;
// ★ 每台设备的独立尝试计数: [0] = 经典列表, [1] = BLE 列表
//   按需求: 每台 4 次就够了 (旧设计是总数 12 次, 设备少时白白多试很多轮)
static uint8_t  g_peerTry[2][BT_PEER_MAX] = {};
// ★★ 2026-11-20: 暂停"发起新的回连" (音乐模式下由 main 置位) ★★
//   为什么需要: 音乐模式下 ac::ensureTasks() 刚吃掉 20KB 内部 RAM (解码栈 16KB +
//   预读栈 4KB), 而回连每尝试一次还要 SDP/hash_map 的几 KB。两者叠加实测把内部堆
//   压到 15196 字节, 低于经典蓝牙建链所需的 24KB → 回连被内存闸门挡下, 4 次全废。
//   注意: 只挡"发起新连接", **不挡连接超时收尾** —— 那个分支必须继续跑,
//   否则一次进行中的尝试会永远卡在 BT_CONNECTING。
static bool     g_reconnPaused      = false;
static uint32_t g_reconnNextAt      = 0;
static uint32_t g_reconnTryAt       = 0;          // 本次尝试的起始时刻 (超时用)

// 由主循环按"当前是否在音乐上下文"设置; 幂等, 每轮调一次即可。
static void btReconnectPause(bool on) { g_reconnPaused = on; }

static bool btPeerAddrZero(const uint8_t* a) {
  for (int i = 0; i < 6; i++) if (a[i]) return false;
  return true;
}

// 把 g_peers[0] 同步到兼容字段 (老代码只认这三样)
static void btPeerSyncLegacy() {
  if (g_peerN <= 0) {
    g_savedPeerValid = false;
    memset(g_savedPeerAddr, 0, 6);
    g_savedPeerName[0] = 0;
    return;
  }
  memcpy(g_savedPeerAddr, g_peers[0].addr, 6);
  g_savedPeerRadio = (Radio)g_peers[0].radio;
  g_savedPeerType  = g_peers[0].type;
  snprintf(g_savedPeerName, sizeof(g_savedPeerName), "%s", g_peers[0].name);
  g_savedPeerValid = true;
}

static void btPeersSave() {
  Preferences p;
  if (!p.begin(BT_PEER_NS, false)) return;
  p.putBytes(BT_PEERS_KEY, g_peers, sizeof(BtPeerRec) * BT_PEER_MAX);
  p.putBytes(BT_BLE_PEERS_KEY, g_blePeers, sizeof(BtPeerRec) * BT_PEER_MAX);
  p.end();
}

// ---- 回连列表访问器 (给"回连设备管理页"用) ----
//   ble = false → 经典蓝牙耳机列表; true → BLE 翻页器列表
static inline int btPeerCount(bool ble) { return ble ? g_blePeerN : g_peerN; }
static inline int btPeerCountAll()      { return g_peerN + g_blePeerN; }
static inline const BtPeerRec* btPeerAt(bool ble, int i) {
  if (i < 0) return nullptr;
  if (ble)  return (i < g_blePeerN) ? &g_blePeers[i] : nullptr;
  return (i < g_peerN) ? &g_peers[i] : nullptr;
}
// 合并顺序: 先 BT 后 BLE (管理页/回连轮转都用这个顺序)
static inline const BtPeerRec* btPeerAtAll(int i, bool& ble) {
  if (i < 0) return nullptr;
  if (i < g_peerN) { ble = false; return &g_peers[i]; }
  i -= g_peerN;
  if (i < g_blePeerN) { ble = true; return &g_blePeers[i]; }
  return nullptr;
}

// 回连轮转用: 纯 BLE 页只看 BLE 列表; 双模页 BT + BLE 都试
//   ★ g_reconnOnlyBle = 开机自动回连: 双模也只试 BLE 那半
static inline bool btReconnUseBleOnly() {
  return g_reconnBleOnly || g_reconnOnlyBle;
}
static inline int btPeerReconnTotal() {
  return btReconnUseBleOnly() ? g_blePeerN : (g_peerN + g_blePeerN);
}
static inline const BtPeerRec* btPeerReconnAt(int i) {
  if (!btReconnUseBleOnly()) { bool b = false; return btPeerAtAll(i, b); }
  return (i >= 0 && i < g_blePeerN) ? &g_blePeers[i] : nullptr;
}

static void btPeerLoad() {
  Preferences p;
  if (!p.begin(BT_PEER_NS, true)) return;

  const size_t want = sizeof(BtPeerRec) * BT_PEER_MAX;
  BtPeerRec raw[BT_PEER_MAX];
  memset(raw, 0, sizeof(raw));
  memset(g_peers, 0, sizeof(g_peers));
  memset(g_blePeers, 0, sizeof(g_blePeers));
  g_peerN    = 0;
  g_blePeerN = 0;

  // ---- 旧 "btpeers" (可能混着经典耳机 + BLE 翻页器) → 按 radio 分流 ----
  //   ★ 先 isKey() 再 getBytesLength(): 直接查长度会在 key 不存在时
  //     打印 "nvs_get_blob len fail: ... NOT_FOUND" 的 ERROR 噪音。
  if (p.isKey(BT_PEERS_KEY) && p.getBytesLength(BT_PEERS_KEY) == (int)want) {
    p.getBytes(BT_PEERS_KEY, raw, want);
    for (int i = 0; i < BT_PEER_MAX; i++) {
      if (btPeerAddrZero(raw[i].addr)) continue;
      if ((Radio)raw[i].radio == RADIO_BLE) {
        if (g_blePeerN < BT_PEER_MAX) g_blePeers[g_blePeerN++] = raw[i];
      } else {
        if (g_peerN < BT_PEER_MAX) g_peers[g_peerN++] = raw[i];
      }
    }
  } else if (p.isKey(BT_PEER_KEY) && p.getBytesLength(BT_PEER_KEY) == 6) {
    BtPeerRec old;
    memset(&old, 0, sizeof(old));
    p.getBytes(BT_PEER_KEY, old.addr, 6);
    old.radio = (uint8_t)p.getUChar(BT_PEER_RADIO_KEY, RADIO_CLASSIC);
    old.type  = p.getUChar(BT_PEER_TYPE_KEY, 0);
    p.getString(BT_PEER_NAME_KEY, old.name, sizeof(old.name));
    if ((Radio)old.radio == RADIO_BLE) g_blePeers[g_blePeerN++] = old;
    else                               g_peers[g_peerN++]     = old;
    Serial.println("[回连] 迁移旧版单设备记录");
  }

  // ---- 独立的 BLE 翻页器列表 (同地址去重) ----
  if (p.isKey(BT_BLE_PEERS_KEY) && p.getBytesLength(BT_BLE_PEERS_KEY) == (int)want) {
    BtPeerRec bp[BT_PEER_MAX];
    memset(bp, 0, sizeof(bp));
    p.getBytes(BT_BLE_PEERS_KEY, bp, want);
    for (int i = 0; i < BT_PEER_MAX; i++) {
      if (btPeerAddrZero(bp[i].addr)) continue;
      bool dup = false;
      for (int j = 0; j < g_blePeerN; j++)
        if (!memcmp(g_blePeers[j].addr, bp[i].addr, 6)) { dup = true; break; }
      if (!dup && g_blePeerN < BT_PEER_MAX) g_blePeers[g_blePeerN++] = bp[i];
    }
  }
  p.end();

  btPeerSyncLegacy();
  for (int i = 0; i < g_peerN; i++)
    Serial.printf("[回连] BT  #%d: %s (%02X:%02X:%02X:%02X:%02X:%02X)\n",
                  i + 1, g_peers[i].name[0] ? g_peers[i].name : "(无名)",
                  g_peers[i].addr[0], g_peers[i].addr[1], g_peers[i].addr[2],
                  g_peers[i].addr[3], g_peers[i].addr[4], g_peers[i].addr[5]);
  for (int i = 0; i < g_blePeerN; i++)
    Serial.printf("[回连] BLE #%d: %s (%02X:%02X:%02X:%02X:%02X:%02X)\n",
                  i + 1, g_blePeers[i].name[0] ? g_blePeers[i].name : "(无名)",
                  g_blePeers[i].addr[0], g_blePeers[i].addr[1], g_blePeers[i].addr[2],
                  g_blePeers[i].addr[3], g_blePeers[i].addr[4], g_blePeers[i].addr[5]);
}

// 连接成功时由事件回调置位 → 主循环落盘 (在蓝牙回调里写 NVS 会阻塞协议栈)
//   ★ 插到最前; 已存在则先移除 (去重); 超过 3 台丢掉最旧的那条 (滚动保存)
static void btPeerSaveTick() {
  if (!g_peerSavePending) return;
  g_peerSavePending = false;

  BtPeerRec rec;
  memset(&rec, 0, sizeof(rec));
  memcpy(rec.addr, g_peerAddr, 6);
  rec.type  = g_peerAddrType;
  rec.radio = (uint8_t)g_connRadio;
  snprintf(rec.name, sizeof(rec.name), "%s", g_peerName);

  // ★ 按连接类型分流: 经典耳机 / BLE 翻页器各存各的列表 (需求 2026-10-20)
  const bool  ble = (g_connRadio == RADIO_BLE);
  BtPeerRec* arr  = ble ? g_blePeers : g_peers;
  int&        cnt = ble ? g_blePeerN : g_peerN;

  // 去重 (同地址只留一条)
  int w = 0;
  for (int i = 0; i < cnt; i++)
    if (memcmp(arr[i].addr, rec.addr, 6) != 0) arr[w++] = arr[i];

  // 新的放最前, 旧的往后挤
  const int top = (w < BT_PEER_MAX) ? w : (BT_PEER_MAX - 1);
  for (int i = top; i > 0; i--) arr[i] = arr[i - 1];
  arr[0] = rec;
  cnt = (w + 1 <= BT_PEER_MAX) ? (w + 1) : BT_PEER_MAX;

  btPeersSave();
  if (!ble) btPeerSyncLegacy();       // 兼容字段只跟踪经典耳机
  Serial.printf("[回连] 已记住本次 %s 设备: %s (共 %d 台)\n",
                ble ? "BLE" : "BT", rec.name, cnt);
}

// ★ 清除所有回连设备 + 解除已配对 (两个列表都清)
static void btPeerClearAll() {
  uint8_t addrs[BT_PEER_MAX * 2][6];
  int addrN = 0;
  for (int i = 0; i < g_peerN; i++)    memcpy(addrs[addrN++], g_peers[i].addr, 6);
  for (int i = 0; i < g_blePeerN; i++) memcpy(addrs[addrN++], g_blePeers[i].addr, 6);

  const int n = g_peerN + g_blePeerN;
  g_peerN    = 0;
  g_blePeerN = 0;
  memset(g_peers, 0, sizeof(g_peers));
  memset(g_blePeers, 0, sizeof(g_blePeers));
  g_reconnArmed  = false;
  g_reconnTries  = 0;
  g_reconnTryAt  = 0;
  btPeerSyncLegacy();

  Preferences p;
  if (p.begin(BT_PEER_NS, false)) {
    p.remove(BT_PEERS_KEY);
    p.remove(BT_BLE_PEERS_KEY);
    p.remove(BT_PEER_KEY);
    p.end();
  }

  // 解除配对 (按记录里的地址; 尽量删, 失败不影响"以后不再自动回连")
  int unbound = 0;
  for (int i = 0; i < addrN; i++) {
    if (btPeerAddrZero(addrs[i])) continue;
    if (esp_bt_gap_remove_bond_device(addrs[i]) == ESP_OK) unbound++;
    esp_ble_remove_bond_device(addrs[i]);
  }
  Serial.printf("[回连] 已清除 %d 条回连记录, 解除 %d 个配对\n", n, unbound);
}

// ★ 删除单台回连设备 (管理页点击): 不再自动回连 + 解除配对
//   ble = true → BLE 翻页器列表; false → 经典耳机列表
static void btPeerDelete(bool ble, int idx) {
  BtPeerRec* arr = ble ? g_blePeers : g_peers;
  int&       cnt = ble ? g_blePeerN : g_peerN;
  if (idx < 0 || idx >= cnt) return;

  uint8_t addr[6];
  memcpy(addr, arr[idx].addr, 6);
  char nm[56];
  snprintf(nm, sizeof(nm), "%s", arr[idx].name[0] ? arr[idx].name : "(无名)");

  for (int i = idx; i < cnt - 1; i++) arr[i] = arr[i + 1];
  cnt--;
  memset(&arr[cnt], 0, sizeof(BtPeerRec));

  btPeersSave();
  if (!ble) btPeerSyncLegacy();
  // 重置轮转计数, 免得回连状态机还指着刚删掉的那条
  g_reconnTries = 0;
  g_reconnTryAt = 0;

  // 解除该设备的配对 (经典/LE 两套 API 都试, 失败不影响记录已删)
  esp_bt_gap_remove_bond_device(addr);
  esp_ble_remove_bond_device(addr);

  Serial.printf("[回连] 已删除 %s 设备: %s (剩余 %d 台)\n",
                ble ? "BLE" : "BT", nm, cnt);
}

// 武装 / 解除"断开后自动回连" (用户主动断开时解除, 免得刚断就又连回去)
static void btReconnectArm(bool on) {
  g_reconnArmed  = on;
  g_reconnTries  = 0;
  memset(g_peerTry, 0, sizeof(g_peerTry));   // ★ 每次武装重新计数 (每台 4 次)
  g_reconnTryAt  = 0;
  g_reconnNextAt = millis() + BT_RECONNECT_GAP_MS;
}

// 对端主动断开 (翻页器省电/超距) → 重新武装并快速回连。
//   ★ 只由 DISCONNECT_EVT 在"曾经连上、且不是用户主动断开"时调用。
static void btReconnectOnPeerDisconnect() {
  if (!g_btReady) return;
  if (g_clsConn) return;                      // 经典链路还在, 不抢
  if (g_blePeerN <= 0 && g_peerN <= 0) return;  // 没有保存过回连设备
  g_reconnArmed  = true;
  g_reconnTries  = 0;
  memset(g_peerTry, 0, sizeof(g_peerTry));
  g_reconnTryAt  = 0;
  g_reconnNextAt = millis() + 800;            // 0.8s 后开始回连 (别立刻打对端)
  Serial.println("[回连] 对端断开 → 重新武装自动回连");
}

// 主循环调: 未连接且已武装 → 按地址主动去连 (耳机不广播也能连上)
//   ★ 最多 3 台设备轮流尝试, 每台 BT_RECONNECT_PER_DEVICE (4) 次
static void btReconnectTick() {
  if (!g_reconnArmed) return;
  // ★ 已连上: 保持武装**但不清除** —— 对端断链后要能自动回连 (2026-10-22 修)
  if (g_clsConn || g_bleConn) return;
  if (g_btState == BT_OFF) return;                        // 蓝牙栈还没起来

  // ---- 正在连接: 只做超时兜底 (BLE 用 g_bleConnecting, 经典用 g_btState) ----
  if (g_bleConnecting || g_btState == BT_CONNECTING) {
    if (g_reconnTryAt && (uint32_t)(millis() - g_reconnTryAt) < BT_RECONNECT_TRY_MS) return;
    Serial.printf("[回连] 本次尝试超过 %lu 秒没结果 → 记为一次失败\n",
                  (unsigned long)(BT_RECONNECT_TRY_MS / 1000));
    // ★★ 2026-11-02 修: 超时 ≠ 链路没了 ★★
    //   deinit (链路已建立但订阅没完成 / open 还在 pending) → Core0 panic。
    //   这里先把底层链路关掉 / 取消; 由 DISCONNECT 事件负责把 conn_id 收尾。
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
      if (g_gattcIf != GATT_IF_NONE && g_connId != 0xFFFF) {
        Serial.printf("[BLE] 超时收尾: 关闭链路 conn_id=%u\n", (unsigned)g_connId);
        esp_ble_gattc_close(g_gattcIf, g_connId);
      } else if (g_bleOpenPending) {
        Serial.println("[BLE] 超时收尾: 取消还在建立中的链路");
        esp_ble_gap_disconnect(g_peerAddr);
      }
    }
    g_bleConnecting = false;
    g_bleLinkUp     = false;
    g_btState       = g_clsConn ? BT_CONNECTED : BT_SCANNING;
    g_connDone      = false;
    // ★ 本轮已有结果: 若升级在挂起, 立刻让位 —— 不要马上发下一次连接
    if (g_pendingUpgrade) return;
  }

  if (millis() < g_reconnNextAt) return;

  // ★ 2026-11-20: 音乐上下文里暂停"发起新的回连" (原因见 g_reconnPaused)。
  //   位置在超时收尾之后、挑候选之前: 进行中的尝试照常收尾, 只是不再发起新的。
  if (g_reconnPaused) return;

  // ★ 升级挂起中: 在下一次回连尝试开始前, 把控制权交给 btUpgradeTick()
  if (g_pendingUpgrade) return;

  // ★★ 2026-10-21 共存: 只给"还没连上的类别"挑候选 ★★
  //   耳机(A2DP)与翻页器(BLE)是两条独立链路: 任一已连就不再重复连它,
  //   另一类继续按列表轮转 —— 这样最终可以两类同时在线。
  struct Cand { uint8_t idx; uint8_t ble; };
  Cand cand[BT_PEER_MAX * 2];
  int  cn = 0;
  const int cap = (int)(sizeof(cand) / sizeof(cand[0]));
  const bool allowBt  = !g_clsConn && !g_reconnBleOnly && !g_reconnOnlyBle;
  // ★ 双模页优先经典: 经典还没连上时先不试 BLE (等耳机连上后再回连翻页器)
  const bool preferBt = g_reconnPreferBt && !g_clsConn;
  const bool allowBle = !g_bleConn && !preferBt;
  if (allowBt)
    for (int i = 0; i < g_peerN && cn < cap; i++) {
      if (g_peerTry[0][i] >= BT_RECONNECT_PER_DEVICE) continue;   // 这台已试满 4 次
      cand[cn].idx = (uint8_t)i; cand[cn].ble = 0; cn++;
    }
  if (allowBle)
    for (int i = 0; i < g_blePeerN && cn < cap; i++) {
      if (g_peerTry[1][i] >= BT_RECONNECT_PER_DEVICE) continue;
      cand[cn].idx = (uint8_t)i; cand[cn].ble = 1; cn++;
    }

  if (cn == 0) {
    Serial.println("[回连] 没有待重试的设备 (已连上 / 每台都试满 4 次) → 停止自动回连");
    g_reconnArmed = false;
    // ★ 2026-10-28: "真的试过却全失败"才通知 (开机时列表为空不该触发)
    //   g_reconnTries > 0 表示本次武装后至少发起过一次连接尝试。
    if (g_reconnTries > 0 && g_reconnDeadHook) {
      Serial.println("[回连] ★ 4 次回连全部失败 → 通知主程序");
      g_reconnDeadHook();
    }
    return;
  }

  const Cand& c = cand[(uint32_t)g_reconnTries % (uint32_t)cn];
  const BtPeerRec* pr = c.ble ? &g_blePeers[c.idx] : &g_peers[c.idx];

  g_reconnTries++;
  g_peerTry[c.ble][c.idx]++;
  g_reconnTryAt  = millis();
  g_reconnNextAt = millis() + BT_RECONNECT_GAP_MS;
  Serial.printf("[回连] %s 第 %u/%u 次 → %s…\n",
                c.ble ? "BLE" : "BT",
                (unsigned)g_peerTry[c.ble][c.idx], (unsigned)BT_RECONNECT_PER_DEVICE,
                pr->name[0] ? pr->name : "(无名)");
  btConnectAddr(pr->addr, (Radio)pr->radio, pr->type, pr->name);
}

static void btDisconnect() {
  g_disconnectByUser = true;      // ★ 标记: 这次断开是用户主动的, 不回连
  // ★ 栈已被释放时不要再发 disconnect 请求 (a2d/gattc 都已 deinit)
  if (!g_btReady) {
    Serial.println("[BT] 蓝牙栈未就绪, 忽略断开请求");
    g_btState = BT_OFF;
    return;
  }
  if (g_connRadio == RADIO_BLE) {
    if (g_hidDev && esp_hidh_dev_exists(g_hidDev)) {
      esp_hidh_dev_close(g_hidDev);
      Serial.println("[BLE] 已请求关闭 HID 设备");
    } else if (g_gattcIf != GATT_IF_NONE) {
      // ★ 2026-11-03: 这里原来传 0xFFFF —— 不是合法 conn_id, esp_ble_gattc_close
      //   再连接就撞 "两个连接请求打架 (reason 256/2)".
      //   有真实 conn_id 就用它; 只有 pending 建链时才用 gap_disconnect 取消。
      if (g_connId != 0xFFFF) {
        esp_ble_gattc_close(g_gattcIf, g_connId);
        Serial.println("[BLE] 已请求断开");
      } else if (g_bleOpenPending) {
        esp_ble_gap_disconnect(g_peerAddr);
        Serial.println("[BLE] 已请求取消建链");
      } else {
        Serial.println("[BLE] 没有可断开的链路");
      }
    }
    g_bleConn       = false;
    g_bleConnecting = false;
  } else {
    // ★★ 2026-10-21 修复: BLE-only 栈下关 BT 开关 → Core 0 LoadProhibited ★★
    //   日志: "[GUI] 经典蓝牙已关闭 → 断开链路"; "[BT] 已请求断开" 后立刻 panic。
    //   根因: BLE-only 初始化**没有 A2DP**, 而 g_connRadio 默认是 CLASSIC,
    //   这里无条件调 esp_a2d_source_disconnect() → 访问空的 a2dp 结构 (EXCVADDR=0xc)。
    //   只有真存在经典链路 (已连 / 连接中) 时才需要发断开请求。
    if (g_clsConn || g_btState == BT_CONNECTED || g_btState == BT_CONNECTING) {
      // ★ 2026-11-03: 同上, 经典链路要用自己的地址 (g_peerAddr 可能已被 BLE 覆盖)
      esp_a2d_source_disconnect(g_clsAddr[0] ? g_clsAddr : g_peerAddr);
    }
    g_clsConn = false;
    Serial.println("[BT] 已请求断开");
  }
  g_hidDev = nullptr;
  g_bleLinkUp = false;
  g_bleWantConnect = false;
  g_scanStopWait = false;
  // ★ 共存: 断了哪类就只降哪类, 另一类还在就连着
  g_btState = g_clsConn ? BT_CONNECTED : BT_SCANNING;
  g_connDone = false;
  ptKeyReleaseAll();
  btReconnectArm(false);        // ★ 用户主动断开 → 解除自动回连 (别刚断就又连回去)
}

// ============================================================
// 17. ★ BLE 连接 / 原始订阅流程 (主循环调用) —— 2026-10-20 新增
// ------------------------------------------------------------
// 从 modules/BTremote 移植: 这些 API (esp_ble_gattc_open / search_service)
// 内部会等 GATTC 回调, 在 BTC 回调任务里调会把蓝牙栈卡死, 只能放主循环。
//
// ★ 翻页器走 **raw 原始订阅**, 不启用 esp_hidh:
//   实测这类摇杆翻页器的 HID 报告映射解析会失败
//   ("hid_report_map malloc failed" → 不会订阅任何报告);
//   而 esp_hidh_init() 在双模 + WiFi 的内存条件下还会长时间不返回。
//   raw 订阅只需要 GATT 层的 NOTIFY, 正好对应模块里已验证的 7 字节摇杆协议
//   (见 gattcCb 的 NOTIFY 分支)。
// ============================================================
static void btBleTick() {
  if (!g_btReady) return;
  const uint32_t now = millis();

  // ① 扫描停干净后发起物理链路
  if (g_bleWantConnect && g_bleConnecting) {
    g_bleWantConnect = false;
    if (g_gattcIf == GATT_IF_NONE) {
      Serial.println("[BLE] ⚠ GATTC 尚未注册完成, 跳过本次连接");
      g_bleConnecting = false;
      g_btState = g_clsConn ? BT_CONNECTED : BT_SCANNING;
    } else {
      // ★ 2026-11-02: 从发起 open 到 CONNECT/DISCONNECT 之间都算"底层未收尾"。
      //   拆栈前必须看到它落地, 否则 deinit 时 controller 里还挂着
      //   LE create-connection → BTC 访问已释放的链路 → Core0 panic (0x6c)。
      g_bleOpenPending = true;
      esp_err_t e = esp_ble_gattc_open(g_gattcIf, g_peerAddr,
                                       (esp_ble_addr_type_t)g_peerAddrType, true);
      Serial.printf("[BLE] 发起链路: %s\n", esp_err_to_name(e));
      if (e != ESP_OK) {
        g_bleOpenPending = false;
        g_bleConnecting = false;
        g_btState = g_clsConn ? BT_CONNECTED : BT_SCANNING;
      }
    }
  }

  // ② 链路建立 → 请求加密 → 交给 HID Host / 原始订阅
  if (g_bleLinkUp && !g_onClassic && g_bleConnecting) {
    if (g_hidOpenTries == 0) {
      g_hidOpenTries++;
      g_linkUpAt = now;
      esp_err_t e = esp_ble_set_encryption(g_peerAddr, ESP_BLE_SEC_ENCRYPT);
      Serial.printf("[BLE] 请求配对加密: %s\n", esp_err_to_name(e));
      delay(150);                    // 给配对/加密一点时间, 再发现服务
    } else if (g_hidOpenTries == 1 && (g_bonded || (now - g_linkUpAt) > 2500UL)) {
      g_hidOpenTries++;
#if BT_ENABLE_HIDH
      Serial.println("[BLE] 把设备交给 HID Host…");
      g_hidDev = esp_hidh_dev_open(g_peerAddr, ESP_HID_TRANSPORT_BLE, g_peerAddrType);
      if (!g_hidDev) {
        Serial.println("[BLE] ⚠ esp_hidh_dev_open 未返回句柄 → 改走原始订阅");
        g_rawMode        = true;
        g_rawAwaitSearch = true;
        esp_ble_gattc_search_service(g_gattcIf, g_connId, nullptr);
      }
#else
      // ★ 摇杆翻页器: 报告映射解析本来就会失败, 直接原始订阅最稳
      Serial.println("[BLE] 交给原始订阅 (摇杆翻页器, 跳过 esp_hidh)");
      g_rawMode        = true;
      g_rawAwaitSearch = true;
      esp_err_t se = esp_ble_gattc_search_service(g_gattcIf, g_connId, nullptr);
      Serial.printf("[BLE] 服务发现: %s\n", esp_err_to_name(se));
#endif
    }
  }

  // ③ 连接超时诊断 (每次连接只提示一次)
  if (g_bleConnecting && !g_connDone &&
      g_timeoutWarned == 0 && (now - g_connAt) >= BT_RECONNECT_TRY_MS) {
    g_timeoutWarned = 1;
    Serial.println("[BLE] ⚠ 20s 内没完成服务订阅: 对端可能不是 HID 翻页器, 或配对/加密未完成");
  }
}


#endif  // BTCORE_H
