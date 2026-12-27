// ============================================================
// LiwareElectron Gen1 Standard — 主界面 GUI (基础版)
// ------------------------------------------------------------
// 屏幕: 2.9寸黑白电子纸 GDEW029T5D (UC8151D) / GDEY029T94 (SSD1680), 296x128, rotation 3 横屏
//       开机按 NVS 记录 + BUSY 空闲电平自动识别，结果写回 NVS
// 输入: 三路电容触摸 UP=GPIO32 / DN=GPIO27 / MID=GPIO33
//
// 布局 (示意, 坐标见下表):
//   ┌─────────────────┬───────────────────────────────┐
//   │ 综合组件         │ (WiFi)(BT)          3.97V (B) │
//   │ 26/09/26   肥城  ├───────────────┬───────────────┤
//   │                 │    图书馆     │     图库      │
//   │      00         ├───────┬───────┼───────┬───────┤
//   │      51         │ 天气  │ 游戏  │ 单词  │       │
//   │                 ├───────┴───────┴───────┤ 音乐  │
//   │   晴 26°C        │         设置          │       │
//   └─────────────────┴───────────────────────┴───────┘
//
// ★ 焦点与按键:
//   · 8 个焦点项, 开机默认停在「综合组件」(最左侧);
//   · UP/DN 短按: 按顺序前后移动 (循环)
//       综合组件 → 图书馆 → 图库 → 天气 → 游戏 → 单词 → 音乐 → 设置 → 回到综合组件
//   · UP/DN 长按: 直接跳到「上一行 / 下一行」的首个元素
//       行分组: [综合组件] [图书馆·图库] [天气·游戏·单词·音乐] [设置]
//   · MID 短按: 整屏重绘 (消除局部刷新残影)
//
// ★ 刷新策略:
//   · 开机整屏全刷一次;
//   · 之后每次焦点切换只做**局部刷新** —— 刷新范围 = 新旧焦点矩形之并集,
//     并重绘所有与该范围相交的元素 (e-ink 局刷会清空窗口, 相交元素必须补画)。
//
// ★ 三个页面:
//   · 主界面   : 综合组件 + 7 个功能入口;
//   · 快捷设置页: 4x2 共 8 个开关, **长按 MID 从主界面进入**;
//                MID 短按 = 切换开关, 光标停在 Exit 上按 MID 返回主界面;
//                本页**不响应**长按 MID (该退出方式已按要求取消);
//   · 音量调节页: 在设置页把光标停在 Volume 上按 MID 弹出;
//                UP/DN 短按增减音量, MID 短按或长按均返回快捷设置页;
//                长按 UP/DN 会以 500ms 为周期自动连发 ±1。
//
// ★ 音量条形态:
//   · 0        → 只画空槽 (无填充);
//   · 1        → 左侧一个圆形 (直径 = 槽内部高度);
//   · 2..20    → 从圆形宽度到满格宽度之间线性插值;
//   · VOL_MAX  → 填满整个内槽。
//
// ★ DarkMode:
//   · 快捷设置页的 DarkMode 开关打开后, **整个屏幕**配色整体反转
//     (纸白↔墨黑), 相当于给全屏套了一层反色遮罩;
//   · 主界面 / 设置页 / 音量页 三页同时生效;
//   · 切换瞬间做一次整屏全刷 (颜色整体变化, 局刷无法覆盖)。
// ============================================================

#include <GxEPD2_BW.h>   // 已内含全部 BW 驱动 (含 GxEPD2_290_T5D / GDEY029T94)
#include <new>           // placement new: 运行时在共享存储里构造选中的屏幕对象
#include <U8g2_for_Adafruit_GFX.h>
#include <SD_MMC.h>      // SD 卡 (音乐文件扫描)
#include "Storage.h"     // ★ 2026-11-05: SD / 机身存储(SPIFFS) 统一访问层
#include "driver/sdmmc_host.h" // ★ sdmmc_host_deinit(): SD 失败重试前必须释放 host
#include <esp_task_wdt.h> // 时间灰度多轮刷新约 20s, 需喂看门狗
#include <esp_heap_caps.h> // heap_caps_malloc: 把大缓冲放进 PSRAM
#include <Preferences.h>   // NVS: 音量/切歌/主题/歌词等设置持久化
#include <esp_sntp.h>      // ★ sntp_get_sync_status(): 判定 SNTP 是否**真的**收到过应答
#include <esp_sleep.h>     // ★ 深度睡眠 (时钟界面休眠; 触摸 MID / 定时器 唤醒)
#include <WiFi.h>          // ★ 配网模式: SoftAP + STA 扫描/连接
#include <WebServer.h>     // ★ 配网页面 (强制门户指向它)
#include <DNSServer.h>     // ★ 强制门户: 劫持所有 DNS 查询到本机
#include <DS1302.h>        // ★ 备用电池 RTC (三线: CE/IO/SCLK)
#include "MusicMeta.h"   // MP3/FLAC/WAV 元数据解析 + 内嵌封面定位
#include "Lyric.h"       // ★ LRC 歌词引擎 (解析 + 分页 + 密集组合并 + 局刷延迟补偿)
#include "CoverArt.h"    // 封面解码 (TJpgDec/pngle)
#include "Gallery.h"     // ★ 图库数据层: SD 扫描 + 图片解码 (JPEG/PNG/BMP) → 全屏灰度
#include "AudioCore.h"   // ★ 音频核心: 解码任务 + 环缓冲 + SD 预读 + A2DP 数据回调
#include "BtCore.h"      // 蓝牙栈 (从 modules/BTremote 整段提取)
#include "BtGui.h"       // 蓝牙栈的 GUI 适配层 (含「仅 BLE」模式与 RSSI 排序)
#include "LiwareSmartPrint.h"  // 多语言智能排版: 逐字符自动挑字体 (中/日/韩/Emoji)
#include "Fonts.h"             // 字体注册表 (全部是 U8g2 内置字体, 无需额外字库)
#include "IPA_12.c"            // ★ 国际音标 12px 字库 (单词卡专用, tools/make_ipa_font.py 生成)
#include "WordCard.h"
#include "BookLib.h"           // ★ 我的书库 数据层 (/Novels 扫描 + 最近阅读排序 + 设置项)
#include "BookRead.h"          // ★ 阅读引擎 (页缓存/索引/进度/排版)
#include "RtcCal.h"            // ★ DS1302 走时误差标定/修订          // ★ 电子单词卡 数据层 (PSRAM 整本缓存)
// 注: WordCardUI.h 依赖 display / styleText / C_INK() 等, 必须放在本文件后半部包含

// ==================== 引脚 ====================
#define EPD_CS        12
#define EPD_DC        21
#define EPD_RST       19
#define EPD_BUSY      4
#define EPD_PWR_PIN   26      // 屏电源, 低电平有效
#define SD_PWR_PIN    25      // SD 卡电源, 高电平有效 (音乐文件)
#define SD_CD_PIN     37      // 卡检测 (经反相器: 高 = 卡在位)

#define TOUCH_UP      32
#define TOUCH_DN      27
#define TOUCH_MI      33

// ---- 电池 / 充电检测 (见下方"电池与充电"一节) ----
#define BAT_ADC_PIN   35      // 电池电压: 经两个 10K 分压后进 ADC1_CH7, 实际电压 = ADC × 2
#define BAT_CHG_PIN   36      // 正在充电 (低有效) → 电压位置显示"正在充电中"
#define BAT_FULL_PIN  38      // 已充满   (低有效) → 电压位置显示"电池已充满" + 电量满
#define BAT_SEL_PIN   34      // 电池图标选择 (见 drawBatteryIcon: >1V 用位图, 否则自绘)

// ==================== RTC (DS1302 备用电池时钟) ====================
//   DS1302 三线: CE(RST) / IO(DAT) / SCLK
//   ★ 没接 RTC 时把 RTC_ENABLED 改成 0
#define RTC_SCLK_PIN   13     // DS1302 SCLK  → GPIO13 (SCK)
#define RTC_IO_PIN     22     // DS1302 IO    → GPIO22 (DAT)
#define RTC_CE_PIN      5     // DS1302 CE/RST→ GPIO5
#define RTC_ENABLED     1     // 没有接 DS1302 时改成 0

#define ROTATION      3       // 横屏 (296x128)
#define EPD_PANEL_WIDTH   128 // 两种 2.9" 屏的面板原始分辨率
#define EPD_PANEL_HEIGHT  296

// ============================================================
// ★★ 固件版本号 (2026-10-28) ★★
// ------------------------------------------------------------
//   需求: "为了指示用户系统版本, 冷启动加一个和 Lite 一样的启动页面,
//          版本号和系统一致"。
//   ★ **发版时只改这一行**: 冷启动 LOGO 页 / 固件更新页 / OTA 版本比较
//     全都读它, 不会出现"三个地方版本号不一样"。
//   ★ 格式必须是 v主.次 (如 "v1.0"), OTA 用 otaParseVer() 解析成
//     v1.0 → 100 / v5.2 → 502 再和服务器 lastestVersion.txt 比较。
// ============================================================
#define FW_VERSION    "v1.1"

// ============================================================
// ★ 配网模式 (AP + 强制门户) —— 与配网页面显示的参数一一对应
// ------------------------------------------------------------
//   主界面在 WiFi 图标上**长按**进入。屏幕左侧显示二维码, 右侧是名称/密码/网址。
//   手机连上本热点后, 强制门户会自动跳转到配网页面 (192.168.4.1):
//   页面里扫描附近 WiFi → 点选 → 输密码 → 提交, 凭证写入 NVS。
//   之后在设备端**长按 MID 重启**, 下次开机由开机流程读取凭证联网。
// ============================================================
#define AP_SSID        "LiwareElectron Gen1"
#define AP_PASS        "LiwareTech"        // 至少 8 位, 否则 softAP 会退化成开放网络
#define AP_WEB_IP      "192.168.4.1"
#define AP_WEB_PORT    80
#define WIFI_CFG_NS    "wificfg"           // 配网凭证的 NVS 命名空间
#define AP_STA_TRY_MS  15000UL             // 网页提交后等连接结果的上限

// ==================== 图标 ====================
// 所有单色位图统一放在 PicData.h (命名规范: <名称>_StyleA_<尺寸>)
#include "PicData.h"
// ★ 厂商 / TidelOS LOGO (冷启动页用; 与 Lite 同一套位图)
#include <liwareTidelOS_image.h>
#include "GaiaSpp.h"           // ★ MoonDrop Link: GAIA over SPP (耳机控制)

#define ICON_SZ 16      // 状态栏 / 快捷设置页的图标尺寸

// ==================== 显示对象 ====================
// 主驱动: GxEPD2_BW —— 整个 GUI (黑白 + 局刷, 快) 归它管
//
// ★★ 刷新闸门 (GatedDisplay) ★★
// ------------------------------------------------------------
//   目的: 一个消费周期内攒下的 N 次同向操作 (例如 2 次 UP), 只把**最终结果**
//         刷一次屏, 不一步步展示中间过程。
//   做法: 关闸期间 nextPage() 直接返回 false —— 绘制照常写进 GxEPD2 的内存
//         缓冲, 但**一个像素都不推给面板**; 同时把"本应刷新的窗口"并进脏区。
//         开闸后按当前页面把脏区重绘一次, 一步到位。
//   ★ 安全性: GxEPD2_BW 的绘制只写内存, 真正刷屏只发生在 nextPage() 里
//     (_Update_Part / _Update_Full) —— 所以拦掉 nextPage() 就是"只画不刷",
//     不存在半屏或花屏风险。
// ============================================================
static volatile bool g_paintGateOpen = true;    // true = 正常刷屏
// ★★ 屏幕电源状态 (书库「屏幕断电时间」用, 2026-10) ★★
//   false = 已把 EPD_VCC 拉高断电。此时所有 nextPage() 一律不推面板 ——
//   断电后 SPI 写进面板是无效的, 还会在重新上电时留下半屏花屏。
//   重新上电必须走 bookEpdPowerOn(): 上电 → 等 60ms → epdInit() → 全刷。
static bool     g_epdPowered = true;
static bool    g_paintWinPartial = false;       // 当前生效的是局刷窗口还是整屏
static uint16_t g_paintWinX = 0, g_paintWinY = 0, g_paintWinW = 0, g_paintWinH = 0;
static bool    g_paintDirty = false;            // 关闸期间累积的脏区 (并集)
static int16_t g_dirtyX0 = 0, g_dirtyY0 = 0, g_dirtyX1 = 0, g_dirtyY1 = 0;

static void paintDirtyAdd(int16_t x, int16_t y, int16_t w, int16_t h) {
  if (w <= 0 || h <= 0) return;
  int16_t x1 = (int16_t)(x + w), y1 = (int16_t)(y + h);
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x1 > (int16_t)EPD_PANEL_WIDTH)  x1 = (int16_t)EPD_PANEL_WIDTH;
  if (y1 > (int16_t)EPD_PANEL_HEIGHT) y1 = (int16_t)EPD_PANEL_HEIGHT;
  if (!g_paintDirty) {
    g_dirtyX0 = x; g_dirtyY0 = y; g_dirtyX1 = x1; g_dirtyY1 = y1; g_paintDirty = true;
    return;
  }
  if (x  < g_dirtyX0) g_dirtyX0 = x;
  if (y  < g_dirtyY0) g_dirtyY0 = y;
  if (x1 > g_dirtyX1) g_dirtyX1 = x1;
  if (y1 > g_dirtyY1) g_dirtyY1 = y1;
}

// ==================== ★ 刷新耗时实测 ====================
//   局刷/全刷的实际耗时与**面板批次、温度**强相关, 写死一个值必然有偏差 ——
//   而歌词的"提前量"就是按局刷耗时算的 (偏了就早一句/晚一句)。
//   做法: 在 GatedDisplay::nextPage() 上给**每一次真实刷新**计时, 按局刷/全刷分类;
//         开机首帧全刷天然被测到, 再主动做一次局刷就有初值; 之后持续校准。
//   实测值只在 RAM (每次开机重测) —— 批次差异固定, 温度漂移靠重测跟上。
static uint16_t g_partRefreshMs = 1230;   // 局刷实测 (ms)
static uint16_t g_fullRefreshMs = 3460;   // 全刷实测 (ms)
static bool     g_partMeasured  = false;
static bool     g_fullMeasured  = false;

static void refreshTimingRecord(uint32_t us, bool partial) {
  const uint32_t ms = (us + 500u) / 1000u;            // 四舍五入到 ms
  if (ms < 200u || ms > 8000u) return;                // 明显不是一次真刷新 → 丢弃
  if (partial) {
    // 局刷: 第一次直接采纳, 之后按 1/4 权重平滑 (跟上漂移, 又不被单次抖动带跑)
    g_partRefreshMs = g_partMeasured ? (uint16_t)((g_partRefreshMs * 3u + ms) / 4u) : (uint16_t)ms;
    g_partMeasured  = true;
    lyrSetPartMs(g_partRefreshMs);                    // ★ 歌词提前量 = 实测局刷耗时
  } else {
    g_fullRefreshMs = g_fullMeasured ? (uint16_t)((g_fullRefreshMs * 3u + ms) / 4u) : (uint16_t)ms;
    g_fullMeasured  = true;
    lyrSetFullMs(g_fullRefreshMs);
  }
}

// ============================================================
// ★ 电池"电压区"与搭车刷新标记 (2026-10-14)
// ------------------------------------------------------------
//   各页顶栏右侧那一块 = 电池图标 + 电压/充电状态文字 (位置基本一致, 都在这里)。
//   把它定义成常量后, GatedDisplay 每次**真实刷新**都能判断"这一刷有没有把电池区
//   刷进去"; 刷进去了 → 屏幕上电压已经是最新值, 就不必再为它单独局刷一次。
//   ★ 这就是需求里的"顺便刷": 各页顶栏本来每次刷新都会重画电池, 不额外花时间。
// ============================================================
#define BAT_AREA_X   248
#define BAT_AREA_Y   0
#define BAT_AREA_W   48
#define BAT_AREA_H   20

// ★ 电压**独立**局刷的最快间隔: 30s。期间若有别的刷屏盖住电池区就顺便刷掉。
#define BAT_PAINT_MIN_MS  30000UL

// ★ 这两个变量在 GatedDisplay::nextPage() 里要用, 所以定义必须提前到类之前。
static bool          g_batNeedsPaint = false;   // 电压/充电状态有变化, 等待上屏
static unsigned long g_batPaintedAt  = 0;       // 上次电压**真正上屏**的时刻 (ms)

template <typename Driver>
class GatedDisplay : public GxEPD2_BW<Driver, Driver::HEIGHT> {
  using Base = GxEPD2_BW<Driver, Driver::HEIGHT>;
public:
  template <typename... Args>
  explicit GatedDisplay(Args&&... args) : Base(static_cast<Args&&>(args)...) {}

  using Base::setPartialWindow;          // 保留基类的灰度重载, 别被下面的覆写隐藏

  // ★ 签名必须与基类**完全一致** (uint16_t), 否则不是覆写而是重载 →
  //   调用点传 int 时两个候选都需要窄化转换, 直接编译歧义。
  void setPartialWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
    g_paintWinPartial = true;
    g_paintWinX = x; g_paintWinY = y; g_paintWinW = w; g_paintWinH = h;
    Base::setPartialWindow(x, y, w, h);
  }
  void setFullWindow() {
    g_paintWinPartial = false;
    Base::setFullWindow();
  }
  void firstPage() { Base::firstPage(); }     // 照常准备缓冲 (不推面板)
  bool nextPage() {
    if (!g_epdPowered) return false;          // ★ 屏幕已断电: 一个像素都不推
    if (!g_paintGateOpen) {                   // ★ 关闸: 不刷屏, 只记脏区
      if (g_paintWinPartial) paintDirtyAdd((int16_t)g_paintWinX, (int16_t)g_paintWinY,
                                           (int16_t)g_paintWinW, (int16_t)g_paintWinH);
      else                   paintDirtyAdd(0, 0, (int16_t)Base::WIDTH, (int16_t)Base::HEIGHT);
      return false;                           // 结束 do-while, 一个像素都不推
    }
    // ★★ 给这一次真实刷新计时 (局刷/全刷分开记) —— 面板批次/温度不同, 耗时不同,
    //    歌词提前量等依赖它的地方一律用实测值, 不再吃写死的常数。
    const uint32_t t0 = micros();
    const bool     r  = Base::nextPage();
    const uint32_t us = micros() - t0;
    if (us > 20000u) refreshTimingRecord(us, g_paintWinPartial);   // >20ms 才算一次真刷新
    // ★★ 电压"搭车"判定 (2026-10-14) ★★
    //   这一次真刷新的窗口只要盖住了"电池/电压区", 屏幕上的电压就已经是最新值 →
    //   记成已刷新并清掉待刷标记, 于是 loop 里不会为了电压再单独局刷一次。
    //   (各页顶栏都会重画电池, 所以这条几乎总能命中, 且不额外花任何刷新时间。)
    if (us > 20000u) {
      const int wx = g_paintWinPartial ? (int)g_paintWinX : 0;
      const int wy = g_paintWinPartial ? (int)g_paintWinY : 0;
      const int ww = g_paintWinPartial ? (int)g_paintWinW : (int)Base::WIDTH;
      const int wh = g_paintWinPartial ? (int)g_paintWinH : (int)Base::HEIGHT;
      if (wx < BAT_AREA_X + BAT_AREA_W && wx + ww > BAT_AREA_X &&
          wy < BAT_AREA_Y + BAT_AREA_H && wy + wh > BAT_AREA_Y) {
        g_batNeedsPaint = false;
        g_batPaintedAt  = millis();
      }
    }
    return r;
  }
};

// ==================== 屏幕型号 (T5D / T94) ====================
// 编译开关：
//   EPD_SUPPORT_T5D / EPD_SUPPORT_T94：是否编入对应驱动
//   EPD_PANEL_AUTODETECT：1 = 开机按 NVS 记录 → BUSY 空闲电平自动选屏；
//                         0 = 固定使用 EPD_PANEL_DEFAULT（0=T5D，1=T94）
#ifndef EPD_SUPPORT_T5D
#define EPD_SUPPORT_T5D 1
#endif
#ifndef EPD_SUPPORT_T94
#define EPD_SUPPORT_T94 1
#endif
#ifndef EPD_PANEL_AUTODETECT
#define EPD_PANEL_AUTODETECT 1
#endif
#ifndef EPD_PANEL_DEFAULT
#define EPD_PANEL_DEFAULT 0
#endif
#if !EPD_SUPPORT_T5D && !EPD_SUPPORT_T94
#error "至少启用 EPD_SUPPORT_T5D 或 EPD_SUPPORT_T94 之一"
#endif

enum : uint8_t {
  EPD_PANEL_ID_T5D  = 0,
  EPD_PANEL_ID_T94  = 1,
  EPD_PANEL_ID_NONE = 0xFF
};

// 两个 GxEPD2_BW 对象共用同一块静态存储：开机只构造实际选中的那个，
// 避免同时占两份 4736B 的页面缓冲（内部 RAM 要留给蓝牙栈和音频）。
union EpdDisplaySlot {
#if EPD_SUPPORT_T5D
  GatedDisplay<GxEPD2_290_T5D> t5d;
#endif
#if EPD_SUPPORT_T94
  GatedDisplay<GxEPD2_290_GDEY029T94> t94;
#endif
  EpdDisplaySlot() {}
  ~EpdDisplaySlot() {}
};
static EpdDisplaySlot g_epdSlot;
static GxEPD2_GFX*    g_display = nullptr;
static uint8_t        g_epdPanelId = EPD_PANEL_ID_NONE;
#if EPD_SUPPORT_T5D
static GxEPD2_290_T5D* g_epdT5D = nullptr;
#endif
#if EPD_SUPPORT_T94
static GxEPD2_290_GDEY029T94* g_epdT94 = nullptr;
#endif

static inline bool epdIsT94() { return g_epdPanelId == EPD_PANEL_ID_T94; }

// 原全局对象 display 改为指针解引用，界面绘制代码无需改动。
#define display (*g_display)

U8G2_FOR_ADAFRUIT_GFX u8g2Fonts;

// ==================== 灰度通道统一入口 ====================
// 主程序不再直接访问 display.epd2；这里按当前面板转发给对应驱动。
// T94 目前只实现 4 灰度；8/16 级时间灰度在 main.cpp 中回退为 4 灰度。
struct EpdGreyControl {
  void setBorderBlack(bool on) {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->setBorderBlack(on); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->setBorderBlack(on);
#else
    (void)on;
#endif
  }
  void setGreyScale(uint8_t k) {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->setGreyScale(k); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->setGreyScale(k);
#else
    (void)k;
#endif
  }
  void writeImage_4G(const uint8_t* bm, uint8_t bpp, int16_t x, int16_t y, int16_t w, int16_t h,
                     bool invert = false, bool mirror_y = false, bool pgm = false) {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->writeImage_4G(bm, bpp, x, y, w, h, invert, mirror_y, pgm); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->writeImage_4G(bm, bpp, x, y, w, h, invert, mirror_y, pgm);
#else
    (void)bm; (void)bpp; (void)x; (void)y; (void)w; (void)h;
    (void)invert; (void)mirror_y; (void)pgm;
#endif
  }
  void refreshGrey() {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->refreshGrey(); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->refreshGrey();
#endif
  }
  void powerOff() {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->powerOff(); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->powerOff();
#endif
  }
  void endGreyMode() {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->endGreyMode(); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->endGreyMode();
#endif
  }
  void writeImageForFullRefresh(const uint8_t* bm, int16_t x, int16_t y, int16_t w, int16_t h,
                                bool invert = false, bool mirror_y = false, bool pgm = false) {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->writeImageForFullRefresh(bm, x, y, w, h, invert, mirror_y, pgm); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->writeImageForFullRefresh(bm, x, y, w, h, invert, mirror_y, pgm);
#else
    (void)bm; (void)x; (void)y; (void)w; (void)h;
    (void)invert; (void)mirror_y; (void)pgm;
#endif
  }
  void clearScreenStrong(uint8_t value = 0xFF) {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->clearScreenStrong(value); return; }
#endif
#if EPD_SUPPORT_T94
    if (g_epdT94) g_epdT94->clearScreenStrong(value);
#else
    (void)value;
#endif
  }
  // 8/16 级时间灰度仅 T5D 支持；T94 的调用点已在前面提前回退到 4 灰度。
  void writeGreyPlanes(const uint8_t* prev, const uint8_t* cur) {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->writeGreyPlanes(prev, cur); return; }
#endif
    (void)prev; (void)cur;
    Serial.println("[灰度] 当前屏幕不支持 8/16 级时间灰度");
  }
  void setGreyLUT(uint8_t ww, uint8_t bb, uint8_t wb, uint8_t bw, uint8_t vcom) {
#if EPD_SUPPORT_T5D
    if (g_epdT5D) { g_epdT5D->setGreyLUT(ww, bb, wb, bw, vcom); return; }
#endif
    (void)ww; (void)bb; (void)wb; (void)bw; (void)vcom;
  }
};
static EpdGreyControl epdGrey;

// 封面 4/8/16 灰度与图库灰度都走同一个 display；由 g_coverGrey / g_galGrey 决定档位。
// T94 上 8/16 级先回退到 4 灰度（见 greyRenderTimeBuf）。

// ==================== 字体 ====================
// 全部取自 Fonts.h 的注册表。LiwareSmartPrint 会在**同高度**字体链里逐字符
// 兜底, 所以界面文字可以直接混中日韩与 Emoji, 无需手动切字体。
#define FONT_CN     Font_Chinese12   // 界面主字体 (中文; 缺字 → 日/韩/Emoji)
#define FONT_CLOCK  Font_BigClock    // 大号时间 (纯数字)
#define FONT_CLOCK_BIG Font_HugeClock // ★ 休眠时钟的大号时间 (62px, 约 1.6 倍)
#define FONT_VOLT   Font_Volt        // 电池电压 (纯数字)

// ==================== 无线状态 (顶部图标的数据源) ====================
// 由快捷设置页的开关同步过来 (见 ctrlToggle); 连接状态由 BT 页 / 配网流程设置。
// 显示规则见 drawRadioIcons()。
static bool g_wifiOn      = false;
static bool g_btOn        = false;   // 经典蓝牙 (BR/EDR) 开关
static bool g_bleOn       = false;   // BLE 开关
static bool g_btConnected = false;   // 经典蓝牙已配对/已连接
static bool g_blePaired   = false;   // BLE 已配对 (仅 BLE 模式下用它选图标)

// ============================================================
// ★★ 「翻页器发起的音频模式」→ 自动切回 BLE (2026-10-28 按需求) ★★
// ------------------------------------------------------------
//   场景 (用户定义): BLE 翻页器正连着设备, 此时按音乐 →
//     引导页「去连接音频设备」会**关 BLE、开经典 BT** 去配对耳机;
//     从这一刻起, 本次音频流程算作"由翻页器发起" (g_musicByBle = true)。
//   在此模式下追加三条行为 (原逻辑一律保留, 只在这些条件满足时接管):
//     ① 播放设置页把「蓝牙」切成"关" (= 退出音乐回主界面) → 关BT / 开BLE;
//     ② 耳机断链且 4 次自动回连全部失败 → 退回主界面 + 关BT / 开BLE;
//     ③ 进入休眠 (自动休眠或被翻页器按键休眠) → 把开关落盘成 BT关/BLE开,
//        这样下次开机 (深睡唤醒 = 重启) 只会起纯 BLE 栈并回连翻页器。
//   另外: 翻页器的"拍照键"不再立刻休眠, 先显示休眠确认页, 1 分钟内无任何
//   输入 (本机触摸/按键 或 BLE 翻页器按键) 才正式休眠, 有输入则回到原页面。
//   ★ 全部行为由下面的编译开关控制, 改成 false 即完全恢复旧逻辑
//     (const 让编译器把整段代码折掉, 不占 RAM、不影响时序)。
// ============================================================
static const bool AutoBLEMode = true;   // ★ 编译开关: true = 启用本套新逻辑
static bool g_musicByBle      = false;  // 本次音频模式是否由 BLE 翻页器发起
#define SLEEP_ASK_MS  60000UL           // 休眠确认页: 多久无输入就正式休眠

// WiFi 是否真的连上了路由器 (不是"开关是否打开") 定义在配网模块里
static bool wifiLinkUp();
// 开机/打开开关时自动联网 (定义在配网模块里)
static void wifiConnectFromNvs();

// ==================== 深色模式 (整屏反色遮罩) ====================
static bool g_darkMode = false;

static inline uint16_t C_PAPER() { return g_darkMode ? GxEPD_BLACK : GxEPD_WHITE; }
static inline uint16_t C_INK()   { return g_darkMode ? GxEPD_WHITE : GxEPD_BLACK; }

// 触摸阈值档位切换 (定义在触摸区; 这里先声明, 供音乐全刷等处调用)
static void touchSetStrict(bool on);

// ==================== 布局 ====================
#define SB_X   100
#define SB_Y   1
#define SB_W   194
#define SB_H   19

struct GuiItem {
  const char* label;
  int16_t x, y, w, h;
  uint8_t radius;
};

#define ITEM_COUNT 8

static const GuiItem ITEMS[ITEM_COUNT] = {
  {  nullptr,     2,   3,  96, 122,   7 },
  {  "图书馆",   104,  20,  92,  27,   5 },
  {  "图库",     200,  20,  92,  27,   5 },
  {  "天气",     104,  51,  42,  44,   6 },
  {  "应用",     150,  51,  42,  44,   6 },
  {  "单词",     196,  51,  42,  44,   6 },
  {  "音乐",     242,  51,  50,  71,   6 },
  {  "设置",     104,  98, 134,  24,   5 },
};

#define ROW_COUNT 4
static const uint8_t ROW_OF[ITEM_COUNT]  = { 0, 1, 1, 2, 2, 2, 2, 3 };
static const uint8_t ROW_FIRST[ROW_COUNT] = { 0, 1, 3, 7 };

// ==================== 时间 (WiFi 联网 → NTP → DS1302 RTC) ====================
// ★ 硬件: DS1302 备用电池时钟 (CE / IO / SCLK 三线)
//   上电后时间来源优先级: 已同步的系统时间(SNTP) > DS1302 > 编译时间
//   联网成功后把系统时间写回 DS1302, 这样离线开机也有正确时间。
//   (NTP 用 ESP32 自带的 SNTP, 不需要额外库)
//
// ★★ RTC 基准 = **本地墙钟时间 (local wall clock)**, 读写都不做时区运算 ★★
//   曾经的实现约定"RTC 存 UTC": 读的时候 tmToEpochUtc + localtime_r 加 8 小时,
//   写的时候 mktime + gmtime_r 减 8 小时。这要求"芯片里确实存着 UTC"与
//   "newlib 的 mktime 严格按 TZ 解释"两条同时成立, 任一条不成立就整整差 8 小时。
//   实测故障: 开机首帧显示 09:29 (本地其实是 01:29), 等 SNTP 真同步后才跳回 01:30
//   —— 因为 DS1302 里存的本就是本地时间, 读的路径却把它当 UTC 又加了一次 8 小时。
//   现在统一为: **RTC 里是什么就显示什么**; 时区只在"本地字段 ↔ 时间戳"这一次
//   转换里出现, 且用手算固定偏移 (NTP_TZ_OFFSEC), 不再依赖 mktime/TZ 的运行时状态。
#define NTP_TZ_OFFSEC  (8 * 3600)    // 与 NTP_TZ "CST-8" 绑定的固定偏移 (UTC+8)
// ★ 对时周期 & DS1302 回写周期统一为 10 分钟 (ESP-IDF 的 SNTP 默认是 1 小时)
#define NTP_UPDATE_MS  (10UL * 60UL * 1000UL)
// 设置持久化的 NVS 命名空间 (提前到这里: RTC 基准迁移标记也要用它)
#define PREF_NS        "liware"
// ★ RTC 引脚已统一移到文件顶部引脚区 (见 "RTC (DS1302 备用电池时钟)")
// ★ RTC 时间可信的**下界**: 读到早于这一年 → 判定"没电重置过"。
//   DS1302 掉电(无备用电池)后寄存器归零 → 读出 2000-01-01; 时间不能倒着跑,
//   所以只要早于 2026 就一定是被复位过, 这份时间不能拿来当系统时间。
//   ★ 判定只看年份, 不做别的花哨检测 (要不要提高下界只改这一处)
#define RTC_MIN_YEAR    2026
#define NTP_TZ         "CST-8"                                  // 中国标准时间 UTC+8
#define NTP_SERVER1    "ntp.aliyun.com"
#define NTP_SERVER2    "cn.pool.ntp.org"
#define NTP_SERVER3    "pool.ntp.org"

// ==================== 屏幕型号探测 / NVS ====================
// BUSY 空闲电平（与 GxEPD2 驱动构造函数一致）：
//   T5D (UC8151D)：LOW 为忙，空闲 HIGH
//   T94 (SSD1680)：HIGH 为忙，空闲 LOW
// 因此复位后直接读 BUSY 空闲电平即可区分两种屏；NVS 记录优先，
// 校验失败/无记录时按 T5D → T94 的顺序从头尝试，成功后写回 NVS。
static const char* epdPanelName(uint8_t id) {
  if (id == EPD_PANEL_ID_T5D) return "T5D";
  if (id == EPD_PANEL_ID_T94) return "T94";
  return "未知";
}

static uint8_t epdPanelDefault() {
#if EPD_SUPPORT_T5D && EPD_SUPPORT_T94
  return (EPD_PANEL_DEFAULT == 1) ? EPD_PANEL_ID_T94 : EPD_PANEL_ID_T5D;
#elif EPD_SUPPORT_T5D
  return EPD_PANEL_ID_T5D;
#else
  return EPD_PANEL_ID_T94;
#endif
}

// 复位后读 BUSY 空闲电平（需要屏电源已打开）。
static uint8_t epdProbeIdle() {
  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(EPD_PWR_PIN, OUTPUT);
  digitalWrite(EPD_PWR_PIN, LOW);      // 低有效：确保屏电源已开
  pinMode(EPD_RST, OUTPUT);
  digitalWrite(EPD_RST, HIGH);
  delay(2);
  digitalWrite(EPD_RST, LOW);
  delay(10);
  digitalWrite(EPD_RST, HIGH);
  pinMode(EPD_BUSY, INPUT);
  delay(30);

  bool level = (digitalRead(EPD_BUSY) == HIGH);
  int  stable = 1;
  for (int i = 0; i < 20; i++) {
    delay(2);
    const bool now = (digitalRead(EPD_BUSY) == HIGH);
    if (now == level) stable++;
    else { level = now; stable = 1; }
    if (stable >= 5) return level ? EPD_PANEL_ID_T5D : EPD_PANEL_ID_T94;
  }
  return EPD_PANEL_ID_NONE;
}

static bool epdNvsRead(uint8_t& id) {
  Preferences p;
  if (!p.begin(PREF_NS, true)) return false;
  const uint8_t v = p.getUChar("epdpanel", EPD_PANEL_ID_NONE);
  p.end();
  if (v != EPD_PANEL_ID_T5D && v != EPD_PANEL_ID_T94) return false;
  id = v;
  return true;
}

static void epdNvsWrite(uint8_t id) {
  Preferences p;
  if (!p.begin(PREF_NS, false)) return;
  p.putUChar("epdpanel", id);
  p.end();
}

static uint8_t epdSelectId() {
#if EPD_SUPPORT_T5D && EPD_SUPPORT_T94 && EPD_PANEL_AUTODETECT
  uint8_t saved = EPD_PANEL_ID_NONE;
  const bool hasSaved = epdNvsRead(saved);
  if (hasSaved) {
    const uint8_t seen = epdProbeIdle();
    if (seen == saved) {
      Serial.printf("[屏幕] NVS 记录 %s 校验通过\n", epdPanelName(saved));
      return saved;
    }
    Serial.printf("[屏幕] NVS 记录 %s 校验失败 (BUSY 空闲电平=%s) → 从头尝试 T5D → T94\n",
                  epdPanelName(saved), epdPanelName(seen));
  }
  // 没有 NVS，或 NVS 对应的屏未通过校验：按 T5D → T94 从头尝试。
  const uint8_t t5 = epdProbeIdle();
  if (t5 == EPD_PANEL_ID_T5D) return EPD_PANEL_ID_T5D;
  Serial.printf("[屏幕] T5D 未响应 (BUSY 空闲电平=%s) → 尝试 T94\n", epdPanelName(t5));
  const uint8_t t94 = epdProbeIdle();
  if (t94 == EPD_PANEL_ID_T94) return EPD_PANEL_ID_T94;
  Serial.printf("[屏幕] T94 未响应 (BUSY 空闲电平=%s) → 使用默认型号\n", epdPanelName(t94));
  return epdPanelDefault();
#else
  return epdPanelDefault();
#endif
}

// 选屏并只构造被选中的那个 GatedDisplay（placement new，共享存储）。
static void epdSelectPanel() {
  if (g_display) return;
  const uint8_t id = epdSelectId();
  Serial.printf("[屏幕] 选择型号: %s\n", epdPanelName(id));
#if EPD_SUPPORT_T5D
  if (id == EPD_PANEL_ID_T5D) {
    new (&g_epdSlot.t5d) GatedDisplay<GxEPD2_290_T5D>(
        GxEPD2_290_T5D(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
    g_epdT5D = &g_epdSlot.t5d.epd2;
    g_display = &g_epdSlot.t5d;
  }
#endif
#if EPD_SUPPORT_T94
  if (!g_display && id == EPD_PANEL_ID_T94) {
    new (&g_epdSlot.t94) GatedDisplay<GxEPD2_290_GDEY029T94>(
        GxEPD2_290_GDEY029T94(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
    g_epdT94 = &g_epdSlot.t94.epd2;
    g_display = &g_epdSlot.t94;
  }
#endif
  if (!g_display) {
    Serial.println("[屏幕] ✗ 无可用驱动（检查 EPD_SUPPORT_* 宏）");
    return;
  }
  g_epdPanelId = id;
}

// epdInit(...) 的统一入口：首次调用先选屏；驱动 init 成功一次后写 NVS。
static void epdInit(uint32_t serial_diag_bitrate, bool initial, uint16_t reset_duration, bool pulldown_rst_mode) {
  if (!g_display) epdSelectPanel();
  if (!g_display) return;
  g_display->init(serial_diag_bitrate, initial, reset_duration, pulldown_rst_mode);

  static bool nvsDone = false;
  if (!nvsDone) {
    uint8_t inNvs = EPD_PANEL_ID_NONE;
    const bool has = epdNvsRead(inNvs);
    if (!has || inNvs != g_epdPanelId) {
      epdNvsWrite(g_epdPanelId);
      Serial.printf("[屏幕] 初始化完成: %s → 已写入 NVS\n", epdPanelName(g_epdPanelId));
    } else {
      Serial.printf("[屏幕] 初始化完成: %s (NVS 已记录)\n", epdPanelName(g_epdPanelId));
    }
    nvsDone = true;
  }
}

static struct tm g_now      = {};        // 最近一次取到的本地时间
static bool      g_timeValid = false;    // g_now 是否有效 (年份合理)
static bool      g_ntpSynced = false;    // ★ SNTP **真的**收到过应答 (区别于 RTC 兜底)
// ★ 最后一次**真正**收到 SNTP 应答的时刻 (millis)。
//   g_ntpSynced 一旦置真就不再落回, 不能用来判断"现在手上的时间是不是刚同步来的" ——
//   而 RTC 标定关窗时必须确认这一点 (否则会把 RTC 修正后的时间错当成 NTP 时间)。
static unsigned long g_ntpSyncedAt = 0;
static bool      g_ntpStarted = false;   // SNTP 已注册过 (别每分钟重复 configTzTime)
static uint32_t  g_ntpBeginAt = 0;       // 上次发起 SNTP 对时的时刻 (ms)
static uint32_t  g_rtcSyncAt = 0;        // 上次写 RTC 的时刻 (ms)
static bool      g_rtcNeedSync = false;  // 时间刚同步 → 需要立即校准 RTC
static bool      g_rtcOk     = false;    // RTC 里有**可信**时间 (rtcRead 的守卫)
static bool      g_rtcReset  = false;    // ★ 开机读到的时间早于 RTC_MIN_YEAR → 没电重置过
static bool      g_rtcBasisLocal = false;// ★ NVS 标记: RTC 已统一为"本地时间"基准

// 显示缓冲 (drawCompositeContent / 两个顶栏共用)
//   ★ 初始值 = 占位: 时间不可信时 (RTC 没电重置且还没 NTP 对时) 屏幕上就是它,
//     不显示假时间。日期用 "--/--/--", 大号时钟是纯数字字体 → 用 00:00。
static char g_dateStr[16]  = "--/--/--";
static char g_timeStr[16]  = "00:00";    // HH:MM
static char g_clockH[4]    = "00";       // 大字时间: 时
static char g_clockM[4]    = "00";       // 大字时间: 分
static char g_timeColon[10] = "00 : 00"; // 设置页顶栏

// ★ 必须用指针 + 在 setup() 里 new: DS1302 的**构造函数就会操作 GPIO**
//   (pinMode/digitalWrite), 而全局对象的构造发生在 Arduino 框架初始化之前,
//   那时寄存器还没配好, 引脚状态是未定义的。
static DS1302* g_rtc = nullptr;

// 把 g_now 格式化进各显示缓冲
static void timeFormatBuffers() {
  snprintf(g_dateStr, sizeof(g_dateStr), "%02d/%02d/%02d",
           g_now.tm_year % 100, g_now.tm_mon + 1, g_now.tm_mday);
  snprintf(g_timeStr, sizeof(g_timeStr), "%02d:%02d", g_now.tm_hour, g_now.tm_min);
  snprintf(g_clockH,  sizeof(g_clockH),  "%02d", g_now.tm_hour);
  snprintf(g_clockM,  sizeof(g_clockM),  "%02d", g_now.tm_min);
  snprintf(g_timeColon, sizeof(g_timeColon), "%02d : %02d", g_now.tm_hour, g_now.tm_min);
}

// 时间是否可用: 低于 RTC_MIN_YEAR 一律不算数 ——
//   SNTP 没同步时 getLocalTime() 给出 1970 年; RTC 没电重置时是 2000 年;
//   开机兜底的编译时间也不是真时间。这些都不该拿去显示、更不该写回 RTC。
static inline bool timeLooksValid(const struct tm& t) { return (t.tm_year + 1900) >= RTC_MIN_YEAR; }
// DS1302 的 Time 重载: 早于 RTC_MIN_YEAR 就说明芯片掉电重置过 (时间不能倒着跑)
static inline bool timeLooksValid(const Time& t) { return t.yr >= RTC_MIN_YEAR; }

// ---- DS1302 ----
static bool rtcInit() {
#if RTC_ENABLED
  if (!g_rtc) g_rtc = new DS1302(RTC_CE_PIN, RTC_IO_PIN, RTC_SCLK_PIN);
  // 先解除 halt 与写保护, 便于后面写时间
  g_rtc->halt(false);
  g_rtc->writeProtect(false);
  const Time t = g_rtc->time();
  // ★ 早于 RTC_MIN_YEAR (2026) → 判定为**掉电重置**, 这份时间不能用;
  //   但芯片本身可能是好的, 所以不能因此就再也不写它 —— 一有机会(NTP 同步)立刻写回。
  g_rtcReset = (t.yr < RTC_MIN_YEAR);
  g_rtcOk    = !g_rtcReset;
  Serial.printf("[RTC] DS1302 %s (CE=%d IO=%d SCLK=%d), 读到 %04d-%02d-%02d %02d:%02d:%02d%s\n",
                g_rtcOk ? "就绪" : "未就绪", RTC_CE_PIN, RTC_IO_PIN, RTC_SCLK_PIN,
                t.yr, t.mon, t.date, t.hr, t.min, t.sec,
                g_rtcReset ? " → ⚠ 早于 2026, 判定为没电重置; 等 NTP 对时后立刻写入" : "");
  if (g_rtcReset) g_rtcNeedSync = true;    // 一有机会就立刻校准 RTC
  return g_rtcOk;
#else
  return false;
#endif
}

static bool rtcRead(struct tm& out) {
#if RTC_ENABLED
  if (!g_rtcOk || !g_rtc) return false;
  const Time t = g_rtc->time();
  if (!timeLooksValid(t)) return false;
  memset(&out, 0, sizeof(out));
  out.tm_year = t.yr - 1900;
  out.tm_mon  = t.mon - 1;
  out.tm_mday = t.date;
  out.tm_hour = t.hr;
  out.tm_min  = t.min;
  out.tm_sec  = t.sec;
  out.tm_wday = (int)t.day - 1;      // DS1302: 周日=1 .. 周六=7 → tm_wday 用 0..6
  return true;
#else
  return false;
#endif
}

// ---- RTC 基准迁移标记 (NVS) ----
//   ★ 本次改动把 RTC 的基准从"UTC"改成了"本地时间"。为了让**已经烧过旧固件的机器**
//     也能在第一帧就显示正确: 启动时若还没有这个标记, 仍按"本地时间"解释 RTC
//     (实测这些机器的 DS1302 里本来就是本地时间), 并在首次真正 SNTP 对时后按新基准
//     回写一次、落下标记。此后开机就不必再猜基准。
static bool rtcBasisLoadLocal() {
  Preferences p;
  if (!p.begin(PREF_NS, true)) return false;   // true = 只读
  const bool v = p.getBool("rtcLocal", false);
  p.end();
  return v;
}

static void rtcBasisSaveLocal() {
  Preferences p;
  if (!p.begin(PREF_NS, false)) return;
  p.putBool("rtcLocal", true);
  p.end();
}

// 前置声明: 定义在下面"取当前时间"一节 (rtcWriteFromSystem 里的锚点同步要用)
static inline time_t tmLocalToEpoch(const struct tm& t);

// ============================================================
// ★★ RTC 回写许可 (2026-10-19 按需求) ★★
// ------------------------------------------------------------
//   快捷设置页的 **Reload** 开关现在不只是个摆设, 它是"RTC 回写总闸":
//     · Reload = 开  → 允许**除 NTP 之外**的 RTC 回写
//                      (系统时间定时回写 / 标定开窗钉起点 / 手动设定 …)
//     · Reload = 关  → **禁止一切非 NTP 的 RTC 写**,
//                      只保留 "NTP 同步触发的那次回写"
//
//   NTP 路径怎么识别: rtcWriteByNtpNow() 临时把 g_rtcWriteByNtp 置位,
//   闸门函数看到它就放行 —— 这样 NTP 校准永远能用, 不受 Reload 影响。
//   ★ 标定(rcCalBegin)开窗时也要写 RTC, 它不属于 NTP → 同样受此闸门约束;
//     Reload 关闭时标定不会启动 (见 RtcCal.h 的 rcCalBegin)。
// ============================================================
static bool g_rtcReload     = false;   // Reload 开关 (持久化在 NVS "reload")
static bool g_rtcWriteByNtp = false;   // true = 本次写是 NTP 触发的 (临时豁免)

static inline bool rtcWriteAllowed() {
  return g_rtcReload || g_rtcWriteByNtp;
}

// ★★ 返回值 (2026-10-15): true = 真的写进去了; false = 本次被拒/跳过。
//   调用方**只在 true 时**清 g_rtcNeedSync —— 标定窗口内被拒的那次"该写"
//   要留到窗口结束后补上, 否则 NTP 刚对好的时间就永远进不了 RTC。
static bool rtcWriteFromSystem() {
#if RTC_ENABLED
  // ★★ Reload 未启用 → 只允许 NTP 触发的那次回写 (2026-10-19) ★★
  if (!rtcWriteAllowed()) {
    Serial.println("[RTC] Reload 未启用 → 拒绝非 NTP 的 RTC 回写");
    return false;
  }
  // ★★ 2026-10-15 修复: 标定采样窗口内**禁止一切 RTC 写** ★★
  //   RtcCal.h 的设计写得很清楚: "12h 内 RTC 自由走时 = 干净的测量窗口"。
  //   但这条约束原来只落实在 rtcCalTick() 的"常态修订"上, 而 ntpTick() 里
  //   "NTP 已同步 → 每 10 分钟回写一次 DS1302"照写不误 → 采样窗口被我们自己
  //   反复拉回真值: 关窗时量到的 dRtc 只含"最后一次回写之后 ≤10 分钟"的漂移
  //   (≈0~9700 ppb, 而真值 694000 ppb) → 标定等于白做。
  //   ★ 这里是**唯一**的"按系统时间写 RTC"入口, 所以门禁放在函数开头最保险:
  //     以后谁再新增一条回写路径, 只要走这个函数就自动受约束。
  //   ★ 唯一的例外: RTC 自己已经不可信 (g_rtcOk=false, 例如掉电复位过) 时放行 ——
  //     那种情况下采样窗口其实已经废了 (rcCalWindowElapsed() 会因为
  //     rcRtcRaw()==0 永远返回 false), 再挡着不写就是**死锁**:
  //     窗口不关 → 门禁不放 → RTC 永远修不回来, 设备会一直显示不出时间。
  //     所以这条路上先作废本次窗口 (它已经没有测量价值), 再照常修 RTC。
  //     (g_rtcOk 由 rtcInit() 与每次写入后的回读更新, 便宜且够用)
  if (rc::rcCalActive()) {
    if (g_rtcOk) return false;
    Serial.println("[RTC] ⚠ 采样窗口内 RTC 已不可信 → 本次标定作废, 先把 RTC 修回来");
    rc::rcCalAbort();
  }
  // ★ 守卫只看"要写进去的时间"(g_now) 是否可信, **不再要求 RTC 自己有时间** ——
  //   芯片没电重置后正是最需要写回去的时刻; 旧代码用 !g_rtcOk 把它挡住, 结果是
  //   "掉电重置过的机器永远写不进时间", 只能一直靠编译时间兜底。
  if (!g_rtc || !timeLooksValid(g_now)) return false;
  // ★ 方案: RTC 与显示统一用**本地墙钟时间** ——
  //   直接把 g_now 的字段写给 DS1302, 不做任何时区换算, 于是既不用 mktime,
  //   也不会受 TZ 环境变量当前取值的影响 (那正是"开机差 8 小时"的来源)。
  const int wday = ((g_now.tm_wday % 7) + 7) % 7;      // 0..6 (周日=0), 防负数
  g_rtc->writeProtect(false);
  g_rtc->halt(false);
  g_rtc->time(Time((uint16_t)(g_now.tm_year + 1900), (uint8_t)(g_now.tm_mon + 1),
                   (uint8_t)g_now.tm_mday, (uint8_t)g_now.tm_hour,
                   (uint8_t)g_now.tm_min, (uint8_t)g_now.tm_sec,
                   (Time::Day)(wday + 1)));          // DS1302: 周日=1 .. 周六=7
  g_rtc->writeProtect(true);
  g_rtcSyncAt = millis();
  // ★ 写完立刻回读校验: 读回年份合理 → 芯片确实在, 时间从此可信 (复位状态解除)
  const Time rb = g_rtc->time();
  g_rtcOk    = timeLooksValid(rb);
  g_rtcReset = !g_rtcOk;
  g_rtcBasisLocal = true;
  rtcBasisSaveLocal();          // 记住基准已统一, 免得下次开机又按 UTC 去猜
  Serial.printf("[RTC] 已写入 %04d-%02d-%02d %02d:%02d:%02d (本地时间基准)"
                " 回读=%04d-%02d-%02d %02d:%02d:%02d %s\n",
                g_now.tm_year + 1900, g_now.tm_mon + 1, g_now.tm_mday,
                g_now.tm_hour, g_now.tm_min, g_now.tm_sec,
                rb.yr, rb.mon, rb.date, rb.hr, rb.min, rb.sec,
                g_rtcOk ? "✓ RTC 已恢复走时" : "⚠ 回读仍不可信 (芯片未接?)");

  // ★★ 2026-10-15: 写完必须把标定锚点一起挪过来 (否则显示时间会往回跳) ★★
  //   公式是 真值 = anchorTrue + (RTC - anchorRtc)/(1+k): 这次写入把 RTC 抹回了
  //   真值, 而锚点还停在旧读数上 → 公式会把"已经被抹掉的漂移"再扣一次,
  //   表现为显示时间往回跳 (跳幅 = 距上次锚点的漂移; 3h 锚点周期内最多约 7.5s),
  //   而且这个偏差会一直留着 (每次修订只是把偏移原样搬到新锚点上)。
  //   写入后 RTC 读数 == 真值, 所以正确的新锚点就是 (刚写进去的真值, 回读的 RTC)。
  //   ★ 只在"已经差到能被看见"(≥1 秒) 或"还没有锚点"时才重锚: 否则每 10 分钟
  //     回写都要落一次 NVS, 白耗寿命; 而 1 秒以下本来就小于 DS1302 的分辨率。
  const int64_t trueNow = (int64_t)tmLocalToEpoch(g_now);
  const int64_t rtcNow  = rc::rcRtcRaw();
  if (rtcNow) {
    const int64_t seen = rc::rcTrueFromRtc(rtcNow);   // 旧锚点会算出的"显示时间"
    if (!rc::rcLastRev() || llabs(seen - trueNow) >= 1)
      rc::rcResetAnchors(trueNow, rtcNow);
  }
  return true;
#else
  return false;
#endif
}

// ★ NTP 同步触发的回写: 临时豁免 Reload 闸门 (见文件上部 rtcWriteAllowed 的说明)
static bool rtcWriteByNtpNow() {
  g_rtcWriteByNtp = true;
  const bool ok = rtcWriteFromSystem();
  g_rtcWriteByNtp = false;
  return ok;
}

// ★★ 把指定的**本地墙钟时间**写进 RTC (2026-10-14) ★★
//   只给 RTC 标定模块"开采样窗口"时用一次 —— 把窗口起点钉准, 之后 12h 内
//   谁都不许再写 RTC (否则采样窗口就被我们自己破坏了)。
//   ★ 单独实现而不复用 rtcWriteFromSystem(): 后者写的是 g_now, 会顺带改动全局
//     显示状态; 开窗时我们只想动 RTC 寄存器本身。
static bool rtcWriteLocalEpoch(int64_t epochLocal) {
#if RTC_ENABLED
  // ★ Reload 闸门同样管这里: 标定开窗写 RTC 不属于 NTP 同步 (2026-10-19)
  if (!rtcWriteAllowed()) {
    Serial.println("[RTC标定] Reload 未启用 → 拒绝写 RTC (本次不开窗)");
    return false;
  }
  if (!g_rtc) return false;
  const time_t tt = (time_t)(epochLocal + 8 * 3600);   // 本地墙钟 → UTC 时间戳
  struct tm lt;
  gmtime_r(&tt, &lt);                                   // 取 UTC 字段 == 本地墙钟字段
  if (!timeLooksValid(lt)) return false;
  const int wday = ((lt.tm_wday % 7) + 7) % 7;
  g_rtc->writeProtect(false);
  g_rtc->halt(false);
  g_rtc->time(Time((uint16_t)(lt.tm_year + 1900), (uint8_t)(lt.tm_mon + 1),
                   (uint8_t)lt.tm_mday, (uint8_t)lt.tm_hour,
                   (uint8_t)lt.tm_min, (uint8_t)lt.tm_sec,
                   (Time::Day)(wday + 1)));
  g_rtc->writeProtect(true);
  const Time rb = g_rtc->time();
  g_rtcOk = timeLooksValid(rb);
  Serial.printf("[RTC标定] 写 RTC(窗口起点) %04d-%02d-%02d %02d:%02d:%02d → 回读 %s\n",
                lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday,
                lt.tm_hour, lt.tm_min, lt.tm_sec, g_rtcOk ? "OK" : "✗");
  return g_rtcOk;
#else
  (void)epochLocal; return false;
#endif
}
// ---- 取当前时间 (每轮 loop 调) ----
// 把 struct tm 的字段"原样"当成 UTC 解释成时间戳 (等价 timegm, 不依赖 libc 是否提供)
//   ★ 关键: 不能用 mktime() —— 它按**本地时区**解释 tm, 结果取决于 TZ 环境变量的
//     当前取值; 而本文件的换算必须在任何 TZ 状态下都得到同一个数。
static time_t tmToEpochUtc(const struct tm& t) {
  static const int mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
  const int year = t.tm_year + 1900;
  const int mon  = t.tm_mon;
  int64_t days = 0;
  for (int y = 1970; y < year; y++) {
    const bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    days += leap ? 366 : 365;
  }
  for (int m = 0; m < mon && m < 12; m++) {
    days += mdays[m];
    if (m == 1) {
      const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
      if (leap) days += 1;
    }
  }
  days += t.tm_mday - 1;
  return (time_t)(days * 86400 + t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec);
}

// ★ 本地墙钟字段 → 真实时间戳 (手算固定偏移, 不碰 mktime / TZ)
//   RTC 与界面用的都是本地字段, 但"喂系统时钟(settimeofday)"必须给真 UTC 时间戳,
//   所以这里减掉固定偏移。偏移与 NTP_TZ "CST-8" 绑定 (改时区时两个一起改)。
static inline time_t tmLocalToEpoch(const struct tm& t) {
  return tmToEpochUtc(t) - NTP_TZ_OFFSEC;
}

// 设置时区 (必须在任何时间读取之前调用; 由 setup 早期与 ntpBegin 各调一次)
static void applyTimeZone() {
  setenv("TZ", NTP_TZ, 1);
  tzset();
}

// ★ SNTP 是否**真的**收到过服务器应答。
//   不能用 "getLocalTime() 成功" 来代替 —— 开机时系统时间可能是被 DS1302 兜底设定的,
//   那样会被误判成"NTP 已同步"(旧日志里那句 [NTP] 系统时间已同步 就是这么来的,
//   连"RTC 与系统 UTC 基准一致 ✓"也变成了自证)。
static inline bool sntpSyncCompleted() {
  return (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED);
}

// 诊断: 把 TZ 实际取值与 UTC/本地时间/RTC 原始值一起打出来
//   (基准约定是"RTC 存本地时间", 所以拿 RTC 与**系统本地时间**比:
//    RTC 与本地时间差 8 小时 → 说明芯片里是 UTC 值, 与当前约定不符)
static void timeZoneDiagnose(const char* tag) {
  const time_t now = time(nullptr);
  struct tm utc = {}, loc = {};
  gmtime_r(&now, &utc);
  localtime_r(&now, &loc);
  char tzbuf[64] = { 0 };
  const char* e = getenv("TZ");
  snprintf(tzbuf, sizeof(tzbuf), "%s", e ? e : "(null)");
  Serial.printf("[时区] %s: TZ=\"%s\"(宏=%s) 时间戳=%ld\n",
                tag, tzbuf, NTP_TZ, (long)now);
  Serial.printf("[时区]   系统 UTC=%02d:%02d:%02d  本地=%02d:%02d:%02d  差=%d 小时\n",
                utc.tm_hour, utc.tm_min, utc.tm_sec,
                loc.tm_hour, loc.tm_min, loc.tm_sec,
                ((loc.tm_hour - utc.tm_hour) + 24) % 24);

  // RTC 原始存储值 vs 系统**本地**时间 —— 判定 RTC 基准
  struct tm rt = {};
  if (rtcRead(rt)) {
    const int rtcH  = rt.tm_hour;
    const int diffH = ((rtcH - loc.tm_hour) + 24) % 24;
    Serial.printf("[时区]   RTC 存储=%02d:%02d:%02d  → 与系统本地时间差 %d 小时%s\n",
                  rt.tm_hour, rt.tm_min, rt.tm_sec, diffH,
                  (diffH == 0) ? " (基准一致 ✓ 本地时间基准)" :
                  (diffH == 8) ? " (RTC 里是 UTC 值! 少 8 小时, 需按本地基准回写)" :
                  (diffH == 16) ? " (RTC 比本地时间多 8 小时)" : " (异常)");
  } else if (g_rtc) {
    // rtcRead 失败但芯片在通信: 时间早于 RTC_MIN_YEAR → 没电重置 (直接读原始值给人看)
    const Time raw = g_rtc->time();
    Serial.printf("[时区]   RTC 时间不可信: 读到 %04d-%02d-%02d %02d:%02d:%02d "
                  "(早于 %d → 判定没电重置, 等 NTP 对时后写入)\n",
                  raw.yr, raw.mon, raw.date, raw.hr, raw.min, raw.sec, RTC_MIN_YEAR);
  } else {
    Serial.println("[时区]   RTC 未接 (g_rtc 为空)");
  }
}

static unsigned long g_lastRtcReadMs = 0;   // DS1302 读取节流 (避免频繁 bit-bang 阻塞主循环)

static void timeUpdate() {
  struct tm t = {};

  // ★ 先判定"SNTP 是否**真的**对上了": 只有收到服务器应答, 时间才权威。
  //   也被当成 NTP 时间 —— 日志里的 [NTP] 系统时间已同步 与"基准一致 ✓"都是假象,
  //   而且 g_rtcNeedSync 从来没人置位, 校准 DS1302 的那条路等于没接上。
  //   ★ 只在 WiFi 开着时才认这个标志: 需求要求"WiFi 关闭时不能 NTP 同步",
  //     关掉 WiFi 会调 ntpStop()(内部 sntp_stop) 把状态清零, 这里再兜一道。
  if (g_wifiOn && !g_ntpSynced && sntpSyncCompleted()) {
    g_ntpSynced   = true;
    g_ntpSyncedAt = millis();
    g_rtcNeedSync = true;            // 时间变权威 → 立刻回写 DS1302 (见 ntpTick)
    Serial.println("[NTP] SNTP 已完成对时 (收到服务器应答)");
    timeZoneDiagnose("SNTP同步后");
  }

  // ★★ 2026-10-23 修复 RTC 刷屏 ★★
  //   用 time() 判断"系统时间是否真的已设置"(>2020), 而不是 getLocalTime 的返回值:
  //   重新 bit-bang 读 DS1302 + settimeofday + 打两行日志 → 串口被持续刷屏、主循环
  //   被 RTC 读阻塞。现在: 系统时间有效就绝不再碰 RTC; 无效时最多每 2 秒读一次。
  const time_t sysEpoch = time(nullptr);
  const bool sysOk = (sysEpoch > 1600000000);        // > 2020-09-13

  if (sysOk) {
    if (getLocalTime(&t, 0) && timeLooksValid(t)) {
      g_now = t;
    } else {
      // 系统时间戳有效但 localtime 失败 (时区未设等) → 直接按 UTC 反推, 不读 RTC
      time_t e = sysEpoch;
      gmtime_r(&e, &t);
      g_now = t;
    }
  } else if ((millis() - g_lastRtcReadMs) >= 2000 && rtcRead(t)) {
    g_lastRtcReadMs = millis();
    // 没联网 / 系统时钟还没起来: 用 DS1302 走时, 并把它喂给系统时钟 (否则日志是 1970)
    const int64_t rawRtc = rc::rcTmToEpoch(t);
    const int64_t corr   = rc::rcTrueFromRtc(rawRtc);
    if (corr != rawRtc) {
      const time_t tt = (time_t)(corr + 8 * 3600);
      struct tm tc;
      gmtime_r(&tt, &tc);
      t = tc;
      Serial.printf(" [RTC标定] 读 RTC 后修正 %+lld 秒 (k=%ld ppb)\n",
                    (long long)(corr - rawRtc), (long)rc::rcK());
    }
    g_now = t;
    const time_t e = corr;
    struct timeval tv = { .tv_sec = e, .tv_usec = 0 };
    settimeofday(&tv, nullptr);
    Serial.printf("[RTC] 用 RTC 设定系统时间: RTC=%04d-%02d-%02d %02d:%02d:%02d (本地)"
                  " → 系统时间戳=%ld\n",
                  t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec,
                  (long)e);
  } else {
    // 都没有: 用固件编译时间兜底, 至少日期不是 1970
    if (!g_timeValid) {
      struct tm bt = {};
      if (getLocalTime(&bt, 0) && bt.tm_year > 0) g_now = bt;
      else { g_now.tm_year = 124; g_now.tm_mon = 0; g_now.tm_mday = 1; }  // 2024-01-01
    }
  }
  g_timeValid = timeLooksValid(g_now);
  if (g_timeValid) timeFormatBuffers();
}

// ★ WiFi 关闭时**绝不对时**: 停掉 SNTP 轮询 (幂等, 可重复调用)
//   需求: "WiFi 关闭的时候不能 NTP 同步" —— 关 WiFi 的那一刻就把 SNTP 停掉,
//   而不是留着它在后台等网络恢复 (那样会在用户以为已经断网时偷偷对时)。
static void ntpStop() {
  if (!g_ntpStarted) return;
  esp_sntp_stop();                 // IDF 公开 API (lwip 的 sntp_stop 同名包装)
  g_ntpStarted = false;
  g_ntpSynced  = false;
  g_ntpBeginAt = 0;
  Serial.println("[NTP] WiFi 已关闭 → 停止对时");
}

// 配网/联网成功后调用一次: 启动 SNTP
static void ntpBegin() {
  // ★ 必须用 configTzTime 而不是 configTime:
  //   configTime(gmtOffset, dst, ...) 内部是 setTimeZone(-gmtOffset, dst)
  //   → 会把 TZ 环境变量**改写成** "UTC0"(gmtOffset=0 时); 紧接我们再 setenv
  //   回 CST-8, 两次 sntp_init 之间 TZ 反复变化, 时间会被多重解释
  //   (实测表现为开机正确、NTP 同步后变成 UTC+16)。
  //   configTzTime 直接用 TZ 字符串, 且内部会自己 setenv+tzset, 一步到位。
  configTzTime(NTP_TZ, NTP_SERVER1, NTP_SERVER2, NTP_SERVER3);
  applyTimeZone();                 // 再确保一次 (幂等)
  // ★ 对时周期限制为 10 分钟一次: 设好之后 SNTP 就按这个周期自己轮询
  //   (本框架的 API 名是 sntp_set_sync_interval; 默认周期是 1 小时)。
  sntp_set_sync_interval((uint32_t)NTP_UPDATE_MS);
  g_ntpStarted = true;
  g_ntpSynced  = false;            // 重新发起 → 等下一次真应答再置位
  g_ntpBeginAt = millis();
  Serial.printf("[NTP] 已发起对时 (周期 %u 分钟): %s / %s / %s (时区 %s)\n",
                (unsigned)(NTP_UPDATE_MS / 60000UL),
                NTP_SERVER1, NTP_SERVER2, NTP_SERVER3, NTP_TZ);
}

// 每分钟检查: SNTP 是否**真的**对上了 → 立刻校准 DS1302; 之后每 10 分钟回写一次
static void ntpTick() {
  static unsigned long last = 0;
  if (millis() - last < 60000UL) return;
  last = millis();

  // ★ 前置门禁: WiFi 开关关闭 → 一律不对时 (并停掉已在跑的 SNTP)
  if (!g_wifiOn) { ntpStop(); return; }

  // 真同步的判定 (timeUpdate() 每轮也做一次, 这里是兜底)
  if (!g_ntpSynced && sntpSyncCompleted()) {
    g_ntpSynced   = true;
    g_ntpSyncedAt = millis();
    g_rtcNeedSync = true;
    Serial.println("[NTP] SNTP 已完成对时 (收到服务器应答)");
  }

  // 开关开着但还没连上 → 什么都不做 (等 WiFi 自己连上, 不在这里反复重启 SNTP)
  if (WiFi.status() != WL_CONNECTED) return;

  // ★ 对时最快 NTP_UPDATE_MS 一次: 上一轮没对上, 就主动再发一次请求 ——
  //   两次发起至少间隔 10 分钟 (既不频繁打扰网络, 也不会一次失败后就卡死到底)。
  if (!g_ntpSynced &&
      (g_ntpBeginAt == 0 || millis() - g_ntpBeginAt > NTP_UPDATE_MS)) {
    g_ntpBeginAt = millis();
    if (sntp_restart()) {
      Serial.println("[NTP] 上一轮未对上 → 重新发起对时请求");
    } else {
      ntpBegin();                    // SNTP 没在跑 (被 stop 过) → 重新注册
    }
  }
  if (g_ntpSynced) {
    // ★ 时间一变权威就**立即**校准 DS1302 (g_rtcNeedSync), 之后每 10 分钟回写。
    //   ★ 门槛只看"有没有权威时间", **不看 g_rtcOk** —— RTC 没电重置时 g_rtcOk
    //     本来就是 false, 而这时恰恰最需要写回去 (写后 rtcWriteFromSystem 会回读校验)。
    //   ★ 标定采样窗口内 rtcWriteFromSystem() 会拒绝写入 (RTC 必须自由走时),
    //     这时**不能清 g_rtcNeedSync**: 留着它在窗口结束后补写。g_rtcSyncAt 也只在
    //     成功时更新, 所以拒绝期间会每 60 秒试一次 (纯判断, 无副作用)。
    if (g_rtcNeedSync || (millis() - g_rtcSyncAt > NTP_UPDATE_MS)) {
      if (rtcWriteByNtpNow()) g_rtcNeedSync = false;   // NTP 触发 → 豁免 Reload 闸门
    }
  }
}

// ==================== 综合组件内容 (位置与天气仍为占位) ====================
static const char* LOC_STR     = "肥城";
static const char* WEATHER_STR = "晴 26°C";

// ★ 2026-11-15: 主界面"天气时钟综合组件"的动态文本 (数据层在文件后部 include)
static const char* (*g_wxWidgetTextHook)() = nullptr;
static const char* (*g_wxCityTextHook)()   = nullptr;
static void (*g_wxRefreshMainHook)()       = nullptr;   // 天气更新后局刷主界面那一行
static const char* wxWidgetText() {
  if (g_wxWidgetTextHook) return g_wxWidgetTextHook();
  return WEATHER_STR;
}
static const char* wxCityText() {
  if (g_wxCityTextHook) return g_wxCityTextHook();
  return LOC_STR;
}

// ==================== 状态 ====================
static int g_focus = 0;

// ==================== 文字样式 (★ 关键, 勿绕过) ====================
// ★ U8g2_for_Adafruit_GFX 每次 setFont() 会把字体模式重置为 0, 且库内没有
//   给 bg_color 设默认值 (它是 0 = GxEPD_BLACK)。因此只设前景色会导致每个
//   字符的方框被填成黑色。结论: 每次 setFont() 之后都必须把背景色设成底色。
// 字体 → 注册高度 (LiwareSmartPrint 按高度组织 fallback 链)
static int fontHeightOf(const uint8_t* font) {
  if (font == FONT_CLOCK_BIG) return 62;             // ★ 休眠时钟大号时间
  if (font == FONT_CLOCK) return 38;                 // 大号时间
  if (font == Font_Chinese16 || font == Font_Janpanese16_1 ||
      font == Font_Janpanese16_2 || font == Font_Janpanese16_3) return 16;
  if (font == Font_Chinese14) return 14;
  return 12;                                         // 默认 12px 组
}

static void styleText(const uint8_t* font, uint16_t fg, uint16_t bg) {
  u8g2Fonts.setForegroundColor(fg);
  u8g2Fonts.setBackgroundColor(bg);
  u8g2Fonts.setFontMode(0);
  // ★ 锁定首选字体与高度: 缺字时只在**同高度**链里兜底,
  //   避免某个字突然换成另一个字号。
  TidelUI.useFont(font, fontHeightOf(font));
}

// ==================== 绘制: WiFi / 蓝牙图标组 ====================
// 显示规则 (全部页面共用这一个函数):
//   · WiFi 未开启         → 不画 WiFi 图标
//   · WiFi 已连上路由器   → WiFi_StyleB_16, 否则 WiFi_StyleA_16
//   · BT 与 BLE 都未开启  → 不画蓝牙图标
//   · **只开 BLE**        → 只显示 BLE 图标 (BLE_StyleA/B_16, 自带 "LE" 标记)
//   · **BT+BLE 都开**     → 只显示经典蓝牙图标 (Bluetooth_StyleA/B_16)
//     (只画一个, 免得状态栏被两个蓝牙图标占满; 谁在连着看哪个图标即可)
// (x, y) = 第一个图标左上角; 图标依次向右排; 返回整组占用宽度。
static int16_t drawRadioIcons(int16_t x, int16_t y) {
  int16_t cx = x;

  if (g_wifiOn) {
    display.drawBitmap(cx, y, wifiLinkUp() ? WiFi_StyleB_16 : WiFi_StyleA_16,
                       ICON_SZ, ICON_SZ, C_INK());
    cx += ICON_SZ + 2;
  }

  // ★ 蓝牙只画一个图标: 只开 BLE 时画 BLE, 其余 (含 BT+BLE) 画经典蓝牙
  if (!g_btOn && g_bleOn) {
    display.drawBitmap(cx, y, g_blePaired ? BLE_StyleB_16 : BLE_StyleA_16,
                       ICON_SZ, ICON_SZ, C_INK());
    cx += ICON_SZ;
  } else if (g_btOn) {
    display.drawBitmap(cx, y, g_btConnected ? Bluetooth_StyleB_16 : Bluetooth_StyleA_16,
                       ICON_SZ, ICON_SZ, C_INK());
    cx += ICON_SZ;
  }

  return cx - x;
}

// ============================================================
// ★ 电池与充电检测
// ------------------------------------------------------------
//   GPIO35  电池电压: 经两个 10K 分压 → ADC1_CH7, 实际电压 = ADC × 比例系数 × 2
//   GPIO34  电池**图标**选择: > 1V 用现成位图, 否则自绘 (边框挖空 + 电量条)
//   GPIO38  低 = 已充满 → 电压位置显示"电池已充满", 并按满电处理 (SOC 100%)
//   GPIO36  低 = 充电中 → 电压位置显示"正在充电中"
//   ADC×比例系数×2 < 3.5V 视为亏电 → 电量条清空
//
// ★ 只在电压**变化够大**时刷新 (batVoltageChanged), 免得状态栏每轮都重画。
// ★ 2026-11-17: 开机 / 深睡唤醒必须**先采到电压再画屏** (batteryUpdate(true))。
//   普通采样有 5s 节流, 而开机/唤醒走到采样点时 millis() 才几百毫秒~3 秒 ——
//   不强制的话首帧主界面电压是 "--"、时钟界面是 "0.00V"。
// ★ 2026-12-21: ADC 改为满电比例自校准：
//   检测到已充满 (GPIO38=低) 时，用 TP4056 截止电压作为基准，计算
//       ADC 引脚电压 × 比例系数 × 2 = 4.22V
//   的比例系数，写入 NVS；之后每次采样都使用该系数。
// ============================================================
#define BAT_ADC_VDIV      2.0f     // 两个 10K 分压 → 读数 × 2
// ★ ADC 满电比例自校准 (2026-12-21)
//   原来用 +0.33V 偏置修正偏低；现在改为比例系数，读取路径不再加偏置。
//   未标定时用默认系数：等价于原 +0.33V 偏置在 4.22V 附近的倍率，避免首次采样偏低。
#define BAT_ADC_FULL_REF     4.22f
#define BAT_ADC_CAL_DEFAULT  1.0848f // = 4.22 / (4.22 - 0.33)
#define BAT_ADC_CAL_MIN      0.50f
#define BAT_ADC_CAL_MAX      2.00f
#define BAT_ADC_CAL_KEY      "batcal"
#define BAT_ADC_CAL_DONE_KEY "batdone"
#define BAT_V_FULL        4.20f    // 满电
#define BAT_V_EMPTY       3.30f    // SOC 0% 参考点
#define BAT_V_LOW         3.50f    // 亏电阈值 (电量条清空)
#define BAT_V_SEL         1.00f    // GPIO34 判定: > 1V 用位图电池
#define BAT_CHG_MV        30       // 电压变化超过 30mV 才认为"变化够大"
// ★ 2026-11-17: 开机 / 深睡唤醒"第一口"电压采样的重试参数 (只在那一次做)
#define BAT_BOOT_TRIES     8       //   最多采 8 次
#define BAT_BOOT_RETRY_MS  20      //   每次间隔 20ms (ADC 刚上电/刚唤醒需要稳定时间)
#define BAT_ICON_W        14       // 自绘电池图标: 与位图版 Battery_StyleA_16 的
#define BAT_ICON_H        8        //   电池本体尺寸相当 (16x16 位图里本体约 13x8)
// ESP32 ADC 低端非线性: 衰减 11dB 时读数 < 约 1.1V 明显偏低, 用分段线性粗略校正
#define BAT_ADC_KNEE_MV   1100
#define BAT_ADC_KNEE_REAL 1300

static float    g_batVoltage   = 0.0f;    // 电池电压 (V)
static uint8_t  g_batPercent   = 0;       // SoC 0..100
static bool     g_charged      = false;   // GPIO38 低 = 已充满
static bool     g_charging     = false;   // GPIO36 低 = 正在充电
static float    g_batAdcCal    = BAT_ADC_CAL_DEFAULT; // ADC 引脚电压→电池电压的比例系数
static bool     g_batAdcCalLoaded = false;             // 本次启动是否已从 NVS 加载
static bool     g_batFullCalDone  = false;             // 本次“充满”是否已标定 (NVS batdone)

// ★ 2026-11-15: 低电量保护阈值
#define BAT_WARN_V     3.55f     // 弹窗提醒
#define BAT_CRIT_V     3.50f     // 强制低电量休眠
#define BAT_WARN_WIN   10        // 采样窗口 (10 次里 60% 命中才算)
// 深睡保持: 上次是否因为低电量进入休眠 (唤醒后要先查充电状态)
RTC_DATA_ATTR static bool g_batLowSleep = false;

// 前置声明 (这两个定义在文件后部, batteryUpdate 在 1000 行附近就要用)
static void enterLowBatterySleep();
static void popupShow(int kind, const char* l1, const char* l2, const char* l3, unsigned long ms);
static bool     g_batLow       = false;   // 亏电 (< 3.5V)
static bool     g_batHasData   = false;   // 是否已成功读到过电压
static int16_t  g_batLastMv    = -1;      // 上次显示的电压 (mV), -1 = 还没显示过
// 注: g_batNeedsPaint / g_batPaintedAt 定义在文件前部 (GatedDisplay 之前, 那边要用)
static bool     g_batWasCharged  = false;  // 上一次的"已充满"状态 (翻转就刷新)
static bool     g_batWasCharging = false;  // 上一次的"充电中"状态
static uint8_t  g_batLastPercent = 255;    // 上次刷新时的 SoC (变化 ≥2% 才刷)

// ★ 工厂调试模式 (FactoryMode): 为 true 时**完全不碰**电池/充电检测引脚
//   (GPIO35 分压 / GPIO34 图标选择 / GPIO36 充电 / GPIO38 充满)。
//   调试时板上没装电池, 分压脚悬空 → ADC 读数乱跳, 会把"亏电/充满/充电中"
//   来回翻转、电量条反复重画, 严重干扰调试。此模式下改用固定值 (4.00V),
//   屏幕显示保持稳定。
//   ★ 量产固件保持 FACTORY_MODE 0。
#define FACTORY_MODE        0        // 1 = 工厂调试模式 (量产请保持 0)
#define FACTORY_MODE_VOLT   4.00f    // 工厂模式下固定显示的电压 (V)
static bool g_factoryMode = (FACTORY_MODE != 0);


// ---- ADC 比例系数 NVS 读写 ----
static void batAdcCalLoad() {
  if (g_batAdcCalLoaded) return;
  g_batAdcCalLoaded = true;
  float cal = BAT_ADC_CAL_DEFAULT;
  bool fromNvs = false;
  bool done = false;
  Preferences p;
  if (p.begin(PREF_NS, true)) {
    const float stored = p.getFloat(BAT_ADC_CAL_KEY, -1.0f);
    done = p.getUChar(BAT_ADC_CAL_DONE_KEY, 0) != 0;
    p.end();
    if (stored >= BAT_ADC_CAL_MIN && stored <= BAT_ADC_CAL_MAX) {
      cal = stored;
      fromNvs = true;
    }
  }
  g_batAdcCal = cal;
  g_batFullCalDone = done;
  Serial.printf("[电池] ADC 比例系数: %.4f (%s)\n",
                (double)g_batAdcCal, fromNvs ? "NVS" : "默认");
}

// 保存“本次充满是否已标定”：跨深睡/重启保持，离开充满状态后清掉，下次充满再更新
static void batAdcCalSetFullDone(bool done) {
  if (g_batFullCalDone == done) return;
  g_batFullCalDone = done;
  Preferences p;
  if (p.begin(PREF_NS, false)) {
    p.putUChar(BAT_ADC_CAL_DONE_KEY, done ? 1 : 0);
    p.end();
  }
}

// 读取 ADC 引脚电压 (mV)，含低端非线性校正；不含分压倍数和比例系数
static float batReadPinMvOnce() {
  uint32_t acc = 0;
  for (int i = 0; i < 8; i++) acc += (uint32_t)analogRead(BAT_ADC_PIN);
  const float mvPin = (float)acc / 8.0f * (3300.0f / 4095.0f);   // 引脚电压 mV
  return (mvPin < BAT_ADC_KNEE_MV)
           ? mvPin * (float)BAT_ADC_KNEE_REAL / (float)BAT_ADC_KNEE_MV
           : mvPin;
}

// 单次 ADC 采样并还原成电池电压 (V)：引脚电压 × 分压比 × 比例系数
static float batReadVoltsOnce() {
  batAdcCalLoad();
  const float pinMv = batReadPinMvOnce();
  return pinMv * BAT_ADC_VDIV * g_batAdcCal / 1000.0f;
}

// 原始引脚电压平均值 (mV)，只用于满电标定
static float batReadPinAvg5() {
  float sum = 0.0f;
  int   n   = 0;
  for (int i = 0; i < 5; i++) {
    const float mv = batReadPinMvOnce();
    if (mv > 500.0f && mv < 2800.0f) { sum += mv; n++; }
    if (i < 4) delay(2);
  }
  return n ? (sum / (float)n) : 0.0f;
}

// 满电自校准：用 TP4056 稳定截止电压 4.22V 反推比例系数并保存
static void batAdcCalibrateFull() {
  const float pinMv  = batReadPinAvg5();
  const float rawBat = pinMv * BAT_ADC_VDIV / 1000.0f;
  if (pinMv <= 0.0f || rawBat < 2.50f || rawBat > 5.00f) {
    Serial.printf("[电池] ADC 自校准跳过: 采样无效 (引脚 %.0fmV → %.2fV)\n",
                  (double)pinMv, (double)rawBat);
    return;
  }
  const float cal = BAT_ADC_FULL_REF / rawBat;
  if (cal < BAT_ADC_CAL_MIN || cal > BAT_ADC_CAL_MAX) {
    Serial.printf("[电池] ADC 自校准跳过: 系数 %.4f 超出范围 [%.2f, %.2f]\n",
                  (double)cal, (double)BAT_ADC_CAL_MIN, (double)BAT_ADC_CAL_MAX);
    return;
  }
  const float oldCal = g_batAdcCal;
  g_batAdcCal = cal;
  bool saved = false;
  Preferences p;
  if (p.begin(PREF_NS, false)) {
    saved = p.putFloat(BAT_ADC_CAL_KEY, cal) > 0;
    p.end();
  }
  Serial.printf("[电池] ADC 自校准(充满): 引脚 %.1fmV (折算 %.3fV) → 系数 %.4f (原 %.4f)，%s\n",
                (double)pinMv, (double)rawBat, (double)cal, (double)oldCal,
                saved ? "已保存到 NVS" : "NVS 保存失败");
}

// 采样 + 判定 + SOC + 变化检测
//   常规采样节流到 5s 一次 (2026-11-15 改): ADC 采样本身很快, 但下方 loop 里的
//   状态栏补画会阻塞主循环, 所以别每轮都采。充满 / 充电状态则**立即**响应。
//   ★ 开机 / 深睡唤醒用 batteryUpdate(true) 跳过这个节流 (见下面的说明)。
//   ★ 工厂模式: 一行引脚都不读, 直接用固定电压, 只算一次就不再变化。
// ★ 2026-11-15 按需求: 每次刷新取 **5 次采样的平均值**
//   单次采样容易被 ADC 噪声 / 充放电瞬态带偏 (实测时钟模式自启动偶发 0.00V)。
static float batReadAvg5() {
  float sum = 0.0f;
  int   n   = 0;
  for (int i = 0; i < 5; i++) {
    const float v = batReadVoltsOnce();
    if (v > 0.5f && v < 6.0f) { sum += v; n++; }
    if (i < 4) delay(2);
  }
  return n ? (sum / (float)n) : 0.0f;
}

// 电池 / 充电检测引脚初始化 (幂等: 重复调用无副作用; 工厂模式下完全不碰这些引脚)
static void batPinsBegin() {
  if (g_factoryMode) return;
  analogSetPinAttenuation(BAT_ADC_PIN, ADC_11db);
  analogSetPinAttenuation(BAT_SEL_PIN, ADC_11db);
  analogReadResolution(12);
  pinMode(BAT_CHG_PIN,  INPUT);      // GPIO36 正在充电 (低有效)
  pinMode(BAT_FULL_PIN, INPUT);      // GPIO38 已充满   (低有效)
  batAdcCalLoad();                    // 先加载比例系数，后续所有电压采样都用它
}

// ---- 采样 + 判定 + SOC + 变化检测 ----
//   force = true: **跳过 5s 节流**, 立刻采一次 —— 开机 / 深睡唤醒的"第一口"
//   电压用它 (那时 millis() 还没到 5s, 不强制的话这一次采样会被整个跳过)。
static void batteryUpdate(bool force = false) {
  // ---- 工厂调试模式: 不读任何检测引脚 ----
  if (g_factoryMode) {
    if (g_batHasData) return;                 // 已经算过就不再重复 (显示稳定)
    g_charged    = false;
    g_charging   = false;
    g_batVoltage = FACTORY_MODE_VOLT;
    g_batPercent = (uint8_t)((FACTORY_MODE_VOLT - BAT_V_EMPTY) / (BAT_V_FULL - BAT_V_EMPTY) * 100.0f);
    g_batLow     = false;
    g_batHasData = true;
    g_batLastMv  = (int16_t)(g_batVoltage * 1000.0f + 0.5f);
    g_batWasCharged  = false;
    g_batWasCharging = false;
    g_batLastPercent = g_batPercent;
    g_batNeedsPaint  = false;                 // 固定值, 不需要额外刷新
    Serial.printf("[电池] 工厂调试模式: 跳过电池检测, 固定显示 %.2fV %u%%\n",
                  (double)g_batVoltage, (unsigned)g_batPercent);
    return;
  }

  static unsigned long lastAt = 0;
  const unsigned long now = millis();
  const bool fastState = (digitalRead(BAT_FULL_PIN) == LOW) || (digitalRead(BAT_CHG_PIN) == LOW);
  // ★ 2026-11-15 按需求: 常规采样间隔 300ms → **5s** (充电状态仍即时跟随)
  // ★★ 2026-11-17 修: 开机首帧 "--" / 时钟唤醒 "0.00V" ★★
  //   旧条件只看时间: lastAt 初值 0, 而开机 / 定时唤醒走到这里时 millis() 才
  //   0.8~3s → **第一次采样直接被跳过**:
  //     · 正常开机: g_batHasData 仍是 false → 首帧电压画成 "--";
  //     · 时钟模式: g_batVoltage 还是复位后的 0.0f → 时钟屏印出 "0.00V"。
  //   现在 force=true (开机 / 时钟唤醒) 一律不节流, 先把电压拿到再画屏。
  if (!force && !fastState && (now - lastAt) < 5000UL) return;
  lastAt = now;

  g_charged  = (digitalRead(BAT_FULL_PIN) == LOW);
  g_charging = (digitalRead(BAT_CHG_PIN)  == LOW);

  float v = batReadAvg5();
  // ★★ 2026-11-17: "第一口"采样重试 (只在上屏前那一次做) ★★
  //   ADC 刚上电 / 刚深睡唤醒时头几次读数偶发 0 → 在**画屏之前**多试几次;
  //   之后的 5s 常规采样失败就等下一轮, 不在主循环里反复重试。
  if (force) {
    for (int k = 1; k < BAT_BOOT_TRIES && v <= 0.5f; k++) {
      delay(BAT_BOOT_RETRY_MS);
      v = batReadAvg5();
    }
  }
  // 还是采不到:
  //   · 有历史有效值 → 沿用它 (绝不把 0 当电压显示);
  //   · 一次都没读到过 → 保持"无数据"返回 (界面画 "--"), 5s 后再试。
  //   ★ 千万不能带着 0V 往下走: 下面的低电量保护会把 0V 当成"亏电"直接休眠。
  if (v <= 0.5f) {
    if (!g_batHasData) {
      static bool warned = false;
      if (!warned) {
        warned = true;
        Serial.println("[电池] ⚠ 首次采样无效 (0V) → 电压位先显示 \"--\", 5s 后自动重试");
      }
      return;
    }
    v = g_batVoltage;
  }

  // ADC 满电比例自校准：同一次“充满”只做一次，离开充满状态后重新武装
  if (!g_charged) {
    batAdcCalSetFullDone(false);
  } else if (!g_batFullCalDone) {
    batAdcCalibrateFull();
    batAdcCalSetFullDone(true);
  }

  // 充满状态由 GPIO38 直接定义 → 电压直接按满电处理
  const float vEff = g_charged ? BAT_V_FULL : v;

  // 首次直接采纳; 之后变化 ≥5mV 才更新, 或充电状态翻转时立即跟上
  if (!g_batHasData || g_charged || (g_batWasCharged != g_charged) ||
      (fabsf(vEff - g_batVoltage) >= 0.005f)) {
    g_batVoltage = vEff;
  }

  if (g_charged) {
    g_batPercent = 100;
  } else {
    const float soc = (vEff - BAT_V_EMPTY) / (BAT_V_FULL - BAT_V_EMPTY) * 100.0f;
    g_batPercent = (uint8_t)((soc < 0.0f) ? 0.0f : (soc > 100.0f) ? 100.0f : soc);
  }
  g_batLow = (vEff < BAT_V_LOW);            // 亏电 → 电量条清空

  // ★ "变化较大必须刷新": 电压跨过阈值 或 充电/充满状态翻转 或 SoC 变化 ≥2%
  const int16_t mv   = (int16_t)(g_batVoltage * 1000.0f + 0.5f);
  const bool stateFlip = (g_charged != g_batWasCharged) || (g_charging != g_batWasCharging);
  const bool socMoved  = (g_batPercent > g_batLastPercent + 1) ||
                         (g_batPercent + 1 < g_batLastPercent);
  if (!g_batHasData || stateFlip || socMoved || g_batLastMv < 0 ||
      abs((int)mv - (int)g_batLastMv) >= BAT_CHG_MV) {
    g_batNeedsPaint = true;
  }
  g_batWasCharged  = g_charged;
  g_batWasCharging = g_charging;
  g_batLastPercent = g_batPercent;
  g_batHasData     = true;

  // ============================================================
  // ★ 2026-11-15: 低电量保护
  //   · < 3.55V 且最近 10 次采样中 60% 命中 → 弹窗提醒 (10s / 任意键消失)
  //   · < 3.50V → 强制低电量休眠 (只保留 MID 唤醒)
  //   充电中/已充满不触发 —— 充电时电压会自然抬高。
  // ============================================================
  if (g_charging || g_charged) return;

  static float          win[BAT_WARN_WIN] = { 0 };
  static int            winPos = 0, winN = 0;
  static bool           warnOn = false;
  static unsigned long  warnAt = 0;

  win[winPos] = vEff;
  winPos = (winPos + 1) % BAT_WARN_WIN;
  if (winN < BAT_WARN_WIN) winN++;

  if (vEff < BAT_CRIT_V) {
    Serial.printf("[电池] ⚠ 电压 %.2fV < %.2fV → 强制低电量休眠\n",
                  (double)vEff, (double)BAT_CRIT_V);
    enterLowBatterySleep();
    return;
  }

  if (winN >= BAT_WARN_WIN) {
    int hit = 0;
    for (int i = 0; i < winN; i++) if (win[i] < BAT_WARN_V) hit++;
    const bool warn = (hit * 10 >= winN * 6);
    if (warn && !warnOn && millis() > 15000 &&
        (warnAt == 0 || (unsigned long)(millis() - warnAt) > 300000UL)) {
      warnOn = true;
      warnAt = millis();
      Serial.printf("[电池] ⚠ 电压偏低 (%.2fV, %d/%d 次) → 弹窗提醒\n",
                    (double)vEff, hit, winN);
      popupShow(2, "当前电池电量过低", "建议及时充电", "", 10000);
    } else if (!warn) {
      warnOn = false;
    }
  }
}

// ★ 2026-11-17 按需求: 开机 / 深睡唤醒的"第一口"电压 —— **画第一屏之前**调用。
//   内部 = 配好检测引脚 + 强制采一次 (跳过节流 + 首口重试)。
//   调用点: setup() 的电池初始化段 (主界面首帧之前) 与 clockModeRun() (时钟屏之前)。
static void batBootSample() {
  batPinsBegin();
  batteryUpdate(true);
}

// 自绘电池: 外框 (内部挖空) + 正极凸起 + 电量条
static void drawBatterySelf(int16_t x, int16_t y, uint16_t ink, uint16_t paper) {
  display.drawRect(x, y, BAT_ICON_W, BAT_ICON_H, ink);              // 外框
  display.fillRect(x + BAT_ICON_W, y + 3, 2, 2, ink);               // 正极凸起

  const int16_t iw = BAT_ICON_W - 4;      // 挖空内腔宽 (10)
  const int16_t ih = BAT_ICON_H - 4;      // 挖空内腔高 ( 4)

  // 先挖空, 亏电时就停在这里 → 只剩外框, 电量条为空
  display.fillRect(x + 2, y + 2, iw, ih, paper);
  if (g_batLow || g_batPercent == 0) return;

  int16_t fillW = (int16_t)((int32_t)iw * g_batPercent / 100);
  if (fillW < 2) fillW = 2;               // 非空时至少 2px, 保证看得出有电
  if (fillW > iw) fillW = iw;
  display.fillRect(x + 2, y + 2, fillW, ih, ink);
}

// 按 GPIO34 选择图标形态
static void drawBatteryIcon(int16_t x, int16_t y, uint16_t ink, uint16_t paper) {
  // ★ 工厂模式: 不读 GPIO34 (引脚悬空时读数不可信), 固定用自绘图标
  if (g_factoryMode) { drawBatterySelf(x, y, ink, paper); return; }

  const float vSel = (float)analogRead(BAT_SEL_PIN) * (3300.0f / 4095.0f) / 1000.0f;
  if (vSel > BAT_V_SEL) {
    display.drawBitmap(x - 1, y - 3, Battery_StyleA_16, ICON_SZ, ICON_SZ, ink);   // 用现成位图
  } else {
    drawBatterySelf(x, y, ink, paper);
  }
}

// 电压位置文字: 已充满 > 充电中 > 电压值
static void drawBatteryText(int16_t rightX, int16_t baseY, uint16_t ink, uint16_t paper) {
  char buf[24];
  if (g_charged)       snprintf(buf, sizeof(buf), "电池已充满");
  else if (g_charging) snprintf(buf, sizeof(buf), "正在充电中");
  else if (!g_batHasData) snprintf(buf, sizeof(buf), "--");
  else if (g_batVoltage >= 4.95f) snprintf(buf, sizeof(buf), "5.0V+");
  else snprintf(buf, sizeof(buf), "%.2fV", (double)g_batVoltage);

  // ★ 这里会印中文 ("电池已充满" / "正在充电中"), 所以必须走**智能排版**:
  //   ★ 颜色也必须在这里设: useFont*() 只管字高, 不管前景/背景色,
  //     否则会沿用上一次的颜色 (会出现"文字反色")。
  TidelUI.useFont(FONT_CN, 12);
  u8g2Fonts.setForegroundColor(ink);
  u8g2Fonts.setBackgroundColor(paper);
  u8g2Fonts.setFontMode(0);
  const int16_t w = (int16_t)TidelUI.getStrWidth(buf);
  u8g2Fonts.setCursor(rightX - w, baseY);
  TidelUI.smartPrint(buf);
}

// ==================== 绘制: 状态栏 ====================
void drawStatusBar() {
  const int16_t iy = SB_Y + 1;

  drawRadioIcons(SB_X + 4, iy);       // WiFi / 蓝牙 (按开关与连接状态)

  // 电池图标: 按 GPIO34 选形态 (bitmap / 自绘), 放在最右
  //   自绘图标 8px 高, 在状态栏的 16px 图标位里垂直居中 (2 + 4)
  const int16_t batX = SB_X + SB_W - ICON_SZ;
  drawBatteryIcon(batX, iy + 4, C_INK(), C_PAPER());

  // 电压 / 充电状态文字 (右对齐到图标左侧)
  drawBatteryText(batX - 4, iy + 12, C_INK(), C_PAPER());
}

// ==================== 状态栏局部刷新 ====================
//   实现放在后面 (要引用播放页的灰度刷新状态), 这里只留前置声明。
static void refreshStatusBar();
// ★ 2026-11-04: Lua 脚本运行中 (定义在文件后部的 LuaApp.h)
extern volatile bool g_luaRunning;
static void readRedrawCurrent(bool full);   // 书库/阅读页: 整屏局刷重画 (顶栏刷新用)
static void appRedrawCurrent(bool full);    // 应用页: 整屏局刷重画
static void appMoonDropEnter();             // 进入 Moondrop Link (快捷设置 Exit 返回用)

// ==================== 绘制: 综合组件内容 ====================
void drawCompositeContent(uint16_t fg, uint16_t bg) {
  const GuiItem& it = ITEMS[0];
  const int16_t cx = it.x + it.w / 2;

  styleText(FONT_CN, fg, bg);
  u8g2Fonts.setCursor(it.x + 5, it.y + 14);
  TidelUI.smartPrint(g_dateStr);                    // 真实日期 (NTP / RTC)

  int16_t lw = TidelUI.getStrWidth(wxCityText());
  u8g2Fonts.setCursor(it.x + it.w - 5 - lw, it.y + 14);
  TidelUI.smartPrint(wxCityText());

  styleText(FONT_CLOCK, fg, bg);

  int16_t hw = TidelUI.getStrWidth(g_clockH);
  u8g2Fonts.setCursor(cx - hw / 2, it.y + 57);
  TidelUI.smartPrint(g_clockH);                     // 大号时间: 时

  int16_t mw = TidelUI.getStrWidth(g_clockM);
  u8g2Fonts.setCursor(cx - mw / 2, it.y + 97);
  TidelUI.smartPrint(g_clockM);                     // 大号时间: 分

  styleText(FONT_CN, fg, bg);
  int16_t ww = TidelUI.getStrWidth(wxWidgetText());
  u8g2Fonts.setCursor(cx - ww / 2, it.y + 116);
  TidelUI.smartPrint(wxWidgetText());
}

// ==================== 主界面时间局刷 (分钟变化时用) ====================
//   ★ 不要用 drawFull() 整屏全刷 (3.4s): 主界面只有综合组件里的日期与大号时钟
//     会变。分两块局刷, 合计约 1.2s。
//
//   ★★ 窗口一律用**绝对坐标常量**, 不再从 ITEMS[0] 的 it.x/it.y 推导:
//      之前用 it.y 做基准时, 只要布局数据一动 (或与字体度量算错一处),
//      窗口就跟着错位 —— 实测表现为"日期被刷没"和"时间只刷一半"。
//      固定成常量后, 布局再怎么调, 时间局刷的范围都是确定的。
//      综合组件实际占 x=2..97 / y=3..124 (见 ITEMS[0]), 下面按它标定:
//        · 日期行: 基线 y=17 (it.y+14), 12px 字形 → 取 y=5, 高 16
//        · 时钟两行: "时"基线 y=60 (it.y+57)、"分"基线 y=100 (it.y+97),
//          38px 字形上下各留余量 → 取 y=21, 高 84 (下沿 105)
#define MAIN_TIME_DATE_X    4
#define MAIN_TIME_DATE_Y    5
#define MAIN_TIME_DATE_W    92
#define MAIN_TIME_DATE_H    16

#define MAIN_TIME_CLOCK_X   4
#define MAIN_TIME_CLOCK_Y   24
#define MAIN_TIME_CLOCK_W   92
#define MAIN_TIME_CLOCK_H   78

static void refreshMainTime() {
  // ★ 防抖: 同一秒内不重复局刷。
  //   实测抓到过一次"分钟变化"与"NTP 刚同步"在同一秒里各触发一次, 于是
  //   refreshMainTime() 连跑两遍 (日志里连着 4 次 _Update_Part), 两次局刷叠在
  //   同一片区域, 旧数字没被清干净 → 出现叠字乱象。
  static unsigned long lastAt = 0;
  const unsigned long now = millis();
  if (now - lastAt < 1000UL) return;
  lastAt = now;

  const GuiItem& it = ITEMS[0];
  const uint16_t fg = (g_focus == 0) ? C_PAPER() : C_INK();
  const uint16_t bg = (g_focus == 0) ? C_INK()   : C_PAPER();
  const int16_t  cx = it.x + it.w / 2;

  // ---- 日期区: 顶部一行 (日期 + 地点) ----
  //   ★ 高度**不能为 0**: GxEPD2 收到 h<=0 会做无效的 RAM 区域设置, 污染后续
  //     局刷 (旧内容清不掉、新旧叠字)。
  display.setPartialWindow(MAIN_TIME_DATE_X, MAIN_TIME_DATE_Y,
                           MAIN_TIME_DATE_W, MAIN_TIME_DATE_H);
  display.firstPage();
  do {
    display.fillScreen(bg);
    styleText(FONT_CN, fg, bg);
    u8g2Fonts.setCursor(it.x + 5, it.y + 14);
    TidelUI.smartPrint(g_dateStr);
    const int16_t lw = TidelUI.getStrWidth(wxCityText());
    u8g2Fonts.setCursor(it.x + it.w - 5 - lw, it.y + 14);
    TidelUI.smartPrint(wxCityText());
  } while (display.nextPage());

  // ---- 大号时钟区 (时 + 分) ----
  //   ★ 必须同时包住"时"(基线 it.y+57) 与"分"(基线 it.y+97), 否则分钟被裁掉。
  display.setPartialWindow(MAIN_TIME_CLOCK_X, MAIN_TIME_CLOCK_Y,
                           MAIN_TIME_CLOCK_W, MAIN_TIME_CLOCK_H);
  display.firstPage();
  do {
    display.fillScreen(bg);
    styleText(FONT_CLOCK, fg, bg);
    const int16_t hw = TidelUI.getStrWidth(g_clockH);
    u8g2Fonts.setCursor(cx - hw / 2, it.y + 57);
    TidelUI.smartPrint(g_clockH);
    const int16_t mw = TidelUI.getStrWidth(g_clockM);
    u8g2Fonts.setCursor(cx - mw / 2, it.y + 97);
    TidelUI.smartPrint(g_clockM);
  } while (display.nextPage());

  display.setFullWindow();
}

// ==================== 绘制: 单个焦点项 ====================
void drawItem(int idx, bool sel) {
  const GuiItem& it = ITEMS[idx];
  const uint16_t fg = sel ? C_PAPER() : C_INK();
  const uint16_t bg = sel ? C_INK()   : C_PAPER();

  display.fillRoundRect(it.x, it.y, it.w, it.h, it.radius, bg);
  if (!sel) {
    display.drawRoundRect(it.x, it.y, it.w, it.h, it.radius, fg);
  }

  if (idx == 0) {
    drawCompositeContent(fg, bg);
  } else {
    styleText(FONT_CN, fg, bg);
    int16_t tw = TidelUI.getStrWidth(it.label);
    u8g2Fonts.setCursor(it.x + (it.w - tw) / 2, it.y + it.h / 2 + 5);
    TidelUI.smartPrint(it.label);
  }
}

// ==================== 矩形相交判定 ====================
static inline bool rectHit(int x, int y, int w, int h, int X, int Y, int W, int H) {
  return !(x + w <= X || X + W <= x || y + h <= Y || Y + H <= y);
}

static bool rectGrowTo(int& X, int& Y, int& X1, int& Y1, int x, int y, int w, int h) {
  if (!rectHit(X, Y, X1 - X, Y1 - Y, x, y, w, h)) return false;
  bool grew = false;
  if (x < X)      { X  = x;     grew = true; }
  if (y < Y)      { Y  = y;     grew = true; }
  if (x + w > X1) { X1 = x + w; grew = true; }
  if (y + h > Y1) { Y1 = y + h; grew = true; }
  return grew;
}

static void rectInclude(int& X, int& Y, int& X1, int& Y1, int x, int y, int w, int h) {
  if (x < X)      X  = x;
  if (y < Y)      Y  = y;
  if (x + w > X1) X1 = x + w;
  if (y + h > Y1) Y1 = y + h;
}

// ==================== 局部刷新指定区域 ====================
void refreshRegion(int x, int y, int w, int h) {
  if (w <= 0 || h <= 0) return;

  // ★ 窗口自扩张: 完整包住所有相交元素 (理由见 rectGrowTo 上方的说明)
  int X = x, Y = y, X1 = x + w, Y1 = y + h;
  // ★ 电压待刷 → 顺手把电池区也并进来: 这一刷就顺便把电压刷掉了, 不必为它单独刷一次
  if (g_batNeedsPaint) rectInclude(X, Y, X1, Y1, BAT_AREA_X, BAT_AREA_Y, BAT_AREA_W, BAT_AREA_H);
  for (int pass = 0; pass < ITEM_COUNT + 2; pass++) {
    bool grew = false;
    if (rectGrowTo(X, Y, X1, Y1, SB_X, SB_Y, SB_W, SB_H)) grew = true;   // 状态栏是整条重画
    for (int i = 0; i < ITEM_COUNT; i++)
      if (rectGrowTo(X, Y, X1, Y1, ITEMS[i].x, ITEMS[i].y, ITEMS[i].w, ITEMS[i].h)) grew = true;
    if (!grew) break;
  }
  // 诊断: 只有真的发生了"部分相交"才打印 —— 命中它就说明原来会漏刷元素的一部分。
  // 修好之后屏幕上不该再出现"只反色一半/新光标不显示"; 这行日志留着是为了
  // 现场确认机制 (觉得吵就把下面这行的开关改成 0)。
#if 1
  if (X != x || Y != y || X1 != x + w || Y1 != y + h)
    Serial.printf("[刷新] 窗口扩张 (%d,%d %dx%d) → (%d,%d %dx%d)\n",
                  x, y, w, h, X, Y, X1 - X, Y1 - Y);
#endif
  x = X; y = Y; w = X1 - X; h = Y1 - Y;

  display.setPartialWindow(x, y, w, h);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());

    if (rectHit(x, y, w, h, SB_X, SB_Y, SB_W, SB_H)) drawStatusBar();

    for (int i = 0; i < ITEM_COUNT; i++) {
      const GuiItem& it = ITEMS[i];
      if (rectHit(x, y, w, h, it.x, it.y, it.w, it.h)) drawItem(i, i == g_focus);
    }
  } while (display.nextPage());

  display.setFullWindow();
}

// ==================== 整屏重绘 (全刷) ====================
void drawFull() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();
    for (int i = 0; i < ITEM_COUNT; i++) drawItem(i, i == g_focus);
  } while (display.nextPage());
}

// ==================== 焦点切换 (局部刷新) ====================
void setFocus(int idx) {
  if (idx < 0 || idx >= ITEM_COUNT) return;
  if (idx == g_focus) return;

  const int old = g_focus;
  g_focus = idx;

  const int x1 = min(ITEMS[old].x, ITEMS[idx].x);
  const int y1 = min(ITEMS[old].y, ITEMS[idx].y);
  const int x2 = max(ITEMS[old].x + ITEMS[old].w, ITEMS[idx].x + ITEMS[idx].w);
  const int y2 = max(ITEMS[old].y + ITEMS[old].h, ITEMS[idx].y + ITEMS[idx].h);

  refreshRegion(x1, y1, x2 - x1, y2 - y1);
}

// ==================== 长按跳行 ====================
int jumpRow(int dir) {
  const int r  = ROW_OF[g_focus];
  const int nr = (r + dir + ROW_COUNT) % ROW_COUNT;
  return ROW_FIRST[nr];
}

// ============================================================
// 快捷设置页
// ============================================================

enum GuiScreen : uint8_t {
  SCR_MAIN = 0, SCR_SETTINGS, SCR_VOLUME,
  SCR_MUSIC_LIST,      // 音乐选歌页
  SCR_MUSIC_PLAY,      // 音乐播放页
  SCR_BT,              // 蓝牙设备页
  SCR_BT_PROMPT,       // ★ 进音乐页前的「是否打开经典蓝牙」提示页
  SCR_PLAY_SET,        // ★ 播放页设置 (播放页长按 UP / DN 进入)
  SCR_LYRIC,           // ★ 歌词页 (播放设置页 →「歌词显示」进入, 长按 MID 退出)
  SCR_AP_SETUP,        // ★ 配网模式 (主界面长按 WiFi 图标进入, 长按 MID 重启退出)
  SCR_BT_LOWMEM,       // ★ 蓝牙内存不足提示 (询问是否关闭 WiFi 腾内存)
  SCR_BT_KEEPBT,       // ★ 只连了 BLE 时退出蓝牙页的提示 (是否关掉经典蓝牙省电)
  SCR_WORD,            // ★ 电子单词卡 (整块功能, 内部自管子页面)
  SCR_RTC_CAL,         // ★ RTC 校时询问弹窗 (标定窗口到期但拿不到 NTP)
  SCR_GAL_LIST,        // ★ 图库列表页 (主界面「图库」进入)
  SCR_GAL_VIEW,        // ★ 图片查看页 (整屏图片; UP/DN 旋转, MID 重刷, 长按 MID 返回)
  SCR_GAL_SET,         // ★ 图库设置页 (列表页长按 MID: 设为封面 / 灰度模式)
  SCR_BT_PEERS,        // ★ 回连设备管理页 (蓝牙页最后一项进入, 点击删除 / 长按 MID 退出)
  SCR_WIFI_MEM,        // ★ 开 Wi-Fi 内存不足: 询问是否关闭蓝牙 (不再静默释放)
  SCR_BT_WAIT,         // ★ 升级双模等待页: 「正在开启蓝牙中……」(BLE 本轮尝试结束即继续)
  SCR_AIR,             // ★ 空中传输页 (设置页 Reload 长按进入: 浏览器传文件)
  SCR_SLEEP_SET,       // ★ 休眠设置页 (LP Mode 长按进入)
  SCR_BOOK_LIST,       // ★ 我的书库 列表页 (主界面「图书馆」进入)
  SCR_BOOK_SET,        // ★ 书库设置页 (列表页长按 MID 进入)
  SCR_BOOK_DEL,        // ★ 删除本书 确认页
  SCR_BOOK_RESET,      // ★ 重置本书 确认页 (清进度 + 重建索引, 破坏性操作才二次确认)
  SCR_READ_PAGE,       // ★ 阅读页 (正文 + 顶栏 + 底部页码)
  SCR_READ_OVERVIEW,   // ★ 概览模式 (工具栏 + 50% 棋盘格虚化正文)
  SCR_READ_TOC,        // ★ 目录 (含快速翻页入口)
  SCR_READ_JUMP,       // ★ 跳转菜单: 打开目录 / 按页码跳转
  SCR_READ_JUMPNUM,    // ★ 按页码跳转: 逐位调页码 + 预览/跳转
  SCR_READ_BM,         // ★ 2026-11-09: 书签列表 (跳转菜单第三项进入)
  SCR_READ_SET,        // ★ 阅读设置
  SCR_READ_FONT,       // ★ 字体设置 (概览 → Aa): 字库 / 缩进
  SCR_READ_FONTLIB,    // ★ 字库列表 (字体设置 → 字库): 默认/文泉驿 12/14/16px
  SCR_APP,             // ★ 应用网格 (主界面「应用」)
  SCR_APP_MOONDROP,    // ★ MoonDrop Link 耳机控制
  SCR_APP_PICK,        // ★ 应用内多选页 (增益/降噪/指示灯)
  SCR_LUA_LIST,        // ★ Lua 脚本列表 (应用网格「脚本」进入)
  SCR_LUA_RUN,         // ★ Lua 脚本运行页 (脚本自己画屏)
  SCR_WEATHER,         // ★ 2026-11-15: 天气页 (主界面天气时钟组件单击进入)
  SCR_WX_HOUR,         // ★ 2026-11-17: 和风「每小时天气」列表页 (天气页单击 MID 进入)
  SCR_OTA              // ★ 固件更新页 (应用网格「固件更新」进入; 见 OtaUpdate.h)
};
static GuiScreen g_screen = SCR_MAIN;

// ★ 2026-11-15: 天气数据更新后, 只局刷主界面综合组件底部那一行
static void refreshMainWeather() {
  if (g_screen != SCR_MAIN) return;
  const GuiItem& it = ITEMS[0];
  const uint16_t fg = (g_focus == 0) ? C_PAPER() : C_INK();
  const uint16_t bg = (g_focus == 0) ? C_INK()   : C_PAPER();
  const int16_t  cx = it.x + it.w / 2;
  display.setPartialWindow(it.x + 2, it.y + 104, it.w - 4, 20);
  display.firstPage();
  do {
    display.fillScreen(bg);
    styleText(FONT_CN, fg, bg);
    const int16_t ww = TidelUI.getStrWidth(wxWidgetText());
    u8g2Fonts.setCursor(cx - ww / 2, it.y + 116);
    TidelUI.smartPrint(wxWidgetText());
  } while (display.nextPage());
  display.setFullWindow();
}


#define CTRL_COUNT    8
#define CTRL_COLS     4
#define CTRL_W        39
#define CTRL_H        23
#define CTRL_R        11
#define CTRL_Y1       23
#define CTRL_Y2       72
#define CTRL_LABEL1   64
#define CTRL_LABEL2   113
#define CTRL_TOP_H    20

enum CtrlId : uint8_t {
  CI_WIFI = 0, CI_BT, CI_BLE, CI_DARK,
  CI_RELOAD,   CI_LP, CI_VOL, CI_EXIT
};

struct CtrlItem {
  const uint8_t* icon;
  const char*    label;
  int16_t        cx;
  bool           enabled;
};

static CtrlItem CTRL[CTRL_COUNT] = {
  { WiFi_StyleA_16,       "Wi-Fi",        49,    false },
  { Bluetooth_StyleA_16,         "BT BR/EDR",   115,    false },
  { Bluetooth_StyleA_16,         "BLE",         181,    false },
  { Brightness_StyleA_16, "DarkMode",    247,    false },
  { Reload_StyleA_16,     "Reload",       49,    false },
  { LightingBolt_StyleA_16,       "LP Mode",     115,    false },
  { Volume_StyleA_16,     "Volume",      181,    false },
  { Exit_StyleA_16,       "Exit",        247,    false },
};

static const char* CTRL_TITLE = "LiwareElectron Standard";
// ★ 2026-12-08: 顶栏标题覆盖 (MOONDROP Link 等页面用), nullptr = 默认标题。
//   用变量而不是改 drawCtrlTopBar 的签名 —— 它被 drawTopBarStrip() 当函数指针用。
static const char* g_topBarTitle = nullptr;
// 时间改由 g_timeColon (NTP/RTC 实时值) 提供, 不再用固定字符串

static int g_ctrlFocus = 0;

static void ctrlBounds(int i, int& x, int& y, int& w, int& h) {
  const int16_t bx = CTRL[i].cx - CTRL_W / 2;
  const int16_t by = (i < CTRL_COLS) ? CTRL_Y1 : CTRL_Y2;
  const int16_t lb = (i < CTRL_COLS) ? CTRL_LABEL1 : CTRL_LABEL2;

  x = bx - 2;
  y = by - 2;
  w = CTRL_W + 4;
  h = (lb + 3) - y;
}

// ★ 标定中的提示点 (定义在文件后部的音乐顶栏区, 这里先用一下)
static void drawCalDotIfActive(int16_t x, int16_t y);

void drawCtrlTopBar() {
  styleText(FONT_CN, C_INK(), C_PAPER());
  u8g2Fonts.setCursor(8, 16);
  TidelUI.smartPrint(g_timeColon);          // 真实时间 HH : MM
  drawCalDotIfActive((int16_t)(8 - 6), (int16_t)(16 - 4));   // ★ 标定中: 时间左侧的提示点

  const char* title = g_topBarTitle ? g_topBarTitle : CTRL_TITLE;
  int16_t tw = TidelUI.getStrWidth(title);
  u8g2Fonts.setCursor(148 - tw / 2, 16);
  TidelUI.smartPrint(title);

  // ★ 写死的位图电池: 位置上移 3px、左移 1px (280,2 → 279,-1)
  // ★★ 2026-10-15 修: 这里原来**无条件**画充电位图 Battery_StyleA_16, 于是离电时
  //   曲库页/设置页顶栏仍显示「充电中」的图标。改走 drawBatteryIcon(): 它会读
  //   BAT_SEL_PIN (GPIO34) 判断有没有插外部电源 —— 插电才用位图, 离电则按电量自绘。
  //   坐标: 该函数插电分支内部会做 (x-1, y-3) 补偿, 传 (280, 2) 正好落回原位置。
  drawBatteryIcon(280, 2, C_INK(), C_PAPER());

  drawBatteryText(276, 14, C_INK(), C_PAPER());
}

// ============================================================
// ★ 分页菜单右侧滚动条 (2026-10-18)
// ------------------------------------------------------------
//   只画一条 **1px 竖线**, 表示"当前在第几页" —— 按**页**滚, 不按条目:
//     滑块高度 = 轨道高 / 总页数, 每翻一页整格跳一次;
//     一屏放得下 (只有 1 页) 时什么都不画。
//   ★ 调用位置必须在**所有行画完之后**: 词库的行是 296 全宽, 会盖住轨道。
//   ★ 末页是"顶部对齐到末尾"的 (top = total - perPage), 不是整页倍数,
//     所以页序号不能简单用 top/perPage —— 见下面 page 的算法。
//   用在: 曲库 / 图库 / 词库 / 蓝牙设备页。
// ============================================================
#define SCROLLBAR_X  294        // 1px 竖线: 列表内容右缘 291, 屏幕宽 296
static void drawPageScrollbar(int16_t y, int16_t h, int top, int total, int perPage) {
  if (perPage <= 0 || total <= perPage) return;     // 一屏放得下 → 不需要
  const int pages = (total + perPage - 1) / perPage;
  if (pages <= 1) return;

  const int maxTop = total - perPage;
  int page = (top >= maxTop) ? (pages - 1) : (top / perPage);
  if (page < 0)          page = 0;
  if (page > pages - 1)  page = pages - 1;

  const int y0 = y + (int)((long)h * page / pages);
  const int y1 = y + (int)((long)h * (page + 1) / pages);
  int bh = y1 - y0;
  if (bh < 3) bh = 3;                               // 页数很多时也要看得见
  display.fillRect(SCROLLBAR_X, (int16_t)y0, 1, (int16_t)bh, C_INK());
}

// ============================================================
// ★ "正在读取中……" 过渡页 (2026-10-19 按需求)
// ------------------------------------------------------------
//   进入下一级页面前先给个反馈: 局刷一屏白底 + 居中提示 (约 1.2s),
//   然后才去做真正耗时的活 (扫 SD / 解封面 / 解码图片), 最后全刷。
//   ★ 用**局刷**而不是全刷: 它只是过渡, 后面反正要全刷, 不必花 3.4s。
//   ★ 强制开闸: 可能正处在"按键合并"的关闸期, 不放开的话这一屏会被拦掉。
// ============================================================
// ★ 2026-11-03: 快捷设置 Exit 要能回到阅读概览页 (定义在文件后部)
static void readOverviewDraw(bool full);

static void showLoadingPage(const char* msg) {
  g_paintGateOpen = true;                       // 强制放行 (见上)
  display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    styleText(FONT_CN, C_INK(), C_PAPER());
    const int16_t w = TidelUI.getStrWidth(msg);
    u8g2Fonts.setCursor((int16_t)((296 - w) / 2), 70);
    TidelUI.smartPrint(msg);
  } while (display.nextPage());
  display.setFullWindow();
  Serial.printf("[GUI] 过渡页: %s\n", msg);
}

// ============================================================
// ★★ 冷启动 LOGO 页 (2026-10-28 按需求) ★★
// ------------------------------------------------------------
//   需求: "为了指示用户系统版本, 冷启动加一个和 Lite 一样的启动页面,
//          版本号和系统一致"; 后续补充:
//          · **只在非 deep-sleep 唤醒时显示** (定时唤醒走 clockModeRun 早 return;
//            MID 触摸唤醒属于深睡唤醒 → 跳过这一页, 直接进主界面);
//          · 版本号显示成 "Powered By LiwareTidelOS / v0.9" 两行。
//   布局 (296x128, 横屏):
//      左: LiwareTechlogo3232 (32x32) + "LiwareTech / 锂物科技"
//      中: 竖分隔线
//      右: "LiwareElectron / Gen1 Standard" + "Powered By LiwareTidelOS" + 版本号
// ============================================================
#define BOOT_LOGO_HOLD_MS 1200
// ★ 2026-11-10: 深睡唤醒后的"进度提示" (底部中间局刷, 直到正式刷屏覆盖)
//   用户看到 EPD 指示灯亮起后 5 秒以上屏幕都没动静。
static void wakeHintDraw(const char* msg) {
  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t w = TidelUI.getStrWidth(msg);
  display.setPartialWindow((int16_t)((296 - w) / 2 - 8), 100, (int16_t)(w + 16), 24);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor((296 - w) / 2, 117);
    TidelUI.smartPrint(msg);
  } while (display.nextPage());
  display.setFullWindow();
}

static void showBootLogo() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());

    // ---- 左块: 厂商 LOGO + 名称 ----
    display.drawBitmap(22, 26, LiwareTechlogo3232, 32, 32, C_INK());
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(22, 78);
    TidelUI.smartPrint("LiwareTech");
    u8g2Fonts.setCursor(22, 96);
    TidelUI.smartPrint("锂物科技");

    // ---- 中间竖分隔线 ----
    display.drawLine(96, 22, 96, 106, C_INK());

    // ---- 右块: 产品名 + Powered By + 版本号 ----
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(110, 38);
    TidelUI.smartPrint("LiwareElectron Gen1");
    u8g2Fonts.setCursor(110, 56);
    TidelUI.smartPrint("Standard");

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(110, 80);
    TidelUI.smartPrint("Powered By LiwareTidelOS");

    // 版本号 (与系统一致: FW_VERSION 是全工程唯一来源)
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(110, 100);
    TidelUI.smartPrint(FW_VERSION);
  } while (display.nextPage());
  Serial.printf("[GUI] 启动页: Powered By LiwareTidelOS %s\n", FW_VERSION);
  delay(BOOT_LOGO_HOLD_MS);
}

// 清空待处理按键 (定义在文件后部的触摸区; 切页/全刷之后必须调, 见实现处说明)
static void touchDropAll();
void drawCtrlItem(int i) {
  const CtrlItem& it = CTRL[i];
  const bool foc = (i == g_ctrlFocus);
  const int16_t bx = it.cx - CTRL_W / 2;
  const int16_t by = (i < CTRL_COLS) ? CTRL_Y1 : CTRL_Y2;
  const int16_t lb = (i < CTRL_COLS) ? CTRL_LABEL1 : CTRL_LABEL2;

  if (it.enabled) {
    display.drawRoundRect(bx - 2, by - 2, CTRL_W + 4, CTRL_H + 4,
                          CTRL_R + 2, C_INK());
  }

  if (foc) {
    display.fillRoundRect(bx, by, CTRL_W, CTRL_H, CTRL_R, C_INK());
  } else {
    display.fillRoundRect(bx, by, CTRL_W, CTRL_H, CTRL_R, C_PAPER());
    display.drawRoundRect(bx, by, CTRL_W, CTRL_H, CTRL_R, C_INK());
  }

  // 图标: WiFi / 蓝牙按"是否真的连上"换实心样式 (与状态栏同一套判据)
  const uint8_t* icon = it.icon;
  switch (i) {
    case CI_WIFI: icon = wifiLinkUp()  ? WiFi_StyleB_16      : WiFi_StyleA_16;      break;
    case CI_BT:   icon = g_btConnected ? Bluetooth_StyleB_16 : Bluetooth_StyleA_16; break;
    case CI_BLE:  icon = g_blePaired   ? BLE_StyleB_16       : BLE_StyleA_16;       break;
    default: break;
  }
  display.drawBitmap(it.cx - ICON_SZ / 2, by + (CTRL_H - ICON_SZ) / 2,
                     icon, ICON_SZ, ICON_SZ,
                     foc ? C_PAPER() : C_INK());

  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t lw = TidelUI.getStrWidth(it.label);
  u8g2Fonts.setCursor(it.cx - lw / 2, lb);
  TidelUI.smartPrint(it.label);
}

void refreshCtrlRegion(int x, int y, int w, int h) {
  if (w <= 0 || h <= 0) return;

  // ★ 窗口自扩张 (与 refreshRegion 同一套理由): 设置页的图标+文字也是整块重画,
  //   窗口只与某一块**部分相交**时, 那一块会"只变一半"。
  int X = x, Y = y, X1 = x + w, Y1 = y + h;
  // ★ 电压待刷 → 顺手把电池区并进来 (设置页顶栏的电池/电压画在 drawCtrlTopBar 里)
  if (g_batNeedsPaint) rectInclude(X, Y, X1, Y1, BAT_AREA_X, BAT_AREA_Y, BAT_AREA_W, BAT_AREA_H);
  for (int pass = 0; pass < CTRL_COUNT + 2; pass++) {
    bool grew = false;
    if (rectGrowTo(X, Y, X1, Y1, 0, 0, 296, CTRL_TOP_H)) grew = true;    // 顶栏整条
    for (int i = 0; i < CTRL_COUNT; i++) {
      int ix, iy, iw, ih;
      ctrlBounds(i, ix, iy, iw, ih);
      if (rectGrowTo(X, Y, X1, Y1, ix, iy, iw, ih)) grew = true;
    }
    if (!grew) break;
  }
  x = X; y = Y; w = X1 - X; h = Y1 - Y;

  display.setPartialWindow(x, y, w, h);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());

    if (rectHit(x, y, w, h, 0, 0, 296, CTRL_TOP_H)) drawCtrlTopBar();

    for (int i = 0; i < CTRL_COUNT; i++) {
      int ix, iy, iw, ih;
      ctrlBounds(i, ix, iy, iw, ih);
      if (rectHit(x, y, w, h, ix, iy, iw, ih)) drawCtrlItem(i);
    }
  } while (display.nextPage());

  display.setFullWindow();
}

void drawCtrlFull() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawCtrlTopBar();
    for (int i = 0; i < CTRL_COUNT; i++) drawCtrlItem(i);
  } while (display.nextPage());
}

void ctrlSetFocus(int idx, bool animate = true) {
  idx = ((idx % CTRL_COUNT) + CTRL_COUNT) % CTRL_COUNT;
  if (idx == g_ctrlFocus) return;

  const int old = g_ctrlFocus;
  g_ctrlFocus = idx;

  if (!animate) { drawCtrlFull(); return; }

  int ax, ay, aw, ah, bx, by, bw, bh;
  ctrlBounds(old, ax, ay, aw, ah);
  ctrlBounds(idx, bx, by, bw, bh);

  const int x1 = min(ax, bx),           y1 = min(ay, by);
  const int x2 = max(ax + aw, bx + bw), y2 = max(ay + ah, by + bh);
  refreshCtrlRegion(x1, y1, x2 - x1, y2 - y1);
}

int ctrlJumpRow(int dir) {
  return (dir > 0) ? (g_ctrlFocus + CTRL_COLS)
                   : (g_ctrlFocus + CTRL_COUNT - CTRL_COLS);
}

static GuiScreen g_ctrlBack = SCR_MAIN;   // ★ 快捷设置的来源页面 (Exit 返回用)

void ctrlExit() {
  // ★ 2026-10-24 按需求: Exit 返回**上一个页面** (例如从 Moondrop Link 进来就回 Moondrop Link)
  if (g_ctrlBack == SCR_APP_MOONDROP) {
    g_ctrlBack = SCR_MAIN;
    appMoonDropEnter();
    Serial.println("[GUI] 快捷设置 Exit → 返回 Moondrop Link");
    return;
  }
  // ★ 2026-11-03 按需求: 从阅读缩略页(概览)长按 UP/DN 进来的 → 原样返回概览页
  if (g_ctrlBack == SCR_READ_OVERVIEW) {
    g_ctrlBack = SCR_MAIN;
    g_screen   = SCR_READ_OVERVIEW;
    readOverviewDraw(true);
    Serial.println("[GUI] 快捷设置 Exit → 返回阅读概览页");
    return;
  }
  g_ctrlBack = SCR_MAIN;
  g_screen = SCR_MAIN;
  drawFull();
  Serial.println("[GUI] 返回主界面");
}

void ctrlEnter() {
  g_ctrlBack = g_screen;         // ★ 记住进入快捷设置前的页面
  g_screen = SCR_SETTINGS;
  g_ctrlFocus = 0;
  g_darkMode = CTRL[CI_DARK].enabled;
  drawCtrlFull();
  Serial.println("[GUI] 进入快捷设置");
}

// ============================================================
// 音量调节页
// ------------------------------------------------------------
// 布局:
//   ┌─────────────────────────────────────────────────┐
//   │ 00 : 51   LiwareElectron Standard   3.97V [电池] │
//   │                                                  │
//   │  ( 🔊 )  (▓▓▓▓▓▓▓▓▓▓▓▓░░░░░░░░░░░░░░)           │
//   │              Volume:  17 / 21                    │
//   └─────────────────────────────────────────────────┘
//
// ★ 按键:
//   UP 短按 → 音量 +1        DN 短按 → 音量 -1
//   UP 长按 → 音量 +1, 之后每 500ms 再 +1 (连发)
//   DN 长按 → 音量 -1, 之后每 500ms 再 -1 (连发)
//   MID 短按 或 MID 长按 → 返回快捷设置页
//
// ★ 音量条形态 (本次修改):
//   · 0        → 空槽, 无填充;
//   · 1        → 一个圆形 (直径 = 槽内部高度);
//   · 2..20    → 宽度在「圆形宽度」和「满格宽度」之间线性插值;
//   · VOL_MAX  → 完全填满内槽。
// ============================================================

#define VOL_MAX      21
#define VOL_ICON_X   36
#define VOL_ICON_Y   48
#define VOL_ICON_SZ  24
#define VOL_BAR_X    68
#define VOL_BAR_Y    46
#define VOL_BAR_W    176
#define VOL_BAR_H    28
#define VOL_BAR_R    14
#define VOL_TEXT_BASE 96

static int g_volume = 17;

// ============================================================
// ★ 设置持久化 (NVS) —— 音量 / 切歌设定 / 主题设定 / DarkMode
// ------------------------------------------------------------
//   掉电不丢, 改动即刻写入 (这些设置改得很不频繁, 不需要做写入合并)。
//   音量改完会立刻调 ac::setVolume() 让数字音量实时生效, 不用重开播放。
//   NVS 位于 flash 的 nvs 分区, 等价于 EEPROM 语义 (Preferences 封装)。
// ============================================================
// PREF_NS ("liware") 已提前到文件前部的时间/RTC 区域定义
//   (RTC 基准迁移标记 rtcLocal 与这些设置共用同一个 NVS 命名空间)
#define CUT_PAUSE      0     // 播完暂停
#define CUT_LOOP       1     // 列表循环
#define CUT_REVERSE    2     // 列表倒序
#define CUT_SHUFFLE    3     // 随机播放
#define CUT_MODE_MAX   3

#define THEME_COVER    0     // 图片 + 歌曲信息
#define THEME_TEXT     1     // 仅歌曲信息 (封面位置按"无封面图"处理)
#define THEME_MODE_MAX 1

// ============================================================
// ★★ 封面灰度 (2026-10-18 新增: 播放设置页可切换 + NVS 持久化) ★★
// ------------------------------------------------------------
//   抖动     : 2x2 / 4x4 Bayer 空间抖动 —— 纯 1bit 位图, 不占灰度通道, 最快
//              (切歌时的局刷预览本来就是这一档)
//   四灰度   : GxEPD2 的硬件 4G 通道 (2bpp 双平面 + 4 级 LUT, 一次刷新出图)
//   八灰度   : 时间灰度 3 轮 (二进制位权, 见 greyRenderTime)
//   十六灰度 : 时间灰度 4 轮
//   ★ 面板是黑白电子纸, 后三档都是"真灰度"通路而不是网点;
//     切歌瞬间仍然先用抖动位图做**局刷**预览 (局刷只能画 1bit),
//     停留 3s 后才按这一档做整屏重刷 —— 见 musicFullTick()。
//   ★ 四灰度 / 八灰度 / 十六灰度 都是从 modules/EPDTest/main.cpp 移植的实机方案,
//     其中八/十六灰度多轮刷新约 4~8s, 期间 loop 被占用 (与原来的 4G 刷新同理)。
// ============================================================
#define COVER_GREY_DITHER  0     // 抖动     (原抖动算法: Bayer 网点)
#define COVER_GREY_4       1     // 四灰度   (原 4G 硬件灰度)
#define COVER_GREY_8       2     // 八灰度   (时间灰度 3 轮)
#define COVER_GREY_16      3     // 十六灰度 (时间灰度 4 轮)
#define COVER_GREY_MAX     3

static Preferences g_prefs;
static uint8_t  g_cutMode    = CUT_LOOP;    // 默认列表循环
static uint8_t  g_themeMode  = THEME_COVER;
static uint8_t  g_coverGrey  = COVER_GREY_4; // 默认四灰度 (与加入本设置前的行为一致)
// ★ 设置页刚改过「封面灰度」→ 返回播放页后要按新档位重刷一次封面
static bool     g_coverGreyDirty = false;
// ★ 2026-12-08: 声道融合 (NVS: "mono") —— 左右平均成单声道后同时送两只耳
static bool     g_monoMix     = false;

// ------------------------------------------------------------------
// ★★ 图库设置 (2026-10-18) ★★
//   · 灰度模式 —— 与「封面灰度」同一套档位, 但**独立设置** (NVS: ggrey)
//     只作用于图库里的图片 (查看页 / 休眠壁纸), 不影响音乐封面。
//   · 设为封面 —— NVS: wall = 图片的相对路径 (空 = 没设置, 只能有一张)
//     设了之后: 自动休眠时屏幕显示这张图而不是时钟界面, 并且
//     **关闭每分钟的定时唤醒** (静止的图片不需要每分钟重刷);
//     唤醒源只剩触摸 MID, 唤醒后照常开机进主界面。
// ------------------------------------------------------------------
static uint8_t  g_galGrey = COVER_GREY_4;             // 图库灰度 (默认四灰度)
// ★ 2026-12-16 按需求: 图库"灰度刷前强刷白" —— 默认开 (与现有行为一致);
//   关闭后跳过 4G 全白白起点, 直接出灰度 (更快, 但白底可能不够白)
static bool     g_galWhiteFirst = true;
static char     g_wallPath[GAL_PATH_LEN] = { 0 };     // 设为封面的图片 (空 = 无)

// ★★ 2026-10-21 休眠设置 (LP Mode 长按进入) ★★
//   · 超时休眠时间: 1 / 5 / 10 / 30 分钟
//   · 休眠屏保: 时钟 / 图片 / 日历
//   图片屏保沿用图库的「设为封面」(g_wallPath), 由 galWallpaperDraw() 渲染。
static uint8_t g_sleepTimeoutMin = 1;                 // 超时休眠 (分钟)
static uint8_t g_saverType       = 0;                 // 0 时钟 / 1 图片 / 2 日历
static const char* const SAVER_NAMES[3] = { "时钟屏保", "图片屏保", "日历屏保" };
static const uint8_t SLEEP_TIMEOUT_OPTS[4] = { 1, 5, 10, 30 };
// 深睡保持: 本次休眠的屏保模式 (0 时钟 / 1 图片 / 2 日历)。每次休眠都会写入，
//   自动唤醒时 RAM 已复位、NVS 也还没读，绘制与再次休眠都以它为准。
RTC_DATA_ATTR static uint8_t g_rtcSaver = 0;
// ★ 2026-12-15: 深睡保持 —— 本次休眠是否处于智能刷屏节能时段 (决定画图一还是图二)
RTC_DATA_ATTR static bool g_rtcSmartEnergy = false;
// ★ 2026-12-15 按需求: 智能刷屏 —— 时段内进入节能页 (图一), 每小时才刷新一次;
//   时段外 / 关闭时照旧每分钟刷新 (图二)。NVS: smart / sstart / send
static bool    g_smartRefresh = false;
static uint8_t g_smartStart   = 23;                   // 开始小时 (含), 默认 23
static uint8_t g_smartEnd     = 6;                    // 结束小时 (不含, 可跨午夜)

// 当前是否处于"智能刷屏"节能时段
static bool smartEnergyNow() {
  if (!g_smartRefresh) return false;
  const int h = g_now.tm_hour;
  if (g_smartStart == g_smartEnd) return false;
  if (g_smartStart < g_smartEnd) return (h >= g_smartStart && h < g_smartEnd);
  return (h >= g_smartStart || h < g_smartEnd);       // 跨午夜
}

// ★★ 图库对比度 (2026-10-19 按需求) ★★
//   档位 25% / 50% / 75% / 100% / 125% / 150% / 175% / 200%, 默认 100%。
//   以 128 为中心做线性拉伸:   out = (v - 128) * pct / 100 + 128
//     · 百分比越小 → 输出被挤到中间灰附近, "颜色范围越窄";
//     · 200% 时      → 25% 墨(亮度 191) → 白, 75% 墨(亮度 64) → 黑。
//   只作用于图片本身 (用 Gallery 报上来的显示矩形), 四周留白不受影响。
#define GAL_CONTRAST_N 8
static const uint8_t GAL_CONTRAST_PCT[GAL_CONTRAST_N] = {
  25, 50, 75, 100, 125, 150, 175, 200
};
static uint8_t  g_galContrast = 3;                    // 下标 3 = 100% (默认)

static bool     g_prefsReady = false;

static const char* cutModeName(uint8_t m) {
  switch (m) {
    case CUT_PAUSE:   return "播完暂停";
    case CUT_LOOP:    return "列表循环";
    case CUT_REVERSE: return "列表倒序";
    default:          return "随机播放";
  }
}
static const char* themeModeName(uint8_t m) {
  return (m == THEME_TEXT) ? "仅歌曲信息" : "图片+歌曲信息";
}
// 封面灰度档位名 (播放设置页显示用)
static const char* coverGreyName(uint8_t m) {
  switch (m) {
    case COVER_GREY_DITHER: return "抖动";
    case COVER_GREY_4:      return "四灰度";
    case COVER_GREY_8:      return "八灰度";
    default:                return "十六灰度";
  }
}

static void prefsBegin() {
  if (g_prefsReady) return;
  g_prefsReady = g_prefs.begin(PREF_NS, false);       // false = 读写
  if (!g_prefsReady) {
    Serial.println("[设置] ⚠ NVS 打开失败, 本次改动不会保存");
    return;
  }

  g_volume    = g_prefs.getInt  ("vol",   17);
  g_cutMode   = g_prefs.getUChar("cut",   CUT_LOOP);
  g_themeMode = g_prefs.getUChar("theme", THEME_COVER);
  // ★★ 封面灰度 (2026-10-18): 抖动 / 四灰度 / 八灰度 / 十六灰度, 掉电不丢 ★★
  g_coverGrey = g_prefs.getUChar("cgrey", COVER_GREY_4);
  // ★ 2026-12-08: 声道融合 (默认关) —— 读回后同步给 AudioCore
  g_monoMix = g_prefs.getBool("mono", false);
  ac::setMonoMix(g_monoMix);
  // ★★ 图库 (2026-10-18): 灰度模式 + 设为封面的那张图 ★★
  g_galGrey = g_prefs.getUChar("ggrey", COVER_GREY_4);
  g_galWhiteFirst = g_prefs.getBool("gwhite", true);   // ★ 2026-12-16: 默认开启
  g_galContrast = g_prefs.getUChar("gcontrast", 3);      // 3 = 100% (默认)
  {
    const String w = g_prefs.getString("wall", "");
    snprintf(g_wallPath, sizeof(g_wallPath), "%s", w.c_str());
  }
  // ★ DarkMode 也从 NVS 读回 —— 之前只存了音量/切歌/主题, 暗色模式掉电就丢。
  //   读回后要**同步给设置页的开关** (CTRL[CI_DARK].enabled), 否则进设置页时
  //   光标所在开关的状态与实际显示不一致; setup() 里给边框取的值也是这个开关。
  const bool dark = g_prefs.getBool("dark", false);
  CTRL[CI_DARK].enabled = dark;
  g_darkMode            = dark;

  // ★ WiFi 开关也要持久化: 配网时可能顺手打开了它, 重启后必须仍是开的,
  //   否则 setup() 不会去连已保存的网络 (配网等于白配)。
  const bool wifion = g_prefs.getBool("wifion", false);
  CTRL[CI_WIFI].enabled = wifion;
  g_wifiOn              = wifion;

  // ★★ 蓝牙开关持久化 (2026-10-14 新增) ★★
  //   之前只存了 WiFi 开关, 蓝牙开关没存 → 每次开机 g_btOn/g_bleOn 都是 false,
  //   顶部蓝牙图标不显示、进音乐页必须先重新配对一遍。注意这里**只恢复开关状态**,
  //   不主动初始化蓝牙栈 (那要占 60~80KB 内部堆 + 开射频); 真正建链仍由
  //   "进蓝牙页 / 音乐引导"那条路径触发, 那里已经有主动回连上次设备。
  g_btOn                = g_prefs.getBool("bton",  false);
  g_bleOn               = g_prefs.getBool("bleon", false);
  // ★ 互斥纠正: 旧 NVS 可能两个都开着; 开机自动回连只认 BLE, 所以保留 BLE
  if (g_btOn && g_bleOn) {
    g_btOn = false;
    Serial.println("[设置] 检测到 BT/BLE 同时开启 → 自动关闭 BT (互斥, 以 BLE 为准)");
  }
  CTRL[CI_BT].enabled   = g_btOn;
  CTRL[CI_BLE].enabled  = g_bleOn;

  // ★★ Reload = "RTC 回写总闸" (2026-10-19) ★★
  //   开: 允许非 NTP 的 RTC 回写; 关: 只允许 NTP 同步触发的那次。
  //   默认关 —— 出厂状态就是"只信 NTP", 不会乱改 RTC。
  g_rtcReload           = g_prefs.getBool("reload", false);
  CTRL[CI_RELOAD].enabled = g_rtcReload;

  // ★ 休眠设置 (2026-10-21)
  g_sleepTimeoutMin = g_prefs.getUChar("sleetmo", 1);
  {
    bool ok = false;
    for (int i = 0; i < 4; i++) if (SLEEP_TIMEOUT_OPTS[i] == g_sleepTimeoutMin) ok = true;
    if (!ok) g_sleepTimeoutMin = 1;
  }
  g_saverType = g_prefs.getUChar("saver", 0);
  if (g_saverType > 2) g_saverType = 0;
  // ★ 2026-12-15: 智能刷屏 (开关 + 起止小时, 默认 23-06)
  g_smartRefresh = g_prefs.getBool("smart", false);
  g_smartStart   = g_prefs.getUChar("sstart", 23);
  g_smartEnd     = g_prefs.getUChar("send",   6);
  if (g_smartStart > 23) g_smartStart = 23;
  if (g_smartEnd   > 23) g_smartEnd   = 6;
  Serial.printf("[设置] 超时休眠 %u 分钟 | 休眠屏保 %s | 智能刷屏 %s (%02u-%02u)\n",
                (unsigned)g_sleepTimeoutMin, SAVER_NAMES[g_saverType],
                g_smartRefresh ? "开" : "关",
                (unsigned)g_smartStart, (unsigned)g_smartEnd);

  if (g_volume < 0 || g_volume > VOL_MAX) g_volume = 17;
  if (g_cutMode   > CUT_MODE_MAX)   g_cutMode   = CUT_LOOP;
  if (g_themeMode > THEME_MODE_MAX) g_themeMode = THEME_COVER;
  if (g_coverGrey > COVER_GREY_MAX) g_coverGrey = COVER_GREY_4;
  if (g_galGrey   > COVER_GREY_MAX) g_galGrey   = COVER_GREY_4;
  if (g_galContrast >= GAL_CONTRAST_N) g_galContrast = 3;   // 默认 100%

  ac::setVolume((uint8_t)g_volume, VOL_MAX);           // ★ 音量立刻生效
  Serial.printf("[设置] 音量 %d/%d | 切歌=%s | 主题=%s | 封面灰度=%s | 图库灰度=%s"
                " | DarkMode=%s | BT=%s BLE=%s\n",
                g_volume, VOL_MAX, cutModeName(g_cutMode), themeModeName(g_themeMode),
                coverGreyName(g_coverGrey), coverGreyName(g_galGrey),
                g_darkMode ? "开" : "关", g_btOn ? "开" : "关", g_bleOn ? "开" : "关");
  if (g_wallPath[0])
    Serial.printf("[设置] 休眠封面图 = %s (休眠不显示时钟, 且关闭定时唤醒)\n", g_wallPath);
}
static void prefsSaveVol()   { if (g_prefsReady) g_prefs.putInt  ("vol",   g_volume); }
static void prefsSaveCut()   { if (g_prefsReady) g_prefs.putUChar("cut",   g_cutMode); }
static void prefsSaveTheme() { if (g_prefsReady) g_prefs.putUChar("theme", g_themeMode); }
// ★ 封面灰度: 抖动 / 四灰度 / 八灰度 / 十六灰度 (改完立刻落盘, 重启后保持)
static void prefsSaveCoverGrey() { if (g_prefsReady) g_prefs.putUChar("cgrey", g_coverGrey); }
// ★ 2026-12-08: 声道融合
static void prefsSaveMonoMix()   { if (g_prefsReady) g_prefs.putBool("mono", g_monoMix); }
// ★ 图库灰度 + 设为封面的图片 (2026-10-18)
static void prefsSaveGalGrey()   { if (g_prefsReady) g_prefs.putUChar("ggrey", g_galGrey); }
static void prefsSaveGalWhite()  { if (g_prefsReady) g_prefs.putBool ("gwhite", g_galWhiteFirst); }
static void prefsSaveWall()      { if (g_prefsReady) g_prefs.putString("wall", g_wallPath); }
// ★ 图库对比度档位 (2026-10-19)
static void prefsSaveGalContrast() { if (g_prefsReady) g_prefs.putUChar("gcontrast", g_galContrast); }
static void prefsSaveDark()  { if (g_prefsReady) g_prefs.putBool ("dark",  g_darkMode); }
static void prefsSaveWifi()  { if (g_prefsReady) g_prefs.putBool ("wifion", CTRL[CI_WIFI].enabled); }
// ★ 蓝牙两个开关: 每次改动都落盘 (改得很不频繁, 不需要写入合并)。
//   写 g_btOn/g_bleOn 而非 CTRL[], 因为调用点可能只改了其中一个。
static void prefsSaveBt()    { if (g_prefsReady) g_prefs.putBool ("bton",  g_btOn); }
static void prefsSaveBle()   { if (g_prefsReady) g_prefs.putBool ("bleon", g_bleOn); }
// ★ Reload (= RTC 回写许可) 持久化 (2026-10-19)
static void prefsSaveReload() { if (g_prefsReady) g_prefs.putBool("reload", g_rtcReload); }
// ★ 休眠设置 (2026-10-21)
static void prefsSaveSleepCfg() {
  if (!g_prefsReady) return;
  g_prefs.putUChar("sleetmo", g_sleepTimeoutMin);
  g_prefs.putUChar("saver",   g_saverType);
  // ★ 2026-12-15: 智能刷屏开关 + 起止小时
  g_prefs.putBool ("smart",   g_smartRefresh);
  g_prefs.putUChar("sstart",  g_smartStart);
  g_prefs.putUChar("send",    g_smartEnd);
}

// ---- 绘制: 胶囊进度条 ----
void drawVolBar() {
  const int16_t inner = 3;   // 内边距

  // 空槽 (底色 + 外框), 永远绘制
  display.fillRoundRect(VOL_BAR_X, VOL_BAR_Y, VOL_BAR_W, VOL_BAR_H,
                        VOL_BAR_R, C_PAPER());
  display.drawRoundRect(VOL_BAR_X, VOL_BAR_Y, VOL_BAR_W, VOL_BAR_H,
                        VOL_BAR_R, C_INK());

  // 音量 0: 只留空槽
  if (g_volume <= 0) return;

  const int16_t maxW   = VOL_BAR_W - inner * 2;   // 最大填充宽度 (170)
  const int16_t innerH = VOL_BAR_H - inner * 2;   // 内部高度     ( 22)

  // ★ 填充宽度映射:
  //     音量 1        → innerH        (圆形: 宽 == 高)
  //     音量 VOL_MAX  → maxW          (满格)
  //     中间线性插值, 保证 1..21 单调平滑
  int16_t fillW = innerH +
                  (int32_t)(maxW - innerH) * (g_volume - 1) / (VOL_MAX - 1);

  if (fillW > maxW)   fillW = maxW;
  if (fillW < innerH) fillW = innerH;

  // 圆角半径: 最大为 innerH/2 (胶囊形); 填充宽度较小时相应缩半 (圆形)
  int16_t r = innerH / 2;
  if (r > fillW / 2) r = fillW / 2;

  display.fillRoundRect(VOL_BAR_X + inner, VOL_BAR_Y + inner,
                        fillW, innerH, r, C_INK());
}

// ---- 绘制: 数值文字 ----
void drawVolText() {
  char buf[32];
  snprintf(buf, sizeof(buf), "Volume:  %d / %d", g_volume, VOL_MAX);

  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t tw = TidelUI.getStrWidth(buf);
  u8g2Fonts.setCursor(148 - tw / 2, VOL_TEXT_BASE);
  TidelUI.smartPrint(buf);
}

// ---- 绘制: 音量页 (整屏) ----
void drawVolPage() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());

    drawCtrlTopBar();

    display.drawBitmap(VOL_ICON_X, VOL_ICON_Y, Volume_StyleA_24,
                       VOL_ICON_SZ, VOL_ICON_SZ, C_INK());

    drawVolBar();
    drawVolText();
  } while (display.nextPage());
}

// ---- 音量页: 局部刷新 (进度条 + 数值) ----
void refreshVolRegion() {
  const int x = VOL_BAR_X;
  const int y = VOL_BAR_Y;
  const int w = VOL_BAR_W;
  const int h = (VOL_TEXT_BASE + 3) - y;

  display.setPartialWindow(x, y, w, h);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawVolBar();
    drawVolText();
  } while (display.nextPage());
  display.setFullWindow();
}

// ---- 音量增减 ----
//   syncPeer = true 时把新音量通过 AVRCP 同步给耳机 (设备端调音量 → 耳机音量条跟着动)
//   耳机端自己调音量触发的调整要传 false, 否则会来回回环。
void volAdjust(int delta, bool syncPeer = true) {
  int nv = g_volume + delta;
  if (nv < 0)       nv = 0;
  if (nv > VOL_MAX) nv = VOL_MAX;
  if (nv == g_volume) return;

  g_volume = nv;
  ac::setVolume((uint8_t)g_volume, VOL_MAX);   // ★ 实时改数字音量 (立即生效)
  prefsSaveVol();                              // ★ 掉电不丢
  Serial.printf("[GUI] Volume = %d / %d\n", g_volume, VOL_MAX);
  // ★ 同步到耳机端 (AVRCP Absolute Volume, 0..127)
  //   只在经典链路 + AVRCP CT 通道都就绪时发: CT 未连时调用会返回错误,
  //   而且会和正在进行的建链流程抢蓝牙任务 (实测会让 A2DP 更容易掉线)。
  if (syncPeer && g_clsConn && g_avrcCtUp)
    btSetAbsVolume((uint8_t)((uint32_t)g_volume * 127u / VOL_MAX));
  // ★ 只有**音量页**才刷新那一块: 耳机端也能改音量 (AVRCP), 那时人可能在主界面,
  //   无条件刷新会把当前页面刷花。
  if (g_screen == SCR_VOLUME) refreshVolRegion();
}

// ---- 音量页长按连发 ----
//   ★ 连发不再由 loop 里的定时器驱动 —— loop 会被刷屏阻塞, 连发会卡成一顿一顿,
//     而且松手也要等 loop 转回来才停。现在改为: **触摸生产者在长按保持期间**
//     每 VOL_REPEAT_MS 记一次连发计数, 由消费者取走后执行 volAdjust()
//     (见文件后部「触摸生产者 → GUI 消费者」一节)。
//   ★ 连发只在音量页有意义: 消费者会丢弃其它页面的连发计数; 进/出音量页时也主动清一次。
#define VOL_REPEAT_MS  300
static void touchDropRepeats();      // 定义在文件后部的触摸区

// ---- 进入 / 退出音量页 ----
// ★ 播放设置页 / 播放页局部重绘 都定义在后面的音乐区域, 这里先声明。
static void psetDraw(bool full);
static void redrawNonCover(bool withTopBar);

// ★ 记住从哪进来的 (快捷设置页 / 播放设置页), 退出时**原路返回**。
static GuiScreen g_volBack = SCR_SETTINGS;

void volEnter() {
  if (g_screen != SCR_VOLUME) g_volBack = g_screen;
  g_screen = SCR_VOLUME;
  touchDropRepeats();          // 丢掉进页面前残留的连发计数
  drawVolPage();
  Serial.println("[GUI] 进入音量调节 (MID 返回)");
}

void volExit() {
  touchDropRepeats();          // 离开音量页 → 连发计数一并作废
  if (g_volBack == SCR_PLAY_SET) {
    g_screen = SCR_PLAY_SET;
    psetDraw(true);
    Serial.println("[GUI] 返回播放设置页");
    return;
  }
  g_screen = SCR_SETTINGS;
  drawCtrlFull();
  Serial.println("[GUI] 返回快捷设置");
}

// ---- 设置页: MID 短按 = 切换开关 ----
// ============================================================
// WiFi 内存闸门 (2026-10-15)
// ------------------------------------------------------------
//   实测: 蓝牙栈起来后内部堆只剩 22KB, 这时再开 WiFi 会出现
//       WiFiGeneric.cpp: _start_network_event_task(): Network Event Task Start Failed
//   随后扫描直接返回 -2 (WIFI_SCAN_FAILED) —— 因为 WiFi 事件任务建不出来。
//   反方向本来就有 releaseWifiForBt() (为蓝牙腾内存去关 WiFi), 这里补上对称的
//   这一半: 开 WiFi 之前先看内部堆, 不够就真正释放蓝牙栈。
//   60KB 这个阈值: WiFi 驱动 + 事件任务 + 协议栈大约需要 40~50KB 连续内部 RAM,
//   留一点余量避免刚好卡在边界上。
//   ★★ 2026-10-28 按需求"至少保证 BT+WiFi 或 BLE+WiFi 能共存": ★★
//     OTA 模块的两块内部 RAM 大户已改成惰性分配 (8KB 中转块 + 2KB CA 缓存),
//     静态占用从 15.9% 降到 ~14.7%; 同时把闸门从 60KB 收紧到 46KB ——
//     实测蓝牙栈起来后约 35~45KB, 现在这个值允许"边连耳机边开 WiFi"。
//     真不够时 WiFi 事件任务会失败并打日志, 再由上层提示 (不会静默杀蓝牙)。
#define WIFI_MIN_INTERNAL_HEAP  62000UL
// ★★ 2026-11-02 修 (WiFi 扫描崩溃): 扫描所需的最低内部堆 (WiFi 栈起来**之后**剩下的)。
//   实测串口:
//     [WiFi] 自动连接: 开始扫描 (已存 2 组)…
//     ESP_ERROR_CHECK failed: esp_err_t 0x101 (ESP_ERR_NO_MEM)
//     file: "IDF/components/esp_timer/src/ets_timer_legacy.c" line 69  (ets_timer_setfn)
//   根因: 46KB 门槛只够把 WiFi 栈拉起来, 拉起来后内部堆只剩几 KB; 扫描时
//   net80211 要建 ets_timer / 扫描缓冲 → esp_timer_create 返回 NO_MEM →
//   ESP_ERROR_CHECK 直接 abort 重启。所以:
//     · 开 WiFi 的门槛回到 62KB (46KB 实测会让扫描期堆见底);
//     · 扫描前再硬校验一次剩余量 (见 wifiAutoBegin), 不够就安全放弃, 绝不硬上。
#define WIFI_SCAN_MIN_INTERNAL_HEAP 14000UL

// ★★ 2026-10-21: 内存不足时**不再静默释放蓝牙**, 改为返回 false 让上层决定 ★★
//   开机自动连 WiFi 走的是无人值守路径 → 直接跳过 (不杀翻页器);
//   用户在设置页手动开 WiFi → ctrlToggle 弹窗确认 (SCR_WIFI_MEM)。
static bool wifiEnsureMemory() {
  const uint32_t now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  if (now >= WIFI_MIN_INTERNAL_HEAP) return true;
  Serial.printf("[WiFi] 内部堆仅 %u 字节 (< %u), 本次不自动释放蓝牙 (交给用户确认)\n",
                (unsigned)now, (unsigned)WIFI_MIN_INTERNAL_HEAP);
  return false;
}

// 开 Wi-Fi 内存不足的确认页 (定义在 promptBtnsDraw 之后)
static int g_wifiMemSel = 0;
// ★ 2026-11-06: 这次弹窗是"为了配网"还是"为了普通开 WiFi"
static bool g_wifiMemToAp = false;
static const char* const WIFIMEM_NAMES[2] = { "关闭蓝牙并开Wi-Fi", "取消" };
static void wifiMemDraw();
static void wifiMemConfirm();
// ★ 2026-11-02: ctrlToggle / 弹窗重绘都要用 (定义在文件后部)
static void popupShow(int kind, const char* l1, const char* l2, const char* l3, unsigned long ms);
// ★ 2026-11-03: 关 WiFi 时要真的停状态机 + 回收射频栈 (定义在 WiFi 状态机之后)
static void wifiAutoStop();
// ★ 立即休眠 (LP Mode 点击) —— 定义在文件后部的休眠段
//   ★ saverShown=true: 屏保画面已经在屏上 (预休眠页), 深睡时不必再重画
static void enterSleepClock(bool saverShown = false);
static void enterLowBatterySleep();     // ★ 2026-11-15: 低电量强制休眠 (不返回)

// ============================================================
// ★★ 2026-11-03: 关闭蓝牙开关的统一收尾 (BT / BLE 共用) ★★
// ------------------------------------------------------------
//     · 链路断了、扫描停了, 但 **Bluedroid + 控制器栈仍驻留**;
//     · 界面显示"已关", 内部堆却没还 —— 经典 ~86KB / 仅 BLE ~60KB。
//   之后开 WiFi、进蓝牙页、OTA 全都在更紧的内存里跑, 正是
//   "hash_map_set OOM 断言" / "SPP 初始化断言" 的温床。
//   现在: 断链路 → 停扫描 → btStackDown() 真正拆栈, 把内存还给系统。
//   ⚠ 代价: 下次进蓝牙页要重新 init (约 1~2s), 换 60~86KB 内部 RAM。
// ============================================================
// ============================================================
// ★★ 2026-11-05: BLE-only 栈不能软拆 → "软复位 + 开机直达目标页" ★★
// ------------------------------------------------------------
//   拆经典 (BTDM/CLASSIC) 栈、拆 WiFi 栈都没事 —— 问题专属于
//   esp_bt_controller_deinit() 拆除 BLE-only 控制器这条路径
//   (btStackDown/btBleQuiesce 里为它做的各种收尾仍压不住)。
//   控制器模式本来就无法动态切换, 所以干脆不 deinit:
//     ① 记录"复位后要进哪一页"到 NVS (0=主页 / 1=蓝牙页);
//     ② 保存阅读进度与开关状态;
//     ③ ESP.restart();
//   复位后控制器是全新 IDLE, 直接按目标模式 init, 完全绕开 BLE deinit。
// ============================================================
static void readWriteProgressFiles(bool updateLastBook);   // 前置声明 (定义在书库段)

// ★ 2026-11-05: 复位时要带过去的"音乐引导配对流程"标记
static bool g_bootReturnMusic = false;

static void btRebootWithTarget(const char* why, uint8_t toPage) {
  Serial.printf("[BT] ⚠ %s: 需要拆 BLE-only 栈 → 软复位 (复位后%s)\n",
                (why && why[0]) ? why : "模式切换",
                toPage == BT_BOOT_TO_BTPAGE ? "直接进蓝牙页" : "回主页");
  // 复位会丢掉未落盘的内存状态 → 先把阅读进度与开关存好
  if (rd::g_book.filename[0] && rd::g_book.totalPages) {
    rd::rdProgressSave(true);
    readWriteProgressFiles(true);
  }
  g_btOn   = CTRL[CI_BT].enabled;
  g_bleOn  = CTRL[CI_BLE].enabled;
  g_wifiOn = CTRL[CI_WIFI].enabled;
  prefsSaveBt();
  prefsSaveBle();
  prefsSaveWifi();
  if (g_prefsReady) {
    g_prefs.putUChar("bootTo", toPage);
    // ★ 复位后是否仍按"连上就进选歌页"处理 (BT 引导流程)
    g_prefs.putBool("bootMusic", g_bootReturnMusic && toPage == BT_BOOT_TO_BTPAGE);
  }
  Serial.println("[BT] 软复位中…");
  Serial.flush();
  delay(300);
  ESP.restart();
}

// 只有"当前是 BLE-only 栈且控制器还活着"才复位; 其余情况返回 false 走原逻辑
static bool btRebootIfBleStack(const char* why, uint8_t toPage) {
  if (!g_btInitedBleOnly) return false;
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) return false;
  btRebootWithTarget(why, toPage);
  return true;                    // 不会到达
}

static void btOffAndFree(const char* why) {
  Serial.printf("[GUI] 蓝牙关闭 (%s) → 断链路 + 停扫描 + 释放协议栈\n",
                (why && why[0]) ? why : "开关切换");
  btGuiDisconnect();
  btGuiStopScan();
  // ★ 2026-11-05: BLE-only 栈 deinit 会 100% 死机 → 这里**不拆栈**, 只断链路 +
  //   停扫描 (省电目的已达成)。用户关个 BLE 开关不应该被强制重启;
  //   真正的内存回收交给"切经典蓝牙 / 开 WiFi 腾内存"时的软复位。
  if (g_btInitedBleOnly && btGuiReady()) {
    Serial.println("[GUI] BLE-only 栈暂不释放 (拆除会死机; 下次切经典/腾内存时复位回收)");
    return;
  }
  if (btRebootIfBleStack(why ? why : "关闭蓝牙", BT_BOOT_TO_MAIN)) return;
  if (btGuiReady() || esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
    if (!btStackDown())
      Serial.println("[GUI] ⚠ 蓝牙栈释放失败 (BLE 链路还在收尾) → "
                     "下次进蓝牙页会自动重试清理");
  }
}

// ★★ 休眠确认页 + 自动切 BLE (2026-10-28) —— 定义在文件后部, 这里先声明 ★★
//   (翻页器的拍照键/按键在 ptRemoteTick 与 onShortPress/onLongPress 里就要用到)
static bool sleepAskShow(const char* why);   // true = 已显示确认页; false = 走原逻辑立刻休眠
static bool sleepAskCancelByInput();         // true = 这次输入是用来取消休眠的
static void sleepAskTick();                  // loop 里推进: 60s 无输入 → 正式休眠
static bool sleepAskActive();
static bool autoBleTakeover(const char* why, bool backToMain);
static void btReconnDeadTick();

// ============================================================
// ★ 休眠设置页 (2026-10-21): 设置页长按 LP Mode 进入
// ------------------------------------------------------------
// 项: 超时休眠时间(1/5/10/30 分钟) / 休眠屏保(时钟/图片/日历) / 立即休眠 / 返回
// 按键: UP/DN 移动 · MID 切换值或执行 · 长按 MID 返回
// ============================================================
static int g_sleepSetSel = 0;
static const char* const SLEEPSET_NAMES[6] = { "超时休眠", "休眠屏保", "夜间省电设置", "立即休眠", "重启设备", "返回" };

static void sleepSetDraw(bool full = false) {
  // ★ 2026-10-21: 改局刷 —— 翻项/切值只刷内容区 (1.2s), 不再整屏全刷 (3.4s)
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 18, 296, 128 - 18);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    if (full) drawCtrlTopBar();

    for (int i = 0; i < 6; i++) {
      const int16_t y = (int16_t)(22 + i * 15);
      const bool sel = (i == g_sleepSetSel);
      display.fillRect(0, y, 296, 14, sel ? C_INK() : C_PAPER());
      const uint16_t fg = sel ? C_PAPER() : C_INK();
      const uint16_t bg = sel ? C_INK()   : C_PAPER();
      styleText(FONT_CN, fg, bg);
      u8g2Fonts.setCursor(10, (int16_t)(y + 13));
      TidelUI.smartPrint(SLEEPSET_NAMES[i]);

      char vb[24] = "";
      if (i == 0)      snprintf(vb, sizeof(vb), "%u 分钟", (unsigned)g_sleepTimeoutMin);
      else if (i == 1) snprintf(vb, sizeof(vb), "%s", SAVER_NAMES[g_saverType]);
      else if (i == 2) snprintf(vb, sizeof(vb), "%s", g_smartRefresh ? "开" : "关");
      if (vb[0]) {
        const int16_t w = TidelUI.getStrWidth(vb);
        u8g2Fonts.setCursor((int16_t)(286 - w), (int16_t)(y + 13));
        TidelUI.smartPrint(vb);
      }
    }

    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* hint = "MID切换  长按MID返回";
    const int16_t hw = TidelUI.getStrWidth(hint);
    u8g2Fonts.setCursor((int16_t)((296 - hw) / 2), 124);
    TidelUI.smartPrint(hint);
  } while (display.nextPage());
}

static void sleepSetEnter() {
  g_sleepSetSel = 0;
  g_screen      = SCR_SLEEP_SET;
  Serial.printf("[休眠设置] 进入 (超时 %u 分钟, 屏保 %s)\n",
                (unsigned)g_sleepTimeoutMin, SAVER_NAMES[g_saverType]);
  sleepSetDraw(true);
}

static void sleepSetConfirm() {
  switch (g_sleepSetSel) {
    case 0: {
      int idx = 0;
      for (int i = 0; i < 4; i++) if (SLEEP_TIMEOUT_OPTS[i] == g_sleepTimeoutMin) { idx = i; break; }
      idx = (idx + 1) % 4;
      g_sleepTimeoutMin = SLEEP_TIMEOUT_OPTS[idx];
      prefsSaveSleepCfg();
      Serial.printf("[休眠设置] 超时 = %u 分钟\n", (unsigned)g_sleepTimeoutMin);
      sleepSetDraw();
      return;
    }
    case 1:
      g_saverType = (uint8_t)((g_saverType + 1) % 3);
      // ★ 2026-10-22 按需求: 屏保切到**非图片模式** (时钟/日历) → 一并设为「非图片锁屏」
      if (g_saverType != 1 && g_wallPath[0]) {
        g_wallPath[0] = 0;
        prefsSaveWall();
        Serial.println("[休眠设置] 屏保非图片 → 已清除锁屏图 (非图片锁屏)");
      }
      prefsSaveSleepCfg();
      Serial.printf("[休眠设置] 屏保 = %s%s\n", SAVER_NAMES[g_saverType],
                    (g_saverType == 1 && !g_wallPath[0]) ? " (还没设置封面图, 会退回时钟)" : "");
      sleepSetDraw();
      return;
    case 2:
      // ★ 2026-12-15 按需求: 智能刷屏开关
      g_smartRefresh = !g_smartRefresh;
      prefsSaveSleepCfg();
      Serial.printf("[休眠设置] 智能刷屏 = %s\n", g_smartRefresh ? "开" : "关");
      sleepSetDraw();
      return;
    case 3:
      Serial.println("[休眠设置] 立即休眠");
      enterSleepClock();                     // 不返回
      return;
    case 4:
      // ★ 2026-12-15 按需求: 软复位设备 (不是断电重启, 直接 ESP.restart)
      Serial.println("[休眠设置] 重启设备 → 软复位");
      Serial.flush();
      ESP.restart();
      return;
    default:
      g_screen = SCR_SETTINGS;
      drawCtrlFull();
      return;
  }
}

void ctrlToggle() {
  const int idx = g_ctrlFocus;

  if (idx == CI_EXIT) { ctrlExit(); return; }
  if (idx == CI_VOL)  { volEnter(); return; }

  // ★ 2026-10-21 按需求: 点击设置的 LP Mode → **立即休眠** (不用等超时)
  if (idx == CI_LP) {
    Serial.println("[休眠] LP Mode → 立即进入休眠");
    enterSleepClock();                     // 不返回
  }

  // ★★ 2026-10-21: 打开 Wi-Fi 前先看内存 —— 不够就**弹窗确认是否关闭蓝牙** ★★
  //   旧行为是 wifiEnsureMemory() 静默 btStackDown(), 用户完全不知道翻页器/耳机
  //   被拆掉了。现在改成和"蓝牙关 Wi-Fi"对称的确认流程。
  if (idx == CI_WIFI && !CTRL[CI_WIFI].enabled) {
    const uint32_t h = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (h < WIFI_MIN_INTERNAL_HEAP) {
      if (btGuiReady()) {
        Serial.printf("[WiFi] 内部堆 %u < %u → 弹窗询问是否关闭蓝牙\n",
                      (unsigned)h, (unsigned)WIFI_MIN_INTERNAL_HEAP);
        g_wifiMemSel = 0;
        g_screen     = SCR_WIFI_MEM;
        wifiMemDraw();
        return;
      }
      // ★★ 2026-11-02: 没有蓝牙可关时也不许硬开 ★★
      //   实测: 内部堆刚过旧门槛就开 WiFi, 扫描时 net80211 申请 ets_timer 失败
      //   → ESP_ERROR_CHECK(esp_timer_create) abort → 重启。
      //   宁可不连, 也不能崩; 开关保持关闭并提示用户。
      Serial.printf("[WiFi] 内部堆 %u < %u 且没有蓝牙可释放 → 本次不开启\n",
                    (unsigned)h, (unsigned)WIFI_MIN_INTERNAL_HEAP);
      drawCtrlFull();
      popupShow(2, "Wi-Fi", "内存不足", "请稍后重试", 4000);
      return;
    }
  }

  const bool btWasOn  = CTRL[CI_BT].enabled;      // ★ 关掉之前的状态 (下面要判断"是不是刚被关")
  const bool bleWasOn = CTRL[CI_BLE].enabled;
  CTRL[idx].enabled = !CTRL[idx].enabled;

  // ★ DarkMode: 整屏配色反转, 必须整屏全刷
  if (idx == CI_DARK) {
    g_darkMode = CTRL[CI_DARK].enabled;
    // ★ 屏外那一圈边框 (0x50 CDI 的 VBD[1:0]) 也跟着走:
    //     暗色 → 黑边 (0x94) / 浅色 → 白边 (0x97)。
    //   随后这次整屏全刷会走 _Init_Part, 就用上新的边框值。
    epdGrey.setBorderBlack(g_darkMode);
    prefsSaveDark();                       // ★ 写入 NVS, 掉电不丢
    Serial.printf("[GUI] %s -> %s (整屏反色%s)\n", CTRL[idx].label,
                  CTRL[idx].enabled ? "ON" : "OFF",
                  g_darkMode ? ", 边框=黑" : ", 边框=白");
    drawCtrlFull();
    return;
  }

  // ★★ 开关**全自动互斥** (2026-10-21 按需求): 任何时刻最多一个蓝牙模式开着 ★★
  //     打开 BT   → 自动关闭 BLE
  //     打开 BLE  → 自动关闭 BT
  //     关闭其中一个 → 另一个保持不变
  int extra = -1;
  if (idx == CI_BT && CTRL[CI_BT].enabled) {
    if (CTRL[CI_BLE].enabled) { CTRL[CI_BLE].enabled = false; extra = CI_BLE; }
  } else if (idx == CI_BLE && CTRL[CI_BLE].enabled) {
    if (CTRL[CI_BT].enabled) { CTRL[CI_BT].enabled = false; extra = CI_BT; }
  }

  // 同步给顶部图标 (决定 WiFi / 蓝牙图标显不显示、要不要加 "(LE)")
  g_wifiOn = CTRL[CI_WIFI].enabled;
  g_btOn   = CTRL[CI_BT].enabled;
  g_bleOn  = CTRL[CI_BLE].enabled;

  // ★★ 经典蓝牙刚被关掉 (无论是直接关 BT, 还是"关 BLE 连带关 BT") → **真断开链路** ★★
  //   只改开关的话, A2DP 链路还挂着: 再进音乐页不用重连就能进选歌页 (用户看到"蓝牙没断"),
  //   而且双方射频一直保持连接态 → 白耗电。btDisconnect() 会顺手解除自动回连。
  // ★ 任一蓝牙模式被关闭 (含互斥自动切换) → 真断开当前链路 + 停扫描
  if ((btWasOn && !g_btOn) || (bleWasOn && !g_bleOn)) {
    btOffAndFree("设置页开关");
  }

  // ★★ Reload = RTC 回写总闸 (2026-10-19 按需求) ★★
  //   开 → 允许**非 NTP** 的 RTC 回写 (定时回写 / 标定开窗 / 手动设定 …);
  //   关 → 只允许 NTP 同步触发的那一次回写。
  if (idx == CI_RELOAD) {
    g_rtcReload = CTRL[CI_RELOAD].enabled;
    prefsSaveReload();
    Serial.printf("[设置] RTC 回写许可 (Reload) = %s\n",
                  g_rtcReload ? "开 (允许非 NTP 回写)" : "关 (只允许 NTP 回写)");
  }

  // ★ WiFi 开关持久化 + 立即联网: 开着就该去连, 不用等下次开机
  if (idx == CI_WIFI) {    prefsSaveWifi();
    if (CTRL[CI_WIFI].enabled) { wifiConnectFromNvs(); ntpBegin(); }
    else {
      // ★ WiFi 关闭 → 不允许再对时: 先停 SNTP, 再停状态机 + 断链路 + 关射频
      //   (旧代码只 disconnect(false, false): 状态机会把 WiFi 又连回去,
      //    射频栈的 ~45KB 内部堆也一直不还 —— 见 wifiAutoStop() 说明)
      ntpStop();
      wifiAutoStop();
    }
  }

  // ★★ 蓝牙开关持久化 (2026-10-14 新增) ★★
  //   改 BT / 改 BLE 都可能连带另一个 (联动规则见上), 所以两个键一起写:
  //   NVS 写入很便宜 (这两项改动极少), 不值得为省一次写去做脏值比较。
  if (idx == CI_BT || idx == CI_BLE) {
    prefsSaveBt();
    prefsSaveBle();
    Serial.printf("[设置] 蓝牙开关已保存: BT=%s BLE=%s (重启后保持)\n",
                  g_btOn ? "开" : "关", g_bleOn ? "开" : "关");
  }

  Serial.printf("[GUI] %s -> %s\n", CTRL[idx].label,
                CTRL[idx].enabled ? "ON" : "OFF");

  int ax, ay, aw, ah;
  ctrlBounds(idx, ax, ay, aw, ah);
  int x1 = ax, y1 = ay, x2 = ax + aw, y2 = ay + ah;

  if (extra >= 0) {
    int bx, by, bw, bh;
    ctrlBounds(extra, bx, by, bw, bh);
    x1 = min(x1, bx);           y1 = min(y1, by);
    x2 = max(x2, bx + bw);      y2 = max(y2, by + bh);
  }
  refreshCtrlRegion(x1, y1, x2 - x1, y2 - y1);
}

// ============================================================
// 音乐: 选歌页 + 播放页
// ------------------------------------------------------------
// 入口: 主界面光标停在「音乐」上按 MID
//
// 选歌页: 扫描 SD 卡 /Music → /music → /Songs → / 下的 mp3/wav/flac
//         UP/DN     移动光标 (滚动时整屏重绘, 仅移动时局刷两行)
//         UP/DN 长按 翻页 (±5)
//         MID 短按   打开选中曲目
//         MID 长按   返回主界面
//
// 播放页: 左封面 84x84 + 右侧「文件名 / 专辑 / 歌手」+ 控制键 + 时长
//         UP 上一曲 / DN 下一曲 / MID 暂停·继续 / MID 长按 回选歌页
//
// ★ 第一行按要求显示「文件名 + 扩展名」(如 堪解人间.mp3), 不读 ID3 标题;
//   专辑 / 歌手 / 封面来自文件内嵌标签 (MusicMeta.h)。
//
// ★ 两段式封面刷新:
//     切歌瞬间   → **局刷** + 2x2 Bayer 抖动 (快速预览; 局刷只能画 1bit)
//     3s 内没切走 → 按「播放设置 → 封面灰度」的档位整屏重刷:
//                    抖动     2x2/4x4 Bayer 网点 (纯黑白, 最快)
//                    四灰度   硬件 4G 通道, 一次刷新 (~3.5s)
//                    八灰度   时间灰度 3 轮 (~4~6s)
//                    十六灰度 时间灰度 4 轮 (~5~8s)
//   后三档是**真灰度**通路而不是网点, 实现见 greyRender4 / greyRenderTime
//   (八/十六灰度移植自 modules/EPDTest/main.cpp)。
// ============================================================

#define SD_MOUNT_POINT   "/sdcard"
#define MUSIC_LIST_ROWS  5         // 选歌页可见行数
#define MUSIC_ROW_H      20
#define MUSIC_LIST_X     4
#define MUSIC_LIST_Y     22
#define MUSIC_LIST_W     288

#define MUSIC_ITEM_IDX   6         // 主界面「音乐」按钮的索引
#define WORD_ITEM_IDX    5         // 主界面「单词」按钮的索引
#define GALLERY_ITEM_IDX 2         // ★ 主界面「图库」按钮的索引 (图库页的入口)
#define COVER_X          3        // 左边距屏幕边缘 3px
#define COVER_Y          24       // 100x100: 3..102 / 24..123 (顶栏 0..20 之下)

// 播放页顶栏时间: 用 g_timeStr (NTP/RTC 实时值)

// ★★ 曲库分块 (2026-10 按产品要求 64 → 2048 首) ★★
// ------------------------------------------------------------
//   为什么分块: 完整元数据 MusicMeta 约 296B/首, 2048 首要 600KB+ PSRAM;
//   而列表页**只显示文件名+扩展名**, 根本不需要歌手/专辑/时长/封面定位。
//   所以拆成两层:
//     · g_trk[]  = 轻量索引 (name/path/size, ~260B × 2048 ≈ 532KB) —— 常驻,
//                   扫描 / 列表 / 排序 / 随机播放 / 打开文件 全用它;
//     · g_meta[] = 重型元数据 (~296B × 512 ≈ 151KB) —— **只保留当前一块**,
//                   播到哪块加载哪块 (2048 = 4 块 × 512)。
//   ★ 每次只把目标块读进 PSRAM / 写回 SD; 切块时若本块有改动先落盘。
//   ★ 首次进曲库**不解析任何文件头** (列表只要文件名), 彻底告别"进音乐页等几秒"。
//   ★ 单曲元数据在**第一次要显示/播放它**时现解析 (几十 ms), 解析结果进块缓存。
// ============================================================
#define MUSIC_MAX        2048      // 最多收录曲目数 (2026-10: 64 → 2048)
#define MUSIC_BLOCK      512       // ★ 元数据块大小: 每块 512 首 (2048 = 4 块)
#define MUSIC_BLOCKS     (MUSIC_MAX / MUSIC_BLOCK)

// ★★ 曲库扫描状态 (2026-10-28 提前到这里) ★★
//   0=idle 1=running 2=done。扫描在 Core0 后台任务里跑, 期间 g_trkCount 是**逐渐
//   增长的中间态** —— 洗牌逻辑必须知道"现在不能建表", 否则会用一个偏小的 n
//   建出一张残表 (这就是随机列表被"误刷"的一条真实路径)。
static volatile uint8_t g_musicScanState = 0;
static volatile int     g_musicScanN = 0;

// 轻量索引: 列表页 / 切歌 / 随机播放只用这些字段
struct MusicTrack {
  char     name[96];      // 文件名 (含扩展名)
  char     path[160];     // 相对挂载点的路径 (SD_MMC.open 用)
  uint32_t size;          // 字节数
};

// 重型元数据: 只保留当前块 (512 首)
struct MusicMeta {
  uint32_t sizeMB;        // 大小 MB (缓存里存 "166MB" 这样的整数)
  char     title[64];     // 标题 (默认取去掉扩展名的文件名)
  char     artist[96];    // 歌手
  char     album[96];     // 专辑
  char     bits[10];      // "24bit" / "16bit"
  char     rate[10];      // "96kHz" / "44.1kHz"
  uint32_t durationSec;   // 时长 (秒)
  uint32_t coverOff;      // 内嵌封面数据偏移
  uint32_t coverLen;      // 内嵌封面数据长度 (0 = 无封面)
  uint8_t  coverFmt;      // 0 = JPEG, 1 = PNG
  bool     hasCover;
  bool     resolved;      // ★ 本首是否已解析过 (false = 缓存里还没有)
};

// ★ 分块缓存文件: 每块一个文件, 重建只影响该块, 不必重写全部 2048 行
//   第 1 行 = 样式标记 + 本块曲目数:
//       #LiwareMusicCache|v3|11|512|
//   之后每行一首 (字段顺序与原 v2 一致, 追加 sizeMB 前移):
//       文件名|标题|歌手|大小MB|位深|采样率|专辑|时长秒|封面偏移|封面长度|封面格式|
#define MUSIC_CACHE_PATH_FMT  "/Music/FlieCache.b%d.LiwareSystemFile"
#define MUSIC_CACHE_TAG       "#LiwareMusicCache"
#define MUSIC_CACHE_VER       "v6"   // ★ v6: 超长 ARTIST 截断复制 (v5 缓存里那首仍是空歌手) → 重解析
#define MUSIC_CACHE_FIELDS    11

// ★★ 两张表都放 PSRAM (约占 532KB + 151KB)。内部 RAM 要留给蓝牙栈
//    (A2DP 建链时 Bluedroid 要 malloc 一堆 hash_map 条目, 拿不到就直接断言重启)。
static MusicTrack*   g_trk       = nullptr;   // 轻量索引 (MUSIC_MAX 项)
static MusicMeta*    g_meta      = nullptr;   // 元数据块 (MUSIC_BLOCK 项)
static int16_t*      g_randOrder = nullptr;   // 乱序表 (PSRAM, 进音乐页时分配)
static int           g_trkCount  = 0;
static int           g_metaBlock = -1;        // 当前载入的块号 (-1 = 无)
static bool          g_metaDirty = false;     // 本块有改动, 退出/切块时要落盘

static bool musicTrkAlloc() {
  if (g_trk && g_meta) return true;
  const size_t needIdx  = sizeof(MusicTrack) * (size_t)MUSIC_MAX;
  const size_t needMeta = sizeof(MusicMeta)  * (size_t)MUSIC_BLOCK;
  if (!g_trk)  g_trk  = (MusicTrack*)heap_caps_malloc(needIdx,  MALLOC_CAP_SPIRAM);
  if (!g_meta) g_meta = (MusicMeta*) heap_caps_malloc(needMeta, MALLOC_CAP_SPIRAM);
  if (!g_trk || !g_meta) {
    Serial.printf("[曲库] ✗ 表分配失败 (索引需 %u B, 元数据块需 %u B)\n",
                  (unsigned)needIdx, (unsigned)needMeta);
    return false;
  }
  // ★ 乱序表也放 PSRAM (4KB): 失败不致命, 随机播放会降级
  if (!g_randOrder)
    g_randOrder = (int16_t*)heap_caps_malloc(sizeof(int16_t) * (size_t)MUSIC_MAX, MALLOC_CAP_SPIRAM);
  if (!g_randOrder)
    g_randOrder = (int16_t*)malloc(sizeof(int16_t) * (size_t)MUSIC_MAX);
  if (!g_randOrder) Serial.println("[曲库] ⚠ 乱序表分配失败 (随机播放不可用)");
  Serial.printf("[曲库] 表: PSRAM (索引 %u 字节 / %u 首, 元数据块 %u 字节 / %u 首 × %d 块)\n",
                (unsigned)needIdx, (unsigned)MUSIC_MAX,
                (unsigned)needMeta, (unsigned)MUSIC_BLOCK, MUSIC_BLOCKS);
  return true;
}
static int           g_trkSel   = 0;    // 选歌页光标
static int           g_trkTop   = 0;    // 列表滚动起点

static MusicInfo     g_info;            // 当前曲目元数据

// ★★ 当前是否需要显示封面 = 主题是「图片+歌曲信息」**且** 文件确实有内嵌封面。
//    主题为「仅歌曲信息」时: 不画封面 (画方框+音符), 于是**也不需要解码封面**,
//    更**不需要那次 4 灰阶整屏刷新** —— 那是纯粹白刷 3.4s + 费电 + 清屏。
//    (之前这里只判断 g_info.hasCover, 导致「仅歌曲信息」下照样解码又照样刷。)
static inline bool wantCover() {
  return (g_themeMode == THEME_COVER) && g_info.hasCover;
}

// ============================================================
// ★★ 封面解码归属跟踪 (2026-10-13 修复"进入播放页有时候没有封面") ★★
// ------------------------------------------------------------
//   原实现只用一个布尔量 g_coverDirty 来决定"要不要解码封面":
//       · 从选歌页首次进入  → 解码 + g_coverDirty = false
//       · 播放页内切歌      → g_coverDirty = wantCover(), 留到 3s 后灰度刷新前再解
//       · 播放设置页返回    → 只有 (wantCover() && g_coverDirty) 才解码
//   问题出在最后一条: 如果进播放页时主题是「仅歌曲信息」(此时 g_coverDirty 被
//   置成 false、封面根本没解), 用户再进设置页把主题切回「图片+歌曲信息」,
//   返回时条件是 (true && false) = 假 → **不解码**; 而且 psetExit() 紧接着把
//   g_playFullAt 清 0 (认为"刚全刷过"), 3s 后那次灰度刷新也不会来 →
//   屏幕上封面区永远是空白的, 直到用户切一首歌才恢复。
//   现在改成记录"当前封面缓冲属于哪一首"(g_coverForIdx), 谁要画封面谁调用
//   ensureCoverDecoded(), 不再依赖任何调用点自己记得置标志。
// ============================================================
static int g_coverForIdx = -1;      // g_coverGray / g_coverBits 对应的曲目下标 (-1 = 无)

// 确保封面缓冲是"当前这首"的。已就绪则直接返回 true。
//   ★ 这是 coverDecode() 的唯一入口 (统一加 SD 互斥, 避免与音频任务并发读卡)
static bool ensureCoverDecoded() {
  if (!wantCover()) return false;
  if (g_coverForIdx == g_trkSel && g_coverBits) return true;
  if (!g_trk || g_trkSel < 0 || g_trkSel >= g_trkCount) return false;

  // ★ SD 互斥: 主循环读封面时音频任务可能正在读同一张卡
  if (!ac::sdLock(1500)) {
    // ★ 拿不到锁 → 这次什么都别做: **不要**把 g_coverForIdx 标成"已解码",
    //   否则一次锁超时就会让这首曲子再也等不到封面 (下次灰度刷新会重试)。
    Serial.println("[封面] ⚠ SD 访问超时 → 本次跳过封面解码 (稍后重试)");
    return false;
  }
  // ★★ 先试预解码缓存 (/Music/temp/*.LiwareSystemFile, 2026-10-19) ★★
  //   命中 = 直接读 10KB 灰度, 不用再解 JPEG/PNG —— 切歌明显更快。
  //   没命中才真解码, 解出来顺手落盘, 下次(或预解码之后)就不用了。
  bool ok = coverTempLoad(g_trk[g_trkSel].path);
  if (ok) {
    Serial.printf("[封面] ✓ 命中预解码缓存: %s\n", g_trk[g_trkSel].name);
  } else {
    ok = coverDecode(g_trk[g_trkSel].path, g_info);
    if (ok) coverTempSave(g_trk[g_trkSel].path, g_info);
  }
  ac::sdUnlock();

  coverBuildBits(false);            // 解码失败也要刷一版 (白底) —— 保证位图有效不空指针
  g_coverForIdx = g_trkSel;
  return ok;
}

// 屏幕上当前是否残留着 4 灰阶内容 —— 只有这种情况才需要 OTP 强刷白清残影。
// 一直用「仅歌曲信息」的话根本不会产生 4 灰阶, 也就不必白白多刷一次。
static bool g_screenHasGrey = false;
static bool          g_playing  = true; // MID 切换的播放/暂停显示状态
static unsigned long g_playFullAt = 0;  // 计划做封面灰度整屏刷新的时刻 (0=无)
// ★ 切歌时**不立刻起播**: 先记下待播曲目, 等 4 灰阶封面刷新完成后再真正播放
//   (见 musicFullTick → musicStartPending), 免得"声音已经换了、画面还在旧歌"。
static int           g_pendingPlay = -1;   // 待播曲目下标 (-1 = 无)
// ★ 延迟起播时刻 (0 = 立即): 播放页内切歌时, 等"详细信息局刷"完成后再等 1s
//   才真正开始播放, 免得画面还在刷、声音已经换了。
static unsigned long g_pendingPlayAt = 0;
// ★★ 最近一次切歌时刻 (2026-10-27) ★★
//   为什么需要: musicPlayOpen() 一进来就 ac::stopSync() 把上一首真停掉, 而新歌的
//   ac::play() 是**异步**的 —— 从"停掉"到"解码任务 srcOpen 成功"这段时间里
//   ac::isPlaying() 恒为 false。musicEndTick() 若在这段里采样, 就会把"正在换歌"
//   误判成"这一首放完了" → 1 秒后又跳一首 (歌词页每按一次切歌都会中招)。
//   ★ 这里只记时刻, 由 musicEndTick() 在这个窗口内直接否决"已停"的判定。
static unsigned long g_musicSwitchAt = 0;
// ★ 切歌后忽略"已停"判定的窗口: 必须 > 最慢的 srcOpen (FLAC + 大封面约 0.6~1.5s)
//   且 < 最短曲目的时长; 2.5s 两头都够。真播完时 isPlaying() 会一直停到窗口外,
//   所以不会漏掉正常切歌。
#define MUSIC_SWITCH_GRACE_MS 2500UL
// ★ 切歌时**不在按键响应路径上解码封面**: 封面 JPEG 动辄几百 KB, 从 SD 读进来
//   要几百 ms, 按一下等这么久手感很差。只置这个标志, 留到 3s 后那次 4 灰阶
//   刷新之前再解 (那时反正要整屏刷一次, 用户感知不到)。
static bool          g_coverDirty  = false;
static bool          g_sdReady  = false;

// ==================== 状态栏局部刷新 (电池变化时用) ====================
//   只刷状态栏那一条: 覆盖 SB_X..SB_X+SB_W 内的 WiFi/BT 图标 + 电池图标 + 电压文字,
//   各页"顶部栏"(drawCtrlTopBar / drawMusicTopBar) 的电池也在同一区域。
//   ★ 放在这里是因为要判断播放页的封面灰度刷新窗口 (g_playFullAt / g_pendingPlay):
//     那期间整屏灰度刷新会接管面板, 不要插队去抢 SPI 总线。
// 书库页的顶栏与上面几种都不同 (drawBookTopBar), 定义在文件后部 → 这里先声明。
static bool bookCtxActive();
static void drawBookTopBarCurrent();
// 播放页/歌词/蓝牙页顶栏 (定义在后面的音乐区域) —— refreshStatusBar 也要用
static void drawMusicTopBar();

static void refreshStatusBar() {
  // ★ 2026-11-04: Lua 脚本页 (运行中或出错提示中) 整屏都由脚本/提示页负责,
  //   状态栏刷新会把它覆盖掉
  if (g_luaRunning || g_screen == SCR_LUA_RUN) return;
  // ★ 书库/阅读页: 顶栏和正文贴得很近, 只刷顶栏一条会削到正文第一行 →
  //   改成**整屏局刷重画** (约 1.2s, 只在跨分钟/电池变化时发生)。
  if (bookCtxActive()) {
    readRedrawCurrent(false);
    return;
  }
  if (g_screen == SCR_MUSIC_PLAY && (g_playFullAt != 0 || g_pendingPlay >= 0)) return;
  // ★ 图库查看页是**整屏图片**, 不能在上面插一条状态栏 (会切坏画面)
  if (g_screen == SCR_GAL_VIEW) return;

  // ★★ 2026-10-22 修: 带标题的顶栏必须**整条重画** ★★
  //   居中在 x≈73..223 —— 窗口正好从标题中间切开, 刷完标题右半被清空,
  //   屏幕上只剩左半截。现在这些页面按各自的顶栏函数整条重画 (0..296)。
  switch (g_screen) {
    case SCR_SETTINGS:
    case SCR_VOLUME:
    case SCR_MUSIC_LIST:
    case SCR_GAL_LIST:
    case SCR_GAL_SET:
    case SCR_SLEEP_SET:
      display.setPartialWindow(0, 0, 296, 20);
      display.firstPage();
      do { display.fillScreen(C_PAPER()); drawCtrlTopBar(); } while (display.nextPage());
      display.setFullWindow();
      return;

    case SCR_MUSIC_PLAY:
    case SCR_LYRIC:
    case SCR_BT:
    case SCR_BT_PEERS:
      display.setPartialWindow(0, 0, 296, 20);
      display.firstPage();
      do { display.fillScreen(C_PAPER()); drawMusicTopBar(); } while (display.nextPage());
      display.setFullWindow();
      return;

    case SCR_APP:
    case SCR_APP_MOONDROP:
    case SCR_APP_PICK:
      appRedrawCurrent(false);
      return;

    default: break;
  }

  display.setPartialWindow(SB_X, 1, SB_W, 14);   // 高度 19 → 14 (减少 5px)
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();
  } while (display.nextPage());
  display.setFullWindow();
}

// ==================== 顶栏时间刷新 (分钟变化 / NTP 刚同步时用) ====================
//   ★★ 这里**绝不能**用 drawFull(): 那画的是主界面!
//      刷成主界面, 而 g_screen 仍是 SCR_SETTINGS —— 显示与逻辑脱节
//      (屏幕像主界面, 按键却按设置页走, 长按 MID 便误进配网)。
//   时间在各页的位置都不一样, 所以按页面分发:
//     · 主界面: 大号时钟在综合组件里 → 只能整屏重画
//     · 设置页 / 播放页: 时间都在顶栏 → 局刷顶栏那一条
//     · 其它页(音量/歌词/音乐列表/蓝牙/配网): 顶栏用 drawStatusBar(),
//       归 refreshStatusBar() 管, 这里不动
// 局刷"顶栏那一条": 横跨 4..295、高 18 就能同时包住左边的时间和右边的电池
static void drawTopBarStrip(void (*drawFn)()) {
  display.setPartialWindow(4, 0, 292, 18);
  display.firstPage();
  do { display.fillScreen(C_PAPER()); drawFn(); } while (display.nextPage());
  display.setFullWindow();
}

static void refreshTimeDisplay() {
  switch (g_screen) {
    case SCR_MAIN:
      refreshMainTime();          // ★ 局刷日期 + 大号时钟 (不再整屏全刷)
      break;

    // ---- 顶栏 = drawMusicTopBar (图标 + 时间 + 电池) 的页面 ----
    case SCR_MUSIC_PLAY:
      // 播放页: 正在等封面灰度刷新时跳过 (那期间面板归灰度刷新占用)
      if (g_playFullAt == 0 && g_pendingPlay < 0) drawTopBarStrip(drawMusicTopBar);
      break;
    case SCR_LYRIC:
    case SCR_BT:
    case SCR_BT_PEERS:      // ★ 回连设备管理页 (顶栏也是 drawMusicTopBar, 时间要跟着走)
      // ★ 歌词页 / 蓝牙设备页的顶栏也显示时间, 但之前**没有分支** ——
      //   时间会一直停在"进入页面那一刻"永远不动 (实测发现)。
      drawTopBarStrip(drawMusicTopBar);
      break;

    // ---- 书库/阅读页: 顶栏和正文太近, 整屏局刷重画 ----
    case SCR_BOOK_LIST:
    case SCR_BOOK_SET:
    case SCR_BOOK_DEL:
    case SCR_READ_PAGE:
    case SCR_READ_OVERVIEW:
    case SCR_READ_TOC:
    case SCR_READ_JUMP:
    case SCR_READ_JUMPNUM:
    case SCR_READ_BM:
    case SCR_READ_SET:
    case SCR_READ_FONT:
    case SCR_READ_FONTLIB:
      readRedrawCurrent(false);
      break;

    // ---- 应用页 ----
    case SCR_APP:
    case SCR_APP_MOONDROP:
    case SCR_APP_PICK:
      appRedrawCurrent(false);
      break;

    // ---- 顶栏 = drawCtrlTopBar (时间 + 标题 + 电池) 的页面 ----
    case SCR_SETTINGS:
    case SCR_VOLUME:
    case SCR_MUSIC_LIST:
    case SCR_GAL_LIST:        // ★ 图库列表页 (顶栏也有时间)
    case SCR_GAL_SET:         // ★ 图库设置页
    case SCR_SLEEP_SET:       // ★ 休眠设置页 (顶栏 drawCtrlTopBar 带时间)
      // ★ 设置页 / 音量页 / 选歌页同理: 顶栏有时间, 就得跟着分钟一起走
      drawTopBarStrip(drawCtrlTopBar);
      break;

    // ---- 天气页 / 每小时天气页: 顶栏就是状态栏 (时间 + 电池) ----
    case SCR_WEATHER:
    case SCR_WX_HOUR:
      drawTopBarStrip(drawStatusBar);
      break;

    default:
      // 其余页面 (配网 / 单词卡 / 播放设置 / 各提示页) 顶栏里**没有时间**,
      // 它们的电池由 refreshStatusBar() 单独管 —— 这里不动。
      break;
  }
}

// ============================================================
// ★ 配网模式 (SoftAP + DNS 强制门户 + 网页配置)
// ------------------------------------------------------------
//   进入: 主界面在 **WiFi 图标上长按**
//   退出: 长按 MID → 保存后重启
//   屏幕: 左侧 74x74 二维码, 右侧 名称/密码/网址/提示 (照设计图)
//   手机: 连上 AP → 门户自动跳转 192.168.4.1 → 扫描 WiFi → 点选 → 输密码
//         → 提交 → 设备连接并写入 NVS
//
//   ★ 不用 WiFi 的自动重连, 凭证只落 NVS; 实际联网由开机流程负责。
//   ★ AP 期间 GPIO35 不能用: WiFi 开着时 ADC2 被占用, 而 ADC1 的分压读数
//     在射频工作下也会被干扰, 所以配网页里的电压保持进入前的最后一次读数。
// ============================================================

static void setupApServer();

// ★ g_apActive 要放在 wifiLinkUp() 之前: 那个函数用它判断"配网 AP 也算已连接"
static bool          g_apActive   = false;   // 配网模式是否已开启

// WiFi 图标选型: true = 真的连上了 (STA 关联成功 或 处于配网 AP 模式)
//   ★ 不能用"WiFi 开关是否打开"——开关打开不代表连上了, 那就失去图标的意义了。
static bool wifiLinkUp() {
  if (g_apActive) return true;                    // 配网模式: 热点本身就是可用的
  return (WiFi.status() == WL_CONNECTED);
}

// 蓝牙图标选型的数据源 (每轮 loop 同步一次):
//   · 经典蓝牙已连接: 由 BT 页的连接结果设置 (g_btConnected)
//   · 仅 BLE 模式下配对成功: BtCore 里 g_btState==BT_CONNECTED 且本次是 BLE 链路
//     (g_onClassic 为 false 表示这次连的是 BLE 而不是经典蓝牙)
static void updateRadioLinkState() {
  // ★ 共存: BLE 与经典各自有独立状态, 图标也各看各的
  g_blePaired = g_bleConn;
  if (g_clsConn) g_btConnected = true;
  // ★ 经典蓝牙开关被关掉 → "已连接"标志必须跟着落下。
  if (!g_btOn) { g_btConnected = false; g_clsConn = false; }
}

// 配网页要复用音乐页的"按像素宽度截断文本"(定义在后面的音乐区域)
static void musicFitText(const char* src, char* dst, size_t dstSize, int16_t maxW);

static DNSServer     g_apDns;
static WebServer     g_apWeb(AP_WEB_PORT);
static volatile bool g_apScanReq  = false;   // 网页请求扫描 → 主循环执行
static String        g_apScanHtml;           // 扫描结果 HTML 缓存
static String        g_apSsids[24];
static int32_t       g_apRssis[24];
static int           g_apScanCount = 0;

// 最近一次配网动作的人类可读结果 (给操作者看: 手机端提示 + 串口)
static char          g_apMsg[128] = "";
static bool          g_apStaBusy  = false;
static bool          g_apStaOk    = false;
static unsigned long g_apStaAt    = 0;
static String        g_apStaSsid;

// 诊断计数 (串口每 10s 报一次, 用来判断门户链路是否打通)
static uint32_t      g_apPortalHits = 0;   // 收到的门户探测请求数
static uint32_t      g_apDnsTicks   = 0;   // DNS 轮询次数 (反映手机是否在发 DNS)

// ---------------- 配网页面 (设备侧, 照设计图排版) ----------------
//   布局 (296x128):
//     0..20      状态栏 (drawStatusBar: WiFi/BT 图标 + 电池, "配网模式"标题让开或用它的左半)
//     22..40     "配网模式"  标题
//     44..118    左: 二维码 74x74 (x=8)  右: 名称/密码/网址/提示
static void apSetupDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());

    // 标题 (左上)
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(6, 18);
    TidelUI.smartPrint("配网模式");

    // 状态栏右侧: WiFi / 蓝牙图标 + 电池 (与其它页面一致)
    drawStatusBar();

    // 左侧二维码 (整体上移 16px: 44 → 28)
    display.drawBitmap(8, 28, AP_QRCode_StyleA_74, PIC_SZ_74, PIC_SZ_74, C_INK());

    // 右侧文字 (与设计图同样的 5 行; 随二维码一起上移 16px)
    const int16_t tx = 92, tw = 296 - tx - 4;
    static const int16_t by[5] = { 38, 53, 68, 83, 98 };

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(tx, by[0]);
    TidelUI.smartPrint("配网模式已开启");

    char buf[96];
    musicFitText("请用手机扫描右侧二维码联网", buf, sizeof(buf), tw);
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(tx, by[1]);
    TidelUI.smartPrint(buf);

    snprintf(buf, sizeof(buf), "名称 %s", AP_SSID);
    musicFitText(buf, buf, sizeof(buf), tw);
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(tx, by[2]);
    TidelUI.smartPrint(buf);

    snprintf(buf, sizeof(buf), "密码 %s", AP_PASS);
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(tx, by[3]);
    TidelUI.smartPrint(buf);

    musicFitText("选择登录 或 进入 192.168.4.1", buf, sizeof(buf), tw);
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(tx, by[4]);
    TidelUI.smartPrint(buf);

    // 右下角提示 (不占上面的行; 同样上移 16px)
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(tx, 110);
    TidelUI.smartPrint("长按MID退出");
  } while (display.nextPage());
}


// ============================================================
// ★ 2026-11-15: 天气 API 配置 (和风 / 心知, 可共存)
// ------------------------------------------------------------
//   两家的免费版都只开放: 天气实况 / 逐日预报(3 天) / 生活指数 / 城市搜索。
//   和风: 免费版 API Host 必须是 devapi.qweather.com (付费版 api.qweather.com
//         或控制台里的专属 Host), 认证参数 key, location 用 LocationID 或 "经度,纬度"。
//   心知: 固定 api.seniverse.com, 认证参数 key, location 用城市拼音/ID/经纬度;
//         免费版只给国内 370 个地级市 + 实况 + 3 天预报 + 基础 6 项生活指数。
//   两个提供商各有独立"启用"开关 → 可以同时配置、同时请求。
// ============================================================
struct WxCfg {
  uint8_t qqOn, sxOn;          // 启用开关
  uint8_t qqVer, sxVer;        // 0=免费版 1=付费版
  char    qqHost[64];          // 和风 API Host
  char    qqKey[64];           // 和风 API Key
  char    qqLoc[32];           // 和风 Location (LocationID 或 经度,纬度)
  char    sxKey[64];           // 心知 API Key
  char    sxLoc[32];           // 心知 Location (城市拼音/ID/经纬度)
};
static WxCfg g_wx = { 0, 0, 0, 0, "devapi.qweather.com", "", "", "", "" };
static bool  g_wxReady = false;

static void wxCfgLoad() {
  if (!g_prefsReady) return;
  g_wx.qqOn  = g_prefs.getUChar("wxQOn", 0);
  g_wx.sxOn  = g_prefs.getUChar("wxSOn", 0);
  g_wx.qqVer = g_prefs.getUChar("wxQVer", 0);
  g_wx.sxVer = g_prefs.getUChar("wxSVer", 0);
  String s;
  s = g_prefs.getString("wxQHost", "");
  snprintf(g_wx.qqHost, sizeof(g_wx.qqHost), "%s",
           s.length() ? s.c_str() : "devapi.qweather.com");
  s = g_prefs.getString("wxQKey", "");
  snprintf(g_wx.qqKey, sizeof(g_wx.qqKey), "%s", s.c_str());
  s = g_prefs.getString("wxQLoc", "");
  snprintf(g_wx.qqLoc, sizeof(g_wx.qqLoc), "%s", s.c_str());
  s = g_prefs.getString("wxSKey", "");
  snprintf(g_wx.sxKey, sizeof(g_wx.sxKey), "%s", s.c_str());
  s = g_prefs.getString("wxSLoc", "");
  snprintf(g_wx.sxLoc, sizeof(g_wx.sxLoc), "%s", s.c_str());
  g_wxReady = true;
  Serial.printf("[天气] 配置: 和风 %s (ver=%u host=%s key=%s loc=%s) | 心知 %s (ver=%u key=%s loc=%s)\n",
                g_wx.qqOn ? "开" : "关", (unsigned)g_wx.qqVer, g_wx.qqHost,
                g_wx.qqKey[0] ? "已填" : "空", g_wx.qqLoc,
                g_wx.sxOn ? "开" : "关", (unsigned)g_wx.sxVer,
                g_wx.sxKey[0] ? "已填" : "空", g_wx.sxLoc);
}

static void wxCfgSave() {
  if (!g_prefsReady) return;
  g_prefs.putUChar("wxQOn",  g_wx.qqOn);
  g_prefs.putUChar("wxSOn",  g_wx.sxOn);
  g_prefs.putUChar("wxQVer", g_wx.qqVer);
  g_prefs.putUChar("wxSVer", g_wx.sxVer);
  g_prefs.putString("wxQHost", g_wx.qqHost);
  g_prefs.putString("wxQKey",  g_wx.qqKey);
  g_prefs.putString("wxQLoc",  g_wx.qqLoc);
  g_prefs.putString("wxSKey",  g_wx.sxKey);
  g_prefs.putString("wxSLoc",  g_wx.sxLoc);
  Serial.println("[天气] 配置已保存到 NVS");
}

static void wxEsc(const char* s, String& out) {
  for (; s && *s; s++) {
    const char c = *s;
    if      (c == '&')  out += "&amp;";
    else if (c == '<')  out += "&lt;";
    else if (c == '>')  out += "&gt;";
    else if (c == '"')  out += "&quot;";
    else if (c == '\'') out += "&#39;";
    else                out += c;
  }
}

// 两个 WebServer (配网 AP / 空中传输 STA) 共用的表单页
static String wxFormHtml() {
  String h;
  h.reserve(4096);
  h += F("<!DOCTYPE html><html lang=zh><head><meta charset=utf-8>"
         "<meta name=viewport content='width=device-width,initial-scale=1'>"
         "<title>天气请求设置</title><style>"
         "body{font-family:-apple-system,'PingFang SC','Microsoft YaHei',sans-serif;margin:0;padding:16px;background:#eef0f4;color:#222}"
         "h1{font-size:19px;margin:4px 0 14px}"
         ".card{background:#fff;border-radius:14px;padding:14px;margin-bottom:14px;box-shadow:0 2px 8px #0001;border:2px solid #e6e8ee}"
         ".card.on{border-color:#2b6cff}"
         ".hd{display:flex;align-items:center;gap:8px;font-weight:700;font-size:16px}"
         "label.f{display:block;font-size:13px;color:#555;margin:12px 0 5px;font-weight:600}"
         "input[type=text],select{width:100%;box-sizing:border-box;padding:11px;font-size:15px;border:1px solid #ccd;border-radius:10px}"
         "button{width:100%;margin-top:16px;padding:13px;font-size:16px;border:0;border-radius:10px;background:#2b6cff;color:#fff}"
         "button:active{background:#1a54d0}"
         ".muted{color:#6b7280;font-size:12px;margin-top:6px;line-height:1.6}"
         ".back{font-size:13px;color:#2b6cff;text-decoration:none}"
         "</style></head><body><h1>天气请求设置</h1>"
         "<form method=post action='/weather/save'>");

  // ---- 和风天气 ----
  h += F("<div class=card>");
  h += F("<div class=hd><input type=checkbox name=q_on value=1 ");
  if (g_wx.qqOn) h += F("checked");
  h += F("> 和风天气</div>");
  h += F("<div class=muted>免费版 API Host 必须是 <b>devapi.qweather.com</b>；"
         "付费版填 api.qweather.com 或控制台里的专属 Host。</div>");
  // ★ 2026-11-15: 和风没有"免费版/付费版"选项 —— 不显示版本选择
  h += F("<div class=muted style='margin-top:10px'>和风只走开发版接口（实况 / 3天预报 / "
         "城市搜索），无需选择版本。</div>");
  h += F("<label class=f>API Host</label><input type=text name=q_host value='");
  wxEsc(g_wx.qqHost, h);
  h += F("' placeholder='devapi.qweather.com'>");
  h += F("<label class=f>API Key</label><input type=text name=q_key value='");
  wxEsc(g_wx.qqKey, h);
  h += F("' placeholder='在此填入你的 APIKey'>");
  h += F("<label class=f>Location</label><input type=text name=q_loc value='");
  wxEsc(g_wx.qqLoc, h);
  h += F("' placeholder='城市 LocationID 或 经度,纬度'>");
  h += F("</div>");

  // ---- 心知天气 ----
  h += F("<div class=card>");
  h += F("<div class=hd><input type=checkbox name=s_on value=1 ");
  if (g_wx.sxOn) h += F("checked");
  h += F("> 心知天气</div>");
  h += F("<div class=muted>免费版只给国内 370 个地级市：实况 / 3天预报 / 基础生活指数 / 城市搜索。</div>");
  h += F("<label class=f>版本</label><select name=s_ver>");
  h += F("<option value=0"); if (!g_wx.sxVer) h += F(" selected");
  h += F(">免费版（实况 / 3天预报 / 生活指数 / 城市搜索）</option>");
  h += F("<option value=1"); if (g_wx.sxVer) h += F(" selected");
  h += F(">付费版（全部接口）</option></select>");
  h += F("<label class=f>API Key</label><input type=text name=s_key value='");
  wxEsc(g_wx.sxKey, h);
  h += F("' placeholder='在此填入你的 APIKey'>");
  h += F("<label class=f>Location</label><input type=text name=s_loc value='");
  wxEsc(g_wx.sxLoc, h);
  h += F("' placeholder='城市拼音 / ID / 经度,纬度'>");
  h += F("</div>");

  h += F("<button type=submit>保存</button></form>"
         "<div class=muted style='margin-top:14px'>两个提供商可以同时启用；"
         "免费版没有的接口不会去请求。</div></body></html>");
  return h;
}

static void wxHandleSave(WebServer& srv) {
  g_wx.qqOn  = srv.hasArg("q_on") ? 1 : 0;
  g_wx.sxOn  = srv.hasArg("s_on") ? 1 : 0;
  g_wx.qqVer = (uint8_t)constrain(srv.arg("q_ver").toInt(), 0, 1);
  g_wx.sxVer = (uint8_t)constrain(srv.arg("s_ver").toInt(), 0, 1);
  snprintf(g_wx.qqHost, sizeof(g_wx.qqHost), "%s", srv.arg("q_host").c_str());
  snprintf(g_wx.qqKey,  sizeof(g_wx.qqKey),  "%s", srv.arg("q_key").c_str());
  snprintf(g_wx.qqLoc,  sizeof(g_wx.qqLoc),  "%s", srv.arg("q_loc").c_str());
  snprintf(g_wx.sxKey,  sizeof(g_wx.sxKey),  "%s", srv.arg("s_key").c_str());
  snprintf(g_wx.sxLoc,  sizeof(g_wx.sxLoc),  "%s", srv.arg("s_loc").c_str());
  if (!g_wx.qqHost[0])
    snprintf(g_wx.qqHost, sizeof(g_wx.qqHost), "devapi.qweather.com");
  // ★ 2026-11-16: 填了 Key 但没勾"启用" → 自动启用 (否则请求必然失败)
  if (g_wx.qqKey[0] && g_wx.qqLoc[0]) g_wx.qqOn = 1;
  if (g_wx.sxKey[0] && g_wx.sxLoc[0]) g_wx.sxOn = 1;
  wxCfgSave();
  srv.send(200, "text/html; charset=utf-8",
           "<meta charset=utf-8><body style='font-family:sans-serif;padding:20px'>"
           "天气配置已保存。<a href='/weather'>返回设置</a> · <a href='/'>首页</a></body>");
}

// ---------------- 配网网页 (手机侧) ----------------
static const char AP_PAGE_HEAD[] PROGMEM =
  "<!DOCTYPE html><html lang=zh><head><meta charset=utf-8>"
  "<meta name=viewport content='width=device-width,initial-scale=1'>"
  "<title>LiwareElectron Gen1 配网</title><style>"
  "body{font-family:-apple-system,'PingFang SC','Microsoft YaHei',sans-serif;margin:0;padding:16px;background:#eef0f4;color:#222}"
  "h1{font-size:19px;margin:4px 0 10px}.card{background:#fff;border-radius:12px;padding:14px;margin-bottom:12px;box-shadow:0 2px 8px #0001}"
  ".tip{font-size:13px;color:#666;line-height:1.7}"
  ".ap{background:#fff;border-radius:12px;padding:12px;margin-bottom:8px;display:flex;justify-content:space-between;align-items:center;cursor:pointer}"
  ".ap:active{background:#f0f4ff}.nm{font-size:15px;word-break:break-all;padding-right:8px}"
  ".rs{font-size:12px;color:#888;white-space:nowrap}"
  ".pw{display:none;margin-top:8px}.pw.on{display:block}"
  "input[type=password],input[type=text]{width:100%;box-sizing:border-box;padding:11px;font-size:15px;border:1px solid #ccd;border-radius:8px}"
  "button{width:100%;margin-top:8px;padding:12px;font-size:15px;border:0;border-radius:8px;background:#2b6cff;color:#fff}"
  "button:active{background:#1a54d0}.ok{color:#0a0}.bad{color:#c00}.mono{font-family:monospace;font-size:13px}"
  "</style></head><body><h1>LiwareElectron Gen1 配网</h1>";

static const char AP_PAGE_FOOT[] PROGMEM =
  "<div class=card><div class=tip>连上后本设备会保存该 WiFi。<b>保存成功后请在设备上长按 MID 重启</b>, 重启后即按新 WiFi 联网。</div></div>"
  "<script>"
  "function pick(id){var b=document.getElementById('p'+id);"
  "document.querySelectorAll('.pw').forEach(function(e){if(e!==b)e.classList.remove('on')});"
  "if(b)b.classList.add('on');}"
  "function net(){fetch('/status').then(function(r){return r.json()}).then(function(j){"
  "var e=document.getElementById('st');if(!e)return;e.className=j.ok?'ok':'bad';e.textContent=j.msg;"
  "if(j.busy)setTimeout(net,1000);});}"
  "</script></body></html>";

// 扫描中/空列表时显示的提示
static void apBuildScanHtml() {
  String h = FPSTR(AP_PAGE_HEAD);
  if (g_apScanCount <= 0) {
    h += F("<div class=card><div class=tip>未扫描到可用 WiFi。请确认附近有 2.4GHz 网络后"
           "<a href='/scan'>重新扫描</a>。</div></div>");
  } else {
    h += F("<div class=card><div class=tip>选择要连接的 WiFi:</div></div>");
    for (int i = 0; i < g_apScanCount; i++) {
      String sid = g_apSsids[i];
      sid.replace("&", "&amp;"); sid.replace("<", "&lt;"); sid.replace(">", "&gt;");
      sid.replace("\"", "&quot;"); sid.replace("'", "&#39;");
      h += "<div class=ap onclick=\"pick(" + String(i) + ")\"><div class=nm>" + sid +
           "</div><div class=rs>" + String((int)g_apRssis[i]) + "dBm</div></div>";
      h += "<div class=pw id=p" + String(i) + "><form method=POST action=/set>";
      h += "<input type=hidden name=ssid value=\"" + sid + "\">";
      h += F("<input type=password name=pass placeholder='请输入该 WiFi 密码'>");
      h += F("<button type=submit>连接并保存</button></form></div>");
    }
  }
  h += F("<div class=card><div class=tip>当前状态: <span id=st></span></div>"
         "<div class=tip><a href='/scan'>重新扫描</a> · <a href='/'>返回首页</a> · <a href='/weather'>设置天气请求</a></div></div>");
  h += FPSTR(AP_PAGE_FOOT);
  g_apScanHtml = h;
}

// 首页: 只给一个"开始扫描"的入口 (扫描耗时, 交给用户主动触发)
static String apBuildIndexHtml() {
  String h = FPSTR(AP_PAGE_HEAD);
  h += F("<div class=card><div class=tip>点击下面的按钮扫描附近 WiFi, 选择后输入密码即可保存到设备。</div>");
  h += F("<form method=GET action=/scan><button type=submit>扫描附近 WiFi</button></form></div>");
  h += F("<div class=card><div class=tip>设备热点: <b>");
  h += AP_SSID;
  h += F("</b><br>管理地址: <span class=mono>");
  h += AP_WEB_IP;
  h += F("</span></div></div>");
  h += FPSTR(AP_PAGE_FOOT);
  return h;
}

// ---------------- HTTP 处理 ----------------
static void apHandleIndex()  { g_apWeb.send(200, "text/html; charset=utf-8", apBuildIndexHtml()); }
static void apHandleScan()   { g_apScanReq = true;   // 实际扫描放到主循环, 别在回调里阻塞
                               g_apWeb.send(200, "text/html; charset=utf-8",
                                            F("<!DOCTYPE html><html><head><meta charset=utf-8>"
                                              "<meta http-equiv=refresh content='2;url=/list'>"
                                              "</head><body style='font-family:sans-serif;padding:20px'>"
                                              "正在扫描附近 WiFi, 请稍候…</body></html>")); }
static void apHandleList() {
  // 还没扫完 → 给一个会自动重试的等待页, 免得用户看到"没扫到网络"的误判
  if (g_apScanHtml.length() == 0) {
    g_apWeb.send(200, "text/html; charset=utf-8",
                 F("<!DOCTYPE html><html><head><meta charset=utf-8>"
                   "<meta http-equiv=refresh content='3;url=/list'>"
                   "<meta name=viewport content='width=device-width,initial-scale=1'>"
                   "</head><body style='font-family:sans-serif;padding:20px'>"
                   "正在扫描附近 WiFi, 请稍候…<br><br>"
                   "<a href='/list'>立即查看</a></body></html>"));
    return;
  }
  g_apWeb.send(200, "text/html; charset=utf-8", g_apScanHtml);
}

static void apHandleStatus() {
  const bool busy = g_apStaBusy;
  String msg;
  if (busy) msg = "正在连接 " + g_apStaSsid + " …";
  else      msg = String(g_apMsg[0] ? g_apMsg : "等待操作");
  String body = "{\"busy\":";
  body += busy ? "true" : "false";
  body += ",\"ok\":";
  body += g_apStaOk ? "true" : "false";
  body += ",\"msg\":\"";
  for (size_t i = 0; i < msg.length(); i++) {
    const char c = msg[i];
    if (c == '"' || c == '\\') body += '\\';
    body += c;
  }
  body += "\"}";
  g_apWeb.send(200, "application/json; charset=utf-8", body);
}

// ============================================================
// ★★ WiFi 凭证: 文件持久化 + 多组自动匹配连接 (2026-10-14 按需求) ★★
// ------------------------------------------------------------
//   需求: "存一份到 /SystemFiles/WiFi.LiwareSystemFiles, 最多 100 组; 每次扫描
//          WiFi 后匹配机内存储与文件里的 WiFi, 若匹配则尝试连接, 连不上就换
//          下一组, 直到都连不上才放弃自动连接"。
//   文件格式 (纯文本, 一组一行, 方便手改/迁移):
//       #LiwareWiFi|v1|
//       MyHome|mypassword|
//       PhoneHotspot|12345678|
//   ★ 凭证来源 = **文件 ∪ NVS**: 老固件只把唯一一组存在 NVS 的 WIFI_CFG_NS 里,
//     加载时把它也并进来, 所以升级固件不会丢掉已经配好的网络。
//   ★ 匹配顺序 = 扫描结果的顺序 (ESP32 的 scanNetworks 按信号强度降序返回),
//     所以自然就是"先试信号最好的那个已保存网络", 连不上再换下一组。
//   ★ 全过程由状态机在 loop 里推进, **不做同步等待** —— 否则一个连不上的网络
//     会把界面卡住 9 秒, 而最多可能要试 100 组。
// ============================================================
static bool sdEnsure();                  // 定义在本文件后部 (SD 卡按需上电)
// 阅读进度保存链 (定义在读阅读区): 书库退出/休眠/开机恢复都要用 → 这里先声明
static void readWriteProgressFiles(bool updateLastBook);
static void readSaveOnSleep();
static void readRestoreOnBoot();

#define WIFI_DIR         "/SystemFiles"
#define WIFI_FILE        WIFI_DIR "/WiFi.LiwareSystemFiles"
#define WIFI_MAX_SAVED   100             // 最多保存 100 组
#define WIFI_TRY_MS      9000UL          // 单组连接尝试的超时 (ms)
#define WIFI_SCAN_MS     15000UL         // 扫描超时 (ms)
// ★ 2026-11-02: Arduino 异步扫描的内部超时是 max_ms_per_chan*20;
//   这里统一按 400ms/信道发起 (=8s 内部超时), 上面的 15s 是**外层**兜底。

struct WifiCred {
  char ssid[33];                          // WPA2 的 SSID ≤ 32 字节
  char pass[64];                          // WPA2 口令 ≤ 63 字节
};

// ★ 100 × 97 ≈ 9.7KB —— **必须放 PSRAM**: 内部 RAM 已经紧到会顶爆 dram0_0_seg
//   (上一轮 WordData 表就是这么翻车的), 这里直接走 heap_caps。
static WifiCred* g_wifiList = nullptr;
static int       g_wifiN    = 0;

static bool wifiCredEnsure() {
  if (g_wifiList) return true;
  g_wifiList = (WifiCred*)heap_caps_malloc(sizeof(WifiCred) * WIFI_MAX_SAVED,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!g_wifiList)
    g_wifiList = (WifiCred*)heap_caps_malloc(sizeof(WifiCred) * WIFI_MAX_SAVED,
                                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!g_wifiList) Serial.println("[WiFi] ✗ 凭证表分配失败");
  return g_wifiList != nullptr;
}

// 只在内存里加/更新 (加载时用, 不写盘)
static void wifiCredAddMem(const char* ssid, const char* pass) {
  if (!ssid || !ssid[0] || !g_wifiList) return;
  for (int i = 0; i < g_wifiN; i++) {
    if (!strcmp(g_wifiList[i].ssid, ssid)) {        // 已有 → 只更新密码
      snprintf(g_wifiList[i].pass, sizeof(g_wifiList[i].pass), "%s", pass ? pass : "");
      return;
    }
  }
  if (g_wifiN >= WIFI_MAX_SAVED) return;
  snprintf(g_wifiList[g_wifiN].ssid, sizeof(g_wifiList[g_wifiN].ssid), "%s", ssid);
  snprintf(g_wifiList[g_wifiN].pass, sizeof(g_wifiList[g_wifiN].pass), "%s", pass ? pass : "");
  g_wifiN++;
}

static const WifiCred* wifiCredFind(const char* ssid) {
  if (!ssid || !ssid[0] || !g_wifiList) return nullptr;
  for (int i = 0; i < g_wifiN; i++)
    if (!strcmp(g_wifiList[i].ssid, ssid)) return &g_wifiList[i];
  return nullptr;
}

static bool wifiCredSave() {
  if (!wifiCredEnsure() || !sdEnsure()) return false;
  if (!stg::exists(WIFI_DIR)) stg::mkdir(WIFI_DIR);
  File f = stg::open(WIFI_FILE, FILE_WRITE);
  if (!f) { Serial.println("[WiFi] ✗ 凭证写入失败"); return false; }
  f.print("#LiwareWiFi|v1|\n");
  for (int i = 0; i < g_wifiN; i++)
    f.printf("%s|%s|\n", g_wifiList[i].ssid, g_wifiList[i].pass);
  f.close();
  Serial.printf("[WiFi] 已保存 %d 组凭证 → %s\n", g_wifiN, WIFI_FILE);
  return true;
}

// ★ 2026-11-10: NVS 只保留最近连接的 3 组 (最前面的最新), 同时兼容老单组键。
#define WIFI_NVS_SLOTS 3
static void wifiCredNvsSave(const char* ssid, const char* pass) {
  if (!ssid || !ssid[0]) return;
  Preferences wp;
  if (!wp.begin(WIFI_CFG_NS, false)) return;

  char ss[WIFI_NVS_SLOTS][33];
  char pp[WIFI_NVS_SLOTS][64];
  int n = 0;
  for (int i = 0; i < WIFI_NVS_SLOTS; i++) {
    char k[12];
    snprintf(k, sizeof(k), "ssid%d", i);
    const String s = wp.getString(k, "");
    if (!s.length()) continue;
    if (!strcmp(s.c_str(), ssid)) continue;          // 已存在 → 稍后插到最前
    snprintf(ss[n], sizeof(ss[n]), "%s", s.c_str());
    snprintf(k, sizeof(k), "pass%d", i);
    snprintf(pp[n], sizeof(pp[n]), "%s", wp.getString(k, "").c_str());
    n++;
    if (n >= WIFI_NVS_SLOTS - 1) break;
  }
  // 新的放最前, 其余顺延 (最多 3 组)
  const int total = (n < WIFI_NVS_SLOTS - 1) ? n : (WIFI_NVS_SLOTS - 1);
  wp.putString("ssid0", ssid);
  wp.putString("pass0", pass ? pass : "");
  for (int i = 0; i < total; i++) {
    char k[12];
    snprintf(k, sizeof(k), "ssid%d", i + 1);
    wp.putString(k, ss[i]);
    snprintf(k, sizeof(k), "pass%d", i + 1);
    wp.putString(k, pp[i]);
  }
  wp.putBool("valid", true);
  wp.end();
  Serial.printf("[WiFi] NVS 已保存最近 %d 组 (最新: %s)\n", total + 1, ssid);
}

// 配网页提交时调用: 加一组并落盘 (最多 100 组, 满了丢最旧的那组)
static bool wifiCredAdd(const char* ssid, const char* pass) {
  if (!wifiCredEnsure() || !ssid || !ssid[0]) return false;
  for (int i = 0; i < g_wifiN; i++) {
    if (!strcmp(g_wifiList[i].ssid, ssid)) {
      snprintf(g_wifiList[i].pass, sizeof(g_wifiList[i].pass), "%s", pass ? pass : "");
      return wifiCredSave();
    }
  }
  if (g_wifiN >= WIFI_MAX_SAVED) {
    Serial.println("[WiFi] 已达 100 组上限 → 丢弃最旧的一组");
    memmove(&g_wifiList[0], &g_wifiList[1], sizeof(WifiCred) * (WIFI_MAX_SAVED - 1));
    g_wifiN = WIFI_MAX_SAVED - 1;
  }
  wifiCredAddMem(ssid, pass);
  return wifiCredSave();
}

// 从"文件 + NVS"装载凭证表 (每次自动连接前都会跑, 文件被手改过也能生效)
static void wifiCredLoad() {
  if (!wifiCredEnsure()) return;
  g_wifiN = 0;

  // ① 文件 (SD)
  if (sdEnsure()) {
    File f = stg::open(WIFI_FILE, FILE_READ);
    if (f) {
      while (f.available() && g_wifiN < WIFI_MAX_SAVED) {
        String ln = f.readStringUntil('\n');
        ln.trim();
        if (ln.length() < 2 || ln[0] == '#') continue;
        const int p = ln.indexOf('|');
        String s = (p < 0) ? ln : ln.substring(0, p);
        String w = (p < 0) ? String("") : ln.substring(p + 1);
        const int p2 = w.indexOf('|');
        if (p2 >= 0) w = w.substring(0, p2);
        s.trim(); w.trim();
        if (s.length() == 0 || s.length() > 32) continue;
        wifiCredAddMem(s.c_str(), w.c_str());
      }
      f.close();
    }
  }

  // ② NVS 里最近连接的 WIFI_NVS_SLOTS 组 (2026-11-10: 从 1 组扩到 3 组)
  {
    Preferences wp;
    if (wp.begin(WIFI_CFG_NS, true)) {
      for (int i = 0; i < WIFI_NVS_SLOTS; i++) {
        char k[12];
        snprintf(k, sizeof(k), "ssid%d", i);
        const String s = wp.getString(k, "");
        if (!s.length()) continue;
        snprintf(k, sizeof(k), "pass%d", i);
        const String w = wp.getString(k, "");
        wifiCredAddMem(s.c_str(), w.c_str());
      }
      // ★ 兼容老固件的单组键 (ssid/pass)
      const String s0 = wp.getString("ssid", "");
      const String w0 = wp.getString("pass", "");
      const bool   v0 = wp.getBool("valid", false);
      wp.end();
      if (v0 && s0.length()) wifiCredAddMem(s0.c_str(), w0.c_str());
    }
  }

  Serial.printf("[WiFi] 凭证表: %d 组 (文件 + NVS)\n", g_wifiN);
}

// ---------------- 自动连接状态机 (loop 里推进, 不阻塞界面) ----------------
enum WifiAutoState : uint8_t { WA_OFF = 0, WA_SCAN, WA_TRY, WA_DONE };

static WifiAutoState g_waState   = WA_OFF;
static unsigned long g_waAt      = 0;
static int           g_waScanN   = 0;
static int           g_waScanIdx = 0;
static int           g_waRetry   = 0;   // ★ 扫描"没启动起来"时的重试次数 (见 wifiAutoTick)
static bool          g_waHardReset = false;  // ★ 是否已经做过"关射频→重开"的冷重置
static bool          g_waPassiveScan = false; // ★ 本次扫描是否是"被动扫描"(只听 beacon)
static bool          g_waTrying  = false;
static char          g_waSsid[33] = { 0 };

// ============================================================
// ★ 2026-11-02: 扫描完成诊断 —— 直读 IDF 事件里的真实结果
// ------------------------------------------------------------
//   wifi_event_sta_scan_done_t:
//     status = 0          扫描正常结束
//     status != 0         驱动层扫描失败 (射频被占用 / 参数被拒 / 驱动异常)
//     number             驱动实际扫到的 AP 个数
//   两者配合 Arduino 的 scanComplete() 返回值就能定位 "0 个网络" 到底发生在
//   哪一层:
//     · status!=0                 → 驱动/射频层, 与扫描逻辑无关
//     · number>0 但 scanComplete=0 → Arduino 封装层 (_scanDone 里 new 结果
//                                    数组失败 / get_ap_records 失败)
//     · status=0 且 number=0       → 射频确实收不到任何 AP (天线/校准/供电)
// ============================================================
static void wifiScanDiagEvt(void*, esp_event_base_t base, int32_t id, void* data) {
  if (base != WIFI_EVENT || id != WIFI_EVENT_SCAN_DONE) return;
  const wifi_event_sta_scan_done_t* d = (const wifi_event_sta_scan_done_t*)data;
  Serial.printf("[WiFi] SCAN_DONE: status=%u, number=%u\n",
                (unsigned)d->status, (unsigned)d->number);
}

static void wifiAutoBegin() {
  if (!wifiCredEnsure()) return;
  wifiCredLoad();                       // 每次自动连接都重新装载 (文件可能被改过)
  if (g_wifiN <= 0) {
    Serial.println("[WiFi] 没有已保存的网络 (先长按 WiFi 图标配网)");
    g_waState = WA_DONE;
    return;
  }
  Serial.printf("[WiFi] 自动连接: 开始扫描 (已存 %d 组)…\n", g_wifiN);
  g_waScanN = g_waScanIdx = 0;
  g_waTrying = false;
  g_waAt     = millis();
  g_waRetry  = 0;
  g_waHardReset = false;
  g_waPassiveScan = false;
  g_waState  = WA_SCAN;

  WiFi.persistent(false);
  // ★★ 2026-10-15 修复: 这里以前是 WiFi.disconnect(true) ★★
  //   disconnect(true) 的 wifioff=true 会**真的把射频关掉**:
  //     WiFiSTA::disconnect → WiFi.enableSTA(false) → mode(WIFI_MODE_NULL)
  //     → espWiFiStop() → esp_wifi_stop() + esp_wifi_deinit()
  //   紧接着 scanNetworks() 内部第一件事又是 WiFi.enableSTA(true)
  //   → 再来一次 esp_wifi_init(), 而驱动还停在 stopping/deinit 的中间态,
  //   netstack 回调注册失败 → 实测串口:
  //     E wifi_init_default: netstack cb reg failed with 12308
  //     (= ESP_ERR_WIFI_STOP_STATE, esp_wifi.h 注释: "Returned when WiFi is stopping")
  //   → esp_wifi_scan_start 没起来 → scanNetworks 直接返回 WIFI_SCAN_FAILED(-2)
  //   → 状态机看到 ret=-2 → "没扫到网络 → 放弃自动连接"。
  //   现在: 只断开旧链路 (wifioff=false), 射频全程保持开启, 不再有 stop→init 竞态。
  if (!WiFi.mode(WIFI_STA)) {              // 首次会 esp_wifi_init + esp_wifi_start
    Serial.println("[WiFi] ✗ STA 启动失败 (内部 RAM 不足?) → 放弃自动连接");
    g_waState = WA_DONE;
    return;
  }
  // ★ 2026-11-02: 蓝牙 (BTDM) 开着时 WiFi 必须保持 modem sleep, 否则
  //   esp_wifi_start() 内部直接 abort:
  //     "Should enable WiFi modem sleep when both WiFi and Bluetooth are enabled"
  //   ★ 必须在 mode() (esp_wifi_init/start) **之后**设置才生效 —— 对齐 apStart() 的做法 (那里已经踩过这个坑)。
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) WiFi.setSleep(true);

  // ★ 2026-11-02: 挂一次扫描完成诊断 (排查"扫不到任何网络"用, 正常无副作用)
  {
    static bool scanEvtReg = false;
    if (!scanEvtReg) {
      scanEvtReg = (esp_event_handler_register(
                        WIFI_EVENT, WIFI_EVENT_SCAN_DONE, &wifiScanDiagEvt, nullptr) == ESP_OK);
      if (scanEvtReg) Serial.println("[WiFi] 已启用扫描完成诊断");
    }
  }

  // ★★★ 2026-11-02 修复 "WiFi 完全扫不到任何网络" ★★★
  //   WiFi.mode() 只是把 esp_wifi_start() 发下去, PHY 校准/射频起来还需要时间。
  //   紧接着扫描会在射频没就绪时返回 0 个 AP (实测日志: 扫描后 ret=0)。
  delay(200);
  // (国家码保持驱动默认 "01" = 1~11 信道; Arduino 2.0.17 没有暴露设置接口,
  //  而且"完全扫不到"与 12/13 信道无关, 不引入额外头文件依赖。)
  WiFi.disconnect(false, false);           // ★ 去掉旧链路, 但**不关射频**
  WiFi.scanDelete();

  // ★★ 2026-11-02 修复 "WiFi 扫描 ets_timer_setfn → ESP_ERR_NO_MEM → abort" ★★
  //   WiFi 栈启动后内部堆会被吃掉 30~45KB。若只剩几 KB, 扫描时 net80211
  //   创建 ets_timer / 扫描缓冲就会失败, 而 IDF 那边是 ESP_ERROR_CHECK
  //   (直接 abort, 无法在上层捕获)。所以**打扫描之前**再硬校验一次:
  //   不够就放弃本次自动连接, 并把射频回滚到 OFF, 把内存还给系统。
  {
    const uint32_t scanHeap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const uint32_t scanBlk  = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (scanHeap < WIFI_SCAN_MIN_INTERNAL_HEAP || scanBlk < 4096) {
      Serial.printf("[WiFi] ✗ 启动后内部堆仅 %u 字节 (最大连续块 %u, 需 ≥ %u) → 放弃扫描\n",
                    (unsigned)scanHeap, (unsigned)scanBlk,
                    (unsigned)WIFI_SCAN_MIN_INTERNAL_HEAP);
      Serial.println("[WiFi]   可先关闭蓝牙/退出音乐播放, 腾出内部 RAM 后再试");
      g_waState = WA_DONE;
      WiFi.disconnect(false, false);
      WiFi.mode(WIFI_OFF);                 // ★ 把 WiFi 栈还给内部堆
      return;
    }
    Serial.printf("[WiFi] 扫描前内部堆 %u 字节 (最大连续块 %u)\n",
                  (unsigned)scanHeap, (unsigned)scanBlk);
  }

  // ★ max_ms_per_chan=400 → Arduino 内部超时 = 400*20 = 8s;
  //   13 个信道最多 5.2s, 不会像默认 300(=6s 超时) 那样把正常但稍慢的扫描
  //   误判成 WIFI_SCAN_FAILED (那正是"WiFi 完全扫不到"的起点)。
  const int16_t sr = WiFi.scanNetworks(true, true, false, 400);
  Serial.printf("[WiFi] 扫描请求: ret=%d (status=%d, mode=%d)\n",
                (int)sr, (int)WiFi.status(), (int)WiFi.getMode());
  if (sr == WIFI_SCAN_FAILED) {           // true = 异步扫描, 立刻返回
    Serial.println("[WiFi] ✗ 扫描没能启动 (WiFi 驱动未就绪) → 放弃自动连接");
    g_waState = WA_DONE;
    return;
  }
}

// ============================================================
// ★★ 2026-11-03 新增: 真正"关掉 WiFi" ★★
// ------------------------------------------------------------
//     · 它只断链路, **不停自动连接状态机** → 关掉后状态机继续
//       扫描(WA_SCAN)→匹配(WA_TRY)→又连回去 (实测日志: 关掉后
//       "[WiFi] ✓ 已连接: CMCC-GXce");
//     · 它也不调 WiFi.mode(WIFI_OFF) → esp_wifi 栈 + 射频那 ~45KB
//       内部 RAM 一直占着, 界面显示"已关"但内存根本没还。
//   这就是 "手动关了 WiFi, 进蓝牙页却只剩 11596 字节内部堆" 的来源,
//   经典蓝牙栈建好后就余 11KB → A2DP 一连接, Bluedroid 写 hash_map 断言。
//   这里把状态机、扫描、链路、射频栈一次性全停掉。
// ============================================================
static void wifiAutoStop() {
  g_waState       = WA_DONE;     // ★ 关键: 停状态机, 不再扫描/不再自动连接
  g_waTrying      = false;
  g_waRetry       = 0;
  g_waHardReset   = false;
  g_waPassiveScan = false;
  g_waScanN       = 0;
  g_waScanIdx     = 0;

  if (WiFi.getMode() == WIFI_OFF && !g_waAt) {
    // 本来就没开过 WiFi: 只清状态, 不做多余调用
    return;
  }

  WiFi.scanDelete();
  WiFi.disconnect(false, false);
  if (WiFi.getMode() != WIFI_OFF) {
    const uint32_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    WiFi.mode(WIFI_OFF);         // ★ esp_wifi_stop + deinit: 把内部 RAM 还回来
    delay(120);                  // 给 lwIP / 射频任务一点回收时间
    Serial.printf("[WiFi] 已关闭并回收射频栈: 内部堆 %u → %u 字节\n",
                  (unsigned)before, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  }
  Serial.println("[WiFi] 自动连接状态机已停止");
}

static void wifiAutoTick() {
  if (g_waState != WA_SCAN && g_waState != WA_TRY) return;
  // ★ 2026-11-03 兜底: 用户把 Wi-Fi 开关关掉 → 立刻停, 绝不再扫描/连接
  //   (任何漏调 wifiAutoStop() 的路径都在这里被兜住)
  if (!CTRL[CI_WIFI].enabled) { wifiAutoStop(); return; }
  const unsigned long now = millis();

  // ---- 阶段 1: 等扫描结果 ----
  if (g_waState == WA_SCAN) {
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
      if (now - g_waAt > WIFI_SCAN_MS) {
        Serial.println("[WiFi] 扫描超时 → 放弃自动连接");
        g_waState = WA_DONE;
      }
      return;
    }
    if (n == WIFI_SCAN_FAILED) {
      // ★★ 2026-11-02 重写重试策略 ★★
      //   往往还没结束, esp_wifi_scan_start 直接失败 + scanDelete 把 DONE 位清掉,
      //   状态机就再也对不上; 重扫又发生在 PHY 刚重启时 → 0 个 AP。
      //   新策略:
      //     ① 第一次失败: 只等待 + 直接重发扫描 (完全不碰射频);
      //     ② 第二次失败: 做一次"关射频→重开"的冷重置 (带足够延时) 再扫;
      //     ③ 再失败才放弃。
      const bool heapOk =
          heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= WIFI_SCAN_MIN_INTERNAL_HEAP;
      if (heapOk && g_waRetry < 2) {
        g_waRetry++;
        if (g_waRetry == 1) {
          Serial.println("[WiFi] 扫描未在时限内完成 → 直接重发扫描 (不重启射频)");
          delay(300);
          WiFi.scanDelete();
          WiFi.scanNetworks(true, true, false, 400);
        } else {
          Serial.println("[WiFi] 扫描仍未完成 → 冷重置 WiFi 射频后再扫");
          g_waHardReset = true;
          WiFi.disconnect(false, false);
          WiFi.mode(WIFI_OFF);
          delay(250);
          WiFi.mode(WIFI_STA);
          delay(300);
          WiFi.disconnect(false, false);
          WiFi.scanDelete();
          WiFi.scanNetworks(true, true, false, 400);
        }
        g_waAt = now;
        return;
      }
      Serial.printf("[WiFi] 扫描启动失败 (ret=%d) → 放弃自动连接\n", n);
      g_waState = WA_DONE;
      return;
    }
    if (n <= 0) {
      // ★ 2026-11-02: 0 个 AP 很可能只是"扫描发生在 PHY 就绪之前",
      //   冷重置一次射频再给一次机会 (只给一次, 免得无限重扫耗电)。
      //   ★ 第二次用**被动扫描**: 主动扫描要发 probe request, 被动扫描只听 beacon。
      //     主动 0 / 被动有 → 发射链路异常; 两者都 0 → 射频没工作 (天线/校准)。
      //     这条诊断信息能把"软件问题"和"硬件问题"区分开。
      if (!g_waHardReset &&
          heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= WIFI_SCAN_MIN_INTERNAL_HEAP) {
        g_waHardReset  = true;
        g_waPassiveScan = true;
        Serial.printf("[WiFi] 扫到 0 个网络 (ret=%d) → 冷重置射频 + 被动扫描确认一次\n", n);
        WiFi.disconnect(false, false);
        WiFi.mode(WIFI_OFF);
        delay(250);
        WiFi.mode(WIFI_STA);
        delay(300);
        WiFi.disconnect(false, false);
        WiFi.scanDelete();
        WiFi.scanNetworks(true, true, true, 400);   // 第三个参数 = passive
        g_waAt = now;
        return;
      }
      if (g_waPassiveScan) {
        Serial.println("[WiFi] ⚠ 主动扫描和被动扫描都是 0 个 AP → "
                       "接收链路/射频异常 (天线、PHY 校准、供电), 不是扫描逻辑问题");
        g_waPassiveScan = false;
      }
      Serial.printf("[WiFi] 没扫到网络 (ret=%d) → 放弃自动连接\n", n);
      g_waState = WA_DONE;
      return;
    }
    g_waScanN   = n;
    g_waScanIdx = 0;
    g_waState   = WA_TRY;
    g_waAt      = now;
    Serial.printf("[WiFi] 扫到 %d 个网络%s, 按信号强弱匹配已存凭证…\n",
                  n, g_waPassiveScan ? " (被动扫描)" : "");
  }

  // ---- 阶段 2: 逐个尝试 ----
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WiFi] ✓ 已连接: %s\n", WiFi.SSID().c_str());
    g_waState = WA_DONE;
    return;
  }

  if (g_waTrying) {
    if (now - g_waAt < WIFI_TRY_MS) return;         // 还在等这一组
    Serial.printf("[WiFi] ✗ %s 连不上 (超时) → 换下一组\n", g_waSsid);
    g_waTrying = false;
    // ★ 同理不能 disconnect(true): 关射频后马上 WiFi.begin() 会再撞一次
    //   "esp_wifi_init 撞上 stop 中间态" → 后面的 begin 全部无效。
    WiFi.disconnect(false, false);
    delay(30);
  }

  // 找下一个"扫到了 + 有凭证"的网络
  while (g_waScanIdx < g_waScanN) {
    const String    s = WiFi.SSID(g_waScanIdx++);
    const WifiCred* c = wifiCredFind(s.c_str());
    if (!c) continue;
    Serial.printf("[WiFi] 尝试连接 %s …\n", c->ssid);
    snprintf(g_waSsid, sizeof(g_waSsid), "%s", c->ssid);
    WiFi.begin(c->ssid, c->pass);
    g_waTrying = true;
    g_waAt     = now;
    return;
  }

  Serial.println("[WiFi] 所有已保存的网络都连不上 → 放弃自动连接");
  g_waState = WA_DONE;
}

static void apHandleSet() {
  const String ssid = g_apWeb.hasArg("ssid") ? g_apWeb.arg("ssid") : String("");
  const String pass = g_apWeb.hasArg("pass") ? g_apWeb.arg("pass") : String("");
  if (ssid.length() == 0) {
    g_apWeb.send(200, "text/html; charset=utf-8",
                 F("<meta charset=utf-8><body style='font-family:sans-serif;padding:20px'>"
                   "缺少 WiFi 名称。<a href='/scan'>返回</a></body>"));
    return;
  }

  // ---- 凭证写入 NVS (掉电不丢; 下次开机的联网流程读它) ----
  // ★ 2026-11-10: NVS 保存最近 3 组 (最近连接的排最前)
  wifiCredNvsSave(ssid.c_str(), pass.c_str());
  snprintf(g_apMsg, sizeof(g_apMsg), "已保存 WiFi: %s", ssid.c_str());
  Serial.printf("[配网] %s\n", g_apMsg);

  // ★★ 同时存一份到 /SystemFiles/WiFi.LiwareSystemFiles (2026-10-14 按需求) ★★
  //   最多 100 组, 以后自动连接时会拿它和扫描结果匹配、逐个尝试。
  //   NVS 那份继续写着 —— 一是兼容旧流程, 二是万一卡不在也有兜底凭证。
  wifiCredAdd(ssid.c_str(), pass.c_str());

  // ---- 试着连一次, 让网页能立刻反馈结果 (不阻塞: 由主循环轮询状态) ----
  g_apStaSsid = ssid;
  g_apStaOk   = false;
  g_apStaBusy = (ssid.length() > 0);
  g_apStaAt   = millis();
  WiFi.begin(ssid.c_str(), pass.c_str());

  g_apWeb.send(200, "text/html; charset=utf-8",
               F("<!DOCTYPE html><html><head><meta charset=utf-8>"
                 "<meta http-equiv=refresh content='2;url=/statuspage'>"
                 "</head><body style='font-family:sans-serif;padding:20px'>"
                 "已提交, 正在尝试连接…</body></html>"));
}

// 连接结果页 (给不想看 JSON 的浏览器兜底)
static void apHandleStatusPage() {
  String h = FPSTR(AP_PAGE_HEAD);
  h += F("<div class=card><div class=tip>连接状态: <span id=st class=mono></span></div>");
  h += F("<div class=tip>若已成功, 请在<b>设备上长按 MID 重启</b>完成配网。</div>");
  h += F("<form method=GET action='/'>  <button type=submit>返回首页</button></form></div>");
  h += F("<script>net();</script>");
  h += FPSTR(AP_PAGE_FOOT);
  g_apWeb.send(200, "text/html; charset=utf-8", h);
}

// 强制门户: 各系统的"联网探测"端点必须返回**非预期内容**才会弹登录窗。
//   ★ 关键(易错): 不能靠 DNS 劫持"解析失败"来触发 —— 探测要求收到 HTTP 响应,
//     所以 DNS 必须**正常应答**成 192.168.4.1, 再由这里给一个"不对"的 HTTP 响应。
//   · Android : /generate_204 期望 204 空体, 给 200 + HTML → 判为需要登录
//   · iOS/macOS: /hotspot-detect.html 期望含 "Success", 给门户页 → 判为需要登录
//   · Windows : /connecttest.txt 期望 "Microsoft Connect Test" 原文
//   · Firefox : /success.txt 期望 "success"
static void apHandleCaptive() {
  const String p = g_apWeb.uri();
  g_apPortalHits++;
  if ((g_apPortalHits & 0x0F) == 1) {
    Serial.printf("[配网] 门户探测 #%u: %s\n", (unsigned)g_apPortalHits, p.c_str());
  }

  g_apWeb.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  g_apWeb.sendHeader("Pragma", "no-cache");

  if (p.indexOf("generate_204") >= 0 || p.indexOf("gen_204") >= 0) {
    // Android: 必须是 200 + 非空内容, 才会弹"此网络需要登录"
    g_apWeb.send(200, "text/html; charset=utf-8",
                 F("<!DOCTYPE html><html><head><meta charset=utf-8>"
                   "<meta http-equiv=refresh content='0;url=/'>"
                   "</head><body>请点击进入配网页面。</body></html>"));
    return;
  }
  // 其它系统: 一律给门户首页并跳转 (内容与"预期值"不符 → 判定为强制门户)
  g_apWeb.send(200, "text/html; charset=utf-8",
               F("<!DOCTYPE html><html><head><meta charset=utf-8>"
                 "<meta http-equiv=refresh content='0;url=/'>"
                 "<title>需要登录网络</title></head><body>"
                 "<p>此网络需要登录, 正在跳转配网页面…</p>"
                 "<p><a href='/'>如果没有自动跳转, 点这里</a></p></body></html>"));
}

// 用户点"重启"时用; 设备端长按 MID 也可以
static void apHandleReboot() {
  g_apWeb.send(200, "text/html; charset=utf-8",
               F("<meta charset=utf-8><body style='font-family:sans-serif;padding:20px'>"
                 "设备正在重启…</body>"));
  delay(300);
  ESP.restart();
}

static void setupApServer() {
  g_apWeb.on("/",             HTTP_GET,  apHandleScan);    // 落地即开始扫描
  g_apWeb.on("/scan",         HTTP_GET,  apHandleScan);
  g_apWeb.on("/list",         HTTP_GET,  apHandleList);
  g_apWeb.on("/status",       HTTP_GET,  apHandleStatus);
  g_apWeb.on("/statuspage",   HTTP_GET,  apHandleStatusPage);
  g_apWeb.on("/set",          HTTP_POST, apHandleSet);
  g_apWeb.on("/reboot",       HTTP_GET,  apHandleReboot);
  g_apWeb.on("/weather",      HTTP_GET,  []() {
    g_apWeb.send(200, "text/html; charset=utf-8", wxFormHtml());
  });
  g_apWeb.on("/weather/save", HTTP_POST, []() { wxHandleSave(g_apWeb); });
  // 强制门户探测端点 (覆盖 Android / iOS / macOS / Windows / Firefox 常用地址)
  g_apWeb.on("/generate_204",         HTTP_GET, apHandleCaptive);   // Android
  g_apWeb.on("/gen_204",              HTTP_GET, apHandleCaptive);   // Android (旧)
  g_apWeb.on("/hotspot-detect.html",  HTTP_GET, apHandleCaptive);   // iOS / macOS
  g_apWeb.on("/library/test/success.html", HTTP_GET, apHandleCaptive);  // iOS (旧)
  g_apWeb.on("/connecttest.txt",      HTTP_GET, apHandleCaptive);   // Windows 10/11
  g_apWeb.on("/ncsi.txt",             HTTP_GET, apHandleCaptive);   // Windows (旧)
  g_apWeb.on("/redirect",             HTTP_GET, apHandleCaptive);   // Windows
  g_apWeb.on("/success.txt",          HTTP_GET, apHandleCaptive);   // Firefox
  g_apWeb.on("/canonical.html",       HTTP_GET, apHandleCaptive);   // Firefox
  g_apWeb.onNotFound(apHandleCaptive);        // 其它任何地址也拉回配网页
  g_apWeb.begin();
  Serial.println("[配网] 网页服务已启动");
}

// ---------------- 进入 / 退出 / 周期任务 ----------------
// ---------------- 开机自动联网 (用配网时写进 NVS 的凭证) ----------------
//   ★ 异步: WiFi.begin() 立刻返回, 实际连接在后台进行;
//     连上后由 ntpTick() 负责发起 SNTP 对时, 不影响界面启动速度。
static void wifiConnectFromNvs() {
  // ★★ 2026-10-14 改为"扫描 → 匹配 (文件 ∪ NVS) 里的凭证 → 逐个尝试 → 全失败才放弃" ★★
  //   原实现只连 NVS 里那唯一一组, 而且是异步 fire-and-forget: 连不上也没人管,
  //   换个网络就得重新配网。现在整段交给 wifiAutoBegin()/wifiAutoTick() 状态机 ——
  //   函数名保持不变, 所有既有调用点 (开机 / 设置页打开 WiFi / 退出配网) 都不用改。
  if (!wifiEnsureMemory()) {
    Serial.println("[WiFi] 内存不足 → 本次跳过自动连接 (设置页手动开 WiFi 会弹窗确认)");
    return;
  }
  wifiAutoBegin();
}

static void apStart() {
  if (!wifiEnsureMemory()) {   // 配网要开 AP+STA, 同样需要内存
    Serial.println("[配网] 内部堆不足 → 配网未启动 (可先关闭蓝牙腾出内存)");
    return;
  }
  if (g_apActive) return;
  // ★ WiFi 栈会吃掉不少内部 RAM, 而 A2DP 建链时 Bluedroid 还要 malloc 一批
  //   hash_map —— 这里先报一次剩余量, 内存吃紧时能立刻从串口看出来。
  const uint32_t heapBefore = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  const uint32_t maxBlk     = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);

  // ★ AP+STA 共存: 不显式设 mode, softAP() 会自动进入 WIFI_AP_STA,
  //   这样 STA 侧还能扫描 / 尝试连接, 而 AP 一直保持可用 (网页不中断)。
  WiFi.persistent(false);                    // 不让 SDK 自己往 NVS 写 WiFi 配置
  WiFi.mode(WIFI_AP_STA);
  // ★★ 2026-10-24 崩溃修复: 这里**绝不能** WiFi.setSleep(false) ★★
  //   WiFi 与蓝牙同时开启时, ESP32 要求 WiFi modem sleep 必须打开, 否则
  //   esp_wifi_start() 内部直接 abort:
  //     E wifi:Error! Should enable WiFi modem sleep when both WiFi and
  //             Bluetooth are enabled!!!!!!  → abort() → 重启
  //   配网时经典/BLE 往往已在跑 (用户从设置页长按 WiFi 进来), 所以必须保持 sleep 开启。
  WiFi.setSleep(true);

  IPAddress ip, gw, mask;
  ip.fromString(AP_WEB_IP);   gw.fromString(AP_WEB_IP);   mask.fromString("255.255.255.0");
  WiFi.softAPConfig(ip, gw, mask);

  if (!WiFi.softAP(AP_SSID, AP_PASS)) {
    Serial.println("[配网] ✗ softAP 启动失败 (密码需 ≥8 位 / 内存不足)");
    return;
  }

  // 强制门户: 把所有域名的 DNS 解析都指到本机
  //   ★ 必须用 NoError(=0) 正常应答: 探测流程要求"收到 HTTP 响应"才算门户,
  //     若回 NXDOMAIN 手机会直接判定断网, 反而不会弹登录页。
  g_apDns.setErrorReplyCode(DNSReplyCode::NoError);
  g_apDns.start(53, "*", ip);

  // 打开 DHCP 服务器 / DNS 的 IDF 日志, 便于从串口确认探测请求真的进来了
  esp_log_level_set("dhcps", ESP_LOG_INFO);
  esp_log_level_set("dns",   ESP_LOG_INFO);

  setupApServer();

  g_apActive  = true;
  g_apScanReq = true;      // 进配网就先扫一次, 手机一打开页面就有列表可点
  g_apScanHtml = "";
  g_apScanCount = 0;
  snprintf(g_apMsg, sizeof(g_apMsg), "热点已开启, 请连接并打开 %s", AP_WEB_IP);

  Serial.printf("[配网] AP 已开启: %s / %s  →  http://%s/\n",
                AP_SSID, AP_PASS, WiFi.softAPIP().toString().c_str());
  Serial.printf("[配网] 内部堆: %u → %u 字节 (最大连续块 %u)\n",
                (unsigned)heapBefore,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)maxBlk);
}

static void apStop() {
  if (!g_apActive) return;
  g_apActive = false;
  g_apDns.stop();
  g_apWeb.stop();
  WiFi.softAPdisconnect(true);
  Serial.println("[配网] 已退出 AP 模式");
}

// 主循环调用: 处理门户请求 + 扫描请求 + STA 连接结果
static void apTick() {
  if (!g_apActive) return;

  g_apDns.processNextRequest();          // 门户劫持: 把 DNS 应答成 192.168.4.1

  // ★★ 必须**无条件**调用 handleClient():
  //   WebServer::client() 返回的是 _currentClient, 而 _currentClient 只在
  //   handleClient() 内部由 _server.available() 赋值 —— 所以写成
  //   `if (web.client()) web.handleClient();` 会永远为假, 请求一个都处理不了
  //   库自带防空转: _nullDelay 默认为 true, 没有客户端时会 delay(1)。
  g_apWeb.handleClient();

  // ---- 诊断: 每 10 秒报一次 DNS 轮询速率 + 接入客户端数 + 门户探测命中数 ----
  //   手机连上后会不停做连通性探测 (每个探测先发 DNS 查询), 所以:
  //     · DNS 轮询 > 0   → 手机的 DNS 确实指向 192.168.4.1 (DHCP 下发成功)
  //     · 门户探测 > 0   → 探测请求到达了设备, HTTP 那一层也通了
  //   两个都是 0 就说明客户端没连上或 DHCP 没下发 DNS, 要往那边查。
  g_apDnsTicks++;
  static unsigned long tickAt = 0;
  if (millis() - tickAt >= 10000UL) {
    Serial.printf("[配网] DNS 轮询 %u 次/10s | 接入客户端 %u 台 | 门户探测累计 %u 次\n",
                  (unsigned)g_apDnsTicks, (unsigned)WiFi.softAPgetStationNum(),
                  (unsigned)g_apPortalHits);
    g_apDnsTicks = 0;
    tickAt = millis();
  }

  // ---- 网页请求的扫描 (放到主循环, 因为它会阻塞 2~3 秒) ----
  if (g_apScanReq) {
    g_apScanReq = false;
    Serial.println("[配网] 扫描附近 WiFi…");
    const int n = WiFi.scanNetworks(false, true);
    g_apScanCount = 0;
    for (int i = 0; i < n && g_apScanCount < 24; i++) {
      const String s = WiFi.SSID(i);
      if (s.length() == 0) continue;
      g_apSsids[g_apScanCount] = s;
      g_apRssis[g_apScanCount] = WiFi.RSSI(i);
      g_apScanCount++;
    }
    WiFi.scanDelete();
    apBuildScanHtml();
    Serial.printf("[配网] 扫描到 %d 个网络\n", g_apScanCount);
  }

  // ---- STA 连接结果 (非阻塞轮询) ----
  if (g_apStaBusy) {
    if (WiFi.status() == WL_CONNECTED) {
      g_apStaBusy = false;
      g_apStaOk   = true;
      snprintf(g_apMsg, sizeof(g_apMsg), "已连接 %s (IP %s), 请在设备上长按 MID 重启",
               g_apStaSsid.c_str(), WiFi.localIP().toString().c_str());
      Serial.printf("[配网] ✓ %s\n", g_apMsg);
    } else if (millis() - g_apStaAt > AP_STA_TRY_MS) {
      g_apStaBusy = false;
      g_apStaOk   = false;
      snprintf(g_apMsg, sizeof(g_apMsg), "凭证已保存, 但连接 %s 超时 (密码错或信号弱?)",
               g_apStaSsid.c_str());
      Serial.printf("[配网] ✗ %s\n", g_apMsg);
    }
  }
}

// ---------------- SD 挂载 (按需上电) ----------------
// ★ 上电时序很关键 (与 modules/BTAudio 保持一致):
//     先拉低 20ms 让卡复位 → 再拉高上电 → **等足 ~1s** 让卡完成内部初始化。
//   之前只等 50ms, 卡还没准备好就发 send_op_cond, 会返回
//   E (xxxx) sdmmc_init_ocr: send_op_cond (1) returned 0x109 (ESP_ERR_INVALID_CRC)。
//
// ★★ 多轮重试 (2026-10-09 加) —— 应对"同一块板换张卡就 send_op_cond(1) 0x107" ★★
//   · 0x107 = **ESP_ERR_TIMEOUT**: 卡在初始化握手段**一个字节都没回** ——
//     属于接触/供电/上拉/卡本身的问题, 与格式、文件系统、容量都无关。
//   · 降运行频率对这个错**没有用**: 握手固定跑 400kHz (SDMMC_FREQ_PROBING),
//     begin() 的频率参数只决定握手**成功之后**的速率。所以这里重试只加大
//     "断电时间 / 就绪等待", 不靠降速来救。
//   · 每次失败必须先 sdReleaseHost(): 否则第二次 begin() 会在 sdmmc_host_init()
//     上拿到 ESP_ERR_INVALID_STATE, 而 SD_MMCFS::begin() 把它当成 "SD Already
//     mounted" **直接 return true** → 假成功, 之后每次读卡都莫名其妙失败。
//     (modules/BTAudio/main.cpp 那段 4 次重试循环既有这个坑, 也有 RATES 越界)
//   · 失败后进冷却期: 主界面/单词卡会反复调 sdEnsure(), 不能每次都卡好几秒。
// ------------------------------------------------------------
#define SD_RETRY_COOLDOWN_MS  30000UL    // 全部失败后, 多久才允许再试 (ms)

static uint32_t g_sdFailUntil = 0;       // 冷却截止时刻 (0 = 未在冷却)
static unsigned long g_sdLastUse = 0;    // 最后一次用卡的时刻 (空闲断电用)

// 释放 SDMMC host —— 失败重试前的**必要**步骤 (理由见上面 ★★)
static void sdReleaseHost() {
  SD_MMC.end();                                 // 已挂载 → 真正卸载; 未挂载 → 空操作
  if (SD_MMC.cardType() != CARD_NONE) return;    // 真挂着卡就别动 host
  const esp_err_t e = sdmmc_host_deinit();
  if (e != ESP_OK && e != ESP_ERR_INVALID_STATE)
    Serial.printf("[SD] host deinit 异常 0x%x\n", (unsigned)e);
}

// ============================================================
// ★★ SD 卡首次使用: 自动建目录 + 建必备文件 (2026-10-14 按需求) ★★
// ------------------------------------------------------------
//   需求: "当 SD 卡首次插入的时候, 自动扫描并创建全部文件夹 (音乐 / 小说 /
//          图片等) 和必备文件 (哪怕还没用到), 方便用户操作"。
//   做法: 每次 SD **重新挂载**成功时跑一遍 ensureSdLayout():
//     · 缺哪个目录就建哪个 (已存在的一个字节都不碰);
//     · 缺哪个必备文件就写一份**空模板** (已存在的绝不覆盖 —— 用户数据优先),
//       程序下次真正用到时会自己把它填满;
//     · 每个目录放一份 README.liware, 直接告诉用户该往里放什么。
//   ★ 为什么说明文件用 .liware 当扩展名: 各扫描器只认自己的扩展名
//     (音乐 mp3/wav/flac、书 txt/md/csv、图 jpg/jpeg/png/bmp、词库 .liwarewords),
//     README.liware 不会被任何扫描器误收 —— 否则往 /Books 里放一份"说明.txt"
//     就会被阅读器当成一本书列出来。
//   ★ 全部是"存在即跳过", 幂等; 代价只是十几次 stat, 可以忽略。
// ============================================================
struct SdLayoutDir { const char* dir; const char* readme; };

static bool sdMakeDirIfMissing(const char* path) {
  if (stg::exists(path)) return true;
  if (stg::mkdir(path)) { Serial.printf("[SD] 新建目录 %s\n", path); return true; }
  Serial.printf("[SD] ⚠ 建目录失败: %s\n", path);
  return false;
}

// 文件不存在才写; 返回 true = 本次新建了
static bool sdWriteIfMissing(const char* path, const char* body) {
  if (stg::exists(path)) return false;
  File f = stg::open(path, FILE_WRITE);
  if (!f) { Serial.printf("[SD] ⚠ 写文件失败: %s\n", path); return false; }
  f.print(body);
  f.close();
  Serial.printf("[SD] 新建文件 %s\n", path);
  return true;
}

static void ensureSdLayout() {
  static const SdLayoutDir DIRS[] = {
    { "/Music",
      "LiwareElectron 音乐\n"
      "==================\n"
      "放这里: mp3 / wav / flac\n"
      "歌词:   与歌曲同名的 .lrc (可选, 会自动关联)\n"
      "入口:   主界面 -> 光标移到「音乐」-> 按 MID\n"
      "说明:   可以再建子文件夹分类 (会递归扫描)\n" },
    { "/Picture",
      "LiwareElectron 图库\n"
      "==================\n"
      "放这里: jpg / jpeg / png / bmp\n"
      "入口:   主界面 -> 光标移到「图库」-> 按 MID\n"
      "列表:   UP/DN 选图, 长按 UP/DN 翻页, MID 打开\n"
      "查看:   UP/DN 旋转 90 度, MID 重新刷新, 长按 MID 返回\n"
      "设置:   列表页长按 MID -> 设为封面 / 灰度模式\n"
      "锁屏:   设为封面有三种状态: 已设为锁屏 / 非此图片 / 非图片锁屏\n"
      "        设了锁屏图 -> 休眠显示它 (只能一张), 且关闭每分钟定时唤醒\n" },
    { "/Books",
      "LiwareElectron 图书馆\n"
      "==================\n"
      "放这里: txt / md / csv\n"
      "入口:   主界面 -> 「图书馆」-> 按 MID\n"
      "操作:   UP/DN 翻页, 长按 UP/DN 跳章节\n"
      "提示:   文本请用 UTF-8 编码保存, 中文最稳\n" },
    { "/Words",
      "LiwareElectron 单词卡\n"
      "==================\n"
      "放这里: .liwarewords 词库文件\n"
      "入口:   主界面 -> 「单词」-> 按 MID -> 选中词库按 MID 打开\n"
      "说明:   WordData.liwareSystemFiles 是程序自动维护的设置文件,\n"
      "        记录每本词库的排序 / 读到哪 / 当前学习词库, 请勿手动删除\n" },
    { "/wordinfo",
      "LiwareElectron 单词信息\n"
      "==================\n"
      "本目录由程序自动维护 (当前学习词库 / 各词库的掌握状态),\n"
      "请勿手动修改。\n" },
    { "/SystemFiles",
      "LiwareElectron 系统文件\n"
      "==================\n"
      "WiFi.LiwareSystemFiles   已保存的 WiFi 凭证 (最多 100 组)\n"
      "  格式: 一行一组 ->   SSID|密码|\n"
      "  自动连接时会拿它和扫描到的网络匹配, 按信号强弱逐个尝试,\n"
      "  全部连不上才放弃。手改此文件后重新开机即可生效。\n" },
  };

  int made = 0;
  for (unsigned i = 0; i < sizeof(DIRS) / sizeof(DIRS[0]); i++) {
    if (!sdMakeDirIfMissing(DIRS[i].dir)) continue;
    char p[56];
    snprintf(p, sizeof(p), "%s/README.liware", DIRS[i].dir);
    if (sdWriteIfMissing(p, DIRS[i].readme)) made++;
  }

  // ---- 必备文件 (空模板; 已存在就一个字节都不动) ----
  if (sdWriteIfMissing(WC_DATA_FILE, "#LiwareWordData|v1|\nactive|\n")) made++;
  if (sdWriteIfMissing(WIFI_FILE, "#LiwareWiFi|v1|\n")) made++;
  if (sdWriteIfMissing("/Music/LyricSync.LiwareSystemFile", LYR_SYNC_MARKER "\n")) made++;
  // ★ 2026-10: 曲库缓存改为**按块文件** /Music/FlieCache.b0..b3.LiwareSystemFile,
  //   不再创建旧的单文件 FlieCache.LiwareSystemFile (老卡上的旧文件保留不删,
  //   万一回滚旧固件还能用)。块缓存由播放时按需懒生成, 这里不用空模板。

  // ★ 我的书库: 卡根目录的 .txt 自动搬进 /Novels (只搬 txt, md/csv 不动)
  const int movedTxt = bk::bookMigrateRootTxt();
  if (movedTxt) Serial.printf("[SD] 根目录 txt 已迁移到 /Novels: %d 个\n", movedTxt);

  Serial.printf("[SD] 目录/必备文件检查完成 (本次新建 %d 项)\n", made);
}

static bool g_spiffsMode = false;   // ★ 2026-11-05: 当前用机身存储 (无 SD 卡)

static bool sdEnsure() {
  // ★ 2026-11-15: 每次先核对卡检测 —— 拔卡后不能还拿"已挂载"当有卡用。
  if (g_sdReady && !stg::cardPresent()) {
    Serial.println("[SD] CD=低 (卡已拔出) → 卸载 SD, 改用机身存储");
    SD_MMC.end();
    g_sdReady     = false;
    g_spiffsMode  = false;
    g_sdFailUntil = 0;
  }
  if (g_sdReady) return true;
  // ★ 2026-11-05: 卡检测脚为低 = 没插卡 → 不尝试挂载 SD, 直接用机身存储。
  //   这样无卡时每次文件访问不会被 sdEnsure 的 1 秒挂载重试拖住。
  if (!stg::cardPresent()) {
    if (!g_spiffsMode) {
      g_spiffsMode = true;
      Serial.println("[存储] 未插 SD 卡 (CD=低) → 改用机身存储 (SPIFFS)");
    }
    return stg::spiffsReady();
  }
  // 刚失败过 → 冷却期内直接返回 (免得主循环/单词卡反复卡在初始化上)
  if (g_sdFailUntil && (int32_t)(millis() - g_sdFailUntil) < 0) return false;

  struct SdTry { uint16_t offMs; uint16_t waitMs; };
  static const SdTry TRY[] = {
    {  20, 1000 },   // ← 与原来的时序完全一致: 正常卡的行为不变 (不多花时间)
    { 100, 1500 },   // 就绪慢/接触边缘的卡: 断电久一点、等久一点再来一次
  };
  const int N = (int)(sizeof(TRY) / sizeof(TRY[0]));

  for (int i = 0; i < N; i++) {
    pinMode(SD_PWR_PIN, OUTPUT);
    digitalWrite(SD_PWR_PIN, LOW);          // 断电复位
    delay(TRY[i].offMs);
    digitalWrite(SD_PWR_PIN, HIGH);         // 上电
    delay(TRY[i].waitMs / 2);               // (原来是 500ms + vTaskDelay(500))
    vTaskDelay(TRY[i].waitMs / 2);          // 让出 CPU, 让卡的内部初始化跑起来

    pinMode(SD_CD_PIN, INPUT);
    const int cd = digitalRead(SD_CD_PIN);
    if (i == 0) Serial.printf("[SD] CD=%d → %s\n", cd, (cd == HIGH) ? "卡在位" : "未检测到卡");

    bool ok = SD_MMC.begin(SD_MOUNT_POINT, true /*1-bit*/, false, 16000000);
    // ★ 防假成功: begin() 报 true 但根本没挂上卡 (host 状态残留时就会这样)
    if (ok && SD_MMC.cardType() == CARD_NONE) {
      Serial.println("[SD] ⚠ begin() 报成功但 cardType=NONE (host 残留) → 按失败处理");
      ok = false;
    }
    Serial.printf("[SD] 第 %d/%d 轮 (断电%ums/等%ums): %s\n", i + 1, N,
                  (unsigned)TRY[i].offMs, (unsigned)TRY[i].waitMs,
                  ok ? "挂载成功" : "失败");
    if (ok) {
      g_sdReady = true;
      g_spiffsMode = false;
      g_sdFailUntil = 0;
      g_sdLastUse = millis();               // ★ 刚挂载 = 刚用过 (否则会立刻被判空闲)
      // ★ 首次插入 / 重新挂载 → 补齐全部目录与必备文件 (幂等, 存在即跳过)
      ensureSdLayout();
      return true;
    }

    sdReleaseHost();
    delay(50);
  }

  digitalWrite(SD_PWR_PIN, LOW);            // 全失败 → 把卡断电, 免得白耗电
  g_sdFailUntil = millis() + SD_RETRY_COOLDOWN_MS;
  Serial.printf("[SD] ✗ %d 轮都失败 → %lu 秒内不再重试。"
                "查: 卡座接触 / CMD-DAT 上拉10k / 卡座供电\n",
                N, (unsigned long)(SD_RETRY_COOLDOWN_MS / 1000));
  return false;
}

// ============================================================
// ★★ SD 卡空闲断电 (2026-10-14 新增) —— 降低平均功耗 ★★
// ------------------------------------------------------------
//   需求原文: "减少 SD 卡上电时间以减少平均功耗"。
//   旧行为: sdEnsure() 一旦挂载成功, g_sdReady 就永远为 true —— 卡一直带电。
//           SD 卡 + SDMMC 外设长期挂着有持续的静态电流, 对电池设备是纯浪费。
//   新做法: loop 里跑 sdTick(); 只要**当前确实没有 SD 使用者**, 且已经空闲
//           SD_IDLE_OFF_MS, 就 SD_MMC.end() + 断开 SD 电源。
//           之后任何地方再调 sdEnsure() 会自动重新上电挂载 (逻辑一字未改),
//           代价只是那一次多花约 0.6s。
//
//   ★ 安全前提 (已逐点核对):
//     · 所有 SD 访问点都先经 sdEnsure()/sdIsMounted() 保证挂载 —— 曲库扫描、
//       单词卡 (扫描 / 打开 / 存学习状态) 都满足;
//     · 歌词 (.lrc) 与封面解码虽然直接 SD_MMC.open, 但它们**只在音乐上下文**
//       被调用, 而音乐在播或暂停期间我们**不允许**断电 (暂停时预读任务仍在
//       读卡!) —— 见下面的 busy 判定;
//     · 没有任何代码长期持有打开的 File 句柄 (都是读完整块就 close), 所以
//       断电不会让谁的文件句柄凭空失效。
//   ★ "有使用者"的判定: 音频在播或暂停 / 配网进行中。
//     单词卡**不再算使用者**: 它每次动 SD (扫描 / 打开词库 / 存学习状态) 都会先
//     经 sdIsMounted() 钩子按需上电, 所以开着词库也能安全断电 —— 代价只是那次
//     存状态多花约 0.6s (保存本来就不频繁), 换来的是它开着时也一直在省电。
// ============================================================
#define SD_IDLE_OFF_MS  60000UL          // 空闲多久断电 (ms)

// ============================================================
// ★★ RTC 标定 / 修订 周期任务 (2026-10-14) ★★
// ------------------------------------------------------------
//   常态修订 (本函数负责): 自走时长 ≥3h → **只重置锚点, 不写 RTC**。
//     这是纯内存 + 一次 NVS 落盘, 极轻, 所以完全满足"每 ≥3h 且 ≤4h 修订一次"
//     的低功耗要求 (不需要定时器、不需要定时唤醒)。
//   标定窗口的推进/收尾 (需要接 NTP 与弹窗) 在 rtcCalWindowTick() 里, 见文件后部。
// ============================================================
static void rtcCalTick() {
  static unsigned long lastChk = 0;
  if (millis() - lastChk < 5000) return;        // 5 秒查一次足够 (阈值是小时级)
  lastChk = millis();

  if (rc::rcCalActive()) return;                // 标定期间禁止一切 RTC 写入

  if (!rc::rcReviseDue()) return;

  const int64_t raw = rc::rcRtcRaw();
  if (!raw) return;
  if (!rc::rcLooksSane(raw)) {
    Serial.println("[RTC标定] ⚠ RTC 读数不可信 (掉电/复位?) → 重建锚点");
    rc::rcResetAnchors(rc::rcTrueFromRtc(raw), raw);
    return;
  }
  rc::rcRevise(rc::rcTrueFromRtc(raw), raw);
}
static void sdTick() {
  // ★ 2026-11-05: 机身存储 (SPIFFS) 常驻, 不做空闲断电 / 卸载
  if (g_spiffsMode) return;
  if (!g_sdReady) return;

  // ★ 音乐上下文里音频随时要读卡, 绝不允许断电。
  //   ★ 选歌页(曲库)不在 musicCtx 里: 它只在扫描时读卡, **扫描完成后**才允许断电。
  const bool musicCtx = (g_screen == SCR_MUSIC_PLAY || g_screen == SCR_LYRIC ||
                         g_screen == SCR_PLAY_SET ||
                         (g_screen == SCR_VOLUME &&
                          (g_volBack == SCR_PLAY_SET || g_volBack == SCR_MUSIC_PLAY)));
  const bool busy = ac::isPlaying()                        // 含暂停: 预读任务仍在读卡
                 || ac::isPaused()
                 || g_apActive                             // 配网/强制门户期间可能读写卡
                 || (g_screen == SCR_AIR)                  // ★ 2026-11-16: 空中传输 Web 服务在读写卡
                 || musicCtx                               // ★ 音乐上下文: 绝不断电
                 // ★ 2026-11-20: 曲库扫描是 Core0 后台任务, 进选歌页时 g_screen 还不是
                 //   播放页 → musicCtx=false。不看 g_musicScanState 的话, 开机满 60 秒
                 //   就会在扫描**进行中**执行 SD_MMC.end(), 而扫描任务的 File 还开着
                 //   → esp_vfs_fat_unregister_path() 里 _lock_close 断言失败
                 //   (xQueueGetMutexHolder(h)==NULL) → panic 重启。
                 || (g_musicScanState == 1)                // ★ 曲库扫描中: 后台正在读卡
                 || rd::g_building                         // ★ 正在构建阅读索引 (大书几十秒)
                 || rd::g_readBusy;                        // ★ 正在读页/重建窗口
  if (busy) { g_sdLastUse = millis(); return; }

  if (millis() - g_sdLastUse < SD_IDLE_OFF_MS) return;

  Serial.printf("[SD] 空闲 %lu 秒 → 卸载并断电 (省电)\n",
                (unsigned long)(SD_IDLE_OFF_MS / 1000));
  SD_MMC.end();
  digitalWrite(SD_PWR_PIN, LOW);
  g_sdReady = false;
}

// ★ 阅读页专用: 整窗 350 页读完 → **立即**卸载 SD 断电 (不等 60 秒空闲)
static void sdForceOffNow() {
  if (!g_sdReady) return;
  const bool busy = ac::isPlaying() || ac::isPaused() || g_apActive
                 || (g_screen == SCR_AIR)          // ★ 2026-11-16: 空中传输期间不断电
                 || (g_musicScanState == 1)        // ★ 2026-11-20: 曲库扫描中 (同 sdTick)
                 || rd::g_building || rd::g_readBusy;
  if (busy) { g_sdLastUse = millis(); return; }
  Serial.println("[SD] 阅读整窗已读完 → 立即卸载并断电");
  SD_MMC.end();
  digitalWrite(SD_PWR_PIN, LOW);
  g_sdReady = false;
}

// ---------------- 小工具 ----------------
// stg::open() 收的是相对挂载点的路径; File::path() 返回含挂载点的路径, 需剥掉
static String musicStripMount(const char* vfsPath) {
  String p = vfsPath ? String(vfsPath) : String("");
  const String mp = String(SD_MOUNT_POINT);
  if (p == mp) p = "/";
  else if (p.startsWith(mp + "/")) p = p.substring(mp.length());
  if (p.isEmpty()) p = "/";
  return p;
}

static const char* musicFmtOf(const char* name) {
  const char* dot = strrchr(name, '.');
  if (!dot) return nullptr;
  if (!strcasecmp(dot, ".mp3"))  return "MP3";
  if (!strcasecmp(dot, ".wav"))  return "WAV";
  if (!strcasecmp(dot, ".flac")) return "FLAC";
  return nullptr;
}

static void musicFmtTime(uint32_t sec, char* out, size_t n) {
  if (sec == 0) { snprintf(out, n, "--:--"); return; }
  snprintf(out, n, "%u:%02u", (unsigned)(sec / 60), (unsigned)(sec % 60));
}

// 按像素宽度截断文本 (调用前须先设好字体)
static void musicFitText(const char* src, char* dst, size_t dstSize, int16_t maxW) {
  if (!src) src = "";
  snprintf(dst, dstSize, "%s", src);
  if (TidelUI.getStrWidth(dst) <= maxW) return;

  size_t len = strlen(dst);
  while (len > 0) {
    len--;
    while (len > 0 && ((uint8_t)dst[len] & 0xC0) == 0x80) len--;   // 回退到 UTF-8 边界
    dst[len] = 0;
    if (TidelUI.getStrWidth(dst) <= maxW) break;
  }
  const size_t cur = strlen(dst);
  if (cur + 3 < dstSize) strcat(dst, "…");
}

// ---------------- 扫描 ----------------
// 取"基名" = 去掉扩展名 (用于曲库去重: 同一首歌常有 .mp3/.flac 两份)
static void musicBaseName(const char* name, char* out, size_t n) {
  size_t len = strlen(name);
  const char* dot = strrchr(name, '.');
  if (dot && dot != name) len = (size_t)(dot - name);
  if (len >= n) len = n - 1;
  memcpy(out, name, len);
  out[len] = 0;
}

static void musicAdd(const char* relPath, const char* name, uint32_t size) {
  if (g_trkCount >= MUSIC_MAX) return;

  // ★★ 2026-10-21: 曲库去重 (随机播放是按这张表洗牌的) ★★
  //   用户反馈: 随机切 30 来首, 其中五六首是重复的 —— 说明曲库表本身就有重复项。
  //   重复来源: 同一首歌放在不同目录 / 同时存了 .mp3 和 .flac。
  //   所以按**基名**(去扩展名、忽略大小写)判重, 只保留第一次扫到的那份。
  char base[64];
  musicBaseName(name, base, sizeof(base));
  for (int i = 0; i < g_trkCount; i++) {
    char b2[64];
    musicBaseName(g_trk[i].name, b2, sizeof(b2));
    if (strcasecmp(base, b2) == 0) {
      Serial.printf("[曲库] 跳过重复曲目: %s (已有 %s)\n", relPath, g_trk[i].path);
      return;
    }
  }

  MusicTrack& t = g_trk[g_trkCount++];
  snprintf(t.name, sizeof(t.name), "%s", name);
  snprintf(t.path, sizeof(t.path), "%s", relPath);
  t.size = size;
}

static void musicScanDir(const char* dir, int depth) {
  if (g_trkCount >= MUSIC_MAX) return;

  File d = stg::open(dir);
  if (!d || !d.isDirectory()) { if (d) d.close(); return; }

  File f = d.openNextFile();
  while (f && g_trkCount < MUSIC_MAX) {
    const String name = f.name();
    const String rel  = musicStripMount(f.path());

    if (f.isDirectory()) {
      if (depth > 0 && !name.startsWith(".")) musicScanDir(rel.c_str(), depth - 1);
    } else if (!name.startsWith(".") && musicFmtOf(name.c_str())) {
      musicAdd(rel.c_str(), name.c_str(), (uint32_t)f.size());
    }
    f.close();
    f = d.openNextFile();
  }
  d.close();
}

// ============================================================
// ★ 曲库文件缓存
// ------------------------------------------------------------
// 为什么需要: FLAC/WAV 的元数据要去文件头里翻, 切歌时现解析会明显拖慢体验。
//   所以**进入音乐页时一次性把所有曲目解析完**, 落盘成
//       /Music/FlieCache.LiwareSystemFile    (UTF-8 文本)
//   每行格式:  文件名|标题|歌手|大小|位深|采样率|专辑|
//   例:        金鳞甲.flac|金鳞甲|洛天依Official|166MB|24bit|96kHz|
//   之后每次进页面只顺序读这个文本, 并与 SD 扫描结果比对文件名集合:
//   完全对得上就直接用 (毫秒级), 对不上才重新解析并重建缓存。
// ============================================================

// 读一行 (到 '\n' 或 EOF), 丢弃 \r
static bool musicCacheReadLine(File& f, char* out, size_t n) {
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

static void musicBitsStr(uint32_t rate, uint8_t bits, char* out, size_t n) {
  if (bits > 0)      snprintf(out, n, "%ubit", (unsigned)bits);
  else if (rate > 0) snprintf(out, n, "PCM");
  else               snprintf(out, n, "--");
}

static void musicRateStr(uint32_t rate, char* out, size_t n) {
  if (rate == 0) { snprintf(out, n, "--"); return; }
  if (rate % 1000 == 0) snprintf(out, n, "%ukHz", (unsigned)(rate / 1000));
  else                  snprintf(out, n, "%u.%ukHz", (unsigned)(rate / 1000),
                                 (unsigned)((rate % 1000) / 100));
}

// ============================================================
// ★★ 分块元数据: 加载 / 解析 / 写回 (2026-10, 2048 首 = 4 块 × 512) ★★
// ------------------------------------------------------------
//   块缓存文件 /Music/FlieCache.b<块号>.LiwareSystemFile:
//     第 1 行  #LiwareMusicCache|v3|11|<本块曲目数>|
//     之后     每行一首 (文件名|标题|歌手|大小MB|位深|采样率|专辑|时长|封面偏移|封面长度|封面格式|)
//     ★ 没解析过的曲目写成"只有文件名"的空行 —— 加载后 resolved=false,
//       播到它时现解析再补上, 下次进曲库就不必再解析了。
//   校验: 头部样式逐字符比 + 每行文件名与**本次扫描顺序**比对; 对不上就整块作废,
//        宁可少用缓存也不能张冠李戴 (曲目增删会让块内顺序错位)。
// ============================================================
static void musicCachePath(int block, char* out, size_t n) {
  snprintf(out, n, MUSIC_CACHE_PATH_FMT, block);
}

// 把一行按 '|' 拆开 (与旧实现一致: 末尾的 '|' 会多出一个空段)
static void musicSplitFields(char* line, char* p[], int maxFields) {
  int nf = 0;
  p[nf++] = line;
  for (char* q = line; *q && nf < maxFields; q++)
    if (*q == '|') { *q = 0; p[nf++] = q + 1; }
  while (nf < maxFields) p[nf++] = nullptr;
}

// 清空当前块 (全部 resolved = false)
static void musicMetaClear() {
  if (g_meta) memset(g_meta, 0, sizeof(MusicMeta) * (size_t)MUSIC_BLOCK);
}

// 把当前块写回 SD。未解析的曲目写成只有文件名的空行。
static void musicMetaFlush() {
  if (!g_metaDirty || g_metaBlock < 0 || !g_meta || !g_trk) return;
  g_metaDirty = false;

  const int block = g_metaBlock;
  const int base  = block * MUSIC_BLOCK;
  const int n     = min(MUSIC_BLOCK, g_trkCount - base);
  if (n <= 0) return;
  if (!sdEnsure()) return;

  char path[64];
  musicCachePath(block, path, sizeof(path));
  File f = stg::open(path, FILE_WRITE);
  if (!f) {
    Serial.printf("[曲库] ⚠ 块 %d 缓存写入失败 (只影响下次进入速度)\n", block);
    return;
  }
  f.printf("%s|%s|%d|%d|\n", MUSIC_CACHE_TAG, MUSIC_CACHE_VER, MUSIC_CACHE_FIELDS, n);
  int wrote = 0;
  for (int k = 0; k < n; k++) {
    const MusicMeta&  m = g_meta[k];
    const MusicTrack& t = g_trk[base + k];
    if (!m.resolved) { f.printf("%s|||||||||||\n", t.name); continue; }
    f.printf("%s|%s|%s|%uMB|%s|%s|%s|%u|%u|%u|%u|\n",
             t.name, m.title, m.artist, (unsigned)m.sizeMB, m.bits, m.rate, m.album,
             (unsigned)m.durationSec, (unsigned)m.coverOff,
             (unsigned)m.coverLen, (unsigned)m.coverFmt);
    wrote++;
  }
  f.close();
  Serial.printf("[曲库] 块 %d 已写回: 共 %d 首, 其中已解析 %d 首\n", block, n, wrote);
}

// 载入某一块 (切块前先 flush 旧块)。
//   返回 false = 没有可用缓存, 但 g_meta 已清空, 之后按需现解析 (不会用错数据)。
static bool musicMetaLoadBlock(int block) {
  if (!g_meta || !g_trk) return false;
  if (block < 0 || block >= MUSIC_BLOCKS) return false;
  if (g_metaBlock == block) return true;

  musicMetaFlush();
  musicMetaClear();
  g_metaBlock = block;
  g_metaDirty = false;

  const int base = block * MUSIC_BLOCK;
  const int n    = min(MUSIC_BLOCK, g_trkCount - base);
  if (n <= 0) return false;

  // ★ 2026-10-28: 卡可能已被 sdTick 空闲断电 → 读块缓存前先确保挂载
  //   (musicMetaResolve 已经补了一次, 但 musicMetaAt 也可能被别的路径单独调用)
  //   拿不到卡时把 g_metaBlock 复位成 -1: 否则"块已加载"的标记会骗过后续调用,
  //   这一整段会话里就再也不会重试读缓存了。
  if (!sdEnsure()) { g_metaBlock = -1; return false; }

  char path[64];
  musicCachePath(block, path, sizeof(path));
  File f = stg::open(path, FILE_READ);
  if (!f) return false;

  char line[512];
  if (!musicCacheReadLine(f, line, sizeof(line))) { f.close(); return false; }

  char want[80];
  snprintf(want, sizeof(want), "%s|%s|%d|", MUSIC_CACHE_TAG, MUSIC_CACHE_VER, MUSIC_CACHE_FIELDS);
  if (strncmp(line, want, strlen(want)) != 0) { f.close(); return false; }

  int lineIdx = 0, hit = 0;
  while (musicCacheReadLine(f, line, sizeof(line)) && lineIdx < n) {
    char* p[MUSIC_CACHE_FIELDS + 2];
    musicSplitFields(line, p, MUSIC_CACHE_FIELDS + 2);
    if (!p[0] || !p[0][0]) { lineIdx++; continue; }

    int k = -1;
    if (!strcmp(g_trk[base + lineIdx].name, p[0])) k = lineIdx;
    else for (int j = 0; j < n; j++)
      if (!strcmp(g_trk[base + j].name, p[0])) { k = j; break; }
    lineIdx++;
    if (k < 0) continue;

    MusicMeta& m = g_meta[k];
    m.sizeMB = (uint32_t)strtoul(p[3]  ? p[3]  : "0", nullptr, 10);
    snprintf(m.bits,   sizeof(m.bits),   "%s", p[4] ? p[4] : "");
    snprintf(m.rate,   sizeof(m.rate),   "%s", p[5] ? p[5] : "");
    snprintf(m.title,  sizeof(m.title),  "%s", (p[1] && p[1][0]) ? p[1] : g_trk[base + k].name);
    snprintf(m.artist, sizeof(m.artist), "%s", p[2] ? p[2] : "");
    snprintf(m.album,  sizeof(m.album),  "%s", p[6] ? p[6] : "");
    m.durationSec = (uint32_t)strtoul(p[7]  ? p[7]  : "0", nullptr, 10);
    m.coverOff    = (uint32_t)strtoul(p[8]  ? p[8]  : "0", nullptr, 10);
    m.coverLen    = (uint32_t)strtoul(p[9]  ? p[9]  : "0", nullptr, 10);
    m.coverFmt    = (uint8_t) strtoul(p[10] ? p[10] : "0", nullptr, 10);
    m.hasCover    = (m.coverLen > 0);
    m.resolved    = (p[4] && p[4][0]);          // 有 bits 才算解析过
    hit++;
  }
  f.close();
  if (hit) Serial.printf("[曲库] 块 %d 缓存载入: %d/%d 首已解析\n", block, hit, n);
  return hit > 0;
}

// 取某首的元数据 (必要时先加载所在块)。越界时返回一个安全的空对象。
static MusicMeta& musicMetaAt(int idx) {
  static MusicMeta dummy;
  if (!g_meta || idx < 0 || idx >= g_trkCount) return dummy;
  const int block = idx / MUSIC_BLOCK;
  if (g_metaBlock != block) musicMetaLoadBlock(block);
  return g_meta[idx - block * MUSIC_BLOCK];
}

// 确保某首的元数据已解析 (没解析就现解析一次, 结果进块缓存, 退出时落盘)
static void musicMetaResolve(int idx) {
  if (idx < 0 || idx >= g_trkCount) return;
  // ★★ 2026-10-28: 读块缓存 / 读文件头之前先确保卡已挂载 ★★
  //   sdTick() 在**选歌页**允许空闲断电, 而"第一次打开某首"正是从选歌页发起的:
  //   卡没挂时 musicMetaLoadBlock() 与 musicReadMeta() 都会静默失败, 结果是播放页
  //   只有 "-- -- 0s"、没有专辑/歌手/封面, 且**这一轮不会再补解析**。
  //   已挂载时 sdEnsure() 是立即返回, 零开销; 断电状态则在这里重新上电 (~0.6s)。
  if (!sdEnsure()) {
    Serial.printf("[曲库] ⚠ SD 未就绪 → 本次解析取消 (稍后重试): %s\n", g_trk[idx].name);
    return;
  }
  MusicMeta& m = musicMetaAt(idx);
  if (m.resolved) return;

  MusicInfo info;
  const bool metaOk = musicReadMeta(g_trk[idx].path, info);

  m.sizeMB = g_trk[idx].size / (1024u * 1024u);
  musicBitsStr(info.sampleRate, info.bitsPerSample, m.bits, sizeof(m.bits));
  musicRateStr(info.sampleRate, m.rate, sizeof(m.rate));
  snprintf(m.title, sizeof(m.title), "%s", g_trk[idx].name);
  char* dot = strrchr(m.title, '.');              // 标题默认 = 去掉扩展名的文件名
  if (dot) *dot = 0;
  snprintf(m.artist, sizeof(m.artist), "%s", info.artist);
  snprintf(m.album,  sizeof(m.album),  "%s", info.album);
  m.durationSec = info.durationSec;
  m.coverOff    = info.coverOff;
  m.coverLen    = info.coverLen;
  m.coverFmt    = info.coverFmt;
  m.hasCover    = info.hasCover;
  // ★★ 解析失败 (SD 短暂忙 / 文件被占 / 头损坏) 时**不写进缓存**:
  //    表现为"有概率一直是未知歌手", 直到重启。现在失败保持 resolved=false,
  //    下次播到这首会重试; 重试仍失败也只会显示空白, 不会污染块缓存。
  m.resolved  = metaOk;
  if (metaOk) g_metaDirty = true;
  else Serial.printf("[曲库] ⚠ 元数据解析失败, 稍后重试: %s\n", g_trk[idx].name);

  Serial.printf("[曲库] 解析: %s → %s/%s %s %s %lus 封面:%s\n",
                g_trk[idx].name, m.title, m.artist[0] ? m.artist : "-",
                m.bits, m.rate, (unsigned long)m.durationSec,
                m.hasCover ? (m.coverFmt == 0 ? "JPEG" : "PNG") : "无");
}

// ★ 2026-10: 原 musicCacheBuild() 已移除。
//   2048 首就是 1~2 分钟。现在改为**按块增量缓存**:
//     · 列表页不解析任何文件头 (只显示文件名);
//     · 播放某首时才解析它 (musicMetaResolve), 结果进当前块;
//     · 切块/退出音乐模式时 musicMetaFlush() 只写回这一块。

// "96kHz" → 96000; 解析失败返回 0
static uint32_t musicParseRate(const char* s) {
  if (!s || !*s) return 0;
  return (uint32_t)(atof(s) * 1000.0f + 0.5f);
}

// ★★ 填 g_info —— 切歌走这条路。
//    优先用块缓存里的元数据; 第一次播到某首时才解析一次文件头 (几十 ms),
//    之后同块内切歌都只读内存, 不再碰文件头。
static void musicInfoEnsure(int idx) {
  memset(&g_info, 0, sizeof(g_info));
  if (idx < 0 || idx >= g_trkCount) return;
  musicMetaResolve(idx);
  // ★ 第一次解析失败 (SD 忙/文件刚被释放) → 稍等再试一次, 避免"未知歌手"
  if (!musicMetaAt(idx).resolved) {
    delay(30);
    musicMetaResolve(idx);
  }
  const MusicMeta& t = musicMetaAt(idx);
  snprintf(g_info.album,  sizeof(g_info.album),  "%s", t.album);
  snprintf(g_info.artist, sizeof(g_info.artist), "%s", t.artist);
  g_info.durationSec   = t.durationSec;
  g_info.hasCover      = t.hasCover;
  g_info.coverOff      = t.coverOff;
  g_info.coverLen      = t.coverLen;
  g_info.coverFmt      = t.coverFmt;
  g_info.sampleRate    = musicParseRate(t.rate);
  g_info.bitsPerSample = (uint8_t)atoi(t.bits);
}

// ============================================================
// ★★ 随机播放: 隐藏的乱序播放列表 (2026-10-15 按需求) ★★
// ------------------------------------------------------------
//   需求: "每次「打开随机播放模式」或「从主界面进入音乐模式且当前为随机播放模式」
//          的时候随机生成一个乱序列表, 切歌时按乱序列表的顺序播放"。
//   做法:
//     · g_randOrder[0..N-1] = 0..曲目数-1 的一个乱序排列 (Fisher-Yates 洗牌);
//     · g_randPos = **当前曲目**在这张表里的位置 → "下一曲/上一曲" 就是 pos±1;
//     · 正向走过表尾 → 这一轮放完了 → **重新洗牌**再从表头走
//       (经典随机语义: 一轮之内不重复; 新表的第 1 首不会是刚放完的那首);
//     · 反向走过表头 → 绕回表尾 (那一轮还没放完, 不重洗);
//     · 生成时机 (只有这两处, 与需求一一对应):
//         (a) 播放设置页把「切歌设定」切到「随机播放」→ randOrderBuild();
//         (b) 从主界面进入音乐模式**且当前是随机播放** → randOrderBuild();
//       另外曲目数变了 (重扫 SD) 会作废旧表, 下一次切歌自动重建 —— 那是**正确性**
//       需要的兜底, 不是"重新随机"的时机。
//   ★ 非随机模式下这张表不参与任何逻辑: 列表循环/倒序照旧按顺序走。
//   ★ "隐藏" = 界面上一个字都不显示 (选歌页仍按文件名顺序, 手动点哪首放哪首),
//     它只决定**自动 / 按键切歌**的顺序。
// ============================================================
// ★ 乱序表放 PSRAM (2026-10-22: 2048 × int16 = 4KB, 不再占内部 RAM),
//   随曲库表一起在进音乐页时分配、离开音乐上下文时释放 (见 musicMemTick)。
//   (指针定义在曲库表区, 这里只放说明)

static int     g_randN   = 0;            // 表长 (= 生成时的曲目数)
static int     g_randPos = 0;            // 当前曲目在表里的位置

// ★★ 2026-10-28: "跳过最近听过的 K 首"已按需求删除 ★★
//   它把 K 逼到 63 (K = min(64, 曲目数-1)), 于是几乎每一步都要往后跳好几格,
//   顺序反而变得不像随机, 用户要求去掉。现在恢复为"严格按乱序表逐位走"。
//   防重复只能靠**表本身正确** —— 所以保留了下面的运行期表校验 randTableOk()。

// ============================================================
// ★★ 本轮"已播"位图 (2026-10-28, 替代上面删掉的黑名单) ★★
// ------------------------------------------------------------
//   用户反馈: 随机播放"隔几首又出现同一首"。
//   分析结论: 洗牌表本身是 0..N-1 的合法排列 (Fisher-Yates, 天然去重), 游标也
//   只会 +1 —— 让歌重复的不是"数组怎么生成", 而是**表被重建**:
//     · 每次从主界面进音乐模式 (musicScanFinish) 都会重新洗牌, 游标回到表头;
//     · 新表只保证"第 1 首 != 刚播完的那首", 第 2/3/… 首完全可能刚听过;
//     · 64 首的曲库下, 进出一次就几乎必然撞上刚才那几首。
//   这里加一层**与表结构无关**的记录: 本轮哪些曲目已经播过 (位图)。取下一首时
//   沿表环形找**第一个本轮未播**的; 整轮 N 首全部播过才重洗 + 清零。
//   于是: 表被重建 / 游标被复位 / 用户手动点歌, 都不会让本轮已播的歌再出现
//   → "一轮之内每首恰好播一次"成为硬保证。
//   ★ 与上面删掉的黑名单的区别: 黑名单是**固定 64 首的滑动窗口** (小曲库时窗口
//     接近整个曲库, 顺序会失真); 位图是**整轮语义**, 轮末清零, 不改变正常顺序。
//   ★ 内存: 2048 首 / 8 = 256 字节静态数组 (内部 RAM), 不占 PSRAM。
// ============================================================
static uint8_t g_playedBit[MUSIC_MAX / 8];   // 本轮已播位图
static int     g_playedNum  = 0;             // 本轮已播首数 (仅用于日志)
static int     g_playedSize = 0;             // 位图对应的曲目数 (0 = 还没建)

// 开新的一轮: 清零。n = 当前曲目数 (曲目数变了会自动重置)
static void randPlayedReset(int n) {
  memset(g_playedBit, 0, sizeof(g_playedBit));
  g_playedNum  = 0;
  g_playedSize = (n > 0 && n <= MUSIC_MAX) ? n : 0;
}
static inline bool randPlayedHas(int idx) {
  if (idx < 0 || idx >= g_playedSize || idx >= MUSIC_MAX) return false;
  return (g_playedBit[idx >> 3] >> (idx & 7)) & 1u;
}
static inline void randPlayedMark(int idx) {
  if (idx < 0 || idx >= g_playedSize || idx >= MUSIC_MAX) return;
  const uint8_t m = (uint8_t)(1u << (idx & 7));
  if (g_playedBit[idx >> 3] & m) return;      // 已经标记过
  g_playedBit[idx >> 3] |= m;
  g_playedNum++;
}

// 洗牌生成乱序表。current = 当前曲目下标 (没有则传 -1):
//   · 用来把游标定位到当前曲目 (这样"下一曲"接着乱序表往下走);
//   · 新一轮的第 1 首会避开它 (别刚放完又放同一首)。
static void randOrderBuild(int current) {
  const int n = g_trkCount;
  g_randN   = 0;
  g_randPos = 0;
  if (n <= 0 || !g_randOrder) return;

  // ★★ 2026-10-22: 洗牌后做**唯一性校验** (256B 位图) ★★
  //   实测出现过"随机播放序列里同一首出现两次"; Fisher-Yates 本身无重复,
  //   但一旦表被意外写坏 (PSRAM 越界/并发), 重复就会持续一整轮。
  //   这里校验失败立即重洗 (最多 3 次), 保证一张表内 0..n-1 各出现一次。
  uint8_t seen[MUSIC_MAX / 8];
  for (int attempt = 0; attempt < 3; attempt++) {
    for (int i = 0; i < n; i++) g_randOrder[i] = (int16_t)i;
    for (int i = n - 1; i > 0; i--) {                   // Fisher-Yates (无偏)
      const int j = (int)(esp_random() % (uint32_t)(i + 1));
      const int16_t t = g_randOrder[i]; g_randOrder[i] = g_randOrder[j]; g_randOrder[j] = t;
    }
    if (n > 1 && current >= 0 && current < n && g_randOrder[0] == current) {
      const int j = 1 + (int)(esp_random() % (uint32_t)(n - 1));
      const int16_t t = g_randOrder[0]; g_randOrder[0] = g_randOrder[j]; g_randOrder[j] = t;
    }
    // 校验: 每个下标恰好出现一次
    memset(seen, 0, sizeof(seen));
    bool dup = false;
    for (int i = 0; i < n; i++) {
      const int v = g_randOrder[i];
      if (v < 0 || v >= n) { dup = true; break; }
      const uint8_t m = (uint8_t)(1u << (v & 7));
      if (seen[v >> 3] & m) { dup = true; break; }
      seen[v >> 3] |= m;
    }
    if (!dup) break;
    Serial.println("[音乐] ⚠ 乱序表出现重复 → 重新洗牌");
  }

  g_randN = n;
  if (current >= 0 && current < n)
    for (int i = 0; i < n; i++) if (g_randOrder[i] == current) { g_randPos = i; break; }

  if (current >= 0 && current < n)
    Serial.printf("[音乐] 随机播放: 乱序表已生成 (%d 首), 当前曲目在第 %d 位 → 下一首=%s\n",
                  n, g_randPos + 1, g_trk[g_randOrder[(g_randPos + 1) % n]].name);
  else
    Serial.printf("[音乐] 随机播放: 乱序表已生成 (%d 首), 本轮从第 1 位开始 → 首曲=%s\n",
                  n, g_trk[g_randOrder[0]].name);
}

// ============================================================
// ★ 乱序表运行期校验 (2026-10-27 新增)
// ------------------------------------------------------------
//   建表时那次唯一性校验只能保证"刚洗完"是对的; 表躺在 PSRAM 里, 一旦被别处越界
//   写坏(音频预读/歌词/阅读的缓冲都在同一片 PSRAM), 只有**运行期**才查得出来。
//   而表里一旦出现重复下标: 一首歌会在一轮内被放两次, 同时另一首永远放不到 ——
//   正是"同一首隔几首又出现"。这个函数 O(n) (205 首约 1µs), 每步调用一次。
// ============================================================
static bool randTableOk() {
  if (!g_randOrder || g_randN <= 0 || g_randN > MUSIC_MAX) return false;
  static uint8_t seen[MUSIC_MAX / 8];
  memset(seen, 0, sizeof(seen));
  for (int i = 0; i < g_randN; i++) {
    const int v = g_randOrder[i];
    if (v < 0 || v >= g_randN) return false;             // 越界
    const uint8_t m = (uint8_t)(1u << (v & 7));
    if (seen[v >> 3] & m) return false;                  // 重复
    seen[v >> 3] |= m;
  }
  return true;
}

// 乱序表里的"下一首/上一首" (dir = +1 / -1)。返回曲目下标; 表不可用时返回 -1。
//   ★ 2026-10-27: 加了运行期表校验 (randTableOk) 与每步 trace 日志。
//   ★ 2026-10-28: 改为"沿表环形找本轮未播的" —— 一轮 N 首各播一次, 硬保证不重复。
static int randStepIdx(int dir) {
  const int n = g_trkCount;
  if (n <= 0) return -1;
  if (!g_randOrder) return -1;          // 乱序表分配失败 → 随机播放降级为不切歌
  // ★★ 2026-10-28: 曲库正在后台重扫时 g_trkCount 是**中间态**(逐渐变大),
  //   此刻绝不能建表 —— 否则会用偏小的 n 洗出一张残表, 扫描完又得重建,
  //   表现就是"随机列表被莫名其妙重置"。扫描中直接不切歌。
  if (g_musicScanState == 1) {
    Serial.println("[随机] 曲库重扫中 → 本次不切歌 (避免用中间态的曲目数建表)");
    return -1;
  }
  if (n == 1) { g_randN = 1; g_randOrder[0] = 0; g_randPos = 0; randPlayedReset(1); randPlayedMark(0); return 0; }

  if (g_randN != n) randOrderBuild(g_trkSel);           // 表没建 / 曲目数变了 → 重建
  // ★ 表被写坏 (重复/越界) → 立刻重建, 并在串口喊一声 (这条能证明"表损坏"这条猜想)
  if (!randTableOk()) {
    Serial.printf("[随机] ⚠ 乱序表损坏 (重复/越界下标) → 重建 (表长 %d, 曲目数 %d)\n",
                  g_randN, n);
    randOrderBuild(g_trkSel);
  }
  // 曲目数变了 (重扫 SD) → 位图尺寸不符, 直接开新的一轮
  if (g_playedSize != n) randPlayedReset(n);

  int idx = -1;
  // ★★ 2026-11-09 按需求 (A): **不再跳过本轮已播过的歌** ★★
  //   旧逻辑是"沿表环形找本轮还没播的第一首", 一轮内每首只出一次;
  //   现在改为沿乱序表直接走下一首 (允许重复到已播过的), 只有**一整轮走完**
  //   才重新洗牌。想改回"一轮不重复"的话, 把这里换回按 randPlayedHas 跳过即可。
  if (dir > 0) {
    g_randPos++;
    if (g_randPos >= g_randN) {
      Serial.printf("[随机] 一轮 %d 首走完 → 重新洗牌\n", n);
      randOrderBuild(g_trkSel);
      randPlayedReset(n);
      g_randPos = 0;
    }
    idx = g_randOrder[g_randPos];
  } else {
    // ---- 上一曲: 沿表回退一格 ----
    g_randPos--;
    if (g_randPos < 0) {
      randOrderBuild(g_trkSel);
      randPlayedReset(n);
      g_randPos = g_randN - 1;
    }
    idx = g_randOrder[g_randPos];
  }
  randPlayedMark(idx);

  // 诊断: 每步一行 (复现"重复"时把这段日志发出来就能定位是哪种情形)
  const int nxt = g_randOrder[(g_randPos + 1) % g_randN];
  Serial.printf("[随机] %s pos=%d/%d idx=%d「%s」 下一首=%d「%s」 本轮 %d/%d\n",
                dir > 0 ? "下一曲" : "上一曲", g_randPos, g_randN, idx,
                (g_trk && idx >= 0 && idx < g_trkCount) ? g_trk[idx].name : "?",
                nxt,
                (g_trk && nxt >= 0 && nxt < g_trkCount) ? g_trk[nxt].name : "?",
                g_playedNum, g_playedSize);
  return idx;
}

// 让游标跟上"当前曲目" (手动从选歌页点歌时同步), 免得下一次切歌跳回旧位置。
//   ★ 只在随机模式下做 —— 其它模式这张表根本不参与, 白洗一次还会多打一行日志。
static void randSyncTo(int idx) {
  if (!g_randOrder) return;
  if (g_cutMode != CUT_SHUFFLE) return;
  if (g_trkCount <= 0) return;
  if (g_musicScanState == 1) return;     // ★ 扫描中 (g_trkCount 中间态) → 不定位不建表
  if (g_playedSize != g_trkCount) randPlayedReset(g_trkCount);   // 位图跟曲库对齐
  if (g_randN != g_trkCount) {
    randOrderBuild(idx);
    randPlayedMark(idx);                   // 手动点播的这首也算"本轮听过"
    return;
  }
  // ★ 2026-10-22: 当前曲目已经在表里的正确位置 → **不动**
  //   自动切歌后 musicPlayOpen 会调这里, 原来的写法总是重新线性查找并覆盖游标;
  //   一旦表里有重复项或查找命中靠前的位置, 随机序列就会反复播同一批歌。
  if (g_randPos >= 0 && g_randPos < g_randN && g_randOrder[g_randPos] == idx) {
    randPlayedMark(idx);
    return;
  }
  for (int i = 0; i < g_randN; i++)
    if (g_randOrder[i] == idx) { g_randPos = i; randPlayedMark(idx); return; }
  // ★ 表里找不到 (不该发生) 时**不重建整张表** —— 重建等于开新的一轮,
  //   会让"刚播过的歌"再次出现。只把游标复位, 下一首从头开始。
  Serial.printf("[音乐] ⚠ 乱序表里找不到曲目 %d, 游标复位\n", idx);
  g_randPos = -1;
  randPlayedMark(idx);
}

static int musicCmpByName(const void* a, const void* b) {
  return strcasecmp(((const MusicTrack*)a)->name, ((const MusicTrack*)b)->name);
}

static int musicScan() {
  g_trkCount = 0;
  g_trkSel   = 0;
  g_trkTop   = 0;

  // ★ 扫描/解析都要读 SD → 先确认没有别的任务在读卡 (SD_MMC 非线程安全)
  ac::stopSync();

  if (!musicTrkAlloc()) { Serial.println("[曲库] ✗ 曲库表分配失败"); return 0; }
  if (!sdEnsure()) return 0;

  musicScanDir("/Music", 3);          // 支持 /Music/歌手/专辑/xxx.flac 这类层级
  if (!g_trkCount) musicScanDir("/music", 3);
  if (!g_trkCount) musicScanDir("/Songs", 3);
  // ★ 2026-10-24: 新布局 —— 音乐文件直接放 SD 卡根目录 (歌词在 /lyrics)。
  //   根目录**总是**扫一遍 (不再只在前面几个目录都为空时才兜底)。
  musicScanDir("/", 0);

  // 按文件名排序 (2026-10: 2048 首的冒泡 O(n²) 要几秒, 改 qsort)
  qsort(g_trk, (size_t)g_trkCount, sizeof(MusicTrack), musicCmpByName);

  // ★ 2026-10: 扫描阶段**不解析任何元数据** (列表页只需要文件名)。
  //   元数据在播到某首时按块懒加载 / 现解析, 见 musicMetaLoadBlock / musicMetaResolve。
  g_metaBlock = -1;
  g_metaDirty = false;
  if (g_meta) memset(g_meta, 0, sizeof(MusicMeta) * (size_t)MUSIC_BLOCK);

  if (g_trkCount) {
    Serial.printf("[曲库] 扫描完成: %d 首 (元数据按块懒加载, 每块 %d 首, 共 %d 块)\n",
                  g_trkCount, MUSIC_BLOCK, MUSIC_BLOCKS);
  }
  return g_trkCount;
}

// ---------------- 选歌页绘制 ----------------
void drawMusicRow(int row, int idx) {
  const int16_t  y   = MUSIC_LIST_Y + row * MUSIC_ROW_H;
  const bool     sel = (idx == g_trkSel);
  const uint16_t fg  = sel ? C_PAPER() : C_INK();
  const uint16_t bg  = sel ? C_INK()   : C_PAPER();

  display.fillRect(MUSIC_LIST_X, y, MUSIC_LIST_W, MUSIC_ROW_H, bg);
  if (sel) display.drawRect(MUSIC_LIST_X, y, MUSIC_LIST_W, MUSIC_ROW_H, C_INK());

  display.drawBitmap(MUSIC_LIST_X + 3, y + 4, MusicNote_StyleA_12, 12, 12, fg);

  // 文件名 (含扩展名)
  styleText(FONT_CN, fg, bg);
  char buf[48];
  musicFitText(g_trk[idx].name, buf, sizeof(buf), MUSIC_LIST_W - 19 - 44);
  u8g2Fonts.setCursor(MUSIC_LIST_X + 19, y + 14);
  TidelUI.smartPrint(buf);

  // 右侧格式
  const char* fmt = musicFmtOf(g_trk[idx].name);
  if (fmt) {
    styleText(FONT_CN, fg, bg);
    const int16_t fw = TidelUI.getStrWidth(fmt);
    u8g2Fonts.setCursor(MUSIC_LIST_X + MUSIC_LIST_W - 6 - fw, y + 14);
    TidelUI.smartPrint(fmt);
  }
}

void drawMusicListFull() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawCtrlTopBar();

    if (g_trkCount == 0) {
      styleText(FONT_CN, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(20, 56);
      TidelUI.smartPrint("SD 卡未找到音乐文件");
      u8g2Fonts.setCursor(20, 78);
      TidelUI.smartPrint("请放入 mp3 / wav / flac");
    } else {
      for (int i = 0; i < MUSIC_LIST_ROWS; i++) {
        const int idx = g_trkTop + i;
        if (idx >= g_trkCount) break;
        drawMusicRow(i, idx);
      }
      // ★ 右侧 1px 分页滚动条 (超过一屏才画)
      drawPageScrollbar(MUSIC_LIST_Y, (int16_t)(MUSIC_LIST_ROWS * MUSIC_ROW_H),
                        g_trkTop, g_trkCount, MUSIC_LIST_ROWS);
    }
  } while (display.nextPage());
}

// ★★ 2026-10-21 按需求: 选歌页「5 页内局刷, 每翻 5 页全刷一次」★★
//   计数按**翻页次数**累加 (类似路程, 不看去向): 上翻一次 + 下翻一次 = 2 页。
//   第 1~4 页滚动走局刷 (整页列表 + 滚动条), 第 5 页滚完做一次全刷清残影。
static int g_musicPgCount = 0;

// 局刷整页列表 (含右侧滚动条), 顶栏不动
static void musicListDrawPage() {
  display.setPartialWindow(MUSIC_LIST_X, MUSIC_LIST_Y,
                           (int16_t)(296 - MUSIC_LIST_X),
                           (int16_t)(MUSIC_LIST_ROWS * MUSIC_ROW_H));
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = 0; i < MUSIC_LIST_ROWS; i++) {
      const int idx = g_trkTop + i;
      if (idx >= g_trkCount) break;
      drawMusicRow(i, idx);
    }
    drawPageScrollbar(MUSIC_LIST_Y, (int16_t)(MUSIC_LIST_ROWS * MUSIC_ROW_H),
                      g_trkTop, g_trkCount, MUSIC_LIST_ROWS);
  } while (display.nextPage());
  display.setFullWindow();
}

void musicListSetSel(int sel, bool animate) {
  if (g_trkCount <= 0) return;
  if (sel < 0) sel = g_trkCount - 1;
  if (sel >= g_trkCount) sel = 0;

  const int oldSel = g_trkSel;
  const int oldTop = g_trkTop;
  g_trkSel = sel;

  // 页对齐: 光标落在第几页就把那一页整页显示出来
  int top = (g_trkSel / MUSIC_LIST_ROWS) * MUSIC_LIST_ROWS;
  // 末页不足一整屏时顶部对齐到末尾 —— 保证列表始终填满, 不留空行
  const int maxTop = (g_trkCount > MUSIC_LIST_ROWS) ? (g_trkCount - MUSIC_LIST_ROWS) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  g_trkTop = top;

  if (!animate) { drawMusicListFull(); return; }

  // ★ 滚动了一屏 → 按"翻页次数"计数: 1~4 页局刷, 第 5 页全刷 (清残影)
  if (oldTop != g_trkTop) {
    g_musicPgCount++;
    if (g_musicPgCount >= 5) {
      g_musicPgCount = 0;
      drawMusicListFull();
    } else {
      musicListDrawPage();
    }
    return;
  }
  if (oldSel == g_trkSel) return;

  const int r1 = oldSel - g_trkTop;
  const int r2 = g_trkSel - g_trkTop;
  const int y1 = MUSIC_LIST_Y + min(r1, r2) * MUSIC_ROW_H;
  const int y2 = MUSIC_LIST_Y + (max(r1, r2) + 1) * MUSIC_ROW_H;

  display.setPartialWindow(MUSIC_LIST_X, y1, MUSIC_LIST_W, y2 - y1);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = 0; i < MUSIC_LIST_ROWS; i++) {
      const int idx = g_trkTop + i;
      if (idx >= g_trkCount) break;
      const int ry = MUSIC_LIST_Y + i * MUSIC_ROW_H;
      if (ry + MUSIC_ROW_H > y1 && ry < y2) drawMusicRow(i, idx);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

// ★ RTC 标定进行中的提示点 (2026-10-14 需求)
//   语义: 标定采样窗口正开着 —— 这 12h 里 RTC 是**故意不被写**的 (为了测量真实
//   漂移), 但系统时间仍由公式给出, 所以屏幕时间依旧准确。点一下只是提醒用户
//   "现在正处于校时采样中, 别奇怪为什么 RTC 和显示对不上"。
static void drawCalDotIfActive(int16_t x, int16_t y) {
  if (rc::rcCalActive()) display.fillCircle(x, y, 2, C_INK());
}
// ---------------- 播放页绘制 ----------------
// 顶部栏: WiFi + 蓝牙 + 时间 + 电压 + 电池 (无标题)
// ★ 2026-12-11: 顶栏的 MOONDROP 耳机 L/R 电量 + 降噪指示 (定义在文件后部,
//   需要 mdAncName/g_mdAnc 等符号; 这里先声明)
static void drawEarbudHud();

void drawMusicTopBar() {
  // WiFi / 蓝牙图标按开关与连接状态显示, 时间紧随图标之后
  const int16_t w = drawRadioIcons(6, 1);

  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t tbx = 6 + w + 4;
  u8g2Fonts.setCursor(tbx, 14);
  TidelUI.smartPrint(g_timeStr);            // 真实时间 HH:MM
  drawCalDotIfActive((int16_t)(tbx - 6), 10);   // ★ 标定中: 时间左侧的提示点

  // ★ 2026-12-11 按需求: 利用顶栏空闲区显示耳机左右耳电量 + 降噪模式。
  //   只在"MOONDROP 家族 + SPP 就绪 + 至少一边有电量"时画, 否则一个像素都不动。
  drawEarbudHud();

  // ★ 2026-10-24 按需求: 蓝牙断开 → 时间右侧显示「脱机」
  if (!g_clsConn) {
    u8g2Fonts.setCursor((int16_t)(tbx + 46), 14);
    TidelUI.smartPrint("脱机");
  }

  drawBatteryIcon(280, 5, C_INK(), C_PAPER());   // 8px 高 → 垂直居中
  drawBatteryText(276, 14, C_INK(), C_PAPER());
}

// 按 scale 倍放大绘制 1bit 位图 (GFX 自带的 drawBitmap 不支持缩放)
static void drawBitmapScaled(int16_t x, int16_t y, const uint8_t* bmp,
                             int16_t w, int16_t h, uint8_t scale, uint16_t color) {
  const int16_t stride = (w + 7) / 8;
  for (int16_t j = 0; j < h; j++) {
    for (int16_t i = 0; i < w; i++) {
      const uint8_t b = pgm_read_byte(&bmp[j * stride + (i >> 3)]);
      if (b & (0x80 >> (i & 7)))
        display.fillRect(x + i * scale, y + j * scale, scale, scale, color);
    }
  }
}

void drawMusicCover() {
  // ★ 主题设定 = 「仅歌曲信息」时, 封面位置一律按**无封面图**处理
  //   (即不画内嵌封面, 改成方框 + 音符)。
  // ★★ 2026-10-13: 追加两条**硬保护** ★★
  //   · g_coverBits == nullptr → drawBitmap 会读地址 0, 直接 LoadProhibited 重启;
  //   · g_coverForIdx != g_trkSel → 缓冲里还是上一首的图, 画出来张冠李戴。
  //   这两种情况都退化成"方框 + 音符"占位 (随后那次 4 灰阶刷新会补上真封面)。
  if (wantCover() && g_coverBits && g_coverForIdx == g_trkSel) {
    display.drawBitmap(COVER_X, COVER_Y, g_coverBits, COVER_W, COVER_H, C_INK());
  } else {
    // 无内嵌封面 (或封面还没解出来): 方框 + 居中放大的音符 (12x12 → 36x36)
    display.fillRect(COVER_X, COVER_Y, COVER_W, COVER_H, C_PAPER());
    display.drawRect(COVER_X, COVER_Y, COVER_W, COVER_H, C_INK());

    const uint8_t sc = 3;
    const int16_t iw = 12 * sc;
    drawBitmapScaled(COVER_X + (COVER_W - iw) / 2, COVER_Y + (COVER_H - iw) / 2,
                     MusicNote_StyleA_12, 12, 12, sc, C_INK());
  }
}

void drawMusicInfo() {
  const int16_t ix   = 110;              // 图标 x (封面右缘 101 之后)
  const int16_t tx   = ix + 16;          // 文本 x = 126
  const int16_t maxW = 292 - tx;         // 文本可用宽度 = 166

  // ★ 四行: 文件名 / 文件属性(24bit 96kHz) / 专辑 / 歌手
  //   行距由 19 收到 15 才塞得下 —— 控制键在 y=94, 不能被压上去。
  //   规格直接取自**曲库缓存**, 所以切歌时不需要再解析文件头。
  static const int16_t bases[4] = { 38, 53, 68, 83 };
  const uint8_t* icons[4] = { MusicNote_StyleA_12, nullptr,
                              Album_StyleA_12, Singer_StyleA_12 };

  char spec[48];
  const MusicMeta& m = musicMetaAt(g_trkSel);        // 已解析 (进入播放页时保证)
  {
    const char* b = m.bits[0] ? m.bits : "16bit";
    const char* r = m.rate[0] ? m.rate : "44.1kHz";
    // ★ 2026-12-08 按需求: 超规格 (>24bit 或 >96kHz) 在后面标出来
    const bool over = (atoi(b) > 24) || (musicParseRate(r) > 96000u);
    snprintf(spec, sizeof(spec), "%s %s%s", b, r, over ? " [超规格音频]" : "");
  }

  const char* texts[4] = { g_trk[g_trkSel].name,
                           spec,
                           g_info.album[0]  ? g_info.album  : "未知专辑",
                           g_info.artist[0] ? g_info.artist : "未知歌手" };

  for (int i = 0; i < 4; i++) {
    if (icons[i]) display.drawBitmap(ix, bases[i] - 10, icons[i], 12, 12, C_INK());

    styleText(FONT_CN, C_INK(), C_PAPER());
    char buf[80];
    musicFitText(texts[i], buf, sizeof(buf), maxW);
    u8g2Fonts.setCursor(tx, bases[i]);
    TidelUI.smartPrint(buf);
  }
}

void drawMusicControls() {
  const int16_t by = 94;

  display.drawBitmap(142, by, Back_StyleA_12, 12, 12, C_INK());
  // 播放中显示「暂停」键; 已暂停显示「播放」键
  display.drawBitmap(176, by, g_playing ? Pause_StyleA_12 : Play_StyleA_12,
                     12, 12, C_INK());
  display.drawBitmap(210, by, Next_StyleA_12, 12, 12, C_INK());

  char tb[16];
  musicFmtTime(g_info.durationSec, tb, sizeof(tb));
  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t tw = TidelUI.getStrWidth(tb);
  u8g2Fonts.setCursor(292 - tw, 104);
  TidelUI.smartPrint(tb);
}

// ============================================================
// ★ 播放页"已锁定" — 2026-10-22 按需求删除显示
// ------------------------------------------------------------
//   实际上锁定逻辑从未接到按键分发上 (UP/DN 照样切歌), 只留下一条提示文字;
//   按用户要求把这句话的绘制删掉, 状态标志保留 (无 UI、无日志), 不影响任何行为。
// ============================================================
#define PLAY_LOCK_X  108
#define PLAY_LOCK_Y  112
#define PLAY_LOCK_W  184
#define PLAY_LOCK_H   16

static bool g_playLocked = false;

// 上锁 / 解锁 (只改状态, 不再绘制任何提示)
static void playLockSet(bool on) {
  if (g_playLocked == on) return;
  g_playLocked = on;
}

// ============================================================
// ★ 播放页歌词显示 (开「歌词显示」且找到同名 .lrc 时, 顶替「专辑/歌手」信息区)
// ------------------------------------------------------------
//   布局 (296×128):
//     0..20    顶部栏
//     22..40   歌曲名 | 规格 | 时长        ← 横向一行
//     42..127  歌词 5 行 × 17px, 左侧竖条指示当前句
//   ★ 歌词一律走**局刷**, 绝不全刷:
//       换页     → 刷整个歌词区
//       同页换句 → **只刷竖条** (最省, 残影最小)
//   ★ 延迟补偿在 lyrCurIdx() 里做 (提前 g_lyrLeadMs = **实测**局刷耗时) —— 局刷要那么久,
//     提前翻页才能"听到即看到"。
//   ★ 长按 MID 退出播放页仍走 musicPlayExit() (回选歌页)。
// ============================================================
#define LYR_X       14
#define LYR_BAR_X   3
#define LYR_BAR_W   5
#define LYR_Y0      42
#define LYR_ROW_H   17

// ★ 歌词现在是**独立页面** (SCR_LYRIC): 播放设置页 →「歌词显示」进入, 长按 MID 退出。
//   播放页不再承载歌词, 所以这里也不需要"歌词模式"判定函数了。

static int           g_lyrPage        = -1;   // 当前显示页
// ★ 在播放设置页改了「歌词显示」或「主题设定」→ 播放页的**布局模式变了**
//   (全屏歌词 ↔ 封面+信息 / 有封面 ↔ 无封面图)。这种变化必须整屏全刷:
//   4 灰阶封面的残影靠局刷盖不干净, 而且两套内容占的区域根本不同。
static bool          g_layoutDirty    = false;
static int           g_lyrBar0        = -1;   // 当前竖条行范围
static int           g_lyrBar1        = -1;
// ★ 按键静默窗口: 一旦有按键输入, 就把**所有自动刷屏**推迟到这里之后 ——
//   包括歌词滚动和灰度刷屏。原因: 灰度刷一次要 3~6s, 期间 loop 被长时间阻塞、
//   触摸采样中断, 会把"短按"吞掉、甚至被判成"长按"。宁可晚点刷, 也不能丢按键。
static unsigned long g_uiMuteUntil    = 0;

// ============================================================
// ★★ 离线音乐模式 (2026-10-22 按需求) ★★
// ------------------------------------------------------------
//   需求: "未连接蓝牙音频设备时不要弹提示页, 直接进音乐页" —— 有时候不听歌,
//   只把屏幕当歌词本用, 蓝牙翻页器照样能操作。
//   做法: 不进 A2DP、不解码、不出声; 播放/暂停/切歌照常走 GUI 逻辑,
//   "已播时间"用一个软件计时器模拟 (供歌词滚动与"播完自动切歌"用)。
//   在线/离线只差在这一处: 时间源 = ac::outFrames() 还是软件计时。
// ============================================================
static bool     g_musicOffline = false;   // 本次进音乐页时是否无音频链路
// ★ 2026-12-08: 脱机误判修复用 ——
//   g_clsConn 在 A2DP 重建 / 状态切换时会短暂变 false, 但链路其实没断。
//   clsUpAt   : g_clsConn 最近一次变成 true 的时刻 (刚连上要宽限)
//   clsDownAt : g_clsConn 连续为 false 的起点 (要持续 2s 才算真掉线)
static uint32_t g_clsConnUpAt   = 0;
static uint32_t g_clsConnDownAt = 0;
static bool     g_offPaused    = false;   // 离线模拟: 暂停中
static uint32_t g_offBaseMs    = 0;       // 离线模拟: 已累计的播放毫秒
static uint32_t g_offStartMs   = 0;       // 离线模拟: 本段播放起点 (millis)

static uint32_t offlineElapsedMs() {
  uint32_t ms = g_offBaseMs;
  if (!g_offPaused) ms += (uint32_t)(millis() - g_offStartMs);
  return ms;
}
static void offlinePlay()  { g_offPaused = false; g_offStartMs = millis(); }
static void offlinePause() {
  if (g_offPaused) return;
  g_offBaseMs  = offlineElapsedMs();
  g_offPaused  = true;
}
static void offlineReset() { g_offBaseMs = 0; g_offPaused = false; g_offStartMs = millis(); }

// 已播毫秒 —— 在线用**解码产出帧数**算 (与声音严格同步); 离线用软件计时
static uint32_t lyricElapsedMs() {
  if (g_musicOffline) return offlineElapsedMs();
  const uint32_t rate = ac::outRate();
  if (rate == 0) return 0;
  return (uint32_t)((uint64_t)ac::outFrames() * 1000ULL / rate);
}

// 顶部一行: 歌曲名 | 规格 | 时长
static void lyricDrawTop() {
  char b[80];
  styleText(FONT_CN, C_INK(), C_PAPER());
  musicFitText(g_trk[g_trkSel].name, b, sizeof(b), 132);
  u8g2Fonts.setCursor(4, 36);
  TidelUI.smartPrint(b);

  styleText(FONT_CN, C_INK(), C_PAPER());
  const MusicMeta& mm = musicMetaAt(g_trkSel);
  {
    // ★ 2026-12-08: 超规格 (>24bit 或 >96kHz) 标出来
    const bool over = (atoi(mm.bits) > 24) || (musicParseRate(mm.rate) > 96000u);
    snprintf(b, sizeof(b), "%s %s%s", mm.bits, mm.rate, over ? " [超规格音频]" : "");
  }
  u8g2Fonts.setCursor(142, 36);
  TidelUI.smartPrint(b);

  styleText(FONT_CN, C_INK(), C_PAPER());
  char tb[16];
  musicFmtTime(g_info.durationSec, tb, sizeof(tb));
  const int16_t w = TidelUI.getStrWidth(tb);
  u8g2Fonts.setCursor(292 - w, 36);
  TidelUI.smartPrint(tb);
}

// 歌词区: 5 行文本 + 左侧竖条
// 右下角: 同步延迟 / 暂停指示
//   ★ 2026-10-19 按需求: 暂停时显示 "[暂停]"; 若同时有同步偏移就一起显示。
//     播放中且偏移为 0 时什么都不显示 (不干扰歌词)。
static void lyricDrawDelay() {
  char b[32];
  const bool paused = !g_playing;
  if (paused && g_lyricDelayMs != 0)
    snprintf(b, sizeof(b), "[暂停] %+dms", (int)g_lyricDelayMs);
  else if (paused)
    snprintf(b, sizeof(b), "[暂停]");
  else if (g_lyricDelayMs != 0)
    snprintf(b, sizeof(b), "%+dms", (int)g_lyricDelayMs);
  else
    return;

  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t w = TidelUI.getStrWidth(b);
  u8g2Fonts.setCursor(292 - w, 124);
  TidelUI.smartPrint(b);
}

// 只刷右下角那一小块 (调延迟 / 暂停切换时用; 不碰整个歌词区, 快得多)
//   窗口宽度按 "[暂停] +5000ms" 留够 (约 90px)
static void lyricDrawDelayHint() {
  display.setPartialWindow(198, 106, 96, 21);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    lyricDrawDelay();
  } while (display.nextPage());
  display.setFullWindow();
}

static void lyricDrawArea(int pageIdx, int bar0, int bar1) {
  display.fillRect(0, LYR_Y0, 296, LYR_ROWS * LYR_ROW_H, C_PAPER());

  for (int r = 0; r < LYR_ROWS; r++) {
    const char* txt = lyrRowText(pageIdx, r);
    if (!txt || !txt[0]) continue;
    styleText(FONT_CN, C_INK(), C_PAPER());
    char buf[80];
    musicFitText(txt, buf, sizeof(buf), 296 - LYR_X - 6);
    u8g2Fonts.setCursor(LYR_X, (int16_t)(LYR_Y0 + r * LYR_ROW_H + 13));
    TidelUI.smartPrint(buf);
  }

  if (bar0 >= 0 && bar1 >= bar0) {
    display.fillRect(LYR_BAR_X, (int16_t)(LYR_Y0 + bar0 * LYR_ROW_H + 1),
                     LYR_BAR_W, (int16_t)((bar1 - bar0 + 1) * LYR_ROW_H - 2), C_INK());
  }

  lyricDrawDelay();                // ★ 右下角显示同步延迟
}

// 重画整个歌词区 (合并执行的兜底补刷: 一次局刷刷出最终状态)
static void lyricRedrawArea() {
  display.setPartialWindow(0, LYR_Y0, 296, LYR_ROWS * LYR_ROW_H);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    lyricDrawArea(g_lyrPage, g_lyrBar0, g_lyrBar1);
  } while (display.nextPage());
  display.setFullWindow();
}

// 切歌后重置歌词显示状态 (在绘制之前调)
static void lyricReset() {
  g_lyrPage = -1;
  g_lyrBar0 = g_lyrBar1 = -1;
  if (!lyrReady()) return;
  const int cur = lyrCurIdx(0);                    // 新歌从 0ms 起算
  const int idx = (cur < 0) ? 0 : cur;             // 页面仍从第一页开始
  const int pg  = lyrPageOf(idx);
  if (pg < 0) return;
  g_lyrPage = pg;
  // ★ 还没到第一句 (第一句时间戳可能不是 0) → **不画竖条** (2026-10-19 按需求)
  if (cur >= 0) lyrBarRows(pg, cur, g_lyrBar0, g_lyrBar1);
}

// loop 轮询: 换页 / 移条 (全部局刷)
static void lyricTick() {
  if (g_screen != SCR_LYRIC) return;       // ★ 歌词现在只在**歌词页**滚动
  if (!lyrReady()) return;
  if (g_pendingPlay >= 0) return;                  // 挂起起播期间不动
  if (millis() < g_uiMuteUntil) return;            // ★ 按键静默期不滚

  const int cur = lyrCurIdx(lyricElapsedMs());
  const int idx = (cur < 0) ? 0 : cur;             // 还没到第一句 → 页面仍显示第一页
  const int pg  = lyrPageOf(idx);
  if (pg < 0) return;

  int b0 = -1, b1 = -1;
  // ★ 还没到第一句就不画竖条 (第一句时间戳可能不是 0, 避免一开始就指着第一句)
  if (cur >= 0) lyrBarRows(pg, cur, b0, b1);

  if (pg != g_lyrPage) {                           // ---- 换页: 刷整个歌词区 ----
    g_lyrPage = pg; g_lyrBar0 = b0; g_lyrBar1 = b1;
    display.setPartialWindow(0, LYR_Y0, 296, LYR_ROWS * LYR_ROW_H);
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      lyricDrawArea(pg, b0, b1);
    } while (display.nextPage());
    display.setFullWindow();
    Serial.printf("[歌词] 第 %d/%d 页 (第 %d 句)\n", pg + 1, g_lrcPageN, idx + 1);
    return;
  }

  if (b0 == g_lyrBar0 && b1 == g_lyrBar1) return;  // 同页同条 → 无需刷新

  // ---- 同页换句: **只刷竖条** (最省, 残影最小) ----
  const int top = (g_lyrBar0 < 0 || b0 < g_lyrBar0) ? b0 : g_lyrBar0;
  const int bot = (g_lyrBar1 < 0 || b1 > g_lyrBar1) ? b1 : g_lyrBar1;
  g_lyrBar0 = b0; g_lyrBar1 = b1;
  display.setPartialWindow(LYR_BAR_X, (int16_t)(LYR_Y0 + top * LYR_ROW_H),
                           LYR_BAR_W, (int16_t)((bot - top + 1) * LYR_ROW_H));
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    if (b0 >= 0)
      display.fillRect(LYR_BAR_X, (int16_t)(LYR_Y0 + b0 * LYR_ROW_H + 1),
                       LYR_BAR_W, (int16_t)((b1 - b0 + 1) * LYR_ROW_H - 2), C_INK());
  } while (display.nextPage());
  display.setFullWindow();
}

// ============================================================
// ★ 歌词页 (独立页面)
// ------------------------------------------------------------
//   进入: 播放设置页 →「歌词显示」
//   退出: 长按 MID → 回播放页
//   按键: UP/DN 切歌 · MID 暂停/继续 · 长按 MID 退出
//   布局: 顶部栏 / 歌曲名|规格|时长 / 5 行歌词 + 左侧竖条
//   ★ 滚动全走局刷 (换页刷歌词区, 同页换句只刷竖条), 绝不全刷。
// ============================================================
// 定义在后面的音乐区 (播放页整屏重绘); 退出歌词页要回播放页, 这里先声明
void drawMusicPlayFull();

static void lyricPageDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawMusicTopBar();
    lyricDrawTop();
    lyricDrawArea(g_lyrPage, g_lyrBar0, g_lyrBar1);
  } while (display.nextPage());
}

static void lyricPageEnter() {
  // ★★ 还没载入成功就在**进页时再试一次** (2026-10-19) ★★
  //   切歌那一刻可能因为 PSRAM 紧张 / SD 正忙而没载进来; 到这里往往已经空闲了。
  //   不重试的话, 用户会看到"明明有 .lrc 却永远进不去", 只能重启。
  if (!lyrReady() && g_trk && g_trkSel >= 0 && g_trkSel < g_trkCount) {
    Serial.printf("[歌词] 进入前重试载入: %s\n", g_trk[g_trkSel].path);
    lyrLoad(g_trk[g_trkSel].path);
    lyricReset();
  }
  if (!lyrReady()) {
    Serial.println("[歌词] 当前曲目没有可用的 .lrc, 不进入歌词页");
    return;
  }
  g_screen         = SCR_LYRIC;
  g_uiMuteUntil = 0;
  lyricReset();
  lyricPageDraw();
  Serial.printf("[歌词] 进入歌词页: %s (UP/DN 切歌, 长按 MID 退出)\n", lyrPath());
}

static void lyricPageExit() {
  g_screen = SCR_MUSIC_PLAY;
  // ★ 2026-11-06: 退出歌词页前确认封面缓冲属于**当前曲目** (幂等)。
  //   否则 drawMusicCover 看不到 g_coverForIdx == g_trkSel, 会画占位,
  //   而后台 3s 灰度刷新之前屏幕上残留的仍是上一首的封面。
  if (wantCover()) ensureCoverDecoded();
  drawMusicPlayFull();               // 回播放页: 整屏重画 (封面 + 信息 + 控制键)
  g_playFullAt = millis() + 3000;    // 3s 后照旧做 4 灰阶封面刷新
  Serial.println("[歌词] 退出歌词页 → 返回播放页");
}

void drawMusicPlayBody() {
  // 播放页 = 封面 + 信息 + 控制键 (歌词已独立成页, 不再挤在这里)
  drawMusicCover();
  drawMusicInfo();
  drawMusicControls();
}

void drawMusicPlayFull() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawMusicTopBar();
    drawMusicPlayBody();
  } while (display.nextPage());
  // ★ 2026-10-24 按需求: 音乐页不再启用严格触摸档 ——
  //   严格档既没减少误触 (灰度刷新后的干扰与阈值无关), 又让长按更难触发。
  touchSetStrict(false);
}

// ★ 封面区域**绝不能用局刷**:
//   灰度(4G / 时间灰度)的残影非常顽固, 局刷盖不干净, 反而会让新老封面叠在一起。
//   所以播放页里所有"局部"刷新都只覆盖封面以外的区域:
//     · redrawNonCover()  —— 顶部栏 + 右侧信息 + 控制键 (切歌时 / 灰度刷完补画)
//     · refreshControls() —— 只刷三个控制键 (暂停/继续切换图标)
//   封面的更新一律留给 3 秒后那次整屏重刷 (按「封面灰度」档位走)。
static void redrawNonCover(bool withTopBar);   // 定义在后面, 这里先声明 (切歌时要用)

static void refreshControls() {
  display.setPartialWindow(130, 90, 100, 22);      // 三个控制键那一块
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawMusicControls();      // 时长在窗口之外, 会被自动裁剪
  } while (display.nextPage());
  display.setFullWindow();
}

// ★★ 播放状态一变就立刻重画"暂停/播放"图标 (2026-10-15 按需求) ★★
// ------------------------------------------------------------
//   需求: "耳机端点击暂停的时候, 也需要立即刷新暂停-播放图标"。
//   本机 MID 切暂停时是自己调 refreshControls() 的 (见音乐播放页按键分支), 而
//   **耳机端走的是 AVRCP**: avrcDoPlay()/avrcDoPause() 原来只改 g_playing 与
//   AudioCore 的暂停位、一个像素都不刷 —— 于是"耳机按下暂停, 本机屏幕上还是
//   暂停键(表示正在播放)", 要等下一次整屏重绘或跨分钟刷新才对上。
//   ★ 只有**播放页**画这个图标 (三个控制键, y=94..106), 所以只刷那一小块 (局刷);
//     其它音乐页 (选歌/歌词/播放设置) 没有这个图标, 刷了纯属浪费。
//   ★ 面板正在做整屏刷新 (灰度/切歌) 时, 这次局刷会等那一轮结束才执行 ——
//     命令本身在 AVRCP 队列里排队, 不会丢 (见 BtCore.h 的 avrcCmdPush)。
static void refreshPlayStateUI() {
  if (g_screen == SCR_MUSIC_PLAY) {
    refreshControls();
  } else if (g_screen == SCR_LYRIC) {
    // ★ 歌词页也要跟着变: 右下角的 [暂停] 指示 (2026-10-19)
    lyricDrawDelayHint();
  }
}

// ---------------- 页面切换 ----------------
// ★★ 2026-10-24: 曲库扫描改到 **Core0 后台任务** ★★
//     · 蓝牙协议栈拿不到 CPU → 进选歌页时 A2DP 必断 (reason 1);
//     · UI/按键全部卡住。
//   ESP32 是双核, 把扫描丢到 Core0 后 Core1 继续跑 loop, 蓝牙不断、界面不卡。
//   ★ g_musicScanState / g_musicScanN 的声明已上移到 MUSIC_MAX 附近 (洗牌逻辑要用)
static void musicScanTask(void* arg) {
  (void)arg;
  const int n = musicScan();
  g_musicScanN = n;
  g_musicScanState = 2;
  vTaskDelete(nullptr);
}

static void musicScanFinish() {
  const int n = g_musicScanN;
  Serial.printf("[音乐] 找到 %d 首\n", n);

  // ★★ 随机播放: **只在进入音乐模式时生成一次** (用户手点哪首时 randSyncTo 再定位) ★★
  //   之后整个音乐会话内都不再重洗, 直到下面三种情况之一:
  //     · 退出音乐模式 → 再次进入 (= 走回这里);
  //     · 一轮 N 首全部播完 (randStepIdx 里);
  //     · 用户在播放设置页把「切歌设定」切到随机 (psetConfirm 里)。
  //   其它任何操作 (切歌 / 播放页 ↔ 设置页 ↔ 歌词页 ↔ 音量页 / 上一曲下一曲)
  //   都**不会**动这张表。
  if (g_cutMode == CUT_SHUFFLE) {
    Serial.printf("[随机] 进入音乐模式 → 生成新的随机列表 (%d 首; 本轮已播记录保留)\n", n);
    randOrderBuild(-1);
    g_randPos = -1;
  }

  g_musicPgCount = 0;
  g_screen = SCR_MUSIC_LIST;
  drawMusicListFull();
  touchDropAll();
}

// loop 里推进: 扫描任务完成 → 继续切页/全刷
static void musicScanTick() {
  if (g_musicScanState != 2) return;
  g_musicScanState = 0;
  musicScanFinish();
}

void musicListEnter() {
  // ★ 2026-10-22: 每次进选歌页都在这里重新判定在线/离线
  // ★ 2026-12-08: 刚连上 10 秒内一律按"在线" —— A2DP 建链/重建期间 g_clsConn
  //   会短暂 false, 否则"连接成功后第一次进音乐页"就会被判成脱机。
  const bool justUp = g_clsConnUpAt && (millis() - g_clsConnUpAt < 10000UL);
  g_musicOffline = !(btGuiReady() && (g_clsConn || justUp));
  Serial.printf("[音乐] %s\n", g_musicOffline ? "离线模式 (无音频设备, 仅歌词/浏览)"
                                              : "在线模式 (音频已连接)");

  if (g_musicScanState == 1) return;         // 已经在扫了
  ac::stopSync();                            // ★ SD 非线程安全: 先停预读再扫卡
  Serial.println("[音乐] 扫描 SD 卡… (Core0 后台任务)");
  showLoadingPage("正在读取中……");           // ★ 先给反馈
  g_musicScanState = 1;
  if (xTaskCreatePinnedToCore(musicScanTask, "mScan", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
    // 任务创建失败 → 退化成同步扫描 (至少还能用)
    g_musicScanState = 0;
    g_musicScanN = musicScan();
    Serial.println("[音乐] ⚠ 扫描任务创建失败 → 已同步扫描");
    musicScanFinish();
  }
}

void musicListExit() {
  g_screen = SCR_MAIN;
  drawFull();
}

// 打开某首: firstEntry=true 整屏全刷 (从选歌页进来), false 局刷 (播放页内切歌)
// ★ 定义在本函数之后 (切歌挂起的曲目由它起播), 先声明。
static void musicStartPending();

void musicPlayOpen(int idx, bool firstEntry, bool immediate = false) {
  if (idx < 0 || idx >= g_trkCount) return;

  // ★ 2026-12-16 按需求: 超规格音频 (>24bit 或 >96kHz) 直接跳过, 不解码不打开。
  //   调用方给的 idx 若是超规格, 顺延到下一首 (整库都超规格则不播)。
  {
    int tries = 0;
    while (tries < g_trkCount) {
      const MusicMeta& m = musicMetaAt(idx);
      const bool over = (atoi(m.bits) > 24) || (musicParseRate(m.rate) > 96000u);
      if (!over) break;
      Serial.printf("[音乐] 超规格音频 → 跳过: %s (%s %s)\n",
                    g_trk[idx].name, m.bits, m.rate);
      idx = (idx + 1) % g_trkCount;
      tries++;
    }
    if (tries >= g_trkCount) {
      Serial.println("[音乐] 全部为超规格音频 → 不播放");
      return;
    }
  }

  // ★★ 从曲库进播放页 = 切到下一级页面 (2026-10-19) ★★
  //   先出一张"正在读取中……"过渡页 (局刷 ~1.2s), 再做耗时的封面解码与整屏全刷;
  //   全刷完之后 touchDropAll() 丢掉这期间攒下的按键 —— 不然用户在这 4~5 秒里
  //   习惯性再按一下 MID, 刷完就会"自己暂停", 很难理解。
  if (firstEntry) showLoadingPage("正在读取中……");

  // ★ 2026-10-13: 切歌要**沿用原来的播放/暂停意图**。
  //     · 耳机/本机暂停后再切歌会自动开始出声;
  //     · musicStartPending() 里那句 "if (!g_playing) 保持暂停" 永远不会命中
  //       (g_playing 刚被这里置成 true)。
  //   首次从选歌页进入 → 一定起播; 播放页/歌词页内切歌 → 保持当前状态。
  const bool wantPlay = firstEntry ? true : g_playing;

  g_trkSel  = idx;
  g_playing = wantPlay;
  // ★ 随机模式下让乱序表的游标跟上这一首 (从选歌页手点的那首也算),
  //   否则下一次"下一曲"会从上一首在表里的位置继续 → 顺序看着就不随机了。
  randSyncTo(idx);

  // ★★ 记录切歌时刻 (2026-10-27) ★★
  //   从下一行的 ac::stopSync() 起, 到新歌 srcOpen 成功之前, ac::isPlaying() 恒为
  //   false —— 这段"故意停着换歌"的时间绝不能被 musicEndTick() 当成"播完了"。
  g_musicSwitchAt = millis() ? millis() : 1UL;

  // ★★ 读 SD 之前先**同步停掉**上一首的推流与预读:
  //    SD_MMC 不是线程安全的, 预读任务 (Core1) 与这里的封面解码同时读卡
  //    会出现 sdmmc_read_blocks failed (257 = ESP_ERR_NO_MEM, DMA 描述符拿不到)。
  //    停干净了再读封面, 读完自然会在下面起播时重新启动预读。
  ac::stopSync();

  // ★★ 元数据: 取自当前块缓存; 本首没解析过就现解析一次 (几十 ms, 只发生在
  //    第一次播它的时候)。之后块内切歌全程只读内存, 不再碰文件头。
  musicInfoEnsure(idx);

  // ★★ 切歌提速的关键: 封面**不在按键响应路径上解码**。
  //    切歌时只更新文字信息立即上屏, 封面交给 3s 后那次 4 灰阶刷新之前再解;
  //    封面区域本来就要等那次整屏刷新才换新 (避免新老封面叠加), 所以毫无损失。
  //    从选歌页首次进入例外: 反正要整屏全刷 3.4s, 顺手解掉更划算。
  // ★ 主题为「仅歌曲信息」时不显示封面 → 连解码都省掉 (JPEG 要读几百 KB)
  // ★★ 2026-10-13: 统一走 ensureCoverDecoded(), 并用 g_coverForIdx 记归属 ★★
  //   —— 原来这里只有"首次进入"才解码, 其余路径靠 g_coverDirty 传递意图,
  //      设置页改主题返回那条路会把封面漏掉 (详见 ensureCoverDecoded 的注释)。
  g_coverForIdx = -1;              // 换歌 → 手上的封面缓冲已经作废
  if (firstEntry) {
    ensureCoverDecoded();          // 此刻音频已 stopSync, 解码不会与音频任务抢 SD
    g_coverDirty = false;
  } else {
    g_coverDirty = wantCover();    // 留到 3s 后那次 4 灰阶刷新之前再解
  }
  if (!g_coverBits) coverBuildBits(false);   // 兜底: 保证位图有效 (drawBitmap 不空指针)

  // ★ 载入同名歌词 (/Music/xxx.lrc)。开关只影响显示, 所以这里总是先加载好,
  //   这样在设置里一开就能立刻看到 (读一个几 KB 的文本, 很快)。
  lyrLoad(g_trk[idx].path);
  lyricReset();                    // 算好首屏页与竖条位置

  Serial.printf("[音乐] %s | %s %s | 专辑:%s | 歌手:%s | %lus | 封面:%s\n",
                g_trk[idx].name,
                musicMetaAt(idx).bits, musicMetaAt(idx).rate,
                g_info.album[0]  ? g_info.album  : "-",
                g_info.artist[0] ? g_info.artist : "-",
                (unsigned long)g_info.durationSec,
                g_info.hasCover ? (g_info.coverFmt == 0 ? "JPEG" : "PNG") : "无");

  // ★ 歌词页里切歌: 留在歌词页, 只重画歌词 (不要跳回播放页)
  if (g_screen == SCR_LYRIC) {
    // ★ 2026-11-06: 歌词页切歌也要把**当前曲目的封面**解出来。
    //   否则 g_coverForIdx 一直是 -1, 过一会退出歌词时 drawMusicCover 拿不到
    //   当前曲目的位图, 只能画占位; 3s 灰度刷新之前用户看到的就是上一首的图
    //   (画面信息已是新歌, 封面还是旧歌)。
    //   此刻 ac::stopSync() 已执行, 解码读卡不会与音频任务抢 SD。
    if (wantCover()) ensureCoverDecoded();
    lyricReset();
    lyricPageDraw();
    g_pendingPlay   = idx;           // 等这页画完再起播 (歌词局刷很快, 不必再等 1s)
    g_pendingPlayAt = millis();      // 起播时刻 = 立刻
    g_playFullAt    = 0;
    return;
  }

  g_screen = SCR_MUSIC_PLAY;
  if (firstEntry) {
    // ★ 从选歌页直接进入 → **立刻开播**: 这里刚整屏全刷完 (3.4s), 用户已经等够了;
    //   再挂起就没有必要, 反而会觉得"按了没反应"。
    // ★★ 起播顺序调整 (2026-10-15, 修「灰度刷封面前播放卡顿」) ★★
    //   原顺序: 全刷 → ac::play() → 3s 后 musicFullTick 才解码封面。
    //   问题: 解码封面要读 SD, 而那一刻音乐**已经在播**, 音频预读/解码任务在等
    //        SD 锁 → ring buffer (128KB ÷ 176KB/s ≈ 0.73s) 被抽空 → 播放卡顿
    //        (实测 70~90% 复现)。改到起播**之前**解码: 那时音频还没开始读卡, 零争用。
    //   ensureCoverDecoded() 幂等 (靠 g_coverForIdx 判重), 重复调用无副作用。
    if (wantCover()) ensureCoverDecoded();
    drawMusicPlayFull();
    touchDropAll();                  // ★ 全刷完成 → 丢弃这期间误按的键 (见函数说明)
    g_pendingPlay   = -1;
    g_pendingPlayAt = 0;
    if (g_musicOffline) {
      // ★ 离线模式: 不解码不出声, 只把模拟计时归零
      offlineReset();
      if (!g_playing) offlinePause();
      Serial.printf("[音乐] 离线模式 (无音频设备) → 模拟播放: %s\n", g_trk[idx].name);
    } else {
      g_musicSwitchAt = millis() ? millis() : 1UL;   // ★ 切歌窗口从现在起算 (见 musicEndTick)
      ac::play(g_trk[idx].path);
    }
  } else {
    // ★ 播放页内切歌: **不碰封面**, 只局刷信息 / 歌词
    // ★ 同上: 先把封面解好, 再刷信息、再挂起 1s 起播 —— 解码时新歌还没起播,
    //   不会与音频任务抢 SD 锁 (代价是切歌瞬间稍慢一点, 远好过播放中突然卡)。
    if (wantCover()) ensureCoverDecoded();
    redrawNonCover(false);          // 切歌: 顶部栏没变 → 只刷一次 (省 1230ms)
    if (immediate) {
      // ★ 2026-11-10 按需求: **自动切歌不等待** —— 曲末直接开播。
      g_pendingPlay   = -1;
      g_pendingPlayAt = 0;
      g_musicSwitchAt = millis() ? millis() : 1UL;
      if (g_musicOffline) {
        offlineReset();
        if (!g_playing) offlinePause();
      } else {
        ac::play(g_trk[idx].path);
      }
    } else {
      // ★ 信息局刷完成后**再等 1s** 起播 (g_pendingPlayAt 由 musicTick 检查)。
      g_pendingPlay   = idx;
      g_pendingPlayAt = millis() + 1000;
    }
  }

  // 3s 内没切走 → 4 灰阶整屏重刷封面
  g_playFullAt = millis() + 3000;
}

// 起播切歌时挂起的那一首。
//   ★ 现在由主循环 musicTick() 驱动, 会先等 g_pendingPlayAt 到点 (信息局刷后 1s);
//     4 灰阶封面刷新完成后也可以直接调它 (那时时刻已过, 会立即起播)。
static void musicStartPending() {
  if (g_pendingPlay < 0) return;
  if (g_pendingPlayAt != 0 && millis() < g_pendingPlayAt) return;   // 还没到点
  const int           idx     = g_pendingPlay;
  const unsigned long waitMs  = (g_pendingPlayAt != 0)
                                ? (millis() - (g_pendingPlayAt - 1000UL)) : 0UL;
  g_pendingPlay   = -1;
  g_pendingPlayAt = 0;
  if (idx >= 0 && idx < g_trkCount) {
    Serial.printf("[音乐] 延迟 %lums 到位 → 起播 %s\n",
                  (unsigned long)waitMs, g_trk[idx].name);
    if (g_musicOffline) {
      offlineReset();
      if (!g_playing) offlinePause();   // 等待期间按了暂停 → 保持暂停
    } else {
      // ★ 2026-10-27: 这里才是"真正开始换歌"的时刻 —— 切歌窗口必须从现在起算。
      //   歌词页的 musicPlayOpen() 里那次整屏全刷要 3.4s, 若从它开头算窗口,
      //   等走到这里窗口早过期了, 误判照样会发生。
      g_musicSwitchAt = millis() ? millis() : 1UL;
      ac::play(g_trk[idx].path);
      if (!g_playing) ac::setPaused(true);   // 等待期间用户按了暂停 → 保持暂停
    }
  }
}

// 主循环: 到点就起播挂起的那一首 (延迟 = 信息局刷完成后 1s)
static void musicTick() {
  if (g_pendingPlay < 0 || g_pendingPlayAt == 0) return;
  if (millis() >= g_pendingPlayAt) musicStartPending();
}

void musicPlayStep(int dir, bool immediate = false) {
  if (g_trkCount <= 0) return;
  int n;
  if (g_cutMode == CUT_SHUFFLE) {
    // ★★ 随机播放: 走**隐藏的乱序表**, 不再"每次现掷骰子" ★★
    //   也谈不上"一整轮听完所有歌"。现在按乱序表逐首走, 一轮走完才重新洗牌。
    n = randStepIdx(dir);
    if (n < 0) return;
  } else {
    n = g_trkSel + dir;
    if (n < 0) n = g_trkCount - 1;
    if (n >= g_trkCount) n = 0;
  }
  musicPlayOpen(n, false, immediate);   // 切歌 (immediate = 不等 1s 直接开播)
}

void musicPlayExit() {
  g_playFullAt  = 0;
  g_pendingPlay = -1;              // 丢掉挂起的切歌
  ac::stop();                      // 退出播放页 → 停掉推流
  musicMetaFlush();                // ★ 切歌时解析过的元数据落盘 (dirty 才写)
  touchSetStrict(false);           // ★ 离开播放页 → 恢复灵敏档
  g_screen = SCR_MUSIC_LIST;
  drawMusicListFull();
}

// ============================================================
// ★★ 曲库页空闲预解码封面 (2026-10-19 按需求) ★★
// ------------------------------------------------------------
//   解决的问题: 播放页 UP/DN 切歌有时要等很久 —— 其中一个大头是"从音频文件里
//   读封面 + JPEG/PNG 解码"。这里趁用户还在曲库页、机器闲着的时候, 把封面预先
//   解好并落盘成 /Music/temp/*.LiwareSystemFile (10KB 灰度), 切歌时直接读它。
//
//   时机 (三条都满足才动手, 尽量不打扰用户):
//     · 当前在曲库页 (SCR_MUSIC_LIST) —— 播放页/主界面不做;
//     · 没有在放歌 (暂停也算闲着) —— 音频任务要用 SD 与 CPU;
//     · 刚没有按键 (g_uiMuteUntil 之内不做) —— 按键优先。
//   节奏: 一次只处理一首, 处理完节流 400ms, 把 loop 让出来给界面。
// ============================================================
static uint32_t      g_preIdx    = 0;      // 轮转下标 (找下一首还没缓存的)
static unsigned long g_preNextAt = 0;      // 下一次允许开工的时刻

static void musicPrecacheTick() {
  if (g_screen != SCR_MUSIC_LIST) { g_preIdx = 0; return; }
  if (g_trkCount <= 0 || !g_sdReady) return;
  if (ac::isPlaying() && !ac::isPaused()) return;   // 正在放歌 → 不抢 SD/CPU
  if (millis() < g_uiMuteUntil) return;             // 刚按过键 → 让路
  if (millis() < g_preNextAt) return;

  // ★ 2026-10 分块后: 只预解码**当前块**里"已解析"的曲目。
  //   不为预解码去解析整块 512 首 —— 那是把省下的时间又还回去。
  if (g_metaBlock < 0) { g_preNextAt = millis() + 5000; return; }

  const int base = g_metaBlock * MUSIC_BLOCK;
  const int n    = min(MUSIC_BLOCK, g_trkCount - base);
  int idx = -1;
  for (int k = 0; k < n; k++) {
    const int i = base + (int)(g_preIdx % (uint32_t)n);
    g_preIdx = (uint32_t)(g_preIdx + 1);
    if (!g_meta[i - base].resolved) continue;
    if (!g_meta[i - base].hasCover) continue;
    if (coverTempExists(g_trk[i].path)) continue;
    idx = i;
    break;
  }
  if (idx < 0) { g_preNextAt = millis() + 5000; return; }   // 本块没有可预解码的了

  if (!ac::sdLock(1500)) { g_preNextAt = millis() + 1000; return; }

  // 用块缓存里的封面定位构造 info (不碰全局 g_info)
  const MusicMeta& mm = g_meta[idx - base];
  MusicInfo info;
  memset(&info, 0, sizeof(info));
  info.hasCover = mm.hasCover;
  info.coverOff = mm.coverOff;
  info.coverLen = mm.coverLen;
  info.coverFmt = mm.coverFmt;
  snprintf(info.album,  sizeof(info.album),  "%s", mm.album);
  snprintf(info.artist, sizeof(info.artist), "%s", mm.artist);

  const uint32_t t0 = millis();
  const bool ok = coverDecode(g_trk[idx].path, info);
  if (ok) coverTempSave(g_trk[idx].path, info);
  ac::sdUnlock();

  // ★ 预解码会覆盖 g_coverGray → 把"当前封面属于哪一首"作废, 免得播放页误用
  g_coverForIdx = -1;

  g_preNextAt = millis() + 400;                     // 节流: 让 loop 喘口气
  Serial.printf("[封面] 预解码 #%d/%d %s: %s (%lums)\n",
                idx + 1, g_trkCount, g_trk[idx].name,
                ok ? "已写入 temp" : "失败", (unsigned long)(millis() - t0));
}

// ============================================================
// ★ 播放设置页 (播放页长按 UP / DN 进入)
// ------------------------------------------------------------
//   ┌────────────────────────────────────────────┐
//   │ (WiFi)(BT) 00:51           3.97V (电池)     │  顶部栏
//   │ 蓝牙               开                       │  ← 关掉蓝牙 = 退出音乐回主界面
//   │ 音量               17/21                    │  ← MID 进音量页, 实时调 + 写 NVS
//   │ 切歌设定           列表循环                  │  ← 播完暂停/列表循环/列表倒序/随机播放
//   │ 主题设定           图片+歌曲信息             │  ← 图片+歌曲信息 / 仅歌曲信息
//   │ 封面灰度           四灰度                    │  ← 抖动 / 四灰度 / 八灰度 / 十六灰度
//   │ 歌词显示           进入 >                   │
//   └────────────────────────────────────────────┘
//   按键: UP/DN 移光标 · MID 切换或进入 · 长按 MID 返回播放页
//
// ★ 2026-10-18: 加了「封面灰度」一行 → 6 行。
//   17px (6*17 = 102, 22..124), 文字基线随之从 +15 提到 +13
//   (主字体是 12px 中文, 行高 17 时上下各留 2~3px, 不挤)。
// ============================================================
#define PSET_ROWS   7
#define PSET_ROW_H  15
#define PSET_Y0     20

enum PSetItem : uint8_t { PSET_BT = 0, PSET_VOL, PSET_CUT, PSET_THEME, PSET_CGREY, PSET_MONO, PSET_LYRIC };

static int g_psetSel = 0;

static void psetRowRect(int i, int16_t& x, int16_t& y, int16_t& w, int16_t& h) {
  x = 4; y = (int16_t)(PSET_Y0 + i * PSET_ROW_H); w = 288; h = PSET_ROW_H;
}

static void psetDrawRow(int i) {
  int16_t x, y, w, h;
  psetRowRect(i, x, y, w, h);
  const bool sel = (i == g_psetSel);

  display.fillRect(x, y, w, h, sel ? C_INK() : C_PAPER());
  const uint16_t bg = sel ? C_INK() : C_PAPER();
  const uint16_t fg = sel ? C_PAPER() : C_INK();

  static const char* names[PSET_ROWS] = { "蓝牙", "音量", "切歌设定", "主题设定", "封面灰度", "声道融合", "歌词显示" };
  styleText(FONT_CN, fg, bg);
  u8g2Fonts.setCursor(x + 4, y + 13);
  TidelUI.smartPrint(names[i]);

  char vb[40];
  switch (i) {
    case PSET_BT:    snprintf(vb, sizeof(vb), "%s", (g_btOn || CTRL[CI_BT].enabled) ? "开" : "关"); break;
    case PSET_VOL:   snprintf(vb, sizeof(vb), "%d/%d", g_volume, VOL_MAX); break;
    case PSET_CUT:   snprintf(vb, sizeof(vb), "%s", cutModeName(g_cutMode)); break;
    case PSET_THEME: snprintf(vb, sizeof(vb), "%s", themeModeName(g_themeMode)); break;
    // ★ 封面灰度: 抖动 / 四灰度 / 八灰度 / 十六灰度
    case PSET_CGREY: snprintf(vb, sizeof(vb), "%s", coverGreyName(g_coverGrey)); break;
    // ★ 声道融合: 左右平均成单声道
    case PSET_MONO:  snprintf(vb, sizeof(vb), "%s", g_monoMix ? "开" : "关"); break;
    default:         snprintf(vb, sizeof(vb), "%s", "进入 >"); break;
  }
  styleText(FONT_CN, fg, bg);
  const int16_t vw = TidelUI.getStrWidth(vb);
  u8g2Fonts.setCursor(x + w - 6 - vw, y + 13);
  TidelUI.smartPrint(vb);
}

static void psetDraw(bool full) {
  // ★ 2026-12-08: 支持整页局刷 (移动选择框时用它, 避免只刷一行把别处刷坏)
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();
    for (int i = 0; i < PSET_ROWS; i++) psetDrawRow(i);
  } while (display.nextPage());
  display.setFullWindow();
}

// 只刷一行 (改完设置用它, 比整屏快得多)
static void psetRefreshRow(int i) {
  int16_t x, y, w, h;
  psetRowRect(i, x, y, w, h);
  display.setPartialWindow(x, y, w, h);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    psetDrawRow(i);
  } while (display.nextPage());
  display.setFullWindow();
}

static void psetEnter() {
  g_psetSel = 0;
  g_screen  = SCR_PLAY_SET;
  psetDraw(true);
  Serial.println("[播放设置] 进入 (UP/DN 选择, MID 切换/进入, 长按 MID 返回)");
}

static void psetExit() {
  g_screen = SCR_MUSIC_PLAY;

  // ★★ 2026-10-18: 改过「封面灰度」也算"需要整屏重绘" ★★
  //   理由: 旧档位的灰阶还留在屏上 (比如原来是八灰度), 不按新档位重刷一遍
  //   就会"设置改了但画面还是旧档位"。这里整屏重画抖动位图做过渡, 再排一次
  //   新档位的封面刷新 (g_playFullAt), 由 musicFullTick() 执行。
  if (g_layoutDirty || g_coverGreyDirty) {
    const bool greyChanged = g_coverGreyDirty;
    // ★ 布局模式变了 → 必须整屏全刷 (局刷盖不掉 4 灰阶封面残影)
    g_layoutDirty    = false;
    g_coverGreyDirty = false;
    lyricReset();                        // 歌词页/竖条按新模式重算
    // ★★ 2026-10-13 修复 ★★ 切回"封面+歌曲信息"模式时, 封面必须在这里补齐。
    //   「仅歌曲信息」**, g_coverDirty 早就被置成 false → 条件为假 → 不解码,
    //   再加上紧接着 g_playFullAt = 0 (认为"刚全刷过"), 3s 后那次灰度刷新也不会
    //   来 → 封面区永远空白, 必须切歌才恢复。
    //   现在统一走 ensureCoverDecoded() (按"缓冲属于哪一首"判断, 不看标志位)。
    g_coverDirty = false;
    ensureCoverDecoded();
    drawMusicPlayFull();
    if (greyChanged) {
      // 只改了灰度档位 → 300ms 后按新档位重刷封面 (真正生效的地方)
      g_playFullAt = millis() + 300;
      Serial.printf("[播放设置] 封面灰度已改 → 稍后按「%s」重刷封面\n",
                    coverGreyName(g_coverGrey));
    } else {
      g_playFullAt = 0;                  // 刚全刷过, 且灰档没变, 不必再排刷新
      Serial.println("[播放设置] 布局模式已切换 → 整屏重绘");
    }
    return;
  }

  redrawNonCover(false);                 // 同模式返回: 只重绘信息区 (顶部栏没变)
  g_playFullAt = millis() + 3000;        // 3s 后照旧做封面灰度刷新
  Serial.println("[播放设置] 返回播放页");
}

static void psetMove(int dir) {
  int s = g_psetSel + dir;
  if (s < 0)            s = PSET_ROWS - 1;
  if (s >= PSET_ROWS)   s = 0;
  if (s == g_psetSel)   return;
  g_psetSel = s;
  // ★ 2026-12-08 按需求: 移动选择框时**整页局刷**, 不再只刷变化的行 ——
  //   局部窗口刷新会把相邻区域的既有内容带脏 (残影/反色), 整页局刷虽然多花
  //   约 0.2s, 但能保证其他部分不被刷坏。同类菜单 (曲库/书库/词库…) 同理。
  psetDraw(false);
}

// ============================================================
// ★★ 自动切回 BLE (2026-10-28 按需求) ★★
// ------------------------------------------------------------
//   仅当 **AutoBLEMode 打开 且 g_musicByBle=true** (本次音频模式由 BLE 翻页器发起)
//   时生效: 关掉经典蓝牙、打开 BLE, 并把 BLUETOOTH 栈重建为**纯 BLE**, 让翻页器
//   立刻可用 (经典栈里没有 BLE 协议栈, 光改开关是连不上翻页器的)。
//   backToMain = 是否顺手退回主界面 (调用点已经在音乐页里, 播放要停)。
//   返回 false = 条件不满足 → 调用方继续走原来的逻辑 (一字未改)。
// ============================================================
static bool autoBleTakeover(const char* why, bool backToMain) {
  if (!AutoBLEMode) return false;
  if (!g_musicByBle) return false;

  Serial.printf("[自动BLE] %s → 关闭经典蓝牙, 打开 BLE\n", why);

  // ① 停音乐 + 断经典链路 (不要再往耳机回连)
  g_playFullAt    = 0;
  g_pendingPlay   = -1;
  ac::stop();
  btReconnectArm(false);
  btOffAndFree("自动 BLE 接管");

  // ② 开关状态 + 持久化 (重启后保持 BT关/BLE开)
  CTRL[CI_BT].enabled  = false;
  CTRL[CI_BLE].enabled = true;
  g_btOn  = false;
  g_bleOn = true;
  prefsSaveBt();
  prefsSaveBle();

  // ③ 重建为纯 BLE 栈 (经典 ↔ BLE 只能拆栈重建; 约 1~2s)
  const bool ok = btGuiStart(true);
  Serial.printf("[自动BLE] 纯 BLE 栈: %s (内部堆 %u)\n", ok ? "已启动" : "启动失败",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  if (ok) {
    // 只回连 BLE 翻页器, 不碰耳机
    g_reconnOnlyBle = true;
    if (btPeerCount(true) > 0) {
      btReconnectArm(true);
      g_reconnNextAt = millis() + 500;
      Serial.printf("[自动BLE] 已武装 BLE 回连 (%d 台翻页器)\n", btPeerCount(true));
    }
  }

  // ④ 回主界面 (显示与 g_screen 保持一致, 绝不"屏幕像主界面、按键还按音乐页")
  if (backToMain) {
    g_screen = SCR_MAIN;
    drawFull();
  }

  g_musicByBle = false;      // 本次已处理完, 别重复触发
  return true;
}

static void psetConfirm() {
  switch (g_psetSel) {
    case PSET_BT: {
      if (g_btOn || CTRL[CI_BT].enabled) {
        // ★★ 2026-10-28 新设定 (AutoBLEMode) ★★
        //   本次音频模式是翻页器发起的 → 关掉经典蓝牙的同时**打开 BLE 并重建纯 BLE 栈**,
        //   翻页器立刻可用。条件不满足时返回 false, 下面就是原来的逻辑 (一字未改)。
        if (autoBleTakeover("播放设置: 关闭蓝牙", true)) break;
        // ★ 关闭经典蓝牙 = 退出音乐, 直接回主界面 (按要求)
        //   注意只关 BT: 按新联动规则, 关 BT **不动** BLE (BLE 可独立工作)。
        Serial.println("[播放设置] 关闭经典蓝牙 → 退出音乐, 返回主界面");
        CTRL[CI_BT].enabled = false;
        g_btOn      = false;
        g_playFullAt  = 0;
        g_pendingPlay = -1;
        ac::stop();                     // 停掉推流
        // ★★ 必须**真的断开链路**, 不能只改开关 ★★
        //   btDisconnect() = A2DP 断开 + 解除自动回连; 否则耳机一直挂在链路上:
        //     · 再进音乐页不用重连就能进选歌页 (用户看到"蓝牙没断");
        //     · 双方射频都保持连接态 → 白耗电。
        btOffAndFree("播放设置关闭经典蓝牙");
        g_screen = SCR_MAIN;
        drawFull();
      } else {
        // ★ 打开 BT → 按联动规则同时带上 BLE (经典 A2DP 走 SBC, 需要 BLE 侧能力)
        CTRL[CI_BT].enabled = true;
        g_btOn = true;
        if (!CTRL[CI_BLE].enabled) {
          CTRL[CI_BLE].enabled = true;
          g_bleOn = true;
        }
        psetRefreshRow(PSET_BT);
        Serial.println("[播放设置] 经典蓝牙已打开 (BLE 同步打开)");
      }
      // ★★ 持久化 (2026-10-14): 上面两个分支都会改蓝牙开关, 一起落盘 ★★
      prefsSaveBt();
      prefsSaveBle();
      Serial.printf("[设置] 蓝牙开关已保存: BT=%s BLE=%s (重启后保持)\n",
                    g_btOn ? "开" : "关", g_bleOn ? "开" : "关");
      break;
    }
    case PSET_VOL:
      volEnter();                       // ★ 跳音量页: 实时调数字音量 + 写 NVS
      break;

    case PSET_CUT:
      g_cutMode = (uint8_t)((g_cutMode + 1) % (CUT_MODE_MAX + 1));
      prefsSaveCut();
      psetRefreshRow(PSET_CUT);
      Serial.printf("[播放设置] 切歌设定 = %s\n", cutModeName(g_cutMode));
      // ★★ 刚切到「随机播放」→ **立即重新生成乱序表** (按需求: 每次打开随机模式都换) ★★
      //   以当前正在放的这首为起点: 游标定位到它, 于是"下一曲"接着新表的后面走,
      //   而且新一轮的第 1 首不会又是它。
      // ★ 2026-10-28: 刚切到「随机播放」→ 新的一轮开始 (清空"本轮已播"位图)。
      //   表也一起重洗: 以当前正在放的这首为起点, 于是"下一曲"接着新表的后面走,
      //   而且新一轮的第 1 首不会又是它。
      if (g_cutMode == CUT_SHUFFLE) {
        randOrderBuild(g_trkSel);
        randPlayedReset(g_trkCount);
        randPlayedMark(g_trkSel);
      }
      break;

    case PSET_THEME:
      g_themeMode = (uint8_t)((g_themeMode + 1) % (THEME_MODE_MAX + 1));
      prefsSaveTheme();
      psetRefreshRow(PSET_THEME);
      g_layoutDirty = true;            // ★ 封面区内容变了 → 返回时整屏重画
      Serial.printf("[播放设置] 主题设定 = %s\n", themeModeName(g_themeMode));
      break;

    case PSET_CGREY:
      // ★ 封面灰度: 抖动 → 四灰度 → 八灰度 → 十六灰度 → 抖动…
      //   改完立刻写 NVS (掉电不丢), 并标脏等返回播放页后按新档位重刷封面。
      g_coverGrey = (uint8_t)((g_coverGrey + 1) % (COVER_GREY_MAX + 1));
      prefsSaveCoverGrey();
      psetRefreshRow(PSET_CGREY);
      g_coverGreyDirty = true;
      Serial.printf("[播放设置] 封面灰度 = %s (已写入 NVS)\n", coverGreyName(g_coverGrey));
      break;

    // ★ 2026-12-08 声道融合: 左右平均成单声道后同时送两只耳
    case PSET_MONO:
      g_monoMix = !g_monoMix;
      prefsSaveMonoMix();
      ac::setMonoMix(g_monoMix);
      psetRefreshRow(PSET_MONO);
      Serial.printf("[播放设置] 声道融合 = %s (已写入 NVS)\n", g_monoMix ? "开" : "关");
      break;

    case PSET_LYRIC:                 // ★ 「歌词显示」= 进入歌词页
    default:
      lyricPageEnter();
      break;
  }
}

// ============================================================
// ★ 播完自动切歌 —— 「切歌设定」的生效点
// ------------------------------------------------------------
//   播完暂停  停在这一首
//   列表循环  自动下一首 (到底回第一首)
//   列表倒序  自动上一首 (倒着放, 到头回最后一首)
//   随机播放  按**隐藏的乱序表**走下一首; 一轮走完自动重新洗牌
// ★ 判据是"上一刻还在播、这一刻 AudioCore 说没在播了"。手动停止 / 退出播放页
//   都不会误触发 (退出后 g_screen 已不是播放页; 挂起起播期间也跳过)。
// ============================================================
static bool g_wasPlaying = false;
static unsigned long g_autoNextAt = 0;   // 判定"播完"后再等 1s 才真正切歌

static void musicEndTick() {
  // ★ 2026-10-24: 播放页和**歌词页**都要自动切歌 (原来只判播放页, 歌词页不切)
  if (g_screen != SCR_MUSIC_PLAY && g_screen != SCR_LYRIC) {
    g_wasPlaying = false;
    g_autoNextAt = 0;
    return;
  }

  // ★ 2026-12-08: 高规格曲目由 AudioCore 自动暂停 (needManualStart), 这里让
  //   GUI 的 g_playing 跟上, 否则控制键还显示"暂停中"却已经停了。
  if (!g_musicOffline && g_playing && ac::needManualStart()) {
    g_playing = false;
    if (g_screen == SCR_MUSIC_PLAY) refreshControls();
  }
  // ★ 2026-12-08 按需求: 超规格曲目等手动开始; 30 秒内没动作 → 自动切下一首
  static unsigned long s_manualWaitAt = 0;
  if (!g_musicOffline && ac::needManualStart()) {
    if (!s_manualWaitAt) {
      s_manualWaitAt = millis() ? millis() : 1;
      Serial.println("[音乐] 超规格曲目待开始 (30s 内无操作 → 自动切歌)");
    } else if (millis() - s_manualWaitAt >= 30000UL) {
      s_manualWaitAt = 0;
      Serial.println("[音乐] 超规格曲目 30s 未开始 → 自动切歌");
      musicPlayStep(+1, true);
      return;
    }
  } else {
    s_manualWaitAt = 0;
  }

  // ★ 离线模式: "播完" = 软件计时到达曲目时长 (无时长信息时按未结束处理)
  //   2026-10-22: 用"剩余 ≤1 秒"判定, 而不是等 elapsed >= duration ——
  //   整数秒计数下最后一秒可能永远跨不过去, 导致播完不自动切歌。
  bool playing;
  if (g_musicOffline) {
    const uint32_t dur = g_info.durationSec;
    const uint32_t el  = offlineElapsedMs() / 1000;
    playing = g_playing && !g_offPaused && (dur == 0 || el + 1 < dur);
  } else {
    playing = ac::isPlaying();
  }
  if (g_pendingPlay >= 0) { g_wasPlaying = playing; return; }

  // ★★ 2026-10-27: 切歌瞬态不是"播完" ★★
  //   musicPlayOpen() 先 ac::stopSync() 把上一首真停掉, 新歌的 ac::play() 又是异步的:
  //   从停掉到解码任务 srcOpen 成功之间 isPlaying() 恒为 false。歌词页的挂起窗口是
  //   0ms (立刻起播), 于是同一轮里的 musicEndTick() 就采到这个 false, 把"换歌中"
  //   判成"这一首放完了" → 1 秒后又跳一首 (用户看到的就是"没播就自动下一曲")。
  //   窗口内一律否决, 并把 g_autoNextAt 清掉 (真播完不可能在窗口内"又出声")。
  if (g_musicSwitchAt &&
      (unsigned long)(millis() - g_musicSwitchAt) < MUSIC_SWITCH_GRACE_MS) {
    if (g_autoNextAt) {
      Serial.println("[音乐] 切歌窗口内 → 撤销上一次「播完」判定");
      g_autoNextAt = 0;
    }
    g_wasPlaying = playing;
    return;
  }

  // ★★ 2026-10-27: 又检测到在播 → 之前那次"播完"是误判, 立刻撤销定时器 ★★
  //   真播完时 isPlaying() 会一直是 false, 所以这里不会误撤正常的自动切歌。
  if (g_autoNextAt && playing) {
    Serial.println("[音乐] 又检测到在播 → 撤销误判的「播完」");
    g_autoNextAt = 0;
  }

  if (g_wasPlaying && !playing && g_trkCount > 0 && g_autoNextAt == 0) {
    // ★ 2026-10-24 按需求: 判到"播完"后再等 1 秒才切歌, 避免最后一点没播出来
    g_autoNextAt = millis() + 1000;
    Serial.println("[音乐] 一曲结束 → 1 秒后自动切歌");
  }

  if (g_autoNextAt && (int32_t)(millis() - g_autoNextAt) >= 0) {
    g_autoNextAt = 0;
    Serial.printf("[音乐] 自动切歌 → 按「%s」处理\n", cutModeName(g_cutMode));
    switch (g_cutMode) {
      case CUT_PAUSE:
        Serial.println("[音乐] 播完暂停");
        break;

      case CUT_REVERSE:
        musicPlayStep(-1, true);     // ★ 自动切歌: 不等 1s
        break;

      case CUT_SHUFFLE:
        // ★ 2026-10-15: 改成"按隐藏乱序表走"。
        //   一轮之内也听不全所有歌。现在直接复用切歌那条路 (randStepIdx)。
        musicPlayStep(+1, true);     // ★ 自动切歌: 不等 1s
        break;

      default:                                           // CUT_LOOP
        musicPlayStep(+1, true);     // ★ 自动切歌: 不等 1s
        break;
    }
  }
  g_wasPlaying = playing;
}

// ============================================================
// 时间灰度 (八 / 十六级) —— 双平面 + 动态 LUT 多轮驱动
// ------------------------------------------------------------
// 参照 antirez/uc8151_micropython 的思路: **不用空间抖动**, 而是把灰度分成若干
// 级别, 靠"多轮驱动 + 每轮换一张 LUT"累积出灰; 每轮结束**断电**让像素在
// 无电场下稳定, 下一轮再驱动。每个像素被驱动的总帧数 ∝ 它的灰度级别
// → 得到真正的多级灰, 而不是网点。
//
// 平面编码 (位 1 = 黑):
//     prev 平面 → 0x10, cur 平面 → 0x13
//     (0,0) WW 本轮不碰     | (1,1) BB 驱动 bb 帧
//     (0,1) WB 驱动 wb 帧   | (1,0) BW 帧数 0, 完全不驱动
//   —— 纯白(级别 0)永不进入被驱动槽, 因此不会"越刷越黑"。
//   本文件只用 BB 槽 (其余槽都下发 0 帧): 一轮里"驱动 / 不驱动"两态,
//   轮次表由 greyPlanBuild() 按二进制位权算出, 见 greyRenderTime()。
//
// 面板坐标 (128x296, 对应 display rotation 3):
//     px = y           (屏幕 y   → 面板 x)
//     py = 295 - x     (屏幕 x 反向 → 面板 y)
// ============================================================
#define GREY_W            128
#define GREY_H            296
#define GREY_PLANE_BYTES  (GREY_W * GREY_H / 8)      // 4736 字节/平面

// ★★ 内存 (2026-10-13 修复) ★★
//   下面三块原来是**静态数组**, 合计 56832 字节, 从开机起就一直占着内部 RAM:
//       g_grayFull   296*128        = 37888
//       g_greyPlane  2*128*296/8    =  9472
//       g_grey2bpp   128*296/4      =  9472
//   ESP32 的内部 RAM 正是 Bluedroid 建链 (A2DP/AVRCP 要 malloc hash_map) 与
//   封面解码 (TJpgDec 工作区) 的必争资源: 内部堆一紧, A2DP 建链就可能断言重启、
//   封面解码就会静默失败 (屏幕上表现为"进入播放页没有封面")。
//   现在改成**惰性 PSRAM 分配**: 只有真的要用八/十六灰度时才去 PSRAM 要,
//   平时的抖动 / 四灰度两档完全不碰这三块缓冲 (零占用)。
#define GREY_FULL_BYTES   (296u * 128u)                 // 全屏灰度 (屏幕坐标)
#define GREY_2BPP_BYTES   ((size_t)GREY_W * GREY_H / 4u)

static uint8_t* g_grayFull  = nullptr;                 // 全屏灰度 (屏幕坐标)
static uint8_t* g_greyPlane = nullptr;                 // 双平面 (面板坐标)
static uint8_t* g_grey2bpp  = nullptr;                 // 4G 全白底用

static bool greyBufEnsure() {
  if (g_grayFull && g_greyPlane && g_grey2bpp) return true;
  if (!g_grayFull)  g_grayFull  = (uint8_t*)heap_caps_malloc(GREY_FULL_BYTES, MALLOC_CAP_SPIRAM);
  if (!g_greyPlane) g_greyPlane = (uint8_t*)heap_caps_malloc(2 * GREY_PLANE_BYTES, MALLOC_CAP_SPIRAM);
  if (!g_grey2bpp)  g_grey2bpp  = (uint8_t*)heap_caps_malloc(GREY_2BPP_BYTES, MALLOC_CAP_SPIRAM);
  if (!g_grayFull || !g_greyPlane || !g_grey2bpp) {
    Serial.println("[灰度] ✗ 16 级灰度缓冲分配失败 (PSRAM 不足), 放弃本次灰度刷新");
    return false;
  }
  Serial.printf("[灰度] 16 级灰度缓冲: PSRAM %u 字节 (不再占内部 RAM)\n",
                (unsigned)(GREY_FULL_BYTES + 2 * GREY_PLANE_BYTES + GREY_2BPP_BYTES));
  return true;
}

// ★★ 释放三块灰度大缓冲 (2026-10-19 按需求新增) ★★
// ------------------------------------------------------------
//   三块合计 56832 字节 PSRAM。以前只有"惰性分配"、**没有释放** —— 用过一次
//   图库或封面灰度就一直占着, 直到重启。而本机 PSRAM 要同时喂音频预读(2MB)/
//   阅读正文(MB 级); 拿不到 PSRAM 的模块会退回内部堆, 内部堆一紧, 蓝牙建链与
//   扫描就容易失败 (用户实测现象: 看过图片后蓝牙扫不到设备 / 不好连)。
//   现在: 离开图库、或离开音乐上下文时全部还回去; 下次要用再惰性申请 (毫秒级)。
//   ★ 只是还内存, 不动屏幕内容: 屏上已有的灰阶/黑白画面上屏后与这些缓冲无关。
static void greyBufRelease() {
  if (!g_grayFull && !g_greyPlane && !g_grey2bpp) return;
  if (g_grayFull)  { free(g_grayFull);  g_grayFull  = nullptr; }
  if (g_greyPlane) { free(g_greyPlane); g_greyPlane = nullptr; }
  if (g_grey2bpp)  { free(g_grey2bpp);  g_grey2bpp  = nullptr; }
  Serial.printf("[灰度] 释放灰度缓冲 → PSRAM 空闲 %u 字节 / 内部堆 %u 字节\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

// 把封面灰度铺进全屏灰度缓冲 (其余填纸张底色, 与 greyRender4() 保持一致)
static void greyCompose() {
  if (!greyBufEnsure()) return;
  memset(g_grayFull, g_darkMode ? 0 : 255, GREY_FULL_BYTES);
  for (int y = 0; y < COVER_H; y++) {
    const int sy = COVER_Y + y;
    if (sy < 0 || sy >= 128) continue;
    for (int x = 0; x < COVER_W; x++) {
      const int sx = COVER_X + x;
      if (sx < 0 || sx >= 296) continue;
      g_grayFull[sy * 296 + sx] = g_coverGray[y * COVER_W + x];
    }
  }
}

// ============================================================
// ★★ 时间灰度 (八灰度 / 十六灰度) —— 移植自 modules/EPDTest/main.cpp ★★
// ------------------------------------------------------------
// 阶梯方案, 实测各档只差一两帧 → 高档糊成一片、整体偏灰。这里换成 EPDTest
// 里在实机上调好的**二进制位权**方案:
//
//   UC8151D 一轮刷新里, 一个像素只有两种下场:
//       (0,0) → 0x24 WW 槽, 不驱动   |   (1,1) → 0x21 BB 槽, 驱动 N 帧
//   而一轮里的 N 对**所有被驱动的像素必须是同一个值**, 所以 R 轮之后一个像素的
//   "总驱动量"只能是 R 个轮时长的子集和, 最多 2^R 种取值
//       → N 个灰阶要求 R ≥ ceil(log2(N))
//   最优解就是二进制权重: 第 r 轮时长 = 标定表里的 CAL_T[1<<r], 级别 L 的编码
//   取 L 的二进制位 (第 r 位为 1 → 该轮驱动 L):
//       → L 的总驱动量 = CAL_T[L]: 线性、单调、无并级
//       → 8 级 3 轮 (1×2×4×) / 16 级 4 轮 (1×2×4×8×)
//
//   标定表 (面板响应实测 ~44 帧到纯黑):
//       8  级 3 轮, 权重 [6,13,25]   → 各级 0,6,13,19,25,31,38,44
//       16 级 4 轮, 权重 [3,6,12,24] → 各级 0,3,6,9,…,42,45 (严格等差 3)
//
// ★★ 最深档总驱动量: 八灰度 28 帧 / 十六灰度 22 帧 ★★
//   对应 EPDTest 里的 `maxtotal` 命令 (两档分开给, 不是同一个值):
//       8  级 → 帧数 [4, 8, 16]  → 各级 0,4,8,12,16,20,24,28 (完美等差 4)
//       16 级 → 帧数 [1, 3, 6, 12] → 各级 0,1,3,4,6,7,9,10,12,13,15,16,18,19,21,22
//   两档都严格单调递增。帧数按"四舍五入"缩放, 所以最深档刚好等于上表的值。
//   要整体调深浅就改这两个数 (调小更浅更快)。
//
// ★ 起点必须是**确定的白**: 灰度是靠"把白推黑"累积出来的, 起点若是上一屏的
//   灰/黑, 高档会直接糊黑、低档发灰。所以开刷之前先用 4G 寄存器 LUT 刷一次
//   全白 (与 greyRender4Core 同一条通路, 首次与后续行为一致)。
// ★ 每轮结束断电, 让中间态像素在无电场下稳定 (对齐 antirez 的做法)。
// ★★ 全部刷完必须调 endGreyMode() ★★ 否则驱动停在"寄存器灰度 LUT"状态,
//   之后补画顶部栏/歌曲信息的那次局刷会失效, 并且越刷越脏 (原因见驱动的说明)。
// ============================================================
static const int GREY_MAXTOTAL_8  = 28;   // ★ 八灰度 maxtotal 28
static const int GREY_MAXTOTAL_16 = 22;   // ★ 十六灰度 maxtotal 22

// ★ 白起点用的 4G LUT 帧数倍率 (与 greyRender4Core 同一档)
//   这是时间灰度里**最耗时**的一步: ×6 会把 4G 表的帧数放大到 255 上限,
//   实测一次全白刷新约 6s (整次十六灰度约 9.5s, 其中 6s 花在这里)。
//   嫌慢可以调小 (如 3 → 约 3s), 代价是白底可能不够白、灰阶整体显浅。
static const int GREY_WHITE_SCALE = 6;

static const int CAL_N16 = 16;
static const int CAL_T16[CAL_N16] = { 0, 3, 6, 9, 12, 15, 18, 21, 24, 27, 30, 33, 36, 39, 42, 45 };
static const int CAL_N8  = 8;
static const int CAL_T8[CAL_N8]   = { 0, 6, 13, 19, 25, 31, 38, 44 };

#define GREY_MAX_ROUNDS  4               // 16 级要 4 轮 (8 级 3 轮)

struct GreyPlan {
  int     rounds;
  uint8_t frames[GREY_MAX_ROUNDS];
};

// 轮次表: 第 r 轮帧数 = 标定表里 2^r 那一档, 再按最深档目标 (28 / 22) 整体缩放
static void greyPlanBuild(int N, GreyPlan& plan) {
  int rounds = 0;
  for (int t = N - 1; t > 0; t >>= 1) rounds++;        // ceil(log2(N))
  if (rounds < 1)               rounds = 1;
  if (rounds > GREY_MAX_ROUNDS) rounds = GREY_MAX_ROUNDS;

  const bool is8 = (N == CAL_N8);
  const int* cal = is8 ? CAL_T8 : CAL_T16;
  const int  den = cal[N - 1] ? cal[N - 1] : 1;         // 表内最深档 (44 / 45)
  const int  top = is8 ? GREY_MAXTOTAL_8 : GREY_MAXTOTAL_16;
  plan.rounds = rounds;
  for (int r = 0; r < rounds; r++) {
    // ★ 四舍五入 (+den/2): 这样最深档 = 各轮之和 正好等于 top
    //   (8 级 4+8+16 = 28, 16 级 1+3+6+12 = 22); 截断会普遍偏小 2~3 帧。
    int f = (int)(((long)cal[1 << r] * top + den / 2) / den);
    if (f < 1)   f = 1;                                // 0 帧 = 该轮完全不驱动
    if (f > 255) f = 255;                              // LUT 帧数字节只到 255
    plan.frames[r] = (uint8_t)f;
  }
}

static void greyRender4Core(const uint8_t* src, int dx, int dy, int sw, int sh);

// 时间灰度多轮刷新: 直接拿**已经填好的** g_grayFull 出图 (N = 8 或 16)
//   ★ 调用方必须先准备好 g_grayFull:
//       · 音乐封面 → greyCompose()      (见下面的 greyRenderTime 包装)
//       · 图库图片 → galDecode 直接写满整屏
static void greyRenderTimeBuf(int N, bool whiteFirst) {
  if (!greyBufEnsure()) return;                  // ★ 惰性 PSRAM 分配 (见上方说明)
  if (N != CAL_N8 && N != CAL_N16) return;

  // ★ T94 目前只支持 4 灰度：8/16 级时间灰度先整屏量化成 4 灰度输出。
  //   （T5D 继续走原来的多轮时间灰度；这里只影响 T94 选屏时的结果）
  if (epdIsT94()) {
    Serial.printf("[灰度] T94 暂不支持 %d 级时间灰度 → 按 4 灰度输出\n", N);
    greyRender4Core(g_grayFull, 0, 0, 296, 128);
    return;
  }

  GreyPlan plan;
  greyPlanBuild(N, plan);

  // ② 建立确定的白起点 (4G 寄存器 LUT 全白刷一次)
  //    ★ 2026-12-16: 图库设置可关闭它 (whiteFirst=false) —— 省掉这一步 (约 6s), 直接灰度
  if (whiteFirst) {
    epdGrey.setBorderBlack(g_darkMode);   // _Init_4G 会重写 CDI, 边框跟着主题走
    epdGrey.setGreyScale((uint8_t)GREY_WHITE_SCALE);   // 见 GREY_WHITE_SCALE 的说明
    memset(g_grey2bpp, 0xFF, GREY_2BPP_BYTES);
    epdGrey.writeImage_4G(g_grey2bpp, 2, 0, 0, GREY_W, GREY_H);
    epdGrey.refreshGrey();
    epdGrey.powerOff();
  } else {
    Serial.println("[灰度] 跳过白起点 (图库设置: 强刷白 关)");
  }

  Serial.printf("[灰度] %d 级时间灰度: %d 轮, 帧数 =", N, plan.rounds);
  for (int r = 0; r < plan.rounds; r++) Serial.printf(" %u", (unsigned)plan.frames[r]);
  Serial.println();

  uint8_t* prev = g_greyPlane;
  uint8_t* cur  = g_greyPlane + GREY_PLANE_BYTES;

  // ③ 逐轮: 只把"本级二进制位命中本轮"的像素放进 BB 槽 (其余槽 0 帧不动)
  for (int r = 0; r < plan.rounds; r++) {
    memset(prev, 0, GREY_PLANE_BYTES);
    memset(cur,  0, GREY_PLANE_BYTES);

    int driven = 0;
    for (int y = 0; y < 128; y++) {
      for (int x = 0; x < 296; x++) {
        const int v = g_grayFull[y * 296 + x];
        // ★★ 级别映射: 纯白不驱动; 其余**一律往黑推一阶** (2026-10-18 按需求) ★★
        //   现在非白像素落在 1..N-1:
        //       v=255 (纯白) → 0  (永不驱动, 停在 4G 白起点)
        //       v=0   (纯黑) → N-1 (各级全驱动 → 总驱动量最大)
        //       其余        → 1..N-1 线性分布 (四舍五入)
        //   代价: 可用级别从 N 收到 N-1 级 (最浅那一级让给了"几乎白"),
        //         换来整幅灰度整体加深一档。
        const int L = (v >= 255) ? 0
                                 : 1 + ((255 - v) * (N - 2) + 127) / 255;
        if (L <= 0) continue;                         // 纯白永不驱动, 停在起点白
        if (L >= N) continue;
        if (((L >> r) & 1) == 0) continue;            // 该级本轮不驱动
        const int     px  = y;                        // 屏幕 → 面板 (rotation 3)
        const int     py  = 295 - x;
        const int     bi  = py * (GREY_W / 8) + (px >> 3);
        const uint8_t bit = (uint8_t)(0x80 >> (px & 7));
        prev[bi] |= bit;                              // (1,1) → BB 槽 0x21
        cur[bi]  |= bit;
        driven++;
      }
    }

    epdGrey.writeGreyPlanes(prev, cur);
    // 只给 BB 槽帧数, 其余槽 0 帧 → 未被选中的像素本轮完全不动
    epdGrey.setGreyLUT(0 /*ww*/, plan.frames[r] /*bb*/, 0 /*wb*/, 0 /*bw*/, 0 /*vcom*/);
    epdGrey.refreshGrey();
    epdGrey.powerOff();                          // ★ 每轮断电, 稳定中间态像素
    Serial.printf("[灰度]   第 %d/%d 轮: 帧数=%u 驱动像素=%d\n",
                  r + 1, plan.rounds, (unsigned)plan.frames[r], driven);
    esp_task_wdt_reset();                             // 多轮刷新期间喂看门狗
  }

  // ④ 打印各级总驱动量, 便于核对单调性 (应严格递增)
  Serial.print("[灰度] 各级总驱动量 =");
  for (int L = 1; L < N; L++) {
    int sum = 0;
    for (int r = 0; r < plan.rounds; r++)
      if ((L >> r) & 1) sum += plan.frames[r];
    Serial.printf(" %d", sum);
  }
  Serial.println();

  // ⑤ ★★ 退出灰度模式 (关键) ★★
  //   灰度通道把 PSR 设成 0xbf + 寄存器灰度 LUT, 并把驱动的 _using_partial_mode
  //   置成 true; 不复位的话, 紧接着 redrawNonCover() 那次"补画顶部栏/歌曲信息"
  //   的局刷不会重新 _Init_Part(), 于是拿着灰度 LUT 去刷黑白:
  //   新内容画不上、旧内容擦不掉 → 歌曲信息不更新, 而且每刷一次叠一层残影
  //   → 屏幕随时间越来越脏。endGreyMode() 内含断电 + 复位标志。
  epdGrey.endGreyMode();

  // ⑥ ★★ 把双平面 (0x10/0x13) 重置成"全白", 但不刷新屏幕 ★★
  //   第二个坑: 灰度是按"多轮驱动"累积出来的, 而 0x10(旧平面) 里存的是
  //   **最后一轮的驱动位图**, 与屏上的实际灰态完全对不上。1bit 局刷按
  //   (旧,新) 组合查 LUT, 于是出现 (0,0)=WW 的像素 —— "不驱动":
  //       屏上是灰、目标是白 → 永远擦不掉 (这就是"越用越脏"的来源)。
  //   把两个平面都写成全白后, 局刷窗口内每个像素都变成 (旧=1, 新):
  //       新=1 → (1,1) BB 驱动 | 新=0 → (1,0) BW 驱动
  //   → 目标内容一定刷得上去, 底下的灰度也被强驱动推干净。
  //   (这一步只写控制器 RAM, 不 refresh, 屏幕内容不变; 代价约 20ms)
  memset(g_grey2bpp, 0xFF, GREY_2BPP_BYTES);   // 前 4736 字节即 1bpp 全白
  epdGrey.writeImageForFullRefresh(g_grey2bpp, 0, 0, GREY_W, GREY_H);

  g_screenHasGrey = true;      // 屏幕上有灰阶了 → 之后离开本页要先清残影
}

// 便捷包装 (音乐播放页用): 先把封面区铺进 g_grayFull, 再走时间灰度
static void greyRenderTime(int N) {
  greyCompose();
  greyRenderTimeBuf(N, true);
}

// 时间灰度是整屏重刷, 封面以外的内容要补画回来
// withTopBar: 是否连顶部栏一起重画。
//   · 切歌 / 从设置页返回 → false: 顶部栏内容没变, 少刷一块就少一次 1230ms 局刷
//   · 灰度整屏刷新之后   → true : 顶部栏被灰度图覆盖掉了, 必须补画
static void redrawNonCover(bool withTopBar) {
  // ★ 电压待刷 → 顺手把顶栏一起重画: 反正这次都要局刷, 多画一条顶栏不额外花时间,
  //   却省掉了"电压到 30s 再单独局刷一次"(见 BAT_AREA 的说明)。
  if (g_batNeedsPaint) withTopBar = true;

  if (withTopBar) {
    display.setPartialWindow(0, 0, 296, 20);        // 顶部栏
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      drawMusicTopBar();
    } while (display.nextPage());
  }

  display.setPartialWindow(106, 20, 190, 108);     // 右侧信息 + 控制键
                                                   // (封面右缘 101, 从 106 起不碰封面)
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawMusicInfo();
    drawMusicControls();
  } while (display.nextPage());

  display.setFullWindow();
}

// 灰度浓度 (驱动时间缩放): 25 / 50 / 75 / 100 / 125 (%)
// ★ 越小整屏越白 —— 白底发灰就往下调, 发黑就往上调。
#define MUSIC_GREY_DENSITY  25

// ============================================================
// 4 级硬件灰度封面 (GxEPD2 的 4G 通道, 一次刷新出图)
// ------------------------------------------------------------
// ★ 这就是播放设置里「封面灰度 = 四灰度」那一档的实现。
//   量化: g = (v*3 + 127) / 255  →  0(黑) 1(深灰) 2(浅灰) 3(白)
//   面板映射 (rotation 3): px = y, py = 295 - x
//   2bpp, 每行 32 字节, 每字节 4 像素高位在前
//
// ★ 曾经"白推不白"的根因不在灰度算法, 而在**驱动 LUT 的帧数倍率**:
//   GxEPD2 的 4G LUT 表帧数偏小 → 驱动时长不足 → 白底只能推到浅灰。
//   实测倍率 4 最佳 (×2 有改善 / ×6·×8 过驱出颗粒感)。
//   修复位置: lib/GxEPD2/src/epd/GxEPD2_290_T5.cpp 的 _Init_4G(),
//   由 _greyScale 控制; 本文件在调用前 setGreyScale(6)。
//   _Init_4G() 首次从黑白切入灰度时会先 OTP 全刷白清残影 (约 3.5s)。
//   整屏刷完仍需补画封面以外的内容 (redrawNonCover)。
// ============================================================
static void greyRender4Core(const uint8_t* src, int dx, int dy, int sw, int sh) {
  // ★ 9472 字节 → PSRAM: 内部 RAM 要留给蓝牙栈 (A2DP 建链时 Bluedroid 要 malloc)。
  static uint8_t* buf = nullptr;
  const size_t    LEN = 128 * 296 / 4;      // 面板坐标 2bpp
  if (!buf) {
    buf = (uint8_t*)heap_caps_malloc(LEN, MALLOC_CAP_SPIRAM);
    if (!buf) buf = (uint8_t*)malloc(LEN);
    if (!buf) { Serial.println("[灰度] ✗ 面板缓冲分配失败"); return; }
  }

  // ---- 1. 组装灰度: 源区域取实际值, 其余填**纸张底色** ----
  // ★ 底色必须跟随 DarkMode (暗色 = 0x00 黑):
  //   整屏 4G 刷新会把面板全部写成这张灰度图, 而调用方只补画它自己关心的区域,
  //   四周那圈窄边 (左 3px / 右 3px / 下 4px) **不在补画窗口内**, 颜色全靠这里。
  memset(buf, g_darkMode ? 0x00 : 0xFF, LEN);
  if (src) {
    for (int sy = 0; sy < sh; sy++) {
      const int y = dy + sy;
      if (y < 0 || y >= 128) continue;
      for (int sx = 0; sx < sw; sx++) {
        const int x = dx + sx;
        if (x < 0 || x >= 296) continue;

        const uint8_t v = src[(size_t)sy * sw + sx];                  // 0=黑 255=白
        const uint8_t g = (uint8_t)(((uint32_t)v * 3 + 127) / 255);   // 0..3, 3=白

        const int px    = y;                    // 屏幕 → 面板 (rotation 3)
        const int py    = 295 - x;
        const int idx   = py * 32 + (px >> 2);
        const int shift = 6 - (px & 3) * 2;
        buf[idx] = (uint8_t)((buf[idx] & ~(0x03 << shift)) | (g << shift));
      }
    }
  }

  // ---- 2. 交给 GxEPD2 的 4G 通道一次性刷出 (整屏) ----
  // ★ 灰度刷新会重写 CDI(0x50), 所以边框颜色必须在这里再声明一次,
  //   否则暗色模式下边框会从黑变回白 (与灰度的纸张底色打架)。
  epdGrey.setBorderBlack(g_darkMode);
  epdGrey.setGreyScale(6);      // LUT 帧数 ×6 (×1 白推不白; ×4 仍略灰)
  epdGrey.writeImage_4G(buf, 2, 0, 0, GREY_W, GREY_H);
  epdGrey.refreshGrey();
  // ★★ 退出灰度 (2026-10-18): 复位驱动状态 (内含断电)。
  //   顶部栏/歌曲信息的局刷会继续用 4G 灰度 LUT, 波形不对 → 内容刷不准 + 残影累积。
  epdGrey.endGreyMode();
  // ★ 再把双平面重置成"全白"(不刷新屏幕), 让之后的 1bit 局刷把窗口内每个像素
  //   都驱动一遍 —— 否则 0x10 里残留的灰度编码会让 (0,0)=WW 的像素永远擦不掉。
  //   buf 是 2bpp 缓冲 (9472 B), 前 128*296/8 = 4736 B 当 1bpp 全白正好够用。
  memset(buf, 0xFF, (size_t)GREY_W * GREY_H / 8u);
  epdGrey.writeImageForFullRefresh(buf, 0, 0, GREY_W, GREY_H);
  g_screenHasGrey = true;            // 屏幕上有灰阶了 → 之后离开本页要先清残影
}

static void greyRender4() {
  greyRender4Core(g_coverGray, COVER_X, COVER_Y, COVER_W, COVER_H);
}

// ============================================================
// ★★ 图库 (2026-10-18 新增) ★★
// ------------------------------------------------------------
//   入口: 主界面光标停在「图库」上按 MID
//
//   列表页: 扫描 /Picture 下的 jpg/jpeg/png/bmp (样式参考曲库)
//           UP/DN 移动 · 长按 UP/DN 翻页 · MID 打开 · 长按 MID 进设置
//   查看页: 图片等比缩放铺满屏幕 (contain, 居中留白, 不裁剪)
//           UP/DN 短按旋转 90° · MID 短按重新刷新 · 长按 MID 返回列表
//   设置页: 长按 MID 从列表页进入, 两项:
//           · 设为封面 —— 全局只能有一张。设了之后自动休眠时屏幕显示这张图
//             而不是时钟界面, 并且**关闭每分钟的定时唤醒** (静止图片不用刷)。
//           · 灰度模式 —— 抖动 / 四灰度 / 八灰度 / 十六灰度 (全局, NVS ggrey),
//             只作用于图库图片, 与播放页的「封面灰度」互不影响。
//
//   刷新节奏 (与播放页封面同一套):
//     解码 → 先出**抖动网点**预览 (1bit 全刷, 快) → 2s 后按档位做整屏灰度
//     灰度模式=抖动 时只出 4x4 细网点, 不进灰度通道。
// ============================================================
#define GAL_LIST_X     4
#define GAL_LIST_Y     22
#define GAL_LIST_W     288
#define GAL_ROW_H      20
#define GAL_ROWS       5           // 列表可见行数
#define GAL_VIEW_PREVIEW_MS 2000UL // 预览上屏后多久做整屏灰度

#define GSET_ROWS      5           // 设为封面 / 灰度模式 / 对比度 / 强刷白 / 返回主屏幕
#define GSET_ROW_H     16
#define GSET_Y0        22

// 设置页条目下标
enum GSetItem : uint8_t { GSET_WALL = 0, GSET_GREY, GSET_CONTRAST, GSET_WHITE, GSET_BACK };

static int           g_galSel    = 0;   // 列表光标
static int           g_galTop    = 0;   // 列表滚动起点
static int           g_galRot    = 0;   // 查看页旋转 (0..3 → 0/90/180/270)
static unsigned long g_galFullAt = 0;   // 计划做整屏灰度的时刻 (0=无)
static int           g_gsetSel   = 0;   // 设置页光标

// ---- 清灰度残影: 只在屏上真的有灰阶时做 (一次 OTP 强刷约 3.5s) ----
static void galClearGreyGhost() {
  if (!g_screenHasGrey) return;
  Serial.println("[图库] 强刷白清灰度残影");
  epdGrey.setBorderBlack(g_darkMode);
  epdGrey.clearScreenStrong(0xFF);
  g_screenHasGrey = false;
}

// ==================== 列表页 ====================
static void galDrawRow(int row, int idx) {
  const int16_t  y   = GAL_LIST_Y + row * GAL_ROW_H;
  const bool     sel = (idx == g_galSel);
  const uint16_t fg  = sel ? C_PAPER() : C_INK();
  const uint16_t bg  = sel ? C_INK()   : C_PAPER();

  display.fillRect(GAL_LIST_X, y, GAL_LIST_W, GAL_ROW_H, bg);
  if (sel) display.drawRect(GAL_LIST_X, y, GAL_LIST_W, GAL_ROW_H, C_INK());

  // ★ 16x16 图片图标 (Image_StyleA_16): 行高 20 → 按 y+2 垂直居中
  display.drawBitmap(GAL_LIST_X + 2, y + 2, Image_StyleA_16, 16, 16, fg);

  // 文件名 (含扩展名)
  styleText(FONT_CN, fg, bg);
  char buf[48];
  musicFitText(g_gal[idx].name, buf, sizeof(buf), GAL_LIST_W - 22 - 46);
  u8g2Fonts.setCursor(GAL_LIST_X + 22, y + 14);
  TidelUI.smartPrint(buf);

  // 右侧: 是休眠锁屏图就写「锁屏」, 否则写格式
  const bool isWall = (g_wallPath[0] && !strcmp(g_gal[idx].path, g_wallPath));
  char rb[16];
  if (isWall) snprintf(rb, sizeof(rb), "锁屏");
  else        snprintf(rb, sizeof(rb), "%s",
                      galFmtOf(g_gal[idx].name) ? galFmtOf(g_gal[idx].name) : "--");
  styleText(FONT_CN, fg, bg);
  const int16_t fw = TidelUI.getStrWidth(rb);
  u8g2Fonts.setCursor(GAL_LIST_X + GAL_LIST_W - 6 - fw, y + 14);
  TidelUI.smartPrint(rb);
}

// ============================================================
// ★ 长列表滚动刷新策略 (2026-10-21 按需求, 以后长列表统一沿用)
// ------------------------------------------------------------
//   前 4 页滚动走**局刷**, 第 5 页做一次**全刷**清残影。
//   计数按"翻页次数"累加 (类似路程, 不看去向):
//     上翻 1 次 + 下翻 1 次 = 2 页。
//   每个列表一个独立计数器, 进入页面时清零。
//   当前使用: 曲库(独立实现) / 图库 / 词库 / 蓝牙设备 / 回连管理。
// ============================================================
static int g_stepGallery = 0;     // 图库列表
static int g_stepWordLib = 0;     // 词库列表 (WordCardUI 使用)
static int g_stepBtList  = 0;     // 蓝牙设备列表
static int g_stepPeerLst = 0;     // 回连设备管理列表

// 返回 true = 这一次滚动应做全刷 (计数到达 5, 并归零)
static bool listStepShouldFull(int& counter) {
  counter++;
  if (counter >= 5) { counter = 0; return true; }
  return false;
}

static void galDrawList() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawCtrlTopBar();

    if (g_galCount == 0) {
      styleText(FONT_CN, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(20, 56);
      TidelUI.smartPrint("SD 卡未找到图片");
      u8g2Fonts.setCursor(20, 78);
      TidelUI.smartPrint("请放入 jpg / png / bmp 到 /Picture");
      u8g2Fonts.setCursor(20, 104);
      TidelUI.smartPrint("长按 MID 返回主界面");
    } else {
      for (int i = 0; i < GAL_ROWS; i++) {
        const int idx = g_galTop + i;
        if (idx >= g_galCount) break;
        galDrawRow(i, idx);
      }
      // ★ 右侧 1px 分页滚动条 (超过一屏才画)
      drawPageScrollbar(GAL_LIST_Y, (int16_t)(GAL_ROWS * GAL_ROW_H),
                        g_galTop, g_galCount, GAL_ROWS);
    }
  } while (display.nextPage());
}

// 局刷整页图库列表 (含滚动条), 顶栏不动
static void galDrawListPage() {
  display.setPartialWindow(GAL_LIST_X, GAL_LIST_Y,
                           (int16_t)(296 - GAL_LIST_X),
                           (int16_t)(GAL_ROWS * GAL_ROW_H));
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = 0; i < GAL_ROWS; i++) {
      const int idx = g_galTop + i;
      if (idx >= g_galCount) break;
      galDrawRow(i, idx);
    }
    drawPageScrollbar(GAL_LIST_Y, (int16_t)(GAL_ROWS * GAL_ROW_H),
                      g_galTop, g_galCount, GAL_ROWS);
  } while (display.nextPage());
  display.setFullWindow();
}

// 移动列表光标: 越界/换页时整屏重绘, 否则只刷受影响的区间
static void galListSetSel(int sel, bool animate) {
  if (g_galCount <= 0) return;
  if (sel < 0) sel = g_galCount - 1;
  if (sel >= g_galCount) sel = 0;

  const int oldSel = g_galSel;
  const int oldTop = g_galTop;
  g_galSel = sel;

  // 页对齐 (与曲库一致: 末页不足一整屏时顶部对齐到末尾)
  int top = (g_galSel / GAL_ROWS) * GAL_ROWS;
  const int maxTop = (g_galCount > GAL_ROWS) ? (g_galCount - GAL_ROWS) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  g_galTop = top;

  if (!animate) { galDrawList(); return; }

  // ★ 滚动一屏 → 按"翻页次数"计数: 1~4 页局刷, 第 5 页全刷
  if (oldTop != g_galTop) {
    if (listStepShouldFull(g_stepGallery)) galDrawList();
    else                                   galDrawListPage();
    return;
  }
  if (oldSel == g_galSel) return;

  const int r1 = oldSel - g_galTop;
  const int r2 = g_galSel - g_galTop;
  const int y1 = GAL_LIST_Y + min(r1, r2) * GAL_ROW_H;
  const int y2 = GAL_LIST_Y + (max(r1, r2) + 1) * GAL_ROW_H;

  display.setPartialWindow(GAL_LIST_X, y1, GAL_LIST_W, y2 - y1);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = 0; i < GAL_ROWS; i++) {
      const int idx = g_galTop + i;
      if (idx >= g_galCount) break;
      const int ry = GAL_LIST_Y + i * GAL_ROW_H;
      if (ry + GAL_ROW_H > y1 && ry < y2) galDrawRow(i, idx);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void galListEnter() {
  Serial.println("[图库] 扫描 SD…");
  showLoadingPage("正在读取中……");       // ★ 先给反馈, 再去扫卡
  // ★ 扫描也要读卡 → 过 SD 互斥 (音频任务可能还在读)
  if (!ac::sdLock(2000))
    Serial.println("[图库] ⚠ SD 忙, 扫描可能不完整");
  const int n = galScan();
  ac::sdUnlock();
  Serial.printf("[图库] 找到 %d 张\n", n);

  g_galSel = 0;
  g_galTop = 0;
  g_galRot = 0;
  g_galFullAt = 0;
  g_stepGallery = 0;          // ★ 重新计"5 页全刷"的路程
  g_screen = SCR_GAL_LIST;

  galClearGreyGhost();        // 上次可能在图库里留了灰阶
  galDrawList();
  touchDropAll();             // ★ 全刷完成 → 丢弃扫描期间的误按
}

static void galListExit() {
  g_galFullAt = 0;
  g_screen = SCR_MAIN;
  drawFull();
  // ★ 离开图库 → 把大缓冲还回 PSRAM (见 greyBufRelease 的说明):
  //   56.8KB 灰度双平面 + 3.5KB TJpgDec 工作区。下次进图库再惰性申请。
  galWorkRelease();
  greyBufRelease();
  galBufRelease();              // ★ 列表表 233KB (1024 张) 也一起还回去
  g_screenHasGrey = false;      // 主界面是全刷出来的, 屏上没有灰阶了
}

// ==================== 查看页 ====================
// 把 g_grayFull 抖成 1bit 全屏位图并画出来 (借用 g_grey2bpp 的前 4736 字节)
//   fine=false → 2x2 Bayer (4 级网点, 粗但极快)  fine=true → 4x4 Bayer (16 级, 细)
static void galDrawDithered(bool fine) {
  if (!greyBufEnsure()) return;
  uint8_t* bits = g_grey2bpp;
  memset(bits, 0, (size_t)GAL_BPP_ROW * GAL_H);
  for (int y = 0; y < GAL_H; y++) {
    for (int x = 0; x < GAL_W; x++) {
      const uint8_t g   = g_grayFull[(size_t)y * GAL_W + x];   // 0=黑 .. 255=白
      const uint8_t ink = (uint8_t)(255 - g);                  // 0=白(不落墨) .. 255=满墨
      const bool    on  = fine ? ((ink >> 4) > BAYER4[y & 3][x & 3])
                               : ((ink >> 6) > BAYER2[y & 1][x & 1]);
      if (on) bits[(size_t)y * GAL_BPP_ROW + (x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
    }
  }
  display.setFullWindow();
  display.firstPage();
  do {
    // ★ 图片始终按「纸白 + 墨黑」渲染, **不跟随 DarkMode** (2026-10-22 修):
    //   DarkMode 是给文字界面用的, 图片跟着反色会变成底片效果 (颜色是反的)。
    display.fillScreen(GxEPD_WHITE);
    display.drawBitmap(0, 0, bits, GAL_W, GAL_H, GxEPD_BLACK);
  } while (display.nextPage());
  g_screenHasGrey = false;     // 这一版是纯黑白, 屏上没有灰阶
}

// 按「图库灰度」档位整屏渲染 (调用前 g_grayFull 必须已经填满)
static void galRenderGrey() {
  if (!greyBufEnsure()) return;
  if (g_galGrey == COVER_GREY_4) {
    greyRender4Core(g_grayFull, 0, 0, GAL_W, GAL_H);
  } else if (g_galGrey == COVER_GREY_8) {
    greyRenderTimeBuf(8, g_galWhiteFirst);
  } else if (g_galGrey == COVER_GREY_16) {
    greyRenderTimeBuf(16, g_galWhiteFirst);
  }
}

// 按「图库对比度」档位映射图片区域的灰度 (原地改 g_grayFull)
//   out = (v-128)*pct/100 + 128 —— 以中灰为中心拉伸:
//     25%  → 整幅挤在 [96,160], 颜色范围很窄;
//     200% → 25% 墨(191) 到白、75% 墨(64) 到黑。
//   ★ 只处理 Gallery 报上来的图片矩形: 四周留白保持纸张色,
//     否则 25% 档会把纯白留白也拉成中灰, 很难看。
static void galApplyContrast() {
  if (!g_grayFull) return;
  const int pct = (int)GAL_CONTRAST_PCT[g_galContrast];
  if (pct == 100) return;                           // 1:1 → 什么都不用做
  if (g_galDispW <= 0 || g_galDispH <= 0) return;   // 没有有效的图片区

  uint8_t lut[256];
  for (int v = 0; v < 256; v++) {
    int o = 128 + ((v - 128) * pct) / 100;
    if (o < 0)   o = 0;
    if (o > 255) o = 255;
    lut[v] = (uint8_t)o;
  }

  const int x0 = (g_galDispX < 0) ? 0 : g_galDispX;
  const int y0 = (g_galDispY < 0) ? 0 : g_galDispY;
  int x1 = g_galDispX + g_galDispW; if (x1 > GAL_W) x1 = GAL_W;
  int y1 = g_galDispY + g_galDispH; if (y1 > GAL_H) y1 = GAL_H;
  for (int y = y0; y < y1; y++) {
    uint8_t* row = g_grayFull + (size_t)y * GAL_W;
    for (int x = x0; x < x1; x++) row[x] = lut[row[x]];
  }
  Serial.printf("[图库] 对比度 %d%% 已应用 (%dx%d@%d,%d)\n",
                pct, x1 - x0, y1 - y0, x0, y0);
}

// 解码 + 预览 + 排灰度 (打开 / 旋转 / 重新刷新 都走这里)
static void galViewDraw() {
  g_galFullAt = 0;
  if (g_galCount <= 0) return;

  Serial.printf("[图库] 打开 #%d %s (旋转 %d°)\n",
                g_galSel + 1, g_gal[g_galSel].name, g_galRot * 90);

  if (!greyBufEnsure()) return;

  // ★ 解码要读 SD: 与音频任务共用同一把互斥锁 (SD_MMC 不是线程安全的,
  //   预读任务正在读卡时并发 open/read 会报 sdmmc_read_blocks failed)
  if (!ac::sdLock(2000)) {
    Serial.println("[图库] ⚠ SD 忙 (音频任务在读写), 本次解码跳过");
    return;
  }
  // ★ 双保险: 卡可能已被空闲断电 (sdTick 空闲 60s 会卸载) → 解码前先按需挂载。
  //   不挂的话 stg::open() 直接报 "File system is not mounted"。
  const bool sdOk  = sdEnsure();
  const bool decOk = sdOk ? galDecode(g_galSel, g_galRot, g_grayFull) : false;
  ac::sdUnlock();
  if (!sdOk) Serial.println("[图库] ⚠ SD 挂载失败 (卡接触不良?)");
  if (decOk) galApplyContrast();          // ★ 按对比度档位映射图片区 (2026-10-19)

  if (!decOk) {
    // 解码失败: 给一张说明页, 不要留黑屏
    display.setFullWindow();
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      drawStatusBar();
      styleText(FONT_CN, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(20, 56);
      TidelUI.smartPrint("这张图片无法显示");
      u8g2Fonts.setCursor(20, 78);
      TidelUI.smartPrint("支持 jpg / jpeg / png / bmp");
      u8g2Fonts.setCursor(20, 104);
      TidelUI.smartPrint("长按 MID 返回图库");
    } while (display.nextPage());
    g_screenHasGrey = false;
    return;
  }

  // ★ 屏上已经残留灰阶 (旋转 / 重新刷新时) → 1bit 预览盖不干净, 直接上灰度:
  //   灰度通路自带"白起点 + 多轮驱动", 能彻底覆盖上一张留下的灰底。
  const bool canPreview = !g_screenHasGrey;

  if (g_galGrey == COVER_GREY_DITHER) {
    if (g_screenHasGrey) galClearGreyGhost();   // 抖动档是纯黑白, 必须先清灰底
    galDrawDithered(true);                      // 抖动档: 只出 4x4 细网点
    Serial.println("[图库] 灰度模式=抖动 → 4x4 细网点全刷");
    return;
  }

  if (!canPreview) {
    Serial.printf("[图库] 屏上已有灰阶 → 跳过预览, 直接整屏灰度 (%s)\n",
                  coverGreyName(g_galGrey));
    const unsigned long tg = millis();
    galRenderGrey();
    Serial.printf("[图库] 灰度完成 (%lums)\n", (unsigned long)(millis() - tg));
    return;
  }

  // 首次打开 (屏上是黑白): 先给一版快速网点预览, 2s 后再做整屏灰度
  galDrawDithered(false);
  g_galFullAt = millis() + GAL_VIEW_PREVIEW_MS;
  Serial.printf("[图库] 预览已上屏 → 约 %lums 后按「%s」做整屏灰度\n",
                (unsigned long)GAL_VIEW_PREVIEW_MS, coverGreyName(g_galGrey));
}

static void galViewEnter(int idx) {
  if (g_galCount <= 0) return;
  if (idx < 0 || idx >= g_galCount) idx = 0;
  g_galSel = idx;
  g_galRot = 0;
  g_screen = SCR_GAL_VIEW;
  showLoadingPage("正在读取中……");       // ★ 解码大图可能要几百 ms~2s
  galClearGreyGhost();
  galViewDraw();
  touchDropAll();                        // ★ 全刷完成 → 丢弃解码期间的误按
}

static void galViewExit() {
  g_galFullAt = 0;
  g_screen = SCR_GAL_LIST;
  galClearGreyGhost();         // ★ 屏上可能是灰度图 → 返回前必须清残影
  galDrawList();
}

// UP/DN: 旋转 90° (重新解码 → fit 按旋转后的宽高重算)
static void galRotate(int dir) {
  g_galRot = (g_galRot + dir + 4) % 4;
  Serial.printf("[图库] 旋转 → %d°\n", g_galRot * 90);
  galViewDraw();
}

// loop: 查看页到点做整屏灰度
static void galFullTick() {
  if (g_screen != SCR_GAL_VIEW) { g_galFullAt = 0; return; }
  if (g_galFullAt == 0 || millis() < g_galFullAt) return;

  // ★ 刚有按键 → 往后推 (灰度刷新要 6~9s, 期间按键会被吞)
  if (millis() < g_uiMuteUntil) { g_galFullAt = g_uiMuteUntil + 300; return; }

  g_galFullAt = 0;
  const unsigned long t0 = millis();
  Serial.printf("[图库] 整屏灰度渲染中… (%s)\n", coverGreyName(g_galGrey));
  galRenderGrey();
  Serial.printf("[图库] 灰度完成 (%lums)\n", (unsigned long)(millis() - t0));
}

// ==================== 设置页 (列表页长按 MID) ====================
static void galSetRowRect(int i, int16_t& x, int16_t& y, int16_t& w, int16_t& h) {
  x = 4; y = (int16_t)(GSET_Y0 + i * GSET_ROW_H); w = 288; h = GSET_ROW_H;
}

static bool galIsWallSel() {
  return (g_wallPath[0] && g_galCount > 0 && g_galSel >= 0 && g_galSel < g_galCount &&
          !strcmp(g_gal[g_galSel].path, g_wallPath));
}

static void galSetDrawRow(int i) {
  int16_t x, y, w, h;
  galSetRowRect(i, x, y, w, h);
  const bool sel = (i == g_gsetSel);

  display.fillRect(x, y, w, h, sel ? C_INK() : C_PAPER());
  const uint16_t bg = sel ? C_INK() : C_PAPER();
  const uint16_t fg = sel ? C_PAPER() : C_INK();

  static const char* names[GSET_ROWS] = { "设为封面", "灰度模式", "对比度", "强刷白", "返回主屏幕" };
  styleText(FONT_CN, fg, bg);
  u8g2Fonts.setCursor(x + 4, y + 14);
  TidelUI.smartPrint(names[i]);

  char vb[40];
  if (i == GSET_WALL) {
    // ★ 2026-10-23 按需求: 三态以"当前锁屏样式是否为图片"为准
    //   非图片锁屏(含未设图) → "非图片锁屏"; 图片锁屏且本图=锁屏图 → "已改为锁屏";
    //   图片锁屏但锁屏图不是本图 → "非此图片"
    if (g_saverType != 1)    snprintf(vb, sizeof(vb), "非图片锁屏");
    else if (galIsWallSel()) snprintf(vb, sizeof(vb), "已改为锁屏");
    else                     snprintf(vb, sizeof(vb), "非此图片");
  } else if (i == GSET_GREY) {
    snprintf(vb, sizeof(vb), "%s", coverGreyName(g_galGrey));
  } else if (i == GSET_CONTRAST) {
    // ★ 对比度档位 (2026-10-19): 25% ~ 200%, 默认 100%
    snprintf(vb, sizeof(vb), "%u%%", (unsigned)GAL_CONTRAST_PCT[g_galContrast]);
  } else if (i == GSET_WHITE) {
    // ★ 2026-12-16: 灰度刷前是否先强刷白
    snprintf(vb, sizeof(vb), "%s", g_galWhiteFirst ? "开" : "关");
  } else {
    snprintf(vb, sizeof(vb), "%s", "进入 >");
  }

  styleText(FONT_CN, fg, bg);
  const int16_t vw = TidelUI.getStrWidth(vb);
  u8g2Fonts.setCursor(x + w - 6 - vw, y + 14);
  TidelUI.smartPrint(vb);
}

static void galSetDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();
    for (int i = 0; i < GSET_ROWS; i++) galSetDrawRow(i);

    // 操作提示 (只留一行; 以后加设置项时整页再排, 这里不做挪动)
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(6, 118);
    TidelUI.smartPrint("UP/DN 选择 · MID 切换 · 长按 MID 返回");
  } while (display.nextPage());
}

// 只刷一行 (改完设置用它, 比整屏快得多)
static void galSetRefreshRow(int i) {
  int16_t x, y, w, h;
  galSetRowRect(i, x, y, w, h);
  display.setPartialWindow(x, y, w, h);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    galSetDrawRow(i);
  } while (display.nextPage());
  display.setFullWindow();
}

static void galSetMove(int dir) {
  int s = g_gsetSel + dir;
  if (s < 0)          s = GSET_ROWS - 1;
  if (s >= GSET_ROWS) s = 0;
  if (s == g_gsetSel) return;
  const int old = g_gsetSel;
  g_gsetSel = s;

  const int r0 = (old < s) ? old : s;
  const int r1 = (old < s) ? s   : old;
  display.setPartialWindow(4, (int16_t)(GSET_Y0 + r0 * GSET_ROW_H),
                           288, (int16_t)((r1 - r0 + 1) * GSET_ROW_H));
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = r0; i <= r1; i++) galSetDrawRow(i);
  } while (display.nextPage());
  display.setFullWindow();
}

// 「返回主屏幕」: 直接回主界面 (不经过列表页)
static void galSetExitToMain() {
  g_galFullAt = 0;
  g_screen = SCR_MAIN;
  galClearGreyGhost();          // 屏上可能残留图库的灰阶
  drawFull();
  // ★ 离开图库 → 大缓冲还回 PSRAM (与 galListExit 一致)
  galWorkRelease();
  greyBufRelease();
  galBufRelease();              // ★ 列表表 233KB (1024 张)
  g_screenHasGrey = false;
  Serial.println("[图库设置] 返回主界面");
}

static void galSetConfirm() {
  // ★「返回主屏幕」不依赖图库是否有图, 放在最前面判断
  if (g_gsetSel == GSET_BACK) { galSetExitToMain(); return; }

  if (g_galCount <= 0) return;

  if (g_gsetSel == GSET_WALL) {
    // ---- 设为封面 / 锁屏图 (全局唯一) ----
    if (galIsWallSel()) {
      g_wallPath[0] = 0;
      Serial.println("[图库] 取消锁屏图 → 非图片锁屏 (休眠回来走时钟界面 + 定时唤醒)");
    } else {
      snprintf(g_wallPath, sizeof(g_wallPath), "%s", g_gal[g_galSel].path);
      // ★ 2026-10-22 按需求: 设了封面图 → 休眠屏保**自动切到「图片屏保」**
      if (g_saverType != 1) {
        g_saverType = 1;
        prefsSaveSleepCfg();
        Serial.println("[图库] 休眠屏保已自动切到「图片屏保」");
      }
      Serial.printf("[图库] 设为锁屏图片: %s\n", g_wallPath);
      Serial.println("[图库]   → 休眠时显示这张图, 且关闭每分钟的定时唤醒");
    }
    prefsSaveWall();
    galSetRefreshRow(0);
  } else if (g_gsetSel == GSET_CONTRAST) {
    // ---- 对比度 (全局, 只作用于图库图片) ----
    //   25 → 50 → 75 → 100 → 125 → 150 → 175 → 200 → 25 …
    g_galContrast = (uint8_t)((g_galContrast + 1) % GAL_CONTRAST_N);
    prefsSaveGalContrast();
    galSetRefreshRow(GSET_CONTRAST);
    Serial.printf("[图库] 对比度 = %u%% (已写入 NVS)\n",
                  (unsigned)GAL_CONTRAST_PCT[g_galContrast]);
  } else if (g_gsetSel == GSET_WHITE) {
    // ---- 灰度刷前强刷白 (全局, 只作用于图库) ----
    g_galWhiteFirst = !g_galWhiteFirst;
    prefsSaveGalWhite();
    galSetRefreshRow(GSET_WHITE);
    Serial.printf("[图库] 强刷白 = %s (已写入 NVS)\n", g_galWhiteFirst ? "开" : "关");
  } else {
    // ---- 灰度模式 (全局, 只作用于图库图片) ----
    g_galGrey = (uint8_t)((g_galGrey + 1) % (COVER_GREY_MAX + 1));
    prefsSaveGalGrey();
    galSetRefreshRow(1);
    Serial.printf("[图库] 灰度模式 = %s (已写入 NVS)\n", coverGreyName(g_galGrey));
  }
}

static void galSetEnter() {
  if (g_galCount <= 0) return;
  g_gsetSel = 0;
  g_screen  = SCR_GAL_SET;
  galClearGreyGhost();
  galSetDraw();
  Serial.println("[图库设置] 进入 (UP/DN 选择, MID 切换, 长按 MID 返回)");
}

static void galSetExit() {
  g_screen = SCR_GAL_LIST;
  galDrawList();               // 列表右侧的「封面」标记可能变了
  Serial.println("[图库设置] 返回列表页");
}

// ==================== 休眠壁纸 (供 enterSleepClock 调) ====================
// 把 NVS 里那张「设为封面」的图解码 + 按图库灰度档位渲染成整屏。
//   返回 false = 没设置 / 解码失败 / 缓冲不足 → 调用方回退到时钟界面。
static bool galWallpaperDraw() {
  if (!g_wallPath[0]) return false;
  if (!greyBufEnsure()) {
    Serial.println("[休眠] ⚠ 灰度缓冲分配失败 → 退回时钟界面");
    return false;
  }
  Serial.printf("[休眠] 绘制休眠封面图: %s (%s, 0°)\n", g_wallPath, coverGreyName(g_galGrey));

  // ★ 固定 0°: 查看页里的旋转只是临时预览, 不写进 NVS
  if (!ac::sdLock(2000)) {
    Serial.println("[休眠] ⚠ SD 忙, 放弃封面图 → 退回时钟界面");
    return false;
  }
  // ★ 卡可能已被空闲断电 → 先按需挂载 (否则 open 报 not mounted)
  const bool sdOk  = sdEnsure();
  const bool decOk = sdOk ? galDecodePath(g_wallPath, 0, g_grayFull) : false;
  ac::sdUnlock();
  if (!decOk) return false;
  galApplyContrast();                     // ★ 休眠壁纸同样套用对比度档位

  if (g_galGrey == COVER_GREY_DITHER) {
    galDrawDithered(true);
  } else {
    galRenderGrey();
  }
  return true;
}

// ============================================================
// ★★ 我的书库 (2026-10) ★★
// ------------------------------------------------------------
//   参考图库/词库/曲库的分层:
//     · 数据层: BookLib.h (扫描 /Novels + 最近阅读排序 + 设置表)
//     · 本段   : 列表页 / 设置页 / 删除确认 / 阅读占位页 的绘制与按键
//   列表页:
//     · 列表式 一屏 6 行, 卡片式 一屏 3 张 26px 卡片;
//       每项 = 书名 + 大小 + 扩展名 (扩展名放右侧, 避免书名重复)
//     · 短按 UP/DN 循环选 (第一项按 UP 回到最后一项), MID 打开书;
//       长按 UP/DN 翻一页, 长按 MID 进设置
//     · 刷新: 每次翻页计 1 (路程计数: 上翻一次再下翻一次 = 2),
//       累计到「刷新频次」对应风格的阈值时整屏全刷一次消残影
//   屏幕断电:
//     · 书库内无操作超过「屏幕断电时间」→ 拉高 EPD_VCC;
//     · 任意按键先上电 + display.init + 全刷当前页, 本次按键不再执行
//       (电子纸上"第一下先亮屏"比"按了就翻页但等 3.4s"更符合直觉)
//   阅读页: MID 打开书 → 阅读页 (索引缺失时先构建; 断点续读; PSRAM 页缓存)
// ============================================================

#define BOOK_ITEM_IDX   1        // 主界面「图书馆」按钮的索引

#define BOOK_LIST_ROWS  6        // 列表式: 一屏 6 行
#define BOOK_LIST_TOP   21
#define BOOK_ROW_H      16
#define BOOK_CARD_ROWS  3        // 卡片式: 一屏 3 张
#define BOOK_CARD_H     26
#define BOOK_CARD_GAP   13
#define BOOK_CARD_TOP   22

static int           g_bookSel     = 0;    // 列表光标
static int           g_bookTop     = 0;    // 列表首项
static int           g_bookStep    = 0;    // ★ 路程计数: 连续局刷页数
static int           g_bookSetSel  = 0;    // 设置页光标
static bool          g_bookDelSel  = false;// 删除确认: false=取消, true=删除
static int           g_bookDelIdx  = -1;   // 待删除下标
static bool          g_bookEpdOff  = false;// 屏幕已断电
static bool          g_bookError   = false;// SD 未就绪/目录打不开
static unsigned long g_bookLastAct = 0;    // 最后一次操作时刻 (断电计时)
static int           g_bookReadIdx = -1;   // 阅读占位页当前书

// 书库上下文 (列表 / 设置 / 删除确认 / 阅读相关页面)
static bool bookCtxActive() {
  return g_screen == SCR_BOOK_LIST || g_screen == SCR_BOOK_SET ||
         g_screen == SCR_BOOK_DEL  || g_screen == SCR_BOOK_RESET ||
         g_screen == SCR_READ_PAGE ||
         g_screen == SCR_READ_OVERVIEW || g_screen == SCR_READ_TOC ||
         g_screen == SCR_READ_JUMP || g_screen == SCR_READ_JUMPNUM ||
      g_screen == SCR_READ_BM ||
         g_screen == SCR_READ_SET ||
         g_screen == SCR_READ_FONT || g_screen == SCR_READ_FONTLIB;
}

// 当前风格一屏几项
static inline int bookPerPage() {
  return (bk::g_set.style == bk::BOOK_STYLE_CARD) ? BOOK_CARD_ROWS : BOOK_LIST_ROWS;
}

// 当前风格对应的"最大连续局刷次数"
static inline uint8_t bookRefreshLimit() {
  return (bk::g_set.style == bk::BOOK_STYLE_CARD)
             ? bk::BOOK_REF_CARD[bk::g_set.refIdx]
             : bk::BOOK_REF_LIST[bk::g_set.refIdx];
}

// 列表区域的滚动条轨道高度 (列表 6×16=96 / 卡片 3×26+2×13=104)
static inline int16_t bookTrackH() {
  return (bk::g_set.style == bk::BOOK_STYLE_CARD) ? 104 : 96;
}

// ---------------- 屏幕电源 ----------------
static void bookEpdPowerOff() {
  if (!g_epdPowered) return;
  g_epdPowered = false;
  g_bookEpdOff = true;
  digitalWrite(EPD_PWR_PIN, HIGH);       // 断电 (电子纸靠断电保图)
  Serial.println("[书库] 无操作超时 → 屏幕断电 (EPD_VCC 拉高)");
}

// 上电 + 重新初始化面板; 调用者必须随后全刷当前页
static void bookEpdPowerOn() {
  if (g_epdPowered) return;
  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(EPD_PWR_PIN, OUTPUT);
  digitalWrite(EPD_PWR_PIN, LOW);
  delay(60);
  g_epdPowered = true;
  g_bookEpdOff = false;
  epdInit(115200, true, 1, false);
  display.setRotation(ROTATION);
  u8g2Fonts.begin(display);
  Serial.println("[书库] 屏幕上电并重新初始化");
}

// ---------------- 顶栏 ----------------
static void drawBookTopBar(const char* title) {
  styleText(FONT_CN, C_INK(), C_PAPER());
  u8g2Fonts.setCursor(8, 16);
  TidelUI.smartPrint(g_timeColon);

  const int16_t tw = TidelUI.getStrWidth(title);
  u8g2Fonts.setCursor(148 - tw / 2, 16);
  TidelUI.smartPrint(title);

  drawBatteryIcon(280, 2, C_INK(), C_PAPER());
  drawBatteryText(276, 14, C_INK(), C_PAPER());
}

// 当前书库页面的顶栏: 时间刷新 (refreshTimeDisplay) 与电池刷新 (refreshStatusBar)
// 都走这个不带参的包装, 标题按当前 g_screen 自动选。
// 阅读页/概览页的顶栏是 drawReadTopBar (章节名 + 图标), 单独分发。
static void drawReadTopBar();      // 定义在阅读区

static void drawBookTopBarCurrent() {
  if (g_screen == SCR_READ_PAGE || g_screen == SCR_READ_OVERVIEW) {
    drawReadTopBar();
    return;
  }
  const char* t = "我的书库";
  if (g_screen == SCR_BOOK_SET)       t = "书库设置";
  else if (g_screen == SCR_BOOK_DEL)  t = "删除本书";
  else if (g_screen == SCR_BOOK_RESET) t = "重置本书";
  else if (g_screen == SCR_READ_TOC)  t = "目录";
  else if (g_screen == SCR_READ_JUMP) t = "跳转";
  else if (g_screen == SCR_READ_JUMPNUM) t = "快速翻页";
  else if (g_screen == SCR_READ_BM) t = "书签";
  else if (g_screen == SCR_READ_SET)  t = "阅读设置";
  else if (g_screen == SCR_READ_FONT) t = "字体设置";
  else if (g_screen == SCR_READ_FONTLIB) t = "默认字体";
  drawBookTopBar(t);
}

// ---------------- 条目几何 ----------------
static void bookItemGeom(int row, int16_t& x, int16_t& y, int16_t& w, int16_t& h) {
  if (bk::g_set.style == bk::BOOK_STYLE_CARD) {
    x = 4;
    y = (int16_t)(BOOK_CARD_TOP + row * (BOOK_CARD_H + BOOK_CARD_GAP));
    w = 288;
    h = BOOK_CARD_H;
  } else {
    x = 0;
    y = (int16_t)(BOOK_LIST_TOP + row * BOOK_ROW_H);
    w = 296;
    h = BOOK_ROW_H;
  }
}

// 一行 (或一张卡片): 书名 + 大小 + 扩展名
static void bookDrawItem(int row, int idx) {
  const bk::BookItem& b = bk::g_books[idx];
  const bool     sel = (idx == g_bookSel);
  const uint16_t fg  = sel ? C_PAPER() : C_INK();
  const uint16_t bg  = sel ? C_INK()   : C_PAPER();

  int16_t x, y, w, h;
  bookItemGeom(row, x, y, w, h);

  if (bk::g_set.style == bk::BOOK_STYLE_CARD) {
    display.fillRoundRect(x, y, w, h, 4, bg);
    if (!sel) display.drawRoundRect(x, y, w, h, 4, fg);
  } else {
    display.fillRect(x, y, w, h, bg);
  }

  // 右侧: 大小 + 扩展名
  char sz[16];
  bk::bookSizeStr(b.size, sz, sizeof(sz));
  const char* fmt = bk::bookFmtOf(b.name);
  char right[24];
  snprintf(right, sizeof(right), "%s %s", sz, fmt ? fmt : "--");

  styleText(FONT_CN, fg, bg);
  const int16_t rw     = TidelUI.getStrWidth(right);
  const int16_t rightX = (int16_t)(x + w - 6 - rw);

  // 左侧: 书名 (去扩展名), 按剩余宽度截断
  char title[64], shown[64];
  bk::bookTitleOf(b.name, title, sizeof(title));
  musicFitText(title, shown, sizeof(shown), (int16_t)(rightX - (x + 8) - 4));

  const int16_t base = (bk::g_set.style == bk::BOOK_STYLE_CARD) ? (int16_t)(y + 18)
                                                                : (int16_t)(y + 13);
  u8g2Fonts.setCursor(x + 8, base);
  TidelUI.smartPrint(shown);
  u8g2Fonts.setCursor(rightX, base);
  TidelUI.smartPrint(right);
}

// ---------------- 列表页 ----------------
static void bookListDrawFull() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("我的书库");
    if (!g_bookError && bk::g_bookN > 0) {
      const int per = bookPerPage();
      for (int i = 0; i < per; i++) {
        const int idx = g_bookTop + i;
        if (idx >= bk::g_bookN) break;
        bookDrawItem(i, idx);
      }
      drawPageScrollbar(BOOK_LIST_TOP, bookTrackH(), g_bookTop, bk::g_bookN, per);
    }
    // ★ 2026-11-06 按需求: 空书库显示提示 (与词库一致)
    else if (!g_bookError) {
      styleText(FONT_CN, C_INK(), C_PAPER());
      const char* l1 = "未找到书籍文件";
      int16_t w1 = TidelUI.getStrWidth(l1);
      u8g2Fonts.setCursor((296 - w1) / 2, 56);
      TidelUI.smartPrint(l1);

      styleText(FONT_VOLT, C_INK(), C_PAPER());
      const char* l2 = "请把 .txt/.md 放入 /Novels";
      int16_t w2 = TidelUI.getStrWidth(l2);
      u8g2Fonts.setCursor((296 - w2) / 2, 78);
      TidelUI.smartPrint(l2);
    }
  } while (display.nextPage());
}

// 整页局刷 (翻页用)
static void bookListDrawPage() {
  const int per = bookPerPage();
  // ★ +2: 卡片式最后一排的底边在 126, 窗口留 1~2px 余量, 免得底部残一行
  display.setPartialWindow(0, BOOK_LIST_TOP, 296, (int16_t)(bookTrackH() + 2));
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = 0; i < per; i++) {
      const int idx = g_bookTop + i;
      if (idx >= bk::g_bookN) break;
      bookDrawItem(i, idx);
    }
    drawPageScrollbar(BOOK_LIST_TOP, bookTrackH(), g_bookTop, bk::g_bookN, per);
  } while (display.nextPage());
  display.setFullWindow();
}

static void bookListSetSel(int sel, bool animate) {
  if (bk::g_bookN <= 0) return;
  const int per = bookPerPage();
  if (sel < 0) sel = bk::g_bookN - 1;
  if (sel >= bk::g_bookN) sel = 0;

  const int oldSel = g_bookSel;
  const int oldTop = g_bookTop;
  g_bookSel = sel;

  int top = (g_bookSel / per) * per;
  const int maxTop = (bk::g_bookN > per) ? (bk::g_bookN - per) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  g_bookTop = top;

  if (!animate) { bookListDrawFull(); return; }

  if (oldTop != g_bookTop) {
    // ★ 翻页: **路程计数** (上翻一次 + 下翻一次 = 2 页), 到阈值全刷
    g_bookStep++;
    const uint8_t lim = bookRefreshLimit();
    if (g_bookStep >= lim) {
      g_bookStep = 0;
      Serial.printf("[书库] 连续局刷 %u 页 → 整屏全刷 (消残影)\n", (unsigned)lim);
      bookListDrawFull();
    } else {
      bookListDrawPage();
    }
    return;
  }
  if (oldSel == g_bookSel) return;

  // ★ 2026-10-22 修: 同页内移动改为**整页局刷重画**。
  //   刷完高亮上一行的下半截被 fillScreen 清掉 (实测"上方内容被刷掉一部分")。
  //   整页局刷 (~1.2s) 慢一点, 但显示稳定、无残影。
  bookListDrawPage();
}

// ---------------- 设置页 ----------------
// 下面两个在后面定义, 设置页的「删除本书 / 返回主页」要用 → 先声明
static void bookDelDraw();
static void bookListExit();

// ★ 2026-11-03 按需求: 增加「重置本书」「重置缓存文件」(共 8 项)。
//   8 × 16px 一屏放不下 → 6 行可视 + 滚动窗口 (g_bookSetTop)。
#define BOOK_SET_ITEMS    8
#define BOOK_SET_VISIBLE  6
static const char* const BOOK_SET_LABEL[BOOK_SET_ITEMS] = {
  "阅读超时", "屏幕断电", "刷新频次", "书库风格",
  "重置本书", "重置缓存文件", "删除本书", "返回主页"
};
static int g_bookSetTop = 0;              // 列表首行 (滚动窗口)

// 重置流程的前置声明 (实现分散在书库段 / 阅读段)
static void readOpenBook(int idx);
static void readApplyFont();
static void readSetDraw(bool full);
static void readResetBookDo();
static void readResetCacheDo();
static void bookResetDo(int idx, bool keepProgress);
static void bookResetDraw();
static void bookResetAsk(int from, int idx);

static void bookSetClampTop() {
  const int maxTop = (BOOK_SET_ITEMS > BOOK_SET_VISIBLE)
                     ? (BOOK_SET_ITEMS - BOOK_SET_VISIBLE) : 0;
  if (g_bookSetSel < g_bookSetTop) g_bookSetTop = g_bookSetSel;
  if (g_bookSetSel >= g_bookSetTop + BOOK_SET_VISIBLE)
    g_bookSetTop = g_bookSetSel - BOOK_SET_VISIBLE + 1;
  if (g_bookSetTop < 0) g_bookSetTop = 0;
  if (g_bookSetTop > maxTop) g_bookSetTop = maxTop;
}

static void bookSetValue(int i, char* out, size_t n) {
  switch (i) {
    case 0: snprintf(out, n, "%s", bk::BOOK_SLEEP_NAME[bk::g_set.sleepIdx]); break;
    case 1: snprintf(out, n, "%s", bk::BOOK_OFF_NAME[bk::g_set.offIdx]);     break;
    case 2: snprintf(out, n, "%s", bk::BOOK_REF_NAME[bk::g_set.refIdx]);     break;
    case 3: snprintf(out, n, "%s", bk::BOOK_STYLE_NAME[bk::g_set.style]);    break;
    case 6: {                       // 删除本书 (右侧显示当前选中的书名)
      if (g_bookSel >= 0 && g_bookSel < bk::g_bookN) {
        char t[48];
        bk::bookTitleOf(bk::g_books[g_bookSel].name, t, sizeof(t));
        snprintf(out, n, "%s", t);
      } else {
        snprintf(out, n, "--");
      }
      break;
    }
    default: out[0] = 0; break;
  }
}

static void bookSetDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("书库设置");
    bookSetClampTop();
    for (int r = 0; r < BOOK_SET_VISIBLE; r++) {
      const int i = g_bookSetTop + r;
      if (i >= BOOK_SET_ITEMS) break;
      const int16_t y = (int16_t)(22 + r * 16);
      const bool sel = (i == g_bookSetSel);
      if (sel) display.fillRect(0, y, 296, 16, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      u8g2Fonts.setCursor(8, y + 13);
      TidelUI.smartPrint(BOOK_SET_LABEL[i]);

      char v[64];
      bookSetValue(i, v, sizeof(v));
      if (v[0]) {
        // ★ 书名可能很长: 右侧最多 190px, 不压到左边的标签
        char shown[64];
        musicFitText(v, shown, sizeof(shown), 190);
        const int16_t vw = TidelUI.getStrWidth(shown);
        u8g2Fonts.setCursor(288 - vw, y + 13);
        TidelUI.smartPrint(shown);
      }
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void bookSetLoad() {
  if (!g_prefsReady) return;
  bk::g_set.sleepIdx = g_prefs.getUChar("bslp", bk::g_set.sleepIdx);
  bk::g_set.offIdx   = g_prefs.getUChar("boff", bk::g_set.offIdx);
  bk::g_set.refIdx   = g_prefs.getUChar("bref", bk::g_set.refIdx);
  bk::g_set.style    = g_prefs.getUChar("bsty", bk::g_set.style);

  // 边界修正 (NVS 里可能是旧值/越界)
  if (bk::g_set.sleepIdx >= bk::BOOK_SLEEP_N) bk::g_set.sleepIdx = 2;
  if (bk::g_set.offIdx   >= bk::BOOK_OFF_N)   bk::g_set.offIdx   = 3;
  if (bk::g_set.refIdx   >= bk::BOOK_REF_N)   bk::g_set.refIdx   = 2;
  if (bk::g_set.style    >= 2)                bk::g_set.style    = bk::BOOK_STYLE_LIST;
  // 断电时间不可长于休眠时间
  if (bk::BOOK_OFF_SEC[bk::g_set.offIdx] > bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) {
    uint8_t k = bk::g_set.offIdx;
    while (k > 0 && bk::BOOK_OFF_SEC[k] > bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) k--;
    bk::g_set.offIdx = k;
  }
  Serial.printf("[书库] 设置: 超时 %s / 断电 %s / 刷新 %s / 风格 %s\n",
                bk::BOOK_SLEEP_NAME[bk::g_set.sleepIdx], bk::BOOK_OFF_NAME[bk::g_set.offIdx],
                bk::BOOK_REF_NAME[bk::g_set.refIdx], bk::BOOK_STYLE_NAME[bk::g_set.style]);
}

static void bookSetSave() {
  if (!g_prefsReady) return;
  g_prefs.putUChar("bslp", bk::g_set.sleepIdx);
  g_prefs.putUChar("boff", bk::g_set.offIdx);
  g_prefs.putUChar("bref", bk::g_set.refIdx);
  g_prefs.putUChar("bsty", bk::g_set.style);
}

static void bookSetEnter() {
  g_bookSetSel = 0;
  g_bookSetTop = 0;
  g_screen     = SCR_BOOK_SET;
  g_bookLastAct = millis();
  bookSetDraw(true);
}

static void bookSetMove(int dir) {
  g_bookSetSel = (g_bookSetSel + dir + BOOK_SET_ITEMS) % BOOK_SET_ITEMS;
  bookSetClampTop();
  bookSetDraw(false);
}

// MID: 切换当前项的值 / 执行动作
static void bookSetConfirm() {
  switch (g_bookSetSel) {
    case 0: {                       // 阅读超时
      bk::g_set.sleepIdx = (uint8_t)((bk::g_set.sleepIdx + 1) % bk::BOOK_SLEEP_N);
      // ★ 断电时间不可长于休眠时间: 超时调小时把断电一起压下来
      if (bk::BOOK_OFF_SEC[bk::g_set.offIdx] > bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) {
        uint8_t k = bk::g_set.offIdx;
        while (k > 0 && bk::BOOK_OFF_SEC[k] > bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) k--;
        bk::g_set.offIdx = k;
      }
      break;
    }
    case 1: {                       // 屏幕断电
      uint8_t k = bk::g_set.offIdx;
      // ★ 跳过所有比休眠时间长的档位 (循环一圈总能找到 <= 超时的)
      for (int i = 0; i < bk::BOOK_OFF_N; i++) {
        k = (uint8_t)((k + 1) % bk::BOOK_OFF_N);
        if (bk::BOOK_OFF_SEC[k] <= bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) break;
      }
      bk::g_set.offIdx = k;
      break;
    }
    case 2:                          // 刷新频次
      bk::g_set.refIdx = (uint8_t)((bk::g_set.refIdx + 1) % bk::BOOK_REF_N);
      break;
    case 3:                          // 书库风格
      bk::g_set.style = (uint8_t)((bk::g_set.style + 1) % 2);
      break;
    case 4:                          // ★ 重置本书: 清进度 + 重建索引, 先确认
      bookResetAsk(0, g_bookSel);
      return;
    case 5:                          // ★ 重置缓存文件: 只重做索引, 保留进度 → 直接执行
      bookResetDo(g_bookSel, true);
      return;
    case 6: {                        // 删除本书: 无子菜单, 直接进确认
      if (g_bookSel < 0 || g_bookSel >= bk::g_bookN) {
        Serial.println("[书库] 没有可删除的书");
        return;
      }
      if (!sdEnsure()) { Serial.println("[书库] SD 未就绪, 无法删除"); return; }
      g_bookDelIdx  = g_bookSel;
      g_bookDelSel  = false;         // 默认停在「取消」
      g_screen      = SCR_BOOK_DEL;
      g_bookLastAct = millis();
      bookDelDraw();
      return;
    }
    case 7:                          // 返回主页: 直接回主界面
      bookListExit();
      return;
    default: return;
  }
  bookSetSave();                     // 设置改动立即落盘 (NVS)
  bookSetDraw(false);
}

// 返回书库列表 (长按 MID); 设置可能改了风格/阈值, 全刷一次
static void bookSetExit() {
  g_screen = SCR_BOOK_LIST;
  g_bookLastAct = millis();
  g_bookStep = 0;
  bookListDrawFull();
}

// ---------------- 删除确认 ----------------
static void bookDelDraw() {
  // ★ 删除确认弹窗用**局刷** (整页局刷 ~1.2s, 不必 3.4s 全刷)
  display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("删除本书");

    char t[48], msg[96];
    if (g_bookDelIdx >= 0 && g_bookDelIdx < bk::g_bookN)
      bk::bookTitleOf(bk::g_books[g_bookDelIdx].name, t, sizeof(t));
    else
      snprintf(t, sizeof(t), "--");
    snprintf(msg, sizeof(msg), "确定删除《%s》？", t);

    styleText(FONT_CN, C_INK(), C_PAPER());
    const int16_t mw = TidelUI.getStrWidth(msg);
    u8g2Fonts.setCursor((296 - mw) / 2, 64);
    TidelUI.smartPrint(msg);

    const char* names[2] = { "取消", "删除" };
    const int16_t by = 84, bw = 64, bh = 20;
    for (int i = 0; i < 2; i++) {
      const bool sel = (g_bookDelSel == (i == 1));
      const int16_t bx = (int16_t)(74 + i * 84);
      display.fillRoundRect(bx, by, bw, bh, 5, sel ? C_INK() : C_PAPER());
      display.drawRoundRect(bx, by, bw, bh, 5, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      const int16_t tw = TidelUI.getStrWidth(names[i]);
      u8g2Fonts.setCursor(bx + (bw - tw) / 2, by + 15);
      TidelUI.smartPrint(names[i]);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void bookDelConfirm() {
  if (g_bookDelSel) {
    if (g_bookDelIdx >= 0 && g_bookDelIdx < bk::g_bookN) {
      bk::bookDelete(g_bookDelIdx);
      if (bk::g_bookN <= 0) g_bookSel = 0;
      else if (g_bookSel >= bk::g_bookN) g_bookSel = bk::g_bookN - 1;
    }
  }
  g_screen = SCR_BOOK_SET;
  g_bookLastAct = millis();
  bookSetDraw(true);
}

// ============================================================
// ★★ 2026-11-03 按需求: 「重置本书」二次确认页 ★★
// ------------------------------------------------------------
//   重置本书 = 清阅读进度 + 重建索引 → 从首页开始, 破坏性且耗时
//   (大书构建几十秒), 所以像「删除本书」一样先确认, 默认停在「取消」。
//   「重置缓存文件」只删当前字号的索引并回到当前进度 → 不弹确认。
// ============================================================
static int  g_bookResetFrom = 0;      // 0 = 书库设置, 1 = 阅读设置
static int  g_bookResetIdx  = -1;     // 书库设置选中的书 (阅读设置用当前打开的书)
static bool g_bookResetSel  = false;  // false = 取消, true = 重置

static void bookResetDraw() {
  char t[48] = { 0 };
  if (g_bookResetFrom == 0 && g_bookResetIdx >= 0 && g_bookResetIdx < bk::g_bookN)
    bk::bookTitleOf(bk::g_books[g_bookResetIdx].name, t, sizeof(t));
  else if (rd::g_book.filename[0])
    bk::bookTitleOf(rd::g_book.filename, t, sizeof(t));
  else
    snprintf(t, sizeof(t), "--");

  display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("重置本书");

    char l1[96];
    snprintf(l1, sizeof(l1), "确定重置《%s》？", t);
    styleText(FONT_CN, C_INK(), C_PAPER());
    const int16_t w1 = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w1) / 2, 52);
    TidelUI.smartPrint(l1);

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    const char* l2 = "将清除阅读进度并重建索引";
    const int16_t w2 = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w2) / 2, 70);
    TidelUI.smartPrint(l2);

    const char* names[2] = { "取消", "重置" };
    const int16_t by = 84, bw = 64, bh = 20;
    for (int i = 0; i < 2; i++) {
      const bool sel = (g_bookResetSel == (i == 1));
      const int16_t bx = (int16_t)(74 + i * 84);
      display.fillRoundRect(bx, by, bw, bh, 5, sel ? C_INK() : C_PAPER());
      display.drawRoundRect(bx, by, bw, bh, 5, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      const int16_t tw = TidelUI.getStrWidth(names[i]);
      u8g2Fonts.setCursor(bx + (bw - tw) / 2, by + 15);
      TidelUI.smartPrint(names[i]);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void bookResetAsk(int from, int idx) {
  g_bookResetFrom = from;
  g_bookResetIdx  = idx;
  g_bookResetSel  = false;             // 默认「取消」, 防误触
  g_screen        = SCR_BOOK_RESET;
  g_bookLastAct   = millis();
  bookResetDraw();
  Serial.printf("[书库] 弹出「重置本书」确认 (来源=%s)\n",
                from == 0 ? "书库设置" : "阅读设置");
}

static void bookResetCancel() {
  g_bookLastAct = millis();
  if (g_bookResetFrom == 1) { g_screen = SCR_READ_SET;  readSetDraw(true); }
  else                      { g_screen = SCR_BOOK_SET; bookSetDraw(true); }
}

static void bookResetConfirm() {
  if (!g_bookResetSel) { bookResetCancel(); return; }
  Serial.println("[书库] 用户确认: 重置本书");
  if (g_bookResetFrom == 1) readResetBookDo();
  else                      bookResetDo(g_bookResetIdx, false);
  g_bookLastAct = millis();
}

// ============================================================
// ★★ 阅读页 (2026-10) ★★
// ------------------------------------------------------------
//   布局 (296x128):
//     0..20    顶栏: 时间 | WiFi/BT 图标 | 章节名(居中) | 充电状态 + 电池
//     20..112  正文: 12px 7 行 / 14px 6 行 / 16px 5 行
//     112..128 底部: 左「3 / 210」, 右「1%」
//   按键:
//     短按 UP/DN  上一页 / 下一页 (翻页)
//     短按 MID    全刷当前页消残影 (并重置自动全刷计数)
//     长按 UP/DN  上一章 / 下一章
//     长按 MID    进入概览模式
//   跳转预览: g_readPreview=true 时正文显示目标页, 底部提示
//             "单击MID确认跳转 · 长按MID返回"
// ============================================================
static bool     g_readPreview = false;
static uint32_t g_readPreviewPage = 0;
static uint32_t g_readPreviewFrom = 0;
static bool     g_jumpTargetValid = false;   // ★ 预览返回后保留用户输入的页码
//     4 图标: 字号 12/14/16 | 返回书库 | 目录(含快速翻页) | 设置
//   PSRAM: 进入阅读时申请 350 页页缓存 (~193KB), **退出书库到主界面**才释放
// ============================================================

static uint8_t g_readFontIdx = 0;          // 0=12, 1=14, 2=16 (默认 12, 对齐图1 的 7 行)
static int8_t  g_readAsciiW[128];          // 当前字号的 ASCII 宽度表 (供 rd 折行)
static int     g_readStep   = 0;           // 阅读页连续局刷计数
static int     g_readIcon   = 0;           // 概览模式图标选中 (0..3)
static uint8_t g_readState  = 0;           // 0=空闲 1=建索引中 2=载入中 3=阅读中
static unsigned long g_readBuildRefreshAt = 0;
static uint32_t g_readOldPage = 0, g_readOldTotal = 0;  // 切字号时按比例映射页码
static uint32_t g_readKeepPhy = 0;                      // ★ 切字号: 按字符偏移保位
// ★ 2026-11-03: 重置类操作期间为 true —— readRebuildLayout()/readAfterIndex()
//   都**不做页码映射**。否则"重置本书"刚清掉的进度, 会被"按旧页码换算"
//   的逻辑又算回原来的位置, 用户看到的就是"重置了还停在原页"。
static bool     g_readNoPageMap = false;
static int     g_readTocSel = 0, g_readTocTop = 0;      // 目录光标 / 首行
static int     g_readJumpPage = 0;                      // 快速翻页目标页
static int     g_readSetSel = 0;                        // 阅读设置光标

// 下面这些互相调用, 先声明
static void readTocEnter();
static void readSetEnter();
static void readJumpEnter();
static void readSwitchFont();
static void readExitToLibrary();
static void readTocDraw(bool full);
static void readSetDraw(bool full);
static void readJumpDraw(bool full);
static void readBmDraw(bool full);        // ★ 2026-11-09: 书签列表
static void readJumpNumDraw(bool full);
static void readJumpNumEnter();
static void readOverviewDraw(bool full);
static void readProgressTick();
static void readWriteProgressFiles(bool updateLastBook);
static void readPreviewEnter(uint32_t page);
static void readJumpCommit(uint32_t page);
static void readJumpNumEnter();

static const uint8_t* readFont() {
  return g_readFontIdx == 0 ? Font_Chinese12
       : (g_readFontIdx == 1 ? Font_Chinese14 : Font_Chinese16);
}
static int readFontH() { return g_readFontIdx == 0 ? 12 : (g_readFontIdx == 1 ? 14 : 16); }
static int readLineH() { return g_readFontIdx == 0 ? 13 : (g_readFontIdx == 1 ? 15 : 18); }
static int readAsciiW(uint8_t c) { return g_readAsciiW[c & 0x7F]; }
static uint8_t readRefreshLimit() { return bk::BOOK_REF_READ[bk::g_set.refIdx]; }

// 应用当前字号: 更新 rd 布局 + 预计算 ASCII 宽度表 (与实际 u8g2 字体一致)
static void readApplyFont() {
  u8g2Fonts.setFont(readFont());
  for (int c = 0; c < 128; c++) {
    char tmp[2] = { (char)c, 0 };
    const int w = u8g2Fonts.getUTF8Width(tmp);
    g_readAsciiW[c] = (int8_t)((w > 0) ? (w + 1) : (readFontH() + 1));
  }
  rd::rdSetLayout((uint8_t)readFontH(), (uint8_t)readLineH(), readAsciiW);
}

// ---------------- 顶栏 ----------------

// ============================================================
// ★ 2026-11-09: 阅读书签 (数据层)
//   保存: /Novels/BookMark/<书名去扩展名>.LiwareSystemFiles
//   格式: 第一行 "LWBM1", 之后每行一个页码 (0 基)
// ============================================================
#define BM_MAX 64
static uint32_t g_bmPages[BM_MAX];
static int      g_bmN = 0;
static int      g_readBmSel = 0;
static int      g_readBmScroll = 0;
// ★ 2026-12-08 书签"双变"防误触: 第一次短按 MID 只把本页置为"待确认",
//   右侧画一个书签 + ⊕; 再按一次才真正写入。翻页/跳转时自动作废。
static int32_t  g_bmPendingPage = -1;

static bool bmPath(char* out, size_t n) {
  if (!rd::g_book.filename[0]) return false;
  char base[96];
  snprintf(base, sizeof(base), "%s", rd::g_book.filename);
  char* dot = strrchr(base, '.');
  if (dot && dot != base) *dot = '\0';
  snprintf(out, n, "/Novels/BookMark/%s.LiwareSystemFiles", base);
  return true;
}

//   clampToTotal: 切字号重排时旧页码可能超出新总页数, 那时要**保留**它们
//                 (由 bmRemapPages() 按比例重算), 不能直接丢掉。
static void bmLoad(bool clampToTotal = true) {
  g_bmN = 0;
  char p[160];
  if (!bmPath(p, sizeof(p))) return;
  File f = stg::open(p);
  if (!f) return;
  char line[24];
  int ln = 0;
  while (f.available() && g_bmN < BM_MAX) {
    int i = 0;
    while (f.available() && i < (int)sizeof(line) - 1) {
      const int c = f.read();
      if (c < 0 || c == '\n') break;
      if (c != '\r') line[i++] = (char)c;
    }
    line[i] = '\0';
    ln++;
    if (ln == 1) {
      if (strcmp(line, "LWBM1") != 0) { f.close(); g_bmN = 0; return; }
      continue;
    }
    if (!line[0]) continue;
    const long v = atol(line);
    if (v >= 0 && (!clampToTotal || (uint32_t)v < rd::g_book.totalPages))
      g_bmPages[g_bmN++] = (uint32_t)v;
  }
  f.close();
  Serial.printf("[书签] 载入 %d 个 (%s)\n", g_bmN, p);
}

static bool bmSave() {
  char p[160];
  if (!bmPath(p, sizeof(p))) return false;
  if (!stg::exists("/Novels/BookMark")) stg::mkdir("/Novels/BookMark");
  File f = stg::open(p, FILE_WRITE);
  if (!f) { Serial.println("[书签] ✗ 保存失败 (打不开文件)"); return false; }
  f.print("LWBM1\n");
  for (int i = 0; i < g_bmN; i++) f.printf("%u\n", (unsigned)g_bmPages[i]);
  f.close();
  return true;
}

// ★ 2026-12-08 按需求: 切字号导致总页数变化 → 书签页码按比例重算
//   书签存的是页码, 字号一变页码含义就变了 (3/210 可能变成 5/350)。
//   用"旧页 × 新总 / 旧总"换算, 去重后重新排序并落盘。
//   ★ 更精确的做法是经字符偏移 (rdPageForPhy) 换算, 但旧索引此刻已被新索引
//     覆盖, 拿不到旧页的物理偏移, 所以比例映射是这里唯一可用的手段。
static void bmRemapPages(uint32_t oldTotal, uint32_t newTotal) {
  if (!oldTotal || !newTotal || oldTotal == newTotal || g_bmN <= 0) return;
  int n = 0;
  for (int i = 0; i < g_bmN; i++) {
    uint64_t np = (uint64_t)g_bmPages[i] * newTotal / oldTotal;
    if (np >= newTotal) np = newTotal - 1;
    const uint32_t p = (uint32_t)np;
    bool dup = false;
    for (int k = 0; k < n; k++) if (g_bmPages[k] == p) { dup = true; break; }
    if (!dup) g_bmPages[n++] = p;
  }
  g_bmN = n;
  for (int i = 1; i < g_bmN; i++) {            // 插入排序, 保持升序
    const uint32_t v = g_bmPages[i];
    int j = i - 1;
    while (j >= 0 && g_bmPages[j] > v) { g_bmPages[j + 1] = g_bmPages[j]; j--; }
    g_bmPages[j + 1] = v;
  }
  bmSave();
  Serial.printf("[书签] 总页数 %u → %u, 书签页码已重算 (剩 %d 个)\n",
                (unsigned)oldTotal, (unsigned)newTotal, g_bmN);
}

static int bmFind(uint32_t page) {
  for (int i = 0; i < g_bmN; i++) if (g_bmPages[i] == page) return i;
  return -1;
}
static bool bmHas(uint32_t page) { return bmFind(page) >= 0; }

// 返回 true = 加上了书签; false = 删掉了
static bool bmToggle(uint32_t page) {
  const int k = bmFind(page);
  if (k >= 0) {
    for (int i = k; i < g_bmN - 1; i++) g_bmPages[i] = g_bmPages[i + 1];
    g_bmN--;
    Serial.printf("[书签] 删除第 %u 页 (剩 %d 个)\n", (unsigned)(page + 1), g_bmN);
    bmSave();
    return false;
  }
  if (g_bmN >= BM_MAX) { Serial.println("[书签] 已满 (64 个), 不再添加"); return false; }
  int pos = g_bmN;
  for (int i = 0; i < g_bmN; i++) if (g_bmPages[i] > page) { pos = i; break; }
  for (int i = g_bmN; i > pos; i--) g_bmPages[i] = g_bmPages[i - 1];
  g_bmPages[pos] = page;
  g_bmN++;
  Serial.printf("[书签] 添加第 %u 页 (共 %d 个)\n", (unsigned)(page + 1), g_bmN);
  bmSave();
  return true;
}

static void drawReadTopBar() {
  styleText(FONT_CN, C_INK(), C_PAPER());
  u8g2Fonts.setCursor(6, 16);
  TidelUI.smartPrint(g_timeColon);

  drawRadioIcons(49, 1);                       // WiFi / BT 图标 (右移 5px, 避免压时间)

  const char* ch = rd::rdChapterAt(rd::g_book.currentPage);
  char title[48], shown[48];
  if (ch && ch[0]) snprintf(title, sizeof(title), "%s", ch);
  else             snprintf(title, sizeof(title), "无章节");
  musicFitText(title, shown, sizeof(shown), 90);   // 章节名最多 90px, 不压右侧电池
  styleText(FONT_CN, C_INK(), C_PAPER());
  const int16_t tw = TidelUI.getStrWidth(shown);
  u8g2Fonts.setCursor(148 - tw / 2, 16);
  TidelUI.smartPrint(shown);

  // ★ 2026-11-09: 本页有书签 → 最右画书签图标, 电压/电池图标整体左移
  if (bmHas(rd::g_book.currentPage)) {
    drawBatteryIcon(266, 2, C_INK(), C_PAPER());
    drawBatteryText(262, 14, C_INK(), C_PAPER());
    display.drawBitmap(282, 3, Bookmark_StyleA_12, 12, 12, C_INK());
  } else {
    drawBatteryIcon(280, 2, C_INK(), C_PAPER());
    drawBatteryText(276, 14, C_INK(), C_PAPER());
  }
}

// ---------------- 正文 / 底部 ----------------
// ★ 2026-12-15 按需求: 阅读器上下标支持 (方程式用)
//   写法: ^{...} / _{...} / <sup>...</sup> / <sub>...</sub>
//   上下标用 Font_English_4x6 (4x6, 只保证英文字母与阿拉伯数字)
static void drawScriptText(const char* s, int16_t x, int16_t y) {
  u8g2Fonts.setForegroundColor(C_INK());
  u8g2Fonts.setBackgroundColor(C_PAPER());
  u8g2Fonts.setFontMode(0);
  u8g2Fonts.setFont(Font_English_4x6);
  u8g2Fonts.setCursor(x, y);
  u8g2Fonts.print(s);
}

// ★ 2026-12-16 按需求: 化学方程式兼容
//   · Unicode 上下标 (₂ ₂ ² ³ ⁺ ⁻ …) → "^{x}" / "_{x}" 标记
//   · ⇌ → "=" / ↓ → "v" / − (U+2212) → "-"  (12px/4x6 字体没有这些字形)
static uint32_t rdUtf8Decode(const char* s, int* len) {
  const uint8_t c = (uint8_t)s[0];
  int n = 1;
  uint32_t cp = c;
  if (c >= 0xF0 && c <= 0xF7)      { n = 4; cp = c & 0x07; }
  else if (c >= 0xE0)              { n = 3; cp = c & 0x0F; }
  else if (c >= 0xC0)              { n = 2; cp = c & 0x1F; }
  for (int i = 1; i < n; i++) {
    const uint8_t b = (uint8_t)s[i];
    if ((b & 0xC0) != 0x80) { n = 1; cp = (uint8_t)s[0]; break; }
    cp = (cp << 6) | (b & 0x3F);
  }
  *len = n;
  return cp;
}

// 1 = 下标, 2 = 上标, 0 = 非
static int scriptChar(uint32_t cp, char* out) {
  if (cp >= 0x2080 && cp <= 0x2089) { *out = (char)('0' + (cp - 0x2080)); return 1; }
  if (cp == 0x208A) { *out = '+'; return 1; }
  if (cp == 0x208B) { *out = '-'; return 1; }
  if (cp == 0x2070) { *out = '0'; return 2; }
  if (cp == 0x00B9) { *out = '1'; return 2; }
  if (cp == 0x00B2) { *out = '2'; return 2; }
  if (cp == 0x00B3) { *out = '3'; return 2; }
  if (cp >= 0x2074 && cp <= 0x2079) { *out = (char)('0' + (cp - 0x2070)); return 2; }
  if (cp == 0x207A) { *out = '+'; return 2; }
  if (cp == 0x207B) { *out = '-'; return 2; }
  return 0;
}

static void normalizeChem(const char* in, char* out, size_t n) {
  size_t o = 0;
  const char* p = in;
  while (*p && o + 8 < n) {
    int cl = 1;
    const uint32_t cp = rdUtf8Decode(p, &cl);
    char sc = 0;
    const int st = scriptChar(cp, &sc);
    if (st) {
      out[o++] = (st == 2) ? '^' : '_';
      out[o++] = '{';
      out[o++] = sc;
      out[o++] = '}';
      p += cl;
      continue;
    }
    if (cp == 0x21CC) { out[o++] = 1; p += cl; continue; }   // ⇌ → 控制码 0x01 (自绘位图)
    if (cp == 0x2212) { out[o++] = '-'; p += cl; continue; }  // −
    for (int i = 0; i < cl && o + 1 < n; i++) out[o++] = p[i];
    p += cl;
  }
  out[o] = 0;
}

// ★ 2026-12-16: 可逆号 ⇌ 位图 (12x8, 上箭头向右 + 下箭头向左)
//   12px 中文字体不含 U+21CC, 之前映射成 '=' 用户说没有可逆号 → 自绘。
static const uint8_t BM_REV[16] PROGMEM = {
  0x00, 0x00,
  0x00, 0x40,   // 上箭头: 右端 > 的上翼
  0x3F, 0xC0,   //         横线 + 箭头
  0x00, 0x40,   //         下翼
  0x10, 0x00,   // 下箭头: 左端 < 的上翼
  0x1F, 0xC0,   //         横线
  0x10, 0x00,   //         下翼
  0x00, 0x00,
};

static void drawReadLineScripted(const char* line, int16_t x, int16_t y) {
  // ★ 2026-12-15 按需求: Markdown 标题 —— 行首 "# " 用大一号字体, 去掉 # 标记。
  //   正文 12px → 14px, 14px → 16px, 16px 保持 16px (没有更大的中文字体)。
  if (line[0] == '#') {
    int hc = 0;
    while (line[hc] == '#') hc++;
    if (line[hc] == ' ') {
      // ★ 2026-12-15 按需求: 标题不放大, 改为**左侧 1px 竖线**标记 (见需求图)
      const int16_t th = (int16_t)readFontH();
      display.drawFastVLine((int16_t)(x - 3), (int16_t)(y - th + 2), th, C_INK());
      styleText(readFont(), C_INK(), C_PAPER());
      u8g2Fonts.setCursor(x, y);
      TidelUI.smartPrint(line + hc + 1);
      return;
    }
  }
  // ★ 2026-12-16: 化学式兼容 —— Unicode 上下标/⇌/↓/− 先规范成标记
  char norm[256];
  normalizeChem(line, norm, sizeof(norm));
  const char* p = norm;
  int16_t cx = x;
  char buf[96];
  int bl = 0;

  auto flush = [&]() {
    if (!bl) return;
    buf[bl] = 0;
    styleText(readFont(), C_INK(), C_PAPER());
    u8g2Fonts.setCursor(cx, y);
    TidelUI.smartPrint(buf);
    cx = (int16_t)(cx + TidelUI.getStrWidth(buf));
    bl = 0;
  };

  while (*p) {
    // ★ 2026-12-16: 可逆号 ⇌ (normalizeChem 把它转成 0x01)
    if (p[0] == 1) {
      flush();
      display.drawBitmap(cx, (int16_t)(y - 6), BM_REV, 12, 8, C_INK());
      cx = (int16_t)(cx + 12);
      p++;
      continue;
    }
    // ★ 2026-12-15 按需求: Markdown 粗体 **文字** → 黑底白字的反色遮罩
    if (p[0] == '*' && p[1] == '*') {
      const char* e = strstr(p + 2, "**");
      if (e) {
        flush();
        char bt[128];
        int n = (int)(e - (p + 2));
        if (n > 127) n = 127;
        memcpy(bt, p + 2, (size_t)n);
        bt[n] = 0;
        const int16_t w  = TidelUI.getStrWidth(bt);
        const int16_t th = (int16_t)readFontH();
        // ★ 2026-12-16 按需求: 反色块内部 3px / 外部 3px 间距, 保证可读性
        cx = (int16_t)(cx + 3);                                   // 外距 (前文字到黑底)
        display.fillRect(cx, (int16_t)(y - th - 2), (int16_t)(w + 6), (int16_t)(th + 6), C_INK());
        styleText(readFont(), C_PAPER(), C_INK());
        u8g2Fonts.setCursor((int16_t)(cx + 3), y);                // 内距 3px
        TidelUI.smartPrint(bt);
        styleText(readFont(), C_INK(), C_PAPER());
        cx = (int16_t)(cx + w + 6 + 3);                           // 黑底宽 + 外距
        p = e + 2;
        continue;
      }
    }
    if ((p[0] == '^' || p[0] == '_') && p[1] == '{') {
      const char* e = strchr(p + 2, '}');
      if (e) {
        flush();
        char sc[32];
        int n = (int)(e - (p + 2));
        if (n > 31) n = 31;
        memcpy(sc, p + 2, (size_t)n);
        sc[n] = 0;
        // ★ 2026-12-16: 偏移随字号放大 (12→3/4, 14→4/5, 16→5/6), 否则 14/16px 上标会变"中标"
        const int16_t upOff = (g_readFontIdx == 0) ? 3 : (g_readFontIdx == 1 ? 4 : 5);
        const int16_t dnOff = (g_readFontIdx == 0) ? 4 : (g_readFontIdx == 1 ? 5 : 6);
        const int16_t sy = (p[0] == '^') ? (int16_t)(y - upOff) : (int16_t)(y + dnOff);
        drawScriptText(sc, cx, sy);
        cx = (int16_t)(cx + u8g2Fonts.getUTF8Width(sc) + 1);   // ★ +1px 右移, 防与后续字重叠
        p = e + 1;
        continue;
      }
    }
    if (!strncmp(p, "<sup>", 5) || !strncmp(p, "<sub>", 5)) {
      const bool up = (p[2] == 'u');
      const char* cl = up ? "</sup>" : "</sub>";
      const char* e = strstr(p + 5, cl);
      if (e) {
        flush();
        char sc[32];
        int n = (int)(e - (p + 5));
        if (n > 31) n = 31;
        memcpy(sc, p + 5, (size_t)n);
        sc[n] = 0;
        const int16_t upOff = (g_readFontIdx == 0) ? 3 : (g_readFontIdx == 1 ? 4 : 5);
        const int16_t dnOff = (g_readFontIdx == 0) ? 4 : (g_readFontIdx == 1 ? 5 : 6);
        const int16_t sy = up ? (int16_t)(y - upOff) : (int16_t)(y + dnOff);
        drawScriptText(sc, cx, sy);
        cx = (int16_t)(cx + u8g2Fonts.getUTF8Width(sc) + 1);   // ★ +1px 右移
        p = e + 5;
        continue;
      }
    }
    if (bl < 95) buf[bl++] = *p;
    p++;
  }
  flush();
}

static void drawReadBody(const rd::ReadPage& pg, bool ok) {
  if (!ok) {
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* msg = "页面读取失败";
    const int16_t w = TidelUI.getStrWidth(msg);
    u8g2Fonts.setCursor((296 - w) / 2, 70);
    TidelUI.smartPrint(msg);
    return;
  }
  styleText(readFont(), C_INK(), C_PAPER());
  int y = rd::RD_AREA_TOP + readLineH() - 3;
  const int L = rd::g_book.linesPerPage;
  for (int i = 0; i < pg.lineCount && i < L; i++) {
    drawReadLineScripted(pg.lines[i], rd::RD_MARGIN_X, (int16_t)y);
    y += readLineH();
  }
}

// ★ 2026-12-08 按需求: 待确认书签的"书签 + 带圈加号"标记
//   画在正文右侧 (同需求截图的样式), 表示"再按一次 MID 才真正添加"。
//   预览模式不画。翻页/跳转后 g_bmPendingPage 会被清掉, 翻回来就是普通无书签状态。
static void drawBmPendingMark() {
  if (g_readPreview) return;
  if (g_bmPendingPage != (int32_t)rd::g_book.currentPage) return;
  // ★ 2026-12-08 按需求: 先铺**白底 + 1px 边框**把正文盖掉, 再画图标 ——
  //   原来是直接叠在文字上, 和正文互相干扰, 看不清。
  const int16_t bx = 268, by = 34, bw = 28, bh = 52;
  display.fillRect(bx, by, bw, bh, C_PAPER());
  display.drawRect(bx, by, bw, bh, C_INK());
  display.drawBitmap(276, 40, Bookmark_StyleA_12, 12, 12, C_INK());
  const int cx = 282, cy = 68, r = 8;
  display.drawCircle(cx, cy, r, C_INK());
  display.drawCircle(cx, cy, r - 1, C_INK());
  display.drawFastHLine(cx - 4, cy, 9, C_INK());
  display.drawFastHLine(cx - 4, cy + 1, 9, C_INK());
  display.drawFastVLine(cx, cy - 4, 9, C_INK());
  display.drawFastVLine(cx + 1, cy - 4, 9, C_INK());
}

static void drawReadBottom() {
  // ★ 预览确认模式: 底部提示 (任何操作都会返回快速翻页页)
  if (g_readPreview) {
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* hint = "页面预览中";
    const int16_t w = TidelUI.getStrWidth(hint);
    u8g2Fonts.setCursor((296 - w) / 2, 124);
    TidelUI.smartPrint(hint);
    return;
  }
  char buf[32];
  snprintf(buf, sizeof(buf), "%u / %u",
           (unsigned)(rd::g_book.currentPage + 1), (unsigned)rd::g_book.totalPages);
  styleText(FONT_CN, C_INK(), C_PAPER());
  u8g2Fonts.setCursor(6, 124);
  TidelUI.smartPrint(buf);

  const int pct = rd::g_book.totalPages
      ? (int)((uint64_t)(rd::g_book.currentPage + 1) * 100u / rd::g_book.totalPages) : 0;
  snprintf(buf, sizeof(buf), "%d%%", pct);
  const int16_t w = TidelUI.getStrWidth(buf);
  u8g2Fonts.setCursor(290 - w, 124);
  TidelUI.smartPrint(buf);
}

static void drawReadPage(bool full) {
  // ★ 预览模式显示目标页 (g_readPreviewPage), 否则显示当前页
  const uint32_t page = g_readPreview ? g_readPreviewPage : rd::g_book.currentPage;
  rd::ReadPage pg;
  // ★ 预览只读该页 (不建 350 页缓存); 正常阅读走页缓存
  const bool ok = g_readPreview ? rd::rdReadPageFromSD(page, pg)
                                : rd::rdGetPage(page, pg);
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();
    drawReadBody(pg, ok);
    drawBmPendingMark();      // ★ 2026-12-08: 待确认书签标记 (书签 + ⊕)
    drawReadBottom();
  } while (display.nextPage());
  display.setFullWindow();
}

// 全屏局刷一行提示 (载入/打开中)
static void drawReadNotice(const char* msg) {
  display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    styleText(FONT_CN, C_INK(), C_PAPER());
    const int16_t w = TidelUI.getStrWidth(msg);
    u8g2Fonts.setCursor((296 - w) / 2, 70);
    TidelUI.smartPrint(msg);
  } while (display.nextPage());
  display.setFullWindow();
}

// 索引构建进度页 (局刷; 构建任务在 Core0 并行跑, 这里只负责画)
static void drawReadIndexing(uint32_t done, uint32_t total) {
  display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* t = "正在构建索引…";
    int16_t w = TidelUI.getStrWidth(t);
    u8g2Fonts.setCursor((296 - w) / 2, 40);
    TidelUI.smartPrint(t);

    const int16_t bx = 20, by = 58, bw = 256, bh = 12;
    display.drawRect(bx, by, bw, bh, C_INK());
    int pct = total ? (int)((uint64_t)done * 100u / total) : 0;
    if (pct > 100) pct = 100;
    if (pct > 0) display.fillRect(bx + 1, by + 1, (int16_t)((bw - 2) * pct / 100), bh - 2, C_INK());

    char pb[16];
    snprintf(pb, sizeof(pb), "%d%%", pct);
    styleText(FONT_CN, C_INK(), C_PAPER());
    w = TidelUI.getStrWidth(pb);
    u8g2Fonts.setCursor((296 - w) / 2, by + bh + 18);
    TidelUI.smartPrint(pb);
  } while (display.nextPage());
  display.setFullWindow();
}

// ---------------- 打开流程 ----------------
static void readBuildTask(void* arg) {
  (void)arg;
  while (rd::g_building) {
    esp_task_wdt_reset();
    if (rd::rdBuildChunk()) break;
    vTaskDelay(1);                       // 让出 Core0, 触摸任务优先
  }
  vTaskDelete(nullptr);
}

static void readAfterIndex() {
  g_readPreview = false;          // ★ 打开/重建索引后绝不残留预览状态
  if (!rd::rdLoadIndex()) {
    g_readState = 0;
    drawReadNotice("索引读取失败, 请重试");
    return;
  }
  rd::rdProgressLoad();
  // ★ 2026-12-08: 切字号导致总页数变化 → 书签页码按比例重算
  //   (先 bmLoad(false) 保留越界旧页, 交给 bmRemapPages 换算; 否则新总页数
  //    更小时旧书签会被 bmLoad 直接丢弃)
  if (g_readOldTotal && rd::g_book.totalPages && rd::g_book.totalPages != g_readOldTotal) {
    bmLoad(false);
    bmRemapPages(g_readOldTotal, rd::g_book.totalPages);
  } else {
    bmLoad();                     // ★ 2026-11-09: 载入本书的书签
  }

  // ★ 改字号: 优先按"字符位置"(物理字节偏移) 回到原处 —— 页码会变, 但字符位置不变
  if (g_readKeepPhy) {
    const int32_t p = rd::rdPageForPhy(g_readKeepPhy);
    if (p >= 0) {
      rd::g_book.currentPage = (uint32_t)p;
      Serial.printf("[阅读] 重新排版: 字符偏移 %u → 新第 %u/%u 页\n",
                    (unsigned)g_readKeepPhy, (unsigned)(p + 1),
                    (unsigned)rd::g_book.totalPages);
    } else if (g_readOldTotal && rd::g_book.totalPages) {
      // ★ 2026-11-05: 字符偏移查不到 (新索引还没建好 / 读失败) **不要**当成第 1 页,
      //   回退到"旧页 × 新总 / 旧总" —— 否则用户看到的就是"切字号后跳回开头"。
      uint64_t np = (uint64_t)g_readOldPage * rd::g_book.totalPages / g_readOldTotal;
      if (np >= rd::g_book.totalPages) np = rd::g_book.totalPages - 1;
      rd::g_book.currentPage = (uint32_t)np;
      Serial.printf("[阅读] ⚠ 字符偏移查不到 (偏移 %u) → 回退比例映射: %u/%u → %u/%u\n",
                    (unsigned)g_readKeepPhy,
                    (unsigned)g_readOldPage, (unsigned)g_readOldTotal,
                    (unsigned)rd::g_book.currentPage, (unsigned)rd::g_book.totalPages);
    } else {
      Serial.printf("[阅读] ⚠ 字符偏移查不到且无比例信息 (偏移 %u) → 保持卡内进度\n",
                    (unsigned)g_readKeepPhy);
    }
    g_readKeepPhy = 0;
  } else if (g_readOldTotal && rd::g_book.totalPages) {
    // 兜底: 按旧页码比例映射
    uint64_t np = (uint64_t)g_readOldPage * rd::g_book.totalPages / g_readOldTotal;
    if (np >= rd::g_book.totalPages) np = rd::g_book.totalPages - 1;
    rd::g_book.currentPage = (uint32_t)np;
    Serial.printf("[阅读] 字号切换: 页码 %u/%u → %u/%u\n",
                  (unsigned)g_readOldPage, (unsigned)g_readOldTotal,
                  (unsigned)rd::g_book.currentPage, (unsigned)rd::g_book.totalPages);
  }
  g_readOldPage   = g_readOldTotal = 0;
  g_readNoPageMap = false;

  if (!rd::rdAllocCache()) {
    g_readState = 0;
    drawReadNotice("内存不足, 无法阅读");
    return;
  }
  // ★ 2026-12-11 按需求: 去掉"正在载入页面…"过渡页 —— 重建窗口本身比一次局刷还快,
  //   先刷提示等于白多一次 1.2s 局刷。失败时仍然提示。
  if (!rd::rdRebuildWindow(rd::g_book.currentPage)) {
    g_readState = 0;
    drawReadNotice("页面载入失败");
    return;
  }
  g_readState  = 3;
  g_screen     = SCR_READ_PAGE;
  g_readStep   = 0;
  g_bookLastAct = millis();
  drawReadPage(true);
  touchDropAll();
  // ★ 2026-11-03: 排版确定后立刻把页码落 NVS —— 否则重启/休眠后仍按
  //   旧字号下的页码恢复, 和新排版对不上 (表现为"进度跳回几十页前")。
  rd::rdProgressSave(true);
  // ★ 2026-11-04: 卡内文件也要同步写一次 —— 它里面带着 totalPages,
  //   下次打开 (包括换字号后重启) 才能判断"总页数变了, 要按比例换算"。
  readWriteProgressFiles(false);
}

static bool readStartBuild() {
  if (!rd::rdBuildStart()) return false;
  g_readState = 1;
  g_readBuildRefreshAt = 0;
  drawReadIndexing(0, rd::g_buildTotal);
  if (xTaskCreatePinnedToCore(readBuildTask, "rdBuild", 6144, nullptr, 1, nullptr, 0) != pdPASS) {
    // 任务创建失败 → 同步构建 (慢但能成)
    while (rd::g_building) { esp_task_wdt_reset(); if (rd::rdBuildChunk()) break; }
    g_readState = 0;
    if (!rd::g_buildOk) { drawReadNotice("索引构建失败"); return false; }
    readAfterIndex();
    return true;
  }
  return true;
}

static void readOpenBook(int idx) {
  if (idx < 0 || idx >= bk::g_bookN) return;
  if (!sdEnsure()) { Serial.println("[书库] SD 未就绪, 本次打开取消"); return; }
  // ★ 打开新书: 清掉上一本书的预览标志 (否则会用单页读取路径 → 卡断电时报"页面读取失败")
  g_readPreview = false;
  g_jumpTargetValid = false;
  // ★ 2026-11-05: 切字号的映射状态也必须清 —— 如果上一次重排中途失败 (索引构建失败 /
  //   用户退出), g_readKeepPhy 会残留; 下次打开**另一本书**时它会拿上一本的物理偏移
  //   去新书索引里二分, 直接跳到错误页码。
  g_readKeepPhy   = 0;
  g_readOldPage   = 0;
  g_readOldTotal  = 0;
  g_readNoPageMap = false;
  // ★ 索引构建 / 整窗载入会连续读 SD: 先确保音频任务不在读卡 (SD_MMC 非线程安全)
  ac::stopSync();
  bk::bookOrderTouch(bk::g_books[idx].name);   // 最近阅读优先
  g_bookReadIdx = idx;

  readApplyFont();
  const bk::BookItem& b = bk::g_books[idx];
  rd::rdOpenBook(b.path, b.name, b.size, b.mtime);
  readApplyFont();                    // ★ rdOpenBook 之后重新应用 (双保险, 防排版被重置)

  showLoadingPage("正在打开…");
  if (rd::rdLoadIndex()) { readAfterIndex(); return; }

  Serial.println("[阅读] 无有效索引 → 构建");
  if (!readStartBuild()) {
    if (g_readState == 0) drawReadNotice("索引构建失败");
  }
}

// ---------------- 翻页 / 跳转 / 退出 ----------------
static void readTurnPage(int dir) {
  if (rd::g_book.totalPages == 0) return;
  g_bmPendingPage = -1;            // ★ 2026-12-08: 翻页 → 待确认书签作废
  int64_t np = (int64_t)rd::g_book.currentPage + dir;
  if (np < 0) np = 0;
  if (np >= (int64_t)rd::g_book.totalPages) np = (int64_t)rd::g_book.totalPages - 1;
  if (np == (int64_t)rd::g_book.currentPage) return;
  rd::g_book.currentPage = (uint32_t)np;

  const bool outside = !rd::g_cacheValid ||
      rd::g_book.currentPage < rd::g_cacheStart || rd::g_book.currentPage > rd::g_cacheEnd;
  if (outside) {
    // ★ 2026-12-11 按需求: 不再先刷"正在载入页面…" —— 重建窗口比局刷快,
    //   多刷一次提示反而是累赘。
    rd::rdRebuildWindow(rd::g_book.currentPage);
  } else if (rd::rdNeedRebuild()) {
    rd::rdRebuildWindow(rd::g_book.currentPage);
  }

  g_readStep++;
  const uint8_t lim = readRefreshLimit();
  const bool full = (g_readStep >= lim);
  if (full) g_readStep = 0;
  drawReadPage(full);
  readProgressTick();
  g_bookLastAct = millis();
}

static void readGotoChapter(int dir) {
  if (rd::g_chapterN == 0) { Serial.println("[阅读] 本书没有章节, 忽略章节跳转"); return; }
  g_bmPendingPage = -1;            // ★ 2026-12-08: 跳转 → 待确认书签作废
  uint32_t cur = rd::g_book.currentPage;
  int32_t idx = -1;
  for (uint16_t i = 0; i < rd::g_chapterN; i++) {
    if (rd::g_chapters[i].page <= cur) idx = i;
    else break;
  }
  int32_t target = idx + dir;
  if (target < 0) target = 0;
  if (target >= (int32_t)rd::g_chapterN) target = (int32_t)rd::g_chapterN - 1;
  if (target == idx) return;
  rd::g_book.currentPage = rd::g_chapters[target].page;
  rd::rdRebuildWindow(rd::g_book.currentPage);
  drawReadPage(true);
  readProgressTick();
  g_bookLastAct = millis();
  Serial.printf("[阅读] 跳章 → %s (第 %u 页)\n",
                rd::g_chapters[target].title, (unsigned)(rd::g_book.currentPage + 1));
}

// ★ 2026-12-08 按需求: 长按 UP/DN 的"快速跳转"不只跳章节, 也跳书签。
//   做法: 把「章节起始页 ∪ 书签页」当成标记点集合, 朝按键方向取最近的一个。
//   两边都没有更近的标记点时才退回原来的章节跳转 (它自带边界夹取)。
static void readQuickJumpMark(int dir) {
  const uint32_t cur = rd::g_book.currentPage;
  int32_t best = -1;
  for (uint16_t i = 0; i < rd::g_chapterN; i++) {
    const uint32_t p = rd::g_chapters[i].page;
    if (dir < 0) { if (p < cur && (best < 0 || (int32_t)p > best)) best = (int32_t)p; }
    else         { if (p > cur && (best < 0 || (int32_t)p < best)) best = (int32_t)p; }
  }
  for (int i = 0; i < g_bmN; i++) {
    const uint32_t p = g_bmPages[i];
    if (dir < 0) { if (p < cur && (best < 0 || (int32_t)p > best)) best = (int32_t)p; }
    else         { if (p > cur && (best < 0 || (int32_t)p < best)) best = (int32_t)p; }
  }
  if (best < 0) { readGotoChapter(dir); return; }
  Serial.printf("[阅读] 快速跳转(%s) → 第 %d 页\n", dir < 0 ? "上" : "下", best + 1);
  readJumpCommit((uint32_t)best);
}

static void readExitToLibrary() {
  rd::rdProgressSave(true);
  readWriteProgressFiles(true);                 // ★ 退出阅读 → 写 Temp + LastBook
  g_screen = SCR_BOOK_LIST;
  g_bookLastAct = millis();
  sdEnsure();                                   // 顺序文件要读写, 卡可能已被空闲断电
  const int n = bk::bookScan();                 // 顺序变了 → 重排
  if (n < 0) { g_bookError = true; bookListDrawFull(); return; }
  g_bookSel = 0;                                 // 刚读的排在最前
  g_bookTop = 0;
  g_bookStep = 0;
  bookListDrawFull();
}

// ============================================================
// 阅读进度保存链 (2026-10-22 按需求)
// ------------------------------------------------------------
//   · 翻页累计 <50 页: 只更新内存
//   · ≥50 页: 更新 RTCRAM (深睡保持, 不写 flash)
//   · ≥100 页: 带书名写一次 NVS ("EEPROM"), 然后清累计从头开始
//   · 休眠: 写 /Novels/Temp/[书名].LiwareSystemFiles + LastBook.LiwareSystemFiles,
//           并把 IsReading (当前是否在阅读页) 写进 NVS
//   · 退出阅读/退出书库: 同样写 Temp + LastBook (IsReading 留到休眠再修订)
//   · 开机: IsReading=true → 找到最近书名 → 直接断点续读
// ============================================================
RTC_DATA_ATTR static uint32_t g_rtcRdPage  = 0;
RTC_DATA_ATTR static uint32_t g_rtcRdTotal = 0;
RTC_DATA_ATTR static char     g_rtcRdBook[64] = { 0 };
RTC_DATA_ATTR static uint8_t  g_rtcRdValid = 0;

static uint16_t g_rdPageDelta = 0;   // 距上次写 NVS 累计翻了多少页
static uint16_t g_rdFileDelta = 0;   // ★ 距上次写卡内进度文件累计翻了多少页

static void rdRtcStore() {
  g_rtcRdPage  = rd::g_book.currentPage;
  g_rtcRdTotal = rd::g_book.totalPages;
  snprintf(g_rtcRdBook, sizeof(g_rtcRdBook), "%s", rd::g_book.filename);
  g_rtcRdValid = 1;
}

// 每次翻页/跳转后调用 (页码可能已变)
static void readProgressTick() {
  if (!rd::g_book.totalPages) return;
  rd::rdProgressSave();                     // 只更新内存
  // ★ 2026-11-04: 卡内进度文件已经是"读进度"的唯一来源, 必须写得比 NVS 勤,
  //   否则挤断/强制关机/换卡会丢最近几十页。每 10 页写一次 Temp 文件
  //   (不带 LastBook, 少一次写)。
  if (++g_rdFileDelta >= 10) {
    g_rdFileDelta = 0;
    readWriteProgressFiles(false);
  }
  g_rdPageDelta++;
  if (g_rdPageDelta >= 50) rdRtcStore();    // 50 页: 进 RTCRAM
  if (g_rdPageDelta >= 100) {
    // 100 页: 带书名写一次 NVS ("EEPROM"), 清累计
    rd::rdProgressSave(true);
    if (g_prefsReady) {
      g_prefs.putString("book", rd::g_book.filename);
      g_prefs.putUInt("rpage", rd::g_book.currentPage);
    }
    g_rdPageDelta = 0;
    Serial.printf("[阅读] 进度写入 NVS (书名+第 %u 页), 累计清零\n",
                  (unsigned)(rd::g_book.currentPage + 1));
  }
}

// 写 Temp 进度文件 (书名/页码/总页数), 需要时同时更新 LastBook
static void readWriteProgressFiles(bool updateLastBook) {
  if (!rd::g_book.filename[0] || !rd::g_book.totalPages) return;
  if (!sdEnsure()) return;
  if (!stg::exists("/Novels/Temp")) stg::mkdir("/Novels/Temp");

  char path[200];
  snprintf(path, sizeof(path), "/Novels/Temp/%s.LiwareSystemFiles", rd::g_book.filename);
  File f = stg::open(path, FILE_WRITE);
  if (f) {
    f.printf("LWREAD1\n%s\n%u\n%u\n", rd::g_book.filename,
             (unsigned)rd::g_book.currentPage, (unsigned)rd::g_book.totalPages);
    f.close();
  }
  if (updateLastBook) {
    File lf = stg::open("/Novels/Temp/LastBook.LiwareSystemFiles", FILE_WRITE);
    if (lf) {
      lf.printf("LWLAST1\n%s\n%u\n%u\n", rd::g_book.filename,
                (unsigned)rd::g_book.currentPage, (unsigned)rd::g_book.totalPages);
      lf.close();
    }
  }
  Serial.printf("[阅读] 进度已写入 Temp/%s.LiwareSystemFiles%s\n",
                rd::g_book.filename, updateLastBook ? " + LastBook" : "");
}

static bool readScreenActive() {
  return g_screen == SCR_READ_PAGE || g_screen == SCR_READ_OVERVIEW ||
         g_screen == SCR_READ_TOC || g_screen == SCR_READ_JUMP ||
         g_screen == SCR_READ_SET || g_screen == SCR_READ_FONT ||
         g_screen == SCR_READ_FONTLIB;
}

// 休眠前调用: 强制写 NVS + 进度文件 + IsReading
static void readSaveOnSleep() {
  const bool inReading = readScreenActive();
  if (rd::g_book.filename[0] && rd::g_book.totalPages) {
    rd::rdProgressSave(true);
    readWriteProgressFiles(true);
    if (g_prefsReady) {
      g_prefs.putString("book", rd::g_book.filename);
      g_prefs.putUInt("rpage", rd::g_book.currentPage);
    }
  }
  if (g_prefsReady) g_prefs.putBool("isReading", inReading);
  Serial.printf("[阅读] 休眠保存: IsReading=%d (屏在阅读页=%d)\n",
                (int)inReading, (int)inReading);
}

// 开机: IsReading=true → 找最近书名 → 直接打开断点续读
static void readRestoreOnBoot() {
  if (!g_prefsReady) return;
  // ★ 2026-10-24 按需求: **冷启动 (上电/硬件复位) 不自动进阅读页**, 保持主界面;
  //   只有深睡唤醒 (按键/触摸唤醒) 才按 IsReading 续读。
  if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_UNDEFINED) {
    Serial.println("[阅读] 冷启动 (非深睡唤醒) → 不自动续读, 保持主界面");
    return;
  }
  if (!g_prefs.getBool("isReading", false)) return;
  const String bn = g_prefs.getString("book", "");
  if (!bn.length()) return;
  if (!sdEnsure()) return;
  if (bk::bookScan() <= 0) return;
  int idx = -1;
  for (int i = 0; i < bk::g_bookN; i++)
    if (!strcmp(bk::g_books[i].name, bn.c_str())) { idx = i; break; }
  if (idx < 0) { Serial.printf("[阅读] IsReading=true 但找不到《%s》\n", bn.c_str()); return; }
  Serial.printf("[阅读] 开机检测到 IsReading → 恢复《%s》\n", bn.c_str());
  readOpenBook(idx);
}

// 切字号: 重新排版 → 索引按字号命名自然失效 → 必要时重建
// 重新排版: 字号 / 缩进变化后重建索引
// ★ 必须先 sdEnsure(): SD 空闲 60 秒会被卸载并断电, 此时直接 open 会报
//   "[E][vfs_api.cpp:24] open(): File system is not mounted" 并卡在过渡页。
static void readRebuildLayout() {
  if (!sdEnsure()) {
    Serial.println("[阅读] ⚠ SD 未就绪, 无法重新排版");
    drawReadNotice("SD 卡未就绪");
    return;
  }
  const uint32_t oldPage  = rd::g_book.currentPage;
  const uint32_t oldTotal = rd::g_book.totalPages;
  // ★ 2026-11-03: 重排/建索引会连续读卡 —— 先停音频, SD_MMC 非线程安全,
  //   两边同时 open/seek 会偶发读错, 严重时直接崩。
  ac::stopSync();
  // ★ 按"字符位置"(物理字节偏移)保位: 字号变了页码会变, 但字符位置不变。
  //   重置类操作 (g_readNoPageMap) 不做任何映射。
  g_readKeepPhy = g_readNoPageMap ? 0 : rd::rdPagePhy(oldPage);
  // ★ 切字号前先把当前页落 NVS: 即使后面的映射失败, 也能按进度回来
  if (!g_readNoPageMap) rd::rdProgressSave(true);
  Serial.printf("[阅读] 重新排版: 旧第 %u/%u 页, 字符偏移=%u%s\n",
                (unsigned)(oldPage + 1), (unsigned)oldTotal, (unsigned)g_readKeepPhy,
                g_readNoPageMap ? " (重置: 不做页码映射)" : "");
  // ★ 必须先复制 path/filename: rdOpenBook 会 memset g_book, 直接传引用会把自己清空
  char pathCopy[200], fnCopy[128];
  snprintf(pathCopy, sizeof(pathCopy), "%s", rd::g_book.path);
  snprintf(fnCopy, sizeof(fnCopy), "%s", rd::g_book.filename);
  const uint32_t szCopy = rd::g_book.size;
  const uint32_t mtCopy = rd::g_book.mtime;
  readApplyFont();
  showLoadingPage("正在重新排版…");
  rd::rdOpenBook(pathCopy, fnCopy, szCopy, mtCopy);
  readApplyFont();                     // rdOpenBook 已保留 layout, 这里再确保一次
  g_readOldPage  = g_readNoPageMap ? 0 : oldPage;
  g_readOldTotal = g_readNoPageMap ? 0 : oldTotal;
  if (rd::rdLoadIndex()) { readAfterIndex(); return; }
  if (!readStartBuild()) {
    if (g_readState == 0) drawReadNotice("索引构建失败");
  }
}

// ============================================================
// ★★ 2026-11-03 按需求: 重置本书 / 重置缓存文件 ★★
// ------------------------------------------------------------
//   · 重置本书   : 清阅读进度 + 删本书**全部字号**索引 → 重建 → 回首页
//   · 重置缓存文件: 只删**当前字号**索引, 保留进度 → 重建 → 回当前进度
//   两者都要独占 SD (构建索引持续读卡), 所以先 ac::stopSync() 停音频。
//   g_readNoPageMap 让 readRebuildLayout/readAfterIndex **不做页码映射**,
//   否则会把刚清掉的进度又按旧页码"算回来"。
// ============================================================
static void readResetBookDo() {
  if (!rd::g_book.filename[0]) { Serial.println("[阅读] 没有打开的书, 忽略重置"); return; }
  if (!sdEnsure()) { drawReadNotice("SD 卡未就绪"); return; }
  ac::stopSync();                       // 构建索引要独占 SD
  Serial.printf("[阅读] 重置本书: %s (清进度 + 全部字号索引)\n", rd::g_book.filename);
  showLoadingPage("正在重置本书…");
  rd::rdProgressClear();
  rd::rdDeleteIndexFiles(true);
  g_readNoPageMap = true;
  readRebuildLayout();
}

static void readResetCacheDo() {
  if (!rd::g_book.filename[0]) { Serial.println("[阅读] 没有打开的书, 忽略重置"); return; }
  if (!sdEnsure()) { drawReadNotice("SD 卡未就绪"); return; }
  ac::stopSync();
  Serial.printf("[阅读] 重置缓存文件: %s (保留进度, 当前第 %u/%u 页)\n",
                rd::g_book.filename,
                (unsigned)(rd::g_book.currentPage + 1), (unsigned)rd::g_book.totalPages);
  showLoadingPage("正在重置缓存…");
  rd::rdProgressSave(true);             // ★ 先把当前页落 NVS, 重建后按它回来
  readWriteProgressFiles(false);        // ★ 卡内文件同样先落盘 (读进度只认它)
  rd::rdDeleteIndexFiles(false);
  g_readNoPageMap = true;
  readRebuildLayout();
}

// 书库设置: 重置选中的书 (不必先打开它)
static void bookResetDo(int idx, bool keepProgress) {
  if (idx < 0 || idx >= bk::g_bookN) { Serial.println("[书库] 没有选中的书"); return; }
  if (!sdEnsure()) { Serial.println("[书库] SD 未就绪, 无法重置"); return; }
  ac::stopSync();
  showLoadingPage(keepProgress ? "正在重置缓存…" : "正在重置本书…");
  readApplyFont();
  const bk::BookItem& b = bk::g_books[idx];
  // ★ 先用这本书建好 rd 上下文 (索引函数靠 filename/size 定位自己的索引),
  //   再删索引 / 清进度, 最后 readOpenBook() 走"无索引 → 构建"的正常流程。
  rd::rdOpenBook(b.path, b.name, b.size, b.mtime);
  if (!keepProgress) rd::rdProgressClear();
  rd::rdDeleteIndexFiles(!keepProgress);
  g_readNoPageMap = true;
  readOpenBook(idx);
  g_bookLastAct = millis();
}

static void readSwitchFont() {
  g_readFontIdx = (uint8_t)((g_readFontIdx + 1) % 3);
  if (g_prefsReady) g_prefs.putUChar("rdfont", g_readFontIdx);
  Serial.printf("[阅读] 字号切换 → %dpx, 重新排版\n", readFontH());
  readRebuildLayout();
}

// ---------------- 字体设置 (一级: 字库 / 缩进) ----------------
//   概览 → Aa → 本页; 「字库」MID → 字库列表 (二级); 「缩进」MID → 开/关
//   长按 MID 返回概览
static int g_readFontSel = 0;   // 0 = 字库, 1 = 缩进

static void readFontSetDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 38);
    TidelUI.smartPrint("字体设置");

    char libVal[40];
    snprintf(libVal, sizeof(libVal), "默认（自动匹配）%dpx", readFontH());
    const char* labels[2] = { "字库", "缩进" };
    const char* values[2] = { libVal, rd::g_book.indent ? "开" : "关" };
    for (int i = 0; i < 2; i++) {
      const int16_t y = 50 + i * 20;
      const bool sel = (i == g_readFontSel);
      if (sel) display.fillRect(0, y, 296, 20, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      u8g2Fonts.setCursor(14, y + 15);
      TidelUI.smartPrint(labels[i]);
      const int16_t w = TidelUI.getStrWidth(values[i]);
      u8g2Fonts.setCursor(282 - w, y + 15);
      TidelUI.smartPrint(values[i]);
    }

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 122);
    TidelUI.smartPrint("长按MID返回缩略页");
  } while (display.nextPage());
  display.setFullWindow();
}

static void readFontSetEnter() {
  g_readFontSel = 0;
  g_screen = SCR_READ_FONT;
  g_bookLastAct = millis();
  readFontSetDraw(true);
  Serial.printf("[阅读] 字体设置 (当前 %dpx)\n", readFontH());
}

// ---------------- 字库列表 (二级: 默认 / 文泉驿 12·14·16px) ----------------
static int g_readFontLibSel = 0;
static const uint8_t FONTLIB_PX[4]  = { 12, 12, 14, 16 };
static const uint8_t FONTLIB_IDX[4] = { 0, 0, 1, 2 };   // 选项 → g_readFontIdx

static void readFontLibDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 38);
    TidelUI.smartPrint("默认字体");

    for (int i = 0; i < 4; i++) {
      const int16_t y = 44 + i * 18;
      const bool sel = (i == g_readFontLibSel);
      if (sel) display.fillRect(0, y, 296, 18, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      u8g2Fonts.setCursor(14, y + 14);
      TidelUI.smartPrint(i == 0 ? "默认（自动匹配）" : "文泉驿 GB2312");
      char b[8];
      snprintf(b, sizeof(b), "%dpx", FONTLIB_PX[i]);
      const int16_t w = TidelUI.getStrWidth(b);
      u8g2Fonts.setCursor(282 - w, y + 14);
      TidelUI.smartPrint(b);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void readFontLibEnter() {
  g_readFontLibSel = (g_readFontIdx == 0) ? 0 : (g_readFontIdx == 1 ? 2 : 3);
  g_screen = SCR_READ_FONTLIB;
  g_bookLastAct = millis();
  readFontLibDraw(true);
}

static void readFontSetConfirm() {
  if (g_readFontSel == 0) {          // 字库 → 二级列表
    readFontLibEnter();
    return;
  }
  // 缩进: 影响折行 → 重新排版
  rd::g_book.indent = rd::g_book.indent ? 0 : 1;
  if (g_prefsReady) g_prefs.putBool("rdindent", rd::g_book.indent != 0);
  Serial.printf("[阅读] 缩进 = %s → 重新排版\n", rd::g_book.indent ? "开" : "关");
  readRebuildLayout();
}

static void readFontLibConfirm() {
  const uint8_t idx = FONTLIB_IDX[g_readFontLibSel];
  if (idx != g_readFontIdx) {
    g_readFontIdx = idx;
    if (g_prefsReady) g_prefs.putUChar("rdfont", g_readFontIdx);
    Serial.printf("[阅读] 字库切换 → %dpx, 重新排版\n", readFontH());
    readRebuildLayout();
    return;
  }
  g_screen = SCR_READ_FONT;
  readFontSetDraw(true);
}

// 整屏局刷重画当前书库/阅读页面 —— 供顶栏时间/电池刷新调用。
// ★ 阅读页顶栏与正文只隔 2px, 只刷顶栏一条容易削到第一行正文;
//   改成整屏局刷 (~1.2s, 只在跨分钟/电池状态变化时发生) 最稳。
static void readRedrawCurrent(bool full) {
  switch (g_screen) {
    case SCR_READ_PAGE:     drawReadPage(full);      break;
    case SCR_READ_OVERVIEW: readOverviewDraw(full);  break;
    case SCR_READ_TOC:      readTocDraw(full);       break;
    case SCR_READ_JUMP:     readJumpDraw(full);      break;
    case SCR_READ_JUMPNUM:  readJumpNumDraw(full);   break;
    case SCR_READ_BM:       readBmDraw(full);        break;
    case SCR_READ_SET:      readSetDraw(full);       break;
    case SCR_READ_FONT:     readFontSetDraw(full);   break;
    case SCR_READ_FONTLIB:  readFontLibDraw(full);   break;
    case SCR_BOOK_RESET:    bookResetDraw();         break;
    default:                drawTopBarStrip(drawBookTopBarCurrent); break;
  }
}

// ---------------- 概览模式 ----------------
static void drawReadIcon(int id, int16_t x, int16_t y, bool sel) {
  const uint16_t fg = sel ? C_PAPER() : C_INK();
  const uint16_t bg = sel ? C_INK()   : C_PAPER();
  if (sel) display.fillRect((int16_t)(x - 1), (int16_t)(y - 1), 14, 14, C_INK());
  // ★ 2026-10-23 按需求: 字号/目录/设置改用 PicData.h 里的 12x12 取模图标
  const unsigned char* bmp = nullptr;
  switch (id) {
    case 0: bmp = Fonts_StyleA_12;    break;   // 字号
    case 2: bmp = Menu_StyleA_12;     break;   // 目录
    case 3: bmp = Settings_StyleA_12; break;   // 设置
    default: break;                            // id 1 = 返回, 用线条箭头
  }
  if (bmp) {
    display.drawBitmap(x, y, bmp, 12, 12, fg);
    return;
  }
  // 返回书库: ← (线条)
  display.drawLine(x + 10, y + 6, x + 2, y + 6, fg);
  display.drawLine(x + 2, y + 6, x + 6, y + 2, fg);
  display.drawLine(x + 2, y + 6, x + 6, y + 10, fg);
}

static void readOverviewDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();

    // 工具栏: 返回箭头(最左) + 书名 + 字号/目录/设置(右侧)
    // ★ 2026-10-22 按需求: Aa 挪到原来返回箭头的位置, 返回箭头放到书名前面。
    {
      drawReadIcon(1, 4, 22, g_readIcon == 0);        // ← 返回 (最左)
      drawReadIcon(0, 226, 22, g_readIcon == 1);      // Aa 字号 (靠右)
      drawReadIcon(2, 248, 22, g_readIcon == 2);      // ≡ 目录
      drawReadIcon(3, 270, 22, g_readIcon == 3);      // ⚙ 设置 (贴右边缘)

      char title[48], shown[48];
      bk::bookTitleOf(rd::g_book.filename, title, sizeof(title));
      musicFitText(title, shown, sizeof(shown), 172);   // 返回箭头之后、Aa 之前
      styleText(FONT_CN, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(28, 36);
      TidelUI.smartPrint(shown);
    }

    // 正文区 50% 棋盘格虚化 (Kindle 式遮罩)
    // ★ 下边缘必须停在 112 (正文区底): 原来画到 118 会压住底部页码
    //   ("1 / 15  6%")，网点让那几个字看起来又脏又重影。
    for (int y = 38; y < 112; y++)
      for (int x = (y & 1); x < 296; x += 2)
        display.drawPixel(x, y, C_INK());

    drawReadBottom();
  } while (display.nextPage());
  display.setFullWindow();
}

static void readOverviewExec() {
  // 图标索引按**视觉顺序**: 0=返回(最左) 1=字号 2=目录 3=设置
  switch (g_readIcon) {
    case 0: readExitToLibrary(); break;   // 返回书库
    case 1: readFontSetEnter();  break;   // 字号 → 字体设置页 (默认 12px)
    case 2: readJumpEnter();     break;   // 跳转菜单 (打开目录 / 按页码跳转)
    case 3: readSetEnter();      break;   // 设置
  }
}

// ---------------- 目录 ----------------
#define READ_TOC_ROWS 6
static int readTocTotal() { return (int)rd::g_chapterN + 1; }   // 末尾 = 快速翻页

static void readTocDraw(bool full) {
  const int total = readTocTotal();
  if (g_readTocSel < 0) g_readTocSel = 0;
  if (g_readTocSel >= total) g_readTocSel = total - 1;
  int top = (g_readTocSel / READ_TOC_ROWS) * READ_TOC_ROWS;
  const int maxTop = (total > READ_TOC_ROWS) ? (total - READ_TOC_ROWS) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  g_readTocTop = top;

  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("目录");
    for (int i = 0; i < READ_TOC_ROWS; i++) {
      const int idx = g_readTocTop + i;
      if (idx >= total) break;
      const int16_t y = (int16_t)(21 + i * 16);
      const bool sel = (idx == g_readTocSel);
      if (sel) display.fillRect(0, y, 296, 16, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      char line[64];
      if (idx < (int)rd::g_chapterN) {
        snprintf(line, sizeof(line), "%s", rd::g_chapters[idx].title);
        char shown[64];
        musicFitText(line, shown, sizeof(shown), 230);
        u8g2Fonts.setCursor(6, y + 13);
        TidelUI.smartPrint(shown);
        char pg[16];
        snprintf(pg, sizeof(pg), "%u", (unsigned)(rd::g_chapters[idx].page + 1));
        const int16_t w = TidelUI.getStrWidth(pg);
        u8g2Fonts.setCursor(288 - w, y + 13);
        TidelUI.smartPrint(pg);
      } else {
        u8g2Fonts.setCursor(6, y + 13);
        TidelUI.smartPrint("快速翻页…");
      }
    }
    drawPageScrollbar(21, (int16_t)(READ_TOC_ROWS * 16), g_readTocTop, total, READ_TOC_ROWS);
  } while (display.nextPage());
  display.setFullWindow();
}

static void readTocEnter() {
  g_readTocSel = 0;
  for (uint16_t i = 0; i < rd::g_chapterN; i++)
    if (rd::g_chapters[i].page <= rd::g_book.currentPage) g_readTocSel = i;
  g_readTocTop = 0;
  g_screen = SCR_READ_TOC;
  g_bookLastAct = millis();
  readTocDraw(true);
}

static void readTocConfirm() {
  // ★ 跳转要读页: 先确保 SD 挂载 (卡可能已被空闲断电)
  if (!sdEnsure()) { Serial.println("[阅读] SD 未就绪, 目录跳转取消"); return; }
  if (g_readTocSel >= (int)rd::g_chapterN) { readJumpEnter(); return; }
  // ★ 2026-10-23 按需求: 目录选中 → 缓冲页 + 重建 350 页缓存
  readJumpCommit(rd::g_chapters[g_readTocSel].page);
}

// ---------------- 快速翻页 ----------------
// ============================================================
// 跳转 (2026-10-23 按需求改版)
//   ① 跳转菜单: 打开目录 / 按页码跳转
//   ② 页码页: 逐位调数字 (自高位向低位), 右侧「预览」「跳转」
//   ③ 预览确认: 阅读页显示目标页, 底部提示"单击MID确认跳转 · 长按MID返回"
//   (g_readPreview / g_readPreviewPage 定义在阅读区开头)
// ============================================================
static int      g_jumpMenuSel = 0;
static uint32_t g_jumpTarget = 0;
static int      g_jumpCursor = 0;   // 当前位 (0 = 最高位)
static int      g_jumpBtn = -1;     // -1 = 数字位, 0 = 预览, 1 = 跳转
static int      g_jumpDigits = 1;

static int jumpDigitsOf(uint32_t n) { int d = 1; while (n >= 10) { n /= 10; d++; } return d; }
static uint32_t jumpPow10(int e) { uint32_t v = 1; while (e-- > 0) v *= 10; return v; }

// ---- ① 跳转菜单 ----

// ---- 书签 UI (2026-11-09) ----
static const int BM_ROWS = 3;

// 只重画顶栏 (书签图标出现/消失 + 电压左右移动)
static void readTopBarRefresh() {
  display.setPartialWindow(0, 0, 296, 20);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();
  } while (display.nextPage());
  display.setFullWindow();
}

static void readBmDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 38);
    TidelUI.smartPrint("书签");

    if (g_bmN <= 0) {
      const char* m = "还没有书签";
      const int16_t w = TidelUI.getStrWidth(m);
      u8g2Fonts.setCursor((296 - w) / 2, 72);
      TidelUI.smartPrint(m);
    } else {
      for (int i = 0; i < BM_ROWS; i++) {
        const int k = g_readBmScroll + i;
        if (k >= g_bmN) break;
        const int16_t y = 44 + i * 24;
        const bool sel = (k == g_readBmSel);
        if (sel) display.fillRect(0, y, 296, 24, C_INK());

        const uint32_t pg = g_bmPages[k];
        const char* ch = rd::rdChapterAt(pg);
        char full[96], left[80], right[24];
        snprintf(full, sizeof(full), "%s 第 %u 页",
                 (ch && ch[0]) ? ch : "全书", (unsigned)(pg + 1));
        snprintf(right, sizeof(right), "%u / %u", (unsigned)(pg + 1),
                 (unsigned)rd::g_book.totalPages);

        // ★ 2026-11-10: 先量右侧页码宽度, 左侧(章节名 + 第 N 页)按剩余宽度截断
        //   —— 否则长章节名会和右侧页码叠在一起 (用户截图里的第二行)。
        styleText(FONT_VOLT, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
        const int16_t rw = TidelUI.getStrWidth(right);

        styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
        musicFitText(full, left, sizeof(left), 288 - rw - 16);
        u8g2Fonts.setCursor(8, y + 17);
        TidelUI.smartPrint(left);

        styleText(FONT_VOLT, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
        u8g2Fonts.setCursor(288 - rw, y + 17);
        TidelUI.smartPrint(right);
      }
    }

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 122);
    TidelUI.smartPrint("UP/DN选择 MID跳转 长按MID返回");
  } while (display.nextPage());
  display.setFullWindow();
}

static void readBmEnsureSel() {
  if (g_bmN <= 0) { g_readBmSel = 0; g_readBmScroll = 0; return; }
  if (g_readBmSel < 0) g_readBmSel = 0;
  if (g_readBmSel >= g_bmN) g_readBmSel = g_bmN - 1;
  if (g_readBmSel < g_readBmScroll) g_readBmScroll = g_readBmSel;
  if (g_readBmSel >= g_readBmScroll + BM_ROWS) g_readBmScroll = g_readBmSel - BM_ROWS + 1;
  if (g_readBmScroll < 0) g_readBmScroll = 0;
}

static void readBmEnter() {
  g_readBmSel = 0;
  g_readBmScroll = 0;
  readBmEnsureSel();
  g_screen = SCR_READ_BM;
  g_bookLastAct = millis();
  readBmDraw(true);
}

static void readJumpDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 38);
    TidelUI.smartPrint("跳转");
    // ★ 2026-11-09: 第三项「查看书签」
    const char* names[3] = { "打开目录", "按页码跳转", "查看书签" };
    for (int i = 0; i < 3; i++) {
      const int16_t y = 44 + i * 20;
      const bool sel = (i == g_jumpMenuSel);
      if (sel) display.fillRect(0, y, 296, 20, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      u8g2Fonts.setCursor(14, y + 15);
      TidelUI.smartPrint(names[i]);
    }
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 122);
    TidelUI.smartPrint("长按MID返回缩略页");
  } while (display.nextPage());
  display.setFullWindow();
}

static void readJumpEnter() {
  g_jumpMenuSel = 0;
  g_screen = SCR_READ_JUMP;
  g_bookLastAct = millis();
  readJumpDraw(true);
}

static void readJumpMenuConfirm() {
  if (g_jumpMenuSel == 0) { readTocEnter(); return; }
  if (g_jumpMenuSel == 1) { readJumpNumEnter(); return; }
  readBmEnter();                        // ★ 2026-11-09: 查看书签
}

// ---- ② 页码页 ----
static void readJumpNumDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawReadTopBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 40);
    TidelUI.smartPrint("快速翻页");
    u8g2Fonts.setCursor(8, 58);
    TidelUI.smartPrint("跳转到");

    char r1[24] = "按页码跳转", r2[48];
    snprintf(r2, sizeof(r2), "共%u页 · %d%%", (unsigned)rd::g_book.totalPages,
             rd::g_book.totalPages
               ? (int)((uint64_t)(g_jumpTarget + 1) * 100u / rd::g_book.totalPages) : 0);
    int16_t w = TidelUI.getStrWidth(r1);
    u8g2Fonts.setCursor(288 - w, 40);
    TidelUI.smartPrint(r1);
    w = TidelUI.getStrWidth(r2);
    u8g2Fonts.setCursor(288 - w, 58);
    TidelUI.smartPrint(r2);

    // 大数字 (逐位显示, 光标位加下划线)
    char ds[16];
    snprintf(ds, sizeof(ds), "%0*u", g_jumpDigits, (unsigned)g_jumpTarget);
    styleText(FONT_CLOCK, C_INK(), C_PAPER());
    const int16_t tw = TidelUI.getStrWidth(ds);
    int16_t dx = (int16_t)((210 - tw) / 2);
    if (dx < 6) dx = 6;
    u8g2Fonts.setCursor(dx, 100);
    TidelUI.smartPrint(ds);
    if (g_jumpBtn < 0) {
      // ★ 按比例分配宽度: FONT_CLOCK 的数字不等宽, 逐字符测量会错位
      const int16_t seg = (int16_t)(tw / (g_jumpDigits > 0 ? g_jumpDigits : 1));
      const int16_t cx  = (int16_t)(dx + seg * g_jumpCursor + 5);   // ★ 按需求右移 5px
      display.drawLine(cx, 104, (int16_t)(cx + seg - 3), 104, C_INK());
    }

    // 右侧按钮: 预览 / 跳转
    const char* btns[2] = { "预览", "跳转" };
    for (int i = 0; i < 2; i++) {
      const int16_t by = (int16_t)(68 + i * 22), bx = 236, bw = 54, bh = 20;
      const bool sel = (g_jumpBtn == i);
      display.fillRoundRect(bx, by, bw, bh, 5, sel ? C_INK() : C_PAPER());
      display.drawRoundRect(bx, by, bw, bh, 5, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      const int16_t w2 = TidelUI.getStrWidth(btns[i]);
      u8g2Fonts.setCursor(bx + (bw - w2) / 2, by + 15);
      TidelUI.smartPrint(btns[i]);
    }

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    const char* hint = "UP/DN调整，按MID切换光标，长按MID退出";
    u8g2Fonts.setCursor(6, 125);           // ★ 左对齐, 避开右侧「预览/跳转」按钮
    TidelUI.smartPrint(hint);
  } while (display.nextPage());
  display.setFullWindow();
}

static void readJumpNumEnter() {
  // ★ 2026-10-23: 从预览返回时保留用户输入的页码 (g_jumpTargetValid)
  if (!g_jumpTargetValid) {
    g_jumpTarget = rd::g_book.currentPage;
    g_jumpTargetValid = true;
  }
  if (g_jumpTarget >= rd::g_book.totalPages && rd::g_book.totalPages)
    g_jumpTarget = rd::g_book.totalPages - 1;
  g_jumpDigits = jumpDigitsOf(rd::g_book.totalPages ? rd::g_book.totalPages : 1);
  g_jumpDigits = (g_jumpDigits > 7) ? 7 : g_jumpDigits;
  g_jumpCursor = 0;
  g_jumpBtn = -1;
  g_screen = SCR_READ_JUMPNUM;
  g_bookLastAct = millis();
  readJumpNumDraw(true);
}

static void readJumpNumAdjust(int dir) {
  const uint32_t maxPage = rd::g_book.totalPages ? rd::g_book.totalPages - 1 : 0;
  if (g_jumpBtn >= 0) {
    // ★ 2026-12-08 按需求: 选择框按**上下方向**移动 ——
    //   屏幕上的竖直顺序是 预览(y=68) → 跳转(y=90), 所以 UP 到「预览」、
    //   DN 到「跳转」; 原来不分方向 (0↔1 来回切), 上下键手感是反的。
    g_jumpBtn = (dir > 0) ? 0 : 1;
    readJumpNumDraw(false);
    return;
  }
  const int shift = g_jumpDigits - 1 - g_jumpCursor;
  const uint32_t step = jumpPow10(shift);
  if (dir > 0) g_jumpTarget = (g_jumpTarget + step > maxPage) ? maxPage : (g_jumpTarget + step);
  else         g_jumpTarget = (g_jumpTarget >= step) ? (g_jumpTarget - step) : 0;
  readJumpNumDraw(false);
}

static void readJumpNumConfirm() {
  if (g_jumpBtn == 0) { readPreviewEnter(g_jumpTarget); return; }   // 预览: 只读该页
  if (g_jumpBtn == 1) { readJumpCommit(g_jumpTarget);   return; }   // 跳转: 缓冲页 + 350 页
  if (g_jumpCursor < g_jumpDigits - 1) g_jumpCursor++;
  else { g_jumpCursor = 0; g_jumpBtn = 0; }
  readJumpNumDraw(false);
}

// ---- ③ 预览确认 ----
static void readPreviewEnter(uint32_t page) {
  if (!sdEnsure()) { Serial.println("[阅读] SD 未就绪, 无法预览"); return; }
  if (rd::g_book.totalPages == 0) return;
  if (page >= rd::g_book.totalPages) page = rd::g_book.totalPages - 1;
  g_readPreviewFrom = rd::g_book.currentPage;
  g_readPreviewPage = page;
  g_readPreview = true;
  g_screen = SCR_READ_PAGE;
  g_bookLastAct = millis();
  drawReadPage(true);
  Serial.printf("[阅读] 预览第 %u 页 (MID 确认 / 长按 MID 返回)\n", (unsigned)(page + 1));
}

static void readPreviewConfirm() {
  // ★ 2026-10-23: 预览页不再原地确认 —— 改为"跳转"按钮/目录选中 → 缓冲页 + 350 页
  readJumpCommit(g_readPreviewPage);
}

// 正式跳转: 缓冲页提示 + 重建 350 页缓存
static void readJumpCommit(uint32_t page) {
  if (!sdEnsure()) { drawReadNotice("SD 卡未就绪"); return; }
  if (rd::g_book.totalPages == 0) return;
  if (page >= rd::g_book.totalPages) page = rd::g_book.totalPages - 1;
  g_readPreview = false;
  g_jumpTargetValid = false;           // 跳转完成后, 下次进快速翻页从当前页开始
  g_bmPendingPage   = -1;              // ★ 2026-12-08: 跳转 → 待确认书签作废
  g_screen = SCR_READ_PAGE;
  // ★ 2026-12-11 按需求: 不再刷"正在载入页面…"过渡页 —— 重建窗口比一次局刷更快。
  rd::g_book.currentPage = page;
  if (!rd::rdRebuildWindow(page)) { drawReadNotice("页面载入失败"); return; }
  g_readStep = 0;
  drawReadPage(true);
  readProgressTick();
  g_bookLastAct = millis();
}

static void readPreviewCancel() {
  g_readPreview = false;
  rd::g_book.currentPage = g_readPreviewFrom;
  rd::rdRebuildWindow(rd::g_book.currentPage);
  drawReadPage(true);
  g_bookLastAct = millis();
}

// ---------------- 阅读设置 ----------------
// ★ 2026-11-03 按需求: 增加「重置本书」「重置缓存文件」(共 7 项)
//   → 6 行可视 + 滚动窗口 (g_readSetTop), 行高 18 → 16。
#define READ_SET_ITEMS    7
#define READ_SET_VISIBLE  6
static const char* const READ_SET_LABEL[READ_SET_ITEMS] = {
  "字号", "刷新频次", "阅读超时", "屏幕断电",
  "重置本书", "重置缓存文件", "返回书库"
};
static int g_readSetTop = 0;

static void readSetClampTop() {
  const int maxTop = (READ_SET_ITEMS > READ_SET_VISIBLE)
                     ? (READ_SET_ITEMS - READ_SET_VISIBLE) : 0;
  if (g_readSetSel < g_readSetTop) g_readSetTop = g_readSetSel;
  if (g_readSetSel >= g_readSetTop + READ_SET_VISIBLE)
    g_readSetTop = g_readSetSel - READ_SET_VISIBLE + 1;
  if (g_readSetTop < 0) g_readSetTop = 0;
  if (g_readSetTop > maxTop) g_readSetTop = maxTop;
}

static void readSetValue(int i, char* out, size_t n) {
  switch (i) {
    case 0: snprintf(out, n, "%d", readFontH()); break;
    case 1: snprintf(out, n, "%s", bk::BOOK_REF_NAME[bk::g_set.refIdx]);  break;
    case 2: snprintf(out, n, "%s", bk::BOOK_SLEEP_NAME[bk::g_set.sleepIdx]); break;
    case 3: snprintf(out, n, "%s", bk::BOOK_OFF_NAME[bk::g_set.offIdx]);   break;
    default: out[0] = 0; break;
  }
}

static void readSetDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("阅读设置");
    readSetClampTop();
    for (int r = 0; r < READ_SET_VISIBLE; r++) {
      const int i = g_readSetTop + r;
      if (i >= READ_SET_ITEMS) break;
      const int16_t y = (int16_t)(22 + r * 16);
      const bool sel = (i == g_readSetSel);
      if (sel) display.fillRect(0, y, 296, 16, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      u8g2Fonts.setCursor(8, y + 13);
      TidelUI.smartPrint(READ_SET_LABEL[i]);

      char v[32];
      readSetValue(i, v, sizeof(v));
      if (v[0]) {
        const int16_t w = TidelUI.getStrWidth(v);
        u8g2Fonts.setCursor(288 - w, y + 14);
        TidelUI.smartPrint(v);
      }
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void readSetEnter() {
  g_readSetSel = 0;
  g_readSetTop = 0;
  g_screen = SCR_READ_SET;
  g_bookLastAct = millis();
  readSetDraw(true);
}

static void readSetConfirm() {
  switch (g_readSetSel) {
    case 0: readSwitchFont(); return;          // 切字号 (重建后回阅读页)
    case 1: bk::g_set.refIdx = (uint8_t)((bk::g_set.refIdx + 1) % bk::BOOK_REF_N); break;
    case 2: {
      bk::g_set.sleepIdx = (uint8_t)((bk::g_set.sleepIdx + 1) % bk::BOOK_SLEEP_N);
      if (bk::BOOK_OFF_SEC[bk::g_set.offIdx] > bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) {
        uint8_t k = bk::g_set.offIdx;
        while (k > 0 && bk::BOOK_OFF_SEC[k] > bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) k--;
        bk::g_set.offIdx = k;
      }
      break;
    }
    case 3: {
      uint8_t k = bk::g_set.offIdx;
      for (int i = 0; i < bk::BOOK_OFF_N; i++) {
        k = (uint8_t)((k + 1) % bk::BOOK_OFF_N);
        if (bk::BOOK_OFF_SEC[k] <= bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx]) break;
      }
      bk::g_set.offIdx = k;
      break;
    }
    case 4: bookResetAsk(1, -1); return;   // ★ 重置本书: 二次确认
    case 5: readResetCacheDo();  return;   // ★ 重置缓存文件: 直接执行
    case 6: readExitToLibrary(); return;   // 返回书库
    default: return;
  }
  bookSetSave();
  readSetDraw(false);
}

// ---------------- loop: 索引构建收尾 ----------------
static inline void sleepNoteInput();   // 前置声明 (定义在休眠段)

static void readTick() {
  if (g_readState != 1) return;
  if (millis() - g_readBuildRefreshAt > 600) {
    g_readBuildRefreshAt = millis();
    drawReadIndexing(rd::g_buildDone, rd::g_buildTotal);
  }
  if (!rd::g_building) {
    g_readState = 0;
    if (!rd::g_buildOk) { drawReadNotice("索引构建失败"); return; }
    readAfterIndex();
    // ★ 2026-11-05: 小说缓存(索引)刚做完 → 重置全局休眠计时。
    //   构建长篇要几十秒且期间没有按键, 不重置的话"刚做完就自动休眠"。
    sleepNoteInput();
    g_bookLastAct = millis();
  }
}

// ---------------- 错误页 / 进入 / 退出 ----------------
static void bookErrorDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("我的书库");
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = "SD 卡未就绪";
    const char* l2 = "请插入 SD 卡后重试";
    const char* l3 = "长按 MID 返回主界面";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 52);
    TidelUI.smartPrint(l1);
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 74);
    TidelUI.smartPrint(l2);
    w = TidelUI.getStrWidth(l3);
    u8g2Fonts.setCursor((296 - w) / 2, 96);
    TidelUI.smartPrint(l3);
  } while (display.nextPage());
}

static void bookListEnter() {
  showLoadingPage("正在读取书库……");

  g_bookError = false;
  // ★ SD 可能被 sdTick 空闲断电 → 先按需上电挂载 (顺带补齐 /Novels 与根目录 txt 迁移)
  if (!sdEnsure()) {
    g_bookError = true;
    g_screen = SCR_BOOK_LIST;
    g_bookLastAct = millis();
    Serial.println("[书库] SD 未就绪 → 显示专用提示页");
    bookErrorDraw();
    touchDropAll();
    return;
  }

  const int n = bk::bookScan();
  g_bookStep = 0;
  g_bookSel  = 0;
  g_bookTop  = 0;
  g_bookLastAct = millis();
  g_screen = SCR_BOOK_LIST;

  if (n < 0) {
    g_bookError = true;
    Serial.println("[书库] SD 未就绪或 /Novels 打不开 → 显示专用提示页");
    bookErrorDraw();
    touchDropAll();
    return;
  }
  Serial.printf("[书库] 进入: %d 本\n", n);
  bookListDrawFull();
  touchDropAll();
}

static void bookListExit() {
  if (g_bookEpdOff) bookEpdPowerOn();       // 先恢复屏幕电源, 否则主界面画不出来
  readWriteProgressFiles(true);             // ★ 书库 → 主界面: 进度落盘 (IsReading 留到休眠)
  g_screen = SCR_MAIN;
  drawFull();
  bk::bookBufRelease();                     // 135KB 还给 PSRAM
  rd::rdReleaseCache();                     // ★ 阅读页缓存 (~193KB) 也一起还回去
  g_bookStep = 0;
  g_bookLastAct = millis();
}

// ============================================================
// 应用 (2026-10-23): 3x2 网格 + MoonDrop Link 耳机控制
// ------------------------------------------------------------
//   应用页: 第一格 MoonDrop Link (LOGO), 第六格 Exit; UP/DN 选, MID 进入
//   MoonDrop 页: 电量 / 增益 / 降噪 / 指示灯; MID 进多选页, 长按 MID 返回
//   多选页: UP/DN 切换, MID 确认
//   ★ SPP/GAIA 尚未接入, 先显示缓存/占位数据 (后续在 appMoonDropEnter 里初始化)
// ============================================================
static int  g_appSel = 0;        // 0..5
static int  g_mdSel  = 0;        // 0=刷新 1=增益 2=降噪 3=指示灯 4=持久化
static int  g_mdGain = 0;        // 0=高 1=中 2=低
static int  g_mdAnc  = 4;        // 设备码 (4=自适应)
static int  g_mdLed  = 1;        // 0=关 1=开
static bool g_gaiaPersist = false;   // 持久化对端控制 (离开应用不销毁 SPP)
static bool g_gaiaPopupOn = true;    // Moondrop 弹窗开关 (NVS gaiaPopup)
static GuiScreen g_moondropBack = SCR_MAIN;   // 进入 Moondrop Link 之前的页面 (退出返回)
static bool g_mdUnavailable = false; // 未检测到 Moondrop 设备
static int  g_mdNoDevSel = 0;        // 0=去连接 1=关闭
static int  g_pickSel = 0;
static int  g_pickKind = 0;      // 0=增益 1=降噪

static const char* mdAncName(int m) {
  switch (m) {
    case 0:  return "关闭";
    case 1:  return "降噪";
    case 2:  return "通透";
    case 3:  return "抗风噪";
    case 4:  return "自适应降噪";
    // ★ 2026-10-24: 水月雨固件在握手异常时会报一个"未知档"(5)。
    //   按需求把它**映射显示为降噪**; 该档只读 —— 多选页只提供 0..4,
    //   永远不会把它写回设备 (写入未知档可能损坏耳机)。
    case 5:  return "降噪";
    default: return "降噪";
  }
}
static const char* mdGainName(int g) { return g == 0 ? "高增益" : (g == 1 ? "中增益" : "低增益"); }

// ============================================================
// ★ 2026-12-11 按需求: 播放页 / 歌词页顶栏的耳机状态指示
// ------------------------------------------------------------
//   数据来源: GAIA (SPP) 的 g_gaiaBattL/R 与 g_gaiaAnc —— gaiaQueryAll() 排队查询
//   (每 60s 一次, 见 moondropAutoSppTick), 弹窗事件也会顺带刷新。
//   显示规则:
//     · 仅 MOONDROP 家族 + SPP 就绪 + 至少一边电量 > 0 时才显示
//     · 电量 0 视为该耳离线
//     · 在线边: **黑底白字** L/R 圆标 + 该边电量
//     · 离线边: **白底黑字** L/R 圆标, 不显示电量
//     · 圆标直径 12px, 内嵌 6x8 字模 (L/R 字样高 6px)
//   位置: 时间右侧的空白区 (x≈70 起), 到 226 为止给电压/电池让位。
// ============================================================
static bool btIsMoonDropFamily(const char* name);   // 定义在文件后部

// ★ 2026-12-15 按需求: L 的顶部横线去掉 (原 0x78 会被看成 "[") —— 只留左竖 + 底横
static const uint8_t BM_BUD_L[8] PROGMEM = { 0x60,0x60,0x60,0x60,0x60,0x60,0x78,0x00 };
static const uint8_t BM_BUD_R[8] PROGMEM = { 0x78,0x6C,0x6C,0x78,0x6C,0x6C,0x6C,0x00 };

static void drawBudCircle(int16_t cx, int16_t cy, bool left, bool online) {
  if (online) {
    display.fillCircle(cx, cy, 6, C_INK());
    display.drawBitmap((int16_t)(cx - 3), (int16_t)(cy - 4), left ? BM_BUD_L : BM_BUD_R,
                       6, 8, C_PAPER());
  } else {
    display.fillCircle(cx, cy, 6, C_PAPER());
    display.drawCircle(cx, cy, 6, C_INK());
    display.drawBitmap((int16_t)(cx - 3), (int16_t)(cy - 4), left ? BM_BUD_L : BM_BUD_R,
                       6, 8, C_INK());
  }
}

static void drawEarbudHud() {
  if (!btIsMoonDropFamily(g_peerName)) return;
  if (!g_gaiaReady) return;
  const bool hasL = (g_gaiaBattL > 0);
  const bool hasR = (g_gaiaBattR > 0);
  if (!hasL && !hasR) return;

  int16_t       x  = 70;
  const int16_t cy = 10;

  drawBudCircle((int16_t)(x + 6), cy, true, hasL);
  x += 14;
  if (hasL) {
    char b[8];
    snprintf(b, sizeof(b), "%d%%", (int)g_gaiaBattL);
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(x, 14);
    TidelUI.smartPrint(b);
    x = (int16_t)(x + TidelUI.getStrWidth(b) + 2);
  }

  drawBudCircle((int16_t)(x + 6), cy, false, hasR);
  x += 14;
  if (hasR) {
    char b[8];
    snprintf(b, sizeof(b), "%d%%", (int)g_gaiaBattR);
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(x, 14);
    TidelUI.smartPrint(b);
    x = (int16_t)(x + TidelUI.getStrWidth(b) + 2);
  }

  if (x < 226) {                      // 与右侧电压/电池留出余量
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(x, 14);
    TidelUI.smartPrint(mdAncName(g_mdAnc));
  }
}

static void appDrawGrid(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawCtrlTopBar();
    for (int i = 0; i < 6; i++) {
      const int16_t x = (int16_t)(12 + (i % 3) * 96);
      const int16_t y = (int16_t)((i < 3) ? 24 : 76);
      const int16_t w = 88, h = 34;
      const bool sel = (i == g_appSel);
      if (sel) display.fillRoundRect((int16_t)(x - 2), (int16_t)(y - 2), (int16_t)(w + 4), (int16_t)(h + 4), 6, C_INK());
      display.fillRoundRect(x, y, w, h, 5, C_PAPER());
      display.drawRoundRect(x, y, w, h, 5, C_INK());
      if (i == 0) {
        display.drawBitmap((int16_t)(x + (w - 72) / 2), (int16_t)(y + (h - 19) / 2),
                           Moondrop_Logo_72, 72, 19, C_INK());
      } else if (i == 1) {
        // ★ 固件更新: 自绘"向下箭头 + 底座" (不占字库/位图资源)
        const int16_t cx = (int16_t)(x + w / 2), cy = (int16_t)(y + h / 2);
        display.drawLine(cx, (int16_t)(cy - 12), cx, (int16_t)(cy + 4), C_INK());
        display.drawLine((int16_t)(cx - 6), (int16_t)(cy - 2), cx, (int16_t)(cy + 4), C_INK());
        display.drawLine((int16_t)(cx + 6), (int16_t)(cy - 2), cx, (int16_t)(cy + 4), C_INK());
        display.drawLine((int16_t)(cx - 8), (int16_t)(cy + 9), (int16_t)(cx + 8),
                         (int16_t)(cy + 9), C_INK());
      } else if (i == 2) {
        // ★ 脚本: 画一个 ">_" 终端符号 (不占位图资源)
        const int16_t cx = (int16_t)(x + w / 2), cy = (int16_t)(y + h / 2);
        display.drawLine((int16_t)(cx - 9), (int16_t)(cy - 7), (int16_t)(cx - 3), cy, C_INK());
        display.drawLine((int16_t)(cx - 3), cy, (int16_t)(cx - 9), (int16_t)(cy + 7), C_INK());
        display.drawLine((int16_t)(cx), (int16_t)(cy + 7), (int16_t)(cx + 9), (int16_t)(cy + 7), C_INK());
      } else if (i == 5) {
        // Exit: 圆圈 + 右箭头
        display.drawCircle((int16_t)(x + w / 2), (int16_t)(y + h / 2), 7, C_INK());
        display.drawLine((int16_t)(x + w / 2 - 4), (int16_t)(y + h / 2), (int16_t)(x + w / 2 + 3), (int16_t)(y + h / 2), C_INK());
        display.drawLine((int16_t)(x + w / 2 + 3), (int16_t)(y + h / 2), (int16_t)(x + w / 2), (int16_t)(y + h / 2 - 3), C_INK());
        display.drawLine((int16_t)(x + w / 2 + 3), (int16_t)(y + h / 2), (int16_t)(x + w / 2), (int16_t)(y + h / 2 + 3), C_INK());
      }
      styleText(FONT_CN, C_INK(), C_PAPER());
      const char* nm = (i == 0) ? "Moondrop Link"
                     : (i == 1) ? "固件更新"
                     : (i == 2) ? "脚本"
                     : (i == 5) ? "Exit" : "";
      const int16_t tw = TidelUI.getStrWidth(nm);
      u8g2Fonts.setCursor((int16_t)(x + (w - tw) / 2), (int16_t)(y + h + 11));
      TidelUI.smartPrint(nm);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

// ★ 2026-12-08 按需求: Moondrop Link 里的设备名 = 蓝牙名 + 中文译名
//   PUDDING → 布丁 / MIRAGE → 水月雨·初音未来 海市蜃楼 /
//   ENDLESS SUMMER → 水月雨·洛天依 无尽之夏。认不出的型号只显示原名。
static const char* mdDevDisplayName(char* out, size_t n) {
  // ★ g_moondropName 定义在文件后部 (classic 连接回调处), 这里用已在前面声明的
  //   g_peerName (最近一次经典连接的目标设备名), 两者内容一致。
  const char* raw = (g_peerName && g_peerName[0]) ? g_peerName : "";
  char up[64];
  snprintf(up, sizeof(up), "%s", raw);
  for (char* p = up; *p; p++) *p = (char)toupper((unsigned char)*p);
  const char* cn = nullptr;
  if      (strstr(up, "PUDDING"))        cn = "布丁";
  else if (strstr(up, "ENDLESS SUMMER")) cn = "水月雨·洛天依 无尽之夏";
  else if (strstr(up, "MIRAGE"))         cn = "水月雨·初音未来 海市蜃楼";
  if (cn) snprintf(out, n, "%s  %s", raw, cn);
  else    snprintf(out, n, "%s", raw[0] ? raw : "MOONDROP 设备");
  return out;
}

static void appMoonDropDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    g_topBarTitle = "MOONDROP Link";     // ★ 2026-12-08: 顶栏显示本页名字
    drawCtrlTopBar();
    g_topBarTitle = nullptr;

    // ★ 未检测到 Moondrop 设备: 图一布局 (LOGO + 提示 + 两个按钮)
    if (g_mdUnavailable) {
      display.drawBitmap((296 - 72) / 2, 26, Moondrop_Logo_72, 72, 19, C_INK());
      styleText(FONT_CN, C_INK(), C_PAPER());
      const char* t = "Moondrop Link";
      int16_t w = TidelUI.getStrWidth(t);
      u8g2Fonts.setCursor((296 - w) / 2, 60);
      TidelUI.smartPrint(t);
      const char* m = "未检测到Moondrop设备，暂无法使用";
      w = TidelUI.getStrWidth(m);
      u8g2Fonts.setCursor((296 - w) / 2, 80);
      TidelUI.smartPrint(m);
      const char* bn[2] = { "打开蓝牙 去连接设备", "关闭Moondrop Link" };
      const int16_t bx[2] = { 8, 154 };
      const int16_t bw[2] = { 136, 134 };
      for (int i = 0; i < 2; i++) {
        const bool sel = (i == g_mdNoDevSel);
        display.fillRect(bx[i], 100, bw[i], 22, sel ? C_INK() : C_PAPER());
        display.drawRect(bx[i], 100, bw[i], 22, C_INK());
        styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
        const int16_t tw = TidelUI.getStrWidth(bn[i]);
        u8g2Fonts.setCursor(bx[i] + (bw[i] - tw) / 2, 116);
        TidelUI.smartPrint(bn[i]);
      }
      continue;
    }

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 40);
    {
      char dn[96], shown[96];
      mdDevDisplayName(dn, sizeof(dn));
      musicFitText(dn, shown, sizeof(shown), 280);   // 长译名按宽度截断, 不压右侧「刷新」
      TidelUI.smartPrint(shown);
    }
    u8g2Fonts.setCursor(8, 56);
    char batt[40];
    {
      char l[8], r[8], c[8];
      if (g_gaiaBattL >= 0) snprintf(l, sizeof(l), "%d%%", (int)g_gaiaBattL); else snprintf(l, sizeof(l), "--");
      if (g_gaiaBattR >= 0) snprintf(r, sizeof(r), "%d%%", (int)g_gaiaBattR); else snprintf(r, sizeof(r), "--");
      if (g_gaiaBattC >= 0) snprintf(c, sizeof(c), "%d%%", (int)g_gaiaBattC); else snprintf(c, sizeof(c), "--");
      snprintf(batt, sizeof(batt), "L: %s / R: %s / CASE: %s", l, r, c);
    }
    TidelUI.smartPrint(batt);

    // 刷新按钮 (右上, 椭圆; 选中反色)
    {
      const bool sel = (g_mdSel == 0);
      display.fillRoundRect(250, 42, 40, 20, 10, sel ? C_INK() : C_PAPER());
      display.drawRoundRect(250, 42, 40, 20, 10, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      const int16_t w2 = TidelUI.getStrWidth("刷新");
      u8g2Fonts.setCursor(250 + (40 - w2) / 2, 57);
      TidelUI.smartPrint("刷新");
    }

    // 五行: 增益 / 降噪 / 指示灯 / 持久化对端控制 / 弹窗
    char v0[16], v1[16], v2[8];
    snprintf(v0, sizeof(v0), "%s", mdGainName(g_mdGain));
    snprintf(v1, sizeof(v1), "%s", mdAncName(g_mdAnc));
    snprintf(v2, sizeof(v2), "%s", g_mdLed ? "开" : "关");
    const char* labels[5] = { "增益", "降噪", "指示灯", "持久化对端控制", "弹窗" };
    const char* values[5] = { v0, v1, v2, g_gaiaPersist ? "开" : "关", g_gaiaPopupOn ? "开" : "关" };
    for (int i = 0; i < 5; i++) {
      const int16_t y = (int16_t)(66 + i * 12);
      const bool sel = (g_mdSel == i + 1);
      if (sel) display.fillRect(0, y, 296, 12, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      u8g2Fonts.setCursor(8, y + 10);
      TidelUI.smartPrint(labels[i]);
      const int16_t w3 = TidelUI.getStrWidth(values[i]);
      u8g2Fonts.setCursor(288 - w3, y + 10);
      TidelUI.smartPrint(values[i]);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static int mdOptionCount() { return (g_pickKind == 0) ? 3 : 5; }   // 降噪: 00..04 (无"直播")
static const char* mdOptionName(int i) {
  if (g_pickKind == 0) return i == 0 ? "高增益" : (i == 1 ? "中增益" : "低增益");
  return mdAncName(i);
}
static const char* mdPickTitle() { return g_pickKind == 0 ? "增益" : "降噪"; }

static void appPickDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawCtrlTopBar();
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(8, 42);
    TidelUI.smartPrint(mdPickTitle());
    const int n = mdOptionCount();
    for (int i = 0; i < n; i++) {
      const int16_t y = (int16_t)(32 + i * 16);
      const bool sel = (i == g_pickSel);
      if (sel) display.fillRect(140, y, 148, 16, C_INK());
      styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
      u8g2Fonts.setCursor(148, y + 13);
      TidelUI.smartPrint(mdOptionName(i));
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void appPageEnter() {
  g_appSel = 0;
  g_screen = SCR_APP;
  g_bookLastAct = millis();
  appDrawGrid(true);
}
// ★ 2026-12-08 按需求: 耳机白名单扩展为"MOONDROP 全家桶"。
//   MIRAGE / PUDDING / ENDLESS SUMMER 都是类布丁产品, GAIA 命令一致。
//   设备名一般带 MOONDROP 前缀, 但也有只报型号的, 所以型号名一并认。
static bool btIsMoonDropFamily(const char* name) {
  if (!name || !name[0]) return false;
  char a[64];
  snprintf(a, sizeof(a), "%s", name);
  for (char* q = a; *q; q++) *q = (char)tolower((unsigned char)*q);
  return strstr(a, "moondrop")      != nullptr ||
         strstr(a, "pudding")       != nullptr ||
         strstr(a, "endless summer") != nullptr;
}

// ★ 2026-11-15 按需求: 只有对端确实是 MOONDROP 设备才允许进 Moondrop Link
static bool peerIsMoondrop() {
  return btIsMoonDropFamily(g_peerName);
}

static void appMoonDropEnter() {
  // ★ 2026-11-15: 非 MOONDROP 设备 → 不进入, 只提示
  if (!peerIsMoondrop()) {
    Serial.printf("[Moondrop] 对端「%s」不是 MOONDROP 设备 → 不进入 Link\n",
                  (g_peerName && g_peerName[0]) ? g_peerName : "(未连接)");
    popupShow(2, "未连接 MOONDROP", "请先在蓝牙页连接", "MOONDROP 设备", 4000);
    return;
  }
  // ★ 从音乐播放页进入: 先 OTP 全刷白, 消除灰度封面残影 (仅此路径)
  //   ★ 白刷这一页里**同时把顶栏画上** —— 否则进来后顶栏是空白的
  //     (appMoonDropDraw 的局刷窗口从 y=20 起, 不会补顶栏)。
  if (g_screen == SCR_MUSIC_PLAY) {
    display.setFullWindow();
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      drawCtrlTopBar();
    } while (display.nextPage());
    Serial.println("[应用] 从音乐页进入 → 已全刷白 + 顶栏 (清除灰度封面残影)");
  }
  // ★ 记住来源页面: 退出 Moondrop Link 时回到这里
  if (g_screen != SCR_APP && g_screen != SCR_APP_MOONDROP && g_screen != SCR_APP_PICK)
    g_moondropBack = g_screen;
  g_mdSel = 0;
  g_mdNoDevSel = 0;
  g_screen = SCR_APP_MOONDROP;
  g_bookLastAct = millis();
  // ★ 仅当经典蓝牙已连接、且目标是 MOONDROP 家族设备时才可用
  //   g_clsConn 在 A2DP 掉线后会变 false (但设备仍配对/可使用), 不能拿它当门槛。
  const bool okDev = btIsMoonDropFamily(g_peerName);
  g_mdUnavailable = !okDev;
  Serial.printf("[应用] Moondrop Link: 经典连接=%d 设备=%s → %s\n",
                (int)g_clsConn, g_peerName, okDev ? "可用" : "不可用");
  if (okDev && gaiaSppStart())
    Serial.println("[应用] Moondrop Link: SPP 启动, 等 SDP/连接…");
  appMoonDropDraw(false);          // ★ 局刷进入 (图一/图二都是局部刷新)
}

static void appLeaveMoonDrop() {
  // ★ SPP 持久化开启时与 BT 一同保留; 否则离开应用即销毁
  if (!g_gaiaPersist) gaiaSppStop();
  // ★ 2026-10-24: 从弹窗/音乐页等进入的, 退出直接回到原页面
  switch (g_moondropBack) {
    case SCR_MUSIC_PLAY:
      g_screen = SCR_MUSIC_PLAY;
      drawMusicPlayFull();
      break;
    case SCR_LYRIC:
      // ★ 2026-10-24 按需求: 从歌词页进入的, 退出直接回**播放页**
      g_screen = SCR_MUSIC_PLAY;
      drawMusicPlayFull();
      break;
    case SCR_MUSIC_LIST:
      // ★ 曲库(选歌)页进入的, 退出回曲库页
      g_screen = SCR_MUSIC_LIST;
      drawMusicListFull();
      break;
    case SCR_READ_PAGE:
      g_screen = SCR_READ_PAGE;
      drawReadPage(true);
      break;
    case SCR_MAIN:
      g_screen = SCR_MAIN;
      drawFull();
      break;
    default:
      appPageEnter();
      break;
  }
}

// ★ 从 Moondrop Link 点「打开蓝牙」进入 BT 页: 退出/连上后都回到 Moondrop Link
static bool g_btBackToMoondrop = false;
static unsigned long g_btAutoExitAt = 0;   // 连上含 MOONDROP 设备后 1s 自动退出 BT 页
static void appPickEnter() {
  g_pickKind = (g_mdSel == 1) ? 0 : 1;      // 1=增益, 2=降噪
  g_pickSel = (g_pickKind == 0) ? g_mdGain : g_mdAnc;
  g_screen = SCR_APP_PICK;
  g_bookLastAct = millis();
  appPickDraw(true);
}
static void appPickConfirm() {
  if (g_pickKind == 0) {
    g_mdGain = g_pickSel;
    gaiaSetGain((uint8_t)g_pickSel);
  } else {
    g_mdAnc = g_pickSel;
    gaiaSetAnc((uint8_t)g_pickSel);      // 内部有 ≥4.2s 节流
  }
  g_screen = SCR_APP_MOONDROP;
  g_bookLastAct = millis();
  appMoonDropDraw(false);
}

// 整页局刷重画当前应用页 (顶栏时间/电池刷新用)
static void appRedrawCurrent(bool full) {
  switch (g_screen) {
    case SCR_APP:          appDrawGrid(full);     break;
    case SCR_APP_MOONDROP: appMoonDropDraw(full); break;
    case SCR_APP_PICK:     appPickDraw(full);     break;
    default: break;
  }
}

// ============================================================
// 全局弹窗 (2026-10-24 按需求)
//   · Moondrop 事件: 开盖/取出/放回/切 ANC/断开 → 局刷弹窗
//   · BLE 自动回连成功 → System / Bluetooth Low Energy / <name> / 连接成功
//   · 弹窗 5 秒自动消失, 或短按 MID 立即消失
//   · "弹窗"开关只控制 Moondrop 弹窗; BLE 弹窗功能常开 (弹窗本身仍可关闭)
// ============================================================
static void btPageDraw(bool full);   // 前置声明: 弹窗消失时重画蓝牙页

static bool g_popupActive = false;
static int  g_popupKind = 0;             // 0 = Moondrop, 1 = BLE
static unsigned long g_popupUntil = 0;
static char g_popupL1[24] = { 0 };
static char g_popupL2[32] = { 0 };
static char g_popupL3[24] = { 0 };

static void popupDraw() {
  // ★ 2026-10-24 按需求:
  //   · 音乐播放页: 3 行左对齐 (标题 / 设备名 / 内容), 放在右侧避开灰度封面 (封面 3..102)
  //   · 其他页面: 原样式 (标题 + 设备名 同一行左右分布, 下方内容)
  const bool music = (g_screen == SCR_MUSIC_PLAY);
  const int16_t pw = music ? 186 : 218;
  const int16_t ph = 62;
  const int16_t px = music ? 106 : (int16_t)((296 - pw) / 2);
  const int16_t py = music ? 24 : 22;
  display.setPartialWindow((int16_t)(px - 2), (int16_t)(py - 2),
                           (int16_t)(pw + 4), (int16_t)(ph + 4));
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    display.fillRoundRect(px, py, pw, ph, 8, C_PAPER());
    display.drawRoundRect(px, py, pw, ph, 8, C_INK());
    styleText(FONT_CN, C_INK(), C_PAPER());
    if (music) {
      // 音乐页: 3 行左对齐
      u8g2Fonts.setCursor((int16_t)(px + 8), (int16_t)(py + 16));
      TidelUI.smartPrint(g_popupL1);
      u8g2Fonts.setCursor((int16_t)(px + 8), (int16_t)(py + 32));
      TidelUI.smartPrint(g_popupL2);
      u8g2Fonts.setCursor((int16_t)(px + 8), (int16_t)(py + 50));
      TidelUI.smartPrint(g_popupL3);
    } else {
      // 其他页面: 原样式
      u8g2Fonts.setCursor((int16_t)(px + 8), (int16_t)(py + 18));
      TidelUI.smartPrint(g_popupL1);
      const char* r = (g_popupKind == 1) ? "Bluetooth Low Energy" : g_popupL2;
      const int16_t w = TidelUI.getStrWidth(r);
      u8g2Fonts.setCursor((int16_t)(px + pw - 8 - w), (int16_t)(py + 18));
      TidelUI.smartPrint(r);
      u8g2Fonts.setCursor((int16_t)(px + 14), (int16_t)(py + 40));
      TidelUI.smartPrint(g_popupL3);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

// 按当前页面整屏重画 (弹窗出现/消失都用它, 用户要求"第一次刷新范围必须是全屏")
static void popupRedrawPage() {
  switch (g_screen) {
    case SCR_READ_PAGE: case SCR_READ_OVERVIEW: case SCR_READ_TOC:
    case SCR_READ_JUMP: case SCR_READ_JUMPNUM: case SCR_READ_BM: case SCR_READ_SET:
    case SCR_READ_FONT: case SCR_READ_FONTLIB:
      readRedrawCurrent(true);       // full=true → 整屏全刷
      break;
    case SCR_APP: case SCR_APP_MOONDROP: case SCR_APP_PICK:
      appRedrawCurrent(true);
      break;
    case SCR_BT: case SCR_BT_PEERS:
      btPageDraw(true);
      break;
    case SCR_MUSIC_PLAY:
      drawMusicPlayFull();
      break;
    case SCR_LYRIC:
      lyricPageDraw();           // ★ 歌词页: 弹窗消失后整页重画 (否则信息栏残留)
      break;
    case SCR_MAIN:
      drawFull();
      break;
    case SCR_SETTINGS:
      drawCtrlFull();                 // ★ 2026-11-02: 设置页弹窗 (内存不足等) 也要擦干净
      break;
    default:
      break;                          // 未知页面不重画, 避免误画主界面
  }
}

static unsigned long g_musicRepaintAt = 0;   // 音乐页弹窗关闭后 1s 全刷灰度封面

static void popupShow(int kind, const char* l1, const char* l2, const char* l3, unsigned long ms) {
  if (kind == 0 && !g_gaiaPopupOn) return;    // Moondrop 弹窗受开关控制
  g_popupActive = true;
  g_popupKind = kind;
  snprintf(g_popupL1, sizeof(g_popupL1), "%s", l1 ? l1 : "");
  snprintf(g_popupL2, sizeof(g_popupL2), "%s", l2 ? l2 : "");
  snprintf(g_popupL3, sizeof(g_popupL3), "%s", l3 ? l3 : "");
  // ★ 2026-10-24 按需求: 先弹弹窗 (局刷那一块), **不要**先整页重画;
  //   等弹窗消失时再全屏重画一次 (popupHide)。
  popupDraw();
  g_popupUntil = millis() + ms;               // ★ 从"真正显示出来"开始计时
}

static void popupHide() {
  if (!g_popupActive) return;
  g_popupActive = false;
  // ★ 2026-10-24 按需求: 弹窗退出后**第一次刷新必须是全屏**, 否则弹窗区域可能残留。
  if (g_screen == SCR_MUSIC_PLAY) {
    // 音乐页: 只重画封面以外区域 (全刷会把灰度封面打成黑白), 1 秒后再按档位灰度刷封面
    redrawNonCover(true);
    g_playFullAt = millis() + 1000;
  } else {
    popupRedrawPage();
  }
}

static void popupTick() {
  if (!g_popupActive) return;
  if ((int32_t)(millis() - g_popupUntil) >= 0) popupHide();
}

// GAIA 事件钩子: 0=电量通知 1=ANC 通知 2=SPP 断开
static void gaiaEventCb(uint8_t kind) {
  char b[48];
  if (kind == 0) {
    snprintf(b, sizeof(b), "L: %d%% R:%d%% CASE:%d%%",
             (int)g_gaiaBattL, (int)g_gaiaBattR, (int)g_gaiaBattC);
    popupShow(0, "Moondrop Link", g_peerName, b, 5000);
  } else if (kind == 1) {
    snprintf(b, sizeof(b), "[ANC Mode] %s", mdAncName(g_gaiaAnc));
    popupShow(0, "Moondrop Link", g_peerName, b, 5000);
  } else {
    popupShow(0, "Moondrop Link", g_peerName, "[OFFLINE]", 5000);
  }
}

// BLE 连接钩子 (2026-10-24: 按需求**移除 BLE 弹窗** —— 实测在各类页面下
// 都会留下残影/遮挡, 没有一次能正常使用; 这里只保留日志)
static void bleConnCb(const char* name) {
  Serial.printf("[BLE] 已连接: %s (不再弹窗)\n", (name && name[0]) ? name : "?");
}

// ★ 经典设备连上钩子: 只记录"MOONDROP 连上了", **不在这里启 SPP**
//   实测: 在 A2DP CONNECTED 回调里立刻 esp_spp_init() 会抢走连接过程要用的
//   内存/蓝牙任务, 导致媒体通道启动失败 → A2DP 立刻断开 (reason 0) → "连接失败"。
//   改为由 loop 在连接稳定 8 秒后再启动 (见下方 moondropAutoSppTick)。
static char    g_moondropName[64] = { 0 };
static unsigned long g_moondropConnAt = 0;

static void clsConnCb(const char* name) {
  snprintf(g_moondropName, sizeof(g_moondropName), "%s", (name && name[0]) ? name : "");
  g_moondropConnAt = millis();
  // ★ 2026-11-03: 这里原来打 esp_get_free_heap_size() —— 在 Arduino 里它包含
  //   PSRAM, 显示成 "内部堆 4084 KB", 把真实内部 RAM 余量完全掩盖了。
  Serial.printf("[应用] 经典已连接: %s (内部堆 %u 字节 / PSRAM %u KB) — 8 秒后启动 SPP\n",
                g_moondropName[0] ? g_moondropName : "?",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
  // ★ 从 Moondrop Link 打开的蓝牙页: 连上 MOONDROP 家族设备 → 1 秒后自动退出回应用
  if (g_btBackToMoondrop) {
    if (btIsMoonDropFamily(g_moondropName)) {
      g_btAutoExitAt = millis() + 1000;
      Serial.println("[BT页] 已连接 MOONDROP 家族设备 → 1 秒后自动返回 Moondrop Link");
    }
  }
}

// loop 里推进: MOONDROP 连接稳定后自动启动 SPP
// ★ 2026-12-16 按需求: SPP 启动移到 Core 0 后台任务 —— esp_spp_init() 是同步的
//   (hash_map/SDP 分配), 在主循环里会把"正在读取中……"卡住 7~10s。
//   主循环只置请求位, 真正的初始化放到后台任务。
static volatile bool g_sppStartReq = false;
static TaskHandle_t  g_sppTask = nullptr;

static void sppBgTask(void* arg) {
  (void)arg;
  for (;;) {
    if (g_sppStartReq) {
      g_sppStartReq = false;
      if (!gaiaSppStart())
        Serial.printf("[应用] ⚠ (后台) SPP 启动失败 (内部堆 %u 字节)\n",
                      (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}

static void moondropAutoSppTick() {
  // ★ 经典掉线 → 销毁 SPP: 蓝牙栈不能跨连接复用, 不清掉的话重连后
  //   esp_spp_init 会返回 ESP_ERR_INVALID_STATE, 表现为"连上但 SPP 开不起来"
  if (!g_clsConn) {
    if (g_gaiaReady) {
      gaiaSppStop();
      Serial.println("[应用] 经典掉线 → SPP 已销毁 (等下次连接重建)");
    }
    g_moondropConnAt = 0;
    return;
  }
  // ★ 2026-12-11 按需求: SPP 就绪后, 每 60s 排队查询一次电量/降噪,
  //   供播放页/歌词页顶栏的耳机 HUD 使用 (弹窗事件也会顺带刷新数据)。
  if (g_gaiaReady) {
    static unsigned long s_qAt = 0;
    if (!s_qAt || (millis() - s_qAt) >= 60000UL) {
      s_qAt = millis();
      gaiaQueryAll();
      Serial.println("[应用] 顶栏 HUD: 60s 定时查询耳机电量/降噪");
    }
    return;
  }
  if (!g_moondropConnAt) return;
  if (millis() - g_moondropConnAt < 8000) return;         // 等连接彻底稳定
  if (!btIsMoonDropFamily(g_moondropName)) return;
  // ★★ 2026-11-03: esp_spp_init() 内部同样会做 hash_map/SDP 分配,
  //   内部堆见底时一样是 assert (不是返回错误码)。启动前先看余量,
  //   不够就等一轮 —— 每 5s 重试一次, 避免 1s 刷一条日志。
  {
    const uint32_t h = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (h < 14000UL) {
      static uint32_t lastWarn = 0;
      if (!lastWarn || (uint32_t)(millis() - lastWarn) > 5000UL) {
        lastWarn = millis();
        Serial.printf("[应用] ⚠ 内部堆仅 %u 字节 (< 14000) → 暂不启动 SPP "
                      "(esp_spp_init 会 OOM 断言), 5s 后重试\n", (unsigned)h);
      }
      return;
    }
    Serial.printf("[应用] Moondrop 连接稳定 → 启动 SPP (内部堆 %u 字节)\n", (unsigned)h);
  }
  // ★ 2026-12-16: 启动交给后台任务 (Core 0), 主循环不阻塞
  if (!g_sppTask)
    xTaskCreatePinnedToCore(sppBgTask, "sppbg", 4096, nullptr, 1, &g_sppTask, 0);
  g_sppStartReq = true;
}

// ---------------- 断电唤醒 ----------------
// ★ 2026-10-23 按需求: 屏幕断电后被 UP/DN 唤醒时**直接翻到目标页**并一次全刷,
//   不再"先全刷旧页 (3.4s) → 丢弃按键 → 再翻页 (1.2s)"。
static void bookWakeScreen(int keyIdx, bool longPress) {
  bookEpdPowerOn();
  g_bookLastAct = millis();

  // 阅读页 + 短按 UP/DN: 强制全刷目标页 (一次刷新完成唤醒 + 翻页)
  if (!longPress && g_screen == SCR_READ_PAGE && !g_readPreview &&
      (keyIdx == 0 || keyIdx == 1)) {
    g_readStep = readRefreshLimit();          // 让 readTurnPage 走整屏全刷
    readTurnPage(keyIdx == 0 ? -1 : +1);
    Serial.println("[书库] 唤醒: 直接翻到目标页 (全刷一次, 不再先刷旧页)");
    return;
  }

  // 其它情况: 重画当前页, 本次按键仅用于唤醒
  switch (g_screen) {
    case SCR_BOOK_SET:  bookSetDraw(true);  break;
    case SCR_BOOK_DEL:  bookDelDraw();      break;
    case SCR_READ_PAGE:      drawReadPage(true);     break;
    case SCR_READ_OVERVIEW:  readOverviewDraw(true); break;
    case SCR_READ_TOC:       readTocDraw(true);      break;
    case SCR_READ_JUMP:      readJumpDraw(true);     break;
    case SCR_READ_JUMPNUM:   readJumpNumDraw(true);  break;
    case SCR_READ_SET:       readSetDraw(true);      break;
    case SCR_READ_FONT:      readFontSetDraw(true);  break;
    case SCR_READ_FONTLIB:   readFontLibDraw(true);  break;
    default:            bookListDrawFull(); break;
  }
  touchDropAll();                           // 唤醒这一下不执行操作
  Serial.println("[书库] 本次按键仅用于唤醒屏幕");
}

// ---------------- loop 轮询 ----------------
static void bookTick() {
  if (!bookCtxActive()) {
    if (g_bookEpdOff) {                     // 异常路径兜底: 不在书库却断电
      bookEpdPowerOn();
      drawFull();
    }
    return;
  }
  if (g_bookLastAct == 0) g_bookLastAct = millis();
  if (g_bookEpdOff) return;
  const unsigned long offMs = (unsigned long)bk::BOOK_OFF_SEC[bk::g_set.offIdx] * 1000UL;
  if (millis() - g_bookLastAct >= offMs) bookEpdPowerOff();
}

// loop 里轮询: 停留满 3s 且未切歌 → 重刷封面
void musicFullTick() {
  if (g_screen != SCR_MUSIC_PLAY) { g_playFullAt = 0; return; }
  if (g_playFullAt == 0 || millis() < g_playFullAt) return;

  // ★★ 刚有按键输入 → 把这次灰度刷新**往后推**, 而不是取消:
  //    灰度整屏刷新要 3~6s, 期间 loop 被长时间占住、触摸采样中断,
  //    会把"短按"吞掉、甚至误判成"长按"。等按键静默了再刷。
  if (millis() < g_uiMuteUntil) {
    g_playFullAt = g_uiMuteUntil + 300;
    Serial.printf("[音乐] 有按键输入 → 灰度刷新延后到 %lums\n", g_playFullAt);
    return;
  }

  g_playFullAt = 0;

  // ★ 不需要封面时 (主题=仅歌曲信息, 或文件本来就没封面) → **不走 4G**,
  //   用普通黑白全刷即可。屏幕上可能残留上一次的 4G 灰度, 普通刷新盖不掉,
  //   所以先用 OTP 强刷白把残影清干净, 再正常全刷画这一页。
  if (!wantCover()) {
    // ★ 只有屏幕上**还残留着 4 灰阶**时才需要 OTP 强刷白清残影 (普通刷新盖不掉);
    //   一直用「仅歌曲信息」的话压根没产生过 4 灰阶, 这里可以直接普通全刷。
    if (g_screenHasGrey) {
      Serial.println("[音乐] 无需封面 → 强刷白清 4 灰阶残影 + 普通刷新");
      epdGrey.setBorderBlack(g_darkMode);   // 强刷会走 _Init_Full, 边框同色
      epdGrey.clearScreenStrong(0xFF);
      g_screenHasGrey = false;
    } else {
      Serial.println("[音乐] 无需封面 → 普通黑白全刷");
    }
    drawMusicPlayFull();
    // ★ 起播交给 musicTick(): 它会等 g_pendingPlayAt 到点 (切歌后 1s)。
    //   4 灰阶刷新通常要 3s+, 那时刻早过了, 所以这里等同于"刷完立即起播"。
    // ★ 这一页已经"全刷完毕"(没有灰阶要再刷了) → 上锁 (见 g_playLocked 注释)
    playLockSet(true);
    return;
  }

  // ★ 切歌时省下的封面解码在这里补上 (紧接着就要刷屏, 用户感知不到这段耗时)
  //   ★★ 2026-10-13: 判据从 g_coverDirty 换成 g_coverForIdx —— 只要"手上的封面
  //      不是这一首"就解, 不再依赖哪条路径记不记得置标志 (漏一条就永远没封面)。
  // ★★ 2026-10-15: 封面解码已提前到 musicPlayOpen() (起播之前) ★★
  //   在这里再解就是在**播放中**读 SD, 会与音频预读/解码抢 SD 锁 → ring 被抽空
  //   → 播放卡顿 —— 这正是「灰度刷封面前卡顿」的直接原因。
  //   万一有哪条路径漏解, 封面会停在上一张图, 不影响播放, 可以接受。

  // ============================================================
  // ★★ 按「播放设置 → 封面灰度」的档位分发 (2026-10-18) ★★
  //   抖动     : 不碰灰度通道, 只按细网点重画一版整屏 (最快, 不刷灰度)
  //   四灰度   : GxEPD2 硬件 4G 通道, 一次刷新出图 (~3.5s)
  //   八灰度   : 时间灰度 3 轮 (clearWhite + 3 轮, 约 4~6s)
  //   十六灰度 : 时间灰度 4 轮 (约 5~8s)
  //   后三档都会重写**整个面板**, 所以刷完必须 redrawNonCover(true)
  //   把顶部栏 + 右侧信息补画回来。
  // ============================================================
  if (g_coverGrey == COVER_GREY_DITHER) {
    // ---- 抖动: 用 4x4 Bayer 细网点重画一版 (比局刷预览的 2x2 更细腻) ----
    Serial.println("[音乐] 封面灰度=抖动 → 细网点整屏刷新");
    if (g_screenHasGrey) {
      // 上一档是灰度通路 → 屏上残留灰阶, 普通全刷盖不干净, 先 OTP 强刷白
      epdGrey.setBorderBlack(g_darkMode);
      epdGrey.clearScreenStrong(0xFF);
      g_screenHasGrey = false;
    }
    coverBuildBits(true);           // 4x4 Bayer (16 级网点)
    drawMusicPlayFull();
    coverBuildBits(false);          // 还原成局刷预览用的 2x2, 供后续路径复用
    return;
  }

  const unsigned long t0 = millis();
  if (g_coverGrey == COVER_GREY_8) {
    Serial.println("[音乐] 八灰度封面渲染中… (时间灰度 3 轮)");
    greyRenderTime(8);
  } else if (g_coverGrey == COVER_GREY_16) {
    Serial.println("[音乐] 十六灰度封面渲染中… (时间灰度 4 轮)");
    greyRenderTime(16);
  } else {
    Serial.println("[音乐] 4 级灰度渲染中…");
    greyRender4();
  }
  redrawNonCover(true);           // 灰度图把顶部栏也覆盖了 → 这里必须连顶部栏一起补画
  Serial.printf("[音乐] 封面灰度「%s」完成 (%lums)\n",
                coverGreyName(g_coverGrey), millis() - t0);
  // ★ 灰度整屏刷新完成 → 下一次按键用严格触摸阈值 (与 drawMusicPlayFull 一致)
  touchSetStrict(true);
  // ★ 起播交给主循环 musicTick() (信息局刷后 1s 到点; 灰度刷完通常已过点)
}

// ============================================================
// 蓝牙设备页 (设置页: 光标停在 BT BR/EDR 上 → 长按 MID 进入)
// ------------------------------------------------------------
// 布局:
//   ┌────────────────────────────────────────────┐
//   │ (WiFi)(BT) 00:51            3.97V (电池)    │  顶部栏
//   │ MOONDROP MIRAGE          BT    -32dB        │  ← 每行 20px
//   │ IN糖                     BT    -48dB        │
//   │ 电视                     BT    -49dB        │
//   │ MCHOSE X75 V2 5.0       BLE    -50dB        │
//   │ 重新扫描…                                   │  状态行
//   └────────────────────────────────────────────┘
//
// ★ 每 10 秒刷新一次列表 (蓝牙栈内部是 8s 经典 + 4s BLE 交替扫描)
// ★ 设备按 RSSI 从强到弱排序 (最上面信号最强)
// ★ 连接失败 → 该行类型前标 "[连接失败]"
// ★ 仅 BLE 模式 (BLE 开、BT 关) 下: 蓝牙栈只开 BLE, 列表也不显示经典设备
//
// 按键: UP/DN 移动光标 · MID 连接选中设备 · 长按 MID 退回设置页
// ============================================================

#define BT_LIST_X        4
#define BT_LIST_Y        22
#define BT_LIST_W        288
#define BT_ROW_H         20
#define BT_LIST_ROWS     4                               // 4 行设备 + 1 行状态
#define BT_STATUS_Y      (BT_LIST_Y + BT_LIST_ROWS * BT_ROW_H)
#define BT_REFRESH_MS    10000UL                         // 列表刷新周期
#define BT_CONN_TIMEOUT_MS 15000UL                       // 连接超时

static int           g_btSel       = 0;    // 光标 (显示顺序里的下标)
static int           g_btTopIdx    = 0;    // 列表滚动起点
static unsigned long g_btRefreshAt = 0;
static int           g_btConnWait  = -1;   // 正在尝试连接的设备下标 (-1 = 无)
static unsigned long g_btConnAt    = 0;

// ---- 状态行文字 ----
static void btPageDrawStatus() {
  const char* s;
  if (!btGuiReady())          s = "蓝牙未就绪";
  else if (btGuiConnecting()) s = "连接中…";
  else if (btGuiConnected())  s = "已连接";
  else                        s = "重新扫描…";

  // ★ 标出当前页面模式: 双模页 (BT+BLE) / 纯 BLE 页 (只列 BLE 设备)
  char buf[48];
  snprintf(buf, sizeof(buf), "%s%s", g_bleOnly ? "[仅BLE] " : "[BT] ", s);

  styleText(FONT_CN, C_INK(), C_PAPER());
  u8g2Fonts.setCursor(BT_LIST_X + 4, BT_STATUS_Y + 14);
  TidelUI.smartPrint(buf);
}

// ---- 单行: 名称(左) + [连接失败]? + 类型 + RSSI(右) ----
static void btPageDrawRow(int row, int orderIdx) {
  const int16_t y   = BT_LIST_Y + row * BT_ROW_H;
  const bool    sel = (orderIdx == g_btSel);
  const uint16_t fg = sel ? C_PAPER() : C_INK();
  const uint16_t bg = sel ? C_INK()   : C_PAPER();

  display.fillRect(BT_LIST_X, y, BT_LIST_W, BT_ROW_H, bg);
  if (sel) display.drawRect(BT_LIST_X, y, BT_LIST_W, BT_ROW_H, C_INK());

  // ★ 列表最后一项 =「管理回连设备」(2026-10-20 改为进入管理页)
  //   orderIdx >= n 就表示这一行不是设备, 而是那个固定动作项。
  const int n = btGuiOrderCount();
  if (orderIdx >= n) {
    styleText(FONT_CN, fg, bg);
    const char*    t  = "管理回连设备";
    const int16_t  tw = TidelUI.getStrWidth(t);
    u8g2Fonts.setCursor((int16_t)(BT_LIST_X + (BT_LIST_W - tw) / 2), (int16_t)(y + 14));
    TidelUI.smartPrint(t);
    return;
  }

  const int di = btGuiDevAt(orderIdx);
  if (di < 0) return;
  const BtDev& d = g_devs[di];

  styleText(FONT_CN, fg, bg);

  // 从右往左排: RSSI → 类型 → 状态([已连接]/[连接失败])
  char rs[16];
  snprintf(rs, sizeof(rs), "%ddB", (int)d.rssi);
  const char* ty   = (d.radio == RADIO_BLE) ? "BLE" : "BT";
  const bool  fail = (btGuiFailIdx() == di);
  // ★ 2026-10-22: 已连接设备在列表里直接标出来
  //   · BLE  → 和 g_peerAddr 匹配;
  //   · 经典 → 用 g_clsAddr 匹配 (g_peerAddr 会被 BLE 连接覆盖, 不能共用)。
  const bool  conn = (d.radio == RADIO_BLE)
      ? (g_bleConn && memcmp(d.addr, g_peerAddr, 6) == 0)
      : (g_clsConn && memcmp(d.addr, g_clsAddr, 6) == 0);
  const char* st   = conn ? "[已连接]" : (fail ? "[连接失败]" : nullptr);

  const int16_t right = BT_LIST_X + BT_LIST_W - 6;
  const int16_t rw    = TidelUI.getStrWidth(rs);
  const int16_t rx    = right - rw;
  const int16_t tw    = TidelUI.getStrWidth(ty);
  const int16_t tx    = rx - 10 - tw;
  const int16_t sw    = st ? TidelUI.getStrWidth(st) : 0;
  const int16_t sx    = st ? (tx - 6 - sw) : tx;

  // 名称: 从左边起, 宽度截止到 状态/类型 之前
  const int16_t nameX = BT_LIST_X + 4;
  char nm[48];
  musicFitText(d.hasName ? d.name : "(未知设备)", nm, sizeof(nm), sx - 6 - nameX);
  u8g2Fonts.setCursor(nameX, y + 14);
  TidelUI.smartPrint(nm);

  if (st) { u8g2Fonts.setCursor(sx, y + 14); TidelUI.smartPrint(st); }
  u8g2Fonts.setCursor(tx, y + 14); TidelUI.smartPrint(ty);
  u8g2Fonts.setCursor(rx, y + 14); TidelUI.smartPrint(rs);
}

// ---- 整页绘制 (full=true 连顶部栏一起全刷; false 只局刷列表区) ----
static void btPageDraw(bool full) {
  btGuiSort();                       // 更新显示顺序 (含仅 BLE 过滤)

  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, BT_LIST_Y - 2, 296, 128 - BT_LIST_Y + 2);

  display.firstPage();
  do {
    if (full) {
      display.fillScreen(C_PAPER());
      drawMusicTopBar();             // 复用播放页顶部栏 (WiFi/BT/时间/电压/电池)
    } else {
      display.fillScreen(C_PAPER());
    }
    // ★ 列表项 = 设备数 + 1 (最后一项是「清除所有回连设备」)
    const int n = btGuiOrderCount();
    for (int i = 0; i < BT_LIST_ROWS; i++) {
      const int oi = g_btTopIdx + i;
      if (oi > n) break;                 // oi == n 就是那个固定动作项
      btPageDrawRow(i, oi);
    }
    // ★ 右侧 1px 分页滚动条 (总项数含清除项)
    drawPageScrollbar(BT_LIST_Y, (int16_t)(BT_LIST_ROWS * BT_ROW_H),
                      g_btTopIdx, n + 1, BT_LIST_ROWS);
    btPageDrawStatus();
  } while (display.nextPage());

  display.setFullWindow();
}

// ============================================================
// ★ 升级双模等待页 (2026-10-21 按需求)
// ------------------------------------------------------------
// BLE 正在连接时不能硬拆栈; 这里提示「正在开启蓝牙中……」,
// 等本轮尝试出结果后 btUpgradeTick() 自动拆栈、重建双模、进入经典蓝牙页。
// ============================================================
static void btWaitDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* t = "正在开启蓝牙中……";
    int16_t w = TidelUI.getStrWidth(t);
    u8g2Fonts.setCursor((296 - w) / 2, 66);
    TidelUI.smartPrint(t);

    const char* t2 = "请稍候";
    w = TidelUI.getStrWidth(t2);
    u8g2Fonts.setCursor((296 - w) / 2, 90);
    TidelUI.smartPrint(t2);
  } while (display.nextPage());
}

// ============================================================
// ★ 回连设备管理页 (2026-10-20 新增)
// ------------------------------------------------------------
// 入口: 蓝牙设备页最后一项「管理回连设备」。
// 数据源: BtCore 里**分开存**的两个列表 —— 经典耳机 (BT) + BLE 翻页器 (BLE),
//         这里合并显示, 行尾标注类型。
// 按键: UP/DN 移动 · MID 删除选中设备 (解除配对, 以后不再自动回连)
//       长按 MID 退出回蓝牙设备页
// ============================================================
#define PEER_LIST_ROWS  BT_LIST_ROWS
static int g_peerSel = 0;
static int g_peerTop = 0;

static int peerTotal() { return btPeerCountAll(); }

static void peerPageDrawRow(int row, int idx) {
  const int16_t y   = BT_LIST_Y + row * BT_ROW_H;
  const bool    sel = (idx == g_peerSel);
  const uint16_t fg = sel ? C_PAPER() : C_INK();
  const uint16_t bg = sel ? C_INK()   : C_PAPER();

  display.fillRect(BT_LIST_X, y, BT_LIST_W, BT_ROW_H, bg);
  if (sel) display.drawRect(BT_LIST_X, y, BT_LIST_W, BT_ROW_H, C_INK());
  styleText(FONT_CN, fg, bg);

  bool ble = false;
  const BtPeerRec* rec = btPeerAtAll(idx, ble);
  if (!rec) return;

  const char* ty = ble ? "BLE" : "BT";
  const int16_t right = BT_LIST_X + BT_LIST_W - 6;
  const int16_t tw    = TidelUI.getStrWidth(ty);
  const int16_t tx    = right - tw;

  char nm[48];
  musicFitText(rec->name[0] ? rec->name : "(未知设备)", nm, sizeof(nm),
               tx - 8 - (BT_LIST_X + 4));
  u8g2Fonts.setCursor(BT_LIST_X + 4, y + 14);
  TidelUI.smartPrint(nm);
  u8g2Fonts.setCursor(tx, y + 14);
  TidelUI.smartPrint(ty);
}

static void peerPageDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, BT_LIST_Y - 2, 296, 128 - BT_LIST_Y + 2);

  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    if (full) drawMusicTopBar();

    const int n = peerTotal();
    if (n == 0) {
      styleText(FONT_CN, C_INK(), C_PAPER());
      const char* t = "暂无回连设备";
      int16_t w = TidelUI.getStrWidth(t);
      u8g2Fonts.setCursor((296 - w) / 2, BT_LIST_Y + 40);
      TidelUI.smartPrint(t);
      const char* t2 = "长按 MID 返回";
      w = TidelUI.getStrWidth(t2);
      u8g2Fonts.setCursor((296 - w) / 2, BT_LIST_Y + 66);
      TidelUI.smartPrint(t2);
    } else {
      for (int i = 0; i < PEER_LIST_ROWS; i++) {
        const int oi = g_peerTop + i;
        if (oi >= n) break;
        peerPageDrawRow(i, oi);
      }
      drawPageScrollbar(BT_LIST_Y, (int16_t)(PEER_LIST_ROWS * BT_ROW_H),
                        g_peerTop, n, PEER_LIST_ROWS);
      styleText(FONT_CN, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(BT_LIST_X + 4, BT_STATUS_Y + 14);
      TidelUI.smartPrint("MID 删除 · 长按 MID 返回");
    }
  } while (display.nextPage());

  display.setFullWindow();
}

static void peerPageMove(int dir) {
  const int n = peerTotal();
  if (n <= 0) return;

  int s = g_peerSel + dir;
  if (s < 0)      s = n - 1;
  if (s >= n)     s = 0;
  g_peerSel = s;

  int top = (g_peerSel / PEER_LIST_ROWS) * PEER_LIST_ROWS;
  const int maxTop = (n > PEER_LIST_ROWS) ? (n - PEER_LIST_ROWS) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  const int oldTop = g_peerTop;
  g_peerTop = top;
  // ★ 长列表策略: 每翻 5 页全刷一次
  if (oldTop != g_peerTop && listStepShouldFull(g_stepPeerLst)) peerPageDraw(true);
  else                                                          peerPageDraw(false);
}

static void peerPageDelete() {
  const int n = peerTotal();
  if (n <= 0) return;

  bool ble = false;
  const BtPeerRec* rec = btPeerAtAll(g_peerSel, ble);
  if (!rec) return;

  // 合并列表下标 → 对应子列表下标 (BT 在前, BLE 在后)
  const int idxInList = ble ? (g_peerSel - btPeerCount(false)) : g_peerSel;
  btPeerDelete(ble, idxInList);

  if (g_peerSel >= peerTotal() && g_peerSel > 0) g_peerSel--;
  const int nn = peerTotal();
  int top = (g_peerSel / PEER_LIST_ROWS) * PEER_LIST_ROWS;
  const int maxTop = (nn > PEER_LIST_ROWS) ? (nn - PEER_LIST_ROWS) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  g_peerTop = top;
  peerPageDraw(true);
}

static void peerPageExit() {
  g_screen = SCR_BT;
  btPageDraw(true);
}

static void btPeersEnter() {
  g_peerSel = 0;
  g_peerTop = 0;
  g_stepPeerLst = 0;         // ★ 重新计"5 页全刷"的路程
  g_screen  = SCR_BT_PEERS;
  Serial.printf("[BT页] 进入回连设备管理页 (%d 台: BT %d / BLE %d)\n",
                peerTotal(), btPeerCount(false), btPeerCount(true));
  peerPageDraw(true);
}

// ============================================================
// ★ 蓝牙引导提示页 —— 进音乐页前确认**是否已连上蓝牙音频设备**
// ------------------------------------------------------------
// 音乐要靠 A2DP 推流, 必须真的有音频设备连着; 否则进了选歌页也放不出声。
// 主界面点「音乐」时先检查连接状态, 没连上就弹这一页:
//     UP / DN  切换两个按钮
//     MID      确认
//       「去连接」            → 打开经典蓝牙 + 进蓝牙页, 配对完成后自动回选歌页
//       「不连接, 退回主界面」 → 回主界面
//
// ★★ 判据必须是"**真的连上了**"(btGuiConnected), 而不是"蓝牙开关是否打开":
//    从这一页取消过一次之后, 蓝牙开关会留在打开状态 —— 若按开关判断,
//    下次点音乐就会直接跳过配对, 结果一首也放不出来 (真机踩过这个坑)。
// ============================================================
static int           g_promptSel       = 0;      // 0 = 去连接 (默认), 1 = 不连接退回
static bool          g_btReturnToMusic = false;  // 配对流程结束后回选歌页 (而非设置页)

// ============================================================
// ★ 2026-11-05: "BLE → 经典" 专用的软复位入口
// ------------------------------------------------------------
//   复位前把 g_btReturnToMusic 记到 NVS (bootMusic), 复位后 setup() 里再恢复。
//   这样"从音乐引导进来配对 → 连上就进选歌页"的流程在软复位后依然成立。
// ============================================================
static void btRebootToClassicPage(const char* why) {
  g_bootReturnMusic = g_btReturnToMusic;
  Serial.printf("[BT页] 复位前记录: 音乐引导配对=%d\n", (int)g_bootReturnMusic);
  btRebootWithTarget(why, BT_BOOT_TO_BTPAGE);
}

// ★ 2026-11-06: 切到 BLE 页的软复位入口
static void btRebootToBlePage(const char* why) {
  g_bootReturnMusic = false;          // BLE 页没有"连上进选歌页"流程
  Serial.println("[BT页] 软复位 → 复位后直达 BLE 连接页");
  btRebootWithTarget(why, BT_BOOT_TO_BLEPAGE);
}
static unsigned long g_btConnectedAt   = 0;      // 连上时刻 (短暂停留后自动返回)

// ---- 提示页底部两按钮 (蓝牙引导 / 内存不足 / 仅BLE退出 三页共用) ----
//   只画按钮、不设窗口; 全刷版与"只刷按钮条"的局刷版都调它。
static void promptBtnsDraw(const char* const names[2], int sel, int16_t by) {
  for (int i = 0; i < 2; i++) {
    const int16_t bx = (i == 0) ? 12 : 152;
    const int16_t bw = 132, bh = 26;
    const bool s = (sel == i);
    display.fillRect(bx, by, bw, bh, s ? C_INK() : C_PAPER());
    display.drawRect(bx, by, bw, bh, C_INK());
    styleText(FONT_CN, s ? C_PAPER() : C_INK(), s ? C_INK() : C_PAPER());
    const int16_t tw = TidelUI.getStrWidth(names[i]);
    u8g2Fonts.setCursor(bx + (bw - tw) / 2, by + 18);
    TidelUI.smartPrint(names[i]);
  }
}

// ★ UP/DN 切换选项时**只刷底部按钮那一条** —— 绝不能整屏全刷:
//   全刷要 3.4s, 切一下卡三秒多, 手感极差 (这一页只需要重绘两个按钮)。
static void promptBtnsRefresh(const char* const names[2], int sel, int16_t by) {
  display.setPartialWindow(10, (int16_t)(by - 4), 276, 34);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    promptBtnsDraw(names, sel, by);
  } while (display.nextPage());
  display.setFullWindow();
}

// ---- 三按钮版 (只有 RTC 校时弹窗用) ----
//   2 按钮是 12/152 两格 (每格 132 宽); 三个选项要挤成 3 × 94 + 4 的间距 = 290。
static void promptBtns3Draw(const char* const names[3], int sel, int16_t by) {
  const int16_t bw = 94, bh = 26, gap = 4;
  const int16_t x0 = (int16_t)((296 - (bw * 3 + gap * 2)) / 2);
  for (int i = 0; i < 3; i++) {
    const int16_t bx = (int16_t)(x0 + i * (bw + gap));
    const bool    s  = (sel == i);
    display.fillRect(bx, by, bw, bh, s ? C_INK() : C_PAPER());
    display.drawRect(bx, by, bw, bh, C_INK());
    styleText(FONT_CN, s ? C_PAPER() : C_INK(), s ? C_INK() : C_PAPER());
    const int16_t tw = TidelUI.getStrWidth(names[i]);
    u8g2Fonts.setCursor((int16_t)(bx + (bw - tw) / 2), (int16_t)(by + 18));
    TidelUI.smartPrint(names[i]);
  }
}

static void promptBtns3Refresh(const char* const names[3], int sel, int16_t by) {
  display.setPartialWindow(2, (int16_t)(by - 4), 292, 34);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    promptBtns3Draw(names, sel, by);
  } while (display.nextPage());
  display.setFullWindow();
}

static const char* const PROMPT_BT_NAMES[2] = { "去连接音频设备", "脱机模式访问" };

static void btPromptDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    // 提示文字 (居中两行)
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = "未连接蓝牙音频设备";
    const char* l2 = "是否连接？";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 46);
    TidelUI.smartPrint(l1);
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 66);
    TidelUI.smartPrint(l2);

    promptBtnsDraw(PROMPT_BT_NAMES, g_promptSel, 90);   // 底部两个按钮 (选中者反色)
  } while (display.nextPage());
}

// ---- 进出页面 ----
// 蓝牙栈需要的最小内部堆 (Bluedroid 启用时要 malloc 一批 hash_map 条目,
// 拿不到就直接 assert 重启 —— hash_map.c:129 (data != NULL))。
//
// ★★ 2026-11-03 按模式分档 (实测修正) ★★
//   旧值 95000 只够"把栈建起来", 不够"建链后的收尾分配":
//     现场: WiFi 连着 → 内部堆 98032 (刚好过 95K 门槛) → 经典栈初始化完
//           只剩 **11596** → A2DP 一连上, Bluedroid 写 hash_map 就 assert。
//   实测占用:
//     经典 (BTDM/CLASSIC) 栈 ~86KB, A2DP+AVRCP+SDP 建链收尾再要 ~20KB
//     → 门槛 115KB;
//     仅 BLE 栈 ~60KB, 连接收尾 ~8KB → 门槛 78KB。
//   ★ 这也说明: WiFi + 经典 A2DP 在这块板子上**无法稳定共存**
//     (WiFi 起来后内部堆只有 ~95KB, 不够 115KB), 进蓝牙页时会提示关 Wi-Fi。
//     BLE 翻页器则可以和 WiFi 共存。
#define BT_MIN_INTERNAL_HEAP      115000UL
#define BT_MIN_INTERNAL_HEAP_BLE   78000UL

// 按当前要用的模式取门槛 (force 由 btPageEnter 自己判断, 这里只看设置)
static inline bool btWantsBleOnly() {
  return !CTRL[CI_BT].enabled && CTRL[CI_BLE].enabled;
}
static inline uint32_t btMinHeap(bool bleOnly) {
  return bleOnly ? BT_MIN_INTERNAL_HEAP_BLE : BT_MIN_INTERNAL_HEAP;
}

// 给蓝牙栈腾内存: 关掉 WiFi 并等资源真正释放。
//   WiFi 常驻约占 50KB+ 内部 RAM (WiFi 栈 + SNTP 任务 + 配网用的 Web/DNS 服务),
//   而蓝牙栈 + Bluedroid + A2DP 至少要 ~110KB。两者同时常驻必然 OOM,
//   ★ 只在**用户明确同意**后才调用 (见 SCR_BT_LOWMEM 提示页)。
static void releaseWifiForBt() {
  const uint32_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

  // ★ 先把"WiFi 开关"状态同步掉, 再动手关射频:
  //   这样即使 WiFi 本来就已关 (提前返回), 开关与图标的状态也是对的 —— 不会
  //   出现"设置页显示开启、实际没有 WiFi"的误导。
  CTRL[CI_WIFI].enabled = false;
  g_wifiOn              = false;
  prefsSaveWifi();                // 连同 NVS 一起落盘, 重启后不会自动重连
  ntpStop();                      // ★ WiFi 关了 → 不允许再对时 (顺带回收 SNTP 任务内存)

  if (WiFi.getMode() != WIFI_OFF) {
    // ★ 2026-11-03: 先停自动连接状态机, 否则 esp_wifi_deinit 后它还会
    //   继续 scan/begin, 把刚腾出来的内存和射频又抢回去。
    wifiAutoStop();
    WiFi.disconnect(true, false); // 断开 STA, 不擦除已保存凭证
    WiFi.softAPdisconnect(true);  // 关掉可能残留的配网 AP
    WiFi.mode(WIFI_OFF);          // 释放 WiFi 栈
    delay(120);                   // 给 lwIP / 射频任务一点回收时间
  }

  Serial.printf("[内存] 关闭 WiFi: 内部堆 %u → %u 字节 (WiFi 开关已置为关)\n",
                (unsigned)before,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

// ---- 蓝牙内存不足提示页 ----
//   蓝牙栈需要内部堆 ≥ BT_MIN_INTERNAL_HEAP, 而 WiFi 常驻时通常不够。
//   不擅自关 WiFi, 而是问用户: 关 WiFi 换蓝牙, 还是保留 WiFi 退回去。
static int g_lowMemSel = 0;                  // 0 = 关闭Wi-Fi / 1 = 保留Wi-Fi并返回
static GuiScreen g_lowMemBack = SCR_SETTINGS; // 选"保留"时退回哪一页
static const char* const LOWMEM_NAMES[2] = { "关闭Wi-Fi", "保留Wi-Fi并返回" };

// ============================================================
// ★★ RTC 标定窗口: 状态机 + 弹窗 (2026-10-14; 2026-10-15 加"没网就继续等") ★★
// ------------------------------------------------------------
//   · 开窗: WiFi 已开 && NTP 已同步 && 距上次成功标定 ≥14 天
//           → rcCalBegin(): **全流程唯一一次写 RTC**, 把采样起点钉准,
//             此后窗口内禁止一切 RTC 写 (否则采样窗口就被自己破坏了)
//   · 关窗: 12h 到点 → 强制刷一次 NTP → 用首尾两点算出真正的频偏 k
//   · 拿不到 NTP (WiFi 关着 / 超时) → 弹窗, 三个选项 (2026-10-18 重做):
//       ① 连接并校准    → 开 WiFi + NTP, 拿到新鲜时间立刻结算
//       ② 稍后提醒我    → **窗口保持**(采样继续累积), 1h 后再弹一次;
//                         期间只要 NTP 对上就立刻结算 (窗口变长, 量化噪声更小);
//                         最长等 48h, 仍没网才作废
//       ③ 不要继续弹窗  → rcCalAbort(): 结束本次采样并**丢弃已采数据**,
//                         本次开机不再自动开窗 (g_rtcCalGiveUp)
//   ★ 弹窗 30s 内没有任何按键输入 → 默认按 ② 处理 (继续采样, 1h 后再问)
//   ★ 标定期间屏幕时间照样准确 —— 系统时间由公式
//     anchorTrue + (RTC-anchorRtc)/(1+k) 给出, RTC 偏多少都无所谓。
// ============================================================
enum RcCalPhase : uint8_t {
  RCC_IDLE = 0,     // 空闲
  RCC_WANT_NTP,     // 已请求一次新鲜 NTP, 等它回来 (最多 25 秒)
  RCC_ASK,          // 弹窗已弹出, 正等用户按键 (★ 只弹一次, 见 rtcCalWindowTick ⑤)
};
static RcCalPhase    g_rccPhase   = RCC_IDLE;
static unsigned long g_rccAt      = 0;
static int           g_rtcCalSel  = 0;
static GuiScreen     g_rtcCalBack = SCR_MAIN;

// ★★ 弹窗的三个选项 + 超时 (2026-10-18 按需求重做) ★★
//   · 30s 内**没有任何按键输入** → 默认按「稍后提醒我」处理 (继续采样, 1h 后再弹)
//   · 选「稍后提醒我」/ 超时默认 → 采样窗口保持, 1h 后再弹一次
//   · 选「不要继续弹窗」        → rcCalAbort() 结束本次采样并**丢弃已采数据**,
//                                且本次开机不再自动开窗 (g_rtcCalGiveUp)
#define RTC_CAL_ASK_TIMEOUT_MS  30000UL                      // 弹窗 30s 无按键 → 默认继续采样
#define RTC_CAL_REASK_MS        (60UL * 60UL * 1000UL)       // 1h 后再提醒一次

static const char* const RTCCAL_NAMES[3] = {
  "连接并校准",      // 0: 开网 + NTP → 拿到新鲜时间就结算
  "稍后提醒我",      // 1: 继续采样, 1h 后再问
  "不要继续弹窗"     // 2: 结束采样 + 丢弃数据, 本次开机不再开窗
};

static unsigned long g_rtcCalAskAt   = 0;      // 弹窗出现 / 最后一次按键的时刻 (超时计时)
static unsigned long g_rtcCalNextAsk = 0;      // 到期后重新弹窗的时刻 (0 = 没排)
static bool          g_rtcCalGiveUp  = false;  // 选过"不要继续弹窗" → 本次开机不再开窗
// ★ 2026-10-28: 开窗失败 (写 RTC 被拒, 例如 Reload 关着) 后的冷却截止时刻。
//   没有它就会每轮 loop 重试 → 串口被 "✗ 写 RTC(窗口起点) 失败" 刷屏。
static unsigned long g_rtcCalRetryAt = 0;

// "新鲜 NTP" 的判定窗口: 结算端点必须是**刚对上**的时间 ——
//   拿旧时间戳、甚至拿"由 RTC 公式算出来的系统时间"当端点, 就是自己证明自己,
//   测出来的 k 会恒等于当前 k (旧代码先回写 RTC 再读端点, 就是这个后果)。
#define RTC_CAL_NTP_FRESH_MS  120000UL
// 延长等待期间重试联网的间隔 (只在 WiFi 开关本来就开着时才动射频)
#define RTC_CAL_NET_RETRY_MS  (10UL * 60UL * 1000UL)

static void drawRtcCalDlg() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = "系统需要连接网络来校准本地时钟";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 40);
    TidelUI.smartPrint(l1);

    const char* l2 = "现在连接并校准吗?";
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 58);
    TidelUI.smartPrint(l2);

    // ★ 30s 超时提示 (2026-10-18): 超时无按键 = 默认「稍后提醒我」
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l3 = "30 秒无操作将自动继续采样";
    w = TidelUI.getStrWidth(l3);
    u8g2Fonts.setCursor((296 - w) / 2, 76);
    TidelUI.smartPrint(l3);

    promptBtns3Draw(RTCCAL_NAMES, g_rtcCalSel, 92);
  } while (display.nextPage());
}

// 关掉「RTC 校时询问」弹窗, 回到进来时那一页。
//   两处调用: 用户按键确认 / 弹窗期间 NTP 自己对上了 (直接结算后收摊)
static void rtcCalPopupReturn() {
  const GuiScreen back = g_rtcCalBack;
  g_screen = (back == SCR_RTC_CAL) ? SCR_MAIN : back;
  if      (g_screen == SCR_SETTINGS)   drawCtrlFull();
  else if (g_screen == SCR_MUSIC_LIST) drawMusicListFull();
  else if (g_screen == SCR_MUSIC_PLAY) drawMusicPlayFull();
  else                                 drawFull();
}

static void rtcCalConfirm() {
  if (g_rtcCalSel == 0) {
    // ---- 0「连接并校准」: 开网 + 拉一次新鲜 NTP, 拿到就结算 ----
    Serial.println("[RTC标定] 用户选择: 连接并校准时钟");
    CTRL[CI_WIFI].enabled = true;
    prefsSaveWifi();
    g_wifiOn = true;
    ntpStop();
    g_ntpSynced   = false;
    g_ntpSyncedAt = 0;
    ntpBegin();
    wifiConnectFromNvs();
    g_rccPhase = RCC_WANT_NTP;
    g_rccAt    = millis();
    Serial.println("[RTC标定] 已请求 NTP, 同步完成后自动完成校准 (最多 25 秒)");
  } else if (g_rtcCalSel == 1) {
    // ---- 1「稍后提醒我」/ 30s 超时默认: 窗口保持, 1h 后再弹 ----
    //   ★ 采样窗口**不关**: 那 12h 的干净采样留着, 期间只要 NTP 对上就立刻结算;
    //     1h 后如果还没结算, 再弹一次相同的窗问用户。
    const int64_t raw = rc::rcRtcRaw();
    if (raw) {
      rc::rcCalWaitBegin(rc::rcTrueFromRtc(raw));      // 记 48h 上限, 保持窗口
      if (g_wifiOn) {
        // 等待期间要拿**新鲜** NTP 当端点: 先停掉重新起, 并清掉"已对时"标志
        ntpStop();
        g_ntpSynced   = false;
        g_ntpSyncedAt = 0;
        ntpBegin();
      }
      Serial.printf("[RTC标定] 稍后提醒 → 继续采样 (窗口保持), %lu 分钟后再弹窗\n",
                    (unsigned long)(RTC_CAL_REASK_MS / 60000UL));
    } else {
      Serial.println("[RTC标定] 稍后提醒, 但 RTC 读数不可信 → 本次作废");
      rc::rcCalAbort();
    }
    g_rtcCalNextAsk = millis() + RTC_CAL_REASK_MS;
    g_rccPhase      = RCC_IDLE;
  } else {
    // ---- 2「不要继续弹窗」: 结束采样 + **丢弃**已采数据 ----
    //   rcCalAbort() = 关窗 + 清采样起点 + 保留原有 k (下次是全新一轮)
    Serial.println("[RTC标定] 用户选择: 不要继续弹窗 → 结束本次采样并丢弃已采数据 (保留原有 k)");
    rc::rcCalAbort();
    g_rtcCalGiveUp  = true;        // ★ 本次开机不再自动开窗 (重启后重新评估)
    g_rtcCalNextAsk = 0;
    g_rccPhase      = RCC_IDLE;
  }
  rtcCalPopupReturn();
}

static void rtcCalPopupShow() {
  g_rtcCalSel  = 0;
  g_rtcCalBack = (g_screen == SCR_RTC_CAL) ? SCR_MAIN : g_screen;
  g_screen     = SCR_RTC_CAL;
  g_rtcCalAskAt = millis();       // ★ 弹窗出现 → 开始 30s 超时计时
  drawRtcCalDlg();
}

// 延长等待期间的"等待 WiFi 连接": 定期重试联网 / 重新拉一次 NTP 请求
//   ★ 只在 WiFi 开关**本来就是开的**前提下动射频 —— 用户点"否"的语义就是
//     "现在别开网", 所以我们绝不替他打开 WiFi; 开关开着只是当时没扫到 AP,
//     那就每隔 10 分钟再试一次, 这样 AP 恢复 / 换环境后能自动接上并立刻结算。
static void wifiCalWaitRetry(int64_t nowTrue) {
  static unsigned long lastTry = 0;
  if (millis() - lastTry < RTC_CAL_NET_RETRY_MS) return;
  lastTry = millis();

  if (WiFi.status() == WL_CONNECTED) {
    // 网已连上但还没对时成功 → 确保 SNTP 在跑 (ntpTick 里也有 10 分钟节流的兜底)
    if (!g_ntpSynced) {
      if (!g_ntpStarted)             ntpBegin();
      else if (!sntp_restart())      ntpBegin();
      Serial.printf("[RTC标定] 等待联网: 已连上 AP, 重新发起 NTP 对时 (还剩 %.1f h)\n",
                    (double)rc::rcCalWaitLeftSec(nowTrue) / 3600.0);
    }
    return;
  }
  Serial.printf("[RTC标定] 等待联网: 还剩 %.1f h, 重试自动连接…\n",
                (double)rc::rcCalWaitLeftSec(nowTrue) / 3600.0);
  wifiConnectFromNvs();
}

static void rtcCalWindowTick() {
  // ⓪ ★★ 弹窗 30s 无按键 → 默认按「稍后提醒我」处理 (2026-10-18) ★★
  //    ★ 必须放在所有状态分支之前: 弹窗既可能从"12h 刚满"那条路弹出,
  //      也可能从"等待联网"那条路 (1h 后重弹) 弹出, 两处都要能超时。
  if (g_rccPhase == RCC_ASK && g_screen == SCR_RTC_CAL) {
    if (millis() - g_rtcCalAskAt >= RTC_CAL_ASK_TIMEOUT_MS) {
      Serial.println("[RTC标定] 弹窗 30s 无按键 → 默认稍后提醒 (继续采样, 1h 后再问)");
      g_rtcCalSel = 1;                     // 等价于用户点了「稍后提醒我」
      rtcCalConfirm();
      return;
    }
  }

  // ① 没开窗 → 看该不该开
  if (!rc::rcCalActive()) {
    if (g_rtcCalGiveUp) return;                  // ★ 用户选过"不要继续弹窗" → 本次开机不再开
    if (g_screen == SCR_RTC_CAL) return;         // 弹窗还开着, 别重复开窗
    if (!g_wifiOn || !g_ntpSynced) return;       // 没网/没同步 → 先不折腾
    // ★★ 2026-10-28: 开窗失败后**冷却 10 分钟再试**, 否则每轮 loop 都会重试
    //   → 串口被 "\xE2\x9C\x97 写 RTC(窗口起点) 失败" 刷屏 (用户实测)。
    //   典型原因: 快捷设置页把 Reload 关了 (或 RTC 芯片异常)。
    if (g_rtcCalRetryAt && (int32_t)(millis() - g_rtcCalRetryAt) < 0) return;
    const int64_t raw = rc::rcRtcRaw();
    if (!raw || !rc::rcLooksSane(raw)) return;
    const int64_t now = rc::rcTrueFromRtc(raw);
    if (!rc::rcCalDue(now)) return;              // 距上次成功标定 < 14 天
    // ★ rcCalBegin() 会真的去写 RTC 钉窗口起点; 写不进去时它返回 false
    //   (Reload 未启用 / RTC 异常)。**必须看返回值**, 否则等于无脑重试。
    if (!rc::rcCalBegin(now, raw)) {
      g_rtcCalRetryAt = millis() + 10UL * 60UL * 1000UL;   // 10 分钟后再试
      Serial.println("[RTC标定] 本次开窗未成功 → 10 分钟后再试"
                     " (打开设置页 Reload 或检查 RTC 芯片)");
      return;
    }
    g_rtcCalRetryAt = 0;
    g_rtcCalGiveUp  = false;
    g_rtcCalNextAsk = 0;
    return;
  }

  const int64_t raw = rc::rcRtcRaw();
  if (!raw) return;                              // RTC 读不出来 → 交给 rtcWriteFromSystem 兜底
  const int64_t nowTrue = rc::rcTrueFromRtc(raw);

  // ② ★ "稍后提醒 / 继续等网" 状态 ★
  //    窗口保持打开 (采样继续累积), 这里做四件事:
  //      (a) NTP 一对上 → 立刻结算 (期间同步成功则立即计算);
  //      (b) 等满 48h 仍没网 → 作废;
  //      (c) 稍后提醒到期 (1h) 且还没结算 → **再弹一次窗**;
  //      (d) "等待 WiFi 连接": 开关本来就开着就定期重试自动连接。
  if (rc::rcCalWaiting()) {
    const bool fresh = g_ntpSynced && g_ntpSyncedAt &&
                       (millis() - g_ntpSyncedAt < RTC_CAL_NTP_FRESH_MS);
    if (fresh) {
      struct tm t = {};
      if (getLocalTime(&t, 0) && timeLooksValid(t)) {
        Serial.printf("[RTC标定] ⏳ 等待期间 NTP 对上了 (本次窗口共 %.1f h) → 立即结算\n",
                      (double)(nowTrue - rc::rcCalStartTrue()) / 3600.0);
        rc::rcCalFinish(rc::rcTmToEpoch(t), raw);
        g_rccPhase      = RCC_IDLE;
        g_rtcCalNextAsk = 0;                    // 已结算 → 不必再提醒
        if (g_screen == SCR_RTC_CAL) rtcCalPopupReturn();   // 弹窗开着就收掉
        return;
      }
    }
    if (rc::rcCalWaitExpired(nowTrue)) {
      Serial.printf("[RTC标定] ✗ 继续等待 %lld 小时仍未联网对时 → 本次采样作废 (保留原有 k)\n",
                    (long long)(RC_CAL_WAIT_MAX_SEC / 3600));
      rc::rcCalAbort();
      g_rccPhase      = RCC_IDLE;
      g_rtcCalNextAsk = 0;
      if (g_screen == SCR_RTC_CAL) rtcCalPopupReturn();
      return;
    }

    // (c) ★ 稍后提醒到期 (1h) 且仍未结算 → 再弹一次相同弹窗 (2026-10-18)
    //   ★ 用 (int32_t) 差值比较, millis 回绕也不会错
    if (g_rtcCalNextAsk && (int32_t)(millis() - g_rtcCalNextAsk) >= 0 &&
        g_screen != SCR_RTC_CAL) {
      g_rtcCalNextAsk = 0;
      Serial.println("[RTC标定] 稍后提醒到期 (1h) → 再次弹窗询问");
      rtcCalPopupShow();
      g_rccPhase = RCC_ASK;
      return;
    }

    wifiCalWaitRetry(nowTrue);
    return;
  }

  // ③ 窗口还没走满 12h
  if (!rc::rcCalWindowElapsed()) return;

  // ④ 正在等新鲜 NTP (最多 25 秒)
  if (g_rccPhase == RCC_WANT_NTP) {
    const bool fresh = g_ntpSynced && g_ntpSyncedAt &&
                       (millis() - g_ntpSyncedAt < RTC_CAL_NTP_FRESH_MS);
    if (fresh) {
      struct tm t = {};
      if (getLocalTime(&t, 0) && timeLooksValid(t)) {
        rc::rcCalFinish(rc::rcTmToEpoch(t), raw);
        g_rccPhase = RCC_IDLE;
      }
    } else if (millis() - g_rccAt > 25000UL) {
      Serial.println("[RTC标定] NTP 超时 → 弹窗询问用户");
      rtcCalPopupShow();
      g_rccPhase = RCC_ASK;       // ★ 只弹一次: 之后由用户按键决定 (是/否)
    }
    return;
  }

  // ⑤ 弹窗已弹出, 正等用户按键
  if (g_rccPhase == RCC_ASK) {
    // ★ 这期间 NTP 要是自己对上了 (比如用户刚把手机热点打开), 直接结算并把弹窗收掉 ——
    //   用户还没按键, 就不必再让他选"要不要开网"了。
    const bool fresh = g_ntpSynced && g_ntpSyncedAt &&
                       (millis() - g_ntpSyncedAt < RTC_CAL_NTP_FRESH_MS);
    if (fresh) {
      struct tm t = {};
      if (getLocalTime(&t, 0) && timeLooksValid(t)) {
        Serial.println("[RTC标定] 弹窗期间 NTP 已对上 → 直接结算");
        rc::rcCalFinish(rc::rcTmToEpoch(t), raw);
        g_rccPhase      = RCC_IDLE;
        g_rtcCalNextAsk = 0;                 // 已结算 → 不再提醒
        rtcCalPopupReturn();
      }
    }
    return;
  }

  // ⑥ 12h 刚到点
  if (g_wifiOn) {
    Serial.println("[RTC标定] 采样窗口 12h 已满 → 请求一次 NTP 刷新");
    ntpStop();
    g_ntpSynced   = false;
    g_ntpSyncedAt = 0;
    ntpBegin();
    g_rccPhase = RCC_WANT_NTP;
    g_rccAt    = millis();
  } else {
    Serial.println("[RTC标定] 采样窗口 12h 已满, 但 WiFi 未开 → 弹窗询问用户");
    rtcCalPopupShow();
    g_rccPhase = RCC_ASK;         // ★ 只弹一次 (旧代码每轮 loop 都重弹 → 整屏刷新风暴)
  }
}
static void btLowMemDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    const uint32_t now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = "内存不足, 无法开启蓝牙";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 40);
    TidelUI.smartPrint(l1);

    const char* l2 = "系统将关闭 Wi-Fi 以保证最佳蓝牙体验";
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 58);
    TidelUI.smartPrint(l2);

    char buf[48];
    const uint32_t needK = btMinHeap(btWantsBleOnly());
    snprintf(buf, sizeof(buf), "蓝牙需 %uK, 当前可用 %uK",
             (unsigned)(needK / 1024), (unsigned)(now / 1024));
    styleText(FONT_VOLT, C_INK(), C_PAPER());     // 小字, 免得挤
    w = TidelUI.getStrWidth(buf);
    u8g2Fonts.setCursor((296 - w) / 2, 74);
    TidelUI.smartPrint(buf);

    // 两个按钮 (选中者反色), 与蓝牙引导页同一套画法
    promptBtnsDraw(LOWMEM_NAMES, g_lowMemSel, 90);
  } while (display.nextPage());
}

// 继续走蓝牙页流程 (真正启动蓝牙栈) —— 由 btPageEnter 与提示页确认共用
static void btPageEnterReal();

static void btLowMemConfirm() {
  if (g_lowMemSel == 0) {
    // 关闭 Wi-Fi 释放内存 → 继续开蓝牙
    Serial.println("[内存] 用户选择: 关闭 Wi-Fi 以开启蓝牙");
    releaseWifiForBt();

    // ★ 2026-10-22: 关完 WiFi 再检查一次 —— 内存仍不够就**不要**硬上,
    //   否则 esp_bluedroid_init 会返回 ESP_ERR_INVALID_STATE (0x103),
    //   蓝牙页卡在"未就绪"且内部堆被残留栈白占 (实测 29KB)。
    //   残留栈先真正拆掉, 再判断。
    if (!btGuiReady() &&
        esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
      btStackDown();
    }
    const uint32_t needHeap = btMinHeap(btWantsBleOnly());
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < needHeap) {
      Serial.printf("[内存] 关闭 WiFi 后仍不足 (%u < %u) → 返回上一页\n",
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                    (unsigned)needHeap);
      g_screen = g_lowMemBack;
      if (g_screen == SCR_SETTINGS)        drawCtrlFull();
      else if (g_screen == SCR_MUSIC_LIST) drawMusicListFull();
      else                                 drawFull();
      return;
    }
    btPageEnterReal();
  } else {
    // 保留 Wi-Fi → 退回上一页
    Serial.println("[内存] 用户选择: 保留 Wi-Fi, 返回上一页");
    g_screen = g_lowMemBack;
    if (g_screen == SCR_SETTINGS)      drawCtrlFull();
    else if (g_screen == SCR_MUSIC_LIST) drawMusicListFull();
    else                                drawFull();
  }
}

// ============================================================
// ★ 开 Wi-Fi 内存不足的确认页 (2026-10-21)
// ------------------------------------------------------------
// 与"蓝牙开不了 → 问是否关 Wi-Fi"对称: 开 Wi-Fi 内存不够时, 问用户是否
// 关闭蓝牙 (会断开翻页器/耳机), 而不是静默把栈拆掉。
// ============================================================
static void wifiMemDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    const uint32_t now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = "内存不足, 无法开启 Wi-Fi";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 40);
    TidelUI.smartPrint(l1);

    const char* l2;
    if (btGuiReady() && btGuiBleOnly())
      l2 = "需关闭 Bluetooth Low Energy (BLE)";
    else if (btGuiReady())
      l2 = "需关闭 Bluetooth BR/EDR (BT)";
    else
      l2 = "需关闭占用内存的后台服务";
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 58);
    TidelUI.smartPrint(l2);

    char buf[48];
    snprintf(buf, sizeof(buf), "Wi-Fi 需 %uK, 当前可用 %uK",
             (unsigned)(WIFI_MIN_INTERNAL_HEAP / 1024), (unsigned)(now / 1024));
    styleText(FONT_VOLT, C_INK(), C_PAPER());     // 小字
    w = TidelUI.getStrWidth(buf);
    u8g2Fonts.setCursor((296 - w) / 2, 74);
    TidelUI.smartPrint(buf);

    promptBtnsDraw(WIFIMEM_NAMES, g_wifiMemSel, 90);
  } while (display.nextPage());
}

static void wifiMemConfirm() {
  if (g_wifiMemSel == 0) {
    Serial.println("[WiFi] 用户选择: 关闭蓝牙并开 Wi-Fi");
    btReconnectArm(false);

    // ★ 2026-11-05: 开关先定好并落盘 —— 如果蓝牙是 BLE-only 栈, 下面要软复位,
    //   复位后靠这些开关自动连 WiFi、不启动蓝牙。
    CTRL[CI_BT].enabled   = false;
    CTRL[CI_BLE].enabled  = false;
    g_btOn  = false;
    g_bleOn = false;
    CTRL[CI_WIFI].enabled = true;
    g_wifiOn = true;
    prefsSaveBt();
    prefsSaveBle();
    prefsSaveWifi();

    // ★ 2026-11-03: 不只看 g_btReady —— "g_btReady=false 但控制器/bluedroid
    //   还在"的残留态同样要拆, 否则那 60~86KB 一直占着, 开 WiFi 必然不够。
    if (btGuiReady() || esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
      // ★ 2026-11-05: BLE-only 栈拆不得 → 软复位 (复位后 WiFi 开关已是开)
      if (btRebootIfBleStack("开 WiFi 释放蓝牙", BT_BOOT_TO_MAIN)) return;
      if (!btStackDown()) {
        Serial.println("[WiFi] ⚠ 蓝牙栈未能释放 (连接进行中) → 仍尝试开 Wi-Fi");
      }
    }

    // ★ 2026-11-06: 从配网入口进来的 → 腾完内存直接拉起 AP, 不要去连 STA
    const bool toAp = g_wifiMemToAp;
    g_wifiMemToAp = false;
    if (toAp) {
      Serial.printf("[配网] 蓝牙已关闭, 内部堆 = %u → 启动配网\n",
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
      apStart();
      if (g_apActive) {
        g_screen = SCR_AP_SETUP;
        apSetupDraw();
      } else {
        g_screen = SCR_SETTINGS;
        drawCtrlFull();
      }
      return;
    }
    Serial.printf("[WiFi] 蓝牙已关闭, 内部堆 = %u → 开始连接\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    wifiConnectFromNvs();
    ntpBegin();
  } else {
    Serial.println("[WiFi] 用户选择: 取消 (保持蓝牙)");
  }
  g_screen = SCR_SETTINGS;
  drawCtrlFull();
}

// forceBleOnly: 由"设置页长按 BLE"传入, 强制只扫 BLE (把经典蓝牙关掉)
static bool g_btForceBleOnly = false;

static void btPageEnterReal() {
  // 仅 BLE 模式: BLE 开着但经典蓝牙关着 (给蓝牙翻页器这类纯 BLE 设备用),
  //   或者由长按 BLE 强制指定。
  const bool bleOnly = g_btForceBleOnly ||
                       (!CTRL[CI_BT].enabled && CTRL[CI_BLE].enabled);

  // ★ 已就绪但模式不同 (BT 页 ↔ BLE 页) 时也要调 btGuiStart:
  //   它内部会走 btGuiSetBleOnly(), 切换扫描轮转与列表过滤。
  if (!btGuiReady() || btGuiBleOnly() != bleOnly) {
    const bool ok = btGuiStart(bleOnly);
    const uint32_t leftHeap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    Serial.printf("[BT页] 蓝牙栈%s (内部堆剩余 %u)\n", ok ? "就绪" : "初始化失败",
                  (unsigned)leftHeap);
    // ★ 2026-11-03: 栈起来了但余量不足 —— A2DP 建链后 Bluedroid 会 OOM 断言
    //   (hash_map_set data != NULL)。这里提前警告, 别等崩了才知道。
    if (ok && leftHeap < 26000UL)
      Serial.println("[BT页] ⚠ 内部堆余量不足 26KB → 连接音频设备会因 Bluedroid "
                     "分配失败而 assert; 请关闭 Wi-Fi 后重进蓝牙页");
    // ★ 升级被挂起 (BLE 本轮连接还没结束) → 显示等待页, btUpgradeTick 会接手
    if (g_pendingUpgrade) {
      g_screen = SCR_BT_WAIT;
      Serial.println("[BT页] 升级挂起: 显示「正在开启蓝牙中……」");
      btWaitDraw();
      return;
    }
  }

  g_btSel      = 0;
  g_btTopIdx   = 0;
  g_stepBtList = 0;          // ★ 重新计"5 页全刷"的路程
  g_btConnWait = -1;
  btGuiClearFail();

  // ★ (a) 每次进页面**清空设备表**重新扫: 否则上次的残留(和一堆匿名设备)会一直占着
  //   32 个名额, 这次想连的目标可能根本进不来。
  btDevClear();

  // ★ 进入蓝牙页 = 用户开始主动管理: 回连恢复成"按页面模式"
  //   (开机自动回连的"仅 BLE"限制只属于开机那一次, 这里要清掉)
  g_reconnOnlyBle = false;

  // ★ 双模页: 优先经典音频 (音乐引导/设置页进 BT 页都是想连耳机);
  //   纯 BLE 页不适用 (只回连翻页器)
  g_reconnPreferBt = !bleOnly;

  // ★ 主动回连: 只要**还有某一类没连上**就武装 (共存: 两类互不阻塞)
  //   纯 BLE 页只回连 BLE 那半 (见 BtCore 的 btReconnUseBleOnly)。
  const bool needBt  = !g_clsConn && btPeerCount(false) > 0;
  const bool needBle = !g_bleConn && btPeerCount(true) > 0;
  if (needBt || needBle) {
    btReconnectArm(true);
    Serial.printf("[BT页] 尝试回连 (未连: %s%s, 共 BT %d / BLE %d 台)\n",
                  needBt ? "经典 " : "", needBle ? "BLE" : "",
                  btPeerCount(false), btPeerCount(true));
  }

  g_screen = SCR_BT;
  btPageDraw(true);
  g_btRefreshAt = millis() + BT_REFRESH_MS;
}

static void btPageEnter(bool forceBleOnly = false) {
  g_btForceBleOnly = forceBleOnly;
  const bool bleOnly = forceBleOnly ||
                       (!CTRL[CI_BT].enabled && CTRL[CI_BLE].enabled);
  Serial.printf("[BT页] 进入 (%s)\n", bleOnly ? "仅 BLE" : "经典 BT");

  // ★★ 2026-10-21 修正升级预检 ★★
  //   升级双模**不需要"当前就有 95KB"**: 拆掉纯 BLE 栈会先释放约 90KB,
  //   拆完再建双模是够的 (实测 21964 → 105KB)。旧写法每次升级都误弹 LowMem。
  //   只有 Wi-Fi 也开着时才真需要它让内存 → 那种情况弹窗确认关 Wi-Fi。
  const bool upgrading = btGuiReady() && btGuiBleOnly() && !bleOnly;
  const bool needHeap  = !btGuiReady() || (upgrading && CTRL[CI_WIFI].enabled);

  // ★★ 2026-10-22 修: 先清理"残留蓝牙栈"再判断内存 ★★
  //   日志现场: g_btReady=false (显示未就绪) 但控制器/Bluedroid 仍占着 ~80KB,
  //   内部堆只剩 29KB → 弹"内存不足"让用户关 WiFi, 而 WiFi 本来就是关的,
  //   接着 esp_bluedroid_init 返回 INVALID_STATE, 蓝牙页永远起不来。
  //   这里先把残留栈真正拆掉 (内部堆回到 ~111KB), 内存检查就不会误报。
  if (needHeap && !btGuiReady() &&
      esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
    Serial.println("[BT页] 检测到残留蓝牙栈 → 先释放再检查内存");
    // ★ 2026-11-05: 残留的是 BLE-only 栈 → 拆不得, 复位后直达蓝牙页
    //   (用 btRebootToClassicPage: 会把"音乐引导配对"标记一起带过去)
    btRebootToClassicPage("残留 BLE 栈清理");
    return;
    btStackDown();
  }

  const uint32_t needHeapBytes = btMinHeap(bleOnly);
  if (needHeap &&
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL) < needHeapBytes) {
    g_lowMemBack = g_btReturnToMusic ? SCR_MUSIC_LIST : SCR_SETTINGS;
    g_lowMemSel  = 0;
    g_screen     = SCR_BT_LOWMEM;
    Serial.printf("[内存] %s需要内部堆 ≥ %u (%s), 当前 %u → 弹出提示页询问是否关闭 Wi-Fi\n",
                  upgrading ? "切换到经典蓝牙 " : "蓝牙栈 ",
                  (unsigned)needHeapBytes, bleOnly ? "仅 BLE" : "经典 BT",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    btLowMemDraw();
    return;
  }
  // ★ 2026-11-03: 栈已就绪 (不重建) 时也提示一下余量 —— A2DP 建链还要 ~20KB,
  //   余量不足时走 btConnectAddr 的内存闸门, 那条路会给用户弹窗。
  if (!needHeap) {
    const uint32_t h = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (h < 26000UL)
      Serial.printf("[BT页] ⚠ 内部堆仅 %u 字节 → A2DP 建链可能 OOM; "
                    "建议先关闭 Wi-Fi\n", (unsigned)h);
  }

  btPageEnterReal();
}

// ---- 只连了 BLE 时退出蓝牙页的提示 ----
//   场景: 本次连上的是 BLE 设备 (比如翻页器/键盘), 经典蓝牙并没有连上任何东西。
//   经典蓝牙白白占着射频与功耗, 所以问一句是否关掉它。
static int       g_keepBtSel  = 0;                   // 0 = 关闭经典蓝牙 / 1 = 保留
static const char* const KEEPBT_NAMES[2] = { "关闭经典蓝牙", "保留经典蓝牙" };
//   ⚠ 名字用 g_keepBtSel (g_btSel 已被蓝牙页的设备光标占用)

static void btKeepBtDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = "您未连接经典蓝牙设备";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 44);
    TidelUI.smartPrint(l1);

    const char* l2 = "为了降低功耗，建议关闭经典蓝牙";
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 64);
    TidelUI.smartPrint(l2);

    // 两个按钮: 关闭经典蓝牙 / 保留经典蓝牙
    promptBtnsDraw(KEEPBT_NAMES, g_keepBtSel, 88);
  } while (display.nextPage());
}

static void btPageExitReal();

static void btKeepBtConfirm() {
  if (g_keepBtSel == 0) {
    // 关闭经典蓝牙: 连带把设置页开关同步掉 (BLE 保持开着 —— 它还在连着设备)
    Serial.println("[BT页] 用户选择: 关闭经典蓝牙 (省电)");
    CTRL[CI_BT].enabled = false;
    g_btOn              = false;
    // ★ 持久化 (2026-10-14): 这个选择只改内存的话, 重启又会把经典蓝牙打开
    //   (用户在设置页刚选的"省电"白选了)。BLE 状态一并写, 保持一致。
    prefsSaveBt();
    prefsSaveBle();
  } else {
    Serial.println("[BT页] 用户选择: 保留经典蓝牙");
  }
  btPageExitReal();
}

static void btPageExitReal() {
  // ★ 2026-10-24 按需求: 从 Moondrop Link 打开蓝牙页的, 退出后回 Moondrop Link
  if (g_btBackToMoondrop) {
    g_btBackToMoondrop = false;
    g_btAutoExitAt = 0;
    Serial.println("[BT页] 返回 Moondrop Link");
    appMoonDropEnter();
    return;
  }
  // ★ 从音乐引导进来的 = 用户**取消配对** → 回主界面 (设置页那条路径才回设置页)
  if (g_btReturnToMusic) {
    g_btReturnToMusic = false;
    g_btConnectedAt   = 0;
    if (btGuiConnected()) {
      // 长按 MID 退出时其实已经连上了 → 直接进选歌页
      Serial.println("[BT引导] 已连接 → 进入选歌页");
      musicListEnter();
    } else {
      Serial.println("[BT引导] 未连接 → 返回主界面");
      g_screen = SCR_MAIN;
      drawFull();
    }
    return;
  }
  g_screen = SCR_SETTINGS;
  drawCtrlFull();
}

static void btPageExit() {
  btGuiStopScan();

  // ★ 只连上了 BLE、经典蓝牙没连 → 提示是否关掉经典蓝牙 (省电)
  //   注意: BLE 配对会在 updateRadioLinkState() 里把 g_btConnected 置 false,
  //   所以"经典有连"时这里不会被误触发。
  if (g_blePaired && !g_btConnected && CTRL[CI_BT].enabled) {
    g_keepBtSel = 0;                 // 默认选中"关闭经典蓝牙" (推荐的省电选项)
    g_screen    = SCR_BT_KEEPBT;
    Serial.println("[BT页] 只连接了 BLE → 提示是否关闭经典蓝牙");
    btKeepBtDraw();
    return;
  }

  btPageExitReal();
}

// 提示页确认 (MID)
static void btPromptConfirm() {
  if (g_promptSel == 1) {                       // 脱机模式访问 → 离线音乐
    Serial.println("[BT引导] 用户选择: 脱机模式访问 → 离线音乐 (不解码/不出声)");
    g_musicOffline = true;
    musicListEnter();
    return;
  }
  // 去连接: 同步设置页开关 → 进蓝牙页; 配对完成后自动回选歌页
  // ★★ 2026-10-28: 此刻 BLE 还连着设备 → 本次音频流程"由 BLE 翻页器发起" ★★
  //   之后 (AutoBLEMode 打开时) 关蓝牙 / 回连失败 / 休眠 三处都会据此自动切回 BLE。
  const bool bleInUse = btGuiBleConn() || g_bleLinkUp;
  g_musicByBle = AutoBLEMode && bleInUse;
  Serial.printf("[BT引导] 用户选择: 去连接音频设备 → 打开经典蓝牙并进入配对页%s\n",
                g_musicByBle ? " (BLE 翻页器在用 → 记为「翻页器发起」)" : "");
  CTRL[CI_BT].enabled = true;
  g_btOn = true;
  // ★ 自动互斥: 要音频就**关闭 BLE**, 不再"打开 BT 顺带开 BLE"
  if (CTRL[CI_BLE].enabled) {
    CTRL[CI_BLE].enabled = false;
    g_bleOn = false;
  }
  // ★ 持久化: 用户既然走了音乐引导配对, 这个"开"必须记住 ——
  //   否则下次开机蓝牙又是关的, 还得再走一遍引导。
  prefsSaveBt();
  prefsSaveBle();
  g_btReturnToMusic = true;
  g_btConnectedAt   = 0;
  btPageEnter();
}

// 只局刷"选中框移动过的那两行" (与选歌页 musicListSetSel 同一思路)
//   ★ 之前光标每动一下都走 btPageDraw(false) —— 那会把整个列表区 (y=BT_LIST_Y..128)
//     都算进局刷窗口, 于是每按一次上下就是一次"整块重画"(约 1.2s, 满屏闪),
//     而实际只有两行的选中框/反色变了。
static void btPageRefreshRows(int rA, int rB) {
  int r0 = (rA < rB) ? rA : rB;
  int r1 = (rA > rB) ? rA : rB;
  if (r0 < 0) r0 = 0;
  if (r1 > BT_LIST_ROWS - 1) r1 = BT_LIST_ROWS - 1;
  if (r1 < r0) { btPageDraw(false); return; }        // 异常/跨页 → 退回整体局刷

  const int16_t y0 = (int16_t)(BT_LIST_Y + r0 * BT_ROW_H);
  const int16_t y1 = (int16_t)(BT_LIST_Y + (r1 + 1) * BT_ROW_H);
  display.setPartialWindow(BT_LIST_X, y0, BT_LIST_W, (uint16_t)(y1 - y0));
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int r = r0; r <= r1; r++) {
      const int oi = g_btTopIdx + r;
      if (oi >= btGuiOrderCount()) break;
      btPageDrawRow(r, oi);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

// ---- 光标移动 ----
static void btPageMove(int dir) {
  const int n = btGuiOrderCount();
  if (n <= 0 && dir == 0) return;
  const int total = n + 1;                  // ★ 设备 + 「清除所有回连设备」

  const int oldSel = g_btSel;
  const int oldTop = g_btTopIdx;

  int s = g_btSel + dir;
  if (s < 0)             s = total - 1;
  if (s >= total)        s = 0;
  g_btSel = s;

  // 页对齐 + 末页顶部对齐 (列表始终填满)
  int top = (g_btSel / BT_LIST_ROWS) * BT_LIST_ROWS;
  const int maxTop = (total > BT_LIST_ROWS) ? (total - BT_LIST_ROWS) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  g_btTopIdx = top;

  // 列表整体滚动了 → 内容全变, 只能整块局刷; 否则只刷动过的两行
  if (oldTop != g_btTopIdx) {
    // ★ 长列表策略: 每翻 5 页全刷一次 (清残影), 其余局刷
    if (listStepShouldFull(g_stepBtList)) btPageDraw(true);
    else                                  btPageDraw(false);
    return;
  }
  btPageRefreshRows(oldSel - g_btTopIdx, g_btSel - g_btTopIdx);
}

// ---- 连接选中设备 / 进入回连设备管理页 ----
static void btPageConnect() {
  const int n = btGuiOrderCount();

  // ★ 最后一项 =「管理回连设备」→ 进入管理页 (2026-10-20)
  //   点击不再直接清空: 先列出所有已保存的回连设备, 由用户逐台删除。
  if (g_btSel >= n) {
    btPeersEnter();
    return;
  }

  const int di = btGuiDevAt(g_btSel);
  if (di < 0) return;

  Serial.printf("[BT页] 连接 %s …\n",
                g_devs[di].hasName ? g_devs[di].name : "(未知设备)");
  // ★ 2026-10-22: 手动连接前先停自动回连 —— 否则回连会在同一时刻也发起
  //   BLE 链路, 两个请求打架 (日志里表现为 reason 256/2 连续断开、订阅超时)。
  btReconnectArm(false);
  btGuiClearFail();
  g_btConnWait = di;
  g_btConnAt   = millis();
  btGuiConnect(di);
  btPageDraw(false);
}

// ---- loop 轮询: 扫描轮转 + 连接结果 + 每 10s 刷新列表 ----
static void btPageTick() {
  if (g_screen != SCR_BT) return;

  // ★ 2026-11-03: 连接被 btConnectAddr 的内存闸门拒绝 → 明确告诉用户原因,
  //   否则表现为"点了设备没反应"。用户去设置页关掉 Wi-Fi 再点一次即可。
  if (g_btMemBlocked) {
    g_btMemBlocked = false;
    Serial.println("[BT页] 内存不足 → 本次连接已取消 (提示用户关闭 Wi-Fi)");
    popupShow(2, "内存不足", "无法连接蓝牙设备", "请先关闭 Wi-Fi", 4000);
  }

  // ★ 从音乐引导进来的配对流程: **连上后**才自动进选歌页
  //   (长按 MID 取消则走 btPageExit → 回主界面)
  if (g_btReturnToMusic) {
    if (btGuiConnected()) {
      if (!g_btConnectedAt) g_btConnectedAt = millis();
      else if (millis() - g_btConnectedAt > 800) {
        g_btReturnToMusic = false;          // 配对成功, 结束引导流程
        g_btConnectedAt   = 0;
        Serial.println("[BT引导] 配对完成 → 进入选歌页");
        musicListEnter();
        return;
      }
    } else {
      g_btConnectedAt = 0;
    }
  }

  btGuiTick();                       // 蓝牙栈扫描轮转

  // 连接结果检测 (超时即判失败)
  if (g_btConnWait >= 0) {
    // ★ 共存: 按"用户点的设备类型"判断是否成功, 不能看"任一类已连"
    const bool wantBle = (g_btConnWait < g_devCount &&
                          g_devs[g_btConnWait].radio == RADIO_BLE);
    const bool ok = wantBle ? g_bleConn : g_clsConn;
    if (ok) {
      Serial.printf("[BT页] 连接成功 (%s)\n", wantBle ? "BLE" : "经典音频");
      g_btConnWait  = -1;
      if (!wantBle) g_btConnected = true;   // 只有经典链路才点亮经典图标
      btPageDraw(false);
    } else if (millis() - g_btConnAt > BT_CONN_TIMEOUT_MS) {
      Serial.println("[BT页] 连接失败");
      btGuiMarkFail(g_btConnWait);
      g_btConnWait  = -1;
      g_btConnected = false;
      // ★ 手动连接失败 → 恢复自动回连 (5s 后再试, 别立刻撞上控制器)
      btReconnectArm(true);
      g_reconnNextAt = millis() + 5000;
      btPageDraw(false);
    }
  }

  // ★ 发现新设备就尽快刷一次, 不必干等 10s (否则刚进页面要盯着空列表十几秒)。
  //   整屏全刷要 3.4s, 所以限流到最短 3.5s 一次, 免得设备陆续出现时连着刷屏。
  static unsigned long lastDirtyDraw = 0;
  if (g_listDirty && millis() - lastDirtyDraw > 3500) {
    lastDirtyDraw  = millis();
    g_listDirty    = false;
    btPageDraw(false);
    g_btRefreshAt  = millis() + BT_REFRESH_MS;
    return;
  }

  // 每 10s 刷新一次列表
  if ((long)(millis() - g_btRefreshAt) >= 0) {
    g_btRefreshAt = millis() + BT_REFRESH_MS;
    btPageDraw(false);
  }
}

// ============================================================
// ★ 挂起升级的执行点 (2026-10-21 按需求)
// ------------------------------------------------------------
// 时序: BLE 第 N 次尝试结束 (成功/失败) → btReconnectTick 让位 →
//       这里确认连接流程真的停了 → 拆栈 → 重建双模 → 进入经典蓝牙页。
// 绝不会在第 N+1 次回连尝试开始之后再拆栈。
// ============================================================
static void btUpgradeTick() {
  static uint32_t upgradeFirstAt = 0;      // 本次挂起的起始时刻
  static uint32_t upgradeLastTry = 0;      // 上次尝试拆栈的时刻
  static uint8_t  upgradeFails   = 0;      // 拆栈被拒的次数

  if (!g_pendingUpgrade) { upgradeFirstAt = upgradeLastTry = 0; upgradeFails = 0; return; }
  if (upgradeFirstAt == 0) upgradeFirstAt = millis();

  // ★★ 2026-11-02: 拆栈是"可能失败"的操作 ★★
  //   btStackDown() 发现 BLE 底层链路还没收尾时会**拒绝拆栈** (硬拆必崩, 见
  //   btBleQuiesce)。这里限速重试 (1.5s 一次); 连续失败超过 12s 就放弃本次切换
  //   并回到蓝牙页 —— 否则用户会被永久锁在"正在开启蓝牙中……"等待页
  //   (该页忽略所有按键, 只有断电才能出来)。
  //   ⚠ 注意顺序: "等本轮 BLE 结果" 必须**有上限**。若 g_bleOpenPending 因为
  //     对端/控制器异常永远不落地, 直接 return 会让定时器永远走不到放弃分支。
  const bool     bleBusy  = g_bleConnecting || g_bleOpenPending;
  const bool     timedOut = (uint32_t)(millis() - upgradeFirstAt) > 12000UL;
  if (bleBusy && !timedOut) return;          // 本轮还在连, 继续等结果
  if (timedOut && bleBusy)
    Serial.println("[BT页] ⚠ 等待 BLE 结果超过 12s → 不再无限等待, 强行处理");

  if (upgradeLastTry && (uint32_t)(millis() - upgradeLastTry) < 1500UL) return;
  upgradeLastTry = millis();

  g_pendingUpgrade = false;
  Serial.println("[BT页] BLE 本轮尝试已结束 → 拆栈, 重建经典蓝牙并进入蓝牙页");
  btPageEnterReal();                        // btGuiStart(false) → 拆栈 → btInit

  if (g_pendingUpgrade) {                   // 拆栈又被拒: 底层链路还没收尾
    upgradeFails++;
    Serial.printf("[BT页] ⚠ 拆栈被拒 (第 %u 次), BLE 链路还没收尾 → 稍后重试\n",
                  (unsigned)upgradeFails);
    if (upgradeFails >= 4 || (uint32_t)(millis() - upgradeFirstAt) > 12000UL) {
      Serial.println("[BT页] ✗ 多次仍无法拆栈 → 放弃本次切换, 留在蓝牙页");
      g_pendingUpgrade = false;
      upgradeFirstAt = upgradeLastTry = 0;
      upgradeFails   = 0;
      g_btSel    = 0;
      g_btTopIdx = 0;
      g_screen   = SCR_BT;
      btPageDraw(true);
      popupShow(2, "蓝牙", "切换失败", "请稍后重试", 4000);
    }
  }
}

// ============================================================
// 触摸输入 (校准 + EMA + 去抖 + 长短按)
// ============================================================
#define LONG_PRESS_TIME      1200     // 长按判定 (ms) —— 电子纸无即时反馈,
                                      // 用户按得偏久, 900 容易误触
#define SHORT_PRESS_INTERVAL 250
#define LONG_CLEAR_INTERVAL  300
#define EMA_ALPHA            0.3f
#define DEBOUNCE_CNT         3      // 2026-10-22: 恢复 3 (严格档只在全刷后用)
#define SAMPLE_PERIOD_MS     2

// ★★ 触摸灵敏度: 双档 (2026-10-22 按反馈"太迟钝"改回) ★★
// ------------------------------------------------------------
//   全局恢复原来的**灵敏档** (按下 基线-1.0 / 松开 基线-0.5);
//   **只有**音乐播放页"封面全刷完成"之后的**一次**按键 (短按 UP/DN 切歌、
//   短按 MID 暂停/继续) 改用**严格档** (基线-3.0 / -1.5)。
//   原因: 灰度/黑白全刷刚结束时面板与电源干扰最大, 灵敏档会把残留噪声
//   当成按键; 全刷后第一下用严格档, 消费掉后立刻恢复灵敏, 不影响别处手感。
//   调法: 全局还嫌钝 → 减小 NORMAL 的 1.0; 全刷后还误触 → 加大 STRICT 的 3.0。
// ------------------------------------------------------------
#define TOUCH_PRESS_DELTA_NORMAL    1.0f
#define TOUCH_RELEASE_DELTA_NORMAL  0.5f
#define TOUCH_PRESS_DELTA_STRICT    3.0f
#define TOUCH_RELEASE_DELTA_STRICT  1.5f

static bool g_touchStrict = false;      // false = 灵敏档 (默认), true = 全刷后的严格档
static bool g_touchDisabled = false;    // ★ FPC 空载/损坏 → 开机检测到就停用触摸

struct TouchChannel {
  uint8_t pin;
  float filtered;
  uint16_t baseline;
  float press_threshold;
  float release_threshold;
  bool pressed;
  uint8_t press_cnt;
  uint8_t release_cnt;
  unsigned long last_trigger;
  bool long_used;
  unsigned long last_short;
  unsigned long last_long_clear;
  unsigned long last_repeat;      // ★ 长按连发的上次记账时刻 (生产者用)
  uint16_t minPressed;            // ★ 运行期按下时的最低读数 (诊断深睡唤醒阈值用)
};

static TouchChannel ch[3] = {
  { TOUCH_UP, 0, 0, 0, 0, false, 0, 0, 0, false, 0, 0, 0, 0xFFFF },
  { TOUCH_DN, 0, 0, 0, 0, false, 0, 0, 0, false, 0, 0, 0, 0xFFFF },
  { TOUCH_MI, 0, 0, 0, 0, false, 0, 0, 0, false, 0, 0, 0, 0xFFFF }
};

// 切换阈值档位 (灵敏 ↔ 严格): 立即按新差值重算三个通道的阈值
static void touchSetStrict(bool on) {
  if (g_touchStrict == on) return;
  g_touchStrict = on;
  const float pd = on ? TOUCH_PRESS_DELTA_STRICT : TOUCH_PRESS_DELTA_NORMAL;
  const float rd = on ? TOUCH_RELEASE_DELTA_STRICT : TOUCH_RELEASE_DELTA_NORMAL;
  for (int i = 0; i < 3; i++) {
    if (!ch[i].baseline) continue;
    ch[i].press_threshold   = (float)ch[i].baseline - pd;
    ch[i].release_threshold = (float)ch[i].baseline - rd;
  }
  Serial.printf("[触摸] 阈值档: %s (按下=基线-%.1f)\n", on ? "严格" : "灵敏", (double)pd);
}

// ---- 按键动作 ----
// ★ 电子单词卡 UI 层 (依赖上面的 display / styleText / C_INK 等, 所以在这里包含)
#include "WordCardUI.h"
// ★ 固件更新 OTA (同样依赖 display / styleText / TidelUI / drawCtrlTopBar /
//   promptBtnsDraw / musicFitText / appDrawGrid —— 都必须放在它们之后包含)
#include "OtaUpdate.h"
// ★ 2026-11-04: Lua 脚本框架 (依赖 display/styleText/TidelUI/musicFitText,
//   与 OtaUpdate.h 一样必须放在 main.cpp 后部)
#include "LuaApp.h"

#include "AirTransfer.h"
#include "Weather.h"         // ★ 2026-11-15: 天气数据 (和风/心知 + gzip)

// ============================================================
// ★ 2026-11-15: 天气页 (SCR_WEATHER)
//   · 未联网 / 无数据 → 只显示 "【未接入互联网】/【按任意键返回】";
//   · 有数据 → 提供商 · 城市 · 日期 / 图标 + 温度 + 现象 / 高低温 /
//     text 描述 / 更新时间 / 体感 / 风向风速;
//   · 进入时若距上次请求 ≥10 分钟 → 自动请求一次;
//   · UP/DN 切换提供商 (两家都启用时), MID 立即刷新, 其它键返回主界面。
// ============================================================
extern const uint8_t u8g2_font_open_iconic_weather_4x_t[] U8G2_FONT_SECTION("u8g2_font_open_iconic_weather_4x_t");

static void wxHooksInstall() {
  g_wxWidgetTextHook = []() -> const char* {
    static char buf[48];
    if (g_wxFetching) return "正在请求中";
    // ★ 2026-11-18: 只看数据是否在 15 分钟有效期内 —— 离网但数据还新鲜时继续显示;
    //   过期后首页统一显示"【天气离线】"(天气页仍可看缓存数据).
    if (!wxDataFresh()) return "【天气离线】";
    snprintf(buf, sizeof(buf), "%s %d°C", g_wxData.text, (int)g_wxData.temp);
    return buf;
  };
  g_wxCityTextHook = []() -> const char* {
    return g_wxData.city[0] ? g_wxData.city : "肥城";
  };
}

// 天气代码 → U8g2 open_iconic_weather 图标字符
//   图标顺序: 0=cloud 1=cloud-sun 2=fog 3=rain 4=snow 5=sun 6=thunder
//   open_iconic 字体从 0x40 ('@') 开始逐个对应
static char wxIconChar(const char* text, const char* code) {
  const int c = atoi(code);
  int idx = 5;                                  // 默认 sun
  if (c >= 100 && c <= 103)      idx = 1;       // 晴间多云
  else if (c == 104)             idx = 0;       // 阴
  else if (c >= 300 && c <= 399) idx = 3;       // 雨
  else if (c >= 400 && c <= 499) idx = 4;       // 雪
  else if (c >= 500 && c <= 599) idx = 2;       // 雾/霾/沙尘
  else if (c == 302 || c == 303) idx = 6;       // 雷阵雨
  else if (c == 100)             idx = 5;       // 晴
  if (text) {
    if (strstr(text, "雷")) idx = 6;
    else if (strstr(text, "雪")) idx = 4;
    else if (strstr(text, "雨")) idx = 3;
    else if (strstr(text, "雾") || strstr(text, "霾")) idx = 2;
    else if (strstr(text, "阴")) idx = 0;
    else if (strstr(text, "云")) idx = 1;
    else if (strstr(text, "晴")) idx = 5;
  }
  return (char)(0x40 + idx);
}

static void wxPageDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(6, 34);
    TidelUI.smartPrint("天气");

    // ★ 2026-11-18: 标题行 = 天气 [过期] 当前时间 …
    //   过期时在"天气"后加[过期] (仍可看缓存); 时间放在标题行左侧;
    //   右侧的 provider/城市/日期标题起点 hdrX 随它们动态右移, 避免重叠。
    const bool stale = (g_wxData.valid && !wxDataFresh());
    int16_t hdrX = 70;
    if (stale) {
      u8g2Fonts.setCursor(32, 34);
      TidelUI.smartPrint("[过期]");
      hdrX = 72;
    }
    if (g_timeValid) {
      styleText(FONT_VOLT, C_INK(), C_PAPER());
      char tbuf[8];
      snprintf(tbuf, sizeof(tbuf), "%02d:%02d", g_now.tm_hour, g_now.tm_min);
      u8g2Fonts.setCursor(stale ? 74 : 34, 34);
      TidelUI.smartPrint(tbuf);
      hdrX = stale ? 110 : 70;
    } else {
      hdrX = stale ? 74 : 70;
    }

    // ★ 2026-11-18: 只要曾经成功取到过天气, 天气页就显示缓存 (哪怕已过期),
    //   不再因为"没网"把整页变成离线提示 —— 过期与否由上面的[过期]标记表达。
    const bool off = !g_wxData.valid;

    if (off) {
      // ★ 不要用 break 跳出 do-while —— 那会跳过 nextPage(), GxEPD2 的窗口
      //   收不了尾, 屏幕直接卡死 (实测按几次键后整屏没反应)。
      styleText(FONT_CN, C_INK(), C_PAPER());
      const char* l1 = "【未接入互联网】";
      int16_t w = TidelUI.getStrWidth(l1);
      u8g2Fonts.setCursor((296 - w) / 2, 64);
      TidelUI.smartPrint(l1);
      styleText(FONT_VOLT, C_INK(), C_PAPER());
      const char* l2 = g_wxData.valid ? "（显示上次缓存） 按任意键返回" : "【按任意键返回】";
      w = TidelUI.getStrWidth(l2);
      u8g2Fonts.setCursor((296 - w) / 2, 90);
      TidelUI.smartPrint(l2);
    } else {
      char hdr[80];
      snprintf(hdr, sizeof(hdr), "%s - %s %s", wxProvName(g_wxData.prov),
               g_wxData.city[0] ? g_wxData.city : wxCityText(),
               g_wxData.dateText[0] ? g_wxData.dateText : "");
      styleText(FONT_VOLT, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(hdrX, 34);
      TidelUI.smartPrint(hdr);

      // 图标 (32x32) — U8g2 天气图标字体
      u8g2Fonts.setFont(u8g2_font_open_iconic_weather_4x_t);
      u8g2Fonts.setCursor(32, 82);   // ★ 2026-11-16: 右移 24px / 下移 36px
      // ★ 2026-11-16: 图标必须用 u8g2Fonts.print 直接输出 ——
      //   TidelUI.smartPrint 会按字符重新挑字体, 把 '@' 又当普通字符用 CJK 字体画, 结果就是一个 '@'。
      u8g2Fonts.print((char)wxIconChar(g_wxData.text, g_wxData.code));

      styleText(FONT_CN, C_INK(), C_PAPER());
      char line[64];
      snprintf(line, sizeof(line), "%d°C %s", (int)g_wxData.temp,
               g_wxData.text[0] ? g_wxData.text : "");
      u8g2Fonts.setCursor(88, 46);
      TidelUI.smartPrint(line);

      if (g_wxData.tmax || g_wxData.tmin) {
        snprintf(line, sizeof(line), "%d°C~%d°C", (int)g_wxData.tmin, (int)g_wxData.tmax);
        u8g2Fonts.setCursor(88, 60);
        TidelUI.smartPrint(line);
      }
      if (g_wxData.desc[0]) {
        styleText(FONT_VOLT, C_INK(), C_PAPER());
        u8g2Fonts.setCursor(88, 74);
        TidelUI.smartPrint(g_wxData.desc);
      }
      if (g_wxData.updateAt[0]) {
        styleText(FONT_VOLT, C_INK(), C_PAPER());
        char upd[48];
        snprintf(upd, sizeof(upd), "更新: %s", g_wxData.updateAt);
        u8g2Fonts.setCursor(88, 88);
        TidelUI.smartPrint(upd);
      }
      if (g_wxData.feels) {
        styleText(FONT_VOLT, C_INK(), C_PAPER());
        char fl[32];
        snprintf(fl, sizeof(fl), "体感%d°C", (int)g_wxData.feels);
        u8g2Fonts.setCursor(160, 52);
        TidelUI.smartPrint(fl);
      }
      if (g_wxData.windDir[0]) {
        styleText(FONT_VOLT, C_INK(), C_PAPER());
        char wd[48];
        snprintf(wd, sizeof(wd), "%s %s", g_wxData.windDir, g_wxData.windSpd);
        u8g2Fonts.setCursor(160, 68);
        TidelUI.smartPrint(wd);
      }
      // ★ 2026-11-17: 明天/后天预报 —— 带 daily.condition.text (本地化天气现象)
      //   今天的高低温/天气已在左侧当前天气区显示, 这里不重复占行。
      styleText(FONT_VOLT, C_INK(), C_PAPER());
      for (int i = 1; i < 3; i++) {
        if (!g_wxData.days[i].date[0]) continue;
        const char* nm = (i == 1) ? "明天" : "后天";
        const char* tx = g_wxData.days[i].text;
        char dl[56];
        if (tx[0])
          snprintf(dl, sizeof(dl), "%s %s %d~%d", nm, tx,
                   (int)g_wxData.days[i].tmin, (int)g_wxData.days[i].tmax);
        else
          snprintf(dl, sizeof(dl), "%s %d~%d", nm,
                   (int)g_wxData.days[i].tmin, (int)g_wxData.days[i].tmax);
        u8g2Fonts.setCursor(160, 86 + (i - 1) * 14);
        TidelUI.smartPrint(dl);
      }
    }

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(6, 122);
    const bool qqView = (g_wxData.prov[0] && strcmp(g_wxData.prov, "qq") == 0);
    TidelUI.smartPrint(qqView ? "UP/DN切源 MID每小时 长按返回"
                              : "UP/DN切源 MID刷新 长按返回");
  } while (display.nextPage());
  display.setFullWindow();
}

static void wxPageEnter() {
  g_screen = SCR_WEATHER;
  g_bookLastAct = millis();
  // 进入天气页: 距上次请求 ≥10 分钟才请求
  const bool needFetch = (g_wxLastAt == 0) ||
                         (uint32_t)(millis() - g_wxLastAt) >= WX_PAGE_INTERVAL_MS;
  wxPageDraw();
  if (needFetch) {
    wxFetch(true);
    wxPageDraw();
  }
}

static void wxPageExit() {
  // ★ 2026-11-18: 退出时把当前显示的提供商落成默认 (手动切换的兜底)。
  //   不落的话: 页面显示和风, 但 NVS 里还是心知 → 重启又回心知。
  if (g_wxData.valid && g_wxData.prov[0] && strcmp(g_wxData.prov, g_wxPreferred) != 0)
    wxPersistCurrentProv();
  g_screen = SCR_MAIN;
  drawFull();
}

// ============================================================
// ★ 2026-11-17: 和风「每小时天气」列表页 (SCR_WX_HOUR)
//   · 天气页 (和风数据) 单击 MID 进入;
//   · 列表: 时间 | 天气现象 | 温度 | 降水概率 | 风向风力, 一屏 5 行;
//   · UP/DN 短按滚动 1 行, 长按翻 5 行; MID 手动刷新;
//   · 长按 MID → 回天气页; 在天气页再长按 MID → 回主界面.
//   · 数据: /v7/weather/24h (wxFetchQqHourly), 进入时距上次 ≥10 分钟才请求.
// ============================================================
#define WXH_ROWS 5
static int  g_wxHourScroll = 0;
static bool g_wxHourBusy   = false;

static int wxHourMaxScroll() {
  return (g_wxHourCount > WXH_ROWS) ? (int)g_wxHourCount - WXH_ROWS : 0;
}

// 列表主体 (行 + 底部提示/页码) —— 整页和局刷共用
static void wxHourDrawList() {
  if (g_wxHourCount == 0) {
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = g_wxHourBusy ? "正在请求每小时天气…" : "暂无每小时天气数据";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 72);
    TidelUI.smartPrint(l1);
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    const char* l2 = "MID 重新请求    长按 MID 返回";
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 94);
    TidelUI.smartPrint(l2);
    return;
  }

  const int rows = WXH_ROWS;
  if (g_wxHourScroll > wxHourMaxScroll()) g_wxHourScroll = wxHourMaxScroll();
  for (int r = 0; r < rows; r++) {
    const int i = g_wxHourScroll + r;
    if (i >= (int)g_wxHourCount) break;
    const WxHour& h = g_wxHours[i];
    const int y = 54 + r * 14;

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    char tb[12];
    snprintf(tb, sizeof(tb), "%s%s", h.day[0] ? h.day : "", h.time);
    u8g2Fonts.setCursor(6, y);
    TidelUI.smartPrint(tb);

    styleText(FONT_CN, C_INK(), C_PAPER());
    char tx[24];
    snprintf(tx, sizeof(tx), "%.18s", h.text);   // 最多 6 个汉字
    u8g2Fonts.setCursor(54, y);
    TidelUI.smartPrint(tx);

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    char tp[12];
    snprintf(tp, sizeof(tp), "%d°C", (int)h.temp);
    u8g2Fonts.setCursor(126, y);
    TidelUI.smartPrint(tp);

    char pp[16];
    snprintf(pp, sizeof(pp), "降水%u%%", (unsigned)h.pop);
    u8g2Fonts.setCursor(162, y);
    TidelUI.smartPrint(pp);

    if (h.windDir[0]) {
      char wd[32];
      snprintf(wd, sizeof(wd), "%s%u级", h.windDir, (unsigned)h.windScale);
      u8g2Fonts.setCursor(216, y);
      TidelUI.smartPrint(wd);
    }
  }

  styleText(FONT_VOLT, C_INK(), C_PAPER());
  u8g2Fonts.setCursor(6, 124);
  TidelUI.smartPrint("UP/DN翻页 MID刷新 长按返回");
  char pg[16];
  const int last = (g_wxHourScroll + rows <= (int)g_wxHourCount)
                     ? g_wxHourScroll + rows : (int)g_wxHourCount;
  snprintf(pg, sizeof(pg), "%d-%d/%u", g_wxHourScroll + 1, last,
           (unsigned)g_wxHourCount);
  const int16_t pw = TidelUI.getStrWidth(pg);
  u8g2Fonts.setCursor(290 - pw, 124);
  TidelUI.smartPrint(pg);
}

// partial=true: 只局刷列表区 (翻页用, 比整页快得多); false: 整页 (进页/刷新)
static void wxHourDraw(bool partial) {
  if (partial) {
    display.setPartialWindow(0, 44, 296, 84);
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      wxHourDrawList();
    } while (display.nextPage());
    display.setFullWindow();
    return;
  }

  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawStatusBar();

    styleText(FONT_CN, C_INK(), C_PAPER());
    char title[40];
    snprintf(title, sizeof(title), "每小时天气 · %s", wxCityText());
    u8g2Fonts.setCursor(6, 34);
    TidelUI.smartPrint(title);

    char right[32] = "";
    if (g_wxHourBusy)        snprintf(right, sizeof(right), "正在请求中");
    else if (g_wxHourUpd[0]) snprintf(right, sizeof(right), "更新 %s", g_wxHourUpd);
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    int16_t w = TidelUI.getStrWidth(right);
    u8g2Fonts.setCursor(290 - w, 34);
    TidelUI.smartPrint(right);

    wxHourDrawList();
  } while (display.nextPage());
  display.setFullWindow();
}

static void wxHourRefresh() {
  if (g_wxHourBusy) return;
  g_wxHourBusy = true;
  wxHourDraw(false);                  // 先上屏"正在请求中"
  const bool ok = wxFetchQqHourly();
  g_wxHourBusy = false;
  if (!ok) Serial.println("[天气] 每小时天气请求失败");
  wxHourDraw(false);
}

static void wxHourEnter() {
  g_screen = SCR_WX_HOUR;
  g_bookLastAct = millis();
  g_wxHourScroll = 0;
  const bool need = (g_wxHourCount == 0) ||
                    (uint32_t)(millis() - g_wxHourAt) >= WX_PAGE_INTERVAL_MS;
  if (need) wxHourRefresh();
  else      wxHourDraw(false);
}

static void wxHourExit() {
  g_screen = SCR_WEATHER;
  g_bookLastAct = millis();
  wxPageDraw();
}

// ============================================================
// ★ 2026-11-05: 空中传输页 (设置页光标停在 Reload 上, 长按 MID 进入)
// ------------------------------------------------------------
//   进入前**必须测试 SD 卡能否挂载**: 卡在位但挂载失败(坏卡) → 弹窗拒绝进入,
//   否则推送数据会直接出错。没插卡则用机身存储 (SPIFFS)。
//   进入时若 WiFi 未连 → 自动拉起自动连接状态机。
// ============================================================
static void airDraw() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawCtrlTopBar();

    const bool wifiOk = (WiFi.status() == WL_CONNECTED);

    styleText(FONT_CN, C_INK(), C_PAPER());
    char line[64];
    if (wifiOk) snprintf(line, sizeof(line), "本机 IP: %s", WiFi.localIP().toString().c_str());
    else        snprintf(line, sizeof(line), "正在连接 WiFi…");
    int16_t w = TidelUI.getStrWidth(line);
    u8g2Fonts.setCursor((296 - w) / 2, 46);
    TidelUI.smartPrint(line);

    styleText(FONT_VOLT, C_INK(), C_PAPER());
    const char* l2 = wifiOk ? "请在同一局域网下访问本机地址" : "请先在设置页打开并连上 Wi-Fi";
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 64);
    TidelUI.smartPrint(l2);
    const char* l3 = "即可向机身存储读写数据";
    w = TidelUI.getStrWidth(l3);
    u8g2Fonts.setCursor((296 - w) / 2, 78);
    TidelUI.smartPrint(l3);

    const uint32_t used = airStoreUsed();
    const uint32_t lim  = AIR_STORE_LIMIT;
    char cap[72], freeTxt[48];
    snprintf(cap, sizeof(cap), "机身存储 %.1fMB / %.1fMB",
             used / 1048576.0, lim / 1048576.0);
    w = TidelUI.getStrWidth(cap);
    u8g2Fonts.setCursor((296 - w) / 2, 94);
    TidelUI.smartPrint(cap);

    // ★ 2026-11-06: 剩余量按 MB/GB 自适应 (32G 卡显示 24.3GB, 不再是 24576.0MB)
    uint64_t freeB = 0;
    if (stg::sdReady()) {
      uint64_t st = 0, su = 0;
      airSdUsage(&st, &su);
      freeB = (st > su) ? (st - su) : 0;
    } else {
      freeB = airStoreFree();
    }
    airFmtCap(freeTxt, sizeof(freeTxt), freeB);
    char line3[64];
    snprintf(line3, sizeof(line3), "剩余 %s 可用", freeTxt);
    w = TidelUI.getStrWidth(line3);
    u8g2Fonts.setCursor((296 - w) / 2, 108);
    TidelUI.smartPrint(line3);

    const char* hint = g_airOn ? "长按MID退出" : "长按MID退出 (Web未启动)";
    w = TidelUI.getStrWidth(hint);
    u8g2Fonts.setCursor((296 - w) / 2, 124);
    TidelUI.smartPrint(hint);
  } while (display.nextPage());
  display.setFullWindow();
}

static bool g_airBtWasOn   = false;   // ★ 2026-12-11: 进入空中传输时蓝牙是开着的
static bool g_airSleepOff  = false;   // ★ 已关闭 WiFi modem sleep

static bool airEnter() {
  // ① SD 卡可用性: 卡在位就必须能挂载, 否则拒绝进入 (坏卡推送会出错)
  if (stg::cardPresent()) {
    const bool ok = sdEnsure() && SD_MMC.cardType() != CARD_NONE;
    if (!ok) {
      Serial.println("[空中传输] SD 卡在位但挂载失败 (坏卡?) → 拒绝进入");
      popupShow(2, "SD卡不可用", "请更换卡或重新插拔尝试", "或拔出存储卡使用机身存储", 6000);
      return false;
    }
    Serial.println("[空中传输] SD 卡挂载正常 → 文件写入 SD 卡");
    airSyncBoth();           // ★ 2026-11-10: SPIFFS ↔ SD 双向互补
  } else {
    Serial.println("[空中传输] 未插 SD 卡 → 文件写入机身存储 (SPIFFS)");
    stg::spiffsReady();
  }

  // ② WiFi: 没连就拉起自动连接
  if (WiFi.status() != WL_CONNECTED) {
    if (!CTRL[CI_WIFI].enabled) {
      CTRL[CI_WIFI].enabled = true;
      g_wifiOn = true;
      prefsSaveWifi();
    }
    Serial.println("[空中传输] WiFi 未连接 → 自动连接");
    wifiConnectFromNvs();
    ntpBegin();
  }

  // ★★ 2026-12-11 提速 ★★
  //   ESP32 的 WiFi 默认跑 modem sleep (省电), 上传吞吐被压到几十 KB/s ——
  //   30MB 文件要传 20 分钟。关闭 modem sleep 后通常能提升一个数量级。
  //   ★ 与蓝牙同时开启时**不能**关 (esp_wifi_start 会 abort, 见 apStart 的注释),
  //     所以先看蓝牙控制器状态: 经典栈可以拆掉, BLE-only 栈不能拆 (会死机)。
  if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
    if (g_btInitedBleOnly) {
      Serial.println("[空中传输] ⚠ BLE-only 栈无法拆除 → WiFi 保持 modem sleep, 上传较慢");
    } else {
      Serial.println("[空中传输] 蓝牙开启中 → 先关蓝牙, 以便关闭 WiFi modem sleep");
      g_airBtWasOn = true;
      btOffAndFree("空中传输: 提升 WiFi 吞吐");
    }
  }
  if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_IDLE) {
    WiFi.setSleep(false);            // 必须在 WiFi.mode()/启动之后才生效
    g_airSleepOff = true;
    Serial.printf("[空中传输] WiFi modem sleep 已关闭 (getSleep=%d) → 上传吞吐提升\n",
                  (int)WiFi.getSleep());
  } else {
    Serial.printf("[空中传输] ⚠ 无法关闭 modem sleep (蓝牙控制器未空闲) → 上传会慢\n");
  }

  g_screen      = SCR_AIR;
  g_bookLastAct = millis();
  airDraw();
  airWebBegin();      // 没连上也能先监听, 连上后 handleClient 生效
  return true;
}

static void airExit() {
  airWebEnd();
  // ★ 2026-12-11: 恢复省电设置 / 蓝牙 (进入时为提升吞吐关掉的)
  if (g_airSleepOff) {
    g_airSleepOff = false;
    WiFi.setSleep(true);
    Serial.println("[空中传输] WiFi modem sleep 已恢复 (省电)");
  }
  if (g_airBtWasOn) {
    g_airBtWasOn = false;
    Serial.println("[空中传输] 恢复蓝牙 (进入时为提速关闭的)");
    if (!btGuiStart(false))
      Serial.println("[空中传输] ⚠ 蓝牙恢复失败 (内部内存不足?) → 可在蓝牙页手动重开");
  }
  g_screen = SCR_SETTINGS;
  g_bookLastAct = millis();
  drawCtrlFull();
  Serial.println("[空中传输] 退出");
}

// loop 里推进: Web 请求 + WiFi 状态变化时重绘
static void airTick() {
  if (g_screen != SCR_AIR) {
    if (g_airOn) airWebEnd();          // 离开页面 → 停 Web (省电/省资源)
    return;
  }
  airWebTick();
  static bool lastWifiOk = false;
  const bool wifiOk = (WiFi.status() == WL_CONNECTED);
  // ★ 2026-11-06: 只在 WiFi 状态变化时整屏画一次。原来每 5 秒重画一次,
  //   电子纸每次全刷 3.4s, 停在页面上会一直 "PowerOn/Update_Full/PowerOff"。
  if (wifiOk != lastWifiOk) {
    lastWifiOk = wifiOk;
    if (wifiOk && !g_airOn) airWebBegin();
    airDraw();
  }
}

// ============================================================
// ★ 2026-11-04 新增: Lua 脚本页
// ------------------------------------------------------------
//   列表页 (SCR_LUA_LIST): 读 SD /scripts/*.lua; 首次进入自动建目录并放
//       一个 hello.lua 示例。UP/DN 选, MID 运行, 长按 MID 回应用网格。
//   运行页 (SCR_LUA_RUN): 脚本自己画屏 (screen.flush); 短按 UP/DN/MID 进
//       Lua 按键队列; 长按 MID 请求退出 (lua_sethook 能打断死循环)。
//   ★ 进运行页前先拆蓝牙栈: Lua 堆 + 16KB 任务栈都吃内部 RAM。
//     按需求"不要求与其它功能共存, WiFi / BT / BLE 其一可用即可"——
//     WiFi 保持当前开关状态, 脚本里可以直接 wifi.connected() 查。
// ============================================================
#define LUA_LIST_ROWS 6
#define LUA_LIST_MAX  24

static int  g_luaSel   = 0;
static int  g_luaTop   = 0;
static char g_luaFiles[LUA_LIST_MAX][48];
static int  g_luaFileN = 0;

static const char LUA_DEMO[] =
  "-- hello.lua: 最小示例 (放在 SD 卡 /scripts 下)\n"
  "-- 可用 API 见 src/LuaApp.h 顶部注释\n"
  "log(\"hello from lua\")\n"
  "screen.clear()\n"
  "screen.text(8, 30, \"Hello, Liware!\")\n"
  "screen.text(8, 52, \"按任意键继续\")\n"
  "screen.flush()\n"
  "local k = key.wait(10000)\n"
  "screen.clear()\n"
  "screen.text(8, 30, \"你按了: \" .. tostring(k))\n"
  "screen.text(8, 52, \"date: \" .. date())\n"
  "screen.flush()\n"
  "sleep(1500)\n";

static void luaScanScripts() {
  g_luaFileN = 0;
  if (!sdEnsure()) return;
  File d = stg::open(LUA_SCRIPT_DIR);
  if (!d || !d.isDirectory()) { if (d) d.close(); return; }
  for (File f = d.openNextFile(); f && g_luaFileN < LUA_LIST_MAX; f = d.openNextFile()) {
    if (!f.isDirectory()) {
      const char* nm = f.name();
      const char* base = strrchr(nm ? nm : "", '/');
      if (base) nm = base + 1;
      const size_t L = nm ? strlen(nm) : 0;
      if (L > 4 && !strcasecmp(nm + L - 4, ".lua"))
        snprintf(g_luaFiles[g_luaFileN++], sizeof(g_luaFiles[0]), "%s", nm);
    }
    f.close();
  }
  d.close();
}

static void luaListClampTop() {
  const int maxTop = (g_luaFileN > LUA_LIST_ROWS) ? (g_luaFileN - LUA_LIST_ROWS) : 0;
  if (g_luaSel < g_luaTop) g_luaTop = g_luaSel;
  if (g_luaSel >= g_luaTop + LUA_LIST_ROWS) g_luaTop = g_luaSel - LUA_LIST_ROWS + 1;
  if (g_luaTop < 0) g_luaTop = 0;
  if (g_luaTop > maxTop) g_luaTop = maxTop;
}

static void luaListDraw(bool full) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 20, 296, 108);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("脚本");

    if (g_luaFileN == 0) {
      styleText(FONT_CN, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(10, 58);
      TidelUI.smartPrint("SD 卡 /scripts 下没有 .lua");
      u8g2Fonts.setCursor(10, 80);
      TidelUI.smartPrint("把脚本拷进去再进来");
    } else {
      luaListClampTop();
      for (int r = 0; r < LUA_LIST_ROWS; r++) {
        const int i = g_luaTop + r;
        if (i >= g_luaFileN) break;
        const int16_t y = (int16_t)(22 + r * 16);
        const bool sel = (i == g_luaSel);
        if (sel) display.fillRect(0, y, 296, 16, C_INK());
        styleText(FONT_CN, sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
        char shown[40];
        musicFitText(g_luaFiles[i], shown, sizeof(shown), 270);
        u8g2Fonts.setCursor(8, y + 13);
        TidelUI.smartPrint(shown);
      }
      drawPageScrollbar(20, (int16_t)(LUA_LIST_ROWS * 16), g_luaTop, g_luaFileN, LUA_LIST_ROWS);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void luaListMove(int dir) {
  if (g_luaFileN <= 0) return;
  g_luaSel = (g_luaSel + dir + g_luaFileN) % g_luaFileN;
  luaListClampTop();
  luaListDraw(false);
}

static void luaListEnter() {
  g_luaSel = 0;
  g_luaTop = 0;
  if (sdEnsure()) {
    if (!stg::exists(LUA_SCRIPT_DIR)) {
      stg::mkdir(LUA_SCRIPT_DIR);
      File f = stg::open(LUA_SCRIPT_DIR "/hello.lua", FILE_WRITE);
      if (f) { f.print(LUA_DEMO); f.close(); }
      Serial.println("[Lua] 已创建 /scripts/hello.lua 示例");
    }
  }
  luaScanScripts();
  g_screen = SCR_LUA_LIST;
  g_bookLastAct = millis();
  luaListDraw(true);
  Serial.printf("[Lua] 脚本列表: %d 个 (SD /scripts)\n", g_luaFileN);
}

// 运行页的两种静态画面: 刚启动 / 出错
static void luaRunDrawInfo(const char* line1, const char* line2, const char* line3) {
  display.setPartialWindow(0, 0, 296, 128);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    drawBookTopBar("脚本");
    styleText(FONT_CN, C_INK(), C_PAPER());
    int16_t w = TidelUI.getStrWidth(line1);
    u8g2Fonts.setCursor((296 - w) / 2, 56);
    TidelUI.smartPrint(line1);
    styleText(FONT_VOLT, C_INK(), C_PAPER());
    if (line2 && line2[0]) {
      w = TidelUI.getStrWidth(line2);
      u8g2Fonts.setCursor((296 - w) / 2, 78);
      TidelUI.smartPrint(line2);
    }
    if (line3 && line3[0]) {
      w = TidelUI.getStrWidth(line3);
      u8g2Fonts.setCursor((296 - w) / 2, 98);
      TidelUI.smartPrint(line3);
    }
  } while (display.nextPage());
  display.setFullWindow();
}

static void luaRunEnter() {
  if (g_luaFileN <= 0) return;
  const int i = g_luaSel;
  if (i < 0 || i >= g_luaFileN) return;

  char path[96];
  snprintf(path, sizeof(path), "%s/%s", LUA_SCRIPT_DIR, g_luaFiles[i]);

  // ★ 按需求"运行时 WiFi / BT / BLE 其一可用即可":
  //   内部堆够 (≥42KB) 就**保留**蓝牙 —— 脚本里能用 bt.mode()/bt.connected()
  //   查状态; 不够才拆栈腾地方 (蓝牙栈占 60~86KB, 拆了任务栈才建得起来)。
  {
    const uint32_t heapNow = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const bool btUp = btGuiReady() ||
                      esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE;
    if (heapNow < 42000UL && btUp) {
      Serial.printf("[Lua] 内部堆 %u < 42000 → 释放蓝牙栈腾地方给脚本\n",
                    (unsigned)heapNow);
      btOffAndFree("Lua 脚本");
    } else {
      Serial.printf("[Lua] 内部堆 %u → 保留蓝牙 (脚本可查询状态)\n", (unsigned)heapNow);
    }
  }

  g_screen      = SCR_LUA_RUN;
  g_bookLastAct = millis();
  g_luaErr[0]   = 0;
  luaRunDrawInfo("正在启动脚本…", g_luaFiles[i], "");
  Serial.printf("[Lua] 运行 %s\n", path);
  if (!luaStartScript(path)) {
    Serial.printf("[Lua] ✗ 启动失败: %s\n", g_luaErr);
    luaRunDrawInfo("脚本启动失败", g_luaErr, "按任意键返回");
  }
}

// loop 里推进: 脚本结束后回列表; 出错则停在错误提示页等按键
static void luaTick() {
  if (g_screen != SCR_LUA_RUN) return;
  if (g_luaRunning) return;            // 运行中: sleepTick 已经跳过计时

  static bool errShown = false;
  if (!g_luaFailed) { errShown = false; luaListEnter(); return; }
  if (!errShown) {
    errShown = true;
    Serial.printf("[Lua] 错误: %s\n", g_luaErr);
    luaRunDrawInfo("脚本出错", g_luaErr, "按任意键返回");
  }
}
void onShortPress(int idx) {
  // ★★ 2026-10-28 (AutoBLEMode): 休眠确认页显示中 → 本次按键只用来"取消休眠并回原页面"
  //   本机触摸 / BOOT 键 / BLE 翻页器按键 最后都汇到这里, 一处拦截就全覆盖。
  if (sleepAskCancelByInput()) return;
  Serial.printf("[按键] 短按 %s (页 %d)\n",
                idx == 0 ? "UP" : idx == 1 ? "DN" : "MID", (int)g_screen);

  // ★ 2026-11-04: Lua 运行页 —— 运行中把按键交给脚本; 已结束则任意键回列表
  if (g_screen == SCR_LUA_RUN) {
    if (g_luaRunning) luaKeyPush((uint8_t)idx);
    else              luaListEnter();
    g_bookLastAct = millis();
    return;
  }

  // ★ 曲库扫描中: 忽略按键 (扫描任务在 Core0 跑, 完成前不要操作界面)
  if (g_musicScanState == 1) { Serial.println("[音乐] 扫描中, 忽略按键"); return; }

  // ★ 弹窗显示中: MID 立即关闭 (不执行其它动作); 其它键先关弹窗再继续
  if (g_popupActive) {
    popupHide();
    if (idx == 2) return;
  }

  // ★ 2026-11-15: 空中传输页 —— 短按不要落到主界面逻辑里
  //   (实测按 UP/DN/MID 会误触发主界面焦点, 直接进了图库)
  if (g_screen == SCR_AIR) {
    if (idx == 2) airExit();
    g_bookLastAct = millis();
    return;
  }

  // ★ 升级等待页: 忽略所有按键 (等 BLE 本轮结果)
  if (g_screen == SCR_BT_WAIT) return;

  // ★ 阅读索引构建中: 忽略所有按键 (构建任务正在写索引, 不能切页/退出)
  if (g_readState == 1) { Serial.println("[阅读] 索引构建中, 忽略按键"); return; }

  // ★ 有按键就进入 3s 静默期: 期间不滚动歌词、不做灰度刷屏 ——
  //   刷屏会长时间占住 loop, 把按键采样挤掉 (短按被吞 / 误判长按)。
  g_uiMuteUntil = millis() + 3000;

  // ★ 书库: 屏幕已断电 → 任意按键先唤醒并全刷当前页 (本次按键不执行)
  if (bookCtxActive() && g_bookEpdOff) { bookWakeScreen(idx, false); return; }

  // ===== 我的书库 =====
  if (g_screen == SCR_BOOK_LIST) {
    if (g_bookError) return;                    // SD 未就绪: 只有长按 MID 能退
    if (bk::g_bookN <= 0) return;               // 空书库: 按键无动作
    if (idx == 0)       bookListSetSel(g_bookSel - 1, true);
    else if (idx == 1)  bookListSetSel(g_bookSel + 1, true);
    else                readOpenBook(g_bookSel);    // MID: 打开书 (无索引则先建索引)
    g_bookLastAct = millis();
    return;
  }
  if (g_screen == SCR_BOOK_SET) {
    if (idx == 0)       bookSetMove(-1);
    else if (idx == 1)  bookSetMove(+1);
    else                bookSetConfirm();
    g_bookLastAct = millis();
    return;
  }
  if (g_screen == SCR_BOOK_DEL) {
    if (idx == 0 || idx == 1) {
      g_bookDelSel = !g_bookDelSel;
      bookDelDraw();
    } else {
      bookDelConfirm();
    }
    g_bookLastAct = millis();
    return;
  }
  // ★ 2026-11-03: 重置本书确认页 —— UP/DN 切「取消/重置」, MID 执行
  if (g_screen == SCR_BOOK_RESET) {
    if (idx == 0 || idx == 1) {
      g_bookResetSel = !g_bookResetSel;
      bookResetDraw();
    } else {
      bookResetConfirm();
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 应用网格 / MoonDrop Link / 多选页 =====
  if (g_screen == SCR_APP) {
    if (idx == 0)       g_appSel = (g_appSel + 5) % 6;
    else if (idx == 1)  g_appSel = (g_appSel + 1) % 6;
    else if (g_appSel == 0) appMoonDropEnter();
    else if (g_appSel == 1) otaEnter();                      // ★ 固件更新 (OTA)
    else if (g_appSel == 2) luaListEnter();                  // ★ Lua 脚本
    else if (g_appSel == 5) { g_screen = SCR_MAIN; drawFull(); }
    if (g_screen == SCR_APP) appDrawGrid(false);
    g_bookLastAct = millis();
    return;
  }
  // ===== Lua 脚本列表: UP/DN 选, MID 运行 =====
  if (g_screen == SCR_LUA_LIST) {
    if (idx == 0)       luaListMove(-1);
    else if (idx == 1)  luaListMove(+1);
    else                luaRunEnter();
    g_bookLastAct = millis();
    return;
  }
  // ===== 固件更新页 (只有 MID 短按在"没有更新进行中"时有效) =====
  if (g_screen == SCR_OTA) {
    otaKeyShort(idx);
    g_bookLastAct = millis();
    return;
  }
  if (g_screen == SCR_APP_MOONDROP) {
    if (g_mdUnavailable) {
      // 图一: 两个按钮, UP/DN 切换, MID 执行
      if (idx == 0 || idx == 1) {
        g_mdNoDevSel = !g_mdNoDevSel;
        appMoonDropDraw(false);
      } else if (g_mdNoDevSel == 0) {
        g_btBackToMoondrop = true;           // 退出蓝牙页 → 回 Moondrop Link
        btPageEnter();                       // 打开蓝牙去连接设备 (经典 BT)
      } else {
        appPageEnter();                      // 关闭 Moondrop Link
      }
      g_bookLastAct = millis();
      return;
    }
    if (idx == 0)       g_mdSel = (g_mdSel + 5) % 6;
    else if (idx == 1)  g_mdSel = (g_mdSel + 1) % 6;
    else {
      switch (g_mdSel) {
        case 0:                                  // 刷新
          gaiaQueryAll();
          // ★ 立即把已知的 GAIA 数据同步到本地并重绘 (不等 loop 节流),
          //   否则刷新后页面可能还显示切走之前的旧值
          if (g_gaiaGain >= 0) g_mdGain = g_gaiaGain;
          if (g_gaiaAnc  >= 0) g_mdAnc  = g_gaiaAnc;
          if (g_gaiaLed  >= 0) g_mdLed  = g_gaiaLed;
          Serial.printf("[应用] Moondrop Link: 刷新耳机电量/设置 (ANC=%d)\n", (int)g_gaiaAnc);
          break;
        case 1: case 2:                          // 增益 / 降噪 → 多选页
          appPickEnter();
          break;
        case 3:                                  // 指示灯: 直接开关
          g_mdLed = g_mdLed ? 0 : 1;
          gaiaSetLed((uint8_t)g_mdLed);
          break;
        case 4:                                  // 持久化对端控制: 直接开关
          g_gaiaPersist = !g_gaiaPersist;
          if (g_prefsReady) g_prefs.putBool("gaiaP", g_gaiaPersist);
          break;
        default:                                 // 弹窗: 直接开关
          g_gaiaPopupOn = !g_gaiaPopupOn;
          if (g_prefsReady) g_prefs.putBool("gaiaPopup", g_gaiaPopupOn);
          Serial.printf("[应用] Moondrop Link: 弹窗 %s\n", g_gaiaPopupOn ? "开" : "关");
          break;
      }
    }
    g_bookLastAct = millis();
    if (g_screen == SCR_APP_MOONDROP) appMoonDropDraw(false);
    return;
  }
  if (g_screen == SCR_APP_PICK) {
    const int n = mdOptionCount();
    if (idx == 0)       g_pickSel = (g_pickSel + n - 1) % n;
    else if (idx == 1)  g_pickSel = (g_pickSel + 1) % n;
    else                appPickConfirm();
    g_bookLastAct = millis();
    if (g_screen == SCR_APP_PICK) appPickDraw(false);
    return;
  }
  // ===== 阅读页 (短按 UP/DN 翻页; MID = 全刷消残影 / 预览时确认跳转) =====
  if (g_screen == SCR_READ_PAGE) {
    if (g_readPreview) {
      // ★ 预览页任何操作 → 返回快速翻页页
      readJumpNumEnter();
      g_bookLastAct = millis();
      return;
    }
    if (idx == 0)       readTurnPage(-1);       // UP: 上一页
    else if (idx == 1)  readTurnPage(+1);       // DN: 下一页
    else {
      // ★ 2026-12-08 按需求: 书签"双变"防误触 ——
      //   第一次短按 MID 只把本页置为"待确认"(右侧画书签+⊕), 不写盘;
      //   再按一次才真正添加。本页已有书签时仍然一次删除。
      const uint32_t pg = rd::g_book.currentPage;
      if (bmHas(pg)) {
        bmToggle(pg);
        g_bmPendingPage = -1;
        readTopBarRefresh();
        Serial.printf("[阅读] 短按 MID → 删除第 %u 页书签\n", (unsigned)(pg + 1));
      } else if (g_bmPendingPage == (int32_t)pg) {
        bmToggle(pg);
        g_bmPendingPage = -1;
        readTopBarRefresh();
        Serial.printf("[阅读] 短按 MID → 确认添加第 %u 页书签\n", (unsigned)(pg + 1));
      } else {
        g_bmPendingPage = (int32_t)pg;
        drawReadPage(false);
        Serial.printf("[阅读] 短按 MID → 待确认书签 (第 %u 页), 再按一次添加\n",
                      (unsigned)(pg + 1));
      }
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 概览模式: UP/DN 切图标, MID 执行 =====
  if (g_screen == SCR_READ_OVERVIEW) {
    if (idx == 0)       g_readIcon = (g_readIcon + 3) % 4;
    else if (idx == 1)  g_readIcon = (g_readIcon + 1) % 4;
    else                readOverviewExec();
    g_bookLastAct = millis();
    if (g_screen == SCR_READ_OVERVIEW) readOverviewDraw(false);  // 执行后可能已切页
    return;
  }
  // ★ 2026-11-09: 书签列表短按 (UP/DN 选择, MID 跳转)
  if (g_screen == SCR_READ_BM) {
    if (idx == 0)      { g_readBmSel--; readBmEnsureSel(); readBmDraw(false); }
    else if (idx == 1) { g_readBmSel++; readBmEnsureSel(); readBmDraw(false); }
    else if (idx == 2 && g_bmN > 0) {
      const uint32_t pg = g_bmPages[g_readBmSel];
      Serial.printf("[阅读] 书签跳转 → 第 %u 页\n", (unsigned)(pg + 1));
      readJumpCommit(pg);
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 目录: UP/DN 选择, MID 跳转/快速翻页 =====
  if (g_screen == SCR_READ_TOC) {
    if (idx == 0 || idx == 1) {
      const int d = (idx == 0) ? -1 : +1;
      g_readTocSel += d;
      if (g_readTocSel < 0) g_readTocSel = readTocTotal() - 1;
      if (g_readTocSel >= readTocTotal()) g_readTocSel = 0;
      readTocDraw(false);
    } else {
      readTocConfirm();
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 跳转菜单: UP/DN 选, MID 进入 (目录 / 页码页) =====
  if (g_screen == SCR_READ_JUMP) {
    if (idx == 0 || idx == 1) {
      // ★ 2026-12-08 按需求: 区分方向 —— UP 上移、DN 下移 (原来两者都 +1)
      const int d = (idx == 0) ? -1 : +1;
      g_jumpMenuSel = (g_jumpMenuSel + d + 3) % 3;
      readJumpDraw(false);
    } else {
      readJumpMenuConfirm();
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 页码页: UP/DN 调当前位, MID 切位/按钮 =====
  if (g_screen == SCR_READ_JUMPNUM) {
    if (idx == 0)       readJumpNumAdjust(+1);   // UP = 增加
    else if (idx == 1)  readJumpNumAdjust(-1);   // DN = 减少
    else                readJumpNumConfirm();
    g_bookLastAct = millis();
    return;
  }
  // ===== 阅读设置: UP/DN 选择, MID 切换/执行 =====
  if (g_screen == SCR_READ_SET) {
    if (idx == 0)       g_readSetSel = (g_readSetSel + READ_SET_ITEMS - 1) % READ_SET_ITEMS;
    else if (idx == 1)  g_readSetSel = (g_readSetSel + 1) % READ_SET_ITEMS;
    else                readSetConfirm();
    g_bookLastAct = millis();
    if (g_screen == SCR_READ_SET) readSetDraw(false);   // 执行后可能已切页
    return;
  }
  // ===== 字体设置 (一级): UP/DN 选行, MID 进入字库/切换缩进 =====
  if (g_screen == SCR_READ_FONT) {
    if (idx == 0 || idx == 1) {
      g_readFontSel = (g_readFontSel + 1) % 2;
      readFontSetDraw(false);
    } else {
      readFontSetConfirm();
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 字库列表 (二级): UP/DN 选, MID 应用 =====
  if (g_screen == SCR_READ_FONTLIB) {
    if (idx == 0)       g_readFontLibSel = (g_readFontLibSel + 3) % 4;
    else if (idx == 1)  g_readFontLibSel = (g_readFontLibSel + 1) % 4;
    else                readFontLibConfirm();
    g_bookLastAct = millis();
    if (g_screen == SCR_READ_FONTLIB) readFontLibDraw(false);
    return;
  }

  // ===== 电子单词卡 (整块功能自己接管按键) =====
  if (g_screen == SCR_WORD) { wc::wordKeyShort(idx); return; }

  // ===== 歌词页: 短按 UP/DN 微调同步偏移 (步进 50ms, 上限 ±5000ms) =====
  if (g_screen == SCR_LYRIC) {
    if (idx == 0 || idx == 1) {
      const int16_t d = lyrDelayAdjust((idx == 0) ? +LYR_DELAY_STEP : -LYR_DELAY_STEP);
      // ★ 方向别写反: 偏移 + = 歌词**提前**(取句时间往后取), UP 是 +。
      //   屏幕上的数字与存档里的值都以 LYR_SYNC_BASELINE_MS(已内置 -1500ms) 为基准。
      Serial.printf("[歌词] 用户偏移 %+dms (UP=提前, DN=往后; 基准 %+d 已内置)\n",
                    (int)d, (int)LYR_SYNC_BASELINE_MS);
      lyricDrawDelayHint();
    } else {                                         // MID: 暂停 / 继续
      g_playing = !g_playing;
      if (g_musicOffline) {
        if (g_playing) offlinePlay(); else offlinePause();
      } else {
        ac::setPaused(!g_playing);
      }
      lyricDrawDelayHint();                          // ★ 右下角 [暂停] 指示
      Serial.printf("[歌词] %s\n", g_playing ? "继续" : "暂停");
    }
    return;
  }

  // ===== 播放设置页 =====
  if (g_screen == SCR_PLAY_SET) {
    if (idx == 0)       psetMove(-1);        // UP: 上移光标
    else if (idx == 1)  psetMove(+1);        // DN: 下移光标
    else                psetConfirm();       // MID: 切换 / 进入
    return;
  }

  // ===== 只连 BLE 的退出提示页: UP/DN 切按钮, MID 确认 =====
  if (g_screen == SCR_BT_KEEPBT) {
    if (idx == 0 || idx == 1) {
      g_keepBtSel = 1 - g_keepBtSel;
      promptBtnsRefresh(KEEPBT_NAMES, g_keepBtSel, 88);   // ★ 只刷按钮条 (局刷)
    } else {
      btKeepBtConfirm();
    }
    return;
  }

  // ===== RTC 校时弹窗: UP/DN 在三个选项间移动, MID 确认 =====
  if (g_screen == SCR_RTC_CAL) {
    g_rtcCalAskAt = millis();          // ★ 任何按键都重置 30s 超时计时
    if (idx == 0 || idx == 1) {
      // 三个选项循环: UP = 上一个 / DN = 下一个
      g_rtcCalSel = (g_rtcCalSel + ((idx == 0) ? 2 : 1)) % 3;
      promptBtns3Refresh(RTCCAL_NAMES, g_rtcCalSel, 92);   // ★ 只刷按钮条 (局刷)
    } else {
      rtcCalConfirm();
    }
    return;
  }
  // ===== 蓝牙内存不足提示页: UP/DN 切按钮, MID 确认 =====
  if (g_screen == SCR_BT_LOWMEM) {
    if (idx == 0 || idx == 1) {
      g_lowMemSel = 1 - g_lowMemSel;
      promptBtnsRefresh(LOWMEM_NAMES, g_lowMemSel, 90);   // ★ 只刷按钮条 (局刷)
    } else {
      btLowMemConfirm();
    }
    return;
  }

  // ===== 开 Wi-Fi 内存不足确认页 =====
  if (g_screen == SCR_WIFI_MEM) {
    if (idx == 0 || idx == 1) {
      g_wifiMemSel = 1 - g_wifiMemSel;
      promptBtnsRefresh(WIFIMEM_NAMES, g_wifiMemSel, 90);
    } else {
      wifiMemConfirm();
    }
    return;
  }

  // ===== 蓝牙引导提示页 =====
  if (g_screen == SCR_BT_PROMPT) {
    if (idx == 0 || idx == 1) {              // UP / DN: 切换两个按钮
      g_promptSel = 1 - g_promptSel;
      promptBtnsRefresh(PROMPT_BT_NAMES, g_promptSel, 90);   // ★ 只刷按钮条 (局刷)
    } else {                                 // MID: 确认
      btPromptConfirm();
    }
    return;
  }

  // ===== 回连设备管理页 (MID 点击删除该设备) =====
  if (g_screen == SCR_BT_PEERS) {
    if (idx == 0)       peerPageMove(-1);    // UP: 上一台
    else if (idx == 1)  peerPageMove(+1);    // DN: 下一台
    else                peerPageDelete();    // MID: 删除 (不再回连)
    return;
  }

  // ===== 休眠设置页 =====
  if (g_screen == SCR_SLEEP_SET) {
    if (idx == 0 || idx == 1) {
      g_sleepSetSel = (idx == 0) ? ((g_sleepSetSel + 5) % 6) : ((g_sleepSetSel + 1) % 6);
      sleepSetDraw();
    } else {
      sleepSetConfirm();
    }
    return;
  }

  // ===== 蓝牙设备页 =====
  if (g_screen == SCR_BT) {
    if (idx == 0)       btPageMove(-1);      // UP: 上一个设备
    else if (idx == 1)  btPageMove(+1);      // DN: 下一个设备
    else                btPageConnect();     // MID: 连接选中设备
    return;
  }

  // ===== 图库列表页 (UP/DN 选图, MID 打开) =====
  if (g_screen == SCR_GAL_LIST) {
    if (idx == 0)       galListSetSel(g_galSel - 1, true);   // UP: 上一张
    else if (idx == 1)  galListSetSel(g_galSel + 1, true);   // DN: 下一张
    else                galViewEnter(g_galSel);              // MID: 打开
    return;
  }

  // ===== 图片查看页: UP/DN 旋转 90°, MID 重新刷新 =====
  if (g_screen == SCR_GAL_VIEW) {
    if (idx == 0)       galRotate(+1);        // UP: 顺时针 90°
    else if (idx == 1)  galRotate(-1);        // DN: 逆时针 90°
    else                galViewDraw();        // MID: 重新刷新 (重解码 + 重刷)
    return;
  }

  // ===== 图库设置页 =====
  if (g_screen == SCR_GAL_SET) {
    if (idx == 0)       galSetMove(-1);
    else if (idx == 1)  galSetMove(+1);
    else                galSetConfirm();
    return;
  }

  // ===== 音乐播放页 =====
  if (g_screen == SCR_MUSIC_PLAY) {
    if (idx == 0)       musicPlayStep(-1);          // UP: 上一曲
    else if (idx == 1)  musicPlayStep(+1);          // DN: 下一曲
    else {                                          // MID: 暂停 / 继续
      // ★ 2026-12-08 按需求: 高规格 (>96kHz 或 >24bit) 曲目打开后默认暂停,
      //   本次 MID 直接开始播放, 而不是"先切一次暂停状态"。
      if (!g_musicOffline && ac::needManualStart()) {
        ac::setPaused(false);
        g_playing = true;
        refreshControls();
        Serial.println("[音乐] 手动开始播放 (高规格曲目)");
      } else {
        g_playing = !g_playing;
        if (g_musicOffline) {
          if (g_playing) offlinePlay(); else offlinePause();
        } else {
          ac::setPaused(!g_playing);                  // ★ 真正暂停 / 恢复推流
        }
        refreshControls();                            // 只刷控制键, 不碰封面
        Serial.printf("[音乐] %s%s\n", g_playing ? "继续" : "暂停",
                      g_musicOffline ? " (离线模拟)" : "");
      }
    }
    touchSetStrict(false);   // ★ 全刷后这一下已消费 → 恢复灵敏档
    return;
  }

  // ===== 音乐选歌页 =====
  if (g_screen == SCR_MUSIC_LIST) {
    if (idx == 0)       musicListSetSel(g_trkSel - 1, true);
    else if (idx == 1)  musicListSetSel(g_trkSel + 1, true);
    else                musicPlayOpen(g_trkSel, true);   // MID: 打开选中曲目 (内部起播)
    return;
  }

  // ===== 音量调节页 =====
  if (g_screen == SCR_VOLUME) {
    if (idx == 0)       volAdjust(+1);
    else if (idx == 1)  volAdjust(-1);
    else                volExit();
    return;
  }

  // ===== 快捷设置页 =====
  if (g_screen == SCR_SETTINGS) {
    if (idx == 0)       ctrlSetFocus(g_ctrlFocus - 1);
    else if (idx == 1)  ctrlSetFocus(g_ctrlFocus + 1);
    else                ctrlToggle();
    return;
  }

  // ===== 每小时天气页: UP/DN 整页翻 (5 行, 局刷), MID 刷新 =====
  if (g_screen == SCR_WX_HOUR) {
    if (idx == 0) {
      if (g_wxHourScroll > 0) {
        g_wxHourScroll -= WXH_ROWS;
        if (g_wxHourScroll < 0) g_wxHourScroll = 0;
        wxHourDraw(true);
      }
    } else if (idx == 1) {
      if (g_wxHourScroll < wxHourMaxScroll()) {
        g_wxHourScroll += WXH_ROWS;
        if (g_wxHourScroll > wxHourMaxScroll()) g_wxHourScroll = wxHourMaxScroll();
        wxHourDraw(true);
      }
    } else {
      if ((uint32_t)(millis() - g_wxHourAt) >= WX_MIN_INTERVAL_MS) wxHourRefresh();
      else Serial.println("[天气] 每小时天气刷新过于频繁 → 忽略");
    }
    g_bookLastAct = millis();
    return;
  }

  // ===== 天气页: UP/DN 切源, MID → 每小时天气 (和风) / 刷新 (心知) =====
  if (g_screen == SCR_WEATHER) {
    if (idx == 0 || idx == 1) {
      // 两家都启用时切换显示哪个提供商的数据
      if (g_wx.qqOn && g_wx.sxOn) {
        const bool showQq = (strcmp(g_wxData.prov, "qq") == 0);
        const bool ok = showQq ? wxFetchSx(g_wxData) : wxFetchQq(g_wxData);
        if (ok) {
          // ★ 2026-11-18: 切换成功立刻落 NVS + 缓存 —— 否则重启后又会回到
          wxFormatUpdateAt(g_wxData);
          wxPersistCurrentProv();
        } else {
          Serial.printf("[天气] 切%s失败\n", showQq ? "心知" : "和风");
        }
        wxPageDraw();
      }
    } else {
      // ★ 2026-11-17: 和风 → 每小时天气列表页; 心知 → 保留原来的手动刷新
      if (g_wxData.prov[0] && strcmp(g_wxData.prov, "qq") == 0) {
        wxHourEnter();
      } else if ((uint32_t)(millis() - g_wxLastAt) >= WX_MIN_INTERVAL_MS) {
        wxFetch(true);
        wxPageDraw();
      } else {
        Serial.println("[天气] 距上次刷新不足 3 分钟 → 忽略");
      }
    }
    g_bookLastAct = millis();
    return;
  }

  // ===== 主界面 =====
  switch (idx) {
    case 0:
      setFocus((g_focus + ITEM_COUNT - 1) % ITEM_COUNT);
      break;
    case 1:
      setFocus((g_focus + 1) % ITEM_COUNT);
      break;
    default:
      // MID: 光标停在「音乐」上 → 先确认蓝牙音频设备是否已连接; 否则整屏重绘 (消残影)
      if (g_focus == BOOK_ITEM_IDX) {
        // ★ MID: 光标停在「图书馆」上 → 进入我的书库 (内部会先扫 /Novels)
        bookListEnter();
      } else if (g_focus == MUSIC_ITEM_IDX) {
        // ★★ 2026-10-22 按需求: 未连接音频设备时先弹提示页 ★★
        //   「去连接音频设备」→ 开经典蓝牙(关 BLE)进配对页;
        //   「脱机模式访问」  → 离线音乐 (不解码/不出声, 只看歌词/浏览 + 翻页器)
        //   判据仍是"经典音频链路真的连上", 不是蓝牙开关状态。
        const bool audioReady = btGuiReady() && g_clsConn;
        if (!audioReady) {
          Serial.println("[BT引导] 未连接蓝牙音频设备 → 弹出提示页 (去连接 / 脱机模式)");
          g_promptSel = 0;                    // 默认停在「去连接音频设备」
          g_screen    = SCR_BT_PROMPT;
          btPromptDraw();
        } else {
          g_musicOffline = false;
          Serial.println("[音乐] 音频已连接 → 进入选歌页");
          musicListEnter();
        }
      } else if (g_focus == WORD_ITEM_IDX) {
        // ★ MID: 光标停在「单词」上 → 进入电子单词卡
        g_screen = SCR_WORD;
        wc::wordAppEnter();
      } else if (g_focus == GALLERY_ITEM_IDX) {
        // ★ MID: 光标停在「图库」上 → 进入图库列表 (内部会先扫描 /Picture)
        galListEnter();
      } else if (g_focus == 4) {
        // ★ MID: 光标停在「应用」上 → 进入应用网格
        appPageEnter();
      } else if (g_focus == 0) {
        // ★ 2026-11-16 按需求: 综合组件单击 = **只刷新天气** (不跳页)
        if ((uint32_t)(millis() - g_wxLastAt) >= WX_MIN_INTERVAL_MS) {
          wxFetch(true);
          refreshMainWeather();
        } else {
          Serial.println("[天气] 距上次刷新不足 3 分钟 → 忽略");
        }
      } else if (g_focus == 3) {
        // ★ 2026-11-16: 「天气」图标项 → 天气页
        wxPageEnter();
      } else {
        drawFull();
      }
      break;
  }
}

void onLongPress(int idx) {
  // ★★ 2026-10-28 (AutoBLEMode): 休眠确认页显示中 → 长按同样只用来"取消休眠"
  if (sleepAskCancelByInput()) return;
  Serial.printf("[按键] 长按 %s (页 %d)\n",
                idx == 0 ? "UP" : idx == 1 ? "DN" : "MID", (int)g_screen);
  // ★ 2026-11-17: 每小时天气页长按 MID → 回天气页; 长按 UP/DN → 翻 5 行
  if (g_screen == SCR_WX_HOUR) {
    if (idx == 2) {
      wxHourExit();
    } else {
      int s = g_wxHourScroll + ((idx == 0) ? -WXH_ROWS : WXH_ROWS);
      if (s < 0) s = 0;
      if (s > wxHourMaxScroll()) s = wxHourMaxScroll();
      if (s != g_wxHourScroll) { g_wxHourScroll = s; wxHourDraw(true); }
    }
    g_bookLastAct = millis();
    return;
  }

  // ★ 2026-11-15: 天气页长按 MID 返回主界面
  if (g_screen == SCR_WEATHER) {
    if (idx == 2) wxPageExit();
    g_bookLastAct = millis();
    return;
  }

  // ★ 2026-11-04: Lua 运行页 —— 长按 MID 请求退出
  //   (脚本里 lua_sethook 每 2 万条指令检查一次, 死循环也能被打断)
  if (g_screen == SCR_LUA_RUN) {
    if (idx == 2) {
      Serial.println("[Lua] 用户长按 MID → 请求退出脚本");
      luaStopScript();
    }
    g_bookLastAct = millis();
    return;
  }

  // ★ 曲库扫描中: 忽略长按
  if (g_musicScanState == 1) { Serial.println("[音乐] 扫描中, 忽略长按"); return; }

  // ★ 弹窗显示中长按 MID → 直接进入 Moondrop Link 页面 (按需求)
  if (g_popupActive) {
    // ★ 2026-11-15 按需求: 弹窗激活时长按 MID **只关闭弹窗** ——
    //   连接失败/关 WiFi 这类弹窗不该把用户带进 Moondrop Link。
    //   只有"MOONDROP 通知弹窗(kind==0) + 对端确实是 MOONDROP 设备"才允许进入。
    const bool mdPopup = (g_popupKind == 0);
    popupHide();
    if (idx == 2 && mdPopup && peerIsMoondrop()) { appMoonDropEnter(); return; }
    return;
  }

  // ★ 升级等待页: 忽略所有按键
  if (g_screen == SCR_BT_WAIT) return;

  // ★ 阅读索引构建中: 忽略所有按键 (构建任务正在写索引, 不能切页/退出)
  if (g_readState == 1) { Serial.println("[阅读] 索引构建中, 忽略按键"); return; }

  // ★ 同短按: 有按键就暂停歌词刷新 3s, 免得局刷把按键响应挤掉。
  g_uiMuteUntil = millis() + 3000;

  // ★ 书库: 屏幕已断电 → 先唤醒并全刷当前页 (长按只唤醒, 不执行动作)
  if (bookCtxActive() && g_bookEpdOff) { bookWakeScreen(idx, true); return; }

  // ===== 我的书库 =====
  if (g_screen == SCR_BOOK_LIST) {
    if (g_bookError) { bookListExit(); return; }   // 错误页: 长按 MID 退回主界面
    if (bk::g_bookN <= 0) return;
    if (idx == 2) {
      bookSetEnter();                              // 长按 MID: 书库设置
    } else {
      const int per = bookPerPage();               // 长按 UP/DN: 上翻/下翻一页
      bookListSetSel(g_bookSel + ((idx == 0) ? -per : per), true);
    }
    g_bookLastAct = millis();
    return;
  }
  if (g_screen == SCR_BOOK_SET) {
    if (idx == 2) bookSetExit();                   // 长按 MID: 返回书库
    g_bookLastAct = millis();
    return;
  }
  if (g_screen == SCR_BOOK_DEL) {
    if (idx == 2) {                                // 长按 MID: 取消, 回设置页
      g_screen = SCR_BOOK_SET;
      g_bookLastAct = millis();
      bookSetDraw(true);
    }
    return;
  }
  // ★ 2026-11-03: 重置确认页 —— 长按 MID 取消, 回到来源页
  if (g_screen == SCR_BOOK_RESET) {
    if (idx == 2) bookResetCancel();
    g_bookLastAct = millis();
    return;
  }
  // ===== Lua 脚本列表: 长按 MID 返回应用网格 =====
  if (g_screen == SCR_LUA_LIST) {
    if (idx == 2) { g_screen = SCR_APP; appDrawGrid(true); }
    g_bookLastAct = millis();
    return;
  }
  // ===== 应用页: 长按 MID 返回上一级 =====
  if (g_screen == SCR_APP) {
    if (idx == 2) { gaiaSppStop(); g_screen = SCR_MAIN; drawFull(); }
    return;
  }
  // ===== 固件更新页: 长按 MID 退出 (更新进行中会被忽略) =====
  if (g_screen == SCR_OTA) {
    otaKeyLong(idx);
    g_bookLastAct = millis();
    return;
  }
  if (g_screen == SCR_APP_MOONDROP) {
    if (idx == 0) {
      // ★ 长按 UP → 快捷设置页 (图四)
      g_screen = SCR_SETTINGS;
      drawFull();
      Serial.println("[应用] Moondrop Link: 长按 UP → 快捷设置页");
    } else if (idx == 2) {
      appLeaveMoonDrop();
    }
    return;
  }
  if (g_screen == SCR_APP_PICK) {
    if (idx == 2) { g_screen = SCR_APP_MOONDROP; appMoonDropDraw(true); }
    return;
  }
  // ===== 阅读页: 长按 UP/DN 上一章/下一章, 长按 MID 进概览 (预览时取消返回) =====
  if (g_screen == SCR_READ_PAGE) {
    if (g_readPreview) {
      readJumpNumEnter();                        // 任何长按也返回快速翻页页
      g_bookLastAct = millis();
      return;
    }
    if (idx == 0)       readQuickJumpMark(-1);
    else if (idx == 1)  readQuickJumpMark(+1);
    else {
      g_readIcon = 0;
      g_screen = SCR_READ_OVERVIEW;
      readOverviewDraw(true);
      Serial.println("[阅读] 长按 MID → 概览模式");
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 概览模式: 长按 UP/DN → 快捷设置页, 长按 MID 返回阅读页 =====
  if (g_screen == SCR_READ_OVERVIEW) {
    if (idx == 0 || idx == 1) {
      // ★ 2026-11-03 按需求: 缩略页长按 UP/DN 进入快捷设置页
      //   (Wi-Fi / 蓝牙 / 低功耗蓝牙, 与主页长按 MID 同一页)。
      //   ctrlEnter() 会把来源记进 g_ctrlBack, Exit 时原样返回概览页。
      Serial.println("[阅读] 概览页: 长按 UP/DN → 快捷设置页");
      ctrlEnter();
      return;
    }
    if (idx == 2) {
      g_screen = SCR_READ_PAGE;
      drawReadPage(true);
      Serial.println("[阅读] 退出概览 → 阅读页");
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 目录: 长按 UP/DN 快速翻页 (±5 项), 长按 MID 返回概览 =====
  if (g_screen == SCR_READ_TOC) {
    if (idx == 0 || idx == 1) {
      const int total = readTocTotal();
      g_readTocSel += (idx == 0) ? -5 : +5;
      if (g_readTocSel < 0) g_readTocSel = 0;
      if (g_readTocSel >= total) g_readTocSel = total - 1;
      readTocDraw(false);                 // 局刷 (与其它菜单页一致)
    } else if (idx == 2) {
      // ★ 2026-11-09 按需求: 长按 MID = 返回上一页 (跳转页/缩略页)
      Serial.println("[阅读] 目录长按 MID → 返回跳转页");
      readJumpEnter();
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 书签列表: 长按 UP/DN ±5, 长按 MID 返回 =====
  if (g_screen == SCR_READ_BM) {
    if (idx == 0 || idx == 1) {
      g_readBmSel += (idx == 0) ? -5 : +5;
      readBmEnsureSel();
      readBmDraw(false);
    } else if (idx == 2) {
      Serial.println("[阅读] 书签页长按 MID → 返回跳转页");
      readJumpEnter();
    }
    g_bookLastAct = millis();
    return;
  }
  // ===== 跳转菜单: 长按 MID 返回概览 =====
  if (g_screen == SCR_READ_JUMP) {
    if (idx == 2) { g_screen = SCR_READ_OVERVIEW; readOverviewDraw(true); }
    g_bookLastAct = millis();
    return;
  }
  // ===== 页码页: 长按 MID 返回跳转菜单 =====
  if (g_screen == SCR_READ_JUMPNUM) {
    if (idx == 2) { readJumpEnter(); }
    g_bookLastAct = millis();
    return;
  }
  // ===== 阅读设置: 长按 MID 返回概览 =====
  if (g_screen == SCR_READ_SET) {
    if (idx == 2) { g_screen = SCR_READ_OVERVIEW; readOverviewDraw(true); }
    g_bookLastAct = millis();
    return;
  }
  // ===== 字体设置: 长按 MID 返回概览 =====
  if (g_screen == SCR_READ_FONT) {
    if (idx == 2) { g_screen = SCR_READ_OVERVIEW; readOverviewDraw(true); }
    g_bookLastAct = millis();
    return;
  }
  // ===== 字库列表: 长按 MID 返回字体设置 =====
  if (g_screen == SCR_READ_FONTLIB) {
    if (idx == 2) { g_screen = SCR_READ_FONT; readFontSetDraw(true); }
    g_bookLastAct = millis();
    return;
  }

  // ===== 电子单词卡 (整块功能自己接管按键) =====
  if (g_screen == SCR_WORD) { wc::wordKeyLong(idx); return; }

  // ===== 歌词页: **长按 UP/DN 切歌**, 长按 MID 退出 =====
  //   (短按留给"微调同步延迟", 所以切歌挪到长按)
  if (g_screen == SCR_LYRIC) {
    if (idx == 0)       musicPlayStep(-1);           // 长按 UP: 上一曲
    else if (idx == 1)  musicPlayStep(+1);           // 长按 DN: 下一曲
    else                lyricPageExit();             // 长按 MID: 退出歌词页
    return;
  }

  // ===== 播放设置页: 长按 MID 返回播放页 =====
  if (g_screen == SCR_PLAY_SET) {
    if (idx == 2) psetExit();
    return;
  }

  // ===== 图库列表页: 长按 UP/DN 翻页, 长按 MID 进设置 =====
  if (g_screen == SCR_GAL_LIST) {
    if (idx == 0)            galListSetSel(g_galSel - GAL_ROWS, true);
    else if (idx == 1)       galListSetSel(g_galSel + GAL_ROWS, true);
    else if (g_galCount > 0) galSetEnter();   // MID: 进设置页
    else                     galListExit();   // ★ 空图库没有可设的项 → 直接回主界面
    return;
  }

  // ===== 图片查看页: 长按 MID 返回图库列表 =====
  if (g_screen == SCR_GAL_VIEW) {
    if (idx == 2) galViewExit();
    return;
  }

  // ===== 图库设置页: 长按 MID 返回列表 =====
  if (g_screen == SCR_GAL_SET) {
    if (idx == 2) galSetExit();
    return;
  }

  // ===== 音乐播放页 =====
  if (g_screen == SCR_MUSIC_PLAY) {
    if (idx == 2) musicPlayExit();      // 长按 MID → 返回选歌页
    else          psetEnter();          // ★ 长按 UP / DN → 播放设置页
    touchSetStrict(false);              // ★ 离开播放页 / 换页 → 恢复灵敏档
    return;
  }

  // ===== 音乐选歌页 =====
  if (g_screen == SCR_MUSIC_LIST) {
    if (idx == 0)       musicListSetSel(g_trkSel - MUSIC_LIST_ROWS, true);  // 长按 UP: 上翻页
    else if (idx == 1)  musicListSetSel(g_trkSel + MUSIC_LIST_ROWS, true);  // 长按 DN: 下翻页
    else                musicListExit();                                    // 长按 MID: 回主界面
    return;
  }

  // ===== 音量调节页 =====
  //   ★ 长按先立刻 ±1; 之后的连发由**触摸生产者**每 VOL_REPEAT_MS 记一次计数,
  //     由消费者执行 volAdjust() —— 这里不再启动任何定时器。
  if (g_screen == SCR_VOLUME) {
    if (idx == 0)      volAdjust(+1);
    else if (idx == 1) volAdjust(-1);
    else               volExit();          // MID 长按: 返回
    return;
  }

  // ===== 只连 BLE 的退出提示页: 长按 MID 等同「保留经典蓝牙」=====
  if (g_screen == SCR_BT_KEEPBT) {
    if (idx == 2) { g_keepBtSel = 1; btKeepBtConfirm(); }
    return;
  }

  // ===== RTC 校时弹窗: 长按 MID = 等同「稍后提醒我」=====
  if (g_screen == SCR_RTC_CAL) {
    if (idx == 2) { g_rtcCalSel = 1; rtcCalConfirm(); }
    return;
  }
  // ===== 蓝牙内存不足提示页: 长按 MID 等同「保留 Wi-Fi 并返回」=====
  if (g_screen == SCR_BT_LOWMEM) {
    if (idx == 2) { g_lowMemSel = 1; btLowMemConfirm(); }
    return;
  }

  // ===== 开 Wi-Fi 内存不足确认页: 长按 MID 等同「取消」=====
  if (g_screen == SCR_WIFI_MEM) {
    if (idx == 2) { g_wifiMemSel = 1; wifiMemConfirm(); }
    return;
  }

  // ===== 回连设备管理页: 长按 MID 退出 (回到蓝牙设备页) =====
  if (g_screen == SCR_BT_PEERS) {
    if (idx == 2) peerPageExit();
    return;
  }

  // ===== 休眠设置页: 长按 MID 返回设置页 =====
  if (g_screen == SCR_SLEEP_SET) {
    if (idx == 2) { g_screen = SCR_SETTINGS; drawCtrlFull(); }
    return;
  }

  // ===== 蓝牙设备页 =====
  // ===== 蓝牙引导提示页: 长按 MID = 直接退回主界面 (不选任何一项) =====
  if (g_screen == SCR_BT_PROMPT) {
    if (idx == 2) {
      Serial.println("[BT引导] 长按 MID → 返回主界面");
      g_screen = SCR_MAIN;
      drawFull();
    }
    return;
  }

  if (g_screen == SCR_BT) {
    if (idx == 2) btPageExit();            // 长按 MID: 退回设置页/选歌页
    return;
  }

  // ===== 快捷设置页 =====
  // ★ 2026-11-05: 空中传输页 —— 长按 MID 退出 (停 Web, 回设置页)
  if (g_screen == SCR_AIR) {
    if (idx == 2) airExit();
    g_bookLastAct = millis();
    return;
  }
  if (g_screen == SCR_SETTINGS) {
    if (idx == 0)       ctrlSetFocus(ctrlJumpRow(-1));
    else if (idx == 1)  ctrlSetFocus(ctrlJumpRow(+1));
    else {
      // 长按 MID: 光标停在 BT BR/EDR 上、且它已开启 → 进蓝牙设备页 (双模扫描)
      if (g_ctrlFocus == CI_BT && CTRL[CI_BT].enabled) {
        btPageEnter(false);
      }
      // ★ 长按 MID: 光标停在 BLE 上、且它已开启 → 进**纯 BLE** 连接页
      //   需求 (2026-10-20): BT / BLE 各有一个连接入口, 两个页面都能扫到 BLE 设备:
      //     · BT 页  → 双模扫描 (经典 + BLE)
      //     · BLE 页 → 强制只列 BLE (控制器若已是双模, 这里只做列表过滤)
      else if (g_ctrlFocus == CI_BLE && CTRL[CI_BLE].enabled) {
        Serial.println("[BT页] 长按 BLE → 进入纯 BLE 连接页");
        btPageEnter(true);
      }
      // ★ 2026-11-05: 光标停在 Reload 上 → 进入"空中传输"(浏览器传文件)
      else if (g_ctrlFocus == CI_RELOAD) {
        Serial.println("[空中传输] 设置页长按 Reload → 进入空中传输页");
        airEnter();
      }
      // ★ 光标停在 LP Mode 上 → 打开休眠设置页 (2026-10-21)
      else if (g_ctrlFocus == CI_LP) {
        Serial.println("[休眠设置] 设置页长按 LP Mode → 打开休眠设置");
        sleepSetEnter();
      }
      // ★ 光标停在 WiFi 上 → 进入配网模式 (AP + 强制门户)
      //   注意: 必须是**设置页**里的 WiFi 开关, 不能拿主界面的 g_focus 判断 ——
      //   主界面的 MID 长按一律先进设置页 (见下方主界面分支), 由用户再把光标
      //   移到 WiFi 上长按, 这样"进设置页"和"进配网"是两个明确分开的动作。
      //   WiFi 开关没开时顺手打开: 配网本来就要用 WiFi, 少让用户点一次。
      else if (g_ctrlFocus == CI_WIFI) {
        if (!CTRL[CI_WIFI].enabled) {
          CTRL[CI_WIFI].enabled = true;
          g_wifiOn = true;
          prefsSaveWifi();                // ★ 持久化: 配网后重启仍要保持 WiFi 开着
          ctrlSetFocus(CI_WIFI, false);   // 刷新设置页, 让开关显示为"已开启"
        }
        Serial.println("[配网] 设置页长按 WiFi → 进入配网模式");
        // ★ 2026-11-06: 内存不足时弹「关闭蓝牙并继续」的确认页,
        //   而不是静默留在设置页 (用户之前只看到串口一行"配网未启动")。
        if (!wifiEnsureMemory() && btGuiReady()) {
          Serial.printf("[配网] 内部堆不足 (%u) → 弹窗询问是否关闭蓝牙\n",
                        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
          g_wifiMemSel  = 0;
          g_wifiMemToAp = true;
          g_screen      = SCR_WIFI_MEM;
          wifiMemDraw();
          return;
        }
        apStart();
        if (g_apActive) {
          g_screen = SCR_AP_SETUP;
          apSetupDraw();
        } else {
          drawCtrlFull();               // 启动失败: 留在设置页 (串口有原因)
        }
      }
    }
    return;
  }

  // ★ 配网页: 长按 MID 重启退出; 这里没有别的长按动作
  if (g_screen == SCR_AP_SETUP) {
    if (idx == 2) {
      Serial.println("[配网] 长按 MID → 保存并重启");
      apStop();
      delay(200);
      ESP.restart();
    }
    return;
  }

  // ===== 主界面 =====
  //   长按 MID 一律先进快捷设置页; 配网要从设置页的 WiFi 开关进 (见上)。
  if (idx == 0)       setFocus(jumpRow(-1));
  else if (idx == 1)  setFocus(jumpRow(+1));
  else                ctrlEnter();
}

// ============================================================
// ★ 翻页器 (BLE 摇杆遥控器) 按键分发 —— 2026-10-20 新增
// ------------------------------------------------------------
// BtCore 的 raw 通道识别出 上/下/中 后, 经 ptKeyTick() 的 1s 判定入队:
//     1s 内同一键两次 → 长按事件
//     1s 内只有一次   → 短按事件
// 这里在主循环把它等价成本机的 UP/DN/MID 按键动作。
// LE/RI 只在 BtCore 里置/复位标志位 (g_ptLeDown / g_ptRiDown), 暂不产生动作。
// ============================================================
static void ptRemoteTick() {
  // ★ 拍照键 (翻页器上的"休眠键")
  //   ★★ 2026-10-28 (AutoBLEMode): 不再立刻休眠, 先显示"休眠确认页",
  //      60s 内无任何输入 (本机触摸/按键 或 翻页器按键) 才正式休眠;
  //      期间任意输入 → 回到休眠前的页面 (见 sleepAskCancelByInput)。
  if (g_ptShotPending) {
    g_ptShotPending = false;
    if (sleepAskShow("翻页器拍照键")) return;      // 已显示确认页 (或已在等待→取消它)
    Serial.println("[翻页器] 拍照键 → 立刻休眠");   // 旧逻辑 (AutoBLEMode=false 或该页不支持)
    enterSleepClock();
    return;
  }

  uint8_t k   = 0;
  bool    lng = false;
  int guard = 0;
  while (ptPop(k, lng) && guard++ < 8) {
    const int idx = (k == PT_UP) ? 0 : (k == PT_DN) ? 1 : (k == PT_MI) ? 2 : -1;
    if (idx < 0) continue;
    Serial.printf("[翻页器] %s %s\n", lng ? "长按" : "短按",
                  idx == 0 ? "UP" : idx == 1 ? "DN" : "MID");
    if (lng) onLongPress(idx);
    else     onShortPress(idx);
  }
}

// ---- 校准 ----
void calibrateTouch() {
  const int SAMPLES = 100;
  uint32_t sum[3] = { 0, 0, 0 };

  Serial.println("[触摸] 校准中, 请勿触摸…");
  for (int i = 0; i < SAMPLES; i++) {
    sum[0] += touchRead(TOUCH_UP);
    sum[1] += touchRead(TOUCH_DN);
    sum[2] += touchRead(TOUCH_MI);
    delay(2);
  }
  for (int i = 0; i < 3; i++) {
    uint16_t avg = sum[i] / SAMPLES;
    ch[i].baseline = avg;
    ch[i].filtered = (float)avg;
    const float pd = g_touchStrict ? TOUCH_PRESS_DELTA_STRICT : TOUCH_PRESS_DELTA_NORMAL;
    const float rd = g_touchStrict ? TOUCH_RELEASE_DELTA_STRICT : TOUCH_RELEASE_DELTA_NORMAL;
    ch[i].press_threshold   = (float)avg - pd;
    ch[i].release_threshold = (float)avg - rd;
    Serial.printf("[触摸] ch%d baseline=%d (按下阈值 %.1f / 松开阈值 %.1f)\n",
                  i, avg, (double)ch[i].press_threshold, (double)ch[i].release_threshold);
  }
}

// ============================================================
// ★ 触摸基准持久化 —— 不必每次开机都校准
// ------------------------------------------------------------
//   现在: 校准一次 → 写 NVS → 之后开机直接读数, 跳过校准。
//   ★ 想重新校准: **运行中按一下 BOOT 键** → 置标志, 下次开机重测并写回。
// ============================================================
#define BOOT_KEY_PIN   0                    // ESP32 板载 BOOT 键 (GPIO0)
#define TCAL_KEY_OK    "tcal_ok"
#define TCAL_KEY_FORCE "tcal_force"

static void touchCalApply(const uint16_t avg[3]) {
  for (int i = 0; i < 3; i++) {
    ch[i].baseline = avg[i];
    ch[i].filtered = (float)avg[i];
    const float pd = g_touchStrict ? TOUCH_PRESS_DELTA_STRICT : TOUCH_PRESS_DELTA_NORMAL;
    const float rd = g_touchStrict ? TOUCH_RELEASE_DELTA_STRICT : TOUCH_RELEASE_DELTA_NORMAL;
    ch[i].press_threshold   = (float)avg[i] - pd;
    ch[i].release_threshold = (float)avg[i] - rd;
  }
}

void touchCalibInit() {
  prefsBegin();                                  // 幂等; 确保 NVS 就绪 (可能在 setup 里先被调)

  const bool force = g_prefsReady && g_prefs.getBool(TCAL_KEY_FORCE, false);
  const bool saved = g_prefsReady && g_prefs.getBool(TCAL_KEY_OK,    false);

  if (saved && !force) {
    uint16_t avg[3];
    avg[0] = g_prefs.getUShort("tcal0", 0);
    avg[1] = g_prefs.getUShort("tcal1", 0);
    avg[2] = g_prefs.getUShort("tcal2", 0);
    if (avg[0] && avg[1] && avg[2]) {
      touchCalApply(avg);
      Serial.printf("[触摸] 用已保存基准 (ch0=%u ch1=%u ch2=%u), 跳过校准\n",
                    avg[0], avg[1], avg[2]);
      return;
    }
  }

  Serial.println(force ? "[触摸] 收到重新校准请求 (上次开机后按过 BOOT) → 重新校准"
                       : "[触摸] 首次使用 → 校准并写入 NVS");
  calibrateTouch();

  if (g_prefsReady) {
    g_prefs.putUShort("tcal0", ch[0].baseline);
    g_prefs.putUShort("tcal1", ch[1].baseline);
    g_prefs.putUShort("tcal2", ch[2].baseline);
    g_prefs.putBool(TCAL_KEY_OK, true);
    g_prefs.putBool(TCAL_KEY_FORCE, false);      // 清掉请求
    Serial.println("[触摸] 基准已写入 NVS");
  }
}

// loop 轮询: 运行中按下 BOOT
//   · 触摸正常: 置"下次开机重新校准"标志
//   · 触摸已停用 (FPC 空载): 全机把 BOOT 当按键用 ——
//       短按 1 次 → 短按 UP
//       短按 2 次 (间隙 ≤500ms) → 短按 DN
//       短按 3 次 → 长按 UP
//       短按 4 次 → 长按 DN
//       按住 1~3s 后松开 → 短按 MID
//       按住 ≥3s 不松 → 长按 MID
void onShortPress(int idx);
void onLongPress(int idx);

static void bootKeyTick() {
  static bool last = false;
  static unsigned long pressAt = 0;
  static int clickCount = 0;
  static unsigned long clickDeadline = 0;
  static bool longMidFired = false;

  const bool now = (digitalRead(BOOT_KEY_PIN) == LOW);
  const unsigned long ms = millis();
  const bool asKey = g_touchDisabled;

  if (now && !last) {                       // 按下
    pressAt = ms;
    longMidFired = false;
    if (!asKey) {                           // 触摸正常: BOOT 只用于下次开机重校准
      Serial.println("[触摸] 检测到 BOOT 按下 → 下次开机重新校准触摸基准");
      if (g_prefsReady) g_prefs.putBool(TCAL_KEY_FORCE, true);
    }
  }

  // 按住 ≥3s 不松 → 长按 MID (立即触发, 松开不再补发)
  if (now && asKey && !longMidFired && (ms - pressAt >= 3000)) {
    longMidFired = true;
    clickCount = 0;
    clickDeadline = 0;
    Serial.println("[触摸] BOOT 按住 3s → 长按 MID");
    onLongPress(2);
  }

  if (!now && last) {                       // 松开
    const unsigned long held = ms - pressAt;
    if (asKey && !longMidFired) {
      if (held >= 1000) {
        // 按住 1~3s → 短按 MID
        clickCount = 0;
        clickDeadline = 0;
        Serial.println("[触摸] BOOT 按住 1~3s → 短按 MID");
        onShortPress(2);
      } else {
        // 短按: 累加连击次数 (相邻两次间隙 ≤500ms 才算连击)
        clickCount++;
        clickDeadline = ms + 500;
        if (clickCount >= 4) clickDeadline = ms;      // 满 4 次立即分派
      }
    }
  }

  // 连击分派 (500ms 窗口)
  if (asKey && clickCount > 0 && clickDeadline && (int32_t)(ms - clickDeadline) >= 0) {
    const int n = clickCount;
    clickCount = 0;
    clickDeadline = 0;
    if (n == 1)      { Serial.println("[触摸] BOOT 1 连 → 短按 UP"); onShortPress(0); }
    else if (n == 2) { Serial.println("[触摸] BOOT 2 连 → 短按 DN"); onShortPress(1); }
    else if (n == 3) { Serial.println("[触摸] BOOT 3 连 → 长按 UP"); onLongPress(0); }
    else             { Serial.println("[触摸] BOOT 4 连 → 长按 DN"); onLongPress(1); }
  }

  last = now;
}

// ============================================================
// ★★ 触摸生产者 → GUI 消费者 (跨核聚合计数) ★★
// ------------------------------------------------------------
//   生产者: 独立任务, 钉在 **Core0**, 每 SAMPLE_PERIOD_MS 采样一次, 只做
//           "采样 + 状态机 + 记账", **绝不碰 display**。屏幕刷新把 LoopTask
//           阻塞多久都不影响它 —— 按键一个都不会丢。
//   消费者: LoopTask (Core1) 每轮把计数取空, 按次数执行对应的 GUI 逻辑。
//
//   ★ 聚合规则 (按需求):
//     · 一个按压周期内只产生**一种**事件类型: 按下后要么短按、要么长按;
//       一旦判成长按 (long_used), 该周期内不再产生短按 (与旧状态机一致)。
//     · 计数按 (按键, 类型) 聚合, **不保留先后顺序** ——
//       阻塞期间 "1 次 UP → 1 次 DN → 3 次 UP" 在内存里就是 UP 短按 = 4、DN 短按 = 1,
//       消费者恢复后连做 4 次短按 UP 与 1 次短按 DN。
//     · 长按保持 → 每 VOL_REPEAT_MS 记 1 次连发 (音量页连发靠它, 不再用 loop 定时器)。
//   消费顺序: 短按(UP,DN,MID) → 长按(UP,DN,MID) → 连发(UP,DN,MID)。
// ============================================================
enum { TEV_SHORT = 0, TEV_LONG = 1, TEV_REPEAT = 2, TEV_KIND_N = 3 };
#define TOUCH_NCH      3
#define TOUCH_CATCHUP  16        // 单轮单通道单类型最多执行几次 (防止无限追赶)

static portMUX_TYPE g_touchMux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t g_touchCnt[TOUCH_NCH][TEV_KIND_N] = {};

// 生产者记账 (临界区极短, 只有加法)
static inline void touchPost(int idx, int kind) {
  portENTER_CRITICAL(&g_touchMux);
  g_touchCnt[idx][kind]++;
  portEXIT_CRITICAL(&g_touchMux);
}

// 丢弃待处理的连发计数 (进/出音量页、双指同按时调用)
static void touchDropRepeats() {
  portENTER_CRITICAL(&g_touchMux);
  for (int i = 0; i < TOUCH_NCH; i++) g_touchCnt[i][TEV_REPEAT] = 0;
  portEXIT_CRITICAL(&g_touchMux);
}

// ★★ 丢弃**所有**待处理按键 (2026-10-19 按需求) ★★
//   场景: 切到下一级页面时先做了一长串同步刷屏 (过渡页 1.2s + 全刷 3.4s + 解码),
//   期间用户可能又按了 MID/UP/DN。这些键如果等刷完再被"补执行", 就会出现
//   "刚进播放页就自己暂停了 / 刚进图库就跳了一张"这类莫名其妙的动作。
//   所以约定: **页面准备好、全刷完成之后, 立刻把队列清空**。
//   ★ 同时把生产者状态机的 long_used 置上: 用户若一直按着不放, 松手时也不会
//     再补一个"短按"出来; 下一次真正的新按压才重新计入。
static void touchDropAll() {
  portENTER_CRITICAL(&g_touchMux);
  for (int i = 0; i < TOUCH_NCH; i++)
    for (int k = 0; k < TEV_KIND_N; k++) g_touchCnt[i][k] = 0;
  portEXIT_CRITICAL(&g_touchMux);
  for (int i = 0; i < TOUCH_NCH; i++) {
    // ★ 只置 long_used: 用户若在刷屏期间一直按着, 松手时不补一个"短按"。
    //   **不要**再设置 last_short / last_long_clear —— 那是 250/300ms 的防抖
    //   冷却窗口, 设成"现在"会把全刷刚结束后**立刻**的那次短按吞掉:
    //   实测"进曲库后短按 MID 想播放"没反应, 用户再按一次按久 → 被判成长按退出。
    ch[i].long_used = true;
  }
  Serial.println("[触摸] 已丢弃待处理按键 (切页/全刷之后)");
}

// ---- 采样 ----
// ★ 生产者任务被阻塞 (音频解码抢占等) 时, "按下计时"仍在走, 恢复后第一次采样
//   就可能把一次普通点击误判成长按 ⇒ 异常长间隔就把按下计时基准挪到当下。
#define SAMPLE_GAP_LIMIT_MS  100

// ---- 单通道状态机 (只在生产者任务里跑) ----
void updateChannel(int idx) {
  TouchChannel& c = ch[idx];
  unsigned long now = millis();

  // 长按: 每个按压周期只记一次, 之后转入连发记账
  if (c.pressed && !c.long_used && (now - c.last_trigger >= LONG_PRESS_TIME)) {
    c.long_used   = true;
    c.last_repeat = now;                // 连发从长按判定后 VOL_REPEAT_MS 起
    touchPost(idx, TEV_LONG);           // ★ 只记账; GUI 逻辑由消费者执行
  }

  if (c.press_cnt >= DEBOUNCE_CNT && !c.pressed) {
    c.pressed = true;
    c.last_trigger = now;
    c.long_used = false;
    c.last_repeat = now;
    c.press_cnt = 0;
    c.release_cnt = 0;
  }

  if (c.release_cnt >= DEBOUNCE_CNT && c.pressed) {
    if (!c.long_used) {
      if ((now - c.last_short >= SHORT_PRESS_INTERVAL) &&
          (now - c.last_long_clear >= LONG_CLEAR_INTERVAL)) {
        c.last_short = now;
        touchPost(idx, TEV_SHORT);      // ★ 只记账
      }
    } else {
      c.long_used = false;
      c.last_long_clear = now;
    }
    c.pressed = false;
    c.press_cnt = 0;
    c.release_cnt = 0;
    // 松手后连发自然停止 (下面的连发记账只在 pressed && long_used 时进行)
  }

  // 长按保持期间的连发记账 (只有消费者当前在音量页才会真的执行)
  if (c.pressed && c.long_used && (now - c.last_repeat >= VOL_REPEAT_MS)) {
    c.last_repeat = now;
    touchPost(idx, TEV_REPEAT);
  }
}

// ---- 一次采样 (只在生产者任务里跑) ----
void touchSampleOnce() {
  static unsigned long lastSample = 0;
  const unsigned long now = millis();

  if (lastSample != 0 && (now - lastSample) > SAMPLE_GAP_LIMIT_MS) {
    for (int i = 0; i < 3; i++) {
      if (ch[i].pressed) ch[i].last_trigger = now;   // 不把阻塞时间计入长按
    }
  }
  lastSample = now;

  int pressed_count = 0;
  for (int i = 0; i < 3; i++) {
    int raw = touchRead(ch[i].pin);
    if (ch[i].filtered == 0) ch[i].filtered = (float)raw;
    else ch[i].filtered += (raw - ch[i].filtered) * EMA_ALPHA;

    bool phys_pressed  = (ch[i].filtered <= ch[i].press_threshold);
    bool phys_released = (ch[i].filtered >= ch[i].release_threshold);

    if (!phys_pressed) {
      const float pd = g_touchStrict ? TOUCH_PRESS_DELTA_STRICT : TOUCH_PRESS_DELTA_NORMAL;
      const float rd = g_touchStrict ? TOUCH_RELEASE_DELTA_STRICT : TOUCH_RELEASE_DELTA_NORMAL;
      ch[i].press_threshold   += (ch[i].filtered - pd - ch[i].press_threshold)   * 0.0005f;
      ch[i].release_threshold += (ch[i].filtered - rd - ch[i].release_threshold) * 0.0005f;
    }

    if (phys_pressed)       { ch[i].press_cnt++; ch[i].release_cnt = 0; }
    else if (phys_released) { ch[i].release_cnt++; ch[i].press_cnt = 0; }
    if (phys_pressed) {
      pressed_count++;
      // ★ 记录按下期间的最低读数: 深睡唤醒阈值必须低于它, 否则"按了也不醒"
      if (ch[i].filtered < (float)ch[i].minPressed) ch[i].minPressed = (uint16_t)ch[i].filtered;
    }
  }

  // ★★ 2026-10-24 触摸"突然暴毙"自愈 ★★
  //   现象: 某次休眠唤醒后, 三路读数标度整体从 ~13 漂到 ~70 (touchAttachInterrupt
  //   在睡前重配了通道/电压参考), 而基线还是 13 → 三路一起被判成"按下" →
  //   按键全乱 (DN 变 MID / UP 不响应)。这里检测"三路同时按下持续 2 秒",
  //   直接把基线重置成当前读数, 设备自愈, 不用重刷固件。
  {
    static unsigned long stuckAt = 0;
    if (pressed_count >= 3) {
      if (!stuckAt) stuckAt = now;
      else if (now - stuckAt > 2000) {
        const float pd = g_touchStrict ? TOUCH_PRESS_DELTA_STRICT : TOUCH_PRESS_DELTA_NORMAL;
        const float rd = g_touchStrict ? TOUCH_RELEASE_DELTA_STRICT : TOUCH_RELEASE_DELTA_NORMAL;
        for (int i = 0; i < 3; i++) {
          ch[i].baseline = (uint16_t)ch[i].filtered;
          ch[i].press_threshold   = ch[i].filtered - pd;
          ch[i].release_threshold = ch[i].filtered - rd;
          ch[i].pressed = false;
          ch[i].press_cnt = 0;
          ch[i].release_cnt = 0;
          ch[i].long_used = false;
        }
        Serial.printf("[触摸] ⚠ 三路持续按下 (基线漂移) → 已自动重置基线 (%.0f/%.0f/%.0f)\n",
                      (double)ch[0].filtered, (double)ch[1].filtered, (double)ch[2].filtered);
        stuckAt = 0;
      }
    } else {
      stuckAt = 0;
    }
  }

  if (pressed_count >= 2) {
    //   导致"长按过程中旁边通道抖一下" → 长按被中断/丢失 (实测长按识别率差)。
    //   现在只作废"还没确认按下"的通道, 已按下的通道继续走它的长按计时。
    for (int i = 0; i < 3; i++) {
      if (!ch[i].pressed) {
        ch[i].press_cnt = 0;
        ch[i].release_cnt = 0;
      }
    }
    touchDropRepeats();
  } else {
    for (int i = 0; i < 3; i++) updateChannel(i);
  }
}

// ---- 生产者任务: 钉在 Core0, 严格按 SAMPLE_PERIOD_MS 节拍采样 ----
//   ★ 为什么这样就够? e-ink 刷新的耗时全在 _waitWhileBusy() 的 delay(1) 轮询里,
//     它卡住的是 LoopTask, CPU 本身空闲 —— 所以本任务在另一个核上永远能按时跑完。
static TaskHandle_t g_touchTask = nullptr;

static void touchProducerTask(void* arg) {
  (void)arg;
  TickType_t lastWake = xTaskGetTickCount();
  for (;;) {
    touchSampleOnce();
    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(SAMPLE_PERIOD_MS));
  }
}

static void touchProducerStart() {
  if (g_touchTask) return;
  // 优先级 2 = 高于 loopTask(1), 低于音频解码(3)/SD 预读(4); 栈 4KB 足够
  // ★ 2026-12-16: 触摸任务从 Core 0 移到 Core 1 ——
  //   Core 0 上有 WiFi(23)/TCPIP(18)/蓝牙(19)/sys_evt(20) 等高优先级任务,
  //   一有网络/蓝牙活动就把优先级 2 的触摸任务饿死 → 采样断档 →
  //   "两次间隔 1s 的短按被当成一次长按"。Core 1 上只有音频(3/4)和 loop(1),
  //   音频是间歇等待型, 触摸 2 能稳定跑起来。
  if (xTaskCreatePinnedToCore(touchProducerTask, "touch", 4096, nullptr, 2, &g_touchTask, 1) == pdPASS) {
    Serial.println("[触摸] 生产者任务已启动 (Core0, 2ms 采样) — 消费者 = LoopTask");
  } else {
    Serial.println("[触摸] ⚠ 生产者任务创建失败");
  }
}

// ---- 自动休眠用的"最后活动时刻" (触摸消费者与休眠模块共用) ----
//   有按键输入就刷新它; 长时间没有 → 进时钟界面休眠 (见文件末尾「无操作自动休眠」)
static unsigned long g_lastInputAt = 0;
static inline void sleepNoteInput() { g_lastInputAt = millis(); }

// ---- 消费者: 把聚合计数取空, 执行 GUI 逻辑 (LoopTask 上下文) ----
//   ★ 合并执行: 一个消费周期内攒下的 N 次同向操作, 只把**最终结果**刷一次屏
//     (见文件上部的「刷新闸门」)。例如攒了 2 次 UP: 中间那次只更新状态、不推屏,
//     最后按当前页面把脏区重绘一次 —— 用户直接看到"前进 2 格"的结果。
//
//   可合并的页面 (判定写在 touchConsume 里, 因为歌词页只能合并"短按"):
//     · 主界面 / 快捷设置页 / 音量页 —— UP/DN 的短按与长按都只是"移动"
//     · 歌词页 —— 只有短按 UP/DN (微调同步偏移) 可合并; 长按在那儿是切歌
//   ★ 条件里排除 MID: MID 短按/长按会切页或确认, 中间过程不能省 ——
//     一旦在关闸期间切了页, "按当前页面补刷"就与执行时的页面不符了。

// 开闸 + 按当前页面把脏区补刷一次 (一次刷出最终结果)
static void paintGateOpenAndRepaint() {
  g_paintGateOpen = true;                       // ★ 先开闸, 否则补刷自己也被拦掉
  if (!g_paintDirty) return;
  const int x = g_dirtyX0, y = g_dirtyY0;
  const int w = g_dirtyX1 - g_dirtyX0, h = g_dirtyY1 - g_dirtyY0;
  g_paintDirty = false;
  switch (g_screen) {
    case SCR_MAIN:     refreshRegion(x, y, w, h);      break;
    case SCR_SETTINGS: refreshCtrlRegion(x, y, w, h);  break;
    case SCR_VOLUME:   refreshVolRegion();             break;
    case SCR_LYRIC:                                        // ★ 歌词页: 短按微调同步偏移
      // 只有右下角"延迟数值"那一小块会变 → 一次小局刷就够 (快得多);
      // 真出现更大的脏区 (兜底) 就重画整个歌词区, 保证画面不残。
      if (g_dirtyX0 >= 200 && g_dirtyY0 >= 100) lyricDrawDelayHint();
      else                                      lyricRedrawArea();
      break;
    default:           break;    // 其它页面不启用合并, 不会走到这里
  }
}

void touchConsume() {
  // 1) 一次性取空 (快照): 执行期间新产生的按键留到下一轮, 语义最清晰
  uint32_t n[TOUCH_NCH][TEV_KIND_N];
  portENTER_CRITICAL(&g_touchMux);
  for (int i = 0; i < TOUCH_NCH; i++)
    for (int k = 0; k < TEV_KIND_N; k++) { n[i][k] = g_touchCnt[i][k]; g_touchCnt[i][k] = 0; }
  portEXIT_CRITICAL(&g_touchMux);

  // 2) 单通道单类型积压上限 (防止一次追赶几十秒)
  for (int i = 0; i < TOUCH_NCH; i++) {
    for (int k = 0; k < TEV_KIND_N; k++) {
      if (n[i][k] <= TOUCH_CATCHUP) continue;
      Serial.printf("[触摸] 积压 %u 次 %s%s → 只执行前 %d 次\n", (unsigned)n[i][k],
                    i == 0 ? "UP" : i == 1 ? "DN" : "MID",
                    k == TEV_SHORT ? "短按" : k == TEV_LONG ? "长按" : "连发",
                    TOUCH_CATCHUP);
      n[i][k] = TOUCH_CATCHUP;
    }
  }

  // ★ 只要本周期有按键, 就刷新"最后活动时刻" → 自动休眠重新计时
  if (n[0][0] + n[0][1] + n[0][2] + n[1][0] + n[1][1] + n[1][2] +
      n[2][0] + n[2][1] + n[2][2]) sleepNoteInput();

  // ★★ 延迟型/动作型操作: 一个消费周期最多只放行 **1 次** ★★
  //   这类操作的效果不在屏幕上 (切歌要等 3s 延迟起播、MID 会切页/确认),
  //   连做多次只会让状态错乱 —— 既不能合并成一跳多首, 也不该逐个补齐:
  //     · MID 的任何操作 (确认 / 切页 / 暂停)
  //     · 音乐播放页的 UP/DN (上一曲 / 下一曲)
  //     · 歌词页的**长按** UP/DN (切歌; 短按是调同步偏移, 那个可以合并)
  for (int k = TEV_SHORT; k <= TEV_LONG; k++) {
    for (int i = 0; i < TOUCH_NCH; i++) {
      if (n[i][k] <= 1) continue;
      const bool oneShot = (i == 2) ||
                           (g_screen == SCR_MUSIC_PLAY) ||
                           (g_screen == SCR_LYRIC && k == TEV_LONG);
      if (!oneShot) continue;
      Serial.printf("[触摸] %s%s 属延迟型操作 → 本周期只执行 1 次 (丢弃 %u 次)\n",
                    i == 0 ? "UP" : i == 1 ? "DN" : "MID",
                    k == TEV_SHORT ? "短按" : "长按", (unsigned)(n[i][k] - 1));
      n[i][k] = 1;
    }
  }

  // 3) 短按 / 长按: 能合并就只刷最终结果, 否则逐个执行
  const uint32_t midOps    = n[2][TEV_SHORT] + n[2][TEV_LONG];
  const uint32_t upDnShort = n[0][TEV_SHORT] + n[1][TEV_SHORT];
  const uint32_t upDnLong  = n[0][TEV_LONG]  + n[1][TEV_LONG];

  // ---- 可合并判定 (按页面) ----
  //   · 主界面 / 快捷设置页 / 音量页: UP/DN 的短按与长按都只是"移动" → 一起合并
  //   · 歌词页: **只有短按 UP/DN**(微调同步偏移) 可合并 ——
  //     那里长按 UP/DN 是**切歌**、MID 是暂停/退出, 必须逐步执行
  bool merge     = false;
  bool shortOnly = false;                        // true = 只把短按纳入合并
  if (midOps == 0) {
    if (g_screen == SCR_MAIN || g_screen == SCR_SETTINGS || g_screen == SCR_VOLUME) {
      merge = (upDnShort + upDnLong) >= 2;
    } else if (g_screen == SCR_LYRIC) {
      merge     = (upDnLong == 0) && (upDnShort >= 2);
      shortOnly = true;
    }
  }

  if (merge) {
    Serial.printf("[触摸] 合并执行 %u 次%s → 只刷最终结果\n",
                  (unsigned)(upDnShort + (shortOnly ? 0 : upDnLong)),
                  shortOnly ? "偏移调整" : "移动");
    g_paintGateOpen = false;                    // 关闸: 中间的刷新全部不推屏
    // ★ 歌词页调偏移时攒 N 次只写**一次** SD 存档 (否则按一次写一次盘)
    if (shortOnly) lyrDelayBatch(true);
    const int kEnd = shortOnly ? TEV_SHORT : TEV_LONG;
    for (int k = TEV_SHORT; k <= kEnd; k++)
      for (int i = 0; i < 2; i++)               // 只可能是 UP/DN
        for (uint32_t c = 0; c < n[i][k]; c++) {
          if (k == TEV_SHORT) onShortPress(i); else onLongPress(i);
        }
    if (shortOnly) lyrDelayBatch(false);        // 统一落盘 (并解除批量模式)
    paintGateOpenAndRepaint();                  // 开闸 + 一次刷出最终结果
  } else {
    // 顺序: 短按 → 长按; 每类里 UP → DN → MID
    for (int k = TEV_SHORT; k <= TEV_LONG; k++)
      for (int i = 0; i < TOUCH_NCH; i++)
        for (uint32_t c = 0; c < n[i][k]; c++) {
          if (k == TEV_SHORT) onShortPress(i); else onLongPress(i);
        }
  }

  // 4) 连发: 合并成**一次**调整 (音量页); 其它页面直接丢弃
  //    (长按保持期间生产者每 VOL_REPEAT_MS 记一次, 这里一次性加到目标值)
  if (g_screen == SCR_VOLUME) {
    const int32_t delta = (int32_t)n[0][TEV_REPEAT] - (int32_t)n[1][TEV_REPEAT];
    if (delta) volAdjust((int)delta);
  }
}

// ============================================================
// ★ 耳机端按键 → 本机动作 (AVRCP Target 命令在这里落地)
// ------------------------------------------------------------
//   蓝牙回调只记命令 (g_avrcCmd / g_avrcVol / g_avrcAbsVolPending),
//   这里才真正 切歌 / 调音量 / 暂停, 并把播放状态、曲目变化通知回耳机。
//   ★ 人可能根本没停在音乐页 —— 这时**只做事、不刷屏**: 用刷新闸门把这次
//     操作产生的绘制全部拦掉并丢弃脏区, 当前页面一个字都不会被改花。
// ============================================================
static bool musicScreenActive() {
  return g_screen == SCR_MUSIC_PLAY || g_screen == SCR_MUSIC_LIST ||
         g_screen == SCR_LYRIC      || g_screen == SCR_PLAY_SET;
}

// ★★ "离开音乐页 = 默认暂停" 的集中兜底 (2026-10-10) ★★
//   退出音乐的路径有好几条: 播放页长按 MID / 选歌页长按 MID / 播放设置里关蓝牙 /
//   耳机端 AVRCP 在非音乐页按了播放 …。**任何一条漏了清状态**, AudioCore 就会一直
//   "正在出声", 于是 sleepTick() 的第一道闸永不打开 → **自动休眠进不去**
//   所以在 loop 里做一次集中兜底, 不再依赖每条退出路径自己记得清干净。
//   ★ 音乐上下文 = 播放页 / 选歌页 / 歌词页 / 播放设置页,
//     外加**从它们进来的音量页** (音量页本身不算音乐页, 但从播放设置进来时音乐要继续放)。
static bool musicCtxActive() {
  if (musicScreenActive()) return true;
  if (g_screen == SCR_VOLUME && (g_volBack == SCR_PLAY_SET || g_volBack == SCR_MUSIC_PLAY))
    return true;
  // ★ 2026-10-24 按需求: 从音乐页进入 Moondrop Link 时, 音频继续放,
  //   不暂停、不释放 PSRAM/任务 (退出时直接回播放页)。
  //   ★ 多选页 (SCR_APP_PICK) 也算进去 —— 否则一进增益/降噪多选就暂停+释放。
  if ((g_screen == SCR_APP_MOONDROP || g_screen == SCR_APP_PICK) &&
      (g_moondropBack == SCR_MUSIC_PLAY || g_moondropBack == SCR_LYRIC ||
       g_moondropBack == SCR_MUSIC_LIST || g_moondropBack == SCR_PLAY_SET))
    return true;
  return false;
}

// loop 里每轮调一次: 不在音乐上下文却在出声 → 立刻暂停 (g_playing 一起落下)
static void musicLeaveGuard() {
  if (musicCtxActive()) return;
  if (!ac::isPlaying() || ac::isPaused()) return;
  Serial.println("[音乐] 已离开音乐页但仍在出声 → 默认暂停 (否则自动休眠进不去)");
  g_playing = false;
  ac::setPaused(true);
}
// ============================================================
// ★★ 音频 PSRAM 动态规划 (2026-10-14 按需求; 2026-10-15 改为"开机不占") ★★
// ------------------------------------------------------------
//   需求: "音频 PSRAM 需要动态规划, 即只在音乐模式下才申请 PSRAM, 退出音乐就关闭"。
//   本机 PSRAM 经 MMU 映射**只有 4MB 可用**, 而音频的"预读 2MB + 环缓 128KB +
//   辅助 20KB"以前是 ac::init() 里**开机就申请** —— 没进音乐页也一直占着 2.16MB。
//   现在 AudioCore::init() 不再申请任何 PSRAM, 这一层只负责"进/出音乐上下文":
//     · 进入音乐上下文 (选歌页 / 播放页 / 歌词页 / 播放设置页, 以及从它们进来的
//       音量页) → ac::ensureMem() 把大块拿回来 (幂等, 已拿到就不重复申请);
//     · 离开音乐上下文 → ac::yieldMem() 全部还回堆 —— 它会先 stopSync 停掉播放,
//       而"离开音乐"本来就该停, 所以这一步没有额外代价。
//   ★ 兜底: ac::play() 内部也会 ensureMem(), 所以任何路径下起播都不会因为
//     "缓冲还没申请"而失败。
// ============================================================
static void musicMemTick() {
  static bool held = false;
  const bool need = musicCtxActive();
  if (need && !held) {
    held = true;
    if (g_musicOffline) {
      // ★ 离线模式只看歌词/浏览, 不解码 → 不占那 2.1MB PSRAM, 也不建音频任务
      Serial.println("[音频] 离线音乐模式 → 不解码 (不创建任务/缓冲)");
    } else {
      ac::ensureTasks();               // ★ 按需创建解码/预读任务 + 热缓冲 (~35KB)
      ac::ensureMem();
      Serial.println("[音频] 进入音乐模式 → 创建任务 + 申请 PSRAM 缓冲 (预读 + 环缓)");
    }
  } else if (!need && held) {
    held = false;
    // ★ 离线模式: 离开音乐上下文就暂停模拟计时 (否则回来时歌词已经跑远了)
    if (g_musicOffline) offlinePause();
    ac::yieldMem();
    ac::releaseIdle();                 // ★ 删除音频任务 + 释放热缓冲 (内部 RAM ~35KB)
    // ★ 乱序表 (4KB) 也还回堆 (删 PSRAM 表时一起)
    if (g_randOrder) { free(g_randOrder); g_randOrder = nullptr; }
    // ★★ 2026-10-28: "本轮已播"位图 (256B) **故意不清** ★★
    //   它代表的是一整轮 (64 首就是 64 首), 与"表在不在"无关:
    //   离开音乐页再进来时表会重新洗牌 (顺序变了), 但本轮已听过的歌仍然不会被
    //   重复播到 —— 这正是用户反馈"隔几首又出现同一首"的根治点。
    //   曲目数变化时会由 randStepIdx() 里的尺寸检查自动开新一轮。
    // ★★ 2026-10 分块曲库: 离开音乐上下文 → 当前块落盘 + 释放曲库表 ★★
    //   轻量索引 532KB + 元数据块 151KB 不该在阅读/蓝牙/图库时白占 PSRAM;
    //   下次进音乐页会重新扫描并分配 (只扫目录, 不解析文件头, 很快)。
    musicMetaFlush();
    if (g_meta) { free(g_meta); g_meta = nullptr; }
    if (g_trk)  { free(g_trk);  g_trk  = nullptr; }
    g_metaBlock = -1;
    g_metaDirty = false;
    g_trkCount  = 0;
    g_trkSel    = 0;
    g_trkTop    = 0;
    Serial.println("[曲库] 离开音乐模式 → 释放曲库表 (PSRAM)");
    // ★ 离开音乐上下文: 封面灰度那 56.8KB 也一起还回去 (2026-10-19)
    //   否则"看过一次灰度封面"就一直占着 PSRAM, 蓝蓝牙/阅读要内存时会退到内部堆。
    greyBufRelease();
    Serial.println("[音频] 离开音乐模式 → 释放 PSRAM 缓冲");
  }
}

// 不在音乐相关页面 → 关闸执行 + 丢弃脏区
static void runSilently(void (*fn)()) {
  if (musicScreenActive()) { fn(); return; }
  g_paintGateOpen = false;
  fn();
  g_paintGateOpen = true;
  g_paintDirty    = false;
}

// ============================================================
// ★★ 本机真实播放状态 (2026-10-13 新增) ★★
// ------------------------------------------------------------
//   AVRCP Target 回复对端 (耳机/手机) 的 RegisterNotification 时必须用它。
//   不能用 GUI 的 g_playing: 那个标志在"离开音乐页"时会被 musicLeaveGuard()
//   主动拉低, 但那一刻音频可能还在出声; 反之切歌途中它又可能是 true。
//   对端一旦收到错误的播放状态 (例如永远被告知 STOPPED), 暂停键就会表现为
//   "按了没用"(有些设备会把它解释成"播放"), 这正是"对端控制不能用"的一环。
// ============================================================
static uint8_t avrcLocalPlaybackStatus() {
  if (!ac::isPlaying()) return ESP_AVRC_PLAYBACK_STOPPED;
  return ac::isPaused() ? ESP_AVRC_PLAYBACK_PAUSED : ESP_AVRC_PLAYBACK_PLAYING;
}

static void avrcDoPlay()  {
  // ★ 不在音乐上下文里按下播放键 → 不真的起播: 否则刚出声就被 musicLeaveGuard()
  //   按回去 (白响一下), 而且用户根本看不到任何音乐界面。
  if (!musicCtxActive()) {
    Serial.println("[AVRCP] 耳机按键=播放, 但当前不在音乐页 → 忽略");
    return;
  }
  if (g_playing && ac::isPlaying() && !ac::isPaused()) return;   // 本来就在放
  g_playing = true;
  ac::setPaused(false);
  // ★★ 2026-10-27: 正在换歌时**绝不能**去重开当前曲目 ★★
  //   切歌会让 AudioCore 停在 "stopSync 已停、srcOpen 还没完成" 的状态, 此时
  //   isPlaying() 恒为 false。如果耳机在这段里发来「播放」(有些 TWS 连按下一曲会捎带
  //   发 PLAY), 旧代码会 ac::play(g_trk[g_trkSel]) → **同一首歌从头重放**。
  //   挂起起播期间 / 切歌窗口内一律只解除暂停, 不重开文件。
  const bool switching = (g_pendingPlay >= 0) ||
                         (g_musicSwitchAt &&
                          (unsigned long)(millis() - g_musicSwitchAt) < MUSIC_SWITCH_GRACE_MS);
  if (switching) {
    Serial.println("[AVRCP] 正在换歌 → 只解除暂停, 不重放当前曲目");
    refreshPlayStateUI();
    return;
  }
  // ★★ 2026-10-13: 已经**停止**时按播放, 只 setPaused(false) 是不会有任何声音的
  //   (旧实现就是这样, 表现为"暂停后按播放没反应")。这时需要重新打开当前曲目。
  if (!ac::isPlaying() && g_trkCount > 0 && g_trkSel >= 0 && g_trkSel < g_trkCount) {
    Serial.println("[AVRCP] 当前已停止 → 重新起播当前曲目");
    ac::play(g_trk[g_trkSel].path);
  }
  // ★ 状态真的变了 → 立刻把播放页那个键从「播放」画成「暂停」(不再等下一次整屏刷新)
  refreshPlayStateUI();
}
static void avrcDoPause() {
  // ★★ 2026-10-13: 判据从 GUI 的 g_playing 换成**真实播放状态**。
  //   期间), 耳机按暂停就完全不动作 —— 而 avrcSendPlayStatus() 仍然回 PAUSED,
  //   于是"按了没反应、对端却显示已暂停"。现在以 AudioCore 为准。
  if (!ac::isPlaying() || ac::isPaused()) return;   // 本来就没在出声 → 无事可做
  g_playing = false;
  ac::setPaused(true);
  // ★ 同上: 立刻把播放页那个键画成「播放」(需求: 耳机端暂停要马上看到)
  refreshPlayStateUI();
}
// ★ 不在音乐上下文里的"上一曲/下一曲"也一并忽略:
//   musicPlayOpen() 会把 g_screen 改成播放页 (而 runSilently() 又不刷屏) ——
//   于是"屏幕还在主界面、按键却按播放页走"; 而且音乐会在**没有任何音乐界面**时一直响,
//   自动休眠的第一道闸再次被堵死。(想让耳机键把人带进播放页是另一个交互决定,
//   现在的规则统一为: 音乐只在音乐页里出声。)
static void avrcDoNext()  {
  if (!musicCtxActive()) { Serial.println("[AVRCP] 不在音乐页 → 忽略下一曲"); return; }
  musicPlayStep(+1);
}
static void avrcDoPrev()  {
  if (!musicCtxActive()) { Serial.println("[AVRCP] 不在音乐页 → 忽略上一曲"); return; }
  musicPlayStep(-1);
}

#define AVRC_CMD_PER_TICK 3

static void btAvrcTick() {
  bool avrcVolChanged = false;   // ★ 本 tick 内耳机改过音量 (末尾决定要不要补刷设置页)

  // ---- 播放 / 暂停 / 切歌 (SPSC 队列, 见 BtCore.h) ----
  //      (灰度刷新 3~6s) 耳机连按的命令会互相覆盖 → "对端控制时灵时不灵"。
  //      改成队列后一条都不丢。
  for (int n = 0; n < AVRC_CMD_PER_TICK; n++) {
    const uint8_t cmd = avrcCmdPop();
    if (cmd == AVC_NONE) break;
    switch (cmd) {
      case AVC_PLAY:
        Serial.println("[AVRCP] 耳机按键: 播放");
        runSilently(avrcDoPlay);
        // ★ 回真实状态: 刚 ac::play() 时解码还没转起来, 直接报 PLAYING 更符合意图;
        //   命令被忽略 (不在音乐页) 时则如实回报当前状态。
        avrcSendPlayStatus(g_playing ? ESP_AVRC_PLAYBACK_PLAYING
                                     : (esp_avrc_playback_stat_t)avrcLocalPlaybackStatus());
        break;

      case AVC_PAUSE:
      case AVC_STOP:
        Serial.println("[AVRCP] 耳机按键: 暂停");
        runSilently(avrcDoPause);
        avrcSendPlayStatus(g_playing ? (esp_avrc_playback_stat_t)avrcLocalPlaybackStatus()
                                     : ESP_AVRC_PLAYBACK_PAUSED);
        break;

      case AVC_NEXT:
      case AVC_PREV: {
        // ★ 既不在音乐页、也没在放歌 → 忽略切歌 (免得突然出声 / 偷偷起播)
        //   判据同时看 GUI 状态与 AudioCore 的真实状态, 免得标志不同步时漏判。
        if (!musicScreenActive() && !g_playing && !ac::isPlaying()) {
          Serial.println("[AVRCP] 耳机切歌: 当前没有在放歌, 已忽略");
          break;
        }
        Serial.printf("[AVRCP] 耳机按键: %s\n", cmd == AVC_NEXT ? "下一曲" : "上一曲");
        runSilently(cmd == AVC_NEXT ? avrcDoNext : avrcDoPrev);
        avrcSendTrackChange();
        break;
      }

      default: break;
    }
  }

  // ---- 音量键 (VOL_UP / VOL_DOWN; 按住会连发 → 累计后一次到位) ----
  const int8_t dv = g_avrcVol;
  if (dv) {
    g_avrcVol = 0;
    const int before = g_volume;
    volAdjust((int)dv, false);   // 耳机端触发, 不再回发 (防回环)
    if (g_volume != before) avrcVolChanged = true;
    Serial.printf("[AVRCP] 耳机音量 %+d → %d/%d\n", (int)dv, g_volume, VOL_MAX);
  }

  // ---- 绝对音量 (部分 TWS 耳机只有滑条, 没有音量键) ----
  if (g_avrcAbsVolPending) {
    g_avrcAbsVolPending = false;
    const int target = (int)((uint32_t)g_avrcAbsVol * VOL_MAX / 127u + 0.5f);
    if (target != g_volume) {
      volAdjust(target - g_volume, false);   // 耳机端触发, 不再回发
      avrcVolChanged = true;
      Serial.printf("[AVRCP] 耳机绝对音量 %u/127 → %d/%d\n",
                    (unsigned)g_avrcAbsVol, g_volume, VOL_MAX);
    }
  }

  // ★★ 耳机改过音量 → 补刷设置页那一行 (2026-10-14) ★★
  //   volAdjust() 只在自己判断"当前在音量页"时刷屏, 而耳机滑音量条时人往往停在
  //   **设置页** —— 不补这一步, 那一行还显示改之前的数字, 与实际音量不一致
  //   (NVS 里存的倒是新值)。只在设置页补刷, 其它页面一个像素都不碰。
  if (avrcVolChanged && g_screen == SCR_SETTINGS) {
    int vx, vy, vw, vh;
    ctrlBounds(CI_VOL, vx, vy, vw, vh);
    refreshCtrlRegion(vx, vy, vw, vh);
  }
}

// ---- 多语言字体注册 (中/日/韩/Emoji 混排, 逐字符自动兜底) ----
//   ★ 提成函数: 正常启动与"时钟模式快速通道"都必须先调用它 ——
//     没有注册表, TidelUI.smartPrint() 不知道任何字体, 一个字都画不出来。
static void fontsBegin() {
  static const uint8_t* fonts12[] = {
    Font_Chinese12, Font_Janpanese12_1, Font_Janpanese12_2, Font_Janpanese12_3,
    Font_Korean1, Font_Korean2, Font_emoji, Font_Symbol12, Font_English_4x6, nullptr
  };
  static const uint8_t* fonts14[] = {
    Font_Chinese14, Font_Janpanese12_1, Font_Janpanese12_2, Font_Janpanese12_3,
    Font_Korean1, Font_Korean2, Font_emoji, Font_Symbol12, nullptr
  };
  static const uint8_t* fonts16[] = {
    Font_Chinese16, Font_Janpanese16_1, Font_Janpanese16_2, Font_Janpanese16_3,
    Font_Korean1, Font_Korean2, Font_emoji, Font_Symbol12, nullptr
  };
  static const uint8_t* fonts38[] = { Font_BigClock, nullptr };   // 大号时间 (纯数字)
  static const uint8_t* fonts62[] = { Font_HugeClock, nullptr };  // ★ 休眠时钟 (纯数字, 62px)
  static const FontMap maps[] = {
    { 12, fonts12 }, { 14, fonts14 }, { 16, fonts16 }, { 38, fonts38 }, { 62, fonts62 }
  };
  static const int supHeights[] = { 12, 14, 16, 38, 62 };

  TidelUI.setDisplay(&u8g2Fonts);
  TidelUI.registerFontMap(maps, 5);
  TidelUI.setSupportHeights(supHeights, 5);
  TidelUI.autoFont();
}

// ============================================================
// ★ 无操作自动休眠 —— 时钟界面 + 深度睡眠
// ------------------------------------------------------------
//   进入条件: **没有音乐在出声** (暂停不算), 且 60 秒无任何输入。
//   进入流程: 画时钟界面(全刷) → 面板 hibernate + 屏断电 (电子纸断电保图)
//             → 关 WiFi / 卸载 SD → 配唤醒源 → 深睡。
//   唤醒源:
//     · 触摸 **MID**  → 深睡重启, 走正常启动流程 → 主界面 (需求指定)
//     · 定时器        → 睡到下一分钟的 CLOCK_WAKE_SEC 秒醒来重画时钟再睡回去
//                       (不加定时唤醒的话, 时钟界面上的时间是停的)
//   ★ RTC_DATA_ATTR 标记用来区分两种唤醒: 只有"定时唤醒 + 上次就在时钟模式"
//     才走轻量的时钟刷新路径, 免得屏幕先闪一下主界面再进时钟。
// ============================================================
#define SLEEP_IDLE_MS       (60UL * 1000UL)   // 无输入多久进入休眠
// ★ 深睡唤醒阈值 = 入睡前实测的 MID 基线 - 该余量 (越小越容易触发)。
//   取值与参考实现一致 (Lite 的 goClockDeepSleep: max(3, 基线-2))。
#define SLEEP_TOUCH_MARGIN  2
#define CLOCK_WAKE_SEC      58                // 睡到下一分钟的第几秒醒来刷时钟

RTC_DATA_ATTR static bool g_rtcClockMode = false;   // 深睡保持: 上次休眠注册了定时唤醒(自动刷新屏保)

// 自动唤醒路径不跑 prefsBegin()：从 RTC 恢复屏保模式，再补读夜间省电配置，
// 让绘制和再次休眠都沿用同一套休眠模式 (smartEnergyNow() 需要这些配置)。
static void sleepWakeRestoreCfg() {
  g_saverType = (g_rtcSaver <= 2) ? g_rtcSaver : 0;

  Preferences p;
  if (!p.begin(PREF_NS, true)) return;
  g_smartRefresh = p.getBool("smart", false);
  g_smartStart   = p.getUChar("sstart", 23);
  g_smartEnd     = p.getUChar("send",   6);
  p.end();
  if (g_smartStart > 23) g_smartStart = 23;
  if (g_smartEnd   > 23) g_smartEnd   = 6;
}

static const char* const WEEK_CN[7] = { "周日", "周一", "周二", "周三", "周四", "周五", "周六" };

// ---- 时钟界面 (296x128 横屏) ----
//   布局参考 Neutron_EPDClock_V2: 顶部电压 / 日期+星期 / 中间大号时间,
//   但字体与排版全部走本工程这套 (styleText + TidelUI 智能排版)。
// ★ 2026-12-16 按需求: 三种时钟页面
//   mode 0 = 正常 (原版): 顶行 日期+星期, 中间时间, 底部电压 —— 没开夜间省电时用
//   mode 1 = 节能 (图一): 顶行 日期/电压/星期, "--:--", 底部"节能时段内请唤醒查看准确时间"
//   mode 2 = 时间页 (图二): 顶行 日期/电压/星期, 真实时间, 底部"若需唤醒设备，请再次点击MID键"
static void drawClockScreen(int mode) {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());

    // ---- 顶行: 日期 (左) ----
    char db[32];
    snprintf(db, sizeof(db), "%d年%d月%d日",
             g_now.tm_year + 1900, g_now.tm_mon + 1, g_now.tm_mday);
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(6, 17);
    TidelUI.smartPrint(db);
    if (rc::rcCalActive()) {
      const int16_t dw = TidelUI.getStrWidth(db);
      display.fillCircle((int16_t)(6 + dw + 7), 12, 2, C_INK());
    }

    const char* wk = WEEK_CN[((g_now.tm_wday % 7) + 7) % 7];
    const int16_t ww = TidelUI.getStrWidth(wk);
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor((int16_t)(290 - ww), 17);
    TidelUI.smartPrint(wk);

    char vb[24];
    if (g_charged)       snprintf(vb, sizeof(vb), "电池已充满");
    else if (g_charging) snprintf(vb, sizeof(vb), "正在充电中");
    else if (!g_batHasData) snprintf(vb, sizeof(vb), "--");
    else                 snprintf(vb, sizeof(vb), "%.2fV", (double)g_batVoltage);

    if (mode == 0) {
      // 原版: 电压在底部
      styleText(FONT_CN, C_INK(), C_PAPER());
      const int16_t vw = TidelUI.getStrWidth(vb);
      u8g2Fonts.setCursor((int16_t)(148 - vw / 2), 126);
      TidelUI.smartPrint(vb);
      styleText(FONT_CLOCK_BIG, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(TidelUI.getCenteredCursorX(g_timeStr, 148), 104);
      TidelUI.smartPrint(g_timeStr);
    } else {
      // 省电 / 时间页: 电压在顶行中间
      styleText(FONT_CN, C_INK(), C_PAPER());
      const int16_t vw = TidelUI.getStrWidth(vb);
      u8g2Fonts.setCursor((int16_t)(148 - vw / 2), 17);
      TidelUI.smartPrint(vb);

      const char* tstr = (mode == 1) ? "--:--" : g_timeStr;
      styleText(FONT_CLOCK_BIG, C_INK(), C_PAPER());
      u8g2Fonts.setCursor(TidelUI.getCenteredCursorX(tstr, 148), 104);
      TidelUI.smartPrint(tstr);

      const char* hint = (mode == 1) ? "节能时段内请唤醒查看准确时间"
                                     : "若需唤醒设备，请再次点击MID键";
      styleText(FONT_CN, C_INK(), C_PAPER());
      const int16_t hw = TidelUI.getStrWidth(hint);
      u8g2Fonts.setCursor((int16_t)((296 - hw) / 2), 124);
      TidelUI.smartPrint(hint);
    }
  } while (display.nextPage());
}

// ---- 日历屏保: 当月月历 (今天反色) ----
//   布局: 标题「YYYY年M月」+ 星期; 下面 7 列 × 6 行日期网格。
static void drawCalendarScreen() {
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    const int year = g_now.tm_year + 1900;
    const int mon  = g_now.tm_mon + 1;

    char tb[32];
    snprintf(tb, sizeof(tb), "%d年%d月", year, mon);
    styleText(FONT_CN, C_INK(), C_PAPER());
    u8g2Fonts.setCursor(6, 16);
    TidelUI.smartPrint(tb);

    const char* wk = WEEK_CN[((g_now.tm_wday % 7) + 7) % 7];
    const int16_t ww = TidelUI.getStrWidth(wk);
    u8g2Fonts.setCursor((int16_t)(290 - ww), 16);
    TidelUI.smartPrint(wk);

    static const uint8_t mdays[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    const bool leap = ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0));
    const int dim = mdays[mon - 1] + ((mon == 2 && leap) ? 1 : 0);

    // Zeller 公式: 1 号是星期几 (h: 0=周六 … 6=周五) → 换成 0=周一
    int y = year, m = mon;
    if (m < 3) { m += 12; y -= 1; }
    const int K = y % 100, J = y / 100;
    const int h  = (1 + 13 * (m + 1) / 5 + K + K / 4 + J / 4 + 5 * J) % 7;
    const int wd = (h + 5) % 7;

    static const char* HDR[7] = { "一","二","三","四","五","六","日" };
    const int16_t gx = 8, gy = 22, cw = 40, rh = 14;
    for (int c = 0; c < 7; c++) {
      const int16_t wv = TidelUI.getStrWidth(HDR[c]);
      u8g2Fonts.setCursor((int16_t)(gx + c * cw + (cw - wv) / 2), (int16_t)(gy + 10));
      TidelUI.smartPrint(HDR[c]);
    }

    int cell = wd;
    for (int d = 1; d <= dim; d++, cell++) {
      const int r = cell / 7, c = cell % 7;
      if (r >= 6) break;
      const int16_t cx = (int16_t)(gx + c * cw);
      const int16_t cy = (int16_t)(gy + 14 + r * rh);
      char nb[4];
      snprintf(nb, sizeof(nb), "%d", d);
      const int16_t nw = TidelUI.getStrWidth(nb);
      const bool today = (d == g_now.tm_mday);
      if (today) {
        display.fillRect((int16_t)(cx + 2), (int16_t)(cy - 1),
                         (int16_t)(cw - 4), (int16_t)(rh - 2), C_INK());
        styleText(FONT_CN, C_PAPER(), C_INK());
      } else {
        styleText(FONT_CN, C_INK(), C_PAPER());
      }
      u8g2Fonts.setCursor((int16_t)(cx + (cw - nw) / 2), (int16_t)(cy + 10));
      TidelUI.smartPrint(nb);
    }
  } while (display.nextPage());
}

// ---- 按屏保类型画一屏 (0 时钟 / 1 图片 / 2 日历) ----
static void drawSaverScreen(uint8_t type) {
  if (type == 1 && g_wallPath[0]) {
    if (galWallpaperDraw()) return;
    Serial.println("[休眠] ⚠ 封面图渲染失败 → 退回时钟屏保");
    galClearGreyGhost();
    drawClockScreen(smartEnergyNow() ? 1 : 0);
    return;
  }
  if (type == 2) { galClearGreyGhost(); drawCalendarScreen(); return; }
  galClearGreyGhost();
  drawClockScreen(smartEnergyNow() ? 1 : 0);   // ★ 省电时段 → 图一, 否则原版
}

// ---- 睡眠收尾: 配唤醒源 → 开睡 (不返回) ----
// 入睡前的 MID 基线实测: **屏断电之后**再采样 —— 阈值建立在"休眠时的真实读数"上。
// 屏幕是触摸电极的邻近导体, 断电后寄生电容会变, 拿通电时的值来算会有偏差。
static uint16_t measureSleepMidBaseline() {
  // ★ 2026-12-15 修 "入睡时按着电极 → 以后按电极唤不醒":
  //   入睡采样若手指正按着, 读数会远低于正常基线 → 算出的唤醒阈值过低 →
  //   之后按电极到不了阈值, 就无法唤醒。
  //   这里检测到"明显低于运行时校准基线"就等松开再采; 等 3s 仍按着,
  //   直接用运行时基线兜底 (它不受当前按压影响)。
  //   顺便把采样从 24 次 (120ms) 减到 8 次 (40ms)。
  for (int w = 0; w < 60; w++) {
    uint32_t sum = 0;
    for (int i = 0; i < 8; i++) { sum += touchRead(TOUCH_MI); delay(5); }
    const uint16_t cur = (uint16_t)(sum / 8u);
    if (!ch[2].baseline || (int)cur + 2 >= (int)ch[2].baseline) return cur;
    delay(50);
  }
  Serial.printf("[触摸] 入睡时 MID 一直按着 → 改用运行时基线 %u 算唤醒阈值\n",
                (unsigned)ch[2].baseline);
  return ch[2].baseline ? ch[2].baseline : 3;
}

// 深睡触摸唤醒回调。唤醒后设备是**重启**, 这里不需要做事;
// 注册它的意义在于: touchAttachInterrupt() 内部会按 Arduino 那套配置初始化触摸通道。
static void IRAM_ATTR touchWakeCallback() { }


// ============================================================
// ★ 2026-11-15: 低电量强制休眠
//   · 画出"电量不足/请充电/点 MID 唤醒"提示页 (48x48 充电图标反相);
//   · **不注册定时唤醒** (关闭自动刷屏), 只保留 MID 触摸唤醒;
//   · g_batLowSleep=true 保持到深睡, 唤醒后 setup 先查充电电平:
//       没在充电 → 继续睡; 正在充电/已充满 → 正常启动。
// ============================================================
static void enterLowBatterySleep() {
  g_batLowSleep = true;

  // 屏上电 (可能已被 sdTick/空闲策略断电)
  bookEpdPowerOn();

  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    styleText(FONT_CN, C_INK(), C_PAPER());
    const char* l1 = "您的LiwareElectron电量不足";
    const char* l2 = "请使用USB-C电缆进行充电";
    const char* l3 = "开始充电后请点击MID唤醒设备";
    int16_t w = TidelUI.getStrWidth(l1);
    u8g2Fonts.setCursor((296 - w) / 2, 30);
    TidelUI.smartPrint(l1);
    w = TidelUI.getStrWidth(l2);
    u8g2Fonts.setCursor((296 - w) / 2, 50);
    TidelUI.smartPrint(l2);
    w = TidelUI.getStrWidth(l3);
    u8g2Fonts.setCursor((296 - w) / 2, 70);
    TidelUI.smartPrint(l3);
    // 图标 48x48: 数据是"1=白", 用 fg=paper / bg=ink 画出来就是黑线白底
    display.drawBitmap((296 - 48) / 2, 78, ChargeCable_StyleA_48, 48, 48,
                       C_PAPER(), C_INK());
  } while (display.nextPage());
  display.hibernate();
  delay(200);
  digitalWrite(EPD_PWR_PIN, HIGH);          // 屏断电

  // 只保留 MID 触摸唤醒 (不注册定时器 → 不会自动刷新)
  const uint16_t base = measureSleepMidBaseline();
  const uint16_t th   = (base > (uint16_t)(SLEEP_TOUCH_MARGIN + 2))
                      ? (uint16_t)(base - SLEEP_TOUCH_MARGIN) : 3;
  touchAttachInterrupt(TOUCH_MI, touchWakeCallback, th);
  esp_sleep_enable_touchpad_wakeup();

  Serial.println("[电池] 低电量休眠 (只保留 MID 唤醒), 唤醒后需检测到充电才启动");
  esp_deep_sleep_start();
}

static void sleepNowWithWakeups(const char* why) {
  // ① 触摸唤醒: **只注册 MID 通道** (需求: MID 按下唤醒)
  const uint16_t base = measureSleepMidBaseline();
  const uint16_t th   = (base > (uint16_t)(SLEEP_TOUCH_MARGIN + 2))
                          ? (uint16_t)(base - SLEEP_TOUCH_MARGIN) : 3;

  // ★★ 必须用 touchAttachInterrupt(), **不能**用 touchSleepWakeUpEnable():
  //     · touchAttachInterrupt() 内部走 Arduino 的 __touchInit() —— 与运行时
  //       touchRead() 用的是**同一套电压/测量配置**, 所以"按运行时基线算出的阈值"
  //       在睡眠时依然成立;
  //     · touchSleepWakeUpEnable() 会自己重设一套电压参考, 读数标度与 touchRead()
  //       不一致 —— 阈值再准也按不醒 (实测踩过: 按 MID 完全没反应)。
  //    参考实现 (LiwareElectron Lite 的 goClockDeepSleep) 正是这么做的。
  touchAttachInterrupt(TOUCH_MI, touchWakeCallback, th);
  esp_sleep_enable_touchpad_wakeup();

  // ② 定时唤醒: 按**屏保类型**决定间隔 (2026-10-21 按需求)
  //   · 时钟: 睡到下一分钟 CLOCK_WAKE_SEC 秒 (让时间能走)
  //   · 日历: 每 30 分钟唤醒一次
  //   · 图片: 静止画面, 不注册定时唤醒 (最省电, 只留 MID 唤醒)
  int sec = 0;
  bool timerWake = false;
  uint8_t saver = g_saverType;
  bool smart = false;
  if (saver == 1 && g_wallPath[0]) {
    timerWake = false;
  } else if (saver == 2) {
    sec = 30 * 60;
    timerWake = true;
  } else {
    saver = 0;
    smart = smartEnergyNow();
    // ★ 2026-12-15 按需求: 智能刷屏时段内 → 节能页 + 每小时才刷新一次;
    //   时段外 / 开关关闭 → 照旧每分钟刷新 (让时间能走)。
    if (smart) {
      sec = 3600;
      timerWake = true;
    } else {
      const int cs = g_now.tm_sec;
      sec = (cs < CLOCK_WAKE_SEC) ? (CLOCK_WAKE_SEC - cs) : (60 - cs + CLOCK_WAKE_SEC);
      if (sec < 5) sec = 5;
      timerWake = true;
    }
  }
  if (timerWake) esp_sleep_enable_timer_wakeup((uint64_t)sec * 1000000ULL);

  // ★ 每次休眠都写 RTC 保持内存：深睡唤醒后 RAM 已复位，自动唤醒/再次休眠
  //   的屏保模式只能从这里取 (saver 已按实际壁纸情况回退)。
  g_rtcSaver       = saver;
  g_rtcClockMode   = timerWake;
  g_rtcSmartEnergy = smart;                // 仅时钟屏保的夜间省电时段有意义

  if (!timerWake)
    Serial.println("[休眠] 图片屏保 → 关闭定时唤醒 (只保留 MID 唤醒)");

  Serial.printf("[休眠] %s → %s\n", why, timerWake ? "深睡到下一个刷新点" : "深睡 (无定时唤醒)");
  if (timerWake) Serial.printf("[休眠] 定时唤醒 %d 秒后 (%s)\n", sec, SAVER_NAMES[saver]);
  Serial.printf("[休眠] MID 唤醒阈值=%u (休眠基线=%u, 通电基线=%u, 运行期最低读数=%u)\n",
                (unsigned)th, (unsigned)base, (unsigned)ch[2].baseline,
                (unsigned)(ch[2].minPressed == 0xFFFF ? 0 : ch[2].minPressed));
  Serial.flush();
  esp_deep_sleep_start();                      // ★ 此调用不返回
  while (true) { }
}

// ============================================================
// ★★ 休眠确认页 + 自动切 BLE (2026-10-28, 全部受 AutoBLEMode 控制) ★★
// ------------------------------------------------------------
//   ① 回连彻底失败的落地动作 (BtCore 的 g_reconnDeadHook 只置标志):
//      翻页器发起的音频模式 → 退回主界面 + 关BT/开BLE。
//   ② 休眠确认页: 翻页器"拍照键"不再立刻休眠, 先显示确认页; 60s 内无任何输入
//      (本机触摸/按键 或 翻页器按键) 才正式休眠; 任一输入 → 回到休眠前的页面。
// ============================================================
static volatile bool g_btReconnDead = false;

// BtCore → 本文件的通知 (只置标志, 动作留给主循环, 避免在蓝牙状态机里重入 GUI)
static void btReconnDeadCb() { g_btReconnDead = true; }

static void btReconnDeadTick() {
  if (!g_btReconnDead) return;
  g_btReconnDead = false;
  if (!AutoBLEMode || !g_musicByBle) return;     // 旧逻辑: 什么都不做
  if (!musicCtxActive()) return;                 // 已经离开音乐 → 不打扰
  Serial.println("[自动BLE] 耳机断链且 4 次自动回连全失败 → 退回主界面 + 关BT/开BLE");
  autoBleTakeover("耳机断链且回连 4 次失败", true);
}

// 该页能不能在"取消休眠"后整屏重绘出来 (不支持的页面就走原来的立刻休眠)
static bool pageSupportsSleepAsk(GuiScreen s) {
  switch (s) {
    case SCR_MAIN: case SCR_SETTINGS: case SCR_VOLUME:
    case SCR_MUSIC_LIST: case SCR_MUSIC_PLAY: case SCR_LYRIC: case SCR_PLAY_SET:
    case SCR_BT: case SCR_BT_PEERS: case SCR_SLEEP_SET: case SCR_GAL_SET:
    case SCR_BOOK_LIST: case SCR_BOOK_SET: case SCR_BOOK_DEL:
    case SCR_READ_PAGE: case SCR_READ_OVERVIEW: case SCR_READ_TOC:
    case SCR_READ_JUMP: case SCR_READ_JUMPNUM: case SCR_READ_BM: case SCR_READ_SET:
    case SCR_READ_FONT: case SCR_READ_FONTLIB:
    case SCR_APP: case SCR_APP_MOONDROP: case SCR_APP_PICK:
      return true;
    default:
      return false;
  }
}

// 整屏重绘"当前页面" (g_screen 不变; 只用于取消休眠后恢复画面)
static void redrawPageFull() {
  // ★ 书库可能把屏幕断电了 (g_epdPowered=false) → 不上电的话 nextPage() 是空操作
  if (!g_epdPowered) bookEpdPowerOn();
  switch (g_screen) {
    case SCR_MAIN:       drawFull();            break;
    case SCR_SETTINGS:   drawCtrlFull();        break;
    case SCR_VOLUME:     drawVolPage();         break;
    case SCR_MUSIC_LIST: drawMusicListFull();   break;
    case SCR_MUSIC_PLAY: drawMusicPlayFull();   break;
    case SCR_LYRIC:      lyricPageDraw();       break;
    case SCR_PLAY_SET:   psetDraw(true);        break;
    case SCR_BT:         btPageDraw(true);      break;
    case SCR_BT_PEERS:   peerPageDraw(true);    break;
    case SCR_SLEEP_SET:  sleepSetDraw(true);    break;
    case SCR_GAL_SET:    galSetDraw();          break;
    case SCR_BOOK_LIST: case SCR_BOOK_SET: case SCR_BOOK_DEL:
    case SCR_READ_PAGE: case SCR_READ_OVERVIEW: case SCR_READ_TOC:
    case SCR_READ_JUMP: case SCR_READ_JUMPNUM: case SCR_READ_BM: case SCR_READ_SET:
    case SCR_READ_FONT: case SCR_READ_FONTLIB:
      readRedrawCurrent(true);                  break;
    case SCR_APP: case SCR_APP_MOONDROP: case SCR_APP_PICK:
      appRedrawCurrent(true);                   break;
    case SCR_OTA:        otaDraw(true);         break;   // ★ 固件更新页
    default:
      // 兜底: 画主界面并把 g_screen 一起改过去 —— 绝不允许"屏幕是主界面、
      // 按键还按别的页面走"这种显示与逻辑脱节的状态。
      g_screen = SCR_MAIN;
      drawFull();
      break;
  }
}

static bool          g_sleepAskOn = false;   // true = 预休眠页 (休眠画面) 显示中
static unsigned long g_sleepAskAt = 0;       // 进入预休眠页的时刻
static bool          g_sleepAskMusicWas = false;  // 进页前音乐是否在放 (退出时恢复)

static bool sleepAskActive() { return g_sleepAskOn; }

// ★★ 预休眠页 = 直接画**真正的休眠画面** (时钟 / 图片 / 日历) ★★
//   按需求 (2026-10-28): 屏上**不能有任何提示文字**, 看起来与已经休眠完全一样;
//   只是**不关机** —— 60s 无输入才真正深睡, 期间任意按键退出并回到原页面。
//   画面准备与 enterSleepClock() 保持一致 (先量电压, 屏幕若断电先上电)。
static void drawSleepAsk() {
  batteryUpdate();                          // 屏保上的电压用最新值
  if (!g_epdPowered) bookEpdPowerOn();      // 阅读页/书库可能已把屏幕断电
  drawSaverScreen(g_saverType);             // 0 时钟 / 1 图片 / 2 日历
}

// 显示预休眠页。返回 true = 已处理 (调用方不要再休眠);
//                  false = 走原来的"立刻休眠"(AutoBLEMode 关 / 页面不支持 / 已取消)
static bool sleepAskShow(const char* why) {
  if (!AutoBLEMode) return false;                    // 编译开关关掉 → 老行为
  if (g_sleepAskOn) {                                // 已经在预休眠页 → 这次算"退出"
    sleepAskCancelByInput();
    return true;
  }
  if (!pageSupportsSleepAsk(g_screen)) {
    Serial.printf("[休眠] %s → 当前页面无法恢复画面, 按原逻辑立刻休眠\n", why);
    return false;
  }
  g_sleepAskOn = true;
  g_sleepAskAt = millis();
  // 屏保画面期间不该有声音 → 先暂停 (退出时恢复)。停的是 AudioCore, GUI 的
  // g_playing 不动, 所以恢复时界面图标仍然一致。
  g_sleepAskMusicWas = ac::isPlaying() && !ac::isPaused();
  if (g_sleepAskMusicWas) ac::setPaused(true);
  Serial.printf("[休眠] %s → 显示休眠画面 (不关机): 1 分钟内无输入则休眠, 任意键退出%s\n",
                why, g_sleepAskMusicWas ? " (音乐已暂停)" : "");
  drawSleepAsk();
  return true;
}

// 任一输入 → 退出预休眠页并回到休眠前的页面。返回 true = 这次输入已被消费
static bool sleepAskCancelByInput() {
  if (!g_sleepAskOn) return false;
  g_sleepAskOn = false;
  // 刷新闸门可能正被"合并执行"关着 (主界面/设置页/音量页连按 UP/DN) ——
  // 不先开闸, 下面这次整屏重绘会被拦掉, 屏幕上就留着休眠画面。
  g_paintGateOpen = true;
  g_paintDirty    = false;
  sleepNoteInput();                                  // 重新开始计"无操作时间"
  if (g_sleepAskMusicWas && ac::isPlaying()) ac::setPaused(false);   // 恢复刚才暂停的音乐
  g_sleepAskMusicWas = false;
  Serial.println("[休眠] 检测到输入 → 退出休眠画面, 回到休眠前的页面");
  redrawPageFull();
  return true;
}

// loop 里推进: 到点就正式休眠 (enterSleepClock 不返回)
static void sleepAskTick() {
  if (!g_sleepAskOn) return;
  if ((unsigned long)(millis() - g_sleepAskAt) < SLEEP_ASK_MS) return;
  g_sleepAskOn = false;
  g_sleepAskMusicWas = false;
  Serial.println("[休眠] 预休眠页超时 (1 分钟无输入) → 正式休眠");
  enterSleepClock(true);            // 画面已经在屏上 → 不再重画, 直接深睡
}

// ---- 进入休眠 (按设置的屏保类型显示) ----
//   ★ saverShown = true: 屏保画面**已经在屏上了** (来自"预休眠页"), 不要再重画
//     —— 电子纸重画一次要 3~4s, 深睡前白耗电, 而且会闪一下。
static void enterSleepClock(bool saverShown) {
  // ★★ 2026-10-28 (AutoBLEMode): 翻页器发起的音频模式 → 休眠前把开关落盘成
  //   BT=关 / BLE=开。深睡唤醒 = 重启, 下次开机 autoBleReconnectBoot() 只会起
  //   纯 BLE 栈并回连翻页器, 不会去开经典 BT / 回连耳机。
  if (AutoBLEMode && g_musicByBle) {
    if (CTRL[CI_BT].enabled || !CTRL[CI_BLE].enabled) {
      CTRL[CI_BT].enabled  = false;
      CTRL[CI_BLE].enabled = true;
      g_btOn  = false;
      g_bleOn = true;
      prefsSaveBt();
      prefsSaveBle();
      Serial.println("[自动BLE] 休眠前落盘: BT=关 / BLE=开 (下次开机只起 BLE 栈)");
    }
  }
  Serial.printf("[休眠] %s → 屏保(%s) + 深度睡眠\n",
                saverShown ? "预休眠页已显示" : "超时/按键立即休眠", SAVER_NAMES[g_saverType]);
  // ★ 阅读进度: 强制写 NVS + Temp/LastBook 文件 + IsReading (是否在阅读页)
  readSaveOnSleep();
  ac::stopSync();                  // 双保险: 等解码/预读任务真正收工
  // ★★ 休眠前把单词卡的最后状态落盘 (2026-10-14 按需求) ★★
  //   需求: "自动休眠的时候保存最后状态, 开机后自动恢复"。
  //   · WordData 文件  ← 排序 / 读到哪个词 / 是否背诵 / 当前学习词库
  //   · 学习状态位图    ← 哪些词已掌握 (saveState)
  //   开机后进单词卡会自动读回 (wordAppEnter → metaLoad), 打开词库时再按
  //   WordData 恢复排序与位置。
  wc::metaSaveAll();
  if (wc::g_open) wc::saveState();
  if (!saverShown) {
    batteryUpdate();                 // 让屏保界面显示最新电压
    // ★ 按设置的屏保类型显示: 时钟 / 图片(图库封面) / 日历
    // ★ 书库可能把屏幕断电了: 休眠屏保要画, 必须先上电 + 重新 init
    if (!g_epdPowered) bookEpdPowerOn();
    drawSaverScreen(g_saverType);
  }
  display.hibernate();             // 面板进低功耗
  delay(200);                      // ★ 等画面/面板命令彻底落定再断电 (参考实现留了 1000ms)
  digitalWrite(EPD_PWR_PIN, HIGH); // 屏断电 (电子纸靠断电保图)
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  SD_MMC.end();                    // 先卸载文件系统再断 SD 电源 (免得丢数据)
  digitalWrite(SD_PWR_PIN, LOW);
  sleepNowWithWakeups("进入休眠");
}

// ============================================================
// ★★ RTC 标定模块的钩子注入 + 历史数据装载 (2026-10-15 抽出成函数) ★★
// ------------------------------------------------------------
//   为什么必须抽出来: 这两件事(注入 g_rtcRead/g_rtcWrite + rcLoad())必须成对、
//   且**早于第一次 timeUpdate()**。少做一步, rc 的状态就是全零 → rcTrueFromRtc()
//   原样返回 → 时间退回"未修正的 RTC 原始值"。
//     (setup 里更早的岔路, 它不返回), 于是用户最常看的那一屏时钟 (每分钟刷新)
//     一直在用未修正的 RTC —— 每天快约 1 分钟, k 标了也白标。
//   内部幂等 (rcLoad 有 s_loaded 守卫), 两条路各调一次即可。
// ============================================================
static void rcHooksInstall() {
  rc::g_rtcRead  = [](struct tm& x) -> bool { return rtcRead(x); };
  rc::g_rtcWrite = [](int64_t ep) -> bool { return rtcWriteLocalEpoch(ep); };
  rc::rcLoad();                     // 读回 k / 锚点 / 样本数 / 标定态
}

// ★ 2026-11-09: 时钟屏保期间的 MID 检测 (触摸基线只在时钟模式有效)
//   waitMs > 0 时轮询到超时, 用来给"画完时钟后"留一个按 MID 启动的窗口。
static bool clockMidHeld(uint32_t waitMs) {
  if (ch[2].baseline == 0) return false;
  const uint32_t t0 = millis();
  do {
    uint32_t sum = 0;
    for (int i = 0; i < 8; i++) { sum += touchRead(TOUCH_MI); delay(4); }
    const uint16_t mid = (uint16_t)(sum / 8u);
    if ((int)mid + 2 < (int)ch[2].baseline) return true;
    if (!waitMs) break;
  } while ((uint32_t)(millis() - t0) < waitMs);
  return false;
}

// ---- 定时唤醒后的"时钟模式"快速通道 (不返回) ----
//   只做画时钟必需的最小初始化: 屏 + 时间 + 电压, 其余 GUI 一概不建
static void clockModeRun() {
  Serial.println("[休眠] 定时唤醒 → 检查 MID / 刷新时钟");

  // ★★ 兜底: 万一面板/批次差异让深睡触摸唤醒阈值没配对 (按 MID 唤不醒),
  //    定时唤醒这次机会里主动看一眼 MID 是否被按住 —— 按住就直接进主界面。
  //    (此时触摸外设还是"运行时状态", 读数与校准基线可比)
  if (clockMidHeld(0)) {
    Serial.println("[休眠] 定时唤醒时 MID 被按住 → 进主界面");
    g_rtcClockMode = false;        // 退出时钟模式; 返回后 setup 会继续正常启动
    return;
  }

  // ★ 自动唤醒后 RAM 已复位：从 RTC 恢复屏保模式并补读夜间省电配置，
  //   否则再次休眠会退回默认的时钟屏保。
  sleepWakeRestoreCfg();

  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(EPD_PWR_PIN, OUTPUT);
  digitalWrite(EPD_PWR_PIN, LOW);          // 屏上电
  delay(60);
  // ★ 2026-12-15 省电: initial_refresh=false —— 省掉初始化时的那次全刷 (约 3.4s)。
  //   紧接着 drawSaverScreen() 本身就是全刷, 会把旧画面整个覆盖掉。
  epdInit(115200, false, 1, false);
  display.setRotation(ROTATION);
  u8g2Fonts.begin(display);
  fontsBegin();                            // ★ 时钟界面也要排版 → 必须先注册字体
  // ★★ 2026-11-17: 时钟模式**先读电压, 再画屏** ★★
  //   定时唤醒后 millis() 才几百毫秒, 原来的 batteryUpdate() 被 5s 节流跳过;
  //   而深睡唤醒后 g_batVoltage 是复位后的 0.0f → 时钟界面印出 "0.00V"。
  //   batBootSample() = 配引脚 + 强制采样 (含首口重试), 必须在 drawSaverScreen() 前。
  //   ★ 放在 epdInit() / fontsBegin() 之后: 万一真的亏电, 低电量提示页能正常画。
  batBootSample();
  applyTimeZone();
  // ★★ 必须先装载 RTC 标定数据, 再 timeUpdate() ★★
  //   否则这一屏时钟用的是**未修正**的 DS1302 原始读数 (每天快约 1 分钟) ——
  //   这是每次定时唤醒都要走的路, 所以漏了它等于 k 标定对时钟界面完全无效。
  rcHooksInstall();
  rtcInit();                               // 读 DS1302 → 拿到当前时间
  timeUpdate();                            // 填 g_now / 显示缓冲
  // ★ 电压已在上面 batBootSample() 采过 (强制 + 重试), 这里不再重复采样。
  // ★ 2026-12-15: 深睡唤醒后 RAM 变量没初始化 → 用 RTC 保持的 g_rtcSmartEnergy
  //   决定画节能页 (图一) 还是时间页 (图二)。
  if (g_saverType == 2) {
    drawSaverScreen(2);
  } else {
    galClearGreyGhost();
    drawClockScreen(g_rtcSmartEnergy ? 1 : 0);
  }
  // ★ 2026-12-15 按需求: 删掉画完时钟后的 1.2s「按 MID 启动」窗口
  //   (实测几乎没用, 每次定时唤醒都白等 1.2s, 占续航)。
  display.hibernate();
  delay(100);                              // ★ 同上: 命令落定后再断屏电 (200→100ms)
  digitalWrite(EPD_PWR_PIN, HIGH);         // 屏再断电
  sleepNowWithWakeups("定时刷新完成");
}

// ★ 2026-12-15 按需求: 触摸唤醒后的**低功耗看时间**流程
//   按 MID 唤醒 → 只跑休眠需要的最小初始化 → 画时间页 (图二) →
//   30 秒内再按 MID → 软复位进正常启动 (高功耗);
//   超时 → 画节能页 (图一) → 继续深睡。
static void clockModeTouchRun() {
  Serial.println("[休眠] 触摸唤醒 → 显示时间 (低功耗)");
  sleepWakeRestoreCfg();

  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  pinMode(EPD_PWR_PIN, OUTPUT);
  digitalWrite(EPD_PWR_PIN, LOW);          // 屏上电
  delay(60);
  epdInit(115200, false, 1, false);
  display.setRotation(ROTATION);
  u8g2Fonts.begin(display);
  fontsBegin();
  batBootSample();
  applyTimeZone();
  rcHooksInstall();
  rtcInit();
  timeUpdate();
  // ★ 触摸基线: 从 NVS 取已保存值 (clockMidHeld 要用 ch[2].baseline, 否则恒 false)
  touchCalibInit();

  drawClockScreen(2);                      // 图二: 真实时间 + 二次确认提示

  const uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < 30000UL) {
    delay(20);
    if (clockMidHeld(0)) {
      Serial.println("[休眠] 30s 内再次按 MID → 软复位进主界面");
      Serial.flush();
      g_rtcClockMode = false;              // 软复位后 RTC 内存还在, 必须清掉
      ESP.restart();
    }
  }

  Serial.println("[休眠] 30s 无操作 → 回节能页继续休眠");
  drawClockScreen(1);                      // 超时回节能页 (图一)
  display.hibernate();
  delay(100);
  digitalWrite(EPD_PWR_PIN, HIGH);
  sleepNowWithWakeups("触摸唤醒超时");
}

// ---- 空闲检测 (loop 里调) ----
static void sleepTick() {
  // ★ 2026-11-04: Lua 脚本运行中不休眠 (脚本要联网/等按键, 睡了就断了)
  if (g_luaRunning) { g_lastInputAt = millis(); return; }
  // ★ 2026-11-05: 小说缓存(索引)构建中也不睡 —— 构建几十秒没按键,
  //   不挡住的话会"缓存做到一半设备睡着"。
  if (g_readState == 1) { g_lastInputAt = millis(); return; }
  // ★ 2026-11-05: 空中传输页停留时不休眠 (浏览器正在传文件)
  if (g_screen == SCR_AIR) { g_lastInputAt = millis(); return; }
  // ★ 2026-10-28: OTA 更新进行中绝对不许休眠 (会写坏固件分区)
  if (otaBusy()) { g_lastInputAt = millis(); return; }
  // ★ 2026-10-28: 休眠确认页显示中 → 由 sleepAskTick() 单独计时 (60s),
  //   这里只把"最后活动时刻"按住, 免得自动休眠抢在确认页之前触发。
  if (sleepAskActive()) { g_lastInputAt = millis(); return; }
  if (ac::isPlaying() && !ac::isPaused()) { g_lastInputAt = millis(); return; }  // 正在出声
  // ★ 2026-10-22: 离线音乐模式的"模拟播放"也算在放音 → 不能自动休眠
  //   (否则不听歌、只拿它看歌词时, 几分钟无操作就会自己关掉)
  if (g_musicOffline && g_playing && !g_offPaused &&
      (g_screen == SCR_MUSIC_PLAY || g_screen == SCR_LYRIC)) {
    g_lastInputAt = millis();
    return;
  }
  // ★ 蓝牙**当前真的连着**(经典 A2DP 或仅 BLE) → 不能睡, 免得把人家正在用的链路断掉。
  if (btGuiConnected()) { g_lastInputAt = millis(); return; }

  // ★★ 2026-10-21 按需求: 蓝牙配对页 / 配网页 超时 **5 分钟**才休眠 ★★
  //   其余页面用「休眠设置」里的超时时间 (默认 1 分钟)。
  unsigned long idleMs = (unsigned long)g_sleepTimeoutMin * 60UL * 1000UL;
  const bool slowPage =
      g_apActive ||
      g_screen == SCR_BT || g_screen == SCR_BT_PEERS || g_screen == SCR_BT_PROMPT ||
      g_screen == SCR_BT_LOWMEM || g_screen == SCR_BT_KEEPBT || g_screen == SCR_BT_WAIT ||
      g_screen == SCR_WIFI_MEM || g_screen == SCR_AP_SETUP;
  if (slowPage) idleMs = 5UL * 60UL * 1000UL;

  // ★ 我的书库: 用书库设置里的「阅读超时」, 优先级高于系统默认 (2026-10)
  if (bookCtxActive()) idleMs = (unsigned long)bk::BOOK_SLEEP_SEC[bk::g_set.sleepIdx] * 1000UL;

  if (millis() - g_lastInputAt < idleMs) return;
  enterSleepClock();                                           // 不返回
}

// ============================================================
// setup / loop
// ============================================================
// ★ 这两个定义在文件末尾 (calibrateTouch 之后), 而 setup/loop 要用, 先声明。
void        touchCalibInit();
static void bootKeyTick();

// ============================================================
// ★ 开机自动回连 BLE 翻页器 (需求 2026-10-21)
// ------------------------------------------------------------
// 翻页器是"随时要用"的外设: 开机进主界面后就要能按, 不能等用户先进
// 蓝牙页。因此只要 BLE 开关是开的, 首帧之后就直接启动蓝牙栈并武装回连:
//     · BT 也开  → 双模 (保留 A2DP/耳机能力)
//     · 只开 BLE → 纯 BLE
// 时钟模式不会走到这里 (clockModeRun 在 setup 前段就 return 了),
// 所以这里就是"非时钟模式开机"的路径。
// 内部堆不足时降级为不自动连 (进蓝牙页仍可手动连), 绝不阻塞开机。
// ============================================================
static void autoBleReconnectBoot() {
  if (!CTRL[CI_BLE].enabled) return;        // BLE 没开: 不占射频/内存
  if (btGuiReady()) return;                 // 已经起过 (幂等)

  const size_t heapNow = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  if (heapNow < BT_MIN_INTERNAL_HEAP) {
    Serial.printf("[开机] 内部堆 %uK < %uK → 跳过 BLE 自动回连 (进蓝牙页仍可手动连)\n",
                  (unsigned)(heapNow / 1024), (unsigned)(BT_MIN_INTERNAL_HEAP / 1024));
    return;
  }

  // ★★ 即使 BT 开关是开的, 开机也只起 **纯 BLE** 栈 ★★
  //   ① 需求: 自动回连只认 BLE 翻页器, 不碰 BT 设备;
  //   ② 内存: 双模 (Bluedroid + A2DP + AVRCP) 实测占 ~97KB, 内部堆只剩 ~18KB,
  //      WiFi 一开就必须把蓝牙整个拆掉 (真机日志: 释放后 105KB) → 翻页器断连,
  //      随后 BLE 扫描陷入 ESP_ERR_INVALID_STATE 死循环。
  //   用户要听音乐时会进蓝牙页 (btGuiStart(false)), 那里再按需升级成双模。
  const bool bleOnly = true;
  Serial.println("[开机] BLE 已开启 → 启动纯 BLE 栈并自动回连 (省内存, 只认 BLE 设备)");
  if (!btGuiStart(bleOnly)) {
    Serial.println("[开机] ⚠ 蓝牙栈初始化失败, 跳过自动回连");
    return;
  }

  // ★ 开机只回连 BLE 列表: 即使 BT 也开着 (双模), 也不主动去连 BT 设备
  //   —— 翻页器要随时可用, 但不能因为开机就把耳机/音箱链路抢起来。
  g_reconnOnlyBle = true;
  if (btPeerCount(true) > 0) {
    btReconnectArm(true);
    g_reconnNextAt = 0;              // ★ 不等 6s 间隔: 开机立刻尝试第一台
    Serial.printf("[开机] 自动回连已启动 (仅 BLE, %d 台)\n", btPeerCount(true));
  } else {
    Serial.println("[开机] 没有已保存的 BLE 回连设备, 进蓝牙页手动配对");
  }
}

// ============================================================
// ★★ WiFi 连上后的联网任务 (2026-10-28 按需求) ★★
// ------------------------------------------------------------
//   需求: "不要自动启动 WiFi; 改为每次开启 WiFi 后, 若连接成功先 NTP 再自动
//          检查更新, 之后弹页面"。
//   · 触发条件: WiFi 开关=开 + 已连接 + 本次"开启 WiFi"还没跑过;
//   · 流程:   连上 → NTP (≤12s) → 轻量检查更新 (≤2×4s) → 有新版进确认页;
//   · 复位:   WiFi 开关关闭时清"已跑过"标记 → 下次再开 WiFi 会重跑一遍;
//   · 不碰用户的开关: 不会因为检查而打开或关闭 WiFi。
//   ★ 所以"开机时 WiFi 本来就开着"和"用户后来在设置页打开 WiFi"都会走同一条路。
// ============================================================
enum WifiNetState : uint8_t { WN_IDLE = 0, WN_NTP, WN_OTA };
static WifiNetState g_wn      = WN_IDLE;
static uint32_t     g_wnAt    = 0;      // 本阶段起始时刻
static bool         g_wnDone  = false;  // 本次"开启 WiFi"是否已经跑完
static bool         g_wnFound = false;  // 本次检查是否发现新版本 (仅供日志)
static int8_t       g_wnChkPhase  = 0;  // 0=未开始 1=后台跑 2=有结果
static int8_t       g_wnChkResult = -2;

#define WN_NTP_WAIT_MS      12000UL   // 等 SNTP 对时上限

static void wifiNetReset() {
  g_wn      = WN_IDLE;
  g_wnAt    = 0;
  g_wnDone  = false;
  g_wnFound = false;
  g_wnChkPhase  = 0;
  g_wnChkResult = -2;
}

// 让 OTA 模块能"回到指定页面并整屏重绘" (退出确认页/更新页时用)
static void otaRedrawTo(GuiScreen s) {
  g_screen = s;
  redrawPageFull();
}

// loop 里推进: WiFi 已连上 → 先 NTP, 再检查更新, 有新版就进确认页
//   ★ 每步都有超时, 绝不会卡住主循环; 一次"开 WiFi"只跑一遍 (g_wnDone)。
static void wifiNetTick() {
  // WiFi 开关关掉 → 复位: 下次再开 WiFi 会重新跑一遍
  if (!CTRL[CI_WIFI].enabled) {
    if (g_wn != WN_IDLE || g_wnDone) wifiNetReset();
    return;
  }
  // 还没连上: 回到 IDLE 等连接成功 (重连由 wifiAutoTick 负责)
  if (WiFi.status() != WL_CONNECTED) {
    if (!g_wnDone && g_wn != WN_IDLE) g_wn = WN_IDLE;
    return;
  }
  if (g_wnDone) return;

  const uint32_t now = millis();
  switch (g_wn) {
    case WN_IDLE:
      g_wn   = WN_NTP;
      g_wnAt = now;
      if (!g_ntpStarted) ntpBegin();
      Serial.printf("[联网] WiFi 已连接 (IP=%s) → 先 NTP 对时, 再检查更新\n",
                    WiFi.localIP().toString().c_str());
      break;

    case WN_NTP:
      // g_ntpSynced 只在 SNTP **真的收到应答**时置位 (见 timeUpdate)
      if (g_ntpSynced) {
        Serial.println("[联网] NTP 对时完成");
        g_wn = WN_OTA;
        g_wnAt = now;
      } else if (now - g_wnAt >= WN_NTP_WAIT_MS) {
        Serial.println("[联网] ⚠ NTP 对时超时 → 继续检查更新");
        g_wn = WN_OTA;
        g_wnAt = now;
      }
      break;

    case WN_OTA: {
      // ★★ 检查放到 Core0 后台任务里 (2026-10-28 按需求) ★★
      //   期间主循环被占住 → 用户按键没反应。现在主循环只轮询结果,
      //   检查期间界面/按键/蓝牙全部照常。
      if (g_wnChkPhase == 0) {
        g_wnChkPhase = 1;
        if (otaBgCheckStart() < 0) {
          // 内存不足, 建不起任务 → 同步兜底一次 (会卡几秒, 但总比不检查好)
          otaCaRefresh();
          g_wnChkResult = (int8_t)otaBootCheckLight();
          g_wnChkPhase  = 2;
        }
      }
      if (g_wnChkPhase == 1) {
        int r = -2;
        if (!otaBgCheckPoll(&r)) break;        // 后台还在跑 → 下一轮再来看
        g_wnChkResult = (int8_t)r;
        g_wnChkPhase  = 2;
      }
      // ---- 有结果了 ----
      g_wnDone = true;
      g_wn     = WN_IDLE;
      const int r = g_wnChkResult;
      if (r == 1) {
        g_wnFound = true;
        Serial.printf("[联网] 发现新版本 %s → 进入更新确认页\n", otaNewVer);
        // 有新版才"弹页面": 进入确认页; 用户正在别的页面时不抢屏, 只给 5 秒提示
        if (!otaEnterFromBoot()) {
          popupShow(0, "发现新版本", otaNewVer, "应用→固件更新", 5000);
        }
      } else if (r == 0) {
        Serial.println("[联网] 更新检查: 已是最新版本");
      } else {
        Serial.println("[联网] 更新检查: 失败 (服务器不可达)");
      }
      break;
    }

    default:
      g_wn = WN_IDLE;
      break;
  }
}

void setup() {
  pinMode(EPD_CS, OUTPUT);
  digitalWrite(EPD_CS, HIGH);
  vTaskDelay(300);
  pinMode(EPD_PWR_PIN, OUTPUT);
  digitalWrite(EPD_PWR_PIN, LOW);
  Serial.begin(115200);
  delay(200);
  Serial.println("\n========================================");
  Serial.println("LiwareElectron Gen1 Standard — 主界面 GUI");
  Serial.println("========================================");

  // ★★ 深睡唤醒分流 —— 必须在完整 GUI 初始化**之前** ★★
  //   定时唤醒且上次休眠注册了屏保自动刷新 → 按 RTC 里的屏保模式刷新后再睡回去
  //   (屏幕不会先闪一下主界面); 触摸唤醒 (MID) / 上电 → 清掉标记, 继续走正常启动流程。
  {
    const esp_sleep_wakeup_cause_t wc = esp_sleep_get_wakeup_cause();
    if (wc != ESP_SLEEP_WAKEUP_UNDEFINED) {
      Serial.printf("[休眠] 唤醒原因: %s\n",
                    wc == ESP_SLEEP_WAKEUP_TOUCHPAD ? "触摸 MID" :
                    wc == ESP_SLEEP_WAKEUP_TIMER    ? "定时器" : "其它");
    }
    // ★ 2026-11-15: 低电量休眠唤醒 —— 必须先检测到充电才正常启动
    if (g_batLowSleep && wc != ESP_SLEEP_WAKEUP_UNDEFINED) {
      pinMode(BAT_CHG_PIN,  INPUT);
      pinMode(BAT_FULL_PIN, INPUT);
      const bool chg = (digitalRead(BAT_CHG_PIN) == LOW) ||
                       (digitalRead(BAT_FULL_PIN) == LOW);
      Serial.printf("[电池] 低电量休眠唤醒 → 充电状态 %d\n", (int)chg);
      if (!chg) {
        Serial.println("[电池] 未检测到充电 → 继续休眠 (只保留 MID 唤醒)");
        const uint16_t base = measureSleepMidBaseline();
        const uint16_t th   = (base > (uint16_t)(SLEEP_TOUCH_MARGIN + 2))
                            ? (uint16_t)(base - SLEEP_TOUCH_MARGIN) : 3;
        touchAttachInterrupt(TOUCH_MI, touchWakeCallback, th);
        esp_sleep_enable_touchpad_wakeup();
        esp_deep_sleep_start();
      }
      g_batLowSleep = false;     // 已接充电 → 正常启动
    }

    if (g_rtcClockMode) {
      if (wc == ESP_SLEEP_WAKEUP_TIMER) {
        clockModeRun();            // 定时: 画节能页 → 继续深睡
      } else if (wc == ESP_SLEEP_WAKEUP_TOUCHPAD && g_rtcSaver == 0 && g_rtcSmartEnergy) {
        clockModeTouchRun();       // 仅时钟屏保 + 省电时段: 画时间页 (图二) → 30s 内再按 → 软复位
      }
    }
    g_rtcClockMode = false;      // 其它唤醒 / 上电 → 退出时钟模式, 正常启动
  }

  epdInit(115200, true, 1, false);
  display.setRotation(ROTATION);
  u8g2Fonts.begin(display);

  // ★★ 先立起音频核心 + 读回 NVS 设置, 再谈边框与配色:
  //   · 顺序要求: 必须在任何 btInit / btGuiStart **之前**注入 A2DP 数据回调,
  //     否则蓝牙栈初始化时看不到回调, 就不会注册推流能力 (退化成"只连不推");
  //   · prefsBegin() 必须在 ac::init() 之后 —— 它会立刻把音量灌给 AudioCore;
  //   · 提前到这里是为了让 DarkMode / 边框在**开机第一帧**就是 NVS 里存的状态
  //     (原来放在 setup 末尾, 等于首帧永远是浅色, 之后要等一次全刷才切过去)。
  g_a2dDataCb = ac::a2dpDataCb;
  ac::init();
  ac::setSdEnsureHook(sdEnsure);   // ★ 音频打开文件前先确保 SD 挂载 (卡会被空闲断电)
  rd::rdSetSdIdleHook(sdForceOffNow);   // ★ 阅读整窗读完 → 立即卸载 SD 断电
  rd::rdSetSdEnsureHook(sdEnsure);      // ★ 读页前确保 SD 上电 (空闲断电后重挂载)
  stg::setSdEnsureHook(sdEnsure);       // ★ 统一存储层: 有卡走 SD / 无卡走 SPIFFS
  // ★ 2026-11-05: 页缓存的后台填充任务与音频任务会同时读卡 ——
  //   统一走 AudioCore 的全局 SD 锁 (SD_MMC 不是线程安全的)。
  rd::rdSetSdLockHooks([](uint32_t ms) -> bool { return ac::sdLock(ms); },
                       []() { ac::sdUnlock(); });
  gaiaSetEventHook(gaiaEventCb);        // ★ GAIA 事件 → 弹窗
  bleSetConnHook(bleConnCb);            // ★ BLE 自动回连成功 → 弹窗
  btSetClsConnHook(clsConnCb);          // ★ 经典连上且含 MOONDROP → 自动开 SPP
  // ★ 2026-10-28: 自动回连彻底失败 (每台试满 4 次) → 通知主循环
  //   (翻页器发起的音频模式会在主循环里退回主界面并关BT/开BLE)
  btSetReconnDeadHook(btReconnDeadCb);
  // ★ 2026-11-03: 拆蓝牙栈前先把 SPP 收掉 (esp_spp_deinit), 否则它内部的
  //   SDP 记录 / RFCOMM 通道会在 bluedroid_deinit 时踩到已释放的内存。
  //   覆盖所有拆栈路径: 关开关 / 切模式 / OTA / WiFi 腾内存 / 残留栈清理。
  btSetPreDownHook([]() { if (g_gaiaReady) gaiaSppStop(); });

  // ★★ RTC 走时标定模块 (2026-10-14) ★★
  //   注入 DS1302 读写钩子 (它不直接碰驱动), 再载入历史标定数据。
  //   ★ 必须在 timeUpdate() 第一次跑之前完成, 否则首帧时间会用未修正的 RTC。
  //   ★ 同一个函数在 clockModeRun() (定时唤醒的时钟刷新) 里也要调 —— 见它的说明。
  rcHooksInstall();
  // ★★ 2026-12-09 修 "开机时间显示 --/--/--" ★★
  //   根因是文件顶部的 RTC_ENABLED 被改成了 0 —— 整个 RTC 读写都被 #if 编译掉,
  //   rtcInit() 连日志都不打, g_rtcOk 恒 false, timeUpdate() 只能落到
  //   2024-01-01 兜底 (来源: 无效)。已改回 1。
  //   这里额外把"读 RTC"提前到 setup 早期, 与 clockModeRun() 的顺序一致:
  //   那条路径实测一直能正常读, 早读也少受后续初始化影响。
  rtcInit();
  timeUpdate();
  // ★★ 把 SD 锁与"按需上电"注入歌词/封面 (2026-10-14) ★★
  //   歌词 .lrc 与封面解码都是直接 SD_MMC.open 的: 前者写同步存档时若与音频任务
  //   并发读卡会死机 (歌词页按 UP/DN), 后者在卡被空闲断电后会静默失败。
  lyrSetSdGuard([](uint32_t ms) -> bool { return ac::sdLock(ms); },
                []() { ac::sdUnlock(); });
  lyrSetSdEnsure(sdEnsure);
  g_coverSdEnsure = sdEnsure;
  // ★★ 图库也要注入这个钩子 (2026-10-18 修) ★★
  //   漏了它的后果 (实测): 卡被 sdTick 空闲 60s 断电后, 在图库里打开图片 →
  //   stg::open() 报 "[E][vfs_api.cpp:24] open(): File system is not mounted",
  //   图片显示不出来。图库自身的解码/扫描都会先调它, 拿不到卡就按需重新挂载。
  g_galSdEnsure = sdEnsure;
  // ★★ 曲库元数据也要注入 (2026-10-28 修) ★★
  //   漏了它的后果 (串口实录): 停在选歌页 60s → sdTick 把卡断电 → 按 MID 打开某首 →
  //   "[E][vfs_api.cpp:24] open(): File system is not mounted" → 解析失败 →
  //   播放页只剩 "-- -- 0s"、没有封面, 而且这次失败之后没人会再补解析。
  mmSetSdEnsure(sdEnsure);
  prefsBegin();
  wxCfgLoad();                                  // ★ 2026-11-15: 载入天气 API 配置
  wxLoadPreferred();                            // ★ 2026-11-16: 上次用的提供商
  // ★ 2026-11-05: 读取"复位直达页"标记 (BLE-only 栈切换时写入, 只生效一次)
  uint8_t bootTo = 0;
  bool    bootMusic = false;
  if (g_prefsReady) {
    bootTo = g_prefs.getUChar("bootTo", 0);
    if (bootTo) {
      bootMusic = g_prefs.getBool("bootMusic", false);
      g_prefs.putUChar("bootTo", 0);
      g_prefs.putBool("bootMusic", false);
    }
  }
  if (bootTo)
    Serial.printf("[开机] 检测到复位直达标记 → %s%s\n",
                  bootTo == BT_BOOT_TO_BTPAGE ? "直接进蓝牙页" : "回主页",
                  bootMusic ? " (音乐引导配对)" : "");
  bookSetLoad();                 // ★ 我的书库设置 (超时/断电/刷新频次/风格) 必须早于首帧
  // ★ 阅读字号 (12/14/16) 也从 NVS 读回; 越界值退回 12px
  g_readFontIdx = g_prefs.getUChar("rdfont", 0);
  g_gaiaPersist = g_prefs.getBool("gaiaP", false);   // ★ 持久化对端控制开关
  g_gaiaPopupOn = g_prefs.getBool("gaiaPopup", true); // ★ Moondrop 弹窗开关 (默认开)
  if (g_readFontIdx > 2) g_readFontIdx = 0;
  Serial.printf("[阅读] 字号: %dpx\n", readFontH());

  // ★ 屏外那一圈边框: 跟随 DarkMode 的持久状态 (0x50 CDI 的 VBD[1:0])
  //   暗色 → 黑边 (0x94) / 浅色 → 白边 (0x97, 原厂默认)。
  epdGrey.setBorderBlack(g_darkMode);
  Serial.printf("[GUI] 边框颜色: %s\n", g_darkMode ? "黑 (暗色)" : "白");

  // ★ 单词卡数据层需要"确保 SD 已上电挂载", 但它定义在本文件后半部之前,
  //   所以用函数指针把 sdEnsure() 挂进去 (不挂就会出现
  //   vfs_api.cpp: exists(): File system is not mounted)
  wc::g_sdEnsureHook = sdEnsure;

  // ★★ 开机就把 SD 挂上, 并补齐全部目录与必备文件 (2026-10-14 按需求) ★★
  //   这样用户第一次插卡开机, 拔下来插电脑就能看到 Music / Picture / Books /
  //   Words / wordinfo / SystemFiles 这些目录和各自的 README.liware, 不必先
  //   "进一次某个功能"才生成。之后每次 SD 重新挂载都会自动再查一遍。
  if (sdEnsure()) {
    Serial.println("[SD] 开机检查完成 (目录 / 必备文件已就绪)");
    // ★ 2026-11-11: 开机**不做** SPIFFS ↔ SD 同步 —— 实测 SPIFFS 已用 2.3MB 时
    //   全量复制到 SD 要写 2.3MB, 冷启动被拖到 60 秒。同步只在进空中传输页时做。
  }
  else            Serial.println("[SD] 未检测到卡 (插入后首次访问任一功能时会自动补齐)");

  wxCacheLoad();                 // ★ 2026-11-15: 载入上次的天气缓存
  // ★ 2026-11-18: 开机后让首页自动同步一次 (等 WiFi 连上后 loop 里生效)。
  g_wxAutoAt = millis() + 5000UL;
  wxHooksInstall();              // ★ 主界面综合组件的天气文本钩子
  g_wxRefreshMainHook = refreshMainWeather;

  // ★ 时区必须在**任何时间读取之前**设好:
  //   getLocalTime()/localtime() 都依赖 TZ; 之前只在 ntpBegin() 里设,
  //   而"开机没联网"时根本走不到那里 → 时间会按 UTC 显示 (差 8 小时)。
  applyTimeZone();

  // ---- 多语言字体注册 (中/日/韩/Emoji 混排, 逐字符自动兜底) ----
  fontsBegin();
  Serial.println("[字体] 多语言就绪 (中/日/韩/Emoji, 12/14/16/38px)");

  // ---- 电池 / 充电检测 ----
  //   GPIO35 用 11dB 衰减 (量程 ~3.3V) 才能覆盖分压后的 2.1V 满电电压;
  //   GPIO34 只用它做"是否 >1V"的粗略判断, 同样给 11dB。
  //   ★ 工厂模式下 batPinsBegin() 内部直接返回: 不配 ADC、不读引脚。
  // ★★ 2026-11-17 按需求: 开机**先读电池电压**, 再画首帧 ★★
  //   5s) → g_batHasData 一直是 false → 主界面首帧电压显示 "--"。
  //   现在 batBootSample() = 配引脚 + 强制采样 (含首口重试), 首帧就是真实电压。
  //   ★ 位置放在 fontsBegin() 之后: 万一真的亏电, enterLowBatterySleep() 的提示页
  //     要能正常排中文 (字体没注册的话那屏一个字都画不出来)。
  batBootSample();
  if (g_batHasData)
    Serial.printf("[电池] %.2fV  %u%%  %s%s%s\n", (double)g_batVoltage, (unsigned)g_batPercent,
                  g_charged ? "已充满 " : "", g_charging ? "充电中 " : "",
                  g_batLow ? "亏电" : "");

  // ★ 2026-11-10: 深睡唤醒 → 立刻在底部中间显示"正在唤醒", 直到正式刷屏
  const bool bootFromSleep = (esp_sleep_get_wakeup_cause() != ESP_SLEEP_WAKEUP_UNDEFINED);
  if (bootFromSleep) wakeHintDraw("正在唤醒…");

  // ★★ 歌词长句折行需要按**当前字体**测宽 (2026-10-19) ★★
  //   Lyric.h 不依赖字体库, 只保存一个函数指针; 这里用 FONT_CN (歌词用的就是它)
  //   注入。测量前先 styleText 切到该字体 —— 分页/折行都在绘制间隙调用, 无副作用。
  lyrSetMeasure([](const char* s) -> int {
    styleText(FONT_CN, C_INK(), C_PAPER());
    return (int)TidelUI.getStrWidth(s);
  });

  // 封面 4 灰度: LUT 帧数倍率在 greyRender4() 里设置 (×4, 实测最佳)

  // ★ 触摸基准: 优先用 NVS 里存过的 (省掉每次开机 ~600ms 的采样);
  //   首次、或"上次开机后按过 BOOT"时才真正校准并写回。
  pinMode(BOOT_KEY_PIN, INPUT_PULLUP);        // BOOT 键: 运行中按下 → 下次开机重校
  touchCalibInit();                          // 校准必须在生产者任务启动**之前**完成

  // ★★ 2026-10-26 按需求: FPC 空载/损坏检测 ★★
  //   正常触摸膜静息读数约 10~30; 若整档抬到 60 以上 (FPC 没接上/断了),
  //   阈值体系会整体失效 (三路一起误判"按下" → 按键全乱)。
  //   这里直接**停用触摸**, 只保留串口提示, 不再让坏数据影响 UI。
  {
    uint32_t s0 = 0, s1 = 0, s2 = 0;
    for (int i = 0; i < 12; i++) {
      s0 += touchRead(TOUCH_UP);
      s1 += touchRead(TOUCH_DN);
      s2 += touchRead(TOUCH_MI);
      delay(2);
    }
    const int v0 = (int)(s0 / 12), v1 = (int)(s1 / 12), v2 = (int)(s2 / 12);
    if (v0 > 60 || v1 > 60 || v2 > 60) {
      g_touchDisabled = true;
      Serial.printf("[触摸] ⚠ FPC 空载/异常 (读数 %d/%d/%d > 60) → 已停用触摸, 只保留串口\n",
                    v0, v1, v2);
    }
  }

  // ★ 触摸采样搬进独立任务 (Core0): 刷屏会把 LoopTask 卡住几百 ms ~ 几十秒,
  //   采样留在 loop 里必然丢键/误判长按。生产者只记账, 消费在 loop 里做。
  //   (音乐模式下音频解码/预读在 Core1, 与本任务互不抢占)
  if (!g_touchDisabled) touchProducerStart();
  else Serial.println("[触摸] 触摸已停用 (FPC 空载) → 不启动采样任务, 仅串口可用");

  // DarkMode 已由 prefsBegin() 从 NVS 读回 (g_darkMode 与 CTRL[CI_DARK] 同步),
  // 这里**不能**再覆盖它, 否则开机配色会退回浅色。
  g_focus = 0;

  // 顶部图标状态与设置页开关保持一致。
  //   ★ 这几个开关现在都是**从 NVS 读回**的 (prefsBegin 里: WiFi / BT / BLE),
  //     所以下面三行是幂等的"再同步一次", 不是初始值 —— 不要把它当成
  //     "开机默认全关" (2026-10-14 之前确实是全关, 蓝牙开关因此每次开机都丢)。
  g_wifiOn = CTRL[CI_WIFI].enabled;
  g_btOn   = CTRL[CI_BT].enabled;
  g_bleOn  = CTRL[CI_BLE].enabled;

  // ---- 时间与 RTC: 必须赶在 drawFull() 之前, 否则首帧显示的是占位时间 ----
  if (!g_rtcOk) rtcInit();          // 前面已提前读过就跳过 (避免重复几 ms 的三线通信)
  // ★ RTC 基准标记: 旧固件升级上来的机器没有这个键 → 仍按"本地时间"解释芯片里的值
  //   (实测这些机器的 DS1302 里本来就是本地时间), 首次真 SNTP 对时后按新基准回写。
  g_rtcBasisLocal = rtcBasisLoadLocal();
  if (g_rtcOk && !g_rtcBasisLocal) {
    Serial.println("[RTC] 无本地时间基准标记 → 先按本地时间解释 RTC, "
                   "首次 SNTP 对时后立即按新基准回写");
  }
  timeUpdate();       // 先从 RTC / 编译时间取一个可用时间
  Serial.printf("[时间] %04d-%02d-%02d %02d:%02d:%02d (来源: %s)\n",
                g_now.tm_year + 1900, g_now.tm_mon + 1, g_now.tm_mday,
                g_now.tm_hour, g_now.tm_min, g_now.tm_sec,
                g_timeValid ? (g_rtcOk ? "RTC(本地基准)" : "系统/兜底") : "无效");

  // ★★ 启动 LOGO 页 ★★
  //   ★ 2026-10-28 按需求: **只在非 deep-sleep 唤醒时显示**。
  //     · 定时唤醒的时钟模式走 clockModeRun() 在 setup 前段就 return, 到不了这里;
  //     · MID 触摸唤醒 = 深睡唤醒 (醒来是重启) → 这里跳过, 直接进主界面。
  {
    const esp_sleep_wakeup_cause_t wc = esp_sleep_get_wakeup_cause();
    const bool fromDeepSleep = (wc == ESP_SLEEP_WAKEUP_TOUCHPAD ||
                                wc == ESP_SLEEP_WAKEUP_TIMER    ||
                                wc == ESP_SLEEP_WAKEUP_EXT0     ||
                                wc == ESP_SLEEP_WAKEUP_EXT1);
    if (fromDeepSleep) {
      Serial.printf("[GUI] 深睡唤醒 (cause=%d) → 跳过启动页\n", (int)wc);
    } else if (bootTo != 0) {
      // ★ 2026-11-05: 软复位直达蓝牙页 → 不显示版本信息页, 直接进目标页
      Serial.println("[GUI] 软复位直达 → 跳过版本信息页");
    } else {
      showBootLogo();
    }
  }

  // ★ 2026-11-05: 软复位直达蓝牙页时**不画主界面** —— 否则会先全刷一次主界面
  //   (3.4s) 再刷蓝牙页, 用户会看到闪一下。直接进目标页。
  // ★ 2026-11-10: 深睡唤醒且上次在阅读 → 不画主界面, 直接进阅读
  //   (原来主界面全刷 3.4s, 再全刷一次阅读页, 用户要等近 7 秒)
  const bool willResumeRead = bootFromSleep && g_prefsReady &&
                              g_prefs.getBool("isReading", false);
  if (!willResumeRead && bootTo != BT_BOOT_TO_BTPAGE) {
    drawFull();                     // ★ 首帧全刷 (GatedDisplay 内部自动记下全刷耗时)

    // ---- ★ 刷新耗时实测: 首帧之后立刻做一次"内容不变"的局刷 ----
    //   刷的是状态栏那一条, 重画内容与首帧完全一致 → 屏幕上看不出变化, 纯测量。
    //   这样开机就有局刷实测值, 歌词提前量不必等第一次真实局刷才生效。
    refreshStatusBar();
    Serial.printf("[刷新] 实测耗时: 全刷 %u ms / 局刷 %u ms → 歌词提前量 %u ms "
                  "(兜底 3460/1230, 只在测量异常时才用)\n",
                  (unsigned)g_fullRefreshMs, (unsigned)g_partRefreshMs, (unsigned)g_lyrLeadMs);
  }

  // ---- ★ 开机自动回连 BLE 翻页器 ----
  //   必须在 WiFi 连接**之前**: 蓝牙栈需要 ~95KB 内部堆, WiFi 先起来会把它吃掉。
  //   时钟模式不会走到这里 (setup 前段 clockModeRun 直接 return)。
  // ★ 2026-11-05: BLE→经典 软复位后 → 跳过主界面停留, 直接进经典蓝牙页
  //   (btPageEnter 内部会初始化经典栈、读回连列表、开始 inquiry)
  if (bootTo == BT_BOOT_TO_BLEPAGE) {
    Serial.println("[开机] 复位目标=BLE 页 → 直接进入纯 BLE 连接页");
    btPageEnter(true);
  }
  if (bootTo == BT_BOOT_TO_BTPAGE) {
    // ★ 2026-11-05: 复位前是"音乐引导配对"流程 → 恢复标记,
    //   连接成功后 btPageTick 会直接进选歌页 (与复位前行为一致)
    if (bootMusic) {
      g_btReturnToMusic = true;
      Serial.println("[开机] 恢复音乐引导标记 → 连接成功后直接进选歌页");
    }
    Serial.println("[开机] 复位目标=蓝牙页 → 直接进入经典蓝牙页");
    btPageEnter(false);
  }

  autoBleReconnectBoot();

  // ---- 联网 + 对时: 放在首帧之后, 异步进行 (不拖慢开机) ----
  //   ★ 2026-10-28 按需求改为: **不再强制打开 WiFi**。只有设置页里 WiFi 是"开"
  //     的时候才连; 连上之后由 wifiNetTick() 自动跑一次"先 NTP、再检查更新、
  //     有新版本就进确认页"(见下面的 wifiNetTick 说明)。
  if (CTRL[CI_WIFI].enabled) {
    wifiConnectFromNvs();
    ntpBegin();       // configTime 只是注册 SNTP, 不阻塞
  }
  // OTA 页退出时用它把"进入前的页面"重绘回来
  otaSetHooks(otaRedrawTo, nullptr);

  Serial.println("[GUI] 主界面: 短按 UP/DN 切焦点, 长按跳行, MID 整屏重绘");
  Serial.println("[GUI] 长按 MID → 快捷设置页 (MID 切开关, 长按 MID / Exit 返回)");
  Serial.println("[GUI] DarkMode 开启后整屏反色");
  Serial.println("[GUI] 音量页: UP/DN 短按 ±1, 长按每 500ms 连发 ±1");
  Serial.println("[GUI] 音乐: 主界面光标停在「音乐」上按 MID → 选歌页");
  Serial.println("[GUI] 蓝牙页: 设置页光标停在 BT BR/EDR 上长按 MID 进入");

  // ★ 音频核心与持久化设置已在 setup 前段立起 (见上面的 g_a2dDataCb / ac::init /
  //   prefsBegin), 因为边框与配色要在第一帧就取到 NVS 里的值。

  // 工厂模式提示 (方便一眼确认固件是不是调试版)
  if (g_factoryMode) Serial.println("[电池] ★ FactoryMode 已开启: 不检测电池/充电引脚");

  // PSRAM (板载 ESP-PSRAM64, 8MB) 状态 —— 音频缓冲都放在这里。
  Serial.printf("[MEM] PSRAM 共 %u KB (空闲 %u KB) | 内部堆空闲 %u KB\n",
                (unsigned)(ESP.getPsramSize() / 1024),
                (unsigned)(ESP.getFreePsram() / 1024),
                (unsigned)(ESP.getFreeHeap() / 1024));

  // ★ 自动休眠的计时起点: 开机本身算一次"活动", 所以开机后至少 60s 才会睡
  sleepNoteInput();
  Serial.printf("[休眠] 无操作 %u 秒后进入休眠 (屏保: %s)\n",
                (unsigned)g_sleepTimeoutMin * 60u, SAVER_NAMES[g_saverType]);

  // ★ 开机断点续读: 上次休眠时 IsReading=true → 自动打开上次那本书
  if (willResumeRead) wakeHintDraw("正在恢复阅读…");
  readRestoreOnBoot();
}

void loop() {
  // ★ 消费者: 取空 Core0 上触摸生产者攒下的按键计数, 按次数执行 GUI 逻辑。
  //   (连发不再需要 loop 定时器 —— 生产者在长按保持期间就记好了计数)
  touchConsume();

  // ★★ 2026-10-28: 预休眠页 (屏上已经是真正的休眠画面, 但没关机) ★★
  //   这一段只保留"输入 + 超时"两件事, 其它 tick **一律不跑**:
  //     · musicFullTick / lyricTick / musicEndTick → 会把休眠画面刷成播放页/歌词;
  //     · refreshStatusBar / refreshTimeDisplay  → 会局刷掉时钟画面的角落;
  //     · btPageTick / popupTick / rtcCalWindowTick → 会画列表/弹窗;
  //     · bookTick → 阅读页会在 90s 后把屏幕断电 (画面还在, 但之后无法按键恢复)。
  //   注意 touchConsume() 必须留在上面: 触摸按键就是靠它派发到
  //   onShortPress/onLongPress → sleepAskCancelByInput() 来退出预休眠页的。
  if (sleepAskActive()) {
    bootKeyTick();      // BOOT 键 (触摸停用时它是唯一输入)
    ptKeyTick();        // 翻页器按键: 1s 判定
    ptRemoteTick();     // 翻页器按键 → 退出 (含再按一次拍照键)
    sleepAskTick();     // 60s 无输入 → 正式休眠 (不返回)
    delay(1);
    return;
  }

  // ---- 无线图标: 同步蓝牙配对状态, 并在"刚连上"时刷新一次状态栏 ----
  //   断开不主动刷新 (蓝牙页/配网页自己会重画), 避免多余刷屏。
  static bool lastBlePaired = false;
  static bool lastBtConn    = false;
  updateRadioLinkState();
  if ((g_blePaired && !lastBlePaired) || (g_btConnected && !lastBtConn)) {
    refreshStatusBar();
  }
  lastBlePaired = g_blePaired;
  lastBtConn    = g_btConnected;

  // ---- 电池: 采样 + 变化检测 + 状态栏补画 ----
  //   ★ 配网模式下 WiFi 射频开着: 分压读数会被干扰, 所以停采, 屏幕保持进入前的值。
  //   ★ 工厂模式下 batteryUpdate() 内部直接返回 (值已固定), 这里无需再判。
  if (g_screen != SCR_AP_SETUP) batteryUpdate();
  // ★ 2026-11-17: g_batLastMv < 0 = 电压还从没被 loop 刷上过屏 (开机没采到、5s 后
  //   才补采到) → 不受 30s 闸门限制, 拿到数据就立刻刷, 别让 "--" 挂半分钟。
  if (g_batNeedsPaint &&
      (g_batLastMv < 0 || (millis() - g_batPaintedAt >= BAT_PAINT_MIN_MS))) {
    g_batLastMv = (int16_t)(g_batVoltage * 1000.0f + 0.5f);
    // 所有页面的电池都在状态栏那一条里 → 统一局刷 (比整屏全刷快得多);
    // 播放页若正在等封面灰度刷新, refreshStatusBar() 内部会自己跳过。
    refreshStatusBar();
  }

  apTick();              // ★ 配网: 强制门户 DNS + 网页请求 + 扫描/连接轮询

  // ---- 时间: 刷新当前时间; NTP 每分钟自我检查 ----
  {
    const int lastMin = g_now.tm_min;
    const bool wasSynced = g_ntpSynced;
    timeUpdate();
    ntpTick();           // WiFi 开着才推进 SNTP (对时最快 10min 一次) / 定期回写 DS1302
    // ★ SNTP 刚对上 (或开机就发现 RTC 没电重置) → **立刻**回写 DS1302,
    //   不等 ntpTick 那 60 秒的节流, 也不等 10 分钟的例行回写。
    //   ★ 标定采样窗口内会被拒 (RTC 要自由走时) → 那时保留标志, 窗口一关立刻补写;
    //     关窗那一轮的顺序因此变成"先读到未修正的 RTC 端点, 再回写" —— 这正是
    //     采样需要的时序 (旧代码先写后读, 端点读数被抹平, 测出的 k 恒为 ~0)。
    if (g_rtcNeedSync && rtcWriteByNtpNow()) g_rtcNeedSync = false;   // NTP 触发 → 豁免闸门
    // 分钟变了 (或刚同步上) → 按**当前所在页面**刷新对应的时间显示。
    // ★★ 绝对不能用 drawFull(): 它画的是主界面! 之前在设置页遇到 NTP 刚同步
    //    (或跨分钟) 会把屏幕刷成主界面, 而 g_screen 仍是 SCR_SETTINGS,
    //    形成"显示与逻辑不一致"(屏幕像主界面、按键却按设置页走)。
    if (g_timeValid && (g_now.tm_min != lastMin || (!wasSynced && g_ntpSynced))) {
      refreshTimeDisplay();
    }
  }

  musicFullTick();       // 播放页停留满 3s → 按「封面灰度」档位重刷封面
  galFullTick();         // ★ 图库查看页: 预览出来后按「图库灰度」档位做整屏灰度
  musicTick();           // ★ 切歌的延迟起播: 信息局刷完成后 1s 到点就开播
  musicEndTick();        // ★ 播完 → 按「切歌设定」自动切歌
  lyricTick();           // ★ 歌词滚动 (全走局刷: 换页刷歌词区, 换句只刷竖条)
  bootKeyTick();         // ★ 运行中按 BOOT → 下次开机重新校准触摸基准
  btPageTick();          // 蓝牙设备页: 扫描轮转 + 连接结果 + 每 10s 刷新列表
  btBleTick();           // ★ BLE 翻页器: 发起链路 → 加密 → 原始订阅 (raw)
  ptKeyTick();           // ★ 翻页器按键: 1s 内没有第二次 → 判定为短按
  ptRemoteTick();        // ★ 翻页器按键 → 当前页面动作 (UP/DN/MID)
  btUpgradeTick();       // ★ 挂起的升级: BLE 本轮出结果后拆栈重建双模
  btMediaTick();         // A2DP 媒体通道没起来就重试 (推流必需)
  btPeerSaveTick();      // ★ 连上某设备 → 把地址落盘 (断连后主动回连要用)
  // ★ 2026-11-20: 音乐上下文里暂停自动回连 —— 原因与收益见 BtCore.h 的
  //   g_reconnPaused 说明 (音频任务 20KB + 回连抢内存会把内部堆压到 15KB)。
  btReconnectPause(musicCtxActive());
  btReconnectTick();     // ★ 未连接时主动回连上次的耳机 (耳机断开后往往不广播)
  btReconnDeadTick();    // ★ 2026-10-28: 回连彻底失败 → 翻页器模式下退回主界面并切 BLE
  btAvrcTick();          // ★ 耳机端按键 → 本机动作 (播放/暂停/切歌/音量)
  // ★★ 离开音乐页就"默认暂停"的兜底: 必须在 sleepTick() 之前跑 ——
  //    否则这一轮还会因为"正在出声"而把自动休眠推迟 (见 musicLeaveGuard 注释)。
  musicLeaveGuard();
  musicMemTick();       // ★ 音频 PSRAM 动态规划: 离开音乐模式立即释放预读/环缓

  // ★★ 2026-12-08 脱机误判修复 ★★
  //   A2DP 重建 / 编解码状态切换时 g_clsConn 会短暂变 false, 但链路没断。
  //   这里把"真掉线"定义为**连续 2 秒**都是 false; 刚连上 10 秒内也宽限。
  if (g_clsConn) {
    // 断开过再连上 (clsDownAt 非 0) 也要刷新"刚连上"的时刻
    if (!g_clsConnUpAt || g_clsConnDownAt) g_clsConnUpAt = millis() ? millis() : 1;
    g_clsConnDownAt = 0;
  } else if (!g_clsConnDownAt) {
    g_clsConnDownAt = millis() ? millis() : 1;
  }
  const bool clsReallyDown = g_clsConnDownAt &&
                             (millis() - g_clsConnDownAt > 2000UL) &&
                             !(g_clsConnUpAt && (millis() - g_clsConnUpAt < 10000UL));
  // ★ 2026-10-24 按需求: 在线模式下蓝牙断开 → 自动暂停 + 顶栏显示「脱机」
  if (!g_musicOffline && clsReallyDown && ac::isPlaying() && !ac::isPaused()) {
    g_playing = false;
    ac::setPaused(true);
    Serial.println("[音乐] 耳机已断开 (持续>2s) → 自动暂停 (顶栏显示「脱机」)");
    if (g_screen == SCR_MUSIC_PLAY || g_screen == SCR_LYRIC) refreshStatusBar();
  }
  musicPrecacheTick();  // ★ 曲库页空闲 → 预解码封面到 /Music/temp (切歌提速)
  bookTick();            // ★ 书库: 屏幕断电计时 (无操作超时关 EPD 电源)
  readTick();            // ★ 阅读: 索引构建进度 / 收尾
  sdTick();              // ★ SD 卡空闲断电 (降低平均功耗)
  rtcCalWindowTick();    // ★ RTC 标定窗口: 开窗/关窗/弹窗询问
  rtcCalTick();          // ★ RTC 常态修订: 自走 ≥3h 就重置锚点 (不写 RTC)
  // ★★ WiFi 连上后的联网任务: 先 NTP, 再检查更新, 有新版进确认页 ★★
  //   放在 wifiAutoTick 之前: 它只看"是否已连接", 不影响自动重连。
  wifiNetTick();
  wifiAutoTick();        // ★ WiFi 自动连接状态机 (扫描→匹配凭证→逐个尝试, 不阻塞)
  sleepTick();           // ★ 无操作自动休眠 (没有音乐在放 + 60s 无输入 → 时钟界面 + 深睡)
  sleepAskTick();        // ★ 2026-10-28: 休眠确认页 60s 到点 → 正式休眠

  // ★ 从 Moondrop Link 打开的蓝牙页: 连上 MOONDROP 后 1 秒自动退出回应用
  if (g_btAutoExitAt && (int32_t)(millis() - g_btAutoExitAt) >= 0) {
    g_btAutoExitAt = 0;
    if (g_screen == SCR_BT && g_clsConn) btPageExit();
  }
  // ★ 曲库扫描 (Core0 后台任务) 完成 → 继续切页/全刷
  musicScanTick();
  // ★ 弹窗: 5 秒后自动消失
  popupTick();
  // ★ MOONDROP 连接稳定后自动启动 SPP (避开连接过程的内存峰值)
  moondropAutoSppTick();
  // ★ MoonDrop Link: 解析 SPP 收到的 GAIA 帧; **数据变化**才局刷刷新页面
  //   (设备会持续发电量通知, 不能每帧都重绘 → 否则一直局刷)
  gaiaPoll();
  gaiaQueryTick();       // ★ 查询队列推进 (每条间隔 180ms, 给设备处理时间)
  // ★ 2026-12-11: 电量/ANC 变化 → 播放页/歌词页顶栏重绘 (耳机 HUD)
  //   只在数据真的变了才刷, 避免设备持续通知时反复局刷顶栏。
  {
    static int8_t sHudBL = -2, sHudBR = -2, sHudAnc = -2;
    if (g_gaiaBattL != sHudBL || g_gaiaBattR != sHudBR || g_gaiaAnc != sHudAnc) {
      sHudBL = g_gaiaBattL; sHudBR = g_gaiaBattR; sHudAnc = g_gaiaAnc;
      if (g_gaiaAnc >= 0) g_mdAnc = g_gaiaAnc;
      if (g_screen == SCR_MUSIC_PLAY || g_screen == SCR_LYRIC)
        drawTopBarStrip(drawMusicTopBar);
    }
  }
  if (g_screen == SCR_APP_MOONDROP) {
    static int8_t lastBL = -2, lastBR = -2, lastBC = -2;
    static int8_t lastGain = -2, lastAnc = -2, lastLed = -2;
    if (g_gaiaBattL != lastBL || g_gaiaBattR != lastBR || g_gaiaBattC != lastBC ||
        g_gaiaGain != lastGain || g_gaiaAnc != lastAnc || g_gaiaLed != lastLed) {
      lastBL = g_gaiaBattL; lastBR = g_gaiaBattR; lastBC = g_gaiaBattC;
      lastGain = g_gaiaGain; lastAnc = g_gaiaAnc; lastLed = g_gaiaLed;
      if (g_gaiaGain >= 0) g_mdGain = g_gaiaGain;
      if (g_gaiaAnc  >= 0) g_mdAnc  = g_gaiaAnc;
      if (g_gaiaLed  >= 0) g_mdLed  = g_gaiaLed;
      static unsigned long lastMdDraw = 0;
      if (millis() - lastMdDraw > 400) {
        lastMdDraw = millis();
        appMoonDropDraw(false);
      }
    }
  }
  // ★★ 固件更新 (OTA): 分片推进下载/写 flash ★★
  //   放 loop 最后: 每次最多读 32KB + 写 64KB (约 0.1~0.5s), 不长时间占住主循环,
  //   上面的触摸/蓝牙/时间 tick 都还能跑。
  luaTick();             // ★ 2026-11-04: Lua 脚本结束/出错的状态推进
  airTick();             // ★ 2026-11-05: 空中传输 Web 请求 + 页面刷新
  // ★ 2026-11-15: 天气自动刷新 —— **只在主界面**做 (天气页有自己的进入刷新);
  //   其它页面一律不请求, 免得听歌/阅读被 HTTPS 卡一下。
  if (g_screen == SCR_MAIN && !g_wxFetching &&
      WiFi.status() == WL_CONNECTED && g_wxAutoAt &&
      (int32_t)(millis() - g_wxAutoAt) >= 0) {
    wxFetch(false);
  }

  // ★ 2026-11-18: 天气新鲜度翻转 → 重绘首页天气行。
  //   数据 15 分钟有效; 过期后首页显示"【天气离线】" (天气页仍可看缓存)。
  {
    static bool s_wxFresh = false;
    const bool f = wxDataFresh();
    if (g_screen == SCR_MAIN) {
      if (f != s_wxFresh) { s_wxFresh = f; refreshMainWeather(); }
    } else {
      s_wxFresh = f;
    }
  }
  otaTick();
  delay(1);
}
