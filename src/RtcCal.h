#pragma once
// ============================================================
// ★★ DS1302 走时误差: 标定 + 修订 (2026-10-14) ★★
// ------------------------------------------------------------
//   背景
//     板载 DS1302 的 32.768kHz 晶振负载电容没匹配好 (或晶振本身偏差),
//     实测走时约 **+1 min/Day** ≈ **+694 ppm** —— 这是**恒定频偏**, 不是随机
//     漂移, 所以可以用一个参数 k 线性标定:
//         RTC 走过的时间 = 真实时间 × (1 + k)
//     唯一的非线性来自晶振温漂 (普通音叉晶振全温区 ±20~30ppm), 相对 694ppm
//     是小量, 用"按窗口长度加权的滑动平均"就能吸收。
//
//   ★★ 唯一的时间公式 ★★
//         系统时间 = anchorTrue + (RTC读数 - anchorRtc) / (1 + k)
//     整个模块只围绕这一条式子转。"修订"就是**重置锚点对**, 而不是写 RTC。
//
//   三个动作
//     ① 开机/唤醒  : 用上式算出真实时间 → settimeofday() (由 main.cpp 做)
//     ② 常态修订   : 自走时长 ≥ 3h → 重置锚点 (anchorTrue/anchorRtc)
//                    **不写 RTC** —— 纯内存 + 一次 NVS 落盘, 极低开销,
//                    满足"整机低功耗、每 ≥3h 且 ≤4h 修订一次"的要求
//     ③ 标定采样   : 距上次成功标定 ≥ 14 天 且 WiFi 已开 →
//                      开窗: NTP 取时间写准 RTC (全程唯一一次写 RTC) + 重置锚点
//                      12h 内: 禁止一切 RTC 写 (RTC 自由走时 = 干净的测量窗口);
//                              但系统时间仍由公式给出, 所以屏幕时间照样准确
//                      关窗: 再 NTP → 用整个 12h 窗口算出真正的频偏 → 更新 k
//                      ★ 关窗时若没网 (弹窗里选"否"): **不作废**, 继续采样并等联网,
//                        从"点否"起最多再等 48h (RC_CAL_WAIT_MAX_SEC); 期间 NTP
//                        一对上就立刻结算 (窗口 12~60h, 量化噪声反而更小);
//                        满 48h 仍没网才作废。截止时刻落 NVS (calWaitUntil)。
//
//   ★ "窗口内禁止写 RTC" 的落实点 (2026-10-15 补):
//       main.cpp 的 rtcWriteFromSystem() 开头就是 `if (rcCalActive()) return false;`
//       —— 它是窗口内**唯一**的"按系统时间写 RTC"入口 (ntpTick 的 10 分钟例行回写
//       与主循环的"刚同步立刻回写"都走它), 所以这道门禁 == 窗口内一个字节都不写。
//       ★ 以前漏了这道门禁: ntpTick 每 10 分钟照样回写, 采样窗口被我们自己反复
//         拉回真值 → 关窗时 dRtc 只含"最后 ≤10 分钟"的漂移 (≈0~9700 ppb, 真值
//         694000 ppb), 标定实际测不出东西。
//       ★ 以后新增任何"写 RTC"的代码, 都必须先过 rcCalActive() 这道判断; 唯一
//         例外是 rcCalBegin() 里那次开窗写 (它走的是 rtcWriteLocalEpoch)。
//     另外关窗的时序也必须是"先读 RTC 再回写 RTC": main.cpp 主循环里
//     `if (g_rtcNeedSync && rtcWriteFromSystem())` 在窗口内会被拒 (标志保留),
//     于是 rtcCalWindowTick() 里的 rcCalFinish() 读到的是**未修正**的端点读数,
//     回写发生在下一轮 —— 旧代码先写后读, 端点被抹平, k 恒为 ~0。
//
//   ★ 为什么"不写 RTC"是对的 (2026-10-14 与用户确认)
//     原方案打算每 3~4h 把修正后的时间写回 RTC, 但那样 RTC 永远没有一段自由
//     走时, E = (T_rtc - anchorRtc) 被反复截断在几小时内 —— 而 DS1302 只有
//     **秒级**分辨率, 短窗口的量化噪声 (±0.5s/4h ≈ ±35ppm) 比要测的 694ppm
//     还接近, 标定等于白做。改成"只重置锚点"后: RTC 偏多少都不影响显示,
//     采样窗口也不再被我们自己破坏, 两个目标同时达成。
//
//   存放: NVS (Preferences, namespace "liware_rtc")
//     ESP32 没有独立 EEPROM 芯片; NVS 自带磨损均衡, 常态修订每天写几次,
//     按页寿命 10 万次量级算够用几十年。
// ============================================================

