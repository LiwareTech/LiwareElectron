// ============================================================
// LiwareElectron Gen1 Standard — MoonDrop Link (GAIA over SPP)
// ------------------------------------------------------------
//   逆自 MirageWin (D:\Desktop\MIRAGE\MirageWin) 的实测协议:
//     传输: 经典蓝牙 SPP (RFCOMM, UUID 00001101, 设备侧服务名 JL_SPP)
//     帧  : FF | Version(0x04) | Flags(0x00) | Length(1) | PDU(Length+4)
//     PDU : 00 1D | commandValue(2, BE) | payload
//           commandValue = (feature << 9) | (type << 7) | (command & 0x7F)
//           type: 0=COMMAND 1=NOTIFICATION 2=RESPONSE 3=ERROR
//
//   已实测命令:
//     功能表   00 1D 00 01
//     版本     00 1D 00 05
//     电量     00 1D 1A 01
//     ANC 查   00 1D 40 03      设 00 1D 40 04 <0..5>
//     DAC 查   00 1D 1E 01      设 00 1D 1E 02 <0..2>  (0=高 1=中 2=低)
//     LED 查   00 1D 26 01      设 00 1D 26 02 <0/1>
//
//   ★ ANC 两次写之间必须间隔 ≥4 秒 (否则设备回 INCORRECT_STATE)。
//   ★ SPP 只允许一个客户端; 本机独占, 离开应用时断开并 deinit (除非持久化)。
// ============================================================
#ifndef GAIASPP_H
#define GAIASPP_H

#include <Arduino.h>
#include "esp_spp_api.h"
#include "esp_bt_device.h"

// ---------------- 状态 ----------------
static volatile bool     g_gaiaReady    = false;   // SPP 已初始化
static volatile bool     g_gaiaConnected = false;  // SPP 已连上耳机
// ★ 2026-12-16: 后台任务里 ESP_SPP_INIT_EVT 可能收不到 → 主动起 SDP + 去重
static volatile bool     g_gaiaSdpStarted = false;
static volatile bool     g_gaiaWantOpen = false;   // 等 SDP 结果
static uint32_t          g_gaiaHandle   = 0xFFFFFFFF;
static uint8_t           g_gaiaScn      = 0;
static volatile bool     g_gaiaDiscDone = false;
static unsigned long     g_gaiaLastAncMs = 0;

// 耳机数据 (供 UI 显示)
static volatile int8_t   g_gaiaBattL = -1;   // -1 = 未知
static volatile int8_t   g_gaiaBattR = -1;
static volatile int8_t   g_gaiaBattC = -1;
static volatile int8_t   g_gaiaGain  = -1;   // 0=高 1=中 2=低
static volatile int8_t   g_gaiaAnc   = -1;   // 0..5
static volatile int8_t   g_gaiaLed   = -1;   // 0/1
static char              g_gaiaVersion[16] = { 0 };
static volatile uint32_t g_gaiaRxAt = 0;

// ★ 事件钩子 (main.cpp 注入): 0=电量通知 1=ANC 通知 2=SPP 断开
static void (*g_gaiaEventHook)(uint8_t kind) = nullptr;
static void gaiaSetEventHook(void (*fn)(uint8_t)) { g_gaiaEventHook = fn; }

// 接收缓冲 (SPP 回调 → 主循环解析)
#define GAIA_RX_MAX 512
static uint8_t           g_gaiaRx[GAIA_RX_MAX];
static volatile uint16_t g_gaiaRxLen = 0;

// 查询队列 (间隔发送, 避免设备处理不过来)
struct GaiaQueryItem { uint16_t feature; uint8_t cmd; };
static GaiaQueryItem     g_gaiaQ[8];
static uint8_t           g_gaiaQn = 0, g_gaiaQi = 0;
static unsigned long     g_gaiaQNextAt = 0;

// ---------------- SPP 发送 ----------------
static bool gaiaSppSend(const uint8_t* data, uint16_t len) {
  if (!g_gaiaConnected || g_gaiaHandle == 0xFFFFFFFF) return false;
  esp_err_t e = esp_spp_write(g_gaiaHandle, len, (uint8_t*)data);
  if (e != ESP_OK) {
    Serial.printf("[GAIA] SPP 发送失败: %s\n", esp_err_to_name(e));
    return false;
  }
  return true;
}

