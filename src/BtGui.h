// ============================================================
// LiwareElectron Gen1 Standard — 蓝牙栈的 GUI 适配层 (BtGui)
// ------------------------------------------------------------
// 依赖 BtCore.h (从 modules/BTremote 整段提取的蓝牙栈), 必须在它之后 include。
// 本文件只做三件事:
//   1) 把蓝牙栈启停包装成 GUI 能调的形式 (含「仅 BLE」模式)
//   2) 提供按 RSSI 从强到弱排序的显示顺序 (索引数组, 不动 g_devs 本身)
//   3) 连接状态 / 连接失败的查询
//
// ★ 两种工作模式:
//     双模 (默认) —— 控制器 BTDM, 经典 inquiry 与 BLE 扫描交替 (8s / 4s)
//     仅 BLE      —— 控制器只开 BLE, **不初始化经典蓝牙、不发起 inquiry**,
//                    列表里也不会出现经典蓝牙设备 (给蓝牙翻页器等纯 BLE 设备用)
// ============================================================
#ifndef BTGUI_H
#define BTGUI_H

#include "BtCore.h"

// ★★ 2026-11-05: BLE-only 栈不能走 esp_bt_controller_deinit() (实测 100% 死机)。
//   这两个函数定义在 main.cpp (要写 NVS / 存阅读进度), 这里只做声明。
#define BT_BOOT_TO_MAIN     0
#define BT_BOOT_TO_BTPAGE   1
#define BT_BOOT_TO_BLEPAGE  2
static void btRebootWithTarget(const char* why, uint8_t toPage);
static bool btRebootIfBleStack(const char* why, uint8_t toPage);
// 专用于"切到经典蓝牙页": 会额外记下"是否来自音乐引导流程", 复位后沿用
static void btRebootToClassicPage(const char* why);
// 专用于"切到 BLE 页"
static void btRebootToBlePage(const char* why);

static bool g_bleOnly   = false;   // true = 仅 BLE 模式
// ★ 2026-11-06: 本次开机是否已经 init 过蓝牙栈 (拆掉后再 init 要改为软复位)
static bool g_btRuntimeInitDone = false;
static bool g_btInitedBleOnly = false;  // ★ 本次开机是否以 BLE-only 控制器启动
static int  g_btFailIdx = -1;      // 连接失败的设备下标 (-1 = 无)

// ==================== 仅 BLE 模式初始化 ====================
// 与 btInit() 唯一的区别: 控制器只开 BLE, 且完全不碰 A2DP / AVRCP / 经典 GAP。
static bool btInitBleOnly() {
  esp_bt_controller_config_t cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  cfg.mode = ESP_BT_MODE_BLE;                     // ★ 只开 BLE
  g_ctrlClassicOnly = false;

  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
    if (!btStep(esp_bt_controller_init(&cfg), "controller_init(BLE)")) return false;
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
    if (!btStep(esp_bt_controller_enable(ESP_BT_MODE_BLE), "controller_enable(BLE)")) return false;
  }
  if (!btStep(esp_bluedroid_init(), "esp_bluedroid_init")) return false;
  if (!btStep(esp_bluedroid_enable(), "esp_bluedroid_enable")) return false;

  // 只注册 BLE 侧回调 (经典蓝牙一行都不注册)
  if (!btStep(esp_ble_gap_register_callback(bleGapCb), "esp_ble_gap_register_callback")) return false;
  if (!btStep(esp_ble_gattc_register_callback(gattcCb), "esp_ble_gattc_register_callback")) return false;
  if (!btStep(esp_ble_gattc_app_register(0x55), "esp_ble_gattc_app_register")) return false;
  esp_ble_gap_set_scan_params(&g_bleScanParams);

  esp_ble_auth_req_t authReq = ESP_LE_AUTH_BOND;   // 绑定, Just Works
  esp_ble_io_cap_t   bleIocap = ESP_IO_CAP_NONE;
  uint8_t keySize = 16, initKey = 0x0F, rspKey = 0x0F;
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
  btStep(esp_hidh_init(&hidCfg), "esp_hidh_init (BLE HID Host)");
  g_hidhReady = true;