#include <Arduino.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>

namespace rc {

// ---------------- 参数 ----------------
#define RC_REVISE_SEC     (3 * 3600)          // 常态修订阈值: 自走 ≥3h 就修订
#define RC_CAL_WINDOW_SEC (12 * 3600)         // 标定采样窗口: 12h
#define RC_CAL_PERIOD_SEC (14LL * 24 * 3600)  // 两次成功标定间隔: ≥14 天
#define RC_CAL_MIN_SEC    (6 * 3600)          // 窗口短于此 → 样本作废 (防中断/时钟异常)
// ★★ 关窗时"没网"的延长等待上限 (2026-10-15 按需求) ★★
//   12h 窗口到点弹窗询问时, 用户选"否"(身边没有可靠 AP) → **不作废**:
//   继续让 RTC 自由走时并等待联网, 从"点否"那一刻起最多再等 48 小时;
//   期间只要 NTP 真的对上 → 立刻用这段更长的窗口结算 k。
//   ★ 更长的窗口 = 更小的量化噪声 (DS1302 只有秒级分辨率):
//     12h → ±0.5s/43200s ≈ ±12ppm; 60h → ≈ ±2.3ppm。都比要测的 694ppm 小得多。
#define RC_CAL_WAIT_MAX_SEC (48LL * 3600)     // 延长等待: 48h
#define RC_WILD_PPB       200000              // 单次测得偏差 >200ppm 视为野值 → 丢弃
#define RC_W_REF_SEC      (24LL * 3600)       // 加权参考窗口: 24h
#define RC_W_MAX          0.5                 // 单次融合权重上限 (防一次跳太多)
#define RC_NS             "liware_rtc"

// ---------------- 与 main.cpp 的接口 (钩子注入) ----------------
//   本头文件不直接碰 DS1302 驱动, 由 main.cpp 注入读写函数, 与 Lyric/CoverArt
//   的钩子风格保持一致。
typedef bool (*RcRtcReadFn)(struct tm& t);

static RcRtcReadFn g_rtcRead = nullptr;

// RTC 读到的**本地墙钟时间**转成 unix 秒 (固定 UTC+8, 不碰 mktime/时区)
//   ★ 与 main.cpp 里 tmLocalToEpoch 同语义: RTC 存的就是本地墙钟。
static inline int64_t rcTmToEpoch(const struct tm& t) {
  // 从 1970 起的整天数 (用民用算法, 避免 timegm 的时区依赖)
  int y = t.tm_year + 1900, m = t.tm_mon + 1;
  const int d = t.tm_mday;
  y -= (m <= 2);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153u * (unsigned)(m + (m > 2 ? -3 : 9)) + 2u) / 5u + (unsigned)d - 1u;
  const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
  const int64_t days = (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
  const int64_t secs = days * 86400LL + t.tm_hour * 3600LL + t.tm_min * 60LL + t.tm_sec;
  return secs - 8 * 3600LL;              // 本地墙钟 → UTC 秒
}

// ---------------- 持久化状态 ----------------
struct RcState {
  int32_t  kPpb;            // 频偏率, 单位 ppb (694ppm = 694000)。0 = 未标定
  int64_t  anchorTrue;      // 锚点: 该点的**真实**时间 (unix)
  int64_t  anchorRtc;       // 锚点: 该点 RTC 的**原始读数** (unix)
  int64_t  lastRevTrue;     // 上次修订时刻 (= anchorTrue, 单独存是为了语义清晰)
  int64_t  lastCalTrue;     // 上次**成功**标定的真实时间 (用于 ≥14 天判定)
  uint8_t  calState;        // 0=空闲, 1=标定窗口进行中
  int64_t  calStartTrue;    // 窗口起点真实时间
  int64_t  calStartRtc;     // 窗口起点 RTC 原始读数
  // ★ 12h 到点后"继续等待联网"的截止时刻 (0 = 没在等待)。
  //   落盘的原因: 深睡/重启很频繁, 不落盘就会把 48h 重新计时、还会反复弹窗。
  int64_t  calWaitUntil;
  uint16_t samples;         // 有效标定样本数 (加权融合用)
  uint8_t  magic;           // 结构版本标记
};

#define RC_MAGIC 0x5A

static RcState s_st = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
static bool    s_loaded = false;

// ---------------- NVS 读写 ----------------
static void rcLoad() {
  if (s_loaded) return;
  s_loaded = true;
  Preferences p;
  if (!p.begin(RC_NS, true)) {
    Serial.println("[RTC标定] 无历史标定数据 (首次运行, k=0)");
    return;
  }
  const uint8_t magic = p.getUChar("magic", 0);
  if (magic != RC_MAGIC) {
    p.end();
    Serial.println("[RTC标定] 数据结构版本不符 → 按首次运行处理");
    return;
  }
  s_st.kPpb         = (int32_t)p.getInt("k", 0);
  s_st.anchorTrue   = (int64_t)p.getLong64("aT", 0);
  s_st.anchorRtc    = (int64_t)p.getLong64("aR", 0);
  s_st.lastRevTrue  = (int64_t)p.getLong64("rT", 0);
  s_st.lastCalTrue  = (int64_t)p.getLong64("cT", 0);
  s_st.calState     = p.getUChar("cS", 0);
  s_st.calStartTrue = (int64_t)p.getLong64("sT", 0);
  s_st.calStartRtc  = (int64_t)p.getLong64("sR", 0);
  s_st.calWaitUntil = (int64_t)p.getLong64("wU", 0);   // 旧记录没有这个键 → 0 = 没在等待
  s_st.samples      = p.getUShort("n", 0);
  s_st.magic        = RC_MAGIC;
  p.end();
  Serial.printf("[RTC标定] 已载入: k=%ld ppb (%.1f 秒/4h), 样本 %u, 标定态 %u%s\n",
                (long)s_st.kPpb, (double)s_st.kPpb * 14400.0 / 1e9,
                (unsigned)s_st.samples, (unsigned)s_st.calState,
                s_st.calWaitUntil ? " (等联网中)" : "");
}

static void rcSave() {
  Preferences p;
  if (!p.begin(RC_NS, false)) { Serial.println("[RTC标定] ✗ NVS 打开失败"); return; }
  s_st.magic = RC_MAGIC;
  p.putUChar("magic", RC_MAGIC);
  p.putInt("k", s_st.kPpb);
  p.putLong64("aT", s_st.anchorTrue);
  p.putLong64("aR", s_st.anchorRtc);
  p.putLong64("rT", s_st.lastRevTrue);
  p.putLong64("cT", s_st.lastCalTrue);
  p.putUChar("cS", s_st.calState);
  p.putLong64("sT", s_st.calStartTrue);
  p.putLong64("sR", s_st.calStartRtc);
  p.putLong64("wU", s_st.calWaitUntil);
  p.putUShort("n", s_st.samples);
  p.end();
}

// ---------------- 基础取数 ----------------
// RTC 原始读数 (unix 秒); 失败返回 0
static int64_t rcRtcRaw() {
  if (!g_rtcRead) return 0;
  struct tm t = {};
  if (!g_rtcRead(t)) return 0;
  return rcTmToEpoch(t);
}

// ★ 核心公式: 由 RTC 原始读数算出真实时间
static int64_t rcTrueFromRtc(int64_t rtcSec) {
  if (!s_st.anchorTrue) return rtcSec;          // 还没锚点 → 原样返回 (退回纯 RTC)
  const int64_t dRtc = rtcSec - s_st.anchorRtc;
  const double  dTrue = (double)dRtc * 1e9 / (1e9 + (double)s_st.kPpb);
  return s_st.anchorTrue + (int64_t)llround(dTrue);
}

// 当前真实时间 (主循环/显示用)
static int64_t rcNow() {
  const int64_t raw = rcRtcRaw();
  if (!raw) return 0;
  return rcTrueFromRtc(raw);
}

// ---------------- ② 常态修订: 只重置锚点, 不写 RTC ----------------
static void rcRevise(int64_t nowTrue, int64_t rtcRaw) {
  // ★ 差值要在覆盖 anchorRtc **之前**算, 否则打印恒为 0
  const int64_t since = (s_st.anchorRtc && rtcRaw > s_st.anchorRtc)
                        ? (rtcRaw - s_st.anchorRtc) : 0;
  s_st.anchorTrue  = nowTrue;
  s_st.anchorRtc   = rtcRaw;
  s_st.lastRevTrue = nowTrue;
  rcSave();
  Serial.printf("[RTC标定] 修订锚点: 真值=%lld RTC=%lld (自走 %lld 秒 = %.2f h)\n",
                (long long)nowTrue, (long long)rtcRaw,
                (long long)since, (double)since / 3600.0);
}

// 自走时长 (秒): 距上次修订, 用 RTC 原始差值即可 —— 判定 ≥3h 不需要高精度
static int64_t rcSinceRevise() {
  const int64_t raw = rcRtcRaw();
  if (!raw || !s_st.anchorRtc) return 0;
  return raw - s_st.anchorRtc;
}

// 是否该修订 (标定窗口期间一律不修 —— 那会毁掉采样)
static bool rcReviseDue() {
  if (s_st.calState == 1) return false;
  if (!s_st.anchorTrue) return true;             // 首次运行: 建立锚点
  return rcSinceRevise() >= RC_REVISE_SEC;
}

// ---------------- ③ 标定: 开窗 ----------------
//   由 main.cpp 在 "WiFi 已开 + NTP 已同步 + 距上次标定 ≥14 天" 时调用。
//   ★ 这是**整个流程里唯一一次写 RTC** —— 把采样起点钉准。
//   rtcWriteFn: 由 main.cpp 注入的"把 unix 本地时间写进 RTC"函数
typedef bool (*RcRtcWriteFn)(int64_t epochLocal);
static RcRtcWriteFn g_rtcWrite = nullptr;

static bool rcCalBegin(int64_t tNtp, int64_t rtcRawNow) {
  if (s_st.calState == 1) return false;
  bool wrote = false;
  if (g_rtcWrite) wrote = g_rtcWrite(tNtp);
  // ★★ 写 RTC 失败 → **本次不开窗** (2026-10-19) ★★
  //   窗口起点的价值全靠"把 RTC 钉到 tNtp"; 写不进去还硬开窗, 后面用
  //   calStartRtc = tNtp 去算 dRtc 会得到一个假样本 (k 直接跑飞)。
  //   典型失败原因: 快捷设置页的 Reload(回写闸门) 没开 / RTC 芯片异常。
  if (!wrote) {
    Serial.println("[RTC标定] ✗ 写 RTC(窗口起点) 失败 → 本次不开窗"
                   " (Reload 未启用 或 RTC 异常)");
    return false;
  }
  s_st.calState     = 1;
  s_st.calStartTrue = tNtp;
  s_st.calStartRtc  = tNtp;                      // 写完 RTC 后, RTC 读数就等于 tNtp
  s_st.calWaitUntil = 0;                         // 新窗口: 清掉上一次的"等联网"截止时刻
  // 锚点同步重置 → 从这一刻起系统时间由公式给出, 依然准确
  s_st.anchorTrue   = tNtp;
  s_st.anchorRtc    = tNtp;
  s_st.lastRevTrue  = tNtp;
  rcSave();
  Serial.printf("[RTC标定] ▶ 开窗: 起点=%lld, 写 RTC %s, 窗口 %d 小时\n",
                (long long)tNtp, wrote ? "成功" : "失败(!)", RC_CAL_WINDOW_SEC / 3600);
  return true;
}

//   关窗算 k。返回: 1=成功更新, 0=样本作废/野值丢弃, -1=窗口太短
static int rcCalFinish(int64_t tNtp2, int64_t rtcRaw2) {
  if (s_st.calState != 1) return 0;

  const int64_t dTrue = tNtp2 - s_st.calStartTrue;   // 真实经过
  const int64_t dRtc  = rtcRaw2 - s_st.calStartRtc;  // RTC 走过

  if (dTrue < RC_CAL_MIN_SEC || dRtc <= 0) {
    Serial.printf("[RTC标定] ✗ 窗口太短/异常 (真 %lld 秒, RTC %lld 秒) → 本次作废\n",
                  (long long)dTrue, (long long)dRtc);
    s_st.calState     = 0;
    s_st.calWaitUntil = 0;
    rcSave();
    return -1;
  }

  const int64_t kMeas = (int64_t)llround(((double)dRtc / (double)dTrue - 1.0) * 1e9);

  Serial.printf("[RTC标定] 采样完成: 窗口 %.2f h, 真 %lld s / RTC %lld s → 本次 k=%ld ppb (%.2f 秒/4h)\n",
                (double)dTrue / 3600.0, (long long)dTrue, (long long)dRtc,
                (long)kMeas, (double)kMeas * 14400.0 / 1e9);

  int result = 0;
  if (s_st.samples > 0 && llabs(kMeas - (int64_t)s_st.kPpb) > RC_WILD_PPB) {
    Serial.printf("[RTC标定] ⚠ 本次偏差 |Δ|=%lld ppb > %d ppm, 判为野值 → 丢弃\n",
                  (long long)llabs(kMeas - (int64_t)s_st.kPpb), RC_WILD_PPB / 1000);
  } else {
    if (s_st.samples == 0) {
      s_st.kPpb = (int32_t)kMeas;                // 第一个样本: 直接采用
    } else {
      double w = (double)dTrue / ((double)dTrue + (double)RC_W_REF_SEC);
      if (w > RC_W_MAX) w = RC_W_MAX;            // 单次最多修一半, 防一次跳太多
      s_st.kPpb = (int32_t)llround((1.0 - w) * (double)s_st.kPpb + w * (double)kMeas);
    }
    s_st.samples++;
    result = 1;
    Serial.printf("[RTC标定] ✓ k 更新为 %ld ppb (%.2f 秒/4h, %.1f s/天), 样本 %u\n",
                  (long)s_st.kPpb, (double)s_st.kPpb * 14400.0 / 1e9,
                  (double)s_st.kPpb * 86400.0 / 1e9, (unsigned)s_st.samples);
  }

  // 关窗: 无论样本是否被采纳, 都要把锚点挪到"现在"并退出标定态
  s_st.lastCalTrue  = tNtp2;
  s_st.calState     = 0;
  s_st.calWaitUntil = 0;
  s_st.anchorTrue   = tNtp2;
  s_st.anchorRtc    = rtcRaw2;
  s_st.lastRevTrue  = tNtp2;
  rcSave();
  return result;
}

// 取消本次标定: 等待超时 / 窗口内 RTC 变得不可信 (由 main.cpp 调用):
// 恢复可回写状态, 保留旧 k
static void rcCalAbort() {
  if (s_st.calState != 1) return;
  s_st.calState     = 0;
  s_st.calWaitUntil = 0;
  rcSave();
  Serial.println("[RTC标定] ✗ 本次标定作废 → 丢弃本次测量数据, 保留原有 k");
}

// ---------------- ③b "没网时继续采样" 的延长等待 (2026-10-15 按需求) ----------------
//   背景: 12h 窗口到点要联网才能算 k, 但用户身边常常没有可靠 AP —— 选"否"时
//         旧实现直接 rcCalAbort() 把整整 12h 的干净采样丢掉, 下次又得从头等 12h。
//   现在: 选"否" → rcCalWaitBegin() 记下截止时刻 (nowTrue + 48h, 落 NVS),
//         窗口**保持打开** (calState 仍为 1 → 采样窗口内"禁止一切 RTC 写"照旧生效,
//         RTC 继续自由走时, 采样一直在累积);
//         期间只要 NTP 真对上 → main.cpp 立刻 rcCalFinish() 用更长窗口结算;
//         到 48h 仍没网 → main.cpp 才 rcCalAbort() 作废。
//   ★ 截止时刻必须落盘: 本机 60s 无操作就深睡(重启), 不落盘会反复弹窗、还会重新计时。
static void rcCalWaitBegin(int64_t nowTrue) {
  if (s_st.calState != 1) return;
  s_st.calWaitUntil = nowTrue + RC_CAL_WAIT_MAX_SEC;
  rcSave();
  Serial.printf("[RTC标定] ⏳ 继续采样并等待联网: 最长再等 %lld 小时"
                " (截止 %lld, 期间拿到 NTP 立刻结算)\n",
                (long long)(RC_CAL_WAIT_MAX_SEC / 3600), (long long)s_st.calWaitUntil);
}

static bool rcCalWaiting() {
  return (s_st.calState == 1 && s_st.calWaitUntil != 0);
}
static bool rcCalWaitExpired(int64_t nowTrue) {
  return (s_st.calState == 1 && s_st.calWaitUntil != 0 && nowTrue >= s_st.calWaitUntil);
}
static int64_t rcCalWaitLeftSec(int64_t nowTrue) {   // UI/日志用: 还剩多少秒
  if (!rcCalWaiting()) return 0;
  const int64_t d = s_st.calWaitUntil - nowTrue;
  return d > 0 ? d : 0;
}

// 标定窗口是否已到期 (到期后 main.cpp 去尝试 NTP, 拿不到就弹窗)
static bool rcCalWindowElapsed() {
  if (s_st.calState != 1) return false;
  const int64_t raw = rcRtcRaw();
  if (!raw) return false;
  return (raw - s_st.calStartRtc) >= RC_CAL_WINDOW_SEC;
}

// 是否可以开新窗口: 距上次成功标定 ≥14 天
static bool rcCalDue(int64_t nowTrue) {
  if (s_st.calState == 1) return false;
  if (!s_st.lastCalTrue) return true;            // 从没标定过 → 允许
  return (nowTrue - s_st.lastCalTrue) >= RC_CAL_PERIOD_SEC;
}

// ---------------- 异常与重置 ----------------
// 用户手动改时间 / 检测到 RTC 倒退 → 锚点作废, 标定中断
static void rcResetAnchors(int64_t nowTrue, int64_t rtcRawNow) {
  s_st.anchorTrue  = nowTrue;
  s_st.anchorRtc   = rtcRawNow;
  s_st.lastRevTrue = nowTrue;
  if (s_st.calState == 1) {
    s_st.calState     = 0;
    s_st.calWaitUntil = 0;
    Serial.println("[RTC标定] ⚠ 时间被手动改动 → 本次标定作废");
  }
  rcSave();
}

// RTC 数据可信性粗判: 与锚点相比倒退太多, 或落在不合理区间
static bool rcLooksSane(int64_t rtcSec) {
  if (rtcSec < 1600000000LL) return false;                 // < 2020-09 → 不可能
  if (rtcSec > 4102444800LL) return false;                 // > 2100-01 → 不可能
  if (s_st.anchorRtc && rtcSec < s_st.anchorRtc - 86400LL) return false;  // 倒退 >1 天
  return true;
}

// ---------------- 只读访问 (UI / 日志用) ----------------
static int32_t rcK()        { return s_st.kPpb; }
static inline uint16_t rcSamples() { return s_st.samples; }   // 历史成功标定次数
static int64_t rcCalStartTrue() { return s_st.calStartTrue; }   // 本窗口起点 (算总窗口用)
static bool  rcCalActive()  { return s_st.calState == 1; }
static int64_t rcLastRev()  { return s_st.lastRevTrue; }
static int64_t rcLastCal()  { return s_st.lastCalTrue; }

}  // namespace rc