// 组帧并发送 (payload 可为空)
//   ★★ 2026-10-24 关键修复: Length 字段 = **PDU 内 payload 字节数**, 不是 4+plen! ★★
//   对照 MirageWin/src/gaia.cpp 的 frameV4():
//       FF | 04 | 00 | payloadLen | PDU(00 1D | cmdValue(2) | payload)
//   原来写成 4+plen, 设备按"PDU 长 = payloadLen+4"去等字节 → 每帧都多吃 4 字节,
//   后续帧全部错位 → 只回了功能表/版本/电量 L, 增益/ANC/LED 的应答全丢。
static bool gaiaSend(uint16_t feature, uint8_t type, uint8_t cmd,
                     const uint8_t* payload = nullptr, uint8_t plen = 0) {
  uint8_t f[32];
  if (plen > 20) plen = 20;
  const uint16_t cv = (uint16_t)(((feature & 0x3F) << 9) | ((type & 0x03) << 7) | (cmd & 0x7F));
  f[0] = 0xFF;
  f[1] = 0x04;
  f[2] = 0x00;
  f[3] = plen;                           // ★ payload 字节数 (不含 00 1D cmdValue)
  f[4] = 0x00;
  f[5] = 0x1D;
  f[6] = (uint8_t)(cv >> 8);
  f[7] = (uint8_t)(cv & 0xFF);
  if (plen) memcpy(f + 8, payload, plen);
  const bool ok = gaiaSppSend(f, (uint16_t)(8 + plen));
  if (ok) Serial.printf("[GAIA] → feat=%u type=%u cmd=%u len=%u\n",
                        (unsigned)feature, (unsigned)type, (unsigned)cmd, (unsigned)plen);
  return ok;
}

// ---------------- 命令封装 ----------------
static void gaiaQueryInfo() {
  gaiaSend(0x00, 0, 1);        // 功能表
  gaiaSend(0x00, 0, 5);        // 版本
}
static void gaiaQueryBattery() {
  gaiaSend(0x0D, 0, 0);        // 先查"支持的电芯" (MirageWin 的做法)
  gaiaSend(0x0D, 0, 1);        // 再查电量 (id, level) 对
}
static void gaiaQueryGain()    { gaiaSend(0x0F, 0, 1); }
static void gaiaQueryAnc()     { gaiaSend(0x20, 0, 3); }
static void gaiaQueryLed()     { gaiaSend(0x13, 0, 1); }

static void gaiaSetGain(uint8_t v) { gaiaSend(0x0F, 0, 2, &v, 1); }
static void gaiaSetLed(uint8_t v)  { gaiaSend(0x13, 0, 2, &v, 1); }
static void gaiaSetAnc(uint8_t v) {
  // ★ ANC 写间隔 ≥4 秒, 否则设备回 INCORRECT_STATE(6)
  if (millis() - g_gaiaLastAncMs < 4200UL) {
    Serial.printf("[GAIA] ANC 写入太快 (距上次 %lums) → 忽略\n",
                  (unsigned long)(millis() - g_gaiaLastAncMs));
    return;
  }
  g_gaiaLastAncMs = millis();
  gaiaSend(0x20, 0, 4, &v, 1);
}

static void gaiaQueryAll() {
  // ★ 2026-10-24: 查询改为**排队 + 间隔发送**。
  //   一次性连发 7 条时设备只回前两条 (实测: 只回了功能表/版本/电量 L),
  //   增益/ANC/LED 的应答全丢 —— 设备处理不过来。
  g_gaiaQn = 0;
  g_gaiaQ[g_gaiaQn++] = { 0x00, 1 };   // 功能表
  g_gaiaQ[g_gaiaQn++] = { 0x00, 5 };   // 版本
  g_gaiaQ[g_gaiaQn++] = { 0x0D, 0 };   // 支持的电芯
  g_gaiaQ[g_gaiaQn++] = { 0x0D, 1 };   // 电量
  g_gaiaQ[g_gaiaQn++] = { 0x0F, 1 };   // 增益
  g_gaiaQ[g_gaiaQn++] = { 0x20, 3 };   // ANC
  g_gaiaQ[g_gaiaQn++] = { 0x13, 1 };   // LED
  g_gaiaQi = 0;
  g_gaiaQNextAt = millis();
}

static void gaiaQueryTick() {
  if (g_gaiaQi >= g_gaiaQn) return;
  if ((int32_t)(millis() - g_gaiaQNextAt) < 0) return;
  gaiaSend(g_gaiaQ[g_gaiaQi].feature, 0, g_gaiaQ[g_gaiaQi].cmd);
  g_gaiaQi++;
  g_gaiaQNextAt = millis() + 180;      // 每条间隔 180ms, 给设备处理时间
}