#else
  g_hidhReady = false;
  Serial.println("[BT] 跳过 esp_hidh (不需要 BLE HID)");
#endif

  Serial.println("[BT] 仅 BLE 模式已启动 (不开经典蓝牙)");
  g_btInitedBleOnly = true;
  return true;
}

// ==================== 启动 / 停止 ====================
// ★ 2026-10-21: BT / BLE 已改为**互斥两种栈** (不共存):
//     bleOnly=true  → 纯 BLE 控制器 (只跑 BLE 协议栈)
//     bleOnly=false → 纯经典控制器 (ESP_BT_MODE_CLASSIC_BT, 不初始化 BLE)
//   模式切换由 btGuiStart() 拆栈重建; 本函数只处理"同模式内"的扫描/列表过滤。
static void btGuiSetBleOnly(bool on) {
  if (g_bleOnly == on) return;

  g_bleOnly       = on;
  g_reconnBleOnly = on;               // ★ 回连列表也跟着分: 纯 BLE 页只回连 BLE 记录

  if (!g_btReady) return;
  if (on) {
    if (g_discActive) { esp_bt_gap_cancel_discovery(); g_discActive = false; }
    if (!g_bleScanning) startBleScan();
    Serial.println("[BT页] 切换为纯 BLE 模式 (列表只显示 BLE 设备)");
  } else {
    g_clsAt = millis();
    if (g_btState != BT_CONNECTED && g_btState != BT_CONNECTING) startClassicInquiry();
    Serial.println("[BT页] 切换为经典蓝牙模式");
  }
  // 显示顺序在每次 btPageDraw() 开头都会重排, 这里不用 btGuiSort()
}