// ---------------- 接收解析 ----------------
static void gaiaHandleFrame(const uint8_t* f, uint16_t n) {
  // FF 04 00 payloadLen | 00 1D | cv(2) | payload(payloadLen)
  //   帧总长 = 4 (头) + 4 (00 1D + cv) + payloadLen = 8 + payloadLen
  if (n < 8 || f[0] != 0xFF || f[1] != 0x04) return;
  const uint8_t plen = f[3];
  if (n != (uint16_t)(8 + plen)) return;
  if (f[4] != 0x00 || f[5] != 0x1D) return;
  const uint16_t cv = (uint16_t)(((uint16_t)f[6] << 8) | f[7]);
  const uint16_t feature = (cv >> 9) & 0x3F;
  const uint8_t  type    = (uint8_t)((cv >> 7) & 0x03);
  const uint8_t  cmd     = (uint8_t)(cv & 0x7F);
  const uint8_t* p       = f + 8;
  g_gaiaRxAt = millis();

  Serial.printf("[GAIA] ← feat=%u type=%u cmd=%u len=%u%s\n",
                (unsigned)feature, (unsigned)type, (unsigned)cmd, (unsigned)plen,
                type == 3 ? " (ERROR)" : "");

  if (type == 3) {                       // 错误包: 不更新数据
    Serial.printf("[GAIA] 设备返回错误码 %u\n", plen ? p[0] : 255);
    return;
  }
  if (type != 2 && type != 1) return;    // 只处理应答/通知

  switch (feature) {
    case 0x00:                           // 版本 (ASCII)
      if (cmd == 6 || cmd == 5) {
        uint8_t k = 0;
        while (k < plen && k < sizeof(g_gaiaVersion) - 1 && p[k] >= 0x20 && p[k] < 0x7F) {
          g_gaiaVersion[k] = (char)p[k];
          k++;
        }
        g_gaiaVersion[k] = 0;
        Serial.printf("[GAIA] 固件版本: %s\n", g_gaiaVersion);
      }
      break;
    case 0x0D:                           // 电量
      // ★ cmd=0 是"支持的电芯 ID 列表"(如 01 02), 不是电量 —— 不能按 (id,level) 解析,
      //   否则会把 L 显示成 2% (实测踩到)。
      if (cmd == 1 || cmd == 0x01) {
        for (uint8_t i = 0; i + 1 < plen; i += 2) {
          const uint8_t id = p[i], lv = p[i + 1];
          const int8_t v = (lv <= 100) ? (int8_t)lv : -1;
          if (id == 1) g_gaiaBattL = v;
          else if (id == 2) g_gaiaBattR = v;
          else if (id == 3) g_gaiaBattC = v;
        }
        Serial.printf("[GAIA] 电量 L=%d R=%d C=%d\n", g_gaiaBattL, g_gaiaBattR, g_gaiaBattC);
        // ★ 电量通知 (type=1) → 弹窗
        if (type == 1 && g_gaiaEventHook) g_gaiaEventHook(0);
      } else {
        char s[32] = { 0 };
        for (uint8_t i = 0; i < plen && i < 8; i++) snprintf(s + i * 3, 4, "%02X ", p[i]);
        Serial.printf("[GAIA] 支持的电芯: %s\n", s);
      }
      break;
    case 0x0F:                           // 增益
      if (plen >= 1 && p[0] <= 2) g_gaiaGain = (int8_t)p[0];
      break;
    case 0x13:                           // LED
      if (plen >= 1 && p[0] <= 1) g_gaiaLed = (int8_t)p[0];
      break;
    case 0x20:                           // ANC (含通知 0x41)
      if (plen >= 1 && p[0] <= 5) {
        g_gaiaAnc = (int8_t)p[0];
        if (type == 1 && g_gaiaEventHook) g_gaiaEventHook(1);   // ★ ANC 通知 → 弹窗
      }
      break;
    default:
      break;
  }
}

static void gaiaPoll() {
  if (!g_gaiaRxLen) return;
  uint8_t buf[GAIA_RX_MAX];
  noInterrupts();
  const uint16_t n = g_gaiaRxLen;
  memcpy(buf, g_gaiaRx, n);
  g_gaiaRxLen = 0;
  interrupts();
  uint16_t i = 0;
  while (i + 4 <= n) {
    if (buf[i] != 0xFF || buf[i + 1] != 0x04) { i++; continue; }
    const uint8_t len = buf[i + 3];
    const uint16_t total = (uint16_t)(8 + len);   // 头(4) + 00 1D cv(4) + payload(len)
    if (i + total > n) break;          // 半帧: 下面保留到下次
    gaiaHandleFrame(buf + i, total);
    i += total;
  }
  // ★ 2026-10-24 修复"只检测到 L 电量": 原来把未消费的半帧直接丢弃,
  //   设备分片/粘包时后续的电量帧(右耳)就丢了 —— 现在保留到下一轮再解析。
  const uint16_t remain = (uint16_t)(n - i);
  if (remain) {
    noInterrupts();
    memmove(g_gaiaRx, buf + i, remain);
    g_gaiaRxLen = remain;
    interrupts();
  }
}

// ---------------- SPP 事件 ----------------
static void gaiaSppCb(esp_spp_cb_event_t event, esp_spp_cb_param_t* param) {
  switch (event) {
    case ESP_SPP_INIT_EVT:
      // ★ 2026-12-16: 去重 —— gaiaSppStart() 可能已主动起过 SDP
      if (!g_gaiaSdpStarted) {
        g_gaiaSdpStarted = true;
        Serial.println("[GAIA] SPP 已初始化 → 开始 SDP 查找 JL_SPP");
        if (g_clsConn) esp_spp_start_discovery(g_clsAddr);
      }
      break;

    case ESP_SPP_DISCOVERY_COMP_EVT: {
      const int n = param->disc_comp.scn_num;
      Serial.printf("[GAIA] SDP 完成: %d 个服务", n);
      for (int k = 0; k < n; k++) Serial.printf(" scn=%d", (int)param->disc_comp.scn[k]);
      Serial.println();
      if (n > 0) {
        g_gaiaScn = (uint8_t)param->disc_comp.scn[0];
        esp_err_t e = esp_spp_connect(ESP_SPP_SEC_NONE, ESP_SPP_ROLE_MASTER,
                                      g_gaiaScn, g_clsAddr);
        Serial.printf("[GAIA] 发起 SPP 连接 scn=%u: %s\n",
                      (unsigned)g_gaiaScn, esp_err_to_name(e));
      } else {
        Serial.println("[GAIA] ⚠ 没找到 SPP 服务 (耳机未连接?)");
      }
      break;
    }

    case ESP_SPP_OPEN_EVT:
      if (param->open.status == ESP_SPP_SUCCESS) {
        g_gaiaHandle = param->open.handle;
        g_gaiaConnected = true;
        Serial.printf("[GAIA] ✅ SPP 已连接 → 查询耳机状态 (内部堆剩余 %u KB)\n",
                      (unsigned)(esp_get_free_heap_size() / 1024));
        gaiaQueryAll();
      } else {
        Serial.printf("[GAIA] ❌ SPP 打开失败: %d\n", (int)param->open.status);
      }
      break;

    case ESP_SPP_DATA_IND_EVT: {
      const uint16_t len = param->data_ind.len;
      if (len && g_gaiaRxLen + len <= GAIA_RX_MAX) {
        memcpy(g_gaiaRx + g_gaiaRxLen, param->data_ind.data, len);
        g_gaiaRxLen = (uint16_t)(g_gaiaRxLen + len);
      }
      break;
    }

    case ESP_SPP_CLOSE_EVT:
      g_gaiaConnected = false;
      g_gaiaHandle = 0xFFFFFFFF;
      Serial.printf("[GAIA] SPP 断开 (status=%d)\n", (int)param->close.status);
      if (g_gaiaEventHook) g_gaiaEventHook(2);     // ★ 断开 → [OFFLINE] 弹窗
      break;

    default:
      break;
  }
}

// ---------------- 生命周期 ----------------
static bool gaiaSppStart() {
  if (g_gaiaReady) return true;
  if (!g_clsConn) {
    Serial.println("[GAIA] 耳机未以经典蓝牙连接, 无法开 SPP");
    return false;
  }
  esp_err_t e = esp_spp_init(ESP_SPP_MODE_CB);
  if (e != ESP_OK) {
    Serial.printf("[GAIA] ⚠ esp_spp_init 失败: %s\n", esp_err_to_name(e));
    return false;
  }
  e = esp_spp_register_callback(gaiaSppCb);
  if (e != ESP_OK) {
    Serial.printf("[GAIA] ⚠ SPP 回调注册失败: %s\n", esp_err_to_name(e));
    esp_spp_deinit();
    return false;
  }
  g_gaiaReady = true;
  g_gaiaSdpStarted = false;
  Serial.println("[GAIA] SPP 启动 (仅进入 MoonDrop Link 时占用)");
  // ★ 2026-12-16: 主动开始 SDP 查找 —— 后台任务里 INIT_EVT 回调可能丢,
  //   不主动调的话 SDP/SPP 连接/电量查询全都停在原地 (实测电量不可用)。
  if (g_clsConn) {
    g_gaiaSdpStarted = true;
    esp_spp_start_discovery(g_clsAddr);
    Serial.println("[GAIA] 主动开始 SDP 查找 (不依赖 INIT_EVT)");
  }
  return true;
}

static void gaiaSppStop() {
  if (!g_gaiaReady) return;
  if (g_gaiaConnected) esp_spp_disconnect(g_gaiaHandle);
  esp_spp_deinit();
  g_gaiaReady = false;
  g_gaiaSdpStarted = false;
  g_gaiaConnected = false;
  g_gaiaHandle = 0xFFFFFFFF;
  g_gaiaRxLen = 0;
  Serial.println("[GAIA] SPP 已销毁 (离开应用)");
}

#endif  // GAIASPP_H