// bleOnly = true → 纯 BLE 栈; false → **纯经典蓝牙栈** (BT/BLE 互斥, 不共存)
static bool btGuiStart(bool bleOnly) {
  // ★★ 2026-10-22 修: "栈残留" (g_btReady=false 但控制器/Bluedroid 还在) ★★
  //   实测日志: 内部堆只剩 29KB (栈占着 ~80KB) → 关 WiFi 也无变化 →
  //   esp_bluedroid_init 返回 ESP_ERR_INVALID_STATE (0x103) → 蓝牙页永远起不来。
  //   根因是某次 stop/异常只清了 g_btReady 没真正 deinit; 这里以控制器状态为准,
  //   只要不是 IDLE 就先彻底拆干净, 再走正常初始化。
  if (!g_btReady && esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
    Serial.println("[BT页] 检测到残留蓝牙栈 (未就绪但控制器非 IDLE) → 先彻底释放");
    btStackDown();
  }
  if (g_btReady) {
    // ★★ 以控制器真实状态为准 (2026-10-21 修复) ★★
    //   WiFi 腾内存时 wifiEnsureMemory() 会调 btStackDown() 把栈拆掉,
    //   若这里只看 g_btReady 会误判"就绪", 随后所有扫描/连接都得到
    //   ESP_ERR_INVALID_STATE (实测日志: BLE 扫描每 5s 刷屏)。
    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) {
      Serial.println("[BT页] ⚠ 蓝牙栈已被释放 (WiFi 腾内存) → 重新初始化");
      g_btReady = false;
      g_btState = BT_OFF;
    } else if (g_btInitedBleOnly != bleOnly) {
      // ★★ 模式切换 (BLE ↔ 经典) ★★
      //   esp_bt_controller 的模式不能动态切, 只能拆栈重建。
      // ★★ 2026-11-05 按实测: **BLE-only → 经典**这条路拆栈 100% 死机 ——
      //   问题在 esp_bt_controller_deinit() 拆 BLE-only 控制器 (拆经典/BTDM 没事)。
      //   既然复位后控制器就是全新 IDLE, 干脆不 deinit: 软复位 + 开机直达蓝牙页。
      if (g_btInitedBleOnly && !bleOnly) {
        Serial.println("[BT页] BLE → 经典: 拆 BLE 栈会死机 → 改为软复位后直达蓝牙页");
        // 复位前把"音乐引导流程"标记带过去 → 连上后仍然直接进选歌页
        btRebootToClassicPage("BLE→经典 模式切换");
        return false;                     // 不会返回 (ESP.restart)
      }
      // ★★ 2026-11-06: 反方向 (经典 → BLE) 虽然不死机, 但实测**运行中**
      //   deinit 经典栈再 init BLE 控制器后, 扫描回调全 status=1、
      //   esp_ble_gattc_open 返回 OK 却永远等不到 CONNECT —— 硬复位立刻就好。
      //   所以两个方向都改成"软复位 + 开机 init"(开机那条路是可靠的)。
      if (!g_btInitedBleOnly && bleOnly) {
        Serial.println("[BT页] 经典 → BLE: 运行中重开控制器不可靠 → 软复位后直达 BLE 页");
        btRebootToBlePage("经典→BLE 模式切换");
        return false;                     // 不会返回 (ESP.restart)
      }
      // BLE 正在连接时不硬拆 (会崩): 挂起请求, 本轮结果出来后自动继续。
      // ★ 2026-11-02: g_bleOpenPending 也算"本轮 BLE 流程没走完"
      //   (open 已发出、CONNECT 还没回来); 这时硬拆同样是崩溃路径。
      if (g_bleConnecting || g_bleOpenPending) {
        Serial.printf("[BT页] 需要切换到%s → 挂起, 等本轮 BLE 连接结果…\n",
                      bleOnly ? " BLE" : "经典蓝牙");
        g_pendingUpgrade = true;
        return false;
      }
      Serial.printf("[BT页] 模式切换: %s → %s, 拆栈重建…\n",
                    g_btInitedBleOnly ? "BLE" : "经典蓝牙",
                    bleOnly ? "BLE" : "经典蓝牙");
      btReconnectArm(false);
      if (!btStackDown()) {
        Serial.println("[BT页] ⚠ 拆栈失败 (连接进行中) → 挂起切换, 稍后自动重试");
        g_pendingUpgrade = true;
        return false;
      }
    } else {
      btGuiSetBleOnly(bleOnly);       // 同模式: 只切扫描轮转 / 列表过滤
      return true;
    }
  }

  g_bleOnly       = bleOnly;
  g_reconnBleOnly = bleOnly;
  Serial.printf("[BT页] 初始化蓝牙栈 (%s)…\n", bleOnly ? "仅 BLE" : "经典 BT");

  // ★★ 2026-11-06: 运行中"拆了又 init"不可靠 (实测 BLE 扫描全失败、连接
  //   建不起来, 硬复位后立刻正常)。本次开机已经 init 过一次、后来被拆掉 →
  //   这里不再 init, 改成软复位, 由开机流程重新 init。
  if (g_btRuntimeInitDone) {
    Serial.println("[BT页] 本次开机已 init 过蓝牙并被拆掉 → 软复位后重新初始化");
    if (bleOnly) btRebootToBlePage("重新初始化 BLE");
    else         btRebootToClassicPage("重新初始化经典");
    return false;                         // 不会返回 (ESP.restart)
  }
  g_btRuntimeInitDone = true;

  g_btReady = bleOnly ? btInitBleOnly() : btInitClassicOnly();
  g_btInitedBleOnly = bleOnly;

  if (g_btReady) {
    g_btState = BT_SCANNING;
    btPeerLoad();                     // ★ 读回"上次连上的设备" (回连要用)
    if (bleOnly) {
      startBleScan();                 // 纯 BLE: 直接持续扫描
    } else {
      g_clsAt = millis();
      startClassicInquiry();          // 经典: 先扫经典蓝牙
    }
  }
  return g_btReady;
}

// 停掉正在进行的扫描 (退出 BT 页时调)
static void btGuiStopScan() {
  if (!g_btReady) return;                  // ★ 栈已释放: 不要再碰控制器
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) {
    g_btReady = false;
    g_btState = BT_OFF;
    return;
  }
  if (g_discActive) { esp_bt_gap_cancel_discovery(); g_discActive = false; }
  if (g_bleScanning) { esp_ble_gap_stop_scanning();  g_bleScanning = false; }
}

// 扫描轮转 (在 loop 里调; 每 10s 刷新列表由 main.cpp 负责)
static void btGuiTick() {
  if (!g_btReady) return;

  // ★ 控制器被拆掉 (WiFi 腾内存) → 立即标记失效, 不要在空栈上继续扫描
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED) {
    Serial.println("[BT页] ⚠ 控制器已不在 ENABLED → 标记蓝牙栈失效");
    g_btReady = false;
    g_btState = BT_OFF;
    return;
  }

  if (g_bleOnly) {
    // 仅 BLE: 不起经典 inquiry; BLE 扫描是持续的 (duration=0), 停了就重开
    if (g_btState != BT_CONNECTING && g_btState != BT_CONNECTED && !g_bleScanning)
      startBleScan();
    return;
  }
  scanTick();
}

// ==================== 连接 ====================
static void btGuiConnect(int idx) {
  if (idx < 0 || idx >= g_devCount) return;
  g_btFailIdx = -1;

  // ★★ 用户主动点连接 → **立刻让自动回连让路** (2026-10-19) ★★
  //   否则回连定时器会在几秒后把链路抢走 / 卡在 CONNECTING,
  //   表现就是"点了连接没反应、或者连到别的设备上"。
  btReconnectArm(false);
  if (g_btState == BT_CONNECTING) {   // 可能正卡在回连的某次尝试上 → 先复位
    g_btState  = BT_SCANNING;
    g_connDone = false;
  }

  btConnectTo(idx);
}

static void btGuiDisconnect() { btDisconnect(); }

// ==================== 状态查询 ====================
// ★ 共存: 经典与 BLE 各自独立, "已连接" = 任一类链路上线
static inline bool btGuiReady()      { return g_btReady; }
static inline bool btGuiConnected()  { return g_bleConn || g_clsConn; }
static inline bool btGuiConnecting() { return g_bleConnecting || g_btState == BT_CONNECTING; }
static inline bool btGuiScanning()   { return g_btState == BT_SCANNING; }
static inline bool btGuiBleOnly()    { return g_bleOnly; }
static inline bool btGuiClsConn()    { return g_clsConn; }
static inline bool btGuiBleConn()    { return g_bleConn; }

// 该设备是不是当前的连接目标 (连接中/已连接)
static inline bool btGuiIsPeer(const uint8_t* addr) { return addrEq(addr, g_peerAddr); }

// ==================== 显示顺序: 按 RSSI 从强到弱 ====================
// 用一个下标数组排序, **不动 g_devs 本身** —— 蓝牙回调随时会往里写。
// 图一的顺序就是这样: -32dB 在最上, 越往下信号越弱。
static int g_btOrder[MAX_DEV];
static int g_btOrderN = 0;

static void btGuiSort() {
  g_btOrderN = g_devCount;
  for (int i = 0; i < g_btOrderN; i++) g_btOrder[i] = i;

  // 插入排序 (按 rssi 降序): 设备数很小, 而且几乎每轮都已接近有序
  for (int i = 1; i < g_btOrderN; i++) {
    const int    key = g_btOrder[i];
    const int8_t kr  = g_devs[key].rssi;
    int j = i - 1;
    while (j >= 0 && g_devs[g_btOrder[j]].rssi < kr) {
      g_btOrder[j + 1] = g_btOrder[j];
      j--;
    }
    g_btOrder[j + 1] = key;
  }

  // 仅 BLE 模式: 过滤掉经典蓝牙设备 (列表里不显示 BT 设备)
  if (g_bleOnly) {
    int n = 0;
    for (int i = 0; i < g_btOrderN; i++)
      if (g_devs[g_btOrder[i]].radio == RADIO_BLE) g_btOrder[n++] = g_btOrder[i];
    g_btOrderN = n;
  }
}

// 显示顺序里第 i 项对应 g_devs 的下标 (-1 = 越界)
static inline int btGuiDevAt(int i) {
  return (i >= 0 && i < g_btOrderN) ? g_btOrder[i] : -1;
}
static inline int btGuiOrderCount() { return g_btOrderN; }

// 连接失败标记 (main.cpp 在连接收尾时设置/清除)
static inline void btGuiMarkFail(int idx) { g_btFailIdx = idx; }
static inline int  btGuiFailIdx()         { return g_btFailIdx; }
static inline void btGuiClearFail()       { g_btFailIdx = -1; }

#endif  // BTGUI_H
