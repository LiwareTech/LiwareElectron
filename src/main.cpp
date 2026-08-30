// ============================================================
// Liware Electron Reader 2.9" T5D — 书库+阅读 固件 (v5)
// ------------------------------------------------------------
// 功能:
//   * 书库: microSD 文本扫描, 列表式/卡片式(可设置), 触摸导航,
//           按最近阅读排序(最近在前), 首尾循环
//   * 阅读: 350页RAM缓存窗口(重叠复用重建), 索引(大小+mtime指纹+
//           排版标签, 章节表内嵌索引文件, 打开零遍历秒开),
//           双核索引构建(Core0文件处理/Core1刷屏), 快速翻页(步长跳转),
//           目录, 重建, 字号(12/14/16)/字体/阅读偏好(LiwareSmartPrint)
//   * 进度: 每100页写DS1302 RAM / 每100页写EEPROM(含书名) / 刷缓存·退出·休眠写SD
//   * 省电: 缓存安全区内翻页不触碰SD; 越出安全区(前裕量10/后裕量20)才整窗重载
//   * 日志: /SystemFile/log/YYMMDD/YYMMDD_HH.log [Info][Error][Warning], SD故障时暂存SPIFFS
//   * 索引: .SystemBookData 缓存校验文件(MD5+排版参数), 命中则不重建索引
//   * 省电: 无操作m秒EPD断电, 按键唤醒; 自动休眠=时钟模式(UP-DN解锁)
//   * NTP:  RTC无效时自动连WiFi同步时间, 失败进入AP配网门户(180s)
//   * 便捷设置: 屏幕角度/断电时间/自动休眠/刷新频次/书库风格/时间同步/
//               快速翻页/目录/重建/字号/字体/阅读偏好/手动休眠/退出/关闭
//
// 硬件: ESP32-D0WDQ6-V3 (512KB RAM, 无PSRAM)
// 屏幕: 2.9寸黑白电子纸 (GDEW029T5D, UC8151D) 296x128
//       双屏支持: 编译时由 EPD_T5D_PANEL_VARIANT 选择 (0=老屏 1=新屏,
//       见 lib/GxEPD2/src/epd/GxEPD2_290_T5D.h 顶部或 platformio.ini build_flags)
// 触摸: UP=GPIO32, DN=GPIO27, MID=GPIO33
// SD卡: 1-bit SDIO (CLK=14, CMD=15, DAT0=2, CD=37)
// 电源: VCC=25 (SD卡电源, 高有效), EPD=26 (屏电源, 低有效)
// RTC:  DS1302 (RST=16, DAT=22, CLK=13)
// 电池: VBUS=34, BAT=35, CHG_STAT=36, FULL_STAT=38
// ============================================================

// ==================== 版本信息 ====================
// 屏幕型号选择 (编译时写死, 后期无需更改):
//   EPD_T5D_PANEL_VARIANT 定义于 lib/GxEPD2/src/epd/GxEPD2_290_T5D.h 顶部
//     (0 = 老屏 GDEW029T5D, 1 = 新屏 GDEW029T5D 新版),
//   也可用 platformio.ini 的 build_flags = -D EPD_T5D_PANEL_VARIANT=1 覆盖。

// LOGO页显示的TidelOS版本号 (修改版本时只需改这里)
const char* SystemVersion = "v1.0";

#include <Arduino.h>
#include <SD_MMC.h>
#include <EEPROM.h>
#include <SPIFFS.h>   // 内部暂存区: SD不可用时缓存日志/待写数据
#include <DS1302.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPClient.h>   // OTA: HTTP 下载
#include <Update.h>       // OTA: Arduino OTA 分区写入
#include <esp_http_client.h>  // OTA: 固件下载事件回调 (http明文免TLS开销)
#include <esp_https_ota.h>    // OTA: esp_https_ota 完整流程 (下载+写入+校验+设启动分区)
#include <esp_ota_ops.h>  // OTA: 运行分区检测
#include <time.h>
#include <esp_sleep.h>
#include <esp_task_wdt.h>
#include <mbedtls/sha256.h>   // ESP32 硬件SHA加速 (mbedtls 硬件驱动), 全书hash/文件去重
#include <vector>
#include <algorithm>
#include <cstring>
#include <map>
#include <GxEPD2_BW.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <LiwareSmartPrint.h>
#include <tjpgd.h>      // JPEG 流式解码 (elm-chan TJpgDec, Bodmer适配, 灰度输出)
#include <pngle.h>      // PNG 流式解码 (kikuchan, MIT; 自带 miniz)
#include <liwareTidelOS_image.h>   // 开机LOGO位图 (LiwareTechlogo3232 / LiwareTidelOSLogo_newStyle)
#include "Fonts.h"

// ==================== 引脚定义 ====================
#define EPD_CS      5
#define EPD_DC      21
#define EPD_RST     19
#define EPD_BUSY    4

#define SD_CLK      14
#define SD_CMD      15
#define SD_D0       2
#define SD_CD       37

#define VCC_PIN     25   // SD卡电源, 高电平有效
#define EPD_PIN     26   // 屏幕电源, 低电平有效

#define TOUCH_UP    32
#define TOUCH_DN    27
#define TOUCH_MI    33

#define VBUS_ADC_PIN 34
#define BAT_ADC_PIN  35
#define CHG_STAT_PIN 36
#define FULL_STAT_PIN 38

#define RTC_RST     16
#define RTC_DAT     22
#define RTC_CLK     13

// ==================== 屏幕与布局 ====================
#define SCREEN_W    296
#define SCREEN_H    128
#define ROTATION_NORMAL  3   // 0度
#define ROTATION_FLIPPED 1   // 180度

#define FILENAME_MAX_LEN 160   // FAT32 长文件名可达255字节, 需容纳完整文件名
#define CONTENT_TOP   18    // 书库/设置内容区起始Y
#define ROW_H         16
#define VISIBLE_LIST  6
#define CARD_H        26
#define CARD_GAP      4
#define VISIBLE_CARDS 3
#define HINT_Y        124

// 阅读区
#define READ_AREA_TOP    20   // 正文起始Y
#define READ_AREA_BOTTOM 112  // 正文结束Y (页码区从112开始)
#define TEXT_MARGIN_X    4
#define MAX_LINES_PER_PAGE 7
#define MAX_CHARS_PER_LINE 80

// ==================== 缓存窗口 ====================
#define WINDOW_SIZE     350   // 目标窗口页数 (前50后300, 可按堆情况降级)
#define WINDOW_BACK_RATIO 7   // 窗口= 1/7 前 + 6/7 后
#define PREFETCH_BACK_RATIO  5    // 前部余量 = cacheBack/5 (≈10页)
#define PREFETCH_FWD_RATIO   15   // 后部余量 = cacheForward/15 (≈20页)
#define CHAPTER_RANGE   1000  // 章节检测范围 ±1000页
#define MAX_CHAPTERS    300

// ==================== 缓存更新边界 ====================
// 窗口: 前1/7(≈50页) + 后6/7(≈300页), 共350页, 即 [基准-50, 基准+300]。
// 更新边界严格按上一次缓存基准(anchor)计算:
//   前端: anchor-40 (基准100页 → 翻到60页之前更新)
//   后端: anchor+280 (基准100页 → 翻到380页之后更新)
// 边界内的翻页绝不触碰SD(不开VCC); 越界才以当前页为基准整窗重载一次。

// ==================== EEPROM 布局 (512B) ====================
#define EEPROM_SIZE   512
#define EEPROM_LIBRARY_STYLE_ADDR 0
#define EEPROM_ROTATION_ADDR    1
#define EEPROM_SCREEN_OFF_ADDR  2
#define EEPROM_SLEEP_ADDR       3
#define EEPROM_REFRESH_ADDR     4
// addr5 打包阅读偏好: bit0=缩进 bit1=页码显示 bit2-3=状态栏模式
//                    bit4-5=字号索引 bit6-7=字体族索引 (0xFF=全默认)
#define EEPROM_PREFS_ADDR       5
#define EEPROM_PAGE_ADDR        6     // uint32 最近阅读页
#define EEPROM_BOOKFINGER_ADDR  10    // uint32 最近阅读书指纹
#define EEPROM_WIFI_START       22    // 5组 WiFi 凭据 5×64B
#define EEPROM_WIFI_MAGIC_ADDR  342   // uint16 0xAA55
#define EEPROM_WIFI_CRED_SIZE   64
#define EEPROM_WIFI_MAX         5
#define EEPROM_PICMODE_ADDR     344   // 图片显示模式: 0=抖动算法 1=4灰度 2=8灰度
#define EEPROM_SLEEPMODE_ADDR   345   // 休眠画面: 0=白屏 1=日历 2=封面 3=时钟
#define EEPROM_PICDENSITY_ADDR  346   // 图片浓度: 25/50/75/100/125 (%)
#define EEPROM_SDPEND_ADDR      348   // 进度待补写SD标志: 1=SD故障期间进度暂存EEPROM, 待SD恢复后写入
#define EEPROM_RESUME_STATE     350   // 休眠唤醒恢复: 上次uiState
#define EEPROM_RESUME_P1        351   // 休眠唤醒恢复: 参数1 (选中项/子菜单等)
#define EEPROM_RESUME_P2        352   // 休眠唤醒恢复: 参数2 (bit0=bookOpen, 其余=附加)
#define EEPROM_RESUME_MAGIC     353   // 恢复记录有效标志: 0x5A
#define EEPROM_SDPEND_NAME_ADDR 354   // 60B: 最近阅读/待补写 书名 (进度恢复按名兜底)
#define EEPROM_LOG_CLEAN_ADDR   418   // uint32: 日志周清理上次执行日 (2000-01-01起天数)
// OTA: 更新重启标志(1B: 0x5A=上次OTA完成并重启) / 更新前运行分区subtype(1B) / 跳过版本(8B)
#define EEPROM_OTA_PENDING_ADDR 427
#define EEPROM_OTA_PREV_ADDR    428
#define EEPROM_OTA_SKIP_ADDR    429
// WiFi 未连接定期提示: 上次提示日(uint32, ymdToDays; 0xFFFFFFFF=从未/0xFFFFFFFE=RTC无效已提示) / 下次开机必提示(1B)
#define EEPROM_WIFI_PROMPT_DAY_ADDR  430
#define EEPROM_WIFI_PROMPT_NEXT_ADDR 434
// OTA检查节流: 上次成功检查时间(uint32, 2000-01-01起分钟) / 上次"暂不更新"时间(uint32, 分钟; 0=无)
#define EEPROM_OTA_CHECK_TIME_ADDR   435
#define EEPROM_OTA_DEFER_TIME_ADDR   439
// 本机身份 (一次性写入, 标志位0x5A=已写入, 之后不再覆盖):
// 序列号 PID 形如 20260829A0001 (日期+随机字母+4位随机数), UID 形如 AEX1 (4位随机)
#define EEPROM_PID_FLAG_ADDR   440
#define EEPROM_PID_ADDR        441   // 16B
#define EEPROM_UID_FLAG_ADDR   457
#define EEPROM_UID_ADDR        458   // 5B

#define INDEX_DIR "/bookinfo"
#define LAST_PAGE_FILE "/bookinfo/LastPage.LiwareSysFile"
#define LAST_BOOK_FILE "/LastBook.LiwareSysFile"
#define READ_ORDER_FILE "/bookinfo/ReadOrder.LiwareSysFile"   // 最近阅读顺序: 文件名<TAB>序号

// ==================== 页码文件 (SPIFFS 主存储 + SD 副本, 支持全库书籍进度) ====================
// SPIFFS 页码文件: 每次打开/关闭/节流立即更新, 不依赖SD (深睡/换卡均不丢);
// SD 页码文件: SD 上电时双向同步, 同文件名保留保存较晚的那份;
// 换卡: SPIFFS 全部书名在卡上找不到 → 备份到 SD \SystemFile\SDFile\PagesFiles 后重建。
// 格式: [YY/MM/DD - HH:MM:SS]文件名|页码   (每行一本)
#define PAGES_FILE_SPIFFS   "/pages_all.txt"
#define PAGES_FILE_SD       "/Novels/PagesFiles/Pages.LiwareSystemFile"
#define PAGES_FILE_SDBACK   "/SystemFile/SDFile/PagesFiles/Pages.LiwareSystemFile"
#define PAGES_SPIFFS_SAVE_THRESHOLD 50    // 翻页节流: 每50页写一次SPIFFS (退出/休眠/缓存重载强制写)

// ==================== WiFi 凭据 (SPIFFS 全量 + EEPROM 最近5个) ====================
// SPIFFS 文件保存全部凭据 (上限 WIFI_CRED_MAX 条), EEPROM 只镜像最近5条用于快速启动;
// SD 卡 \SystemFile\SDFile\WiFi.liwareSysFile 出现时自动导入 (格式: SSID,密码)
#define WIFI_FILE_SPIFFS    "/wifi_creds.txt"
#define WIFI_FILE_SD        "/SystemFile/SDFile/WiFi.liwareSysFile"
#define WIFI_CRED_MAX       120

// ==================== 日志系统路径 ====================
// SD: /SystemFile/log/YYMMDD/YYMMDD_HH.log (每天一文件夹/每小时一文件; 出现[Error]复制到 ErrorData 同名)
// SPIFFS: /log_pending.txt (SD不可用时暂存, SD恢复后回写)
#define LOG_DIR          "/SystemFile/log"
#define LOG_ERROR_DIR    "/SystemFile/log/ErrorData"
#define LOG_PENDING_FILE "/log_pending.txt"
#define LOG_RAM_SIZE     2048

// 锁屏封面 SPIFFS 缓存 (显示封面不碰SD, 省电+稳定):
// bin = 原图字节, meta = "源文件名\t大小\tmtime\t扩展名"
#define COVER_CACHE_BIN  "/cover_cache.bin"
#define COVER_CACHE_META "/cover_cache.meta"
#define COVER_CACHE_MAX_SIZE (1024 * 1024)   // 仅缓存 <1MB 的封面

// 索引文件版本与布局标签:
// 索引按 (指纹, 字号, 缩进, 字体, 布局版本) 命名并内嵌布局标签校验,
// 排版参数改变后旧索引不会被误用, 从根上避免"换字体/字号后翻页错位、目录跳错"。
#define INDEX_MAGIC      0x4C494458   // "LIDX"
#define INDEX_HEADER_LEN 16            // magic(4) + totalPages(4) + chapterCount(4) + layoutTag(4)
// v3: 引入缺字映射 (——→--, ·→., 全角空格→空格, idxReadLineBuf统一处理),
//     映射改变字符宽度影响换行 → 旧索引(v2)全部失效, 首次打开各书自动重建
#define LAYOUT_VERSION   3

// ==================== 设置选项 ====================
const uint16_t SCREEN_OFF_OPTIONS[] = { 30, 45, 60, 90, 120 };
const uint16_t SLEEP_OPTIONS[] = { 1, 2, 5, 10, 30 };
#define SCREEN_OFF_COUNT 5
#define SLEEP_COUNT 5

// 刷新频次: 最大连续局部刷新次数 (列表/卡片/阅读)
struct RefreshProfile { uint8_t list, card, reading; };
const RefreshProfile REFRESH_PROFILES[] = {
  { 24, 24, 15 },   // 0 极速
  { 12, 6,  5 },    // 1 中档
  { 6,  3,  3 }     // 2 保守 (默认)
};
const char *REFRESH_NAMES[] = { "极速", "中档", "保守" };
#define REFRESH_COUNT 3

const uint16_t QUICK_STEPS[] = { 5, 10, 15, 50, 100, 300, 500 };
#define QUICK_STEPS_COUNT 7
const char *FONT_SIZE_NAMES[] = { "12", "14", "16" };
const char *FONT_FAMILY_NAMES[] = { "默认字体", "思源黑体", "Montserrat" };

// ==================== 设置条目 ====================
enum SettingEntry {
  SET_ANGLE = 0, SET_SCREEN_OFF, SET_SLEEP, SET_REFRESH, SET_SYNC_TIME,
  SET_LIBRARYSTYLE, SET_BACK_LIBRARY, SET_DELETE_BOOK, SET_QUICKPAGE, SET_TOC,
  SET_REBUILD, SET_FONTSIZE, SET_FONTFAMILY, SET_PREFS, SET_SLEEPDISPLAY,
  SET_MANUAL_SLEEP, SET_EXIT, SET_CLOSE, SET_HOME, SET_OTA_CHECK,
  SET_ABOUT, SET_IMPORT
};
#define SETTINGS_LIBRARY_COUNT 16   // 书库模式: 0..7 + 14..21 (含退回到主界面/检查更新/关于本机/导入文件)
#define SETTINGS_READING_COUNT 21   // 阅读模式隐藏"返回到书库", 可见项 = 22-1

// 子菜单类型
enum SubMenuKind {
  SUB_ANGLE, SUB_SCREEN_OFF, SUB_SLEEP, SUB_REFRESH, SUB_LIBRARYSTYLE,
  SUB_QUICKPAGE, SUB_TOC, SUB_REBUILD, SUB_FONTSIZE, SUB_FONTFAMILY, SUB_PREFS,
  SUB_PICMODE, SUB_SLEEPDISPLAY, SUB_PICALGO, SUB_PICDENSITY, SUB_PICCONTRAST
};
enum PrefItem { PREF_INDENT, PREF_PAGENUM, PREF_TOPBAR };

// ==================== 触摸参数 ====================
#define LONG_PRESS_TIME   2500
#define SHORT_PRESS_INTERVAL 250
#define LONG_CLEAR_INTERVAL  300
#define EMA_ALPHA        0.3f
#define DEBOUNCE_CNT     3
#define SAMPLE_PERIOD_MS 2

// ==================== 全局: 设置 ====================
short libraryStyle = 0;
bool rotationInverted = false;
uint8_t screenOffIdx = 2;
uint8_t sleepIdx = 2;
uint8_t refreshIdx = 2;
uint8_t fontSizeIdx = 1;      // 12/14/16
uint8_t fontFamilyIdx = 0;    // 默认/思源/Montserrat
bool prefIndent = true;       // 首行缩进
bool prefPageNum = true;      // 页码显示
uint8_t prefTopBar = 0;       // 0=书名+电压+时间 1=章节名+电压+时间 2=电压+时间
bool layoutDirty = false;     // 排版设置变更待重建索引


bool usbPresent = false;      // USB电源插入标志

// ==================== 全局: 单词 (词库/背诵/跳转) ====================
// .liwarewords 二进制词库 (规范见项目文档):
//   16B头('LWRD'+ver+reserved+TotalWords BE+DataStartOffset BE) + 索引表(TotalWords×u32 BE)
//   + 数据区(每条6行: 6×[u16 BE长度+UTF-8文本])
// 掌握状态文件: /wordinfo/<词库名>.lwstate (12B头 'LWST'+ver+total+mastered冗余 + 待掌握位图)
// 目录约定: 小说在 /Novels, 词库在 /Words (开机Core0后台任务自动从根目录剪贴整理)
#define NOVEL_DIR         "/Novels"        // 小说文件目录
#define WORD_LIB_DIR      "/Words"         // 词库文件目录
#define WORD_DIR          "/wordinfo"      // 掌握状态/学习设置目录
#define WORD_ACTIVE_FILE  "/wordinfo/Active.LiwareSysFile"   // "开始学习"词库名 (类似图库封面文件)
#define NOTCOPY_FILE      "/SystemFile/SDFile/NotCopyFIle.LiwareSystemFile"  // 重复文件记录 (SHA256相同)
#define WORD_MAX_WORDS      8192
#define WORD_LINE_MAX       256
#define EEPROM_WORD_SORT_ADDR      422   // 词库排序: 0=按文件顺序 1=按字母顺序 2=乱序
#define EEPROM_WORD_LASTVISIT_ADDR 423   // uint32: 上次进入单词页时间 (2000-01-01 起分钟)

struct WordBookEntry {
  char filename[FILENAME_MAX_LEN];
  uint32_t totalWords;     // 总词数 (损坏=0)
  uint16_t mastered;       // 已掌握数 (无状态文件=0)
  bool started;            // 状态文件存在 (背过至少一次)
};
std::vector<WordBookEntry> wordBooks;
int wordSel = 0;
int wordScroll = 0;

// 当前打开的词库
String wordFileName = "";        // 词库文件名 (含扩展名)
uint32_t wordTotal = 0;
uint32_t wordDataStart = 0;      // 数据区起始偏移
uint32_t *wordIdx = nullptr;     // 索引表: 相对数据区偏移 (原序号)
uint16_t *wordOrder = nullptr;   // 显示顺序: 位置 -> 原序号
uint8_t  *wordFirst = nullptr;   // 字母排序: 按显示顺序的首字母 (仅排序1)
uint8_t  *wordWeak = nullptr;    // 待掌握位图 (原序号, 1=待掌握)
uint8_t  *wordWeakNew = nullptr; // 本次背诵标记 (原序号)
uint32_t wordPos = 0;            // 当前词位置 (显示顺序)

// 单词记录缓存 (与小说页缓存同理: 翻页不触碰SD, 越窗才整窗重载)
struct WordCacheEntry {
  bool valid;
  char line[6][WORD_LINE_MAX];
  uint16_t lineLen[6];
};
WordCacheEntry *wordCache = nullptr;   // 缓存数组 (堆)
int wordCacheSize = 0;                 // 实际缓存条目数 (32→8 降级)
uint32_t wordCacheStart = 0;           // 缓存窗口起始显示位置
bool wordCacheValid = false;           // 窗口有效
bool wordOpen = false;
bool wordDictate = false;        // 背诵模式
bool wordRevealed = false;       // 本词已露出
uint8_t wordSort = 0;            // 0=按文件顺序 1=按字母顺序 2=乱序
uint32_t wordLastVisit = 0;      // 上次进入单词页 (分钟, EEPROM持久)
char wordActiveName[FILENAME_MAX_LEN] = "";  // "开始学习"词库名 (缓存)
uint32_t wordActiveMastered = 0, wordActiveTotal = 0;   // 主界面进度缓存
char wordNag[24] = "";           // 催学习文案 (空=不显示)
bool wordInfoDirty = true;       // 主界面单词信息需刷新

// 跳转至 (字母三分查找)
bool jumpActive = false;         // 跳转预览中 (保留/返回提示)
bool jumpFirstLevel = true;      // 第一级: 固定三块 a~k/h~s/t~z
uint32_t jumpFromPos = 0;        // 跳转前位置 (长按MID返回用)
int jumpLo = 0, jumpHi = 25;     // 当前字母范围 (0=a)

// 词库便捷设置
int wordSetSel = 0;
int wordSubKind = 0;             // 0=主列表 1=排序 2=开始学习 3=背诵模式
int wordSubSel = 0;
bool wordSetFromRead = false;    // 从单词页进入设置

// 核对页
int wordReviewPage = 0;

// 单词记录静态缓冲 (6行)
char wordLine[6][WORD_LINE_MAX];
uint16_t wordLineLen[6];

// ===== 开机文件整理任务 (Core0, 根目录 → /Novels /Words 剪贴) =====
// 主进程(Core1)在任务运行期间不触碰SD (与双核索引构建同样的隔离约定)
volatile bool sdFileMoveRunning = false;   // 整理任务进行中
volatile bool sdFileMoveDone = false;      // 整理完成 (loop 收尾: 断电+重扫)
volatile bool sdFileMoveHadWork = false;   // 期间发生过剪贴/删除/记录 (需要重扫列表)

// 当前屏幕旋转: 跟随系统"屏幕角度"设置 (0度=3, 180度=1)
// 休眠/解锁/时钟/图片页面统一走这里, 不再固定某个方向
int currentRotation() { return rotationInverted ? ROTATION_FLIPPED : ROTATION_NORMAL; }

// ==================== 全局: 书库 ====================
struct BookEntry { char filename[FILENAME_MAX_LEN]; uint32_t fileSize; uint32_t readSeq; };
std::vector<BookEntry> books;
std::map<String, uint32_t> readOrder;   // 文件名 -> 最近阅读序号 (越大越新)
int selectedIndex = 0;
int scrollOffset = 0;
uint8_t navStepCount = 0;

enum SdState { SD_OK, SD_MISSING, SD_FAIL };
SdState sdState = SD_MISSING;
bool sdPowerEnabled = false;
unsigned long sdRetryAt = 0;   // SD_FAIL 后自动重试的时间点 (loop 中周期重试, 不锁死)
bool sdFailDuringReading = false;   // 阅读中SD读取失败: 停止重试, 等待缓存读完再提示重置

float batteryVoltage = 0.0;
char chargeStatus[16] = "";

// ==================== 全局: UI 状态 ====================
enum UiState {
  UI_HOME, UI_LIBRARY, UI_SETTINGS, UI_SUBMENU,
  UI_READING, UI_QUICK_JUMP, UI_QUICK_PAGE, UI_TOC, UI_SUBSUB, UI_NTP,
  UI_INDEXING, UI_UNLOCK, UI_PICTURES, UI_PIC_VIEW,
  UI_SDFAIL,       // 阅读中SD故障且缓存已读完: 提示"按下MID重置"
  UI_SDFLUSHFAIL,  // 开机发现未保存进度且SD仍不可用: 提示手动RST, MID关闭
  UI_WORD_LIBRARY, // 词库列表
  UI_WORD_READING, // 单词学习页 (普通/背诵)
  UI_WORD_JUMP,    // 跳转至 (字母三分查找)
  UI_WORD_SETTINGS,// 词库便捷设置
  UI_WORD_REVIEW,  // 背诵核对页
  // ===== OTA 在线更新 =====
  UI_OTA_PROMPT,    // 发现新更新弹窗 (现在更新/手机推送/暂不更新/跳过该版本)
  UI_OTA_DOWNLOAD,  // 更新下载进度页
  UI_OTA_PUSH,      // 手机推送: 等待局域网固件上传 (显示本机IP+指引)
  UI_OTA_RESULT,    // 更新成功/失败弹窗
  UI_OTA_FAIL,      // 更新失败报错弹窗 (重新尝试/退出更新)
  // ===== WiFi 未连接定期提示 =====
  UI_WIFI_PROMPT,   // 每5天弹窗: 连接WiFi(配网)/不连接/下次开机提示
  // ===== 文件导入 / 关于本机 =====
  UI_IMPORT,        // 局域网网页导入文件 (等待页/进度页)
  UI_ABOUT          // 关于本机 (序列号/版本/SD容量/MAC/UID)
};
UiState uiState = UI_HOME;
int settingsSel = 0;
int settingsScroll = 0;
SubMenuKind subMenuKind = SUB_ANGLE;
int subSel = 0;
PrefItem prefItem = PREF_INDENT;
int subSubSel = 0;

// 主界面 (UI_HOME): 2行3列控件, UP/DN循环切换, MID进入
#define HOME_NAMES_COUNT 6
const char *HOME_NAMES[HOME_NAMES_COUNT] = { "阅读", "图库", "单词", "天气", "游戏", "设置" };
int homeSel = 0;

bool lowBatteryShutdown = false;   // 低电压(<3.4V)休眠: 休眠页底部弹窗提示
bool coldBoot = false;             // 冷启动(上电/复位): 显示LOGO

bool epdPowered = false;
unsigned long lastInteraction = 0;
unsigned long lastBatteryDraw = 0;

// 时钟/解锁 (深度睡眠唤醒)
#define TOUCH_WAKE_THRESHOLD 10     // MID触摸唤醒阈值初始值 (校准后按基线更新)
int touchWakeThreshold = TOUCH_WAKE_THRESHOLD;   // 实际唤醒阈值 (calibrateTouch 校准)
#define UNLOCK_TIMEOUT_MS 60000UL   // (已废弃) 解锁超时现跟随"屏幕断电时间"设置
#define UNLOCK_MAX_ERRORS 5         // 解锁错误上限, 超过回时钟模式
unsigned long unlockStartTime = 0;  // 解锁会话开始时间
uint8_t unlockErrors = 0;           // 解锁错误计数
bool unlockWaitUP = false;          // 解锁序列: 已按UP等待DN

// ==================== 全局: 阅读 ====================
struct BookInfo {
  char filename[FILENAME_MAX_LEN];
  uint32_t fileSize;
  uint32_t mtime;
  uint32_t fingerprint;   // 进度匹配用: 内容hash64截断 (内容不变则永远稳定)
  uint64_t fileHash;      // 全文内容 FNV-1a 64 (索引命名用, 文件不变则永远命中)
  uint32_t totalPages;
  uint32_t currentPage;
};
BookInfo book;
bool bookOpen = false;

struct CachedPage {
  char lines[MAX_LINES_PER_PAGE][MAX_CHARS_PER_LINE];
  uint8_t lineCount;
};
CachedPage *pageCache = nullptr;
int windowSize = 0;             // 实际分配的窗口页数
uint32_t cacheStart = 0;        // 窗口内第一页
uint32_t cacheEnd = 0;          // 窗口内最后一页(含)
bool cacheValid = false;
uint32_t lastCacheAnchor = 0;   // 上次缓存基准页 (窗口=[anchor-50, anchor+300];
                                // 翻到 anchor-40 之前 或 anchor+280 之后 → 整窗重载)

struct Chapter { uint32_t page; char title[64]; };
std::vector<Chapter> chapters;
int tocSel = 0;
int tocScroll = 0;

uint8_t quickStepIdx = 2;       // 默认15页
bool quickJumpActive = false;   // 快速翻页跳转阶段
int quickPageScroll = 0;        // 步长选择滚动起点

// ===== 删除本书确认序列 (UP→DN, 10s超时; 状态机在 loop 中驱动, 不阻塞触摸采样) =====
bool deleteConfirmPending = false;
bool deleteConfirmGotUP = false;
unsigned long deleteConfirmDeadline = 0;
String deleteConfirmName;       // 待删除的书名

void flushPendingSdSave();

// ==================== 全局: 图片浏览 ====================
#define PIC_DIR "/picture"
#define COVER_FILE "/bookinfo/CoverName.LiwareSysFile"   // 封面图片文件名记录
std::vector<String> picFiles;      // /picture 下的图片文件名
std::vector<uint32_t> picSizes;    // 对应文件大小
int picSel = 0;                    // 列表选中项
int picScroll = 0;
uint8_t picMode = 0;               // 0=抖动算法(黑白FS) 1=4灰度(硬件4G) 2=8灰度(硬件8G)
// 大块缓冲放堆 (静态DRAM有限): picGray=缩放后灰度, picOut=1bpp位图
uint8_t *picGray = nullptr;
uint8_t *picOut = nullptr;
uint8_t *picGray2 = nullptr;       // 面板坐标 2bpp 打包 (4G): 128*296/4
uint8_t *picPlane = nullptr;       // 面板坐标 1bpp 双平面 (8G): 128*296/8 * 2
int picSW = 0, picSH = 0;          // 当前解码源尺寸
int picOx = 0, picOy = 0;          // 等比缩放后在目标缓冲中的偏移
int picSx = SCREEN_W, picSy = SCREEN_H;   // 等比缩放后的目标尺寸
int picRotation = 0;             // 图片默认旋转角度 (0/90/180/270, 顺时针°);
                                   // 初始方向跟随系统"屏幕角度"设置 (设置180度时图片同步转180°,
                                   // 保证翻转屏幕后图片仍然正向); 旋转以原始文件为基准:
                                   // 仅改角度, 重解码时按角度旋转原像素
// TJpgDec: 解码器 + 工作池 + 灰度输出块
static JDEC tjJd;
uint8_t *tjPool = nullptr;         // TJPGD_WORKSPACE_SIZE 工作池
uint8_t *tjOut = nullptr;          // 16x16 灰度输出块 (256B)
uint8_t sleepDisplayMode = 3;      // 休眠画面模式: 0=白屏 1=日历 2=封面 3=时钟
uint8_t picDensity = 100;          // 浓度(驱动时间): 25/50/75/100/125%, 越小整屏越白
uint8_t picContrast = 100;         // 差异化对比: 25/50/100/150/175/200%, 越大灰度梯度越大
String coverName = "";             // 当前锁屏封面文件名 (空=无)


// 内存灰度画布: 让 u8g2Fonts 把解锁提示栏文字画进 picGray (0=黑 255=白),
// 使"封面图片+提示栏"在同一次全刷里完成, 不再先刷图再局刷小栏
class GrayCanvas : public Adafruit_GFX {
public:
  GrayCanvas() : Adafruit_GFX(SCREEN_W, SCREEN_H) {}
  void drawPixel(int16_t x, int16_t y, uint16_t color) override {
    if (x < 0 || x >= SCREEN_W || y < 0 || y >= SCREEN_H) return;
    picGray[y * SCREEN_W + x] = (color == 0) ? 0 : 255;
  }
};
static GrayCanvas grayCanvas;
void drawUnlockHintBarToGray();   // 定义见休眠画面区

// ===== 双核分片索引构建 =====
// 说明: v5 起改为双核 — Core0 专职构建任务(只访问SD/内存, 不碰EPD),
// Core1 的 loop() 并行刷新进度条并收尾。此前单核方案中 EPD 局刷
// (~1s/次) 阻塞构建, 大文件被拖慢到分钟级; 更早的Core0任务方案因
// 双核同时触碰EPD/堆导致花屏, 本设计严格隔离: EPD只在Core1, SD只在Core0。
// 索引文件格式 (v2):
//   头部16B: magic(4) totalPages(4) chapterCount(4) layoutTag(4)
//   正文:    totalPages × 5B (页起始物理偏移 u32 + 页内显示行偏移 u8)
//   尾部:    chapterCount × (页号 u32 + 标题长 u8 + 标题字节)
// 章节表随索引持久化, 打开书籍时直接读入, 不再遍历正文文件。
volatile bool indexRunning = false;        // 构建进行中
volatile bool indexFinished = false;       // 构建完成 (Core0→Core1 交接标志)
volatile bool indexOk = false;             // 构建结果
volatile uint32_t indexTotalBytes = 0;     // 文件总字节 (Core0写, Core1读)
volatile uint32_t indexDoneBytes = 0;      // 已处理字节
String pendingOpenFilename;                // 构建中的文件名
uint32_t pendingOpenPage = 0;              // 章节范围中心(起始页)
TaskHandle_t indexTaskHandle = nullptr;    // Core0 构建任务句柄

File idxFileIn;                   // 文本输入文件
File idxFileOut;                  // 索引输出文件
uint32_t idxLinesInPage = 0;
bool idxFirstLineInPage = true;
uint32_t idxPageStartOffset = 0;
uint8_t idxStartLineOffset = 0;
uint32_t idxTotalPages = 0;
uint32_t idxLastReport = 0;
char idxReadBuf[256];             // 块读取缓冲

uint32_t lastRtcSavePage = 0xFFFFFFFF;    // RTCRAM 进度节流 (每100页写一次)
uint32_t lastEepromSavePage = 0xFFFFFFFF;
uint32_t lastSdSavePage = 0xFFFFFFFF;

// ==================== 全局: WiFi / NTP ====================
struct WiFiCredential { char ssid[33]; char password[33]; bool valid; };
WiFiCredential credentials[WIFI_CRED_MAX];   // 全量凭据 (SPIFFS 持久, EEPROM 镜像最近5条)
int wifiCredCount = 0;                        // 有效凭据数
WebServer server(80);
DNSServer dnsServer;
String cachedScanJson = "[]";
bool apMode = false;
unsigned long apStartTime = 0;
#define AP_SSID "Liware Neutron Gen1"
#define CONFIG_PORTAL_TIMEOUT 180000UL
const char *ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 8 * 3600;
const int daylightOffset_sec = 0;

// ==================== 全局: OTA 在线更新 ====================
// 版本检查/日志走 https (量小), 固件下载走 http 明文 (无TLS开销, 实测快且稳定)
#define OTA_BASE_URL "https://electron.liware.top/software/Lite"
#define OTA_FW_URL_HTTP "http://electron.liware.top/software/Lite"
// liware.top 服务器根证书 (Let's Encrypt YE2; http下载时用不到, 预留https切换)
const char* otaRootCa = \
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
char otaNewVersion[16] = "";      // 最新版本号 (如 "v1.0")
char otaLog[256] = "";            // 更新日志文本
int otaSel = 0;                   // 提示弹窗按钮选择 (0=现在更新 1=手机推送 2=暂不更新 3=跳过该版本)
int otaFailSel = 0;               // 失败报错弹窗按钮 (0=重新尝试 1=退出更新)
bool otaFound = false;            // 开机检查发现新版本 (待弹窗)
bool otaResultOk = false;         // 更新结果: true=成功 false=失败
volatile uint32_t otaDoneBytes = 0;    // 下载进度 (HttpsOTA事件回调写, Core0进度任务读)
volatile uint32_t otaTotalBytes = 0;
volatile uint32_t otaSpeedBps = 0;     // 下载速度 字节/秒
volatile bool otaDownloading = false;  // 更新进行中 (loop挂起, 进度由Core0任务刷新)
bool otaNetDownload = false;      // true=网络下载模式 (HttpsOTAUpdate), 用于30s停滞检测
char otaRemoteSha[65] = "";            // 远程固件SHA256 (hex, SD卡本地更新校验用)
volatile bool otaPushReceiving = false;  // 手机推送: 正在接收固件上传 (true=显示进度页)
static TaskHandle_t otaDlTaskHandle = nullptr;   // Core1 网络下载任务句柄
static TaskHandle_t otaUiTaskHandle = nullptr;   // Core0 进度刷新任务句柄 (定期局刷)
static volatile bool otaDlFinished = false;      // 更新任务已结束 (结果见 otaDlResult)
static volatile bool otaDlResult = false;        // 更新结果: true=成功 false=失败
static esp_ota_handle_t otaHandle = 0;           // OTA写入句柄 (手动分区写, 失败时abort)
static volatile char otaFailReason[96] = "";     // 失败原因 (结果页显示)
// 手机推送 (WebServer 上传): 16KB堆缓冲积累后批量写入OTA分区 (与下载同款预擦除流水线)
static uint8_t* otaPushBuf = nullptr;            // 上传缓冲 (堆 16KB)
static uint32_t otaPushBufLen = 0;               // 缓冲内已积累字节
static uint32_t otaPushErased = 0;               // 已擦除上界 (分区内偏移)
static const esp_partition_t* otaPushPart = nullptr;   // 推送目标OTA分区

// ==================== 本机身份 (序列号 PID / UID) ====================
// PID = 本机序列号 (每台设备出厂烧录时显式指定, 同型号设备各不相同);
// UID = 设备型号标识 (同一类型的设备 UID 相同)。
// 开机时将上述常量持久化写入 EEPROM (标志位 0x5A 确保只写入一次,
// 之后固件升级/常量变更均不覆盖, 设备身份保持稳定)。
#define DEVICE_PID "20260829A0001"
#define DEVICE_UID "AEX1"
char devicePid[17] = "";    // 序列号 (EEPROM 持久化值)
char deviceUid[6] = "";     // UID (EEPROM 持久化值)

// ==================== 导入文件 (局域网网页推送) ====================
// 网页: http://<本机IP>/tools/sync → 上传 .txt/.md/.csv(→/Novels)、图片(→/picture)、
// .liwarewords(→/Words); 接收期间 Core0 任务刷进度条 (与OTA推送同模式)
volatile bool importActive = false;       // 导入服务运行中
volatile bool importReceiving = false;    // 正在接收文件 (true=显示进度页)
uint32_t importDoneBytes = 0;             // 当前文件已接收字节
uint32_t importTotalBytes = 0;            // 当前文件总字节
char importFileName[FILENAME_MAX_LEN] = "";  // 当前接收文件名
volatile bool importFileOk = false;       // 当前文件接收结果
char importLastMsg[64] = "";              // 最近一次传输结果 (等待页显示)
uint32_t importFileCount = 0;             // 本次会话成功文件数
File importFile;                          // 正在写入的目标文件
static TaskHandle_t importUiTaskHandle = nullptr;   // Core0 进度刷新任务

// ==================== 关于本机 (SD容量缓存) ====================
uint64_t aboutSdTotal = 0;    // SD 总容量 (字节)
uint64_t aboutSdUsed = 0;     // SD 已用容量 (字节)

// ==================== WiFi 未连接定期提示 ====================
// 开机时若未连接WiFi, 每5天弹窗提醒 (连接WiFi→配网流程 / 不连接 / 下次开机提示)
#define WIFI_PROMPT_INTERVAL_DAYS 5
int wifiPromptSel = 0;            // 弹窗选项 (0=连接Wi-Fi 1=不连接Wi-Fi 2=下次开机时提示我)

// ==================== OTA 检查频率控制 ====================
// 检查频率: 距上次成功检查 >= 12小时 (半天) 才再次检查 (开机检查同样受限, RTC无效时不限);
// "暂不更新"后 24小时内不弹更新窗口; "跳过该版本"直到版本号变化前不再提示 (EEPROM_OTA_SKIP_ADDR)。
#define OTA_CHECK_INTERVAL_MIN  (12 * 60)   // 半天 = 720 分钟
#define OTA_DEFER_WINDOW_MIN    (24 * 60)   // 暂不更新后 24 小时 = 1440 分钟

// 当前时间 (2000-01-01 起分钟数); RTC无效返回 0
int ymdToDays(int y, int m, int d);   // 前置声明 (定义见 日志系统区)
Time readRtcTime();                   // 前置声明 (定义见 RTC 操作区)
uint32_t nowMinutes() {
  Time t = readRtcTime();
  if (t.yr >= 2024 && t.yr <= 2099 && t.hr <= 23 && t.min <= 59)
    return (uint32_t)ymdToDays(t.yr, t.mon, t.date) * 1440 + t.hr * 60 + t.min;
  return 0;
}

// 距上次"暂不更新"是否已超过24小时 (返回 true=可以弹更新窗口)
bool otaDeferWindowPassed() {
  uint32_t defer = 0;
  EEPROM.get(EEPROM_OTA_DEFER_TIME_ADDR, defer);
  if (defer == 0) return true;              // 从未选过暂不更新
  uint32_t now = nowMinutes();
  if (now == 0) return true;                // RTC无效: 不拦截
  return ((int32_t)(now - defer) >= OTA_DEFER_WINDOW_MIN);
}

// 是否已到下次检查时间 (距上次成功检查 >= 12小时; RTC无效/从未检查 → 允许检查)
bool otaCheckDue() {
  uint32_t lastCheck = 0;
  EEPROM.get(EEPROM_OTA_CHECK_TIME_ADDR, lastCheck);
  uint32_t now = nowMinutes();
  if (now == 0 || lastCheck == 0) return true;
  return ((int32_t)(now - lastCheck) >= OTA_CHECK_INTERVAL_MIN);
}

DS1302 rtc(RTC_RST, RTC_DAT, RTC_CLK);

// ==================== RTC 操作 (参考 schedule/Neutron_EPDClock_V2.cpp) ====================
// 该时钟固件走时准确的三个关键点, 此处一并移植:
//   1) 开启涓流充电 (DS1302 寄存器0x08, 写命令0x90): 后备电源持续充电,
//      主电源波动/瞬间跌落时振荡器不断摆, 时间不丢不走偏;
//   2) 每次读取前清除 Clock Halt 位 (rtc.halt(false)), 保证振荡器在走;
//   3) 写入带延时与回读验证, 且验证跳过秒数避免误判。

// DS1302 单寄存器写 (位操作, 用于库未封装的寄存器如涓流充电 0x08)
void ds1302_write(uint8_t addr, uint8_t data) {
  digitalWrite(RTC_RST, LOW);
  delayMicroseconds(2);
  digitalWrite(RTC_CLK, LOW);
  digitalWrite(RTC_RST, HIGH);
  delayMicroseconds(2);
  for (int i = 0; i < 8; i++) {
    digitalWrite(RTC_DAT, (addr >> i) & 1);
    digitalWrite(RTC_CLK, HIGH);
    delayMicroseconds(1);
    digitalWrite(RTC_CLK, LOW);
    delayMicroseconds(1);
  }
  for (int i = 0; i < 8; i++) {
    digitalWrite(RTC_DAT, (data >> i) & 1);
    digitalWrite(RTC_CLK, HIGH);
    delayMicroseconds(1);
    digitalWrite(RTC_CLK, LOW);
    delayMicroseconds(1);
  }
  digitalWrite(RTC_RST, LOW);
}

// 读取RTC时间: 先确保振荡器运行 (halt位清除), 再读
Time readRtcTime() {
  rtc.halt(false);
  delayMicroseconds(200);
  return rtc.time();
}

// 开启 DS1302 涓流充电 (1 diode + 2kΩ, 写命令0x90=寄存器0x08), 需先关写保护
void enableRtcTrickleCharge() {
  rtc.writeProtect(false);
  ds1302_write(0x90, 0xA5);
  rtc.halt(false);          // 写保护未开时顺便确保振荡器运行
  rtc.writeProtect(true);
  Serial.println("DS1302 涓流充电已开启 (1 diode, 2kΩ)");
}
GxEPD2_BW<GxEPD2_290_T5D, GxEPD2_290_T5D::HEIGHT> display(GxEPD2_290_T5D(EPD_CS, EPD_DC, EPD_RST, EPD_BUSY));
U8G2_FOR_ADAFRUIT_GFX u8g2Fonts;

// ==================== 触摸通道 ====================
volatile bool BTNUP = false, BTNDN = false, BTNMI = false;
volatile bool BTNUPlong = false, BTNDNlong = false, BTNMIlong = false;
// 长按松开标志 (长按已触发后松开时置位, 供持续滚动停止用)
volatile bool BTNUPrel = false, BTNDNrel = false;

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
};
TouchChannel ch[3] = {
  { TOUCH_UP, 0, 0, 0, 0, false, 0, 0, 0, false, 0, 0 },
  { TOUCH_DN, 0, 0, 0, 0, false, 0, 0, 0, false, 0, 0 },
  { TOUCH_MI, 0, 0, 0, 0, false, 0, 0, 0, false, 0, 0 }
};

void setShortFlag(int idx) {
  if (idx == 0) BTNUP = true;
  else if (idx == 1) BTNDN = true;
  else BTNMI = true;
  // 任一按键触发短按 → 重置全部长按/长按松开标志 (防止长按状态残留无法清除)
  BTNUPlong = BTNDNlong = BTNMIlong = false;
  BTNUPrel = BTNDNrel = false;
}
void setLongFlag(int idx) {
  if (idx == 0) BTNUPlong = true;
  else if (idx == 1) BTNDNlong = true;
  else BTNMIlong = true;
}
void setLongReleaseFlag(int idx) {
  if (idx == 0) BTNUPrel = true;
  else if (idx == 1) BTNDNrel = true;
  // MID长按松开无需标志
}

void calibrateTouch() {
  const int SAMPLES = 100;
  uint32_t sum[3] = { 0, 0, 0 };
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
    // 灵敏度: 阈值收紧到基线下方仅1个单位 (原为2个单位)。
    // 轻触/小接触面积时读数下降往往不足2, 原阈值必须重按才能触发;
    // 收紧后轻触即可识别, 噪声由 EMA 滤波 + 连续3次去抖抑制。
    // 释放阈值留0.5个单位余量 (配合 loop 中的基线漂移跟随, 不会卡死)。
    ch[i].press_threshold = (float)avg - 1.0f;
    ch[i].release_threshold = (float)avg - 0.5f;
    Serial.printf("Touch ch%d baseline=%d\n", i, avg);
  }
  // MID 触摸唤醒阈值跟随校准基线 (读数低于该值触发), 基线漂移时自动适配
  touchWakeThreshold = max(3, (int)ch[2].baseline - 2);
  Serial.printf("Touch wake threshold=%d\n", touchWakeThreshold);
}

void updateChannel(int idx) {
  TouchChannel &c = ch[idx];
  unsigned long now = millis();
  if (c.pressed && !c.long_used && (now - c.last_trigger >= LONG_PRESS_TIME)) {
    c.long_used = true;
    setLongFlag(idx);
  }
  if (c.press_cnt >= DEBOUNCE_CNT && !c.pressed) {
    c.pressed = true;
    c.last_trigger = now;
    c.long_used = false;
    c.press_cnt = 0;
    c.release_cnt = 0;
  }
  if (c.release_cnt >= DEBOUNCE_CNT && c.pressed) {
    if (!c.long_used) {
      if ((now - c.last_short >= SHORT_PRESS_INTERVAL) &&
          (now - c.last_long_clear >= LONG_CLEAR_INTERVAL)) {
        setShortFlag(idx);
        c.last_short = now;
      }
    } else {
      // 长按已触发过: 松开时标记"长按松开", 供持续滚动停止
      c.long_used = false;
      c.last_long_clear = now;
      setLongReleaseFlag(idx);
    }
    c.pressed = false;
    c.press_cnt = 0;
    c.release_cnt = 0;
  }
}

// ==================== 日志系统 ====================
// 分级: [Info] / [Warning] / [Error]; 每行双时间戳 [北京时间 - 开机运行时长]。
// 目录结构: /SystemFile/log/YYMMDD/YYMMDD_HH.log (每天一个文件夹, 每小时一个文件,
// 跨日/跨小时自动切换, 同小时多会话追加到同一文件)。
// SD可用: 直接追加; SD不可用: 暂存 SPIFFS(/log_pending.txt), SD恢复后回写。
// 出现[Error] → 当前小时日志复制到 /SystemFile/log/ErrorData/ (同名, 永不清理)。
// 普通日志每周清理一次(删除7天前的天文件夹, EEPROM记录上次清理日期), ErrorData 不清理。
char logRam[LOG_RAM_SIZE];
size_t logRamLen = 0;
bool spiffsReady = false;
bool logErrToday = false;          // 出现过[Error], 待复制到 ErrorData
char logTodayPath[64] = "";        // 当前小时SD日志完整路径 /SystemFile/log/YYMMDD/YYMMDD_HH.log
char logTodayName[24] = "";        // 当前小时日志文件名 YYMMDD_HH.log
char logTodayKey[16] = "";         // 已确定文件对应的 YYMMDD_HH, 跨日/跨小时自动换文件

void logTimeStr(char* out, size_t n) {   // 北京时间 HH:MM:SS
  Time t = readRtcTime();
  if (t.yr >= 2024 && t.yr <= 2099 && t.hr <= 23 && t.min <= 59 && t.sec <= 59)
    snprintf(out, n, "%02d:%02d:%02d", t.hr, t.min, t.sec);
  else snprintf(out, n, "--:--:--");
}

void logUptimeStr(char* out, size_t n) {   // 系统启动时长 HH:MM:SS.mmm (millis)
  uint32_t ms = (uint32_t)millis();
  uint32_t h = ms / 3600000UL; ms %= 3600000UL;
  uint32_t m = ms / 60000UL;   ms %= 60000UL;
  uint32_t s = ms / 1000UL;    ms %= 1000UL;
  snprintf(out, n, "%02lu:%02lu:%02lu.%03lu", (unsigned long)h, (unsigned long)m,
           (unsigned long)s, (unsigned long)ms);
}

void logDateStr(char* out, size_t n) {   // YYMMDD
  Time t = readRtcTime();
  if (t.yr >= 2024 && t.yr <= 2099 && t.mon >= 1 && t.mon <= 12 && t.date >= 1 && t.date <= 31)
    snprintf(out, n, "%02d%02d%02d", t.yr % 100, t.mon, t.date);
  else snprintf(out, n, "000000");
}

// 2000-01-01 起的天数 (Hinnant式日历算法, 用于日志周清理跨月比较)
int ymdToDays(int y, int m, int d) {
  int yy = y - (m <= 2 ? 1 : 0);
  int era = (yy >= 0 ? yy : yy - 399) / 400;
  unsigned yoe = (unsigned)(yy - era * 400);
  unsigned doy = (153 * (unsigned)(m + (m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int)doe - 719468 + 10957;
}

int ymdStrToDays(const char* s) {   // "YYMMDD" → 天数
  int yy = (s[0]-'0')*10 + s[1]-'0';
  int mm = (s[2]-'0')*10 + s[3]-'0';
  int dd = (s[4]-'0')*10 + s[5]-'0';
  if (mm < 1 || mm > 12 || dd < 1 || dd > 31) return -1;
  return ymdToDays(2000 + yy, mm, dd);
}

// FATFS 的 mkdir 只能建单级目录 (父目录必须存在), 这里逐级创建
// 例: sdMkdirs("/SystemFile/log") → 先建 /SystemFile 再建 /SystemFile/log
bool sdMkdirs(const char* path) {
  if (!path || path[0] != '/') return false;
  char tmp[64];
  size_t len = strlen(path);
  if (len >= sizeof(tmp)) return false;
  memcpy(tmp, path, len + 1);
  for (size_t i = 1; i < len; i++) {
    if (tmp[i] == '/') {
      tmp[i] = 0;
      if (!SD_MMC.exists(tmp)) {
        if (!SD_MMC.mkdir(tmp)) return false;
      }
      tmp[i] = '/';
    }
  }
  if (!SD_MMC.exists(tmp)) {
    if (!SD_MMC.mkdir(tmp)) return false;
  }
  return true;
}

// 确定当前小时日志文件: /SystemFile/log/YYMMDD/YYMMDD_HH.log
// 天/小时变化时自动切换; 同一小时多次会话均追加到同一文件
void logEnsureNow() {
  char d[8];
  logDateStr(d, sizeof(d));
  Time t = readRtcTime();
  char hh[4];
  if (t.hr >= 0 && t.hr <= 23) snprintf(hh, sizeof(hh), "%02d", t.hr);
  else snprintf(hh, sizeof(hh), "--");
  char key[16];
  snprintf(key, sizeof(key), "%s_%s", d, hh);
  if (logTodayKey[0] && strcmp(logTodayKey, key) == 0) return;   // 未跨日/跨小时
  snprintf(logTodayKey, sizeof(logTodayKey), "%s", key);
  snprintf(logTodayName, sizeof(logTodayName), "%s.log", key);
  char sub[24];
  snprintf(sub, sizeof(sub), LOG_DIR "/%s", d);
  if (!SD_MMC.exists(sub)) {
    if (!SD_MMC.mkdir(sub)) { logTodayKey[0] = 0; return; }
  }
  snprintf(logTodayPath, sizeof(logTodayPath), "%s/%s", sub, logTodayName);
}

// SPIFFS 暂存一行 (SD不可用时; 封面缓存同步期间跳过, 避免SPIFFS并发写损坏)
extern volatile bool coverSyncRunning;   // 定义见锁屏封面缓存段
void logAppendSpiffs(const char* line) {
  if (!spiffsReady) return;
  if (coverSyncRunning) return;   // 与 coverSyncTask 互斥 (SPIFFS非线程安全)
  File f = SPIFFS.open(LOG_PENDING_FILE, FILE_APPEND);
  if (!f) return;
  if (f.size() < 32768) f.print(line);   // 上限32KB, 防刷爆SPIFFS
  f.close();
}

// 追加一段文本到当前小时SD日志 (SD需已上电)
bool logAppendToSd(const char* text) {
  if (!sdPowerEnabled) return false;
  if (!sdMkdirs(LOG_DIR)) return false;
  logEnsureNow();
  if (!logTodayName[0]) return false;
  File f = SD_MMC.open(logTodayPath, FILE_APPEND);
  if (!f) return false;
  f.print(text);
  f.close();
  return true;
}

// 出现[Error] → 把当前小时日志复制到 ErrorData (同名; 已复制过则跳过)
void logCopyToErrorData() {
  if (!logErrToday || !logTodayName[0]) return;
  if (!sdMkdirs(LOG_ERROR_DIR)) return;
  char dst[80];
  snprintf(dst, sizeof(dst), LOG_ERROR_DIR "/%s", logTodayName);
  if (SD_MMC.exists(dst)) { logErrToday = false; return; }   // 当日已复制
  File src = SD_MMC.open(logTodayPath, FILE_READ);
  if (!src) return;
  File d = SD_MMC.open(dst, FILE_WRITE);
  if (!d) { src.close(); return; }
  uint8_t buf[512];
  while (src.available()) {
    int n = src.read(buf, sizeof(buf));
    if (n <= 0) break;
    d.write(buf, (size_t)n);
  }
  d.close();
  src.close();
  logErrToday = false;
}

// 刷盘: SPIFFS暂存 → SD当前小时日志 (SD需已上电)
// 注意: 只刷SPIFFS段。SD可用期间日志已直接落盘, RAM缓冲仅会话窗口,
// 不再刷盘(否则"直接写"+"缓冲刷"会产生重复行)。
void logFlushToSd() {
  if (!sdPowerEnabled) return;
  if (!sdMkdirs(LOG_DIR)) return;
  logEnsureNow();
  if (!logTodayName[0]) return;
  // SPIFFS 暂存段 → SD
  if (spiffsReady && SPIFFS.exists(LOG_PENDING_FILE)) {
    File pf = SPIFFS.open(LOG_PENDING_FILE, FILE_READ);
    if (pf) {
      File f = SD_MMC.open(logTodayPath, FILE_APPEND);
      if (f) {
        uint8_t buf[512];
        while (pf.available()) {
          int n = pf.read(buf, sizeof(buf));
          if (n <= 0) break;
          f.write(buf, (size_t)n);
        }
        f.close();
        pf.close();
        SPIFFS.remove(LOG_PENDING_FILE);
      } else pf.close();
    }
  }
  if (logErrToday) logCopyToErrorData();
}

// 记录一条日志: [北京时间 - 开机运行时长][级别]内容
// 例: [19:56:32 - 00:01:10.125][Info]VCC POWER_ON
// 落盘规则: SD可用→直接写SD; SD不可用→SPIFFS暂存(持久), SD恢复后回写。
// RAM环形缓冲仅作会话窗口(不再刷盘, 避免"直接写+缓冲刷"重复行)。
void logWrite(const char* level, const char* fmt, ...) {
  char line[256];
  char ts[16], up[16];
  logTimeStr(ts, sizeof(ts));
  logUptimeStr(up, sizeof(up));
  int off = snprintf(line, sizeof(line), "[%s - %s]%s", ts, up, level);
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line + off, sizeof(line) - off, fmt, ap);
  va_end(ap);
  size_t len = strlen(line);
  if (len + 2 < sizeof(line)) { line[len] = '\n'; line[len + 1] = 0; }
  else { line[sizeof(line) - 2] = '\n'; line[sizeof(line) - 1] = 0; }
  Serial.print(line);
  // RAM 环形缓冲 (仅会话窗口, 不参与刷盘)
  size_t l = strlen(line);
  if (l >= LOG_RAM_SIZE) l = LOG_RAM_SIZE - 1;
  if (logRamLen + l >= LOG_RAM_SIZE) {
    size_t keep = LOG_RAM_SIZE / 2;
    memmove(logRam, logRam + logRamLen - keep, keep);
    logRamLen = keep;
  }
  memcpy(logRam + logRamLen, line, l);
  logRamLen += l;
  if (strcmp(level, "[Error]") == 0) logErrToday = true;
  if (sdPowerEnabled) {
    if (!logAppendToSd(line)) logAppendSpiffs(line);
  } else {
    logAppendSpiffs(line);
  }
}

// 每周清理: 删除 /SystemFile/log 下超过7天的 YYMMDD 天文件夹 (ErrorData 不清理)
void logCleanupOld() {
  if (!sdPowerEnabled) return;
  if (!SD_MMC.exists(LOG_DIR)) return;
  char d[8];
  logDateStr(d, sizeof(d));
  int todayDays = ymdStrToDays(d);
  if (todayDays <= 0) return;   // RTC无效, 不做清理
  uint32_t last = 0;
  EEPROM.get(EEPROM_LOG_CLEAN_ADDR, last);
  if (last != 0 && todayDays - (int)last < 7) return;   // 未满一周
  std::vector<String> dirsToRemove;
  File dir = SD_MMC.open(LOG_DIR);
  if (dir && dir.isDirectory()) {
    File f = dir.openNextFile();
    while (f) {
      if (f.isDirectory()) {
        String fn = String(f.name());
        int slash = fn.lastIndexOf('/');
        if (slash >= 0) fn = fn.substring(slash + 1);
        if (fn.length() == 6) {   // YYMMDD 天文件夹 (ErrorData 等不匹配则跳过)
          bool digits = true;
          for (int i = 0; i < 6; i++) {
            if (fn[i] < '0' || fn[i] > '9') { digits = false; break; }
          }
          if (digits) {
            int fd = ymdStrToDays(fn.c_str());
            if (fd > 0 && todayDays - fd >= 7) dirsToRemove.push_back(fn);
          }
        }
      }
      f.close();
      f = dir.openNextFile();
    }
    dir.close();
  }
  for (size_t i = 0; i < dirsToRemove.size(); i++) {
    String dpath = String(LOG_DIR) + "/" + dirsToRemove[i];
    logWrite("[Info]", "清理过期日志文件夹: %s", dirsToRemove[i].c_str());
    // 先删文件夹内文件, 再删空目录
    File df = SD_MMC.open(dpath);
    if (df && df.isDirectory()) {
      File ff = df.openNextFile();
      while (ff) {
        SD_MMC.remove(String(ff.name()));
        ff.close();
        ff = df.openNextFile();
      }
      df.close();
    }
    SD_MMC.rmdir(dpath);
  }
  EEPROM.put(EEPROM_LOG_CLEAN_ADDR, (uint32_t)todayDays);
  EEPROM.commit();
}

// ==================== MD5 (RFC1321, 自实现, 无外部依赖) ====================
typedef struct {
  uint32_t s[4];
  uint64_t len;        // 已处理字节数
  uint8_t buf[64];
  size_t buflen;
} Md5Ctx;

static const uint32_t MD5_K[64] = {
  0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
  0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
  0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
  0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
  0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
  0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
  0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
  0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391
};
static const uint8_t MD5_S[64] = {
  7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
  5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
  4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
  6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
};
static inline uint32_t md5Rotl(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }

void md5Init(Md5Ctx* c) {
  c->s[0] = 0x67452301; c->s[1] = 0xefcdab89; c->s[2] = 0x98badcfe; c->s[3] = 0x10325476;
  c->len = 0; c->buflen = 0;
}

static void md5Block(Md5Ctx* c, const uint8_t* p) {
  uint32_t M[16];
  for (int i = 0; i < 16; i++)
    M[i] = (uint32_t)p[i*4] | ((uint32_t)p[i*4+1] << 8) | ((uint32_t)p[i*4+2] << 16) | ((uint32_t)p[i*4+3] << 24);
  uint32_t a = c->s[0], b = c->s[1], cc = c->s[2], d = c->s[3];
  for (int i = 0; i < 64; i++) {
    uint32_t f; int g;
    if (i < 16)      { f = (b & cc) | (~b & d);      g = i; }
    else if (i < 32) { f = (d & b) | (~d & cc);      g = (5*i + 1) % 16; }
    else if (i < 48) { f = b ^ cc ^ d;               g = (3*i + 5) % 16; }
    else             { f = cc ^ (b | ~d);            g = (7*i) % 16; }
    uint32_t tmp = d; d = cc; cc = b;
    b = b + md5Rotl(a + f + MD5_K[i] + M[g], MD5_S[i]);
    a = tmp;
  }
  c->s[0] += a; c->s[1] += b; c->s[2] += cc; c->s[3] += d;
}

void md5Update(Md5Ctx* c, const uint8_t* data, size_t len) {
  c->len += len;
  while (len > 0) {
    size_t take = 64 - c->buflen;
    if (take > len) take = len;
    memcpy(c->buf + c->buflen, data, take);
    c->buflen += take; data += take; len -= take;
    if (c->buflen == 64) { md5Block(c, c->buf); c->buflen = 0; }
  }
}

void md5Final(Md5Ctx* c, uint8_t out[16]) {
  uint64_t bitlen = c->len * 8;
  uint8_t pad = 0x80;
  md5Update(c, &pad, 1);
  uint8_t zero = 0;
  while (c->buflen != 56) md5Update(c, &zero, 1);
  uint8_t lenb[8];
  for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bitlen >> (8*i));
  md5Update(c, lenb, 8);
  for (int i = 0; i < 4; i++) {
    out[i*4]     =  c->s[i] & 0xFF;
    out[i*4 + 1] = (c->s[i] >> 8) & 0xFF;
    out[i*4 + 2] = (c->s[i] >> 16) & 0xFF;
    out[i*4 + 3] = (c->s[i] >> 24) & 0xFF;
  }
}

// 计算SD文件MD5 (流式, 不整读) → 32位十六进制
bool md5FileHex(const char* path, char out[33]) {
  if (!sdPowerEnabled) return false;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) return false;
  Md5Ctx c;
  md5Init(&c);
  uint8_t chunk[512];
  while (f.available()) {
    int n = f.read(chunk, sizeof(chunk));
    if (n <= 0) break;
    md5Update(&c, chunk, (size_t)n);
  }
  f.close();
  uint8_t d[16];
  md5Final(&c, d);
  static const char hex[] = "0123456789abcdef";
  for (int i = 0; i < 16; i++) { out[i*2] = hex[d[i] >> 4]; out[i*2 + 1] = hex[d[i] & 15]; }
  out[32] = 0;
  return true;
}

// ==================== EEPROM 书名存取 (进度恢复按名兜底) ====================
void eepromWriteName(const char* name) {
  char want[61] = {0};
  if (name) strncpy(want, name, 60);
  bool same = true;
  for (int i = 0; i < 60; i++) {
    if (EEPROM.read(EEPROM_SDPEND_NAME_ADDR + i) != (uint8_t)want[i]) { same = false; break; }
  }
  if (same) return;
  for (int i = 0; i < 60; i++) EEPROM.write(EEPROM_SDPEND_NAME_ADDR + i, (uint8_t)want[i]);
}

void eepromReadName(char* out, size_t n) {
  if (!out || n == 0) return;
  size_t i = 0;
  for (; i < n - 1 && i < 60; i++) {
    char c = (char)EEPROM.read(EEPROM_SDPEND_NAME_ADDR + i);
    if (c == 0) break;
    out[i] = c;
  }
  out[i] = 0;
}

// ==================== 图片缓冲 (按需分配, 与阅读器页缓存互斥) ====================
// 内存规划: 图片解码缓冲 ≈65KB (picGray/picOut/picGray2/picPlane/tjPool/tjOut)。
// 阅读时释放图片缓冲, 把堆让给 350 页页缓存; 看图/休眠封面时才申请。
// 申请/释放都在非阻塞路径, 不整理堆 (ESP32无compact), 用"互斥大块"避免碎片。
bool picBuffersAlloc() {
  if (!picGray) picGray = (uint8_t *)malloc(SCREEN_W * SCREEN_H);
  if (!picOut) picOut = (uint8_t *)malloc(SCREEN_W * SCREEN_H / 8);
  if (!picGray2) picGray2 = (uint8_t *)malloc(128 * 296 / 4);      // 4G 2bpp 面板缓冲
  if (!picPlane) picPlane = (uint8_t *)malloc(128 * 296 / 8 * 2);  // 8G 双平面缓冲
  if (!tjPool) tjPool = (uint8_t *)malloc(TJPGD_WORKSPACE_SIZE);
  if (!tjOut) tjOut = (uint8_t *)malloc(256);   // 16x16 灰度块
  return picGray && picOut && tjPool && tjOut;
}

// 轻量版: 只分配当前模式输出所需的缓冲 (比 picBuffersAlloc 省 6~20KB)。
// 休眠封面等堆紧张场景使用, 提高大块分配成功率 (减少碎片失败)。
// 与 picBuffersFree 兼容 (全部释放)。
bool picBuffersAllocLight() {
  if (!picGray) picGray = (uint8_t *)malloc(SCREEN_W * SCREEN_H);
  if (!tjPool) tjPool = (uint8_t *)malloc(TJPGD_WORKSPACE_SIZE);
  if (!tjOut) tjOut = (uint8_t *)malloc(256);
  if (picMode == 0) {
    if (!picOut) picOut = (uint8_t *)malloc(SCREEN_W * SCREEN_H / 8);
    return picGray && picOut && tjPool && tjOut;
  } else if (picMode == 1) {
    if (!picGray2) picGray2 = (uint8_t *)malloc(128 * 296 / 4);
    return picGray && picGray2 && tjPool && tjOut;
  } else {
    if (!picGray2) picGray2 = (uint8_t *)malloc(128 * 296 / 4);
    if (!picPlane) picPlane = (uint8_t *)malloc(128 * 296 / 8 * 2);
    return picGray && picGray2 && picPlane && tjPool && tjOut;
  }
}

void picBuffersFree() {
  if (picGray) { free(picGray); picGray = nullptr; }
  if (picOut) { free(picOut); picOut = nullptr; }
  if (picGray2) { free(picGray2); picGray2 = nullptr; }
  if (picPlane) { free(picPlane); picPlane = nullptr; }
  if (tjPool) { free(tjPool); tjPool = nullptr; }
  if (tjOut) { free(tjOut); tjOut = nullptr; }
}

// ==================== 电源控制 ====================
// SD上电初始化 (带掉电复位重试):
//   断供后立即重开时卡片可能未就绪, 且部分卡 begin 失败后必须彻底掉电
//   才能恢复, 所以每次重试都做一次完整掉电复位, 而不是只调 SD_MMC.end()/begin()。
// 时序(防锁卡/防掉卡):
//   * 上电后稳定 500ms 再初始化;
//   * 重试时 掉电→上电 间隔 1000ms (防止SD锁卡);
//   * SD 时钟降到 25MHz (减少掉卡概率)。
// CD引脚只作快速旁路提示: 读数高(疑似无卡)时仍尝试一次 begin, 防CD误判
// 导致休眠封面/图片无法显示; 多次失败后再按CD引脚区分 SD_MISSING / SD_FAIL。
void sdPowerOn(const char* reason = "", int maxRetryArg = -1) {
  if (sdPowerEnabled) return;
  logWrite("[Info]", "VCC POWER_ON");
  if (reason && reason[0]) logWrite("[Info]", "Reason: %s", reason);
  bool cdHigh = (digitalRead(SD_CD) == HIGH);
  // CD高(疑似无卡): 只试一次; maxRetryArg>0: 调用方指定(如封面兜底只试1次快速失败)
  int maxRetry = cdHigh ? 1 : ((maxRetryArg > 0) ? maxRetryArg : 4);
  for (int retry = 0; retry < maxRetry; retry++) {
    if (retry > 0) {
      logWrite("[Info]", "关闭VCC，尝试重新初始化SD卡...轮%d", retry);
      logWrite("[Info]", "VCC POWER_OFF");
      logWrite("[Info]", "Reason: 重启SD卡");
      logWrite("[Info]", "VCC POWER_ON");
      logWrite("[Info]", "Reason: 重启SD卡");
    }
    digitalWrite(VCC_PIN, LOW);
    delay(retry > 0 ? 1000 : 100);   // 重试: 掉电→上电间隔1000ms防锁卡; 首次: 快速放电
    digitalWrite(VCC_PIN, HIGH);
    delay(500);                      // 上电稳定500ms再初始化
    logWrite("[Info]", "SD begin...");
    if (SD_MMC.begin("/sdcard", true, false, 25000000)) {   // 1-bit + 25MHz
      sdPowerEnabled = true;
      sdState = SD_OK;
      sdFailDuringReading = false;
      logWrite("[Info]", "SD初始化成功");
      flushPendingSdSave();   // 补写故障期间暂存的进度
      logFlushToSd();         // SD已可用: 把SPIFFS/RAM中的日志刷入SD
      return;
    }
    logWrite("[Error]", "SD初始化出错");
    SD_MMC.end();
  }
  logWrite("[Warning]", "放弃初始化SD卡，显示弹窗");
  logWrite("[Info]", "VCC POWER_OFF");
  logWrite("[Info]", "Reason: 异常关闭SD卡");
  if (digitalRead(SD_CD) == HIGH) sdState = SD_MISSING;
  else sdState = SD_FAIL;
  sdRetryAt = millis() + 1500;
}

void sdPowerOff(const char* reason = "") {
  if (!sdPowerEnabled) return;
  logWrite("[Info]", "VCC POWER_OFF");
  if (reason && reason[0]) logWrite("[Info]", "Reason: %s", reason);
  SD_MMC.end();
  digitalWrite(VCC_PIN, LOW);
  delay(10);   // 断电稳定
  sdPowerEnabled = false;
}

void epdPowerOn() {
  if (epdPowered) return;
  pinMode(EPD_PIN, OUTPUT);
  digitalWrite(EPD_PIN, LOW);
  delay(10);
  display.init(115200, true, 1, false);
  u8g2Fonts.begin(display);
  epdPowered = true;
}

void epdPowerOff() {
  if (!epdPowered) return;
  display.powerOff();
  // EPDVCC 低电平有效, 板上有外部上拉: 设为浮空(高阻)让上拉电阻拉高,
  // 彻底断开EPD供电轨, 避免残余电场驱动墨水粒子 → 屏幕变灰、寿命缩短。
  // (不用 OUTPUT HIGH 是为了不主动驱动, 与深睡路径一致)
  pinMode(EPD_PIN, INPUT);
  epdPowered = false;
}

// 断电放电后软复位: 关闭全部供电 → 等500ms放电 → CPU软复位
// (SD卡初始化失败时按MID键触发, 彻底复位卡片/外设状态)
void restartWithPowerCycle() {
  Serial.println("断电放电复位…");
  if (epdPowered) epdPowerOff();            // 屏幕电源关闭 (回空闲)
  if (sdPowerEnabled) { SD_MMC.end(); sdPowerEnabled = false; }
  digitalWrite(VCC_PIN, LOW);               // 关闭SD卡供电轨
  pinMode(EPD_PIN, INPUT);                  // EPDVCC 浮空, 外部上拉拉高 (低有效)
  delay(500);                               // 等待放电完成
  esp_restart();                            // CPU软复位
}

// ==================== 电池与充电 ====================
// 照 schedule 时钟固件: 电压读 VBUS_ADC_PIN, >2.2V 视为电源接入
void updateChargeStatus() {
  // 读取电池电压 (BAT_ADC_PIN)
  int batAdc = analogRead(BAT_ADC_PIN);
  // +0.2V 校准: 实测读数整体偏低, 修正后再用于显示与低电压判断
  batteryVoltage = (batAdc / 4095.0) * 3.3 * 2.0 + 0.2;
  if (batAdc < 100) batteryVoltage = 0.0;

  // 检测USB插入 (VBUS_ADC_PIN)
  int vbusAdc = analogRead(VBUS_ADC_PIN);
  usbPresent = (vbusAdc > 100); // 粗略判断，电压>0.8V认为USB插入

  if (!usbPresent) {
    chargeStatus[0] = '\0';
    return;
  }
  strcpy(chargeStatus, "USB");
  if (digitalRead(CHG_STAT_PIN) == LOW) strcpy(chargeStatus, "充电中");
  else if (digitalRead(FULL_STAT_PIN) == LOW) strcpy(chargeStatus, "已充满");
}

// ==================== 显示工具 ====================
int16_t getStringWidth(const char *str, const uint8_t *font) {
  u8g2Fonts.setFont(font);
  return u8g2Fonts.getUTF8Width(str);
}

void centerText(const char *text, const uint8_t *font, int16_t y) {
  u8g2Fonts.setFont(font);
  int16_t x = (SCREEN_W - getStringWidth(text, font)) / 2;
  u8g2Fonts.setCursor(x, y);
  u8g2Fonts.print(text);
}

uint8_t utf8CharLen(uint8_t firstByte) {
  if ((firstByte & 0x80) == 0x00) return 1;
  if ((firstByte & 0xE0) == 0xC0) return 2;
  if ((firstByte & 0xF0) == 0xE0) return 3;
  if ((firstByte & 0xF8) == 0xF0) return 4;
  return 1;
}

String getNextUTF8Char(const String& str, size_t& idx) {
  if (idx >= str.length()) return "";
  uint8_t len = utf8CharLen(str.charAt(idx));
  if (idx + len > str.length()) len = str.length() - idx;
  String ch = str.substring(idx, idx + len);
  idx += len;
  return ch;
}

String truncateName(const String& name, int16_t maxWidth, const uint8_t *font) {
  if (getStringWidth(name.c_str(), font) <= maxWidth) return name;
  String out;
  size_t idx = 0;
  const char *dots = "...";
  while (idx < name.length()) {
    size_t next = idx;
    String ch = getNextUTF8Char(name, next);
    if (getStringWidth((out + ch + dots).c_str(), font) > maxWidth) break;
    out += ch;
    idx = next;
  }
  out += dots;
  return out;
}

void formatFileSize(uint32_t size, char *out, size_t len) {
  if (size < 1024) snprintf(out, len, "%uB", size);
  else if (size < 1024 * 1024) snprintf(out, len, "%.1fKB", size / 1024.0);
  else snprintf(out, len, "%.1fMB", size / (1024.0 * 1024.0));
}

// 全屏状态提示 (构建索引/加载中...)
void showStatus(const char *msg) {
  if (!epdPowered) return;
  esp_task_wdt_reset();              // 长阻塞前喂狗
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    centerText(msg, u8g2_font_wqy14_t_gb2312, SCREEN_H / 2);
  } while (display.nextPage());
  esp_task_wdt_reset();              // 全刷约3.3s, 喂狗
}

// 索引构建/章节扫描 进度页 (标题 + 进度条 + 百分比)
void drawIndexing() {
  centerText("构建索引…", u8g2_font_wqy14_t_gb2312, 40);
  int barX = 20, barY = 58, barW = SCREEN_W - 40, barH = 12;
  display.drawRect(barX, barY, barW, barH, GxEPD_BLACK);
  int pct = 0;
  if (indexTotalBytes > 0)
    pct = (int)(((uint64_t)indexDoneBytes * 100) / indexTotalBytes);
  if (pct > 100) pct = 100;
  int fillW = (barW - 2) * pct / 100;
  if (fillW > 0) display.fillRect(barX + 1, barY + 1, fillW, barH - 2, GxEPD_BLACK);
  char buf[16];
  snprintf(buf, sizeof(buf), "%d%%", pct);
  centerText(buf, u8g2_font_wqy12_t_gb2312, barY + barH + 16);
  if (indexTotalBytes > 0) {
    char sz[40];
    formatFileSize(indexDoneBytes, sz, sizeof(sz));
    centerText(sz, u8g2_font_6x12_tf, barY + barH + 34);
  }
}

// ==================== 字体 ====================
const uint8_t* chineseFont() {
  switch (fontSizeIdx) {
    case 0: return Font_Chinese12;
    case 1: return Font_Chinese14;
    default: return Font_Chinese16;
  }
}
int fontHeight() {
  switch (fontSizeIdx) {
    case 0: return 12;
    case 1: return 14;
    default: return 16;
  }
}
int lineHeight() {
  switch (fontSizeIdx) {
    case 0: return 13;
    case 1: return 15;
    default: return 18;
  }
}
int linesPerPage() { return (READ_AREA_BOTTOM - READ_AREA_TOP) / lineHeight(); }

// 当前正文字体
// 注意: 不返回思源/Montserrat — Source_Han_Sans_B12 是u8g2大字体格式
// (24字节头), 当前 U8g2_for_Adafruit_GFX 按23字节解析会错乱;
// Montserrat 仅含ASCII字形, 打印中文时 unicode 查找表无sentinel,
// 会越界死循环。两者暂不可用于正文渲染, 待库适配后恢复。
const uint8_t* bodyFont() {
  return chineseFont();
}

// LiwareSmartPrint 初始化: 按高度注册字体 (带512项字符LRU缓存,
// 渲染命中缓存后无需重新扫描字形表, 远快于直接 u8g2Fonts.print)
// 仅注册标准u8g2字体(查找表带sentinel, 安全); 思源/Montserrat 不注册
void initTidelUI() {
  const uint8_t* fonts12[] = {
    Font_Chinese12, Font_Janpanese12_1, Font_Janpanese12_2, Font_Janpanese12_3,
    Font_Korean1, Font_Korean2, Font_emoji, Font_English_4x6, nullptr
  };
  const uint8_t* fonts14[] = {
    Font_Chinese14, Font_Janpanese12_1, Font_Janpanese12_2, Font_Janpanese12_3,
    Font_Korean1, Font_Korean2, Font_emoji, nullptr
  };
  const uint8_t* fonts16[] = {
    Font_Chinese16, Font_Janpanese16_1, Font_Janpanese16_2, Font_Janpanese16_3,
    Font_Korean1, Font_Korean2, Font_emoji, nullptr
  };
  FontMap maps[] = {
    { 12, fonts12 },
    { 14, fonts14 },
    { 16, fonts16 }
  };
  TidelUI.setDisplay(&u8g2Fonts);
  TidelUI.registerFontMap(maps, 3);
  const int heights[] = { 12, 14, 16 };
  TidelUI.setSupportHeights(heights, 3);
}

// 准备 TidelUI 渲染 (正文, 按当前字体族)
void prepareBodyRender() {
  TidelUI.setCurrentFont(bodyFont(), fontHeight());
  TidelUI.autoFont();
}

// 章节标题规范化
String normalizeChapterTitle(const char *t) {
  String s = t;
  String out;
  size_t i = 0;
  while (i < s.length()) {
    if (s.charAt(i) == ' ') { out += "\xEF\xBC\x80\xEF\xBC\x80"; i++; }
    else { out += getNextUTF8Char(s, i); }
  }
  return out;
}

// ==================== 文件系统 ====================
String getExtension(const String& name) {
  int dot = name.lastIndexOf('.');
  if (dot < 0) return "";
  String ext = name.substring(dot + 1);
  ext.toLowerCase();
  return ext;
}

// 加载最近阅读顺序表 (文件名 -> 序号, 越大越新)
void loadReadOrder() {
  readOrder.clear();
  if (!SD_MMC.exists(READ_ORDER_FILE)) return;
  File f = SD_MMC.open(READ_ORDER_FILE);
  if (!f) return;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    if (line.length() > 0 && line.charAt(line.length() - 1) == '\r')
      line.remove(line.length() - 1);
    int tab = line.indexOf('\t');
    if (tab > 0) {
      String name = line.substring(0, tab);
      uint32_t seq = (uint32_t)line.substring(tab + 1).toInt();
      if (name.length() > 0) readOrder[name] = seq;
    }
  }
  f.close();
}

// 记录某本书刚被打开 (序号 = 当前最大+1, 合并SD上已有记录后写回)
void touchBookOrder(const String& filename) {
  loadReadOrder();   // 先合并磁盘记录, 防止内存表缺失时覆盖丢失其它书
  uint32_t maxSeq = 0;
  for (auto &kv : readOrder)
    if (kv.second > maxSeq) maxSeq = kv.second;
  readOrder[filename] = maxSeq + 1;
  if (!SD_MMC.exists(INDEX_DIR)) SD_MMC.mkdir(INDEX_DIR);
  File f = SD_MMC.open(READ_ORDER_FILE, FILE_WRITE);
  if (f) {
    for (auto &kv : readOrder) {
      f.print(kv.first);
      f.print('\t');
      f.println(kv.second);
    }
    f.close();
  }
}

// 书库排序: 最近阅读在前, 同序号(未读过)按文件名
void sortBooks() {
  std::sort(books.begin(), books.end(),
            [](const BookEntry &a, const BookEntry &b) {
              if (a.readSeq != b.readSeq) return a.readSeq > b.readSeq;
              return strcmp(a.filename, b.filename) < 0;
            });
}

bool scanBooks() {
  books.clear();
  if (!sdPowerEnabled) return false;
  loadReadOrder();
  File root = SD_MMC.open(NOVEL_DIR);   // 小说目录 (开机整理任务会把根目录txt移入)
  if (!root) return false;
  File f = root.openNextFile();
  while (f) {
    if (!f.isDirectory()) {
      String name = String(f.name());
      int slash = name.lastIndexOf('/');
      if (slash >= 0) name = name.substring(slash + 1);
      String ext = getExtension(name);
      if (ext == "txt" || ext == "md" || ext == "csv") {
        BookEntry e;
        strncpy(e.filename, name.c_str(), FILENAME_MAX_LEN - 1);
        e.filename[FILENAME_MAX_LEN - 1] = '\0';
        e.fileSize = f.size();
        auto it = readOrder.find(name);
        e.readSeq = (it != readOrder.end()) ? it->second : 0;
        books.push_back(e);
      }
    }
    f.close();
    f = root.openNextFile();
  }
  root.close();
  sortBooks();
  Serial.printf("书库扫描完成, 共 %u 本\n", books.size());
  return !books.empty();
}

// 返回书库前重排 (readOrder 已在内存更新, 无需再读SD), 保持当前选中项
void reorderLibrary() {
  if (books.empty()) return;
  String selName = String(books[selectedIndex].filename);
  for (size_t i = 0; i < books.size(); i++) {
    auto it = readOrder.find(String(books[i].filename));
    books[i].readSeq = (it != readOrder.end()) ? it->second : 0;
  }
  sortBooks();
  for (size_t i = 0; i < books.size(); i++) {
    if (selName == books[i].filename) { selectedIndex = (int)i; break; }
  }
  scrollOffset = 0;
}

// ==================== 图片浏览: 解码与显示 ====================
// 管线: 任意格式 → 灰度 → 等比缩放映射到 picGray(屏幕尺寸) → 按模式显示
//   模式0: FS抖动黑白 (drawBitmap)
//   模式1: 硬件4G (双平面+4级LUT, 一次刷新)
//   模式2: 硬件8G (antirez式时间灰度, 3轮刷新)
// 单色BMP走统一管线: 0/255灰度经任何模式输出都与直接显示一致
void drawTopBar(const char *title);   // 前置声明 (定义在书库页面区)
int libraryItemCount();               // 前置声明

// 扫描 /picture 下的 jpg/jpeg/png/bmp, 并读取锁屏封面文件名
bool scanPictures() {
  picFiles.clear();
  picSizes.clear();
  coverName = "";
  if (!sdPowerEnabled) return false;
  if (SD_MMC.exists(COVER_FILE)) {
    File cf = SD_MMC.open(COVER_FILE);
    if (cf) { coverName = cf.readStringUntil('\n'); cf.close(); coverName.trim(); }
  }
  if (!SD_MMC.exists(PIC_DIR)) return false;
  File dir = SD_MMC.open(PIC_DIR);
  if (!dir || !dir.isDirectory()) { if (dir) dir.close(); return false; }
  File f = dir.openNextFile();
  while (f) {
    if (!f.isDirectory()) {
      String name = String(f.name());
      int slash = name.lastIndexOf('/');
      String base = (slash >= 0) ? name.substring(slash + 1) : name;
      String ext = getExtension(base);
      if (ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "bmp") {
        picFiles.push_back(base);
        picSizes.push_back(f.size());
      }
    }
    f.close();
    f = dir.openNextFile();
  }
  dir.close();
  if (picFiles.size() > 1) {
    std::vector<int> order;
    for (size_t i = 0; i < picFiles.size(); i++) order.push_back((int)i);
    // 按文件名排序
    std::sort(order.begin(), order.end(),
              [](int a, int b) { return picFiles[a] < picFiles[b]; });
    std::vector<String> nf;
    std::vector<uint32_t> ns;
    for (size_t i = 0; i < order.size(); i++) {
      nf.push_back(picFiles[order[i]]);
      ns.push_back(picSizes[order[i]]);
    }
    picFiles.swap(nf);
    picSizes.swap(ns);
  }
  Serial.printf("图片扫描完成, 共 %u 张\n", picFiles.size());
  return !picFiles.empty();
}

// 计算等比缩放布局 (contain: 不变形, 居中, 其余区域保持白色背景)
// 旋转 90/270 时源宽高交换, 布局按"旋转后的源尺寸"计算
void picCalcLayout() {
  int rw = (picRotation == 90 || picRotation == 270) ? picSH : picSW;
  int rh = (picRotation == 90 || picRotation == 270) ? picSW : picSH;
  if (rw <= 0 || rh <= 0) { picSx = SCREEN_W; picSy = SCREEN_H; picOx = 0; picOy = 0; return; }
  if ((int64_t)rw * SCREEN_H > (int64_t)rh * SCREEN_W) {
    // 高度受限 (图片更"宽"): 宽撑满
    picSx = SCREEN_W;
    picSy = (int)((int64_t)rh * SCREEN_W / rw);
  } else {
    // 宽度受限 (图片更"高"): 高撑满
    picSy = SCREEN_H;
    picSx = (int)((int64_t)rw * SCREEN_H / rh);
  }
  if (picSx < 1) picSx = 1;
  if (picSy < 1) picSy = 1;
  picOx = (SCREEN_W - picSx) / 2;
  picOy = (SCREEN_H - picSy) / 2;
}

// 源像素(sx,sy)灰度v → 按旋转角度映射 → 等比缩放映射到目标灰度缓冲 (不变形)
// 旋转基于原始源像素坐标 (picRotation=顺时针90°的倍数), 不产生重采样累积
void picPutPixel(int sx, int sy, uint8_t v) {
  if (picSW <= 0 || picSH <= 0) return;
  int rw = picSW, rh = picSH;
  int rx = sx, ry = sy;
  switch (picRotation) {
    case 90:  rx = picSH - 1 - sy; ry = sx;             rw = picSH; rh = picSW; break;
    case 180: rx = picSW - 1 - sx; ry = picSH - 1 - sy; break;
    case 270: rx = sy;              ry = picSW - 1 - sx; rw = picSH; rh = picSW; break;
  }
  int tx = picOx + (int)((int64_t)rx * picSx / rw);
  int ty = picOy + (int)((int64_t)ry * picSy / rh);
  if (tx < 0 || tx >= SCREEN_W || ty < 0 || ty >= SCREEN_H) return;
  picGray[ty * SCREEN_W + tx] = v;
}

// ===== JPEG (TJpgDec, 灰度输出 JD_FORMAT=2, 内置1/2/4/8缩放) =====
size_t tjRead(JDEC *jd, uint8_t *buf, size_t ndata) {
  File *f = (File *)jd->device;
  if (!f) return 0;
  if (!buf) return f->seek(f->position() + ndata) ? ndata : 0;   // 跳过: 相对当前位置
  return f->read(buf, ndata);
}

int tjDraw(JDEC *jd, void *bitmap, JRECT *rect) {
  uint8_t *p = (uint8_t *)bitmap;   // 灰度像素
  for (uint16_t y = rect->top; y <= rect->bottom; y++) {
    for (uint16_t x = rect->left; x <= rect->right; x++) {
      picPutPixel(x, y, *p++);
    }
  }
  return 1;
}

bool decodeJpeg(File &f) {
  if (!tjPool || !tjOut) return false;
  JRESULT r = jd_prepare(&tjJd, tjRead, tjPool, TJPGD_WORKSPACE_SIZE, &f);
  if (r != JDR_OK) { Serial.printf("JPEG prepare err %d\n", r); return false; }
  picSW = tjJd.width;
  picSH = tjJd.height;
  if (picSW <= 0 || picSH <= 0) return false;
  picCalcLayout();
  int scale = 0;                    // 内置缩放: 解码后宽度仍 >= 屏幕宽的最大降采样
  while (scale < 3 && (picSW >> (scale + 1)) >= SCREEN_W) scale++;
  picSW >>= scale;
  picSH >>= scale;
  if (picSW <= 0) picSW = 1;
  if (picSH <= 0) picSH = 1;
  picCalcLayout();
  r = jd_decomp(&tjJd, tjDraw, scale);
  if (r != JDR_OK) Serial.printf("JPEG decomp err %d\n", r);
  return r == JDR_OK;
}

// ===== PNG (pngle 流式, 逐像素回调) =====
static pngle_t *gPngle = nullptr;
static bool gPngDone = false;

void pngInitCb(pngle_t *pngle, uint32_t w, uint32_t h) {
  picSW = (w > 0) ? (int)w : 1;
  picSH = (h > 0) ? (int)h : 1;
  picCalcLayout();
}
void pngDoneCb(pngle_t *pngle) { gPngDone = true; }
void pngDrawCb(pngle_t *pngle, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
               const uint8_t rgba[4]) {
  if (x >= (uint32_t)picSW || y >= (uint32_t)picSH) return;
  int v;
  uint8_t a = rgba[3];
  if (a >= 255) {
    v = (77 * rgba[0] + 150 * rgba[1] + 29 * rgba[2]) >> 8;
  } else {
    // 与白色背景混合
    v = ((77 * rgba[0] + 150 * rgba[1] + 29 * rgba[2]) * a + 255 * 255 * (255 - a)) >> 16;
  }
  picPutPixel((int)x, (int)y, (uint8_t)v);
}

bool decodePng(File &f) {
  gPngle = pngle_new();
  if (!gPngle) return false;
  gPngDone = false;
  picSW = 0; picSH = 0;
  pngle_set_init_callback(gPngle, pngInitCb);
  pngle_set_draw_callback(gPngle, pngDrawCb);
  pngle_set_done_callback(gPngle, pngDoneCb);
  uint8_t buf[1024];
  while (!gPngDone) {
    int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    if (pngle_feed(gPngle, buf, n) == -1) break;
  }
  bool ok = gPngDone;
  pngle_destroy(gPngle);
  gPngle = nullptr;
  return ok;
}

// ===== BMP (自写, 支持1/4/8/24/32bpp 无压缩) =====
bool decodeBmp(File &f) {
  uint8_t hdr[54];
  if (f.read(hdr, sizeof(hdr)) != sizeof(hdr)) return false;
  if (hdr[0] != 'B' || hdr[1] != 'M') return false;
  uint32_t dataOff = (uint32_t)hdr[10] | ((uint32_t)hdr[11] << 8) |
                     ((uint32_t)hdr[12] << 16) | ((uint32_t)hdr[13] << 24);
  int32_t w = (int32_t)hdr[18] | ((int32_t)hdr[19] << 8) |
              ((int32_t)hdr[20] << 16) | ((int32_t)hdr[21] << 24);
  int32_t h = (int32_t)hdr[22] | ((int32_t)hdr[23] << 8) |
              ((int32_t)hdr[24] << 16) | ((int32_t)hdr[25] << 24);
  uint16_t bpp = (uint16_t)(hdr[28] | (hdr[29] << 8));
  uint32_t comp = (uint32_t)hdr[30] | ((uint32_t)hdr[31] << 8) |
                  ((uint32_t)hdr[32] << 16) | ((uint32_t)hdr[33] << 24);
  if (w <= 0 || h == 0 || w > 8192 || (h > 8192 || h < -8192)) return false;
  if (comp != 0) return false;   // 仅支持无压缩 (BI_RGB)
  if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32) return false;
  bool topDown = (h < 0);
  uint32_t absH = (h < 0) ? (uint32_t)(-h) : (uint32_t)h;
  picSW = w;
  picSH = (int)absH;
  picCalcLayout();

  // 调色板 (bpp<=8)
  uint8_t pal[1024];
  if (bpp <= 8) {
    int entries = 1 << bpp;
    f.seek(54);
    f.read(pal, entries * 4);
  }
  f.seek(dataOff);
  int rowBytes = ((w * bpp + 31) / 32) * 4;
  uint8_t *row = (uint8_t *)malloc(rowBytes);
  if (!row) return false;
  bool ok = true;
  for (uint32_t ry = 0; ry < absH; ry++) {
    int sy = topDown ? (int)ry : (int)(absH - 1 - ry);
    if (f.read(row, rowBytes) != (size_t)rowBytes) { ok = false; break; }
    for (int sx = 0; sx < w; sx++) {
      uint8_t v = 128;
      switch (bpp) {
        case 1: {
          int idx = (row[sx >> 3] >> (7 - (sx & 7))) & 1;
          v = (77 * pal[idx * 4 + 2] + 150 * pal[idx * 4 + 1] + 29 * pal[idx * 4]) >> 8;
          break;
        }
        case 4: {
          uint8_t b = row[sx >> 1];
          int idx = (sx & 1) ? (b & 0x0F) : (b >> 4);
          v = (77 * pal[idx * 4 + 2] + 150 * pal[idx * 4 + 1] + 29 * pal[idx * 4]) >> 8;
          break;
        }
        case 8: {
          int idx = row[sx];
          v = (77 * pal[idx * 4 + 2] + 150 * pal[idx * 4 + 1] + 29 * pal[idx * 4]) >> 8;
          break;
        }
        case 24: {
          uint8_t *p = row + sx * 3;   // BGR
          v = (77 * p[2] + 150 * p[1] + 29 * p[0]) >> 8;
          break;
        }
        case 32: {
          uint8_t *p = row + sx * 4;   // BGRA
          v = (77 * p[2] + 150 * p[1] + 29 * p[0]) >> 8;
          break;
        }
      }
      picPutPixel(sx, sy, v);
    }
  }
  free(row);
  return ok;
}

// ===== 灰度 → 显示 (模式0: FS抖动黑白; 模式1: 硬件4G; 模式2: 硬件8G时间灰度) =====
static int16_t fsErrBuf[2][SCREEN_W + 2];

// 模式0: Floyd-Steinberg 误差扩散抖动 → 1bpp 位图 (旋转坐标)
void picRenderToBitmap() {
  memset(picOut, 0, SCREEN_W * SCREEN_H / 8);
  memset(fsErrBuf, 0, sizeof(fsErrBuf));
  for (int y = 0; y < SCREEN_H; y++) {
    int cur = y & 1, nxt = (y + 1) & 1;
    memset(fsErrBuf[nxt], 0, sizeof(fsErrBuf[nxt]));
    for (int x = 0; x < SCREEN_W; x++) {
      int v = picGray[y * SCREEN_W + x] + fsErrBuf[cur][x + 1];
      if (v < 0) v = 0;
      else if (v > 255) v = 255;
      bool black = (v >= 128);
      int e = v - (black ? 255 : 0);
      fsErrBuf[cur][x + 2] += (e * 7) / 16;
      fsErrBuf[nxt][x] += (e * 3) / 16;
      fsErrBuf[nxt][x + 1] += (e * 5) / 16;
      fsErrBuf[nxt][x + 2] += (e * 1) / 16;
      if (black) picOut[y * (SCREEN_W / 8) + (x >> 3)] |= (uint8_t)(0x80 >> (x & 7));
    }
  }
}

// 旋转坐标(296x128)灰度 → 面板坐标(128x296) 2bpp 打包 (每像素2位: 00=黑 11=白)
// 面板映射必须与 GxEPD2 标准路径的当前旋转一致, 否则灰度图相对黑白图会转180°:
//   旋转3 (0度):  面板 (px = y,   py = 295 - x)
//   旋转1 (180度): 面板 (px = 127-y, py = x)     (原固定此映射, 导致0度时灰度图翻转)
void picRotateToPanel2bpp() {
  memset(picGray2, 0, 128 * 296 / 4);
  bool flipped = rotationInverted;   // 跟随系统"屏幕角度"设置
  for (int y = 0; y < SCREEN_H; y++) {
    for (int x = 0; x < SCREEN_W; x++) {
      int v = picGray[y * SCREEN_W + x];
      uint8_t g = (uint8_t)(((uint32_t)v * 3 + 127) / 255);   // 0..3
      int px, py;
      if (flipped) { px = 127 - y; py = x; }
      else         { px = y;       py = 295 - x; }
      int idx = py * 32 + (px >> 2);
      int shift = 6 - (px & 3) * 2;
      picGray2[idx] = (uint8_t)((picGray2[idx] & ~(0x03 << shift)) | (g << shift));
    }
  }
}

// 模式2/3 (8G/16G): antirez 式时间灰度, 每轮3级, 面板坐标平面位1=黑
// 帧数基数按浓度缩放 (浓度=驱动时间: 越小越白), 对比度已提前作用于 picGray
//
// 算法要点 (参照 antirez/uc8151_micropython 原版逐条核对修正):
//   1) 每轮驱动级别 g+1..g+3 (原实现为 g..g+2, 差1级: 白色级别0在第0轮被驱动
//      变灰, 而最黑级别 greys-1 永远轮不到);
//   2) 平面位与LUT命令的对应: 位1=黑, prev→0x10(旧), cur→0x13(新),
//      (0,0)→0x21 ww, (1,1)→0x24 bb, (0,1)→0x23 wb, (1,0)→0x22 bw。
//      原实现把 WB/BW 两个槽位写反: 级别 g+2 落入 (1,0)=0帧 从不被驱动,
//      而"其余所有级别"(含纯白) 落入 (0,1) 每轮都被 wb帧 驱动 → 白色变灰!
//   3) 修正后: 每个像素全流程只驱动一次 (帧数 ∝ 级别: 越浅越少, 越深越多),
//      纯白(级别0)从不驱动, 其余像素本轮 (1,0)→0帧 完全不碰。
//   4) 每轮刷新后断电 (对齐 antirez: 每轮 PON→DRF→POF): 时间灰度的中间态像素
//      在电源持续开启时会被 VCOM 偏置缓慢推向黑 (实测"越刷越黑, 最后全黑"),
//      POF 关电让像素在无电场下稳定, 下一轮 PON 再驱动。
//   5) 轮次上限用 g+1 < greys, 避免 16G 多跑一轮 g=15 的全空轮 (该轮所有像素
//      都在"不碰"槽, 只白白多一次全屏刷新, 实测也会把画面推黑)。
void picRenderNG(int greys) {
  uint8_t *prev = picPlane;                    // 前 4736B (0x10 旧平面)
  uint8_t *cur = picPlane + 128 * 296 / 8;     // 后 4736B (0x13 新平面)
  bool flipped = rotationInverted;             // 面板映射跟随系统"屏幕角度"设置
  // 1. 全白底 (2bpp全白 + 4G LUT 刷新)
  memset(picGray2, 0xFF, 128 * 296 / 4);
  display.epd2.writeImage_4G(picGray2, 2, 0, 0, 128, 296);
  display.epd2.refreshGrey();
  display.epd2.powerOff();                     // 断电稳定白底
  // 2. 每轮处理级别 g+1, g+2, g+3 三级; 轮次浅→深
  for (int g = 0; g + 1 < greys; g += 3) {
    memset(prev, 0, 128 * 296 / 8);
    memset(cur, 0, 128 * 296 / 8);
    for (int y = 0; y < SCREEN_H; y++) {
      for (int x = 0; x < SCREEN_W; x++) {
        int v = picGray[y * SCREEN_W + x];
        int conv = (255 - v) * (greys - 1) / 255;   // 0(白)..greys-1(黑)
        int px, py;
        if (flipped) { px = 127 - y; py = x; }
        else         { px = y;       py = 295 - x; }
        int bi = py * 16 + (px >> 3);
        uint8_t bit = (uint8_t)(0x80 >> (px & 7));
        if (conv == g + 1) { /* WW (0,0): 本轮保持, 不设 */ }
        else if (conv == g + 2) { prev[bi] |= bit; cur[bi] |= bit; }  // BB (1,1) → bb帧
        else if (conv == g + 3) { cur[bi] |= bit; }                   // WB (0,1) → wb帧
        else { prev[bi] |= bit; }                                     // BW (1,0) → 0帧不动
      }
    }
    // 帧数 = 基础16帧 × 级别比例 × 浓度/100 (浓度=驱动时间); uint16防溢出
    uint16_t ww = (uint16_t)(((g + 1) * 16 / (greys - 1)) * picDensity / 100);
    uint16_t bb = (uint16_t)(((g + 2) * 16 / (greys - 1)) * picDensity / 100);
    uint16_t wb = (uint16_t)(((g + 3) * 16 / (greys - 1)) * picDensity / 100);
    if (ww > 255) ww = 255;
    if (bb > 255) bb = 255;
    if (wb > 255) wb = 255;
    display.epd2.writeGreyPlanes(prev, cur);
    display.epd2.setGreyLUT((uint8_t)ww, (uint8_t)bb, (uint8_t)wb, 0, (uint8_t)wb);
    display.epd2.refreshGrey();
    display.epd2.powerOff();   // 每轮后断电, 稳定中间态像素 (对齐antirez POF)
    esp_task_wdt_reset();   // 多轮灰度总耗时数十秒, 防Task看门狗复位
  }
}




// 按当前模式全刷显示图片 (等比缩放, 全刷保证灰度效果)
// strongClear=true 时先 OTP 全刷白彻底清除上一张残影 (~3.5s);
// 锁屏唤醒等场景传 false: 直接差分刷新图片, 避免先闪一次白屏
void picDisplayOut(bool strongClear = true) {
  if (!epdPowered) epdPowerOn();
  display.setRotation(currentRotation());   // 图片方向跟随系统"屏幕角度"设置
  if (strongClear) display.epd2.clearScreenStrong();   // 强清除残影 (~3.5s)
  display.epd2.setGreyDensity(picDensity);   // 浓度 → 4G LUT 帧数
  if (picMode == 0) {
    if (!picOut) return;
    display.setFullWindow();
    display.firstPage();
    do {
      display.fillScreen(GxEPD_WHITE);
      display.drawBitmap(0, 0, picOut, SCREEN_W, SCREEN_H, GxEPD_BLACK);
    } while (display.nextPage());
    display.setFullWindow();
  } else if (picMode == 1) {
    // 4G: 一次刷新
    if (!picGray2) return;
    picRotateToPanel2bpp();
    display.epd2.writeImage_4G(picGray2, 2, 0, 0, 128, 296);
    display.epd2.refreshGrey();
  } else if (picMode == 2) {
    // 8G: 三轮时间灰度
    if (!picGray2 || !picPlane) return;
    picRenderNG(8);
  } else {
    // 16G: 六轮时间灰度
    if (!picGray2 || !picPlane) return;
    picRenderNG(16);
  }
}

// 旋转当前图片: 仅更新旋转角度, 然后重新解码原文件并按角度旋转显示
// (始终以原始图片为基准, 不基于已缩放缓冲旋转, 无重采样累积损失)
bool showPicture(int idx, bool keepRotation);           // 前置声明
void refreshScreen(bool full);                           // 前置声明
void picRotateDisplay(bool cw) {
  if (picFiles.empty()) return;
  if (cw) picRotation = (picRotation + 90) % 360;          // UP 顺时针
  else    picRotation = (picRotation - 90 + 360) % 360;    // DN 逆时针
  showStatus("旋转中…");
  if (!showPicture(picSel, true)) {   // keepRotation: 保留角度, 重解码原图
    uiState = UI_PICTURES;
    refreshScreen(true);
  }
}

// 差异化对比: 围绕中灰(128)缩放灰度梯度, 数字越大 淡处更白/暗处更黑
void picApplyContrast() {
  if (picContrast == 100) return;
  for (int i = 0; i < SCREEN_W * SCREEN_H; i++) {
    int v = picGray[i];
    int d = (v - 128) * (int)picContrast / 100 + 128;
    if (d < 0) d = 0;
    else if (d > 255) d = 255;
    picGray[i] = (uint8_t)d;
  }
}

// 解码并显示第 idx 张图; keepRotation=true 时保留当前旋转角度 (旋转重显用),
// 否则打开新图时角度复位为默认方向 (跟随系统"屏幕角度"设置)
bool showPicture(int idx, bool keepRotation = false) {
  if (!picBuffersAlloc()) return false;   // 按需申请 (阅读时已释放, 堆充足)
  if (idx < 0 || idx >= (int)picFiles.size()) return false;
  if (!keepRotation) picRotation = rotationInverted ? 180 : 0;
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("图片解码需要读取SD卡");
  if (!sdPowerEnabled) return false;
  String path = String(PIC_DIR) + "/" + picFiles[idx];
  File f = SD_MMC.open(path);
  if (!f) { if (needPower) sdPowerOff(); return false; }
  memset(picGray, 255, SCREEN_W * SCREEN_H);   // 白色背景 (等比缩放留边为白, 不变形); picGray为指针, sizeof不可用
  String ext = getExtension(picFiles[idx]);
  bool ok = false;
  if (ext == "jpg" || ext == "jpeg") ok = decodeJpeg(f);
  else if (ext == "png") ok = decodePng(f);
  else if (ext == "bmp") ok = decodeBmp(f);
  f.close();
  if (needPower) sdPowerOff();
  if (!ok) return false;
  picApplyContrast();   // 差异化对比
  if (picMode == 0) picRenderToBitmap();
  picDisplayOut();
  return true;
}

// ==================== 锁屏封面 SPIFFS 缓存同步 ====================
// 开机/唤醒/更换封面时检查: SD上的封面与SPIFFS缓存是否一致 (文件名+大小+mtime);
// 不一致且图片<1MB → Core0 后台任务复制到 SPIFFS (不阻塞主进程)。
// 之后休眠封面直接从 SPIFFS 解码显示, 完全不用开SD。
volatile bool coverSyncRunning = false;
char coverSyncName[FILENAME_MAX_LEN];
uint32_t coverSyncSize = 0;
uint32_t coverSyncMtime = 0;
char coverSyncExt[8];

// Core0 后台任务: SD 封面 → SPIFFS 缓存 (SD电源自管理)
// 写完整性: bin 写完必须与源大小一致才写 meta, 否则删除缓存 (下次重同步),
// 避免"meta有效但bin损坏"导致休眠封面解码失败 → 回退SD → 显示日历。
void coverSyncTask(void* arg) {
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("同步锁屏封面到SPIFFS");
  if (sdPowerEnabled) {
    String src = String(PIC_DIR) + "/" + coverSyncName;
    File sf = SD_MMC.open(src, FILE_READ);
    if (sf) {
      uint32_t srcSize = sf.size();
      bool writeOk = false;
      File df = SPIFFS.open(COVER_CACHE_BIN, FILE_WRITE);
      if (df) {
        uint8_t buf[1024];
        while (sf.available()) {
          int n = sf.read(buf, sizeof(buf));
          if (n <= 0) break;
          if (df.write(buf, (size_t)n) != (size_t)n) break;
        }
        df.close();
        // 校验: SPIFFS 文件大小必须与源一致
        File vf = SPIFFS.open(COVER_CACHE_BIN, FILE_READ);
        if (vf) {
          writeOk = ((uint32_t)vf.size() == srcSize);
          vf.close();
        }
        if (!writeOk) {
          SPIFFS.remove(COVER_CACHE_BIN);
          SPIFFS.remove(COVER_CACHE_META);
          logWrite("[Warning]", "封面缓存写入不完整, 已删除待重同步");
        }
      }
      if (writeOk) {
        File mf = SPIFFS.open(COVER_CACHE_META, FILE_WRITE);
        if (mf) {
          mf.printf("%s\t%u\t%u\t%s\n", coverSyncName, coverSyncSize, coverSyncMtime, coverSyncExt);
          mf.close();
          logWrite("[Info]", "锁屏封面已缓存到SPIFFS: %s (%uB)", coverSyncName, coverSyncSize);
        } else {
          SPIFFS.remove(COVER_CACHE_BIN);
        }
      }
      sf.close();
    }
    if (needPower) sdPowerOff("封面缓存同步完成");
  }
  coverSyncRunning = false;
  vTaskDelete(nullptr);
}

// 检查封面缓存一致性 (SD需已上电); 不一致 → 启动后台复制
void coverCacheEnsure() {
  if (!sdPowerEnabled || !spiffsReady) return;
  if (coverSyncRunning) return;   // 同步进行中, 下次再查
  String name = "";
  if (SD_MMC.exists(COVER_FILE)) {
    File cf = SD_MMC.open(COVER_FILE);
    if (cf) { name = cf.readStringUntil('\n'); cf.close(); name.trim(); }
  }
  if (name.isEmpty()) return;   // 未设置封面
  String path = String(PIC_DIR) + "/" + name;
  File f = SD_MMC.open(path, FILE_READ);
  if (!f) return;
  uint32_t size = f.size();
  uint32_t mtime = (uint32_t)f.getLastWrite();
  f.close();
  if (size > COVER_CACHE_MAX_SIZE) return;   // 太大不缓存, 直接SD读
  String ext = getExtension(name);
  // 读缓存 meta 比较
  bool valid = false;
  if (SPIFFS.exists(COVER_CACHE_BIN) && SPIFFS.exists(COVER_CACHE_META)) {
    File mf = SPIFFS.open(COVER_CACHE_META);
    if (mf) {
      String line = mf.readStringUntil('\n');
      mf.close();
      line.trim();
      int t1 = line.indexOf('\t');
      if (t1 > 0) {
        String mn = line.substring(0, t1);
        int t2 = line.indexOf('\t', t1 + 1);
        if (t2 > 0) {
          uint32_t ms = (uint32_t)line.substring(t1 + 1, t2).toInt();
          int t3 = line.indexOf('\t', t2 + 1);
          if (t3 > 0) {
            uint32_t mm = (uint32_t)line.substring(t2 + 1, t3).toInt();
            if (mn == name && ms == size && mm == mtime) valid = true;
          }
        }
      }
    }
  }
  if (valid) return;   // 缓存一致, 无需同步
  // 启动后台复制任务 (Core0)
  strncpy(coverSyncName, name.c_str(), sizeof(coverSyncName) - 1);
  coverSyncName[sizeof(coverSyncName) - 1] = 0;
  coverSyncSize = size;
  coverSyncMtime = mtime;
  snprintf(coverSyncExt, sizeof(coverSyncExt), "%s", ext.c_str());
  coverSyncRunning = true;
  // 栈8192: SD复制+SPIFFS+logWrite 深层调用链, 4096实测栈溢出panic(Stack canary covSync)
  if (xTaskCreatePinnedToCore(coverSyncTask, "covSync", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
    coverSyncRunning = false;
    logWrite("[Warning]", "封面缓存任务创建失败");
  }
}

// 休眠封面: 优先读 SPIFFS 封面缓存 (不碰SD, 省电稳定), 缓存缺失/解码失败才从SD读
// 封面缓存由 coverCacheEnsure() 在开机/唤醒/换封面时后台同步 (Core0, 不阻塞主进程)
// 缓存解码失败 → 删除损坏缓存 (下次开机重新同步), 避免反复失败。
// showHint=true 时解锁提示栏画入灰度缓冲, 与封面图在同一次全刷内完成 (不再分开刷)
bool showSleepCover(bool showHint = false) {
  if (!picBuffersAllocLight()) return false;   // 轻量: 只分配当前模式所需 (省6~20KB, 提高成功率)
  picRotation = rotationInverted ? 180 : 0;
  bool ok = false;
  // 1) 优先 SPIFFS 封面缓存 (不碰SD, 省电稳定)
  if (spiffsReady && SPIFFS.exists(COVER_CACHE_BIN) && SPIFFS.exists(COVER_CACHE_META)) {
    String ext = "";
    File mf = SPIFFS.open(COVER_CACHE_META);
    if (mf) {
      String line = mf.readStringUntil('\n');
      mf.close();
      int t3 = line.lastIndexOf('\t');
      if (t3 >= 0) ext = line.substring(t3 + 1);
      ext.trim();
    }
    File img = SPIFFS.open(COVER_CACHE_BIN, FILE_READ);
    if (img) {
      memset(picGray, 255, SCREEN_W * SCREEN_H);
      if (ext == "jpg" || ext == "jpeg") ok = decodeJpeg(img);
      else if (ext == "png") ok = decodePng(img);
      else if (ext == "bmp") ok = decodeBmp(img);
      img.close();
    }
    if (!ok) {
      // 缓存损坏: 删除, 下次 coverCacheEnsure 重新同步
      SPIFFS.remove(COVER_CACHE_BIN);
      SPIFFS.remove(COVER_CACHE_META);
      logWrite("[Warning]", "SPIFFS封面缓存损坏, 已删除待重同步");
    } else {
      logWrite("[Info]", "封面缓存解码(%s): 成功", ext.c_str());
    }
  } else {
    logWrite("[Info]", "SPIFFS封面缓存不存在, 直接从SD读取");
  }
  // 2) 缓存缺失/解码失败 → 从 SD 读取 (只试1次快速失败, 不空耗重试)
  if (!ok) {
    bool needPower = !sdPowerEnabled;
    if (needPower) sdPowerOn("休眠封面需要从SD卡读取", 1);
    if (!sdPowerEnabled) return false;
    if (!SD_MMC.exists(COVER_FILE)) { if (needPower) sdPowerOff("无封面设置"); return false; }
    File cf = SD_MMC.open(COVER_FILE);
    if (!cf) { if (needPower) sdPowerOff(); return false; }
    String name = cf.readStringUntil('\n');
    cf.close();
    name.trim();
    if (name.isEmpty()) { if (needPower) sdPowerOff(); return false; }
    String path = String(PIC_DIR) + "/" + name;
    File img = SD_MMC.open(path);
    if (img) {
      memset(picGray, 255, SCREEN_W * SCREEN_H);
      String ext = getExtension(name);
      if (ext == "jpg" || ext == "jpeg") ok = decodeJpeg(img);
      else if (ext == "png") ok = decodePng(img);
      else if (ext == "bmp") ok = decodeBmp(img);
      img.close();
    }
    if (needPower) sdPowerOff();
  }
  if (!ok) return false;
  picApplyContrast();   // 差异化对比
  if (showHint) drawUnlockHintBarToGray();   // 提示栏画入同一次全刷
  if (picMode == 0) picRenderToBitmap();
  picDisplayOut(false);   // 锁屏/唤醒: 不先刷白屏, 直接差分刷图 (唤醒不再闪白)
  return true;
}

// 图片列表页
void drawPictures() {
  drawTopBar("图片浏览");
  if (picFiles.empty()) {
    centerText("未找到图片", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2 - 6);
    centerText("请将图片放入 " PIC_DIR " 文件夹", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 14);
    return;
  }
  if (picSel < picScroll) picScroll = picSel;
  else if (picSel >= picScroll + VISIBLE_LIST) picScroll = picSel - VISIBLE_LIST + 1;
  int itemTop = CONTENT_TOP;
  for (int i = 0; i < VISIBLE_LIST; i++) {
    int idx = picScroll + i;
    if (idx >= (int)picFiles.size()) break;
    bool selected = (idx == picSel);
    bool isCover = (coverName.length() > 0 && picFiles[idx] == coverName);
    char sizeStr[16];
    formatFileSize(picSizes[idx], sizeStr, sizeof(sizeStr));
    String ext = getExtension(picFiles[idx]);
    // 右侧信息: [锁屏封面](wqy12中文) + 大小(6x12) + 扩展名(6x12)
    int coverW = 0;
    if (isCover) coverW = getStringWidth("[锁屏封面]", u8g2_font_wqy12_t_gb2312) + 4;
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    int fmtW = getStringWidth(ext.c_str(), u8g2_font_6x12_tf);
    int sizeW = getStringWidth(sizeStr, u8g2_font_6x12_tf);
    int fmtX = SCREEN_W - 2 - fmtW;
    int sizeX = fmtX - 6 - sizeW - coverW;
    if (selected) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    String name = truncateName(picFiles[idx], sizeX - 12, u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(6, itemTop + 12);
    u8g2Fonts.print(name);
    if (isCover) {
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(sizeX, itemTop + 12);
      u8g2Fonts.print("[锁屏封面]");
    }
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    u8g2Fonts.setCursor(sizeX + coverW, itemTop + 12);
    u8g2Fonts.print(sizeStr);
    u8g2Fonts.setCursor(fmtX, itemTop + 12);
    u8g2Fonts.print(ext);
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  centerText("UP/DN选择 MID打开 长按MID设置", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

// ==================== 阅读: 排版与索引 ====================
// 排版与检测一律基于 char 缓冲区实现, 避免逐字符/逐行 String 堆分配,
// 索引构建与翻页排版速度大幅提升 (原文逐字符 substring 分配)。

// 当前布局标签 (字号/缩进/字体/版本 → 参与索引文件名与头部校验)
uint32_t layoutTag() {
  uint32_t h = 2166136261u;
  uint8_t b[4] = { (uint8_t)fontSizeIdx, (uint8_t)(prefIndent ? 1 : 0),
                   (uint8_t)fontFamilyIdx, (uint8_t)LAYOUT_VERSION };
  for (int i = 0; i < 4; i++) { h ^= b[i]; h *= 16777619u; }
  return h;
}

// 生成当前布局对应的索引文件名 (内容hash64 + 排版参数 + 版本)
// 文件内容不变 → hash64 不变 → 索引名不变 → 缓存永远命中, 不再重建
void makeIndexName(char *buf, size_t n) {
  snprintf(buf, n, INDEX_DIR "/%016llx_%d_%d_%d_v%d.idx",
           (unsigned long long)book.fileHash, fontSizeIdx, prefIndent ? 1 : 0,
           fontFamilyIdx, LAYOUT_VERSION);
}

// ===== 缓存校验文件 .SystemBookData =====
// 与索引同名同目录: <索引名>.SystemBookData, 内容:
//   索引文件MD5 + 字体/字号/缩进/布局版本 等影响排版的信息。
// 每次读取索引时校验: 命中 → 缓存有效, 无需重建索引;
// 不命中(文件缺失/MD5不符/排版参数变更) → 重建。
// 解决"每次重启/唤醒都重新制作缓存、页码归零"的问题:
// 只要不改字体/字高/缩进, 索引一次制作永久复用。
#define SYSTEM_DATA_SUFFIX ".SystemBookData"

// 索引构建完成后调用: 写校验文件 (SD需已上电)
void saveSystemBookData() {
  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  char md5s[33];
  if (!md5FileHex(idxName, md5s)) return;
  char sysName[64];
  snprintf(sysName, sizeof(sysName), "%s%s", idxName, SYSTEM_DATA_SUFFIX);
  File f = SD_MMC.open(sysName, FILE_WRITE);
  if (!f) return;
  f.printf("MD5=%s\n", md5s);
  f.printf("HASH64=%016llx\n", (unsigned long long)book.fileHash);
  f.printf("FONTSIZE=%d\n", fontSizeIdx);
  f.printf("FONTHEIGHT=%d\n", fontHeight());
  f.printf("FONTFAMILY=%d\n", fontFamilyIdx);
  f.printf("INDENT=%d\n", prefIndent ? 1 : 0);
  f.printf("LAYOUTV=%d\n", LAYOUT_VERSION);
  f.printf("PAGES=%u\n", book.totalPages);
  f.close();
  logWrite("[Info]", "缓存校验文件已写入: %s", sysName);
}

// 校验 .SystemBookData 与索引/当前排版是否一致 (SD需已上电)
bool checkSystemBookData() {
  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  char sysName[64];
  snprintf(sysName, sizeof(sysName), "%s%s", idxName, SYSTEM_DATA_SUFFIX);
  if (!SD_MMC.exists(sysName)) return false;
  File f = SD_MMC.open(sysName);
  if (!f) return false;
  char md5s[33] = "";
  char hash64s[20] = "";
  int fsize = -1, ffam = -1, fh = -1, indent = -1, lv = -1;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.startsWith("MD5=")) snprintf(md5s, sizeof(md5s), "%s", line.substring(4).c_str());
    else if (line.startsWith("HASH64=")) snprintf(hash64s, sizeof(hash64s), "%s", line.substring(7).c_str());
    else if (line.startsWith("FONTSIZE=")) fsize = line.substring(9).toInt();
    else if (line.startsWith("FONTHEIGHT=")) fh = line.substring(11).toInt();
    else if (line.startsWith("FONTFAMILY=")) ffam = line.substring(11).toInt();
    else if (line.startsWith("INDENT=")) indent = line.substring(7).toInt();
    else if (line.startsWith("LAYOUTV=")) lv = line.substring(8).toInt();
  }
  f.close();
  if (md5s[0] == 0) return false;
  // 内容hash64 必须与当前文件一致 (文件内容变了 → 不命中 → 重建)
  char wantHash[20];
  snprintf(wantHash, sizeof(wantHash), "%016llx", (unsigned long long)book.fileHash);
  if (hash64s[0] && strcmp(hash64s, wantHash) != 0) return false;
  if (fsize != (int)fontSizeIdx || fh != fontHeight()) return false;
  if (ffam != (int)fontFamilyIdx || indent != (prefIndent ? 1 : 0)) return false;
  if (lv != LAYOUT_VERSION) return false;
  char now[33];
  if (!md5FileHex(idxName, now)) return false;
  if (strcmp(now, md5s) != 0) return false;
  return true;
}

// 多字节字符是否为标点 (字节级比较, 无堆分配)
bool isPunctBuf(const char *s, int len) {
  if (len == 1) {
    char c = s[0];
    return c=='.'||c=='!'||c=='?'||c==';'||c==','||c==':'||c=='"'||c=='\''||
           c==')'||c==']'||c=='}';
  }
  if (len == 3) {
    uint32_t v = ((uint32_t)(uint8_t)s[0] << 16) | ((uint32_t)(uint8_t)s[1] << 8) | (uint32_t)(uint8_t)s[2];
    switch (v) {
      case 0xE38082: case 0xEFBC81: case 0xEFBC9F: case 0xEFBC9B: case 0xEFBC8C:
      case 0xE38081: case 0xE280A6: case 0xE3808B: case 0xE38091: case 0xE3808F:
      case 0xE2809D: case 0xE28099:
        return true;
    }
  }
  return false;
}

// 数字 (ASCII 或中文数字, 字节级比较)
bool isNumeralBuf(const char *s, int len) {
  if (len == 1 && s[0] >= '0' && s[0] <= '9') return true;
  if (len == 3) {
    uint32_t v = ((uint32_t)(uint8_t)s[0] << 16) | ((uint32_t)(uint8_t)s[1] << 8) | (uint32_t)(uint8_t)s[2];
    switch (v) {
      case 0xE99BB6: case 0xE4B880: case 0xE4BA8C: case 0xE4B889: case 0xE59B9B:
      case 0xE4BA94: case 0xE585AD: case 0xE4B883: case 0xE585AB: case 0xE4B99D:
      case 0xE58D81: case 0xE799BE: case 0xE58D83: case 0xE4B887: case 0xE4B8A4:
        return true;
    }
  }
  return false;
}

// 判断是否为章节标题行 ("第X章/回/节/卷/篇/集/部...", 字节级比较)
bool isChapterTitleBuf(const char *s, int len) {
  int i = 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t')) i++;   // 跳过前导空白 (原 trim)
  if (len - i < 3) return false;
  if ((uint8_t)s[i] != 0xE7 || (uint8_t)s[i+1] != 0xAC || (uint8_t)s[i+2] != 0xAC) return false;  // 第
  i += 3;
  int digits = 0;
  while (i < len) {
    int cl = utf8CharLen((uint8_t)s[i]);
    if (i + cl > len) cl = len - i;
    if (isNumeralBuf(s + i, cl)) { digits++; i += cl; continue; }
    if (digits > 0 && cl == 3) {
      uint32_t v = ((uint32_t)(uint8_t)s[i] << 16) | ((uint32_t)(uint8_t)s[i+1] << 8) | (uint32_t)(uint8_t)s[i+2];
      if (v == 0xE7ABA0 || v == 0xE59B9E || v == 0xE88A82 || v == 0xE58DB7 ||
          v == 0xE7AF87 || v == 0xE99B86 || v == 0xE983A8) return true;  // 章回节卷篇集部
    }
    break;
  }
  return false;
}

// 当前正文字体的 ASCII 字符宽度表 (+1px 规则已含)
// 在 Core1 上预计算, Core0 构建任务只查表, 避免双核并发访问 u8g2 状态
int8_t asciiWidth[128];
bool asciiWidthValid = false;

void rebuildAsciiWidths() {
  u8g2Fonts.setFont(chineseFont());
  for (int c = 0; c < 128; c++) {
    char tmp[2] = { (char)c, 0 };
    int w = u8g2Fonts.getUTF8Width(tmp);
    asciiWidth[c] = (int8_t)((w > 0) ? w + 1 : fontHeight() + 1);
  }
  asciiWidthValid = true;
}

// 逐字符按像素宽度换行 (纯函数: 输入行内起点, 返回本显示行结束位置, 不修改入参)
// 宽度: 主字体测量 +1px 与 TidelUI 渲染宽度一致; 中文点阵字体全角等宽直接按全角计宽,
// 仅 ASCII 需要真实测宽 —— 走预计算查表, 构建任务(Core0)不做任何 u8g2 调用。
int wrapLineBuf(const char *s, int len, int startPos, int maxW) {
  if (startPos >= len) return startPos;
  int pos = startPos, curW = 0;
  int lastGood = startPos, lastCharPos = startPos;
  while (pos < len) {
    int cl = utf8CharLen((uint8_t)s[pos]);
    if (pos + cl > len) cl = len - pos;
    int w;
    if ((uint8_t)s[pos] < 0x80) {
      w = asciiWidthValid ? (int)asciiWidth[(uint8_t)s[pos]] : (fontHeight() + 1);
    } else {
      w = fontHeight();   // 多字节字符(中文/日文/韩文/全角标点): 全角等宽
    }
    if (curW + w > maxW) break;
    curW += w;
    lastGood = pos + cl;
    lastCharPos = pos;
    pos += cl;
  }
  if (lastGood == startPos && pos > startPos) lastGood = pos;
  // 标点不悬挂: 若下一字符是标点, 回退一行
  if (lastGood < len) {
    int cl = utf8CharLen((uint8_t)s[lastGood]);
    if (lastGood + cl > len) cl = len - lastGood;
    if (isPunctBuf(s + lastGood, cl) && lastCharPos > startPos) lastGood = lastCharPos;
  }
  return lastGood;
}

// 块读取一行到缓冲区 (上限1024B防内存爆炸, 超长行切断丢弃剩余直到换行; 去掉 \r)
// 输出阶段统一做"缺字映射": 破折号 —— (U+2014/2015) → "--" (两个减号),
// 间隔点 · (U+00B7) → "." (英文句号), 全角空格 (U+3000) → 半角空格。
// 索引构建与正文渲染都走本函数, 保证排版宽度一致。
// 用 File::read 批量读 (readBytes 是逐字节走 newlib stdio, 慢10~50倍)
int idxReadLineBuf(File &f, char *buf, int cap) {
  int total = 0;
  while (total < cap - 1) {
    int n = f.read((uint8_t*)idxReadBuf, sizeof(idxReadBuf));
    if (n <= 0) break;                       // EOF
    char *nl = (char*)memchr(idxReadBuf, '\n', n);
    if (nl) {
      int len = nl - idxReadBuf;
      int keep = n - len - 1;                // 换行符后的剩余字节
      int take = (len < cap - 1 - total) ? len : (cap - 1 - total);
      memcpy(buf + total, idxReadBuf, take);
      total += take;
      if (keep > 0) f.seek(f.position() - keep);
      break;
    }
    int take = (n < cap - 1 - total) ? n : (cap - 1 - total);
    memcpy(buf + total, idxReadBuf, take);
    total += take;
  }
  // 去 \r + 缺字映射 (原地压缩, 输出位置 ≤ 输入位置, 安全)
  int out = 0;
  for (int i = 0; i < total; i++) {
    uint8_t c = (uint8_t)buf[i];
    if (c == '\r') continue;
    // — (E2 80 94) / ― (E2 80 95) → "--"
    if (c == 0xE2 && i + 2 < total && (uint8_t)buf[i + 1] == 0x80 &&
        ((uint8_t)buf[i + 2] == 0x94 || (uint8_t)buf[i + 2] == 0x95)) {
      buf[out++] = '-'; buf[out++] = '-';
      i += 2;
      continue;
    }
    // · (C2 B7) → "."
    if (c == 0xC2 && i + 1 < total && (uint8_t)buf[i + 1] == 0xB7) {
      buf[out++] = '.';
      i += 1;
      continue;
    }
    // 全角空格 (E3 80 80) → 半角空格
    if (c == 0xE3 && i + 2 < total && (uint8_t)buf[i + 1] == 0x80 && (uint8_t)buf[i + 2] == 0x80) {
      buf[out++] = ' ';
      i += 2;
      continue;
    }
    buf[out++] = (char)c;
  }
  // 超长行被截断时: 若行尾是半个 UTF-8 字符, 回退丢弃, 避免渲染出 "?"
  if (total >= cap - 1) {
    int j = out;
    while (j > 0 && ((uint8_t)buf[j - 1] & 0xC0) == 0x80) j--;   // 跳过延续字节
    if (j > 0 && (uint8_t)buf[j - 1] >= 0xC0) {
      int need = utf8CharLen((uint8_t)buf[j - 1]);
      if (out - (j - 1) < need) out = j - 1;   // 该字符不完整 → 整字符丢弃
    }
  }
  buf[out] = '\0';
  return out;
}

// 指纹 = 文件大小 + 修改时间 (FNV-1a 32)
// 注意: 仅供删除书籍时清理旧格式索引, 不再用于索引命名/进度匹配
uint32_t computeFingerprint(uint32_t size, uint32_t mtime) {
  uint32_t h = 2166136261u;
  uint8_t b[8];
  memcpy(b, &size, 4);
  memcpy(b + 4, &mtime, 4);
  for (int i = 0; i < 8; i++) { h ^= b[i]; h *= 16777619u; }
  return h;
}

// 全文内容 hash64: SHA256 (mbedtls, ESP32硬件SHA加速) 前8字节。
// 流式读取, 文件内容不变则结果永远不变。索引名与进度匹配均基于它 →
// 只要不改文件内容就永不重建索引, 修改/损坏了也立刻不匹配自动重建。
// 注: 由旧 FNV-1a64 算法升级而来 (硬件加速下大文件哈希更快, 且碰撞率更低);
//     升级后旧索引全部失效, 首次打开各书会重建一次 (已接受该成本)。
// 调用前 f 已打开, 读完位置在文件尾。
uint64_t computeFileHash64(File& f) {
  if (!f) return 0;
  f.seek(0);
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);   // is224=0 → SHA-256
  uint8_t buf[1024];
  while (f.available()) {
    int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    mbedtls_sha256_update(&ctx, buf, (size_t)n);
  }
  uint8_t hash[32];
  mbedtls_sha256_finish(&ctx, hash);
  mbedtls_sha256_free(&ctx);
  uint64_t h = 0;
  for (int i = 0; i < 8; i++) h = (h << 8) | hash[i];   // 取 SHA256 前8字节
  return h;
}

// 计算文件 SHA256 十六进制 (用于开机整理去重比较), out 需 ≥65B
bool sha256FileHex(const char *path, char *out) {
  File f = SD_MMC.open(path);
  if (!f) return false;
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  uint8_t buf[1024];
  while (f.available()) {
    int n = f.read(buf, sizeof(buf));
    if (n <= 0) break;
    mbedtls_sha256_update(&ctx, buf, (size_t)n);
  }
  uint8_t hash[32];
  mbedtls_sha256_finish(&ctx, hash);
  mbedtls_sha256_free(&ctx);
  f.close();
  for (int i = 0; i < 32; i++) sprintf(out + i * 2, "%02x", hash[i]);
  out[64] = '\0';
  return true;
}

// ===== 分片索引构建 (主核协程) =====

// 启动分片构建 (打开文件+索引输出, 初始化状态; SD需已上电)
// 写出 v2 索引: 16B头部占位 → 页记录 → (完成后回填头部+追加章节表)
bool startIndexBuild(const String& filename, uint32_t centerPage) {
  if (!SD_MMC.exists(INDEX_DIR)) {
    if (!SD_MMC.mkdir(INDEX_DIR)) {
      Serial.println("创建索引目录失败");
      return false;
    }
  }
  String filePath = String(NOVEL_DIR) + "/" + filename;
  idxFileIn = SD_MMC.open(filePath);
  if (!idxFileIn) return false;
  if (idxFileIn.size() == 0) {   // 空文件/损坏: 快速失败, 避免写出0页废索引
    idxFileIn.close();
    Serial.println("索引构建失败: 文件为空");
    return false;
  }

  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  idxFileOut = SD_MMC.open(idxName, FILE_WRITE);
  if (!idxFileOut) { idxFileIn.close(); return false; }

  // 头部占位 (magic, totalPages, chapterCount, layoutTag)
  uint32_t magic = INDEX_MAGIC;
  uint32_t zero = 0;
  idxFileOut.write((uint8_t*)&magic, 4);
  idxFileOut.write((uint8_t*)&zero, 4);
  idxFileOut.write((uint8_t*)&zero, 4);
  uint32_t tag = layoutTag();
  idxFileOut.write((uint8_t*)&tag, 4);

  chapters.clear();
  pendingOpenFilename = filename;
  pendingOpenPage = centerPage;
  indexTotalBytes = idxFileIn.size();
  indexDoneBytes = 0;
  idxLinesInPage = 0;
  idxFirstLineInPage = true;
  idxPageStartOffset = 0;
  idxStartLineOffset = 0;
  idxTotalPages = 0;
  indexOk = false;
  indexFinished = false;
  indexRunning = true;
  return true;
}

// 处理一片 (最多~128KB), 返回true=完成
// 双核下单片可做大: 进度刷新由另一核负责, 任务只需每片让出一次CPU
bool idxBuildChunk() {
  int maxW = SCREEN_W - 2 * TEXT_MARGIN_X - (prefIndent ? fontHeight() * 2 : 0);
  uint32_t chunkStart = idxFileIn.position();
  char lineBuf[1152];
  while (idxFileIn.available() && (idxFileIn.position() - chunkStart) < 131072) {
    uint32_t lineStart = idxFileIn.position();
    int lineLen = idxReadLineBuf(idxFileIn, lineBuf, sizeof(lineBuf));

    // 章节检测 (收集全部章节, 随索引持久化, 打开时无需再扫正文)
    if (isChapterTitleBuf(lineBuf, lineLen)) {
      if ((int)chapters.size() < MAX_CHAPTERS) {
        Chapter c;
        c.page = idxTotalPages;
        strncpy(c.title, lineBuf, 63);
        c.title[63] = '\0';
        chapters.push_back(c);
      }
    }

    int pos = 0;
    uint8_t dispIdxInLine = 0;   // 当前物理行内的显示行序号
    while (pos < lineLen) {
      int end = wrapLineBuf(lineBuf, lineLen, pos, maxW);
      if (end <= pos) break;
      if (idxLinesInPage == 0 && idxFirstLineInPage) {
        idxPageStartOffset = lineStart;
        idxStartLineOffset = dispIdxInLine;   // 页可能从物理行中间的显示行开始
        idxFirstLineInPage = false;
      }
      dispIdxInLine++;
      idxLinesInPage++;
      if (idxLinesInPage >= (uint32_t)linesPerPage()) {
        uint8_t rec[5];
        memcpy(rec, &idxPageStartOffset, 4);
        rec[4] = idxStartLineOffset;
        idxFileOut.write(rec, 5);
        idxTotalPages++;
        idxLinesInPage = 0;
        idxFirstLineInPage = true;
      }
      pos = end;
    }
  }
  indexDoneBytes = idxFileIn.position();

  if (!idxFileIn.available()) {
    // 收尾: 补最后一页记录 → 回填头部 → 追加章节表 → 关闭
    if (idxLinesInPage > 0) {
      uint8_t rec[5];
      memcpy(rec, &idxPageStartOffset, 4);
      rec[4] = idxStartLineOffset;
      idxFileOut.write(rec, 5);
      idxTotalPages++;
    }
    idxFileOut.seek(4);
    idxFileOut.write((uint8_t*)&idxTotalPages, 4);
    uint32_t cc = (uint32_t)chapters.size();
    idxFileOut.write((uint8_t*)&cc, 4);
    uint32_t tag = layoutTag();
    idxFileOut.write((uint8_t*)&tag, 4);
    idxFileOut.seek(INDEX_HEADER_LEN + (uint64_t)idxTotalPages * 5);
    for (size_t i = 0; i < chapters.size(); i++) {
      idxFileOut.write((uint8_t*)&chapters[i].page, 4);
      uint8_t tl = 0;
      while (tl < 63 && chapters[i].title[tl]) tl++;
      idxFileOut.write(&tl, 1);
      idxFileOut.write((uint8_t*)chapters[i].title, tl);
    }
    idxFileOut.close();
    idxFileIn.close();
    book.totalPages = idxTotalPages;
    indexDoneBytes = indexTotalBytes;
    indexOk = (idxTotalPages > 0 || chapters.size() > 0);
    indexFinished = true;
    indexRunning = false;
    saveSystemBookData();   // 写缓存校验文件, 下次打开命中则不再重建索引
    Serial.printf("索引构建完成: %u 页, 章节 %u 个\n", idxTotalPages, chapters.size());
    return true;
  }
  return false;
}

// Core0 索引构建任务: 只处理SD文件, 绝不触碰EPD/显示
// 每片处理完让出CPU (vTaskDelay), 避免 IDLE0 看门狗
void indexBuildTask(void *arg) {
  while (indexRunning) {
    esp_task_wdt_reset();
    if (idxBuildChunk()) break;   // 完成: idxBuildChunk 内部已置 indexFinished/indexRunning
    vTaskDelay(1);
  }
  indexTaskHandle = nullptr;
  vTaskDelete(nullptr);           // 自删, loop(Core1) 通过 indexFinished 收尾
}

// 载入索引元信息 (校验魔数、布局标签与 .SystemBookData 缓存校验文件,
// 任一不符视为无效 → 触发重建)
bool loadIndexMeta() {
  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  if (!SD_MMC.exists(idxName)) return false;
  File idxFile = SD_MMC.open(idxName);
  if (!idxFile) return false;
  uint32_t magic = 0, tp = 0, cc = 0, tag = 0;
  idxFile.read((uint8_t*)&magic, 4);
  idxFile.read((uint8_t*)&tp, 4);
  idxFile.read((uint8_t*)&cc, 4);
  idxFile.read((uint8_t*)&tag, 4);
  uint32_t fsize = idxFile.size();
  idxFile.close();
  if (magic != INDEX_MAGIC || tag != layoutTag()) return false;
  if (INDEX_HEADER_LEN + (uint64_t)tp * 5 > fsize) return false;   // 页记录区越界 → 损坏
  if (!checkSystemBookData()) {   // 缓存校验: 命中才认为索引有效
    logWrite("[Info]", "缓存校验未命中, 需要重建索引");
    return false;
  }
  book.totalPages = tp;
  return tp > 0;
}

// 从索引文件载入章节表 (打开书籍的快速路径, 不遍历正文)
void loadChaptersFromIndex() {
  chapters.clear();
  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  File f = SD_MMC.open(idxName);
  if (!f) return;
  uint32_t magic = 0, tp = 0, cc = 0, tag = 0;
  f.read((uint8_t*)&magic, 4);
  f.read((uint8_t*)&tp, 4);
  f.read((uint8_t*)&cc, 4);
  f.read((uint8_t*)&tag, 4);
  uint32_t fsize = f.size();
  if (magic != INDEX_MAGIC || tag != layoutTag()) { f.close(); return; }
  if (INDEX_HEADER_LEN + (uint64_t)tp * 5 > fsize) { f.close(); return; }
  // 章节区字节数上限校验 (防截断文件读越界)
  uint64_t chBytes = fsize - (INDEX_HEADER_LEN + (uint64_t)tp * 5);
  if (cc > MAX_CHAPTERS) cc = MAX_CHAPTERS;
  if ((uint64_t)cc * 68 > chBytes) cc = (uint32_t)(chBytes / 68);
  if (!f.seek(INDEX_HEADER_LEN + (uint64_t)tp * 5)) { f.close(); return; }
  for (uint32_t i = 0; i < cc; i++) {
    uint32_t pg = 0;
    uint8_t tl = 0;
    if (f.read((uint8_t*)&pg, 4) != 4) break;
    if (f.read(&tl, 1) != 1) break;
    if (tl > 63) tl = 63;
    Chapter c;
    c.page = pg;
    c.title[0] = '\0';
    size_t n = f.read((uint8_t*)c.title, tl);
    c.title[n > 0 ? n : 0] = '\0';
    chapters.push_back(c);
  }
  f.close();
}

// 从已定位的正文文件读取一页 (首物理行跳过 lineOffset 个显示行, 之后继续取行)
// 页行数严格按 linesPerPage() 与索引构建一致, 避免跨页重叠/跳行
bool readPageFromFile(File &txtFile, uint8_t lineOffset, CachedPage& page) {
  page.lineCount = 0;
  int maxW = SCREEN_W - 2 * TEXT_MARGIN_X - (prefIndent ? fontHeight() * 2 : 0);
  int L = linesPerPage();
  char lineBuf[1152];

  // 取一行到 page.lines: 按 UTF-8 字符边界截断, 行尾绝不留半个字符
  auto takeLine = [&](const char *lb, int lineLen, int &pos) -> bool {
    if (pos >= lineLen) return false;
    int end = wrapLineBuf(lb, lineLen, pos, maxW);
    if (end <= pos) return false;
    int clen = end - pos;
    if (clen >= MAX_CHARS_PER_LINE - 1) {
      clen = MAX_CHARS_PER_LINE - 1;
      // 回退到完整 UTF-8 字符边界 (避免行尾半个字符渲染成 "?")
      while (clen > 0 && ((uint8_t)lb[pos + clen] & 0xC0) == 0x80) clen--;
      if (clen > 0 && (uint8_t)lb[pos + clen - 1] >= 0xC0) {
        // 行尾可能是"首字节+延续字节"的不完整字符, 一并回退
        int j = clen - 1;
        while (j > 0 && ((uint8_t)lb[pos + j - 1] & 0xC0) == 0x80) j--;
        if (j >= 0 && (uint8_t)lb[pos + j] >= 0xC0) {
          int need = utf8CharLen((uint8_t)lb[pos + j]);
          if (clen - j < need) clen = j;
        }
      }
      if (clen <= 0) return false;
    }
    memcpy(page.lines[page.lineCount], lb + pos, clen);
    page.lines[page.lineCount][clen] = '\0';
    page.lineCount++;
    pos = end;
    return true;
  };

  // 第一物理行: 跳过 lineOffset 个显示行后开始取
  int lineLen = idxReadLineBuf(txtFile, lineBuf, sizeof(lineBuf));
  int pos = 0;
  uint8_t skipped = 0;
  while (pos < lineLen && page.lineCount < L) {
    int end = wrapLineBuf(lineBuf, lineLen, pos, maxW);
    if (end <= pos) break;
    if (skipped < lineOffset) { skipped++; pos = end; continue; }
    if (!takeLine(lineBuf, lineLen, pos)) pos = end;   // 防御: 失败也推进, 防死循环
  }
  // 继续后续物理行直到页满
  while (page.lineCount < L && txtFile.available()) {
    lineLen = idxReadLineBuf(txtFile, lineBuf, sizeof(lineBuf));
    pos = 0;
    while (pos < lineLen && page.lineCount < L) {
      if (!takeLine(lineBuf, lineLen, pos)) break;
    }
  }
  return page.lineCount > 0;
}

// 从SD读取一页到缓存 (索引seek + 文本排版)
bool readPageFromSD(uint32_t pageNum, CachedPage& page) {
  if (!sdPowerEnabled) return false;
  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  File idxFile = SD_MMC.open(idxName);
  if (!idxFile) return false;
  if (!idxFile.seek(INDEX_HEADER_LEN + (uint64_t)pageNum * 5)) { idxFile.close(); return false; }
  uint32_t phyOffset;
  uint8_t lineOffset;
  idxFile.read((uint8_t*)&phyOffset, 4);
  idxFile.read(&lineOffset, 1);
  idxFile.close();

  String filePath = String(NOVEL_DIR) + "/" + String(book.filename);
  File txtFile = SD_MMC.open(filePath);
  if (!txtFile) return false;
  if (!txtFile.seek(phyOffset)) { txtFile.close(); return false; }
  bool ok = readPageFromFile(txtFile, lineOffset, page);
  txtFile.close();
  return ok;
}

// 分配缓存 (优先350页, 内存不足时降级; 最低保证50页)
// 前置: 图片缓冲已释放 (阅读态与图片态互斥), 否则大块申请会被碎片卡死
bool allocPageCache() {
  if (pageCache) { free(pageCache); pageCache = nullptr; }
  const int sizes[] = { WINDOW_SIZE, 220, 150, 100, 70, 50 };
  for (int s : sizes) {
    void *p = malloc((size_t)s * sizeof(CachedPage));
    if (p) {
      pageCache = (CachedPage*)p;
      windowSize = s;
      Serial.printf("页缓存分配: %d 页 (%d KB), 剩余堆=%u\n",
                    s, (int)((size_t)s * sizeof(CachedPage) / 1024),
                    (unsigned)ESP.getFreeHeap());
      return true;
    }
  }
  Serial.printf("页缓存分配失败! 剩余堆=%u\n", (unsigned)ESP.getFreeHeap());
  return false;
}

// 重建窗口: 以anchor为中心 (前1/7后6/7), 重叠页直接复用
// 省电: 本次SD会话期间顺带把进度(EEPROM+RTCRAM→SD页码文件)与日志一并落盘,
// 之后立即断电, 杜绝"重建一次开两次VCC"的浪费。
bool saveProgressSd();   // 前置声明
void saveProgressAll(bool forceEeprom = false);  // 前置声明 (定义见 进度保存区)
void markReadingSdFail();   // 前置声明 (定义见 进度保存区)
void rebuildWindow(uint32_t anchor) {
  if (!bookOpen) return;
  if (!pageCache && !allocPageCache()) return;
  logWrite("[Info]", "Reason: 页面缓存需要刷新，需要从SD卡读出小说文件");
  logWrite("[Info]", "Reason: 当前位于缓存中的绝对值：%u", anchor);
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("页面缓存需要刷新，需要从SD卡读出小说文件");
  if (!sdPowerEnabled) { markReadingSdFail(); return; }   // 阅读中SD故障: 保留旧缓存, 停止重试

  int back = windowSize / WINDOW_BACK_RATIO;
  int fwd = windowSize - back;
  uint32_t newStart = (anchor >= (uint32_t)back) ? anchor - back : 0;
  uint32_t newEnd = newStart + windowSize - 1;
  if (newEnd >= book.totalPages) newEnd = book.totalPages - 1;

  // 重叠复用
  uint32_t ovStart = max(newStart, cacheStart);
  uint32_t ovEnd = min(newEnd, cacheEnd);
  if (cacheValid && ovEnd >= ovStart) {
    for (uint32_t p = ovStart; p <= ovEnd; p++) {
      pageCache[p - newStart] = pageCache[p - cacheStart];
    }
  }
  // 读取缺失页: 索引文件与正文文件各打开一次, 逐页 seek (避免每页重复打开文件)
  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  File idxFile = SD_MMC.open(idxName);
  File txtFile = SD_MMC.open(String(NOVEL_DIR) + "/" + String(book.filename));
  bool filesOk = idxFile && txtFile;
  uint32_t readCount = 0;
  for (uint32_t p = newStart; p <= newEnd; p++) {
    if ((p & 0x0F) == 0) esp_task_wdt_reset();   // 长循环喂狗
    bool have = cacheValid && p >= ovStart && p <= ovEnd;
    if (have) continue;
    CachedPage pg;
    bool ok = false;
    if (filesOk && idxFile.seek(INDEX_HEADER_LEN + (uint64_t)p * 5)) {
      uint32_t phyOffset = 0;
      uint8_t lineOffset = 0;
      if (idxFile.read((uint8_t*)&phyOffset, 4) == 4 &&
          idxFile.read(&lineOffset, 1) == 1 &&
          txtFile.seek(phyOffset)) {
        ok = readPageFromFile(txtFile, lineOffset, pg);
      }
    }
    if (ok) {
      pageCache[p - newStart] = pg;
      readCount++;
    } else {
      // 读失败(可能文件截断), 该页留空
      CachedPage empty;
      memset(&empty, 0, sizeof(empty));
      pageCache[p - newStart] = empty;
    }
  }
  if (idxFile) idxFile.close();
  if (txtFile) txtFile.close();
  cacheStart = newStart;
  cacheEnd = newEnd;
  cacheValid = true;
  lastCacheAnchor = anchor;   // 记录本次缓存基准, 供更新边界判定
  logWrite("[Info]", "缓存范围：%u~%u，已用%u~%u，新读%u页", newStart, newEnd, newStart, newEnd, readCount);
  saveProgressAll();            // SD还开着: RTCRAM + EEPROM(节流) → SD页码文件 + 日志刷盘 一次完成
  if (needPower) sdPowerOff("窗口重建完成");
  Serial.printf("窗口重建: [%u..%u] 新读%u页\n", newStart, newEnd, readCount);
}

// 取页 (窗口内直接命中, 窗口外重建后取)
bool getPage(uint32_t pageNum, CachedPage& out) {
  if (pageNum >= book.totalPages) return false;
  if (cacheValid && pageNum >= cacheStart && pageNum <= cacheEnd) {
    out = pageCache[pageNum - cacheStart];
    return out.lineCount > 0;
  }
  rebuildWindow(pageNum);
  if (cacheValid && pageNum >= cacheStart && pageNum <= cacheEnd) {
    out = pageCache[pageNum - cacheStart];
    return out.lineCount > 0;
  }
  return false;
}

// 预取检查 (普通翻页后): 严格按"上一次缓存基准"判定更新边界。
// 窗口 = [anchor-50, anchor+300]; 更新边界 = [anchor-40, anchor+280]:
//   例: 基准100页 → 窗口50~400页, 翻到60页之前或380页之后 → 以当前页为新基准整窗重载。
// 书首/书尾(边界超出书范围)时不触发无谓重载。
void prefetchCheck() {
  if (!bookOpen || quickJumpActive) return;
  if (!cacheValid) return;
  bool frontOut = (lastCacheAnchor >= 40) &&
                  (book.currentPage < lastCacheAnchor - 40);
  bool backOut = (lastCacheAnchor + 280 < book.totalPages) &&
                 (book.currentPage > lastCacheAnchor + 280);
  if (frontOut || backOut) {
    logWrite("[Info]", "缓存越出更新边界(基准%u, 当前%u), 整窗重载", lastCacheAnchor, book.currentPage);
    rebuildWindow(book.currentPage);
  }
}

// ==================== 页码文件 (SPIFFS 主存储 + SD 副本, 支持全库书籍进度) ====================
// SPIFFS 页码文件存所有书的进度 (每行一本, 上限由内存表决定, 万本级别),
// 打开/关闭/翻页节流/休眠均更新; SD 上电时双向同步, 同文件名保留时间较晚者;
// 换卡时 SPIFFS 备份到 SD \SystemFile\SDFile\PagesFiles 后重建。
struct PageEntry {
  char filename[FILENAME_MAX_LEN];
  uint32_t page;          // 阅读页 (0 起)
  uint32_t timeMinutes;   // 保存时间 (2000-01-01 起分钟), 0=RTC无效
};
std::vector<PageEntry> pageEntries;   // 内存页码表 (唯一权威, 同步后与磁盘一致)
bool pageEntriesLoaded = false;       // 已从 SPIFFS 载入过
uint32_t lastSpiffsSavePage = 0xFFFFFFFF;   // SPIFFS 页码节流

// 条目时间 → 分钟数 (RTC 无效返回 0)
uint32_t pageTimeToMinutes(const Time &t) {
  if (t.yr < 2000 || t.yr > 2099 || t.mon < 1 || t.mon > 12 ||
      t.date < 1 || t.date > 31 || t.hr > 23 || t.min > 59) return 0;
  return (uint32_t)ymdToDays(t.yr, t.mon, t.date) * 1440 + t.hr * 60 + t.min;
}

// 解析一行: [YY/MM/DD - HH:MM:SS]文件名|页码
// 时间戳固定 21 字符 (索引0-20): 0'[' 1-2 YY 3'/' 4-5 MM 6'/' 7-8 DD 9' ' 10'-' 11' '
// 12-13 HH 14':' 15-16 MM 17':' 18-19 SS 20']'; 文件名从索引21起 (文件名不含 '|', FAT32限制)
bool parsePageLine(const String &line, PageEntry &e) {
  e.filename[0] = '\0'; e.page = 0; e.timeMinutes = 0;
  if (line.length() < 24 || line[0] != '[' || line[20] != ']') return false;
  int yy = line.substring(1, 3).toInt();
  int mon = line.substring(4, 6).toInt();
  int dd = line.substring(7, 9).toInt();
  int hh = line.substring(12, 14).toInt();
  int mm = line.substring(15, 17).toInt();
  int ss = line.substring(18, 20).toInt();
  int sep = line.lastIndexOf('|');
  if (sep < 21) return false;
  String name = line.substring(21, sep);
  name.trim();
  if (name.length() == 0 || name.length() >= FILENAME_MAX_LEN) return false;
  strncpy(e.filename, name.c_str(), FILENAME_MAX_LEN - 1);
  e.filename[FILENAME_MAX_LEN - 1] = '\0';
  e.page = (uint32_t)line.substring(sep + 1).toInt();
  if (yy >= 0 && yy <= 99 && mon >= 1 && mon <= 12 && dd >= 1 && dd <= 31) {
    Time t(2000 + yy, mon, dd, hh, mm, ss, Time::kSunday);
    e.timeMinutes = pageTimeToMinutes(t);
  }
  return true;
}

// 条目 → 行 (带当前时间戳; RTC 无效用 00 占位, timeMinutes 为 0)
String pageEntryLine(const PageEntry &e) {
  char buf[24];
  Time t = readRtcTime();
  if (t.yr >= 2000 && t.yr <= 2099 && t.mon >= 1 && t.mon <= 12 &&
      t.date >= 1 && t.date <= 31 && t.hr <= 23 && t.min <= 59)
    snprintf(buf, sizeof(buf), "[%02d/%02d/%02d - %02d:%02d:%02d]",
             t.yr % 100, t.mon, t.date, t.hr, t.min, t.sec);
  else
    snprintf(buf, sizeof(buf), "[00/00/00 - 00:00:00]");
  return String(buf) + String(e.filename) + "|" + String(e.page);
}

// 从已打开的文件读全部条目并入内存表 (同文件名保留时间较新者;
// 时间都无效(0)时以先读入的SPIFFS本机记录为准, 防止旧卡覆盖本机)
void readPageEntriesFromFile(File &f) {
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0) continue;
    PageEntry e;
    if (!parsePageLine(line, e)) continue;
    bool found = false;
    for (auto &pe : pageEntries) {
      if (strcmp(pe.filename, e.filename) == 0) {
        if (e.timeMinutes > pe.timeMinutes) {   // 时间较晚者胜
          pe.page = e.page;
          pe.timeMinutes = e.timeMinutes;
        }
        found = true;
        break;
      }
    }
    if (!found) pageEntries.push_back(e);
  }
}

// SPIFFS 页码文件 → 内存表
bool loadPageEntriesFromSpiffs() {
  pageEntriesLoaded = true;
  if (!spiffsReady) return false;
  if (!SPIFFS.exists(PAGES_FILE_SPIFFS)) return true;
  File f = SPIFFS.open(PAGES_FILE_SPIFFS, FILE_READ);
  if (!f) return false;
  readPageEntriesFromFile(f);
  f.close();
  return true;
}

// 内存表 → SPIFFS 页码文件 (无数据且无旧文件时跳过, 避免无谓磨损)
bool savePageEntriesToSpiffs() {
  if (!spiffsReady) return false;
  if (pageEntries.empty() && !SPIFFS.exists(PAGES_FILE_SPIFFS)) return true;
  File f = SPIFFS.open(PAGES_FILE_SPIFFS, FILE_WRITE);
  if (!f) return false;
  for (auto &pe : pageEntries) f.println(pageEntryLine(pe));
  f.close();
  return true;
}

// SD 页码文件 → 内存表 (合并)
bool loadPageEntriesFromSd() {
  if (!sdPowerEnabled) return false;
  if (!SD_MMC.exists(PAGES_FILE_SD)) return false;
  File f = SD_MMC.open(PAGES_FILE_SD);
  if (!f) return false;
  readPageEntriesFromFile(f);
  f.close();
  return true;
}

// 内存表 → SD 页码文件 (无数据且无旧文件时跳过)
bool savePageEntriesToSd() {
  if (!sdPowerEnabled) return false;
  if (pageEntries.empty() && !SD_MMC.exists(PAGES_FILE_SD)) return true;
  if (!SD_MMC.exists("/Novels/PagesFiles")) SD_MMC.mkdir("/Novels/PagesFiles");
  File f = SD_MMC.open(PAGES_FILE_SD, FILE_WRITE);
  if (!f) return false;
  for (auto &pe : pageEntries) f.println(pageEntryLine(pe));
  f.close();
  return true;
}

// 双向同步: SPIFFS ↔ SD (同文件名保留时间较晚者), 之后写回两份
void syncPageEntries() {
  if (!spiffsReady) return;
  if (!pageEntriesLoaded) loadPageEntriesFromSpiffs();
  if (sdPowerEnabled) loadPageEntriesFromSd();
  savePageEntriesToSpiffs();
  if (sdPowerEnabled) savePageEntriesToSd();
}

// 更新内存表中某本书的页码 (带当前时间)
void updatePageEntry(const char *filename, uint32_t page) {
  if (!pageEntriesLoaded) loadPageEntriesFromSpiffs();
  Time t = readRtcTime();
  uint32_t tm = pageTimeToMinutes(t);
  for (auto &pe : pageEntries) {
    if (strcmp(pe.filename, filename) == 0) {
      pe.page = page;
      pe.timeMinutes = tm;
      return;
    }
  }
  PageEntry e;
  strncpy(e.filename, filename, FILENAME_MAX_LEN - 1);
  e.filename[FILENAME_MAX_LEN - 1] = '\0';
  e.page = page;
  e.timeMinutes = tm;
  pageEntries.push_back(e);
}

// 按文件名查页码 (0 = 无记录)
uint32_t getPageEntry(const char *filename) {
  if (!pageEntriesLoaded) loadPageEntriesFromSpiffs();
  for (auto &pe : pageEntries) {
    if (strcmp(pe.filename, filename) == 0) return pe.page;
  }
  return 0;
}

// 删除某本书的页码条目 (删除书籍时同步清理)
void removePageEntry(const char *filename) {
  if (!pageEntriesLoaded) loadPageEntriesFromSpiffs();
  for (size_t i = 0; i < pageEntries.size(); i++) {
    if (strcmp(pageEntries[i].filename, filename) == 0) {
      pageEntries.erase(pageEntries.begin() + i);
      break;
    }
  }
}

// 换卡检测: SPIFFS 全部书名在当前卡上找不到 → 备份到 SD 并重建 (需已 scanBooks)
void handlePossibleCardChange() {
  if (!spiffsReady || pageEntries.empty()) return;
  if (books.empty()) return;   // 空卡/未扫描: 不判定, 避免误清
  int foundCnt = 0;
  for (auto &pe : pageEntries) {
    for (auto &b : books) {
      if (strcmp(pe.filename, b.filename) == 0) { foundCnt++; break; }
    }
  }
  if (foundCnt > 0) return;   // 有重合 → 正常 (部分换卡/部分删除, 同步时自然收敛)
  // 全部找不到 → 换卡
  logWrite("[Warning]", "检测到换卡: SPIFFS %u 条进度在本卡均未找到, 备份后重建", pageEntries.size());
  if (sdPowerEnabled) {
    if (!SD_MMC.exists("/SystemFile/SDFile/PagesFiles")) SD_MMC.mkdir("/SystemFile/SDFile/PagesFiles");
    File src = SPIFFS.open(PAGES_FILE_SPIFFS, FILE_READ);
    if (src) {
      File dst = SD_MMC.open(PAGES_FILE_SDBACK, FILE_WRITE);
      if (dst) {
        while (src.available()) dst.write(src.read());
        dst.close();
        logWrite("[Info]", "旧卡进度已备份: %s", PAGES_FILE_SDBACK);
      }
      src.close();
    }
  }
  pageEntries.clear();
  savePageEntriesToSpiffs();   // 重建空页码文件
}

// ==================== 进度保存 (分级, 尽量降低功耗/磨损) ====================
// 策略: 翻页只更新内存RAM (book.currentPage 本身即是);
//       DS1302 RTCRAM 每10页写一次 —— 本质是RAM, 随便写, 只作"意外休眠"的
//       冗余快照; 正常休眠在进入休眠前已把进度写入SD/EEPROM, 唤醒后同步。
//       SPIFFS 页码表为主存储: 打开/关闭/休眠/缓存重载强制写, 翻页每50页节流;
//       EEPROM 严格控磨损: 仅每100次翻页节流写一次(含书名), 以及进休眠前
//       强制写一次; 缓存重载/打开书籍等高频路径绝不写EEPROM。
//       SD卡仅在它本来就要上电的时机写 (缓冲窗口重建/退出/休眠等),
//       不为写进度单独给SD上电。
bool saveProgressSd();   // 前置声明 (saveProgressAll 中调用, 定义见本区下方)

void saveProgressRtcForce() {
  uint8_t buf[8];
  memcpy(buf, &book.currentPage, 4);
  memcpy(buf + 4, &book.fingerprint, 4);
  rtc.writeRamBulk(buf, 8);
  lastRtcSavePage = book.currentPage;
}

void saveProgressRtc() {
  if (abs((int32_t)book.currentPage - (int32_t)lastRtcSavePage) >= 10) saveProgressRtcForce();
}

// SPIFFS 页码表: 翻页节流 (每 PAGES_SPIFFS_SAVE_THRESHOLD 页写一次)
void saveProgressSpiffs() {
  if (abs((int32_t)book.currentPage - (int32_t)lastSpiffsSavePage) >= PAGES_SPIFFS_SAVE_THRESHOLD) {
    updatePageEntry(book.filename, book.currentPage);
    savePageEntriesToSpiffs();
    lastSpiffsSavePage = book.currentPage;
  }
}

// SPIFFS 页码表: 强制写 (打开/退出/休眠/缓存重载)
void saveProgressSpiffsForce() {
  updatePageEntry(book.filename, book.currentPage);
  savePageEntriesToSpiffs();
  lastSpiffsSavePage = book.currentPage;
}

void saveProgressEepromForce() {
  EEPROM.put(EEPROM_PAGE_ADDR, book.currentPage);
  EEPROM.put(EEPROM_BOOKFINGER_ADDR, book.fingerprint);
  eepromWriteName(book.filename);   // 书名随进度落EEPROM (恢复时按名兜底)
  EEPROM.commit();
  lastEepromSavePage = book.currentPage;
}

void saveProgressEeprom() {
  if (abs((int32_t)book.currentPage - (int32_t)lastEepromSavePage) >= 100) saveProgressEepromForce();
}

// 打开书籍/缓存重载: 只强制同步RTCRAM (RAM无磨损); EEPROM走节流, 不在此强写
void syncProgressRtcOnly() {
  if (!bookOpen) return;
  saveProgressRtcForce();
}

// 阅读中SD故障: 书名+页码+指纹 暂存EEPROM, 置待补写标志 (开机/恢复后回写SD)
void savePendingProgressToEeprom() {
  if (!bookOpen) return;
  EEPROM.put(EEPROM_PAGE_ADDR, book.currentPage);
  EEPROM.put(EEPROM_BOOKFINGER_ADDR, book.fingerprint);
  eepromWriteName(book.filename);
  EEPROM.write(EEPROM_SDPEND_ADDR, 1);
  EEPROM.commit();
  logWrite("[Warning]", "进度暂存EEPROM: %s 页%u", book.filename, book.currentPage);
}

// 全量同步: RTCRAM强制 + EEPROM(默认节流, forceEeprom=true 仅进休眠前用)
// + SPIFFS页码表(强制写, 主存储) + SD页码文件(仅SD已上电时, 不为写进度单独开SD)
void saveProgressAll(bool forceEeprom) {
  if (!bookOpen) return;
  saveProgressRtcForce();
  if (forceEeprom) saveProgressEepromForce();   // 仅进休眠前强写一次 (低频, 磨损可忽略)
  else saveProgressEeprom();                    // 缓存重载/退出: 按100页节流, 不磨损
  saveProgressSpiffsForce();                    // SPIFFS 主存储: 每次强制写 (flash磨损远低于EEPROM)
  if (sdPowerEnabled) {                         // SD已上电才同步, 不上电由下次开机sync补齐
    savePageEntriesToSd();
    saveProgressSd();                           // 旧格式 LAST_PAGE_FILE/LAST_BOOK_FILE (唤醒兼容)
  }
}

// ===== 阅读中SD故障处理 (缓存仍可读时) =====
void refreshScreen(bool fullRefresh);        // 前置声明

// 阅读中SD读取失败: 停止自动重试, 书名+页码暂存EEPROM (待SD恢复后补写)
void markReadingSdFail() {
  if (!bookOpen) return;
  if (!sdFailDuringReading) {
    sdFailDuringReading = true;
    sdRetryAt = 0;   // 停止loop自动重试 (等缓存读完再提示重置)
    savePendingProgressToEeprom();
    logWrite("[Warning]", "阅读中SD读取失败, 停止SD重试, 继续读缓存");
  }
}

// 缓存已读完/无法继续: 保存页码并弹出提示页 (MID键断电复位)
void enterSdFailPrompt() {
  if (bookOpen) {
    savePendingProgressToEeprom();
    logWrite("[Warning]", "缓存读完, 进度暂存EEPROM: %u", book.currentPage);
  }
  uiState = UI_SDFAIL;
  refreshScreen(true);
}

// 开机/恢复后: 补写暂存在EEPROM的书名+页码 → LAST_PAGE_FILE / LAST_BOOK_FILE
void flushPendingSdSave() {
  if (EEPROM.read(EEPROM_SDPEND_ADDR) != 1) return;
  uint32_t p = 0, f = 0;
  EEPROM.get(EEPROM_PAGE_ADDR, p);
  EEPROM.get(EEPROM_BOOKFINGER_ADDR, f);
  if (f == 0) {   // 无有效指纹 → 清标志
    EEPROM.write(EEPROM_SDPEND_ADDR, 0);
    EEPROM.commit();
    return;
  }
  char ename[61];
  eepromReadName(ename, sizeof(ename));
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("补写故障期间暂存的进度");
  if (sdPowerEnabled) {
    // 并入 SPIFFS 页码表 (SD恢复后主存储同步)
    if (ename[0]) {
      updatePageEntry(ename, p);
      savePageEntriesToSd();
    }
    if (!SD_MMC.exists(INDEX_DIR)) SD_MMC.mkdir(INDEX_DIR);
    File fh = SD_MMC.open(LAST_PAGE_FILE, FILE_WRITE);
    if (fh) {
      fh.printf("%08x %u\n", f, p);
      fh.close();
      // 同步书名, 保证断点续读能找到这本书
      File lb = SD_MMC.open(LAST_BOOK_FILE, FILE_WRITE);
      if (lb) { lb.print(ename); lb.close(); }
      EEPROM.write(EEPROM_SDPEND_ADDR, 0);
      EEPROM.commit();
      logWrite("[Info]", "SD恢复, 补写进度: %s 页%u", ename, p);
    } else {
      logWrite("[Warning]", "SD可用但页码文件写入失败, 保留补写标志");
    }
    if (needPower) sdPowerOff();
  }
}

// 进度写入SD页码文件+最近书名; 返回是否成功 (SD不可用/写入失败 → false)
bool saveProgressSd() {
  if (!bookOpen) return false;
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("同步进度到SD页码文件");
  if (!sdPowerEnabled) return false;
  bool ok = false;
  if (!SD_MMC.exists(INDEX_DIR)) SD_MMC.mkdir(INDEX_DIR);
  File f = SD_MMC.open(LAST_PAGE_FILE, FILE_WRITE);
  if (f) {
    f.printf("%08x %u\n", book.fingerprint, book.currentPage);
    f.close();
    ok = true;
  }
  // 记录最近阅读的书名 (深度睡眠唤醒后断点续读用)
  File lb = SD_MMC.open(LAST_BOOK_FILE, FILE_WRITE);
  if (lb) {
    lb.print(book.filename);
    lb.close();
  }
  lastSdSavePage = book.currentPage;
  logWrite("[Info]", "进度写入SD: %u", book.currentPage);
  logFlushToSd();            // SD会话顺带刷日志 (SPIFFS暂存+RAM缓冲)
  if (needPower) sdPowerOff();
  return ok;
}

// 恢复进度: RTC RAM → EEPROM (指纹匹配; 失配时按书名兜底) → SD (指纹匹配才采用)
uint32_t loadProgress(uint32_t fp) {
  uint8_t buf[8];
  uint32_t p, f;
  rtc.readRamBulk(buf, 8);
  memcpy(&p, buf, 4); memcpy(&f, buf + 4, 4);
  if (f == fp && p < 0xFFFFFFF0) return p;

  // SPIFFS 页码表 (主存储, 按文件名): 全库书籍进度, 换卡/断电不丢
  p = getPageEntry(book.filename);
  if (p > 0 && p < 0xFFFFFFF0) {
    logWrite("[Info]", "进度SPIFFS恢复: %s 页%u", book.filename, p);
    return p;
  }

  p = 0; f = 0;
  EEPROM.get(EEPROM_PAGE_ADDR, p);
  EEPROM.get(EEPROM_BOOKFINGER_ADDR, f);
  if (f == fp && p < 0xFFFFFFF0) return p;
  // 指纹失配(如mtime波动)时按书名兜底: 文件名通常不变, 防止进度"归零"
  char ename[61];
  eepromReadName(ename, sizeof(ename));
  if (ename[0] && strcmp(ename, book.filename) == 0 && p < 0xFFFFFFF0) {
    logWrite("[Info]", "进度按书名兜底恢复: %s 页%u", ename, p);
    return p;
  }

  // 旧格式 LAST_PAGE_FILE 兜底 (指纹匹配才采用; 新书打开时 syncPageEntries 已并入页码表)
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("读取SD上的页码文件");
  if (sdPowerEnabled && SD_MMC.exists(LAST_PAGE_FILE)) {
    File fl = SD_MMC.open(LAST_PAGE_FILE);
    if (fl) {
      while (fl.available()) {
        String line = fl.readStringUntil('\n');
        line.trim();
        uint32_t h = (uint32_t)strtoul(line.substring(0, 8).c_str(), nullptr, 16);
        if (h == fp) {
          p = (uint32_t)line.substring(9).toInt();
          fl.close();
          if (needPower) sdPowerOff();
          return p;
        }
      }
      fl.close();
    }
  }
  if (needPower) sdPowerOff();
  return 0;
}

// ==================== 打开/关闭书籍 ====================
void refreshScreen(bool fullRefresh);        // 前置声明
void displayReadingPage(bool fullRefresh);   // 前置声明

// 索引就绪后的收尾: 载入元信息/窗口, 进入阅读
// (章节已由分片构建收集, 无需重扫; 不再显示"加载中"全刷, 直接进阅读页)
void finishOpenBook() {
  Serial.println("[fin] meta");
  if (!loadIndexMeta()) {
    sdPowerOff();
    uiState = UI_LIBRARY;
    showStatus("索引构建失败");
    refreshScreen(true);
    return;
  }
  book.currentPage = min(pendingOpenPage, book.totalPages - 1);
  layoutDirty = false;
  // 注意: bookOpen 必须先置true, rebuildWindow 依赖它;
  // 空闲计时也提前重置, 防止构建耗时导致进入阅读瞬间被断电/休眠
  bookOpen = true;
  lastInteraction = millis();
  lastBatteryDraw = millis();
  picBuffersFree();   // 阅读态: 释放图片缓冲, 把堆让给350页页缓存
  Serial.println("[fin] rebuild");
  rebuildWindow(book.currentPage);
  Serial.println("[fin] rebuilt");
  sdPowerOff("打开书籍完成");
  lastEepromSavePage = book.currentPage;
  lastSdSavePage = book.currentPage;
  syncProgressRtcOnly();   // 打开书籍: 仅RTCRAM强制同步 (RAM无磨损; EEPROM走节流)
  saveProgressSpiffsForce();   // 打开即记录到SPIFFS页码表
  uiState = UI_READING;
  Serial.println("[fin] display");
  displayReadingPage(true);
  Serial.println("[fin] done");
  Serial.printf("打开书籍完成: %s (%u页) 进度=%u\n", book.filename, book.totalPages, book.currentPage);
}

// 同步完成打开 (章节扫描启动失败等兜底路径)
void finalizeOpenBookSync(uint32_t saved, bool needPower) {
  book.currentPage = min(saved, book.totalPages - 1);
  layoutDirty = false;
  bookOpen = true;                 // rebuildWindow 依赖 bookOpen
  lastInteraction = millis();      // 重置空闲计时
  lastBatteryDraw = millis();
  showStatus("加载中…");
  rebuildWindow(book.currentPage);
  if (needPower) sdPowerOff("打开书籍完成");
  lastEepromSavePage = book.currentPage;
  lastSdSavePage = book.currentPage;
  syncProgressRtcOnly();
  Serial.printf("打开书籍: %s (%u页) 进度=%u\n", book.filename, book.totalPages, book.currentPage);
}

// 打开书籍:
//   索引缺失/排版变更 → 分片构建索引(进度页, loop驱动, 完成后 finishOpenBook);
//   索引已存在且布局匹配 → 直接读元信息+章节表, 不再遍历正文文件 (秒开)
bool openBook(const String& filename) {
  strncpy(book.filename, filename.c_str(), FILENAME_MAX_LEN - 1);
  book.filename[FILENAME_MAX_LEN - 1] = '\0';

  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("打开书籍，需要读取正文与索引");
  if (!sdPowerEnabled) return false;

  // SD已上电: 先双向同步页码文件 (SPIFFS ↔ SD, 同书名保留时间较晚者), 再读进度
  syncPageEntries();

  String filePath = String(NOVEL_DIR) + "/" + filename;
  File file = SD_MMC.open(filePath);
  if (!file) {
    if (needPower) sdPowerOff("打开失败，关闭SD");
    return false;
  }
  book.fileSize = file.size();
  time_t mt = file.getLastWrite();
  book.mtime = (uint32_t)mt;
  // 全文内容 hash64: 内容不变则索引/进度永远命中, 不受 mtime/尺寸波动影响
  // (约每秒读 ~10MB, 20MB 的小说约 2 秒, 换来"一次索引永久复用")
  book.fileHash = computeFileHash64(file);
  book.fingerprint = (uint32_t)(book.fileHash ^ (book.fileHash >> 32));
  file.close();

  touchBookOrder(filename);   // 更新最近阅读顺序 (书库排序用)

  uint32_t saved = loadProgress(book.fingerprint);

  // 索引检查 (布局标签决定索引文件名, 排版变化不会误用旧索引)
  char idxName[48];
  makeIndexName(idxName, sizeof(idxName));
  bool needBuild = !SD_MMC.exists(idxName) || layoutDirty;
  if (!needBuild && !loadIndexMeta()) needBuild = true;

  if (needBuild) {
    if (!startIndexBuild(filename, saved)) {
      // 启动失败(极少): 同步完成, 无章节
      if (!loadIndexMeta()) {
        if (needPower) sdPowerOff();
        return false;
      }
      chapters.clear();
      finalizeOpenBookSync(saved, needPower);
      return true;
    }

    // 注意: 不再预分配页缓存! 350页缓存约196KB, 构建期间占用会把堆挤爆
    // (大文件构建到中段 vector 扩容即 bad_alloc 崩溃)。构建完成后堆是干净
    // 的, rebuildWindow 时再分配即可。

    // 显示进度页 (全刷一次), 之后 Core0 构建任务 + Core1(loop) 刷新进度
    uiState = UI_INDEXING;
    display.setFullWindow();
    display.firstPage();
    do {
      display.fillScreen(GxEPD_WHITE);
      u8g2Fonts.setFontMode(1);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
      drawIndexing();
    } while (display.nextPage());
    display.setFullWindow();

    if (xTaskCreatePinnedToCore(indexBuildTask, "idxBuild", 8192, nullptr, 1, &indexTaskHandle, 0) != pdPASS) {
      // 任务创建失败(理论极少): 退化为单核分片, loop 驱动
      indexTaskHandle = nullptr;
      Serial.println("索引任务创建失败, 单核分片构建");
    }
    Serial.println("分片索引构建启动 (双核)");
    return true;
  }

  // ===== 快速路径: 索引有效 → 读章节表, 直接进入阅读 =====
  chapters.clear();
  loadChaptersFromIndex();
  book.currentPage = min(saved, book.totalPages - 1);
  layoutDirty = false;
  // 注意: bookOpen 必须先置true, rebuildWindow 依赖它; 空闲计时提前重置
  bookOpen = true;
  lastInteraction = millis();
  lastBatteryDraw = millis();
  picBuffersFree();   // 阅读态: 释放图片缓冲, 把堆让给页缓存
  if (needPower) sdPowerOff("打开书籍(索引直读)");
  lastEepromSavePage = book.currentPage;
  lastSdSavePage = book.currentPage;
  syncProgressRtcOnly();
  saveProgressSpiffsForce();   // 打开即记录到SPIFFS页码表 (用户要求: 打开/关闭都立刻更新)
  Serial.printf("打开书籍(索引直读): %s (%u页) 进度=%u 章节=%u\n",
                book.filename, book.totalPages, book.currentPage, (unsigned)chapters.size());
  return true;
}

void closeBook() {
  if (!bookOpen) return;
  // EEPROM+RTCRAM+SD 全量同步; SD不可用自动暂存EEPROM并置补写标志 (开机回写)
  saveProgressAll();
  if (pageCache) { free(pageCache); pageCache = nullptr; }
  windowSize = 0;
  cacheValid = false;
  chapters.clear();
  quickJumpActive = false;
  bookOpen = false;
  sdFailDuringReading = false;
}

// 删除书籍文件: 正文 + 该书的全部索引(hash64新格式 + 旧指纹格式 + 校验文件) + 阅读顺序记录
// 需在正文删除前取内容hash; 调用前 SD 需已上电
void deleteBookFiles(const String& name) {
  uint32_t fp = 0;
  uint64_t h64 = 0;
  File f = SD_MMC.open(String(NOVEL_DIR) + "/" + name);
  if (f) {
    uint32_t sz = f.size();
    time_t mt = f.getLastWrite();
    h64 = computeFileHash64(f);   // 读完位置在文件尾
    f.close();
    fp = computeFingerprint(sz, (uint32_t)mt);   // 旧格式索引清理用
  }
  SD_MMC.remove(String(NOVEL_DIR) + "/" + name);

  // 删除该书的全部索引文件 (hash64 前缀 + 旧指纹前缀, 含各布局变体与校验文件)
  char prefix64[20];
  snprintf(prefix64, sizeof(prefix64), "%016llx", (unsigned long long)h64);
  char prefix32[16];
  snprintf(prefix32, sizeof(prefix32), "%08x", fp);
  if (SD_MMC.exists(INDEX_DIR)) {
    File dir = SD_MMC.open(INDEX_DIR);
    if (dir && dir.isDirectory()) {
      File ef = dir.openNextFile();
      while (ef) {
        String fn = String(ef.name());
        int slash = fn.lastIndexOf('/');
        if (slash >= 0) fn = fn.substring(slash + 1);
        if (fn.startsWith(prefix64) || (fp != 0 && fn.startsWith(prefix32)))
          SD_MMC.remove(String(INDEX_DIR) + "/" + fn);
        ef.close();
        ef = dir.openNextFile();
      }
      dir.close();
    }
  }

  // 清除阅读顺序记录并重写
  readOrder.erase(name);
  File of = SD_MMC.open(READ_ORDER_FILE, FILE_WRITE);
  if (of) {
    for (auto &kv : readOrder) {
      of.print(kv.first);
      of.print('\t');
      of.println(kv.second);
    }
    of.close();
  }
}

// 执行删除 (loop 中确认序列完成后调用)
void executeDeleteBook() {
  String name = deleteConfirmName;
  deleteConfirmPending = false;
  deleteConfirmName = "";
  if (name.isEmpty()) return;

  if (bookOpen) closeBook();   // 先关闭打开中的书, 释放文件占用

  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn();
  if (sdPowerEnabled) {
    deleteBookFiles(name);
    if (needPower) sdPowerOff();
  }

  // 同步清理页码表 (SPIFFS + SD), 防止残留条目误判/占空间
  removePageEntry(name.c_str());
  savePageEntriesToSpiffs();
  if (sdPowerEnabled) savePageEntriesToSd();

  // 从内存书库移除 (书库与图库解耦, 无偏移)
  size_t removed = SIZE_MAX;
  for (size_t i = 0; i < books.size(); i++) {
    if (name == books[i].filename) { removed = i; books.erase(books.begin() + i); break; }
  }
  if (removed != SIZE_MAX && selectedIndex > (int)removed) selectedIndex--;
  if (selectedIndex >= libraryItemCount()) selectedIndex = libraryItemCount() - 1;
  if (selectedIndex < 0) selectedIndex = 0;
  Serial.printf("已删除书籍: %s\n", name.c_str());
  uiState = UI_LIBRARY;
  navStepCount = 0;
  refreshScreen(true);
}

// 排版变更后异步重建索引: 启动分片构建(Core0任务, 进度页由loop刷新),
// 完成后由 loop 调用 finishOpenBook 收尾并进入阅读; SD 保持上电直至完成
void startLayoutRebuild() {
  if (!bookOpen) { layoutDirty = false; return; }
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("排版变更，重建索引");
  if (!sdPowerEnabled) { layoutDirty = false; return; }

  uint32_t saved = book.currentPage;
  if (!startIndexBuild(String(book.filename), saved)) {
    if (needPower) sdPowerOff();
    layoutDirty = false;
    uiState = UI_READING;
    displayReadingPage(true);
    return;
  }
  pendingOpenPage = saved;
  uiState = UI_INDEXING;
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    drawIndexing();
  } while (display.nextPage());
  display.setFullWindow();
  if (xTaskCreatePinnedToCore(indexBuildTask, "idxBuild", 8192, nullptr, 1, &indexTaskHandle, 0) != pdPASS) {
    indexTaskHandle = nullptr;
    Serial.println("索引任务创建失败, 单核分片构建");
  }
  Serial.println("排版变更, 分片重建索引启动 (双核)");
}

// ==================== 顶部状态栏 ====================
void drawTopBar(const char *title) {
  char timeStr[16];
  Time t = readRtcTime();
  if (t.yr >= 2024 && t.yr <= 2099 && t.hr <= 23 && t.min <= 59)
    snprintf(timeStr, sizeof(timeStr), "%02d:%02d", t.hr, t.min);
  else
    strcpy(timeStr, "--:--");
  u8g2Fonts.setFont(u8g2_font_6x12_tf);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  u8g2Fonts.setCursor(2, 10);
  u8g2Fonts.print(timeStr);

  centerText(title, u8g2_font_wqy12_t_gb2312, 11);

  char batStr[20];
  if (strlen(chargeStatus) > 0) snprintf(batStr, sizeof(batStr), "%.2fV %s", batteryVoltage, chargeStatus);
  else snprintf(batStr, sizeof(batStr), "%.2fV", batteryVoltage);
  u8g2Fonts.setFont(Font_Chinese12);
  int bw = getStringWidth(batStr, Font_Chinese12);
  u8g2Fonts.setCursor(SCREEN_W - bw - 2, 10);
  u8g2Fonts.print(batStr);
}

// 阅读状态栏 (按阅读偏好)
void drawReadingTopBar() {
  char timeStr[16];
  Time t = readRtcTime();
  if (t.yr >= 2024 && t.yr <= 2099 && t.hr <= 23 && t.min <= 59)
    snprintf(timeStr, sizeof(timeStr), "%02d:%02d", t.hr, t.min);
  else
    strcpy(timeStr, "--:--");

  char batStr[20];
  if (strlen(chargeStatus) > 0) snprintf(batStr, sizeof(batStr), "%.2fV %s", batteryVoltage, chargeStatus);
  else snprintf(batStr, sizeof(batStr), "%.2fV", batteryVoltage);

  u8g2Fonts.setFont(u8g2_font_6x12_tf);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

  String right = String(timeStr) + " " + String(batStr);
  int rw = getStringWidth(right.c_str(), u8g2_font_6x12_tf);
  u8g2Fonts.setCursor(SCREEN_W - rw - 2, 10);
  u8g2Fonts.print(right);

  if (prefTopBar == 2) {
    u8g2Fonts.setCursor(2, 10);
    u8g2Fonts.print(timeStr);
    return;
  }
  // 左侧: 书名或当前章节名 (中文用wqy12字体)
  String left;
  if (prefTopBar == 0) {
    left = String(book.filename);
  } else {
    left = "无章节";
    for (size_t i = 0; i < chapters.size(); i++) {
      if (chapters[i].page <= book.currentPage) left = String(chapters[i].title);
      else break;
    }
  }
  int maxW = SCREEN_W - rw - 8;
  String shown = truncateName(left, maxW, u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setCursor(2, 10);
  u8g2Fonts.print(shown);
}

// ==================== 书库页面 ====================
// 书库仅含书籍 (与图库完全解耦, 图片浏览只在主界面"图库"入口)
int libraryItemCount() { return (int)books.size(); }

void displayLibraryList() {
  if (selectedIndex < scrollOffset) scrollOffset = selectedIndex;
  else if (selectedIndex >= scrollOffset + VISIBLE_LIST)
    scrollOffset = selectedIndex - VISIBLE_LIST + 1;
  int itemTop = CONTENT_TOP;
  for (int i = 0; i < VISIBLE_LIST; i++) {
    int idx = scrollOffset + i;
    if (idx >= libraryItemCount()) break;
    bool selected = (idx == selectedIndex);
    if (selected) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    BookEntry &e = books[idx];
    char sizeStr[16];
    formatFileSize(e.fileSize, sizeStr, sizeof(sizeStr));
    String ext = getExtension(String(e.filename));
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    int fmtW = getStringWidth(ext.c_str(), u8g2_font_6x12_tf);
    int sizeW = getStringWidth(sizeStr, u8g2_font_6x12_tf);
    int fmtX = SCREEN_W - 2 - fmtW;
    int sizeX = fmtX - 6 - sizeW;
    String name = truncateName(String(e.filename), sizeX - 12, u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(6, itemTop + 12);
    u8g2Fonts.print(name);
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    u8g2Fonts.setCursor(sizeX, itemTop + 12);
    u8g2Fonts.print(sizeStr);
    u8g2Fonts.setCursor(fmtX, itemTop + 12);
    u8g2Fonts.print(ext);
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  centerText("UP/DN选择 MID打开  长按MID设置", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

void displayLibraryCards() {
  if (selectedIndex < scrollOffset) scrollOffset = selectedIndex;
  else if (selectedIndex >= scrollOffset + VISIBLE_CARDS)
    scrollOffset = selectedIndex - VISIBLE_CARDS + 1;
  for (int i = 0; i < VISIBLE_CARDS; i++) {
    int idx = scrollOffset + i;
    if (idx >= libraryItemCount()) break;
    bool selected = (idx == selectedIndex);
    int top = CONTENT_TOP + i * (CARD_H + CARD_GAP);
    if (selected) {
      display.fillRect(0, top, SCREEN_W, CARD_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      display.drawRect(0, top, SCREEN_W, CARD_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    BookEntry &e = books[idx];
    char sizeStr[16];
    formatFileSize(e.fileSize, sizeStr, sizeof(sizeStr));
    String meta = String(sizeStr) + "  " + getExtension(String(e.filename));
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    int metaW = getStringWidth(meta.c_str(), u8g2_font_6x12_tf);
    String name = truncateName(String(e.filename), SCREEN_W - 12 - metaW - 8, u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(8, top + 15);
    u8g2Fonts.print(name);
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    u8g2Fonts.setCursor(SCREEN_W - 8 - metaW, top + 15);
    u8g2Fonts.print(meta);
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  centerText("UP/DN选择 MID打开  长按MID设置", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

void drawLibrary() {
  drawTopBar("我的书库");
  if (sdState == SD_MISSING) {
    centerText("未插入SD卡", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2 - 6);
    centerText("请插入microSD卡后重启", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 14);
  } else if (sdState == SD_FAIL) {
    centerText("SD卡初始化失败, 正在重试…", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 - 10);
    centerText("按下MID键重启", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 10);
  } else {
    if (libraryStyle == 1) displayLibraryCards();
    else displayLibraryList();
  }
}

// ==================== 主界面 (UI_HOME) ====================
// 2行3列圆角矩形控件: 阅读/图库/单词, 天气/游戏/设置
// 未选中无框线, 选中画圆角矩形框线; UP/DN循环切换, MID进入
void drawHome() {
  drawTopBar("LiwareElectron Lite");
  const int margin = 8, gap = 8, radius = 8;
  const int cw = (SCREEN_W - 2 * margin - 2 * gap) / 3;   // (296-16-16)/3 = 88
  const int ch = 34, topY = 28;
  for (int i = 0; i < HOME_NAMES_COUNT; i++) {
    int row = i / 3, col = i % 3;
    int x = margin + col * (cw + gap);
    int y = topY + row * (ch + gap);
    if (i == homeSel) {
      // 选中: 圆角矩形框线 (粗一点用双线增强可见性)
      display.drawRoundRect(x, y, cw, ch, radius, GxEPD_BLACK);
      display.drawRoundRect(x + 1, y + 1, cw - 2, ch - 2, radius - 1, GxEPD_BLACK);
    }
    u8g2Fonts.setFont(u8g2_font_wqy14_t_gb2312);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    if (i == 2) {
      // 单词框: 主文字 (催学习文案或"单词") + 下方学习进度 已掌握/总数
      const char *mainTxt = wordNag[0] ? wordNag : HOME_NAMES[i];
      // 催学习文案最长7字, 用 wqy12 保证不超出框宽; 正常"单词"用 wqy14
      u8g2Fonts.setFont(wordNag[0] ? u8g2_font_wqy12_t_gb2312 : u8g2_font_wqy14_t_gb2312);
      int tw = u8g2Fonts.getUTF8Width(mainTxt);
      u8g2Fonts.setCursor(x + (cw - tw) / 2, y + 16);
      u8g2Fonts.print(mainTxt);
      if (wordActiveName[0] && wordActiveTotal > 0 &&
          wordActiveMastered < wordActiveTotal) {
        char buf[20];
        snprintf(buf, sizeof(buf), "%u/%u", wordActiveMastered, wordActiveTotal);
        u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
        int pw = getStringWidth(buf, u8g2_font_wqy12_t_gb2312);
        u8g2Fonts.setCursor(x + (cw - pw) / 2, y + 31);
        u8g2Fonts.print(buf);
      }
    } else {
      int tw = u8g2Fonts.getUTF8Width(HOME_NAMES[i]);
      u8g2Fonts.setCursor(x + (cw - tw) / 2, y + ch / 2 + 5);
      u8g2Fonts.print(HOME_NAMES[i]);
    }
  }
  centerText("UP/DN选择 MID进入  长按MID设置", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

// ==================== 便捷设置页面 ====================
int settingsCount() { return bookOpen ? SETTINGS_READING_COUNT : SETTINGS_LIBRARY_COUNT; }
int mapEntry(int i) {
  // 阅读模式: 隐藏仅书库用的"返回到书库"(SET_BACK_LIBRARY)
  // 书库模式: [0..7, 14..19] (SLEEPDISPLAY/MANUAL_SLEEP/EXIT/CLOSE/HOME/OTA_CHECK)
  if (bookOpen) return (i < SET_BACK_LIBRARY) ? i : i + 1;
  if (i > 7) return i + 6;
  return i;
}

const char* settingsName(int idx) {
  switch (idx) {
    case SET_ANGLE:        return "屏幕角度";
    case SET_SCREEN_OFF:   return "屏幕断电时间";
    case SET_SLEEP:        return "自动休眠设定";
    case SET_REFRESH:      return "刷新频次";
    case SET_SYNC_TIME:    return "时间同步";
    case SET_LIBRARYSTYLE: return "书库风格";
    case SET_BACK_LIBRARY: return "返回到书库";
    case SET_DELETE_BOOK:  return "删除本书";
    case SET_QUICKPAGE:    return "快速翻页";
    case SET_TOC:          return "目录";
    case SET_REBUILD:      return "重建";
    case SET_FONTSIZE:     return "字号";
    case SET_FONTFAMILY:   return "字体";
    case SET_PREFS:        return "阅读偏好";
    case SET_SLEEPDISPLAY: return "休眠显示";
    case SET_MANUAL_SLEEP: return "手动休眠";
    case SET_EXIT:         return "退出";
    case SET_CLOSE:        return "关闭便捷设置";
    case SET_HOME:         return "退回到主界面";
    case SET_OTA_CHECK:    return "检查更新";
    case SET_ABOUT:        return "关于本机";
    case SET_IMPORT:       return "导入文件";
  }
  return "";
}

String settingsValue(int idx) {
  switch (idx) {
    case SET_ANGLE:      return rotationInverted ? "180度" : "0度";
    case SET_SCREEN_OFF: return String(SCREEN_OFF_OPTIONS[screenOffIdx]) + "s";
    case SET_SLEEP:      return String(SLEEP_OPTIONS[sleepIdx]) + "min";
    case SET_REFRESH:    return REFRESH_NAMES[refreshIdx];
    case SET_LIBRARYSTYLE: return (libraryStyle == 1) ? "卡片式" : "列表式";
    case SET_SLEEPDISPLAY: {
      static const char *sm[] = { "白色屏幕", "本月日历", "封面图片", "显示时钟" };
      return String(sm[sleepDisplayMode > 3 ? 3 : sleepDisplayMode]);
    }
    case SET_QUICKPAGE:  return String(QUICK_STEPS[quickStepIdx]) + "页";
    case SET_FONTSIZE:   return String(FONT_SIZE_NAMES[fontSizeIdx]);
    case SET_FONTFAMILY: return FONT_FAMILY_NAMES[fontFamilyIdx];
    case SET_PREFS: {
      String s;
      s += prefIndent ? "缩进开" : "缩进关";
      s += " ";
      s += prefPageNum ? "页码开" : "页码关";
      return s;
    }
    default: return "";
  }
}

void drawSettingsMain() {
  drawTopBar("便捷设置");
  const int visible = 6;
  int count = settingsCount();
  if (settingsSel < settingsScroll) settingsScroll = settingsSel;
  else if (settingsSel >= settingsScroll + visible)
    settingsScroll = settingsSel - visible + 1;

  int itemTop = CONTENT_TOP + 4;
  for (int i = 0; i < visible; i++) {
    int idx = settingsScroll + i;
    if (idx >= count) break;
    int e = mapEntry(idx);
    bool selected = (idx == settingsSel);
    if (selected) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(8, itemTop + 12);
    u8g2Fonts.print(settingsName(e));
    String val = settingsValue(e);
    if (val.length() > 0) {
      // 值可能含中文(0度/极速/缩进开等), 用wqy12
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      int vw = getStringWidth(val.c_str(), u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(SCREEN_W - 8 - vw, itemTop + 12);
      u8g2Fonts.print(val);
    }
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
}

// ==================== 子菜单 ====================
const char* subMenuTitle() {
  switch (subMenuKind) {
    case SUB_ANGLE:      return "屏幕角度";
    case SUB_SCREEN_OFF: return "屏幕断电时间";
    case SUB_SLEEP:      return "自动休眠设定";
    case SUB_REFRESH:    return "刷新频次";
    case SUB_LIBRARYSTYLE: return "书库风格";
    case SUB_QUICKPAGE:  return "快速翻页步长";
    case SUB_TOC:        return "目录";
    case SUB_REBUILD:    return "重建";
    case SUB_FONTSIZE:   return "字号";
    case SUB_FONTFAMILY: return "字体";
    case SUB_PREFS:      return "阅读偏好";
    case SUB_PICMODE:    return "图片设置";
    case SUB_SLEEPDISPLAY: return "休眠显示";
    case SUB_PICALGO:    return "算法";
    case SUB_PICDENSITY: return "浓度";
    case SUB_PICCONTRAST: return "差异化对比";
  }
  return "";
}

int subMenuCount() {
  switch (subMenuKind) {
    case SUB_ANGLE:      return 2;
    case SUB_SCREEN_OFF: return SCREEN_OFF_COUNT;
    case SUB_SLEEP:      return SLEEP_COUNT;
    case SUB_REFRESH:    return REFRESH_COUNT;
    case SUB_LIBRARYSTYLE: return 2;
    case SUB_QUICKPAGE:  return QUICK_STEPS_COUNT;
    case SUB_TOC:        return (int)chapters.size();
    case SUB_REBUILD:    return 2;
    case SUB_FONTSIZE:   return 3;
    case SUB_FONTFAMILY: return 3;
    case SUB_PREFS:      return 4;   // 缩进/页码/状态栏/返回
    case SUB_PICMODE:    return 4;   // 算法/差异化对比/设为封面/退回到主界面 (浓度选项已删除)
    case SUB_SLEEPDISPLAY: return 4; // 白色屏幕/本月日历/封面图片/显示时钟
    case SUB_PICALGO:    return 4;   // 抖动/4灰度/8灰度/16灰度
    case SUB_PICDENSITY: return 5;   // 25/50/75/100/125 %
    case SUB_PICCONTRAST: return 6;  // 25/50/100/150/175/200 %
  }
  return 0;
}

String subMenuValue(int i) {
  switch (subMenuKind) {
    case SUB_ANGLE:      return (i == 0) ? "0度" : "180度";
    case SUB_SCREEN_OFF: return String(SCREEN_OFF_OPTIONS[i]) + "s";
    case SUB_SLEEP:      return String(SLEEP_OPTIONS[i]) + "min";
    case SUB_LIBRARYSTYLE: return (i == 0) ? "列表式" : "卡片式";
    case SUB_PICMODE:    // 算法/差异化对比/设为封面(三态)/返回主界面
      if (i == 0) {
        static const char *algo[] = { "抖动", "4灰度", "8灰度", "16灰度" };
        return String(algo[picMode > 3 ? 0 : picMode]);
      }
      if (i == 1) return String(picContrast) + "%";
      if (i == 2) {
        // 设为封面状态: 开启(本图是封面) / 关闭(无封面) / 非此图案
        if (coverName.length() == 0) return "关闭";
        if (picSel < (int)picFiles.size() && picFiles[picSel] == coverName) return "开启";
        return "非此图案";
      }
      return "";
    case SUB_SLEEPDISPLAY:
      return (i == 0) ? "白色屏幕" : (i == 1) ? "本月日历"
           : (i == 2) ? "封面图片" : "显示时钟";
    case SUB_PICALGO: {
      static const char *algo[] = { "抖动", "4灰度", "8灰度", "16灰度" };
      return String(algo[i]);
    }
    case SUB_PICDENSITY: {
      static const int ds[] = { 25, 50, 75, 100, 125 };
      return String(ds[i]) + "%";
    }
    case SUB_PICCONTRAST: {
      static const int cs[] = { 25, 50, 100, 150, 175, 200 };
      return String(cs[i]) + "%";
    }
    case SUB_REFRESH: {
      char buf[32];
      snprintf(buf, sizeof(buf), "%s %u/%u/%u", REFRESH_NAMES[i],
               REFRESH_PROFILES[i].list, REFRESH_PROFILES[i].card, REFRESH_PROFILES[i].reading);
      return String(buf);
    }
    case SUB_QUICKPAGE:  return String(QUICK_STEPS[i]) + "页";
    case SUB_TOC:        return (i < (int)chapters.size()) ? normalizeChapterTitle(chapters[i].title) : "";
    case SUB_REBUILD:    return (i == 0) ? "重建缓存" : "重建整部书籍";
    case SUB_FONTSIZE:   return String(FONT_SIZE_NAMES[i]);
    case SUB_FONTFAMILY: return FONT_FAMILY_NAMES[i];
    case SUB_PREFS:
      if (i == 0) return prefIndent ? "开" : "关";
      if (i == 1) return prefPageNum ? "开" : "关";
      if (i == 2) return String(prefTopBar);
      return "";
  }
  return "";
}

void drawSubMenu() {
  drawTopBar("便捷设置");
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  u8g2Fonts.setCursor(5, 26);
  u8g2Fonts.print(subMenuTitle());

  int count = subMenuCount();
  if (count <= 0) {
    centerText("无内容", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2);
    return;
  }
  // 目录滚动: 可见5行 (6行会与底部提示重叠)
  if (subMenuKind == SUB_TOC) {
    if (tocSel < tocScroll) tocScroll = tocSel;
    else if (tocSel >= tocScroll + 5) tocScroll = tocSel - 4;
  } else {
    if (subSel >= count) subSel = count - 1;
    if (subSel < 0) subSel = 0;
  }

  int itemTop = 34;
  int base = (subMenuKind == SUB_TOC) ? tocScroll : 0;
  int sel = (subMenuKind == SUB_TOC) ? tocSel : subSel;
  for (int i = 0; i < 5; i++) {
    int idx = base + i;
    if (idx >= count) break;
    bool selected = (idx == sel);
    if (selected) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    String val = subMenuValue(idx);
    if (subMenuKind == SUB_TOC) {
      val = truncateName(val, SCREEN_W - 70, u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(14, itemTop + 12);
      u8g2Fonts.print(val);
      // 右侧页码
      char pg[16];
      snprintf(pg, sizeof(pg), "%u", chapters[idx].page + 1);
      u8g2Fonts.setFont(u8g2_font_6x12_tf);
      int pw = getStringWidth(pg, u8g2_font_6x12_tf);
      u8g2Fonts.setCursor(SCREEN_W - 8 - pw, itemTop + 12);
      u8g2Fonts.print(pg);
    } else if (subMenuKind == SUB_PREFS) {
      // 阅读偏好: 显示"设置名 + 当前状态" (如 "缩进  开")
      const char* nm = (idx == 0) ? "缩进" : (idx == 1) ? "页码显示"
                      : (idx == 2) ? "顶部状态栏" : "返回";
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(14, itemTop + 12);
      u8g2Fonts.print(nm);
      if (idx < 3 && val.length() > 0) {
        // 右侧状态(开/关/模式)含中文, 用wqy12
        u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
        int vw = getStringWidth(val.c_str(), u8g2_font_wqy12_t_gb2312);
        u8g2Fonts.setCursor(SCREEN_W - 10 - vw, itemTop + 12);
        u8g2Fonts.print(val);
      }
    } else if (subMenuKind == SUB_PICMODE) {
      // 图片便捷设置: 显示"设置名 + 当前状态" (算法/差异化对比/设为封面/主界面)
      const char* nm = (idx == 0) ? "算法" : (idx == 1) ? "差异化对比"
                      : (idx == 2) ? "设为封面"
                      : "退回到主界面";
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(14, itemTop + 12);
      u8g2Fonts.print(nm);
      if (idx < 3 && val.length() > 0) {
        u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
        int vw = getStringWidth(val.c_str(), u8g2_font_wqy12_t_gb2312);
        u8g2Fonts.setCursor(SCREEN_W - 10 - vw, itemTop + 12);
        u8g2Fonts.print(val);
      }
    } else {
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(14, itemTop + 12);
      u8g2Fonts.print(val);
    }
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  if (subMenuKind == SUB_TOC)
    centerText("MID跳转  长按MID返回", u8g2_font_wqy12_t_gb2312, HINT_Y);
  else
    centerText("MID确认并返回", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

// ==================== 阅读偏好子子菜单 ====================
const char* prefItemName(PrefItem it) {
  switch (it) {
    case PREF_INDENT:  return "缩进";
    case PREF_PAGENUM: return "页码显示";
    case PREF_TOPBAR:  return "顶部状态栏";
  }
  return "";
}

int prefItemCount(PrefItem it) {
  return (it == PREF_TOPBAR) ? 3 : 2;
}

String prefItemValue(PrefItem it, int i) {
  if (it == PREF_TOPBAR) {
    if (i == 0) return "书名+电压+时间";
    if (i == 1) return "章节名+电压+时间";
    return "电压+时间";
  }
  return (i == 0) ? "开" : "关";
}

void drawSubSub() {
  drawTopBar("便捷设置");
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  u8g2Fonts.setCursor(5, 26);
  u8g2Fonts.print(prefItemName(prefItem));

  int count = prefItemCount(prefItem);
  int itemTop = 34;
  for (int i = 0; i < count; i++) {
    bool selected = (i == subSubSel);
    if (selected) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(14, itemTop + 12);
    u8g2Fonts.print(prefItemValue(prefItem, i));
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  centerText("MID确认并返回", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

// ==================== 时钟页面 ====================
// showHint=false: 时钟模式(深度睡眠定时唤醒刷新, 无解锁提示)
// showHint=true:  触摸唤醒后的解锁会话 (底部显示提示)
// 方向跟随系统"屏幕角度"设置 (原来固定3, 设置180度时整个解锁页会转180°)
void displayClock(bool showHint) {
  display.setRotation(currentRotation());
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    u8g2Fonts.setFontDirection(0);
    updateChargeStatus();
    Time t = readRtcTime();
    u8g2Fonts.setFont(u8g2_font_wqy16_t_gb2312);
    char dateStr[32];
    snprintf(dateStr, 31, "%d年%d月%d日", t.yr, t.mon, t.date);
    u8g2Fonts.setCursor(5, 28);
    u8g2Fonts.print(dateStr);
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    char batStr[20];
    if (strlen(chargeStatus) > 0) snprintf(batStr, sizeof(batStr), "%.2fV %s", batteryVoltage, chargeStatus);
    else snprintf(batStr, sizeof(batStr), "%.2fV", batteryVoltage);
    int bw = getStringWidth(batStr, u8g2_font_6x12_tf);
    u8g2Fonts.setCursor(SCREEN_W - bw - 5, 28);
    u8g2Fonts.print(batStr);
    char timeStr[16];
    if (t.yr >= 2024 && t.yr <= 2099 && t.hr <= 23 && t.min <= 59)
      snprintf(timeStr, sizeof(timeStr), "%02d:%02d", t.hr, t.min);
    else
      strcpy(timeStr, "--:--");
    u8g2Fonts.setFont(u8g2_font_logisoso62_tn);
    int timeW = u8g2Fonts.getUTF8Width(timeStr);
    u8g2Fonts.setCursor((SCREEN_W - timeW) / 2, 100);
    u8g2Fonts.print(timeStr);
    if (showHint) {
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      centerText("依次按下UP-DN来解锁设备", u8g2_font_wqy12_t_gb2312, HINT_Y);
    }
  } while (display.nextPage());
}

// ==================== 阅读页面 ====================
// 正文内容绘制 (在 firstPage/nextPage 之间调用)
// 用 LiwareSmartPrint.smartPrint: 512项字符LRU缓存, 命中后直接打印,
// 无需每次从头线性扫描字形表(直接 u8g2Fonts.print 在大字库下会卡/极慢);
// 缺字自动在同一高度字体列表中兜底(日/韩/emoji/英文)
void drawReadingContent(CachedPage& page, bool ok) {
  drawReadingTopBar();
  if (ok) {
    prepareBodyRender();
    int y = READ_AREA_TOP + lineHeight() - 3;
    int textX = TEXT_MARGIN_X + (prefIndent ? fontHeight() * 2 : 0);
    for (int i = 0; i < page.lineCount && i < linesPerPage() && i < MAX_LINES_PER_PAGE; i++) {
      u8g2Fonts.setCursor(textX, y);
      TidelUI.smartPrint(page.lines[i]);
      y += lineHeight();
    }
  }
}

// 底部区域 (页码 或 快速翻页提示)
void drawReadingBottom(bool quickMode) {
  if (quickMode) {
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    centerText("如需保留此进度,请按下MID键", u8g2_font_wqy12_t_gb2312, HINT_Y);
  } else if (prefPageNum) {
    char pageInfo[32];
    snprintf(pageInfo, sizeof(pageInfo), "第 %u/%u 页", book.currentPage + 1, book.totalPages);
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    centerText(pageInfo, u8g2_font_6x12_tf, HINT_Y);
  }
}

void displayReadingPage(bool fullRefresh) {
  if (!bookOpen) return;
  Serial.printf("[read] enter page=%u cache=[%u..%u] valid=%d\n",
                book.currentPage, cacheStart, cacheEnd, cacheValid);
  if (!epdPowered) epdPowerOn();   // 防御: EPD意外断电后自动恢复
  esp_task_wdt_reset();

  static CachedPage page;
  bool ok = getPage(book.currentPage, page);
  // SD故障且当前页取不到 (如打开书籍时SD恰好失效): 直接提示重置
  if (!ok && sdFailDuringReading) { enterSdFailPrompt(); return; }
  Serial.printf("[read] got ok=%d lines=%u\n", ok, page.lineCount);

  if (fullRefresh) display.setFullWindow();
  else display.setPartialWindow(0, 0, SCREEN_W, SCREEN_H);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setFontDirection(0);
    updateChargeStatus();
    drawReadingContent(page, ok);
    if (!ok) {
      centerText("页面读取失败", u8g2_font_wqy12_t_gb2312, READ_AREA_TOP + 30);
    }
    drawReadingBottom(quickJumpActive);
  } while (display.nextPage());
  display.setFullWindow();
  Serial.println("[read] rendered");
}

// 快速翻页跳转: 窗口内用缓存, 窗口外直接读SD (不更新窗口)
void quickJumpTo(uint32_t page) {
  if (page >= book.totalPages) return;
  book.currentPage = page;
  navStepCount++;
  CachedPage pg;
  bool inWindow = cacheValid && page >= cacheStart && page <= cacheEnd;
  bool ok;
  if (inWindow) {
    pg = pageCache[page - cacheStart];
    ok = pg.lineCount > 0;
  } else {
    if (sdFailDuringReading || !sdPowerEnabled) {
      // SD不可用: 保存进度并提示重置 (快速翻页无法继续)
      markReadingSdFail();
      enterSdFailPrompt();
      return;
    }
    ok = readPageFromSD(page, pg);
    if (!ok) {
      markReadingSdFail();
      enterSdFailPrompt();
      return;
    }
  }
  // 点击次数计全刷 (阅读档位)
  bool full = (navStepCount >= REFRESH_PROFILES[refreshIdx].reading);
  if (full) navStepCount = 0;
  if (full) display.setFullWindow();
  else display.setPartialWindow(0, 0, SCREEN_W, SCREEN_H);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setFontDirection(0);
    updateChargeStatus();
    drawReadingContent(pg, ok);
    drawReadingBottom(true);
  } while (display.nextPage());
  display.setFullWindow();
  saveProgressRtc();      // 每100页写RTCRAM (节流)
  saveProgressEeprom();   // 每100页写EEPROM (节流)
  saveProgressSpiffs();   // 每50页写SPIFFS页码表 (节流)
}

// ==================== 单词页面 (.liwarewords) ====================
// 格式 v1.0: 16B头('LWRD' 0x01 + 保留 + TotalWords BE + DataStartOffset BE)
//          + 索引表(TotalWords×u32 BE, 相对数据区偏移) + 数据区(每条6行)
// 掌握状态: /wordinfo/<词库名>.lwstate — 12B头('LWST' 0x01 + total + mastered冗余) + 待掌握位图
// 内存策略: 索引表(≤32KB) + 顺序表(≤16KB) + 排序键(≤64KB, 仅字母排序时) 常驻堆;
//           单词记录每次翻页 seek+读取 (单条≤1.5KB), 绝不整文件载入RAM。
bool shouldFullRefresh();   // 前置声明 (定义见 全刷判定)

// 大端读取辅助
static bool wordReadU16(File &f, uint16_t &v) {
  uint8_t b[2];
  if (f.read(b, 2) != 2) return false;
  v = (uint16_t)(((uint16_t)b[0] << 8) | b[1]);
  return true;
}
static bool wordReadU32(File &f, uint32_t &v) {
  uint8_t b[4];
  if (f.read(b, 4) != 4) return false;
  v = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
  return true;
}

// 读取第 idx 个单词 (原序号) 的 6 行记录到静态缓冲 wordLine[]
static bool wordReadRecord(File &f, uint32_t idx) {
  if (!wordIdx || idx >= wordTotal) return false;
  uint32_t absOff = wordDataStart + wordIdx[idx];
  if (!f.seek(absOff)) return false;
  for (int i = 0; i < 6; i++) {
    uint16_t len;
    if (!wordReadU16(f, len)) { wordLineLen[i] = 0; wordLine[i][0] = 0; return false; }
    wordLineLen[i] = len;
    uint16_t rd = (len < WORD_LINE_MAX - 1) ? len : WORD_LINE_MAX - 1;
    int got = f.read((uint8_t*)wordLine[i], rd);
    if (got < 0) got = 0;
    wordLine[i][got] = '\0';
    // 防御: 行内严禁换行/制表符, 如有则替换为空格
    for (int j = 0; j < got; j++)
      if (wordLine[i][j] == '\n' || wordLine[i][j] == '\r' || wordLine[i][j] == '\t')
        wordLine[i][j] = ' ';
  }
  return true;
}

// 状态文件路径
static void wordStatePath(const char *filename, char *out, size_t n) {
  snprintf(out, n, WORD_DIR "/%s.lwstate", filename);
}

// 分配单词记录缓存 (32→8 条降级; 每条约1.5KB)
static bool wordAllocCache() {
  if (wordCache) { free(wordCache); wordCache = nullptr; }
  wordCacheSize = 0;
  wordCacheValid = false;
  const int sizes[] = { 32, 24, 16, 8 };
  for (int s : sizes) {
    if (s > (int)wordTotal) continue;
    void *p = malloc((size_t)s * sizeof(WordCacheEntry));
    if (p) {
      wordCache = (WordCacheEntry*)p;
      wordCacheSize = s;
      Serial.printf("单词缓存分配: %d 条 (%d KB)\n", s, (int)((size_t)s * sizeof(WordCacheEntry) / 1024));
      return true;
    }
  }
  Serial.println("单词缓存分配失败, 翻页将按需读SD");
  return false;
}

// 取第 pos 个显示位置的单词记录到 wordLine[] (缓存命中不碰SD; 未命中整窗重载)
// 窗口 = 前1/4 + 后3/4; 重载期间临时上电, 完成后立即断电
static bool wordGetCached(uint32_t pos) {
  if (pos >= wordTotal) return false;
  if (wordCache && wordCacheValid &&
      pos >= wordCacheStart && pos < wordCacheStart + (uint32_t)wordCacheSize) {
    uint32_t off = pos - wordCacheStart;
    if (wordCache[off].valid) {
      memcpy(wordLine, wordCache[off].line, sizeof(wordLine));
      memcpy(wordLineLen, wordCache[off].lineLen, sizeof(wordLineLen));
      return true;
    }
  }
  if (!wordCache) {
    // 缓存分配失败降级: 临时上电直接读当前单条记录
    bool needPower = !sdPowerEnabled;
    if (needPower) sdPowerOn("单词读取");
    if (!sdPowerEnabled) return false;
    String path = String(WORD_LIB_DIR) + "/" + wordFileName;
    File f = SD_MMC.open(path);
    bool ok = false;
    if (f) { ok = wordReadRecord(f, wordOrder[pos]); f.close(); }
    if (needPower) sdPowerOff("单词读取完成");
    return ok;
  }
  // 整窗重载
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("单词缓存重载");
  if (!sdPowerEnabled) return false;
  String path = String(WORD_LIB_DIR) + "/" + wordFileName;
  File f = SD_MMC.open(path);
  if (!f) {
    if (needPower) sdPowerOff("单词缓存重载失败");
    return false;
  }
  int size = wordCacheSize;
  if (size > (int)wordTotal) size = (int)wordTotal;
  int back = size / 4;
  uint32_t start = (pos >= (uint32_t)back) ? pos - back : 0;
  if (start + (uint32_t)size > wordTotal) start = wordTotal - (uint32_t)size;
  wordCacheStart = start;
  for (int i = 0; i < size; i++) {
    wordCache[i].valid = false;
    if (wordReadRecord(f, wordOrder[start + (uint32_t)i])) {
      wordCache[i].valid = true;
      memcpy(wordCache[i].line, wordLine, sizeof(wordLine));
      memcpy(wordCache[i].lineLen, wordLineLen, sizeof(wordLineLen));
    }
  }
  f.close();
  wordCacheValid = true;
  if (needPower) sdPowerOff("单词缓存重载完成");
  uint32_t off = pos - wordCacheStart;
  if (off < (uint32_t)size && wordCache[off].valid) {
    memcpy(wordLine, wordCache[off].line, sizeof(wordLine));
    memcpy(wordLineLen, wordCache[off].lineLen, sizeof(wordLineLen));
    return true;
  }
  return false;
}

// 读取某词库已掌握数 (无状态文件 = 未开始, mastered=0, started=false)
uint16_t wordMasteredOf(const char *filename, uint32_t totalWords, bool *started) {
  *started = false;
  if (totalWords == 0) return 0;
  char path[200];
  wordStatePath(filename, path, sizeof(path));
  if (!SD_MMC.exists(path)) return 0;
  File f = SD_MMC.open(path);
  if (!f) return 0;
  uint32_t magic; uint16_t ver, tw; uint32_t mc;
  bool ok = wordReadU32(f, magic) && wordReadU16(f, ver) && wordReadU16(f, tw) && wordReadU32(f, mc);
  f.close();
  if (!ok || magic != 0x4C575354 || tw != totalWords) return 0;
  *started = true;
  if (mc >= totalWords) return 0;   // 全部待掌握
  return (uint16_t)(totalWords - mc);
}

// 加载待掌握位图 (无文件=空)
static bool wordLoadState() {
  if (wordWeak) { free(wordWeak); wordWeak = nullptr; }
  if (wordTotal == 0) return true;
  wordWeak = (uint8_t*)malloc(wordTotal);
  if (!wordWeak) return false;
  memset(wordWeak, 0, wordTotal);
  char path[200];
  wordStatePath(wordFileName.c_str(), path, sizeof(path));
  if (!SD_MMC.exists(path)) return true;
  File f = SD_MMC.open(path);
  if (!f) return true;
  uint32_t magic; uint16_t ver, tw; uint32_t mc;
  if (wordReadU32(f, magic) && wordReadU16(f, ver) && wordReadU16(f, tw) && wordReadU32(f, mc)) {
    if (magic == 0x4C575354 && tw == wordTotal)
      f.read(wordWeak, wordTotal);
  }
  f.close();
  return true;
}

// 保存待掌握位图 (背诵退出时调用: wordWeak 已合并为本次标记集)
static bool wordSaveState() {
  if (!wordWeak || wordTotal == 0) return false;
  if (!SD_MMC.exists(WORD_DIR)) SD_MMC.mkdir(WORD_DIR);
  uint32_t cnt = 0;
  for (uint32_t i = 0; i < wordTotal; i++) if (wordWeak[i]) cnt++;
  char path[200];
  wordStatePath(wordFileName.c_str(), path, sizeof(path));
  File f = SD_MMC.open(path, FILE_WRITE);
  if (!f) return false;
  uint8_t hdr[12] = {
    'L','W','S','T',
    0x01,
    (uint8_t)((wordTotal >> 8) & 0xFF), (uint8_t)(wordTotal & 0xFF),
    (uint8_t)((cnt >> 24) & 0xFF), (uint8_t)((cnt >> 16) & 0xFF),
    (uint8_t)((cnt >> 8) & 0xFF), (uint8_t)(cnt & 0xFF)
  };
  f.write(hdr, 12);
  f.write(wordWeak, wordTotal);
  f.close();
  return true;
}

// 扫描根目录 .liwarewords 词库 (需SD已上电)
bool scanWordBooks() {
  wordBooks.clear();
  if (!sdPowerEnabled) return false;
  File root = SD_MMC.open(WORD_LIB_DIR);   // 词库目录 (开机整理任务会把根目录liwarewords移入)
  if (!root) return false;
  File f = root.openNextFile();
  while (f) {
    if (!f.isDirectory()) {
      String name = String(f.name());
      int slash = name.lastIndexOf('/');
      if (slash >= 0) name = name.substring(slash + 1);
      if (getExtension(name) == "liwarewords") {
        WordBookEntry e;
        strncpy(e.filename, name.c_str(), FILENAME_MAX_LEN - 1);
        e.filename[FILENAME_MAX_LEN - 1] = '\0';
        uint32_t total = 0;
        uint8_t hdr[16];
        if (f.read(hdr, 16) == 16 && hdr[0]=='L' && hdr[1]=='W' && hdr[2]=='R' && hdr[3]=='D' && hdr[4]==0x01) {
          total = ((uint32_t)hdr[8] << 24) | ((uint32_t)hdr[9] << 16) | ((uint32_t)hdr[10] << 8) | hdr[11];
          if (total == 0 || total > WORD_MAX_WORDS) total = 0;   // 拒绝损坏/超限文件
        }
        e.totalWords = total;
        bool started = false;
        e.mastered = wordMasteredOf(name.c_str(), total, &started);
        e.started = started;
        wordBooks.push_back(e);
      }
    }
    f.close();
    f = root.openNextFile();
  }
  root.close();
  std::sort(wordBooks.begin(), wordBooks.end(),
            [](const WordBookEntry &a, const WordBookEntry &b) {
              return strcmp(a.filename, b.filename) < 0;
            });
  Serial.printf("词库扫描完成, 共 %u 个\n", wordBooks.size());
  return !wordBooks.empty();
}

// 关闭词库 (释放全部缓冲)
void closeWordBook() {
  if (wordIdx) { free(wordIdx); wordIdx = nullptr; }
  if (wordOrder) { free(wordOrder); wordOrder = nullptr; }
  if (wordFirst) { free(wordFirst); wordFirst = nullptr; }
  if (wordWeak) { free(wordWeak); wordWeak = nullptr; }
  if (wordWeakNew) { free(wordWeakNew); wordWeakNew = nullptr; }
  if (wordCache) { free(wordCache); wordCache = nullptr; }
  wordCacheSize = 0;
  wordCacheValid = false;
  wordTotal = 0; wordDataStart = 0;
  wordOpen = false; wordDictate = false; wordRevealed = false;
  jumpActive = false; jumpFirstLevel = true; jumpLo = 0; jumpHi = 25;
  wordFileName = "";
}

// 字母排序: 读取每词首行第一个单词前8字节作为键, 稳定排序
static bool wordBuildAlphaOrder() {
  String filePath = String(WORD_LIB_DIR) + "/" + wordFileName;
  File f = SD_MMC.open(filePath);
  if (!f) return false;
  char *keys = (char*)malloc(wordTotal * 8);
  if (!keys) { f.close(); return false; }
  memset(keys, 0, wordTotal * 8);
  f.seek(wordDataStart);
  for (uint32_t i = 0; i < wordTotal; i++) {
    uint16_t len1;
    if (!wordReadU16(f, len1)) { len1 = 0; }
    char tmp[WORD_LINE_MAX];
    uint16_t rd = (len1 < WORD_LINE_MAX - 1) ? len1 : WORD_LINE_MAX - 1;
    int got = f.read((uint8_t*)tmp, rd);
    if (got < 0) got = 0;
    tmp[got] = '\0';
    char *p = tmp;
    int k = 0;
    while (*p && k < 8) {
      if (*p==' ' || *p=='/' || *p=='\t') break;
      keys[i*8 + k] = *p; k++; p++;
    }
    // 跳过该行剩余 + 其余5行
    for (int j = 0; j < 5; j++) {
      uint16_t l;
      if (!wordReadU16(f, l)) { l = 0; }
      if (l > 0) f.seek(f.position() + l);
    }
  }
  f.close();
  for (uint32_t i = 0; i < wordTotal; i++) wordOrder[i] = (uint16_t)i;
  std::stable_sort(wordOrder, wordOrder + wordTotal,
                   [keys](uint16_t a, uint16_t b) {
                     return memcmp(keys + (size_t)a * 8, keys + (size_t)b * 8, 8) < 0;
                   });
  if (wordFirst) { free(wordFirst); wordFirst = nullptr; }
  wordFirst = (uint8_t*)malloc(wordTotal);
  if (wordFirst) {
    for (uint32_t i = 0; i < wordTotal; i++) {
      char ch = keys[(size_t)wordOrder[i] * 8];
      if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
      wordFirst[i] = (ch >= 'a' && ch <= 'z') ? (uint8_t)ch : 0x7F;
    }
  }
  free(keys);
  return true;
}

// 乱序 (Fisher-Yates)
static void wordShuffleOrder() {
  for (uint32_t i = 0; i < wordTotal; i++) wordOrder[i] = (uint16_t)i;
  for (uint32_t i = wordTotal - 1; i > 0; i--) {
    uint32_t j = esp_random() % (i + 1);
    uint16_t t = wordOrder[i]; wordOrder[i] = wordOrder[j]; wordOrder[j] = t;
  }
}

// 按当前 wordSort 重建显示顺序 (字母排序需读SD, 临时上电后断电; 缓存失效)
static void wordReapplySort() {
  if (!wordOpen || !wordOrder || wordTotal == 0) return;
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("重建排序");
  if (sdPowerEnabled) {
    if (wordFirst) { free(wordFirst); wordFirst = nullptr; }
    if (wordSort == 1) {
      if (!wordBuildAlphaOrder()) {
        for (uint32_t i = 0; i < wordTotal; i++) wordOrder[i] = (uint16_t)i;
      }
    } else if (wordSort == 2) {
      wordShuffleOrder();
    } else {
      for (uint32_t i = 0; i < wordTotal; i++) wordOrder[i] = (uint16_t)i;
    }
  }
  if (needPower) sdPowerOff("排序重建完成");
  if (wordPos >= wordTotal) wordPos = wordTotal - 1;
  wordRevealed = false;
  wordCacheValid = false;   // 顺序已变, 缓存失效 (下次绘制整窗重载)
}

// 打开词库 (dictate=true 直接进入背诵模式; 读取头/索引/排序后即断电, 翻页靠缓存)
bool openWordBook(const String& filename, bool dictate) {
  closeWordBook();
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("打开词库");
  if (!sdPowerEnabled) return false;
  String filePath = String(WORD_LIB_DIR) + "/" + filename;
  File f = SD_MMC.open(filePath);
  if (!f) { if (needPower) sdPowerOff("打开词库失败"); return false; }
  uint8_t hdr[16];
  if (f.read(hdr, 16) != 16 || hdr[0]!='L' || hdr[1]!='W' || hdr[2]!='R' || hdr[3]!='D' || hdr[4] != 0x01) {
    f.close(); if (needPower) sdPowerOff("打开词库失败");
    showStatus("词库文件损坏"); return false;
  }
  uint32_t total = ((uint32_t)hdr[8] << 24) | ((uint32_t)hdr[9] << 16) | ((uint32_t)hdr[10] << 8) | hdr[11];
  uint32_t dataStart = ((uint32_t)hdr[12] << 24) | ((uint32_t)hdr[13] << 16) | ((uint32_t)hdr[14] << 8) | hdr[15];
  if (total == 0 || total > WORD_MAX_WORDS) {
    f.close(); if (needPower) sdPowerOff("打开词库失败");
    showStatus("词库文件损坏"); return false;
  }
  wordIdx = (uint32_t*)malloc(total * 4);
  wordOrder = (uint16_t*)malloc(total * 2);
  if (!wordIdx || !wordOrder) {
    closeWordBook(); f.close(); if (needPower) sdPowerOff("打开词库失败");
    showStatus("内存不足"); return false;
  }
  for (uint32_t i = 0; i < total; i++) {
    uint32_t off;
    if (!wordReadU32(f, off) || off >= f.size()) off = 0;
    wordIdx[i] = off;
  }
  f.close();

  wordFileName = filename;
  wordTotal = total;
  wordDataStart = dataStart;
  for (uint32_t i = 0; i < total; i++) wordOrder[i] = (uint16_t)i;
  wordLoadState();
  if (wordSort == 1) {
    if (!wordBuildAlphaOrder()) {
      closeWordBook(); if (needPower) sdPowerOff("打开词库失败");
      showStatus("内存不足"); return false;
    }
  } else if (wordSort == 2) {
    wordShuffleOrder();
  }
  wordWeakNew = (uint8_t*)malloc(total);
  if (!wordWeakNew) {
    closeWordBook(); if (needPower) sdPowerOff("打开词库失败");
    showStatus("内存不足"); return false;
  }
  memset(wordWeakNew, 0, total);
  wordPos = 0;
  wordRevealed = false;
  wordDictate = dictate;
  jumpActive = false;
  wordOpen = true;
  // 缓存窗口: 分配 + 预载首页窗口, 之后 SD 断电 (翻页命中缓存不触碰SD)
  wordAllocCache();
  wordCacheValid = false;
  wordGetCached(0);
  if (needPower) sdPowerOff("打开词库完成");
  Serial.printf("打开词库: %s (%u词) 排序=%u 背诵=%d\n", filename.c_str(), total, wordSort, dictate ? 1 : 0);
  return true;
}

// 背诵结束: 内存位图合并为本次标记集 S 并写文件 (过关=本次未再标记的词自动清除)
// SD 管理: 需要时临时上电, 写完立即断电
void wordFinishDictate() {
  if (!wordOpen) return;
  if (wordWeak && wordWeakNew) memcpy(wordWeak, wordWeakNew, wordTotal);
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("保存背诵结果");
  bool ok = false;
  if (sdPowerEnabled) {
    ok = wordSaveState();
    sdPowerOff("背诵结果已保存");   // 统一断电 (核对页保持上电时也在此关闭)
  }
  if (!ok) showStatus("保存失败, 结果未写入");
  wordDictate = false;
  wordInfoDirty = true;
}

// ==================== 单词页面渲染 ====================

// 区域居中文本 (绘制循环内辅助)
static void wordCenterIn(const char *text, int x, int y, int w, const uint8_t *font) {
  u8g2Fonts.setFont(font);
  int tw = getStringWidth(text, font);
  u8g2Fonts.setCursor(x + (w - tw) / 2, y);
  u8g2Fonts.print(text);
}

// 词库设置条目数 (阅读页进入时多一项"退出词库") / 子菜单项数
static int wordSetCount() { return wordSetFromRead ? 6 : 5; }
static int wordSubCount() { return (wordSubKind == 1) ? 3 : 2; }

// 词库列表页: 左文件名(去扩展名) 右 通关数/总数 (已过关 共N词)
void drawWordLibrary() {
  drawTopBar("我的词库");
  if (sdState == SD_MISSING) {
    centerText("未插入SD卡", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2 - 6);
    centerText("请插入microSD卡后重启", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 14);
    return;
  }
  if (sdState == SD_FAIL) {
    centerText("SD卡初始化失败, 正在重试…", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 - 10);
    centerText("按下MID键重启", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 10);
    return;
  }
  if (wordSel < wordScroll) wordScroll = wordSel;
  else if (wordSel >= wordScroll + VISIBLE_LIST) wordScroll = wordSel - VISIBLE_LIST + 1;
  int itemTop = CONTENT_TOP;
  for (int i = 0; i < VISIBLE_LIST; i++) {
    int idx = wordScroll + i;
    if (idx >= (int)wordBooks.size()) break;
    bool selected = (idx == wordSel);
    if (selected) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    WordBookEntry &e = wordBooks[idx];
    // 右: 已过关 共N词 / 0 / 128
    String right;
    if (e.totalWords == 0) right = "文件损坏";
    else if (e.started && e.mastered == e.totalWords) right = "已过关  共" + String(e.totalWords) + "词";
    else right = String(e.mastered) + " / " + String(e.totalWords);
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    int rightW = getStringWidth(right.c_str(), u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(SCREEN_W - 6 - rightW, itemTop + 12);
    u8g2Fonts.print(right);
    // 左: 文件名去扩展名
    String nm = String(e.filename);
    int dot = nm.lastIndexOf('.');
    if (dot > 0) nm = nm.substring(0, dot);
    String shown = truncateName(nm, SCREEN_W - 6 - rightW - 16, u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(6, itemTop + 12);
    u8g2Fonts.print(shown);
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  centerText("UP/DN选择 MID打开  长按MID设置", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

// 绘制一行文本, 英文单词(连续字母)画黑色方框遮盖 (背诵模式变形行)
static void wordDrawLineMasked(const char *s, int x, int y) {
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  int cx = x;
  size_t i = 0;
  while (s[i]) {
    uint8_t c = (uint8_t)s[i];
    bool isLetter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    if (isLetter) {
      size_t j = i;
      while (s[j] && (((uint8_t)s[j] >= 'A' && (uint8_t)s[j] <= 'Z') ||
                      ((uint8_t)s[j] >= 'a' && (uint8_t)s[j] <= 'z'))) j++;
      String seg = String(s).substring(i, j);
      int w = getStringWidth(seg.c_str(), u8g2_font_wqy12_t_gb2312);
      display.fillRect(cx, y - 11, w + 1, 13, GxEPD_BLACK);
      cx += w;
      i = j;
    } else {
      uint8_t len = utf8CharLen(c);
      if (i + len > strlen(s)) len = 1;
      String ch = String(s).substring(i, i + len);
      u8g2Fonts.setCursor(cx, y);
      u8g2Fonts.print(ch);
      cx += getStringWidth(ch.c_str(), u8g2_font_wqy12_t_gb2312);
      i += len;
    }
  }
}

// 词库显示名 (去掉 .liwarewords 扩展名)
static String wordDisplayName() {
  String nm = wordFileName;
  int dot = nm.lastIndexOf('.');
  if (dot > 0) nm = nm.substring(0, dot);
  return nm;
}

// 音标行混合渲染: IPA字符(U+0250-02FF)用 IPA_12 字库, 其余(中文/ASCII)用 wqy12
static void wordDrawPhonetic(const char *s, int x, int y) {
  int cx = x;
  size_t i = 0;
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  while (s[i]) {
    uint8_t c = (uint8_t)s[i];
    if (c >= 0x80) {
      // 多字节 UTF-8
      uint32_t cp = 0;
      size_t len = 1;
      if ((c & 0xE0) == 0xC0 && s[i + 1]) {
        cp = ((uint32_t)(c & 0x1F) << 6) | ((uint8_t)s[i + 1] & 0x3F); len = 2;
      } else if ((c & 0xF0) == 0xE0 && s[i + 1] && s[i + 2]) {
        cp = ((uint32_t)(c & 0x0F) << 12) | (((uint8_t)s[i + 1] & 0x3F) << 6) | ((uint8_t)s[i + 2] & 0x3F); len = 3;
      } else {
        i++; continue;   // 非法序列: 跳过
      }
      String seg = String(s).substring(i, i + len);
      if (cp >= 0x250 && cp <= 0x2FF) {
        // 音标字符: 切换 IPA 字库 (u8g2 unicode 编码直接查表)
        u8g2Fonts.setFont(u8g2_font_IPA_12);
        int w = getStringWidth(seg.c_str(), u8g2_font_IPA_12);
        u8g2Fonts.setCursor(cx, y);
        u8g2Fonts.print(seg);
        cx += w;
        u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      } else {
        int w = getStringWidth(seg.c_str(), u8g2_font_wqy12_t_gb2312);
        u8g2Fonts.setCursor(cx, y);
        u8g2Fonts.print(seg);
        cx += w;
      }
      i += len;
    } else {
      // ASCII
      char ch[2] = { (char)c, 0 };
      int w = getStringWidth(ch, u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(cx, y);
      u8g2Fonts.print(ch);
      cx += w;
      i++;
    }
  }
}

// 仅查缓存取记录 (不触碰SD; 供绘制循环内使用, 数据须已由 displayWordPage 取好)
static bool wordPeekCached(uint32_t pos) {
  if (wordCache && wordCacheValid &&
      pos >= wordCacheStart && pos < wordCacheStart + (uint32_t)wordCacheSize) {
    uint32_t off = pos - wordCacheStart;
    if (wordCache[off].valid) {
      memcpy(wordLine, wordCache[off].line, sizeof(wordLine));
      memcpy(wordLineLen, wordCache[off].lineLen, sizeof(wordLineLen));
      return true;
    }
  }
  return false;
}

// 单词学习页 (普通 + 背诵)
void drawWordReading() {
  drawTopBar(wordDisplayName().c_str());   // 显示名不带扩展名
  if (!wordOpen || wordTotal == 0) {
    centerText("词库为空", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2);
    return;
  }
  uint32_t idx = wordOrder[wordPos];
  if (!wordPeekCached(wordPos)) {   // 数据须已取好; 防御: 缓存失效时提示
    centerText("读取失败", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2);
    return;
  }
  bool hide = wordDictate && !wordRevealed;
  const int x = 4;

  // ---- 行1: 首词 wqy16 + 其余 wqy12 (背诵时整行黑色方框) ----
  char firstWord[64];
  int fwLen = 0;
  const char *rest = "";
  if (wordLineLen[0] > 0) {
    const char *s1 = wordLine[0];
    while (s1[fwLen] && s1[fwLen] != ' ' && s1[fwLen] != '/') fwLen++;
    int cp = fwLen < 63 ? fwLen : 63;
    memcpy(firstWord, s1, cp); firstWord[cp] = '\0';
    rest = s1 + fwLen;
  }
  int w1 = getStringWidth(firstWord, u8g2_font_wqy16_t_gb2312);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  int w2 = getStringWidth(rest, u8g2_font_wqy12_t_gb2312);
  if (hide && wordLineLen[0] > 0) {
    display.fillRect(x - 1, 30 - 15, w1 + w2 + 3, 18, GxEPD_BLACK);   // 黑色方框覆盖
  } else if (wordLineLen[0] > 0) {
    u8g2Fonts.setFont(u8g2_font_wqy16_t_gb2312);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    u8g2Fonts.setCursor(x, 30);
    u8g2Fonts.print(firstWord);
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(x + w1, 30);
    u8g2Fonts.print(rest);
  }

  // ---- 行2: 音标 (IPA字库混合渲染) ----
  if (wordLineLen[1] > 0) wordDrawPhonetic(wordLine[1], x, 48);

  // ---- 行3..5: 词性释义 / 行6: 变形 (固定位置, 超宽截断显示) ----
  static const int rowY[6] = { 30, 48, 62, 76, 90, 104 };
  for (int i = 2; i < 6; i++) {
    if (wordLineLen[i] == 0) continue;
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    if (hide && i == 5) {
      // 背诵: 第六行(变形)只遮盖英文单词, 保留中文标签
      wordDrawLineMasked(wordLine[5], x, rowY[5]);
    } else {
      String shown = truncateName(String(wordLine[i]), SCREEN_W - x - 4, u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(x, rowY[i]);
      u8g2Fonts.print(shown);
    }
  }

  // ---- 背诵模式: 待掌握标注 (右上角) ----
  if (wordDictate) {
    const char *tag = nullptr;
    if (wordWeak && wordWeak[idx]) tag = "★待掌握单词";
    else if (wordWeakNew && wordWeakNew[idx]) tag = "待掌握单词";
    if (tag) {
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
      int tw = getStringWidth(tag, u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(SCREEN_W - tw - 4, 30);
      u8g2Fonts.print(tag);
    }
  }

  // ---- 背诵模式最后一词: 右侧核对按钮 ----
  if (wordDictate && wordPos == wordTotal - 1) {
    int bx = SCREEN_W - 94, by = 42, bw = 90, bh = 46;
    display.drawRect(bx, by, bw, bh, GxEPD_BLACK);
    wordCenterIn("点击DOWN", bx, by + 15, bw, u8g2_font_wqy12_t_gb2312);
    wordCenterIn("按钮去核对", bx, by + 31, bw, u8g2_font_wqy12_t_gb2312);
  }

  // ---- 底部 ----
  if (jumpActive) {
    // 跳转预览: 覆盖变形行位置显示两行提示
    centerText("若想保留到此页面,请按下MID", u8g2_font_wqy12_t_gb2312, 106);
    centerText("否则长按MID返回前一页面", u8g2_font_wqy12_t_gb2312, HINT_Y);
  } else {
    char pageInfo[40];
    snprintf(pageInfo, sizeof(pageInfo), "第 %u/%u 词", wordPos + 1, wordTotal);
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    centerText(pageInfo, u8g2_font_6x12_tf, HINT_Y);
  }
}

// 单词页显示 (翻页/跳转/背诵切换等均走此): 绘制循环外取数 (缓存未命中才临时上电),
// 命中缓存不触碰SD; 取数完成后按全刷/局刷绘制
void displayWordPage(bool fullRefresh) {
  if (!wordOpen || wordTotal == 0) return;
  if (!wordGetCached(wordPos)) return;   // 取数失败 (SD故障): 保持原画面
  if (!epdPowered) epdPowerOn();
  esp_task_wdt_reset();
  if (fullRefresh) display.setFullWindow();
  else display.setPartialWindow(0, 0, SCREEN_W, SCREEN_H);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setFontDirection(0);
    updateChargeStatus();
    drawWordReading();
  } while (display.nextPage());
  display.setFullWindow();
}

// 三分块计算: 给定字母范围 [lo,hi], 输出三个子块 (块可能重叠于边界字母)
static void wordJumpBlocks(int lo, int hi, int &b1lo, int &b1hi, int &b2lo, int &b2hi, int &b3lo, int &b3hi) {
  int len = hi - lo + 1;
  if (len <= 3) {
    b1lo = lo; b1hi = lo;
    b2lo = (len >= 2) ? lo + 1 : lo; b2hi = (len >= 2) ? lo + 1 : lo;
    b3lo = hi; b3hi = hi;
    return;
  }
  int s1 = lo + len / 3 - 1;
  int s2 = lo + 2 * len / 3 - 1;
  if (s1 < lo) s1 = lo;
  if (s2 < s1 + 1) s2 = s1 + 1;
  b1lo = lo; b1hi = s1;
  b2lo = s1 + 1; b2hi = s2;
  b3lo = s2 + 1; b3hi = hi;
}

// 字母范围文本: 块内<=4个字母显示 "a b c", 否则 "a~k"
static void wordRangeText(int lo, int hi, char *out, size_t n) {
  if (hi - lo + 1 <= 4) {
    int p = 0;
    for (int c = lo; c <= hi && p < (int)n - 3; c++) {
      out[p++] = 'a' + c;
      out[p++] = ' ';
    }
    if (p > 0) p--;
    out[p] = '\0';
  } else {
    snprintf(out, n, "%c~%c", 'a' + lo, 'a' + hi);
  }
}

// 跳转至页: 左侧三块 (各占1/3高度) 映射 UP/MID/DN, 三分选出首字母
void drawWordJump() {
  drawTopBar("跳转至");
  int bx = 4, bw = 100;
  int top = 22, bottom = 116;
  int bh = (bottom - top) / 3;
  int b1lo, b1hi, b2lo, b2hi, b3lo, b3hi;
  if (jumpFirstLevel) {
    b1lo = 0;  b1hi = 10;   // a~k
    b2lo = 7;  b2hi = 18;   // h~s
    b3lo = 19; b3hi = 25;   // t~z
  } else {
    wordJumpBlocks(jumpLo, jumpHi, b1lo, b1hi, b2lo, b2hi, b3lo, b3hi);
  }
  const char *lbl[3];
  char t1[16], t2[16], t3[16];
  if (jumpFirstLevel) {
    strcpy(t1, "a~k"); strcpy(t2, "h~s"); strcpy(t3, "t~z");
  } else {
    wordRangeText(b1lo, b1hi, t1, sizeof(t1));
    wordRangeText(b2lo, b2hi, t2, sizeof(t2));
    wordRangeText(b3lo, b3hi, t3, sizeof(t3));
  }
  lbl[0] = t1; lbl[1] = t2; lbl[2] = t3;
  for (int i = 0; i < 3; i++) {
    int y = top + i * bh;
    display.drawRect(bx, y, bw, bh - 2, GxEPD_BLACK);
    wordCenterIn(lbl[i], bx, y + bh / 2 + 4, bw, u8g2_font_wqy14_t_gb2312);
  }
  // 右侧说明
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  int rx = bx + bw + 10;
  u8g2Fonts.setCursor(rx, 40);
  u8g2Fonts.print("按首字母跳转");
  if (!jumpFirstLevel) {
    char rng[16];
    wordRangeText(jumpLo, jumpHi, rng, sizeof(rng));
    u8g2Fonts.setCursor(rx, 56);
    u8g2Fonts.print("范围: ");
    u8g2Fonts.print(rng);
  }
  u8g2Fonts.setCursor(rx, 76);
  u8g2Fonts.print("UP  选上块");
  u8g2Fonts.setCursor(rx, 90);
  u8g2Fonts.print("MID 选中块");
  u8g2Fonts.setCursor(rx, 104);
  u8g2Fonts.print("DN  选下块");
  centerText("长按MID退出查找", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

// 词库便捷设置 (词库页/单词页长按MID)
void drawWordSettings() {
  drawTopBar(wordSetFromRead ? "单词设置" : "词库设置");
  if (wordSubKind != 0) {
    // ---- 子菜单 ----
    const char *title = "";
    int count = 0;
    const char *items[3] = { "", "", "" };
    if (wordSubKind == 1) {
      title = "排序方式";
      count = 3;
      items[0] = "按文件顺序"; items[1] = "按字母顺序"; items[2] = "乱序";
    } else if (wordSubKind == 2) {
      title = "开始学习";
      count = 2;
      items[0] = "开 (设为当前词库)"; items[1] = "关";
    } else if (wordSubKind == 3) {
      title = "背诵模式";
      count = 2;
      items[0] = "开 (自动跳到第一词)"; items[1] = "关";
    }
    centerText(title, u8g2_font_wqy14_t_gb2312, 34);
    int itemTop = 48;
    for (int i = 0; i < count; i++) {
      bool selected = (i == wordSubSel);
      if (selected) {
        display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
        u8g2Fonts.setForegroundColor(GxEPD_WHITE);
        u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
      } else {
        u8g2Fonts.setForegroundColor(GxEPD_BLACK);
        u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
      }
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(10, itemTop + 12);
      u8g2Fonts.print(items[i]);
      itemTop += ROW_H;
    }
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    centerText("MID确认  长按MID返回", u8g2_font_wqy12_t_gb2312, HINT_Y);
    return;
  }
  // ---- 主列表 ----
  static const char *names[] = { "排序", "开始学习", "背诵模式",
                                 "返回", "退出词库", "退回到主界面" };
  String curName = wordSetFromRead ? wordFileName
                                   : ((wordSel < (int)wordBooks.size()) ? String(wordBooks[wordSel].filename) : "");
  static const char *sortNames[] = { "按文件顺序", "按字母顺序", "乱序" };
  String vals[6];
  vals[0] = sortNames[wordSort > 2 ? 0 : wordSort];
  vals[1] = (!curName.isEmpty() && curName == wordActiveName) ? "开" : "关";
  vals[2] = wordDictate ? "开" : "关";
  vals[3] = "";
  vals[4] = "";
  vals[5] = "";
  if (wordSetSel < 0) wordSetSel = 0;
  int itemCount = wordSetCount();
  if (wordSetSel >= itemCount) wordSetSel = itemCount - 1;
  int itemTop = CONTENT_TOP + 4;
  for (int i = 0; i < itemCount; i++) {
    const char *nm = names[i];
    if (!wordSetFromRead && i == 4) nm = "退回到主界面";   // 词库页无"退出词库"
    bool selected = (i == wordSetSel);
    if (selected) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(8, itemTop + 12);
    u8g2Fonts.print(nm);
    if (vals[i].length() > 0) {
      int vw = getStringWidth(vals[i].c_str(), u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(SCREEN_W - 8 - vw, itemTop + 12);
      u8g2Fonts.print(vals[i]);
    }
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  centerText("MID进入  长按MID退出", u8g2_font_wqy12_t_gb2312, 128);
}

// 核对页: 按背诵顺序列出全部默写单词, 待掌握(本次按过MID)的词前面加星号
void drawWordReview() {
  drawTopBar("单词核对");
  if (wordTotal == 0 || !wordOpen) {
    centerText("没有单词", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2 - 10);
    centerText("按MID退出", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 14);
    return;
  }
  const int perPage = 6;
  int pages = ((int)wordTotal + perPage - 1) / perPage;
  if (wordReviewPage >= pages) wordReviewPage = pages - 1;
  String path = String(WORD_LIB_DIR) + "/" + wordFileName;
  File f = SD_MMC.open(path);
  int y = 30;
  int start = wordReviewPage * perPage;
  for (int i = 0; i < perPage; i++) {
    int ri = start + i;
    if (ri >= (int)wordTotal) break;
    uint32_t idx = wordOrder[ri];   // 按背诵(显示)顺序
    bool weak = wordWeakNew && wordWeakNew[idx];
    if (f) {
      if (!wordReadRecord(f, idx)) break;
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
      int x = 6;
      if (weak) {
        // 待掌握: 行首星号
        u8g2Fonts.setCursor(x, y);
        u8g2Fonts.print("*");
        x += getStringWidth("*", u8g2_font_wqy12_t_gb2312) + 2;
      }
      // 行1 较长时截断显示 (296-8-星号位)
      String l1 = String(wordLine[0]);
      u8g2Fonts.setCursor(x, y);
      int maxW = SCREEN_W - 8 - x;
      String shown = truncateName(l1, maxW, u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.print(shown);
    }
    y += 15;
  }
  if (f) f.close();
  if (wordReviewPage >= pages - 1)
    centerText("显示完毕,按MID退出", u8g2_font_wqy12_t_gb2312, HINT_Y);
  else
    centerText("按上下键翻页", u8g2_font_wqy12_t_gb2312, HINT_Y);
}

// ==================== 跳转至: 块选择与字母跳转 ====================
// 三分查找: 三块映射 UP/MID/DN; 块为单字母时跳转 (仅字母排序下可用)
static void wordJumpToLetter(int letter) {
  uint32_t pos = 0;
  if (wordFirst && wordTotal > 0) {
    pos = wordTotal;
    for (uint32_t i = 0; i < wordTotal; i++) {
      if (wordFirst[i] >= 'a' + letter) { pos = i; break; }
    }
    if (pos >= wordTotal) pos = wordTotal - 1;   // 无更大首字母 → 最后一个单词
  }
  jumpFromPos = wordPos;
  wordPos = pos;
  jumpActive = true;
  uiState = UI_WORD_READING;
  navStepCount = 0;
  displayWordPage(true);
}

static void wordJumpSelect(int block) {
  int b1lo, b1hi, b2lo, b2hi, b3lo, b3hi;
  if (jumpFirstLevel) {
    b1lo = 0;  b1hi = 10;   // a~k
    b2lo = 7;  b2hi = 18;   // h~s
    b3lo = 19; b3hi = 25;   // t~z
  } else {
    wordJumpBlocks(jumpLo, jumpHi, b1lo, b1hi, b2lo, b2hi, b3lo, b3hi);
  }
  int lo = 0, hi = 0;
  if (block == 0) { lo = b1lo; hi = b1hi; }
  else if (block == 1) { lo = b2lo; hi = b2hi; }
  else { lo = b3lo; hi = b3hi; }
  if (lo == hi) { wordJumpToLetter(lo); return; }
  jumpLo = lo; jumpHi = hi;
  jumpFirstLevel = false;
  navStepCount++;
  refreshScreen(shouldFullRefresh());
}

// ==================== 主界面单词信息 + 催学习彩蛋 ====================
// 催学习: 已设"开始学习"且有未掌握单词, 距上次进入单词页 >24h 才可能触发;
// 24h时概率30%, 线性增长, 72h时100%; 触发后"单词"二字变为随机催学习文案。
static const char *WORD_NAG_LIST[] = {
  "快点来背啊", "单词在等你", "再不背就忘光啦", "背单词时间到",
  "你的单词在哭泣", "快来学习吧", "单词君想你了", "是时候背单词了",
  "别让单词等太久", "今天背了吗", "单词在呼唤你", "再不背就过期了"
};
#define WORD_NAG_COUNT 12

// 刷新主界面"单词"框的 学习进度 + 催学习文案 (进入主界面时调用, 需在绘制循环外)
void refreshWordHomeInfo() {
  if (sdFileMoveRunning) { wordInfoDirty = true; return; }   // 整理任务运行中: 稍后再刷 (避免双核碰SD)
  wordInfoDirty = false;
  wordNag[0] = '\0';
  wordActiveName[0] = '\0';
  wordActiveMastered = 0;
  wordActiveTotal = 0;
  if (sdState != SD_OK) return;
  bool needPower = !sdPowerEnabled;
  if (needPower) sdPowerOn("读取学习进度");
  if (!sdPowerEnabled) return;
  if (SD_MMC.exists(WORD_ACTIVE_FILE)) {
    File af = SD_MMC.open(WORD_ACTIVE_FILE);
    if (af) {
      String nm = af.readStringUntil('\n');
      af.close();
      nm.trim();
      if (nm.length() > 0 && nm.length() < FILENAME_MAX_LEN) {
        strncpy(wordActiveName, nm.c_str(), FILENAME_MAX_LEN - 1);
        wordActiveName[FILENAME_MAX_LEN - 1] = '\0';
        String wp = String(WORD_LIB_DIR) + "/" + nm;
        if (SD_MMC.exists(wp)) {
          File wf = SD_MMC.open(wp);
          if (wf) {
            uint8_t hdr[16];
            if (wf.read(hdr, 16) == 16 && hdr[0]=='L' && hdr[1]=='W' && hdr[2]=='R' && hdr[3]=='D') {
              wordActiveTotal = ((uint32_t)hdr[8] << 24) | ((uint32_t)hdr[9] << 16) |
                                ((uint32_t)hdr[10] << 8) | hdr[11];
              if (wordActiveTotal > WORD_MAX_WORDS) wordActiveTotal = 0;
            }
            wf.close();
          }
          bool started = false;
          wordActiveMastered = wordMasteredOf(nm.c_str(), wordActiveTotal, &started);
          if (!started) wordActiveMastered = 0;
        }
      }
    }
  }
  // 催学习判定
  if (wordActiveName[0] && wordActiveTotal > 0 && wordActiveMastered < wordActiveTotal) {
    Time t = readRtcTime();
    if (t.yr >= 2024 && t.yr <= 2099 && wordLastVisit > 0) {
      uint32_t nowMin = (uint32_t)ymdToDays(t.yr, t.mon, t.date) * 1440 + t.hr * 60 + t.min;
      if (nowMin > wordLastVisit) {
        uint32_t diffMin = nowMin - wordLastVisit;
        if (diffMin >= 24 * 60) {
          float p = 0.30f + 0.70f * (float)(diffMin - 24 * 60) / (48.0f * 60.0f);
          if (p > 1.0f) p = 1.0f;
          if (esp_random() % 1000 < (uint32_t)(p * 1000.0f)) {
            strncpy(wordNag, WORD_NAG_LIST[esp_random() % WORD_NAG_COUNT], sizeof(wordNag) - 1);
            wordNag[sizeof(wordNag) - 1] = '\0';
            Serial.printf("催学习触发: %s (距上次%d分钟)\n", wordNag, diffMin);
          }
        }
      }
    }
  }
  if (needPower) sdPowerOff("学习进度读取完成");
}

// ==================== 开机文件整理任务 (Core0) ====================
// 开机自动把根目录的小说(.txt/.md/.csv)与词库(.liwarewords)剪贴到 /Novels /Words:
//   * 目标无重名 → 直接剪贴
//   * 目标有重名 → SHA256 比较:
//       - 不同 → 新文件加序号 (1)(2)(3)... (扩展名前, 已存在则序号自增), 再剪贴
//       - 相同 → 记录 "文件名 | sha256" 到 NotCopyFIle.LiwareSystemFile, 并删除根目录源文件
// 所有路径不存在则自动创建。任务在 Core0 运行, 主进程(Core1)运行期间不触碰SD
// (与双核索引构建同样的隔离约定), SD 保持上电直至任务完成。

// 在扩展名前插入序号: "x.txt" → "x(1).txt"
static String fileInsertSeq(const String& name, int n) {
  int dot = name.lastIndexOf('.');
  if (dot <= 0) return name + "(" + String(n) + ")";
  return name.substring(0, dot) + "(" + String(n) + ")" + name.substring(dot);
}

// 追加重复文件记录到 NotCopyFIle.LiwareSystemFile (同名条目已存在则跳过)
static void appendNotCopyRecord(const String& name, const char* hash) {
  if (SD_MMC.exists(NOTCOPY_FILE)) {
    File f = SD_MMC.open(NOTCOPY_FILE);
    if (f) {
      while (f.available()) {
        String line = f.readStringUntil('\n');
        int bar = line.indexOf('|');
        if (bar > 0) {
          String nm = line.substring(0, bar);
          nm.trim();
          if (nm == name) { f.close(); return; }
        }
      }
      f.close();
    }
  }
  File f = SD_MMC.open(NOTCOPY_FILE, FILE_APPEND);
  if (f) {
    f.printf("%s | %s\n", name.c_str(), hash);
    f.close();
  }
}

// 剪贴单个根目录文件到目标目录 (返回是否发生了动作)
static bool moveOneRootFile(const String& name, const String& dstDir) {
  String srcPath = "/" + name;
  String dstPath = dstDir + "/" + name;
  if (!SD_MMC.exists(dstPath)) {
    // 无重名: 直接剪贴
    if (SD_MMC.rename(srcPath, dstPath)) {
      Serial.printf("[整理] 剪贴 %s → %s\n", srcPath.c_str(), dstPath.c_str());
      return true;
    }
    return false;
  }
  // 重名: SHA256 比较 (ESP32 硬件加速)
  char h1[65], h2[65];
  if (!sha256FileHex(srcPath.c_str(), h1) || !sha256FileHex(dstPath.c_str(), h2)) return false;
  if (strcmp(h1, h2) == 0) {
    // 内容相同: 不剪贴, 记录 文件名|hash, 删除根目录源文件 (内容已在目标目录)
    appendNotCopyRecord(name, h1);
    SD_MMC.remove(srcPath);
    Serial.printf("[整理] 重复文件 %s (SHA256相同), 已记录并删除\n", srcPath.c_str());
    return true;
  }
  // 内容不同: 加序号 (1)(2)(3)..., 已存在则自增
  String newName = name;
  for (int i = 1; i <= 999; i++) {
    newName = fileInsertSeq(name, i);
    if (!SD_MMC.exists(dstDir + "/" + newName)) break;
  }
  String newPath = dstDir + "/" + newName;
  if (SD_MMC.rename(srcPath, newPath)) {
    Serial.printf("[整理] 剪贴 %s → %s (重名且SHA256不同)\n", srcPath.c_str(), newPath.c_str());
    return true;
  }
  return false;
}

// Core0 整理任务: 目录不存在则创建, 扫描根目录并剪贴
static void sdFileMoveTask(void* arg) {
  sdMkdirs(NOVEL_DIR);
  sdMkdirs(WORD_LIB_DIR);
  sdMkdirs("/SystemFile/SDFile");
  File root = SD_MMC.open("/");
  if (root) {
    File f = root.openNextFile();
    while (f) {
      if (!f.isDirectory()) {
        String name = String(f.name());
        int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        String ext = getExtension(name);
        String dstDir;
        if (ext == "txt" || ext == "md" || ext == "csv") dstDir = NOVEL_DIR;
        else if (ext == "liwarewords") dstDir = WORD_LIB_DIR;
        f.close();   // 关闭句柄后再移动, 避免FATFS占用
        if (dstDir.length() > 0) {
          if (moveOneRootFile(name, dstDir)) sdFileMoveHadWork = true;
        }
      } else {
        f.close();
      }
      f = root.openNextFile();
    }
    root.close();
  }
  sdFileMoveRunning = false;
  sdFileMoveDone = true;
  vTaskDelete(NULL);
}

// 启动整理任务 (SD需已上电; 返回是否成功启动)
bool sdFileMoveStart() {
  if (sdFileMoveRunning) return false;
  sdFileMoveRunning = true;
  sdFileMoveDone = false;
  sdFileMoveHadWork = false;
  if (xTaskCreatePinnedToCore(sdFileMoveTask, "sdMove", 4096, nullptr, 1, nullptr, 0) != pdPASS) {
    sdFileMoveRunning = false;
    return false;
  }
  Serial.println("开机文件整理任务已启动 (Core0)");
  return true;
}

// ==================== NTP / 配网 ====================
void refreshScreen(bool fullRefresh);   // 前置声明

// RTC时间有效性检查 (参考时钟固件: 含星期范围校验)
bool isRTCValid() {
  Time t = readRtcTime();
  if (t.yr < 2024 || t.yr > 2099) return false;
  if (t.mon < 1 || t.mon > 12) return false;
  if (t.date < 1 || t.date > 31) return false;
  if (t.hr > 23) return false;
  if (t.min > 59) return false;
  if (t.sec > 59) return false;
  if (t.day < 0 || t.day > 7) return false;
  return true;
}

// 从 SPIFFS WiFi 文件读全部凭据 (格式: SSID,密码, # 开头为注释; 上限 WIFI_CRED_MAX)
void loadWiFiFromSpiffs() {
  if (!spiffsReady) return;
  if (!SPIFFS.exists(WIFI_FILE_SPIFFS)) return;
  File f = SPIFFS.open(WIFI_FILE_SPIFFS, FILE_READ);
  if (!f) return;
  while (f.available() && wifiCredCount < WIFI_CRED_MAX) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0 || line.startsWith("#")) continue;
    int comma = line.indexOf(',');
    if (comma <= 0) continue;
    String ssid = line.substring(0, comma); ssid.trim();
    String pass = line.substring(comma + 1); pass.trim();
    if (ssid.length() == 0 || ssid.length() >= 33 || pass.length() >= 33) continue;
    // 去重 (同 SSID 更新密码)
    bool dup = false;
    for (int i = 0; i < wifiCredCount; i++) {
      if (strcmp(credentials[i].ssid, ssid.c_str()) == 0) {
        strncpy(credentials[i].password, pass.c_str(), 32);
        credentials[i].password[32] = '\0';
        dup = true;
        break;
      }
    }
    if (dup) continue;
    strncpy(credentials[wifiCredCount].ssid, ssid.c_str(), 32);
    credentials[wifiCredCount].ssid[32] = '\0';
    strncpy(credentials[wifiCredCount].password, pass.c_str(), 32);
    credentials[wifiCredCount].password[32] = '\0';
    credentials[wifiCredCount].valid = true;
    wifiCredCount++;
  }
  f.close();
}

// 内存凭据全量写入 SPIFFS (SD 不可用时的持久存储)
void saveWiFiToSpiffs() {
  if (!spiffsReady) return;
  File f = SPIFFS.open(WIFI_FILE_SPIFFS, FILE_WRITE);
  if (!f) return;
  f.println("# LiwareElectron WiFi配置文件");
  f.println("# 格式: SSID,密码");
  for (int i = 0; i < wifiCredCount; i++) {
    if (!credentials[i].valid) continue;
    f.print(credentials[i].ssid);
    f.print(',');
    f.println(credentials[i].password);
  }
  f.close();
}

// 检测 SD 卡 \SystemFile\SDFile\WiFi.liwareSysFile 并导入 (需 SD 已上电; 导入后删除源文件)
void addWiFiCredential(const String& ssid, const String& password);   // 前置声明
bool saveWiFiCredentials();                                            // 前置声明
void importWiFiFromSd() {
  if (!sdPowerEnabled) return;
  if (!SD_MMC.exists(WIFI_FILE_SD)) return;
  File f = SD_MMC.open(WIFI_FILE_SD);
  if (!f) return;
  bool imported = false;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (line.length() == 0 || line.startsWith("#")) continue;
    int comma = line.indexOf(',');
    if (comma <= 0) continue;
    String ssid = line.substring(0, comma); ssid.trim();
    String pass = line.substring(comma + 1); pass.trim();
    if (ssid.length() > 0 && ssid.length() < 33 && pass.length() < 33) {
      addWiFiCredential(ssid, pass);
      imported = true;
      logWrite("[Info]", "从SD导入WiFi凭据: %s", ssid.c_str());
    }
  }
  f.close();
  if (imported) {
    saveWiFiCredentials();
    SD_MMC.remove(WIFI_FILE_SD);   // 导入完成删除源文件, 避免重复导入
    logWrite("[Info]", "WiFi凭据已导入并删除SD源文件");
  } else {
    SD_MMC.remove(WIFI_FILE_SD);   // 文件格式无效也删除, 防止每次开机解析
    logWrite("[Warning]", "SD WiFi文件无有效凭据, 已删除");
  }
}

void loadWiFiCredentials() {
  // 清空
  for (int i = 0; i < WIFI_CRED_MAX; i++) {
    credentials[i].valid = false;
    credentials[i].ssid[0] = '\0';
    credentials[i].password[0] = '\0';
  }
  wifiCredCount = 0;
  // 1) SPIFFS 全量 (主存储)
  loadWiFiFromSpiffs();
  // 2) EEPROM 最近5个 (合并去重; 首次迁移/SPIFFS损坏时的兜底)
  uint16_t magic = 0;
  EEPROM.get(EEPROM_WIFI_MAGIC_ADDR, magic);
  if (magic == 0xAA55) {
    for (int i = 0; i < EEPROM_WIFI_MAX; i++) {
      int addr = EEPROM_WIFI_START + i * EEPROM_WIFI_CRED_SIZE;
      char first = EEPROM.read(addr);
      if (first == 0) continue;
      char ssid[33], pass[33];
      for (int j = 0; j < 32; j++) ssid[j] = EEPROM.read(addr + j);
      ssid[32] = '\0';
      for (int j = 0; j < 32; j++) pass[j] = EEPROM.read(addr + 32 + j);
      pass[32] = '\0';
      if (wifiCredCount >= WIFI_CRED_MAX) break;
      bool dup = false;
      for (int k = 0; k < wifiCredCount; k++)
        if (strcmp(credentials[k].ssid, ssid) == 0) { dup = true; break; }
      if (dup) continue;
      strncpy(credentials[wifiCredCount].ssid, ssid, 32);
      credentials[wifiCredCount].ssid[32] = '\0';
      strncpy(credentials[wifiCredCount].password, pass, 32);
      credentials[wifiCredCount].password[32] = '\0';
      credentials[wifiCredCount].valid = true;
      wifiCredCount++;
    }
  }
}

bool saveWiFiCredentials() {
  // SPIFFS 全量 (主存储)
  saveWiFiToSpiffs();
  // EEPROM 仅镜像最近5个 (大幅减少EEPROM占用/磨损)
  for (int i = 0; i < EEPROM_WIFI_MAX; i++) {
    int addr = EEPROM_WIFI_START + i * EEPROM_WIFI_CRED_SIZE;
    if (i < wifiCredCount && credentials[i].valid) {
      for (int j = 0; j < 32; j++) EEPROM.write(addr + j, credentials[i].ssid[j]);
      for (int j = 0; j < 32; j++) EEPROM.write(addr + 32 + j, credentials[i].password[j]);
    } else {
      for (int j = 0; j < EEPROM_WIFI_CRED_SIZE; j++) EEPROM.write(addr + j, 0);
    }
  }
  EEPROM.put(EEPROM_WIFI_MAGIC_ADDR, (uint16_t)0xAA55);
  return EEPROM.commit();
}

void addWiFiCredential(const String& ssid, const String& password) {
  // 已存在 → 更新密码并提到最前 (最近使用优先)
  for (int i = 0; i < wifiCredCount; i++) {
    if (credentials[i].valid && strcmp(credentials[i].ssid, ssid.c_str()) == 0) {
      strncpy(credentials[i].password, password.c_str(), 32);
      credentials[i].password[32] = '\0';
      WiFiCredential tmp = credentials[i];
      for (int j = i; j > 0; j--) credentials[j] = credentials[j - 1];
      credentials[0] = tmp;
      return;
    }
  }
  if (wifiCredCount >= WIFI_CRED_MAX) {
    // 满员: 丢弃最旧 (末尾), 新凭据插到最前
    wifiCredCount--;
  }
  for (int i = wifiCredCount; i > 0; i--) credentials[i] = credentials[i - 1];
  strncpy(credentials[0].ssid, ssid.c_str(), 32);
  credentials[0].ssid[32] = '\0';
  strncpy(credentials[0].password, password.c_str(), 32);
  credentials[0].password[32] = '\0';
  credentials[0].valid = true;
  wifiCredCount++;
}

// 用已保存凭据连接WiFi; maxTryArg>0 时限制尝试凭据数 (手动检查等交互场景传小值提速)
bool connectSavedWifi(const char* reason, int maxTryArg = -1) {
  logWrite("[Info]", "WiFi连接开始 (原因: %s)", reason ? reason : "未知");
  WiFi.mode(WIFI_STA);
  int maxTry = (maxTryArg > 0) ? maxTryArg : ((wifiCredCount < 15) ? wifiCredCount : 15);
  for (int i = 0; i < maxTry; i++) {
    if (!credentials[i].valid) continue;
    Serial.printf("尝试连接: %s\n", credentials[i].ssid);
    WiFi.begin(credentials[i].ssid, credentials[i].password);
    int attempts = 0;
    while (WiFi.status() != WL_CONNECTED && attempts < 10) {   // 每凭据最多5秒
      delay(500);
      attempts++;
    }
    if (WiFi.status() == WL_CONNECTED) {
      Serial.print("WiFi已连接: ");
      Serial.println(WiFi.localIP());
      logWrite("[Info]", "WiFi连接成功 (原因: %s)", reason ? reason : "未知");
      return true;
    }
    WiFi.disconnect();
  }
  logWrite("[Warning]", "WiFi连接失败 (原因: %s)", reason ? reason : "未知");
  return false;
}

// ==================== OTA 在线更新 ====================
// 版本号 "vX.Y" → 整数 (v1.0→100, v5.2→502), 用于比较
static int otaParseVer(const char* s) {
  int maj = 0, min = 0;
  const char* p = s;
  while (*p && !((*p >= '0') && (*p <= '9'))) p++;
  while (*p && (*p >= '0') && (*p <= '9')) { maj = maj * 10 + (*p - '0'); p++; }
  if (*p == '.' || *p == ':') {
    p++;
    while (*p && (*p >= '0') && (*p <= '9')) { min = min * 10 + (*p - '0'); p++; }
  }
  return maj * 100 + min;
}

// GET 文本 (WiFi需已连接); 返回是否成功
// 仅用于 OTA 版本检查 (轻量文本), 超时收紧到 5s, 避免检查更新拖太久
static bool otaHttpGetText(const char* url, char* buf, int cap) {
  if (WiFi.status() != WL_CONNECTED) return false;
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(5000);
  if (!http.begin(url)) return false;
  int code = http.GET();
  if (code != HTTP_CODE_OK) { http.end(); return false; }
  int len = http.getSize();
  if (len < 0 || len >= cap - 1) len = cap - 1;
  int got = 0;
  WiFiClient* s = http.getStreamPtr();
  while (got < len) {
    int n = s->read((uint8_t*)buf + got, len - got);
    if (n <= 0) break;
    got += n;
  }
  buf[got] = 0;
  http.end();
  return got > 0;
}

// 开机联网检查: lastestVersion.txt → 比较版本 → CodeVersion.txt 日志
// 发现可更新版本返回 true (填充 otaNewVersion/otaLog), 否则 false
static bool otaCheckForUpdate() {
  char url[176];
  char buf[512];
  // 1. 最新版本号
  snprintf(url, sizeof(url), OTA_BASE_URL "/lastestVersion.txt");
  if (!otaHttpGetText(url, buf, sizeof(buf))) return false;
  // 取第一行 (trim)
  char ver[24] = "";
  {
    int i = 0;
    while (buf[i] && buf[i] != '\n' && buf[i] != '\r' && i < 23) { ver[i] = buf[i]; i++; }
    ver[i] = 0;
  }
  if (ver[0] == 0) return false;
  // 2. 跳过版本检查
  char skip[9] = "";
  for (int i = 0; i < 8; i++) skip[i] = (char)EEPROM.read(EEPROM_OTA_SKIP_ADDR + i);
  skip[8] = 0;
  if (strcasecmp(skip, ver) == 0) {
    Serial.printf("[ota] 已跳过版本 %s\n", ver);
    return false;
  }
  // 3. 版本比较
  if (otaParseVer(ver) <= otaParseVer(SystemVersion)) return false;
  strncpy(otaNewVersion, ver, sizeof(otaNewVersion) - 1);
  otaNewVersion[sizeof(otaNewVersion) - 1] = 0;
  // 4. 更新日志 (CodeVersion.txt 的 notice 段)
  snprintf(url, sizeof(url), OTA_BASE_URL "/%s/CodeVersion.txt", otaNewVersion);
  if (otaHttpGetText(url, buf, sizeof(buf))) {
    const char* p = strstr(buf, "notice");
    if (p) {
      p = strchr(p, ':');
      if (p) p++;
      while (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') p++;
    } else p = buf;
    // 换行合并为空格, 截断
    int o = 0;
    bool lastSpace = false;
    for (; *p && o < (int)sizeof(otaLog) - 2; p++) {
      if (*p == '\n' || *p == '\r' || *p == '\t') {
        if (!lastSpace) { otaLog[o++] = ' '; lastSpace = true; }
      } else {
        otaLog[o++] = *p;
        lastSpace = false;
      }
    }
    otaLog[o] = 0;
  } else {
    snprintf(otaLog, sizeof(otaLog), "新版本 %s 已发布", otaNewVersion);
  }
  // 5. 固件SHA256 (SD卡本地更新校验用; 服务器无此文件则置空, SD卡更新自动失效)
  otaRemoteSha[0] = 0;
  snprintf(url, sizeof(url), OTA_BASE_URL "/%s/firmware.bin.sha256", otaNewVersion);
  if (otaHttpGetText(url, buf, sizeof(buf))) {
    char sha[65] = "";
    int i = 0;
    while (buf[i] && buf[i] != '\n' && buf[i] != '\r' && i < 64) { sha[i] = buf[i]; i++; }
    sha[i] = 0;
    if (i == 64) { strncpy(otaRemoteSha, sha, 64); otaRemoteSha[64] = 0; }
  }
  if (otaRemoteSha[0]) Serial.printf("[ota] 远程固件SHA256: %s\n", otaRemoteSha);
  Serial.printf("[ota] 发现新版本: %s\n", otaNewVersion);
  // 成功完成一次检查: 记录检查时间 (供 12小时 间隔节流; RTC无效不记录)
  uint32_t now = nowMinutes();
  if (now > 0) {
    EEPROM.put(EEPROM_OTA_CHECK_TIME_ADDR, now);
    EEPROM.commit();
  }
  return true;
}

static void otaWriteSkip(const char* ver) {
  for (int i = 0; i < 8; i++) EEPROM.write(EEPROM_OTA_SKIP_ADDR + i, ver[i] ? ver[i] : 0);
  EEPROM.commit();
  Serial.printf("[ota] 跳过版本 %s\n", ver);
}

// ===== OTA 页面绘制 (内容函数, 在 paged 循环内调用) =====
static void otaDrawPromptContent() {
  u8g2Fonts.setFontMode(1);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  centerText("发现新更新!", u8g2_font_wqy14_t_gb2312, 16);
  char line[64];
  snprintf(line, sizeof(line), "当前版本 %s    目标版本 %s", SystemVersion, otaNewVersion);
  centerText(line, u8g2_font_wqy12_t_gb2312, 34);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setCursor(8, 50);
  u8g2Fonts.print("更新日志:");
  // 日志最多两行 (逐字符截断)
  String log = String(otaLog);
  String l1 = truncateName(log, 280, u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setCursor(8, 66);
  u8g2Fonts.print(l1);
  if (l1.length() > 3 && l1.endsWith("...")) {
    String rest = log.substring(l1.length() - 3);   // 去掉截断标记继续
    String l2 = truncateName(rest, 280, u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(8, 82);
    u8g2Fonts.print(l2);
  }
  centerText("更新期间请保持设备电量充足", u8g2_font_wqy12_t_gb2312, 96);
  // 四个按钮: 现在更新 / 手机推送 / 暂不更新 / 跳过该版本
  const char* btns[4] = { "现在更新", "手机推送", "暂不更新", "跳过该版本" };
  for (int i = 0; i < 4; i++) {
    int x = 4 + i * 72;
    bool sel = (i == otaSel);
    if (sel) {
      display.fillRect(x, 104, 70, 18, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      display.drawRect(x, 104, 70, 18, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    int tw = getStringWidth(btns[i], u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(x + (70 - tw) / 2, 117);
    u8g2Fonts.print(btns[i]);
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
}

// 手机推送等待页: 本机IP + 操作指引 (上传开始后由 otaDrawDownloadContent 覆盖进度)
static void otaDrawPushContent() {
  centerText("等待手机推送", u8g2_font_wqy14_t_gb2312, 16);
  char line[64];
  snprintf(line, sizeof(line), "本机IP: %s", WiFi.localIP().toString().c_str());
  centerText(line, u8g2_font_wqy12_t_gb2312, 36);
  centerText("请将手机连接到同一WiFi下", u8g2_font_wqy12_t_gb2312, 54);
  centerText("打开 electron.liware.top/software", u8g2_font_wqy12_t_gb2312, 70);
  centerText("选择型号并填入本机IP", u8g2_font_wqy12_t_gb2312, 86);
  centerText("长按MID取消", u8g2_font_wqy12_t_gb2312, 108);
}

// ==================== WiFi 未连接定期提示弹窗 ====================
// 开机时若未连接WiFi (无凭据/连接失败), 每5天弹窗一次:
//   "系统需要连接Wi-Fi来保证系统正常运行" / "请您选择是否连接Wi-Fi"
//   选项: 连接Wi-Fi (→手机配网流程) / 不连接Wi-Fi (5天后再提示) / 下次开机时提示我

// 是否需要提示 (开机时调用)
// EEPROM: 0xFFFFFFFF=从未提示过(新设备/首次), 0xFFFFFFFE=RTC无效期间已提示过, 其他=上次提示日
static bool wifiPromptShouldShow() {
  if (EEPROM.read(EEPROM_WIFI_PROMPT_NEXT_ADDR) == 1) return true;   // 上次选了"下次开机提示"
  uint32_t lastDay = 0;
  EEPROM.get(EEPROM_WIFI_PROMPT_DAY_ADDR, lastDay);
  Time t = readRtcTime();
  if (t.yr >= 2024 && t.yr <= 2099) {
    uint32_t today = (uint32_t)ymdToDays(t.yr, t.mon, t.date);
    if (lastDay == 0xFFFFFFFF) return true;        // 从未提示过
    if (lastDay == 0xFFFFFFFE) return false;       // RTC无效期间已提示过, 等RTC有效后按5天算
    return (today >= lastDay) && (today - lastDay >= WIFI_PROMPT_INTERVAL_DAYS);
  }
  return (lastDay == 0xFFFFFFFF);   // RTC无效: 仅从未提示过时提示一次
}

// 记录本次提示日 (选"不连接Wi-Fi"时调用; RTC无效记0xFFFFFFFE表示已提示过)
static void wifiPromptRecordDay() {
  EEPROM.write(EEPROM_WIFI_PROMPT_NEXT_ADDR, 0);
  Time t = readRtcTime();
  if (t.yr >= 2024 && t.yr <= 2099) {
    uint32_t today = (uint32_t)ymdToDays(t.yr, t.mon, t.date);
    EEPROM.put(EEPROM_WIFI_PROMPT_DAY_ADDR, today);
  } else {
    EEPROM.put(EEPROM_WIFI_PROMPT_DAY_ADDR, (uint32_t)0xFFFFFFFE);
  }
  EEPROM.commit();
}

// 弹窗绘制 (三个选项, 列表式)
static void wifiPromptDraw() {
  centerText("系统需要连接Wi-Fi", u8g2_font_wqy14_t_gb2312, 18);
  centerText("来保证系统正常运行", u8g2_font_wqy12_t_gb2312, 36);
  centerText("请您选择是否连接Wi-Fi", u8g2_font_wqy12_t_gb2312, 54);
  const char* opts[3] = { "连接Wi-Fi", "不连接Wi-Fi", "下次开机时提示我" };
  int itemTop = 68;
  for (int i = 0; i < 3; i++) {
    bool sel = (i == wifiPromptSel);
    if (sel) {
      display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      display.drawRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(10, itemTop + 12);
    u8g2Fonts.print(opts[i]);
    itemTop += ROW_H;
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
}

static void otaDrawDownloadContent() {
  centerText("更新进度", u8g2_font_wqy14_t_gb2312, 20);
  int barX = 20, barY = 38, barW = SCREEN_W - 40, barH = 14;
  display.drawRect(barX, barY, barW, barH, GxEPD_BLACK);
  int pct = 0;
  if (otaTotalBytes > 0) pct = (int)((uint64_t)otaDoneBytes * 100 / otaTotalBytes);
  if (pct > 100) pct = 100;
  int fillW = (barW - 2) * pct / 100;
  if (fillW > 0) display.fillRect(barX + 1, barY + 1, fillW, barH - 2, GxEPD_BLACK);
  char line[64];
  char ds[16], ts[16];
  formatFileSize(otaDoneBytes, ds, sizeof(ds));
  formatFileSize(otaTotalBytes, ts, sizeof(ts));
  if (otaTotalBytes > 0) snprintf(line, sizeof(line), "%s / %s  (%d%%)", ds, ts, pct);
  else snprintf(line, sizeof(line), "已接收 %s", ds);
  centerText(line, u8g2_font_wqy12_t_gb2312, barY + barH + 18);
  if (otaSpeedBps > 0) {
    char sp[16];
    formatFileSize(otaSpeedBps, sp, sizeof(sp));
    snprintf(line, sizeof(line), "下载速度 %s/s", sp);
  } else {
    snprintf(line, sizeof(line), "下载速度 ...");
  }
  centerText(line, u8g2_font_wqy12_t_gb2312, barY + barH + 38);
  centerText("更新期间请勿断电", u8g2_font_wqy12_t_gb2312, barY + barH + 58);
}

static void otaDrawResultContent() {
  centerText(otaResultOk ? "更新成功" : "更新失败", u8g2_font_wqy16_t_gb2312, 50);
  if (otaResultOk) {
    centerText("已切换到新版本, 按MID继续", u8g2_font_wqy12_t_gb2312, 76);
  } else {
    centerText("按MID返回", u8g2_font_wqy12_t_gb2312, 76);
    // 失败原因 (单行截断到屏幕宽度)
    if (otaFailReason[0]) {
      String rs = truncateName(String((const char*)otaFailReason), 280, u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
      u8g2Fonts.setCursor(8, 94);
      u8g2Fonts.print(rs);
    }
  }
}

// 独立页面刷新 (下载循环内/失败提示用; full=全刷, 否则局刷)
static void otaDrawPage(void (*content)(), bool full) {
  if (!epdPowered) epdPowerOn();
  if (full) display.setFullWindow();
  else display.setPartialWindow(0, 0, SCREEN_W, SCREEN_H);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    content();
  } while (display.nextPage());
  display.setFullWindow();
}

// 更新失败统一出口 (预启动阶段失败: WiFi连接失败/任务创建失败等):
// 画报错弹窗 (重新尝试/退出更新), 交还 loop
static void otaDrawFailContent();   // 前置声明 (定义见 网络下载区)
static void otaFailResult(const char* reason) {
  if (otaHandle) { esp_ota_abort(otaHandle); otaHandle = 0; }
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  strncpy((char*)otaFailReason, reason ? reason : "未知错误", sizeof(otaFailReason) - 1);
  otaFailReason[sizeof(otaFailReason) - 1] = 0;
  Serial.printf("[ota] 更新失败: %s\n", (const char*)otaFailReason);
  logWrite("[Error]", "OTA更新失败: %s", (const char*)otaFailReason);
  otaDownloading = false;
  otaResultOk = false;
  otaNetDownload = false;
  uiState = UI_OTA_FAIL;
  otaFailSel = 0;
  otaDrawPage(otaDrawFailContent, true);
  esp_task_wdt_init(5, true);   // 恢复看门狗超时 (更新期间放宽到60s)
}

// ==================== OTA 网络下载: HttpsOTAUpdate (事件回调式) ====================
// 按实测跑通的方案重构: 固件走 http 明文下载 (无TLS开销), HttpsOTAUpdate 库自建任务
// 执行 esp_https_ota (自动写入OTA分区+校验+设启动分区), 事件回调只更新进度变量;
// Core0 的 otaUiTask 负责刷进度 + 30秒停滞检测:
//   停滞 (30s进度未涨) → 断开WiFi强制库任务失败退出 → 报错弹窗 (重新尝试/退出更新);
// 下载中 loop 挂起 (禁触摸/禁自动休眠/禁低电压休眠), 下载结束才恢复自动休眠。

// 报错弹窗绘制: 原因 + 两个按钮 (重新尝试/退出更新)
static void otaDrawFailContent() {
  centerText("更新失败", u8g2_font_wqy14_t_gb2312, 22);
  String reason = (otaFailReason[0]) ? String((const char*)otaFailReason) : String("更新失败, 请重试");
  String rs = truncateName(reason, 280, u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
  int rw = getStringWidth(rs.c_str(), u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setCursor((SCREEN_W - rw) / 2, 46);
  u8g2Fonts.print(rs);
  centerText("下载停滞或失败, 请选择操作", u8g2_font_wqy12_t_gb2312, 66);
  // 两个按钮
  const char* btns[2] = { "重新尝试", "退出更新" };
  for (int i = 0; i < 2; i++) {
    int x = 8 + i * 144;
    bool sel = (i == otaFailSel);
    if (sel) {
      display.fillRect(x, 88, 136, 22, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_WHITE);
      u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
    } else {
      display.drawRect(x, 88, 136, 22, GxEPD_BLACK);
      u8g2Fonts.setForegroundColor(GxEPD_BLACK);
      u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    }
    int tw = getStringWidth(btns[i], u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(x + (136 - tw) / 2, 104);
    u8g2Fonts.print(btns[i]);
  }
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
}

// esp_http_client 事件回调 (下载任务上下文, 只更新 volatile 进度变量 + 节流打印)
static esp_err_t otaHttpEvent(esp_http_client_event_t* event) {
  switch (event->event_id) {
    case HTTP_EVENT_ON_HEADER:
      if (event->header_key && strcmp(event->header_key, "Content-Length") == 0) {
        otaTotalBytes = atoi(event->header_value);
        Serial.printf("[ota] 固件大小: %uB\n", (unsigned)otaTotalBytes);
      }
      break;
    case HTTP_EVENT_ON_DATA:
      otaDoneBytes += (uint32_t)event->data_len;
      {
        static unsigned long lastSpeedMs = 0;
        static uint32_t lastBytes = 0;
        static unsigned long lastLogMs = 0;
        unsigned long now = millis();
        if (lastSpeedMs == 0) { lastSpeedMs = now; lastBytes = otaDoneBytes; }
        if (now - lastSpeedMs >= 1000) {
          otaSpeedBps = (uint32_t)((uint64_t)(otaDoneBytes - lastBytes) * 1000 / (now - lastSpeedMs));
          lastBytes = otaDoneBytes;
          lastSpeedMs = now;
        }
        if (now - lastLogMs >= 2000) {
          lastLogMs = now;
          Serial.printf("[ota] %u/%u (%u%%) %uB/s\n", (unsigned)otaDoneBytes,
                        (unsigned)otaTotalBytes,
                        otaTotalBytes ? (unsigned)((uint64_t)otaDoneBytes * 100 / otaTotalBytes) : 0,
                        (unsigned)otaSpeedBps);
        }
      }
      break;
    case HTTP_EVENT_ON_CONNECTED:
      Serial.println("[ota] HTTP已连接");
      break;
    case HTTP_EVENT_ERROR:
      Serial.println("[ota] HTTP错误");
      break;
    case HTTP_EVENT_DISCONNECTED:
      Serial.println("[ota] HTTP已断开");
      break;
    default:
      break;
  }
  return ESP_OK;
}

// Core1: 网络下载任务 — 自管状态机, 不用 HttpsOTAUpdate 库!
// 库的 begin() 不重置事件组: 失败重试后 FAIL|UPDATING 位同时置位, status() 恒返回
// ERR, 导致下载完成(HTTP断开)后永远检测不到结果 → 死循环刷屏不重启 (实机复现)。
// 本实现直接用 esp_https_ota 系列 API, 完成/失败由本任务自行置标志, 彻底根除。
static void otaNetTask(void* arg) {
  esp_task_wdt_delete(NULL);   // 从任务WDT摘除: perform 可长阻塞 (失败忽略)
  static char otaFwUrl[192];   // 静态缓冲: esp_http_client 异步使用URL指针
  snprintf(otaFwUrl, sizeof(otaFwUrl), OTA_FW_URL_HTTP "/%s/firmware.bin", otaNewVersion);
  Serial.printf("[ota] 开始下载: %s\n", otaFwUrl);
  esp_http_client_config_t cfg = {};
  cfg.url = otaFwUrl;
  cfg.cert_pem = otaRootCa;
  cfg.event_handler = otaHttpEvent;
  cfg.timeout_ms = 10000;
  cfg.buffer_size = 4096;
  esp_https_ota_config_t otaCfg = {};
  otaCfg.http_config = &cfg;
  esp_https_ota_handle_t h = NULL;
  esp_err_t err = esp_https_ota_begin(&otaCfg, &h);
  if (err != ESP_OK) {
    snprintf((char*)otaFailReason, sizeof(otaFailReason), "HTTP连接失败(0x%x)", (unsigned)err);
    otaFailReason[sizeof(otaFailReason) - 1] = 0;
    logWrite("[Error]", "OTA连接失败: %s", (const char*)otaFailReason);
    otaDlResult = false;
    otaDlFinished = true;
    vTaskDelete(nullptr);
    return;
  }
  while (true) {
    err = esp_https_ota_perform(h);   // 阻塞下载 (进度由事件回调更新)
    if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) break;
    esp_task_wdt_reset();
  }
  if (err == ESP_OK) {
    err = esp_https_ota_finish(h);   // 内部: 完整性校验 + 设启动分区
    if (err == ESP_OK) {
      Serial.printf("[ota] 下载完成: %uB, 速度 %uB/s\n", (unsigned)otaDoneBytes, (unsigned)otaSpeedBps);
      logWrite("[Info]", "OTA下载完成: %uB", (unsigned)otaDoneBytes);
      otaDlResult = true;
    } else {
      snprintf((char*)otaFailReason, sizeof(otaFailReason), "固件校验失败(0x%x)", (unsigned)err);
      otaFailReason[sizeof(otaFailReason) - 1] = 0;
      logWrite("[Error]", "OTA校验失败: %s", (const char*)otaFailReason);
      otaDlResult = false;
    }
  } else {
    // perform 中断 (连接断开 / 停滞检测断WiFi / 服务器错误)
    if (!otaFailReason[0]) {
      snprintf((char*)otaFailReason, sizeof(otaFailReason), "下载中断(0x%x)", (unsigned)err);
      otaFailReason[sizeof(otaFailReason) - 1] = 0;
    }
    logWrite("[Error]", "OTA下载中断: %s", (const char*)otaFailReason);
    esp_https_ota_abort(h);
    otaDlResult = false;
  }
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  otaDlFinished = true;
  otaDlTaskHandle = nullptr;
  vTaskDelete(nullptr);
}

// Core0: 进度刷新 + 30s停滞检测任务
// 内容: 网络下载/SD更新 → 进度页; 手机推送 → 接收中进度页, 等待中推送指引页
// 停滞: 网络下载模式 && 30s内 otaDoneBytes 未增长 → 断开WiFi强制下载任务退出 → 报错弹窗
static void otaUiTask(void* arg) {
  unsigned long lastUi = millis();
  uint32_t lastProg = 0;
  unsigned long lastProgMs = millis();
  while (!otaDlFinished) {
    vTaskDelay(500 / portTICK_PERIOD_MS);   // 500ms 粒度轮询
    if (otaDlFinished) break;
    // --- 30s 停滞检测 (仅网络下载模式; 下载任务自管完成标志) ---
    if (otaNetDownload) {
      if (otaDoneBytes != lastProg) {
        lastProg = otaDoneBytes;
        lastProgMs = millis();
      } else if (millis() - lastProgMs > 30000UL) {
        Serial.println("[ota] 30秒内进度未增长, 判定卡住, 断开WiFi中止下载");
        WiFi.disconnect(true);   // 强制下载任务 perform 出错退出
        unsigned long waitUntil = millis() + 15000UL;
        while (!otaDlFinished && millis() < waitUntil) vTaskDelay(100);
        strncpy((char*)otaFailReason, "下载停滞超过30秒", sizeof(otaFailReason) - 1);
        otaFailReason[sizeof(otaFailReason) - 1] = 0;
        logWrite("[Error]", "OTA下载停滞超过30秒");
        otaDlResult = false;
        otaDlFinished = true;
        break;
      }
    }
    // --- 进度局刷 (每3s) ---
    if (millis() - lastUi >= 3000) {
      lastUi = millis();
      if (otaTotalBytes > 0) {
        if (uiState == UI_OTA_PUSH && !otaPushReceiving) otaDrawPage(otaDrawPushContent, false);
        else otaDrawPage(otaDrawDownloadContent, false);
      }
    }
    esp_task_wdt_reset();
  }
  // --- 结束: 重置空闲计时, 记录成功标志, 画结果页或报错弹窗 ---
  lastInteraction = millis();
  otaResultOk = otaDlResult;
  if (otaDlResult) {
    // 成功: 记录重启检测标志 (重启后 setup 显示"更新成功")
    const esp_partition_t* running = esp_ota_get_running_partition();
    EEPROM.write(EEPROM_OTA_PENDING_ADDR, 0x5A);
    EEPROM.write(EEPROM_OTA_PREV_ADDR, running ? (uint8_t)running->subtype : 0);
    EEPROM.commit();
    uiState = UI_OTA_RESULT;
    otaDrawPage(otaDrawResultContent, true);
    delay(2000);
    ESP.restart();   // 成功: 保持 otaDownloading 直到重启, loop 继续挂起
  } else {
    uiState = UI_OTA_FAIL;
    otaFailSel = 0;
    otaDrawPage(otaDrawFailContent, true);
    otaDownloading = false;   // 失败: 交还 loop (报错弹窗按键操作)
  }
  esp_task_wdt_init(5, true);   // 恢复看门狗超时 (更新期间放宽到60s)
  otaUiTaskHandle = nullptr;
  vTaskDelete(nullptr);
}

// 启动联网下载 (Core1下载任务 + Core0刷屏/停滞检测; 完成后校验并重启)
static void otaStartDownload() {
  otaDownloading = true;
  otaNetDownload = true;
  uiState = UI_OTA_DOWNLOAD;
  otaDoneBytes = 0;
  otaTotalBytes = 0;
  otaSpeedBps = 0;
  otaDlFinished = false;
  otaDlResult = false;
  otaFailReason[0] = 0;
  esp_task_wdt_init(60, true);   // 放宽看门狗: 本函数内全刷/关书/连WiFi可能长阻塞
  otaDrawPage(otaDrawDownloadContent, true);   // 初屏全刷
  // 等待封面缓存同步完成 (Core0后台任务), 避免双核并发触碰SPIFFS/SD
  if (coverSyncRunning) {
    unsigned long waitUntil = millis() + 3000UL;
    while (coverSyncRunning && millis() < waitUntil) delay(10);
  }
  // 下载完即重启: 先释放阅读/图片/词库大块内存, 堆最大化 (进度已由 closeBook 落盘)
  if (bookOpen) { closeBook(); reorderLibrary(); }
  if (wordOpen) closeWordBook();
  picBuffersFree();
  // 重新连接 WiFi (开机检查后已断开)
  loadWiFiCredentials();
  if (!connectSavedWifi("OTA在线更新")) { otaFailResult("WiFi连接失败"); return; }
  WiFi.setSleep(false);                    // 关闭WiFi省电(Modem Sleep), 消除吞吐瓶颈
  WiFi.setTxPower(WIFI_POWER_19_5dBm);     // 发射功率拉满, 弱信号下吞吐更高
  // 先建 Core0 进度刷新/停滞检测任务
  if (xTaskCreatePinnedToCore(otaUiTask, "otaUi", 4096, nullptr, 1, &otaUiTaskHandle, 0) != pdPASS) {
    otaFailResult("进度任务创建失败");
    return;
  }
  // 再建 Core1 网络下载任务 (esp_https_ota 自管状态, 完成由 otaDlFinished 通知)
  if (xTaskCreatePinnedToCore(otaNetTask, "otaDl", 12288, nullptr, 1, &otaDlTaskHandle, 1) != pdPASS) {
    otaFailResult("下载任务创建失败");
    return;
  }
}

// ==================== OTA: SD卡本地固件更新 ====================
// 若SD卡根目录存在 /firmware.bin 且其SHA256与服务器最新固件一致,
// 则不联网下载, 直接读卡内固件写入OTA分区 (弱网/无网也能更新, 且速度远快于TLS下载)。
// 写入流程与网络下载一致: esp_ota_begin + 预擦除流水线 + esp_partition_write,
// 完成后 esp_ota_end 校验 + 设启动分区 + 由 otaUiTask 重启。
#define OTA_SD_FILE "/firmware.bin"

// SD卡OTA失败出口: 记录原因, 关闭SD电源, 通知 UI 任务画失败结果页
static void otaSdFail(const char* fmt, ...) {
  char msg[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  Serial.printf("[ota] SD更新失败: %s\n", msg);
  logWrite("[Error]", "OTA(SD)失败: %s", msg);
  strncpy((char*)otaFailReason, msg, sizeof(otaFailReason) - 1);
  otaFailReason[sizeof(otaFailReason) - 1] = 0;
  if (otaHandle) { esp_ota_abort(otaHandle); otaHandle = 0; }
  if (sdPowerEnabled) sdPowerOff("SD更新失败");   // 失败后不再需要SD, 省电
  otaDlResult = false;
  otaDlFinished = true;
}

// 校验SD卡固件SHA256与远程是否一致 (SD需已上电); 返回 true=匹配可直接本地更新
static bool otaSdFirmwareMatches() {
  if (!sdPowerEnabled) return false;
  if (!SD_MMC.exists(OTA_SD_FILE)) {
    Serial.println("[ota] SD卡无 firmware.bin");
    return false;
  }
  char localSha[65];
  if (!sha256FileHex(OTA_SD_FILE, localSha)) return false;
  bool ok = (otaRemoteSha[0] != 0) && (strcasecmp(localSha, otaRemoteSha) == 0);
  Serial.printf("[ota] SD固件SHA256: %s (%s)\n", localSha, ok ? "匹配远程" : "不匹配");
  return ok;
}

// 从SD卡读取固件并写入OTA分区 (同步执行, 由 otaUiTask 刷进度; 完成后重启)
// 调用前提: SD已上电, /firmware.bin 已通过SHA256校验
static void otaSdUpdate() {
  otaDownloading = true;
  otaNetDownload = false;   // SD卡更新: 不启用HttpsOTA/停滞检测
  uiState = UI_OTA_DOWNLOAD;
  otaDoneBytes = 0;
  otaTotalBytes = 0;
  otaSpeedBps = 0;
  otaDlFinished = false;
  otaDlResult = false;
  otaFailReason[0] = 0;
  esp_task_wdt_init(60, true);   // 放宽看门狗: 本函数内全刷/擦写可能长阻塞
  otaDrawPage(otaDrawDownloadContent, true);   // 初屏全刷
  if (bookOpen) { closeBook(); reorderLibrary(); }
  if (wordOpen) closeWordBook();
  picBuffersFree();
  // 创建 Core0 进度刷新任务
  if (xTaskCreatePinnedToCore(otaUiTask, "otaUi", 4096, nullptr, 1, &otaUiTaskHandle, 0) != pdPASS) {
    otaFailResult("进度任务创建失败");
    return;
  }
  // --- 读取SD固件并写入OTA分区 (预擦除流水线, 与网络下载同款) ---
  File sf = SD_MMC.open(OTA_SD_FILE, FILE_READ);
  if (!sf) { otaSdFail("SD卡未找到firmware.bin"); return; }
  uint32_t total = sf.size();
  const esp_partition_t* otaPart = esp_ota_get_next_update_partition(NULL);
  if (!otaPart || total == 0) { sf.close(); otaSdFail("无可用OTA分区"); return; }
  if (total > otaPart->size) { sf.close(); otaSdFail("固件%uB超过分区%uB", (unsigned)total, (unsigned)otaPart->size); return; }
  otaTotalBytes = total;
  esp_err_t e = esp_ota_begin(otaPart, otaTotalBytes, &otaHandle);
  if (e != ESP_OK) { sf.close(); otaSdFail("OTA begin失败(0x%x)", (unsigned)e); return; }
  uint8_t* buf = (uint8_t*)malloc(16384);
  if (!buf) { sf.close(); otaSdFail("内存不足(读取缓冲)"); return; }
  const uint32_t sector = 4096, eraseUnit = 8192;
  uint32_t erasedUpTo = 0;
  unsigned long lastSpeed = millis();
  uint32_t lastBytes = 0;
  unsigned long lastLog = millis();
  while (otaDoneBytes < otaTotalBytes) {
    // 流水线预擦
    if (erasedUpTo < otaTotalBytes && erasedUpTo - otaDoneBytes < 16384) {
      uint32_t rem = otaTotalBytes - erasedUpTo;
      uint32_t es = (rem >= eraseUnit) ? eraseUnit : ((rem + sector - 1) & ~(sector - 1));
      if (erasedUpTo + es > otaPart->size) es = ((otaPart->size - erasedUpTo) & ~(sector - 1));
      if (es == 0) { erasedUpTo = otaTotalBytes; continue; }
      e = esp_partition_erase_range(otaPart, erasedUpTo, es);
      if (e != ESP_OK) { free(buf); sf.close(); otaSdFail("扇区擦除失败(0x%x @%u)", (unsigned)e, (unsigned)erasedUpTo); return; }
      erasedUpTo += es;
      continue;
    }
    int cap = 16384;
    if ((uint32_t)cap > erasedUpTo - otaDoneBytes) cap = (int)(erasedUpTo - otaDoneBytes);
    int n = sf.read(buf, (size_t)cap);
    if (n > 0) {
      e = esp_partition_write(otaPart, otaDoneBytes, buf, (size_t)n);
      if (e != ESP_OK) { free(buf); sf.close(); otaSdFail("分区写入失败(0x%x @%u)", (unsigned)e, (unsigned)otaDoneBytes); return; }
      otaDoneBytes += (uint32_t)n;
      unsigned long now = millis();
      if (now - lastSpeed >= 1000) {
        otaSpeedBps = (uint32_t)((uint64_t)(otaDoneBytes - lastBytes) * 1000 / (now - lastSpeed));
        lastBytes = otaDoneBytes;
        lastSpeed = now;
      }
      if (now - lastLog >= 2000) {
        lastLog = now;
        Serial.printf("[ota] SD %u/%u (%u%%) %uB/s\n", (unsigned)otaDoneBytes,
                      (unsigned)otaTotalBytes,
                      (unsigned)((uint64_t)otaDoneBytes * 100 / otaTotalBytes),
                      (unsigned)otaSpeedBps);
      }
      esp_task_wdt_reset();
    } else {
      // 文件比声明大小短 (损坏/被截断)
      free(buf); sf.close();
      otaSdFail("SD固件读取失败(%u/%u)", (unsigned)otaDoneBytes, (unsigned)otaTotalBytes);
      return;
    }
  }
  free(buf);
  sf.close();
  e = esp_ota_end(otaHandle);
  otaHandle = 0;
  if (e != ESP_OK) { otaSdFail("固件校验失败(0x%x)", (unsigned)e); return; }
  e = esp_ota_set_boot_partition(otaPart);
  if (e != ESP_OK) { otaSdFail("设置启动分区失败(0x%x)", (unsigned)e); return; }
  const esp_partition_t* running = esp_ota_get_running_partition();
  EEPROM.write(EEPROM_OTA_PENDING_ADDR, 0x5A);
  EEPROM.write(EEPROM_OTA_PREV_ADDR, running ? (uint8_t)running->subtype : 0);
  EEPROM.commit();
  Serial.printf("[ota] SD卡固件更新完成: %uB, %uB/s\n", (unsigned)otaDoneBytes, (unsigned)otaSpeedBps);
  logWrite("[Info]", "OTA(SD)完成: %uB", (unsigned)otaDoneBytes);
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  otaDlResult = true;
  otaDlFinished = true;   // otaUiTask 画结果页并重启
}

// ==================== OTA: 手机局域网推送 ====================
// 网页 (electron.liware.top/software) 下载固件后经局域网 POST 到本机:
//   POST http://<本机IP>/ota   (body=固件二进制流)
// WebServer 每块1KB回调积累到16KB缓冲后批量写入OTA分区 (与下载同款预擦除流水线);
// 全部收完后 esp_ota_end 校验 + 设启动分区 + 重启。
// CORS: 网页与设备不同源, 需响应 Access-Control-Allow-Origin 及 OPTIONS 预检。

// 推送接收完成(含失败)统一出口: 校验+设启动分区, 由 otaUiTask 画结果页
static void otaPushFinish(bool ok, const char* reason) {
  char failMsg[96];
  if (otaHandle) {
    if (ok) {
      esp_err_t e = esp_ota_end(otaHandle);
      otaHandle = 0;
      if (e != ESP_OK) {
        snprintf(failMsg, sizeof(failMsg), "固件校验失败(0x%x)", (unsigned)e);
        reason = failMsg;
        ok = false;
      } else {
        e = esp_ota_set_boot_partition(otaPushPart);
        if (e != ESP_OK) {
          snprintf(failMsg, sizeof(failMsg), "设置启动分区失败(0x%x)", (unsigned)e);
          reason = failMsg;
          ok = false;
        }
      }
    } else {
      esp_ota_abort(otaHandle);
      otaHandle = 0;
    }
  }
  if (ok) {
    const esp_partition_t* running = esp_ota_get_running_partition();
    EEPROM.write(EEPROM_OTA_PENDING_ADDR, 0x5A);
    EEPROM.write(EEPROM_OTA_PREV_ADDR, running ? (uint8_t)running->subtype : 0);
    EEPROM.commit();
    Serial.printf("[ota] 推送固件更新完成: %uB\n", (unsigned)otaDoneBytes);
    logWrite("[Info]", "OTA(推送)完成: %uB", (unsigned)otaDoneBytes);
    otaDlResult = true;
  } else {
    if (reason && reason[0]) {
      strncpy((char*)otaFailReason, reason, sizeof(otaFailReason) - 1);
      otaFailReason[sizeof(otaFailReason) - 1] = 0;
    }
    Serial.printf("[ota] 推送更新失败: %s\n", (const char*)otaFailReason);
    logWrite("[Error]", "OTA(推送)失败: %s", (const char*)otaFailReason);
    otaDlResult = false;
  }
  otaDlFinished = true;
}

// 把积累的缓冲写入OTA分区 (预擦到写入位置之后; 返回错误码, ESP_OK=成功)
static esp_err_t otaPushFlush() {
  if (otaPushBufLen == 0) return ESP_OK;
  const uint32_t sector = 4096;
  uint32_t need = otaDoneBytes + otaPushBufLen;
  while (otaPushErased < need) {
    uint32_t rem = need - otaPushErased;
    uint32_t es = (rem >= 8192) ? 8192 : ((rem + sector - 1) & ~(sector - 1));
    if (otaPushErased + es > otaPushPart->size) es = ((otaPushPart->size - otaPushErased) & ~(sector - 1));
    if (es == 0) break;
    esp_err_t e = esp_partition_erase_range(otaPushPart, otaPushErased, es);
    if (e != ESP_OK) return e;
    otaPushErased += es;
  }
  esp_err_t e = esp_partition_write(otaPushPart, otaDoneBytes, otaPushBuf, otaPushBufLen);
  otaPushBufLen = 0;
  return e;
}

// WebServer 上传回调 (loop上下文, 每块~1KB): 积累→满16KB→擦写
static void otaPushUpload() {
  static unsigned long pushLastSpeed = 0;
  static uint32_t pushLastBytes = 0;
  HTTPUpload& u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    Serial.printf("[ota] 收到推送开始: %s (%uB)\n", u.filename.c_str(), (unsigned)u.totalSize);
    otaDoneBytes = 0;
    // 真实固件大小: 优先取网页端自定义头 (multipart的Content-Length含边界开销, 不可用)
    String h = server.header("X-Firmware-Size");
    otaTotalBytes = h.length() ? (uint32_t)h.toInt() : 0;
    otaPushBufLen = 0;
    otaPushErased = 0;
    pushLastSpeed = 0;
    pushLastBytes = 0;
    otaPushPart = esp_ota_get_next_update_partition(NULL);
    if (!otaPushPart) { snprintf((char*)otaFailReason, sizeof(otaFailReason), "无可用OTA分区"); otaFailReason[sizeof(otaFailReason)-1] = 0; return; }
    if (otaTotalBytes == 0 || otaTotalBytes > otaPushPart->size) {
      snprintf((char*)otaFailReason, sizeof(otaFailReason), "固件大小无效(%u)", (unsigned)otaTotalBytes);
      otaFailReason[sizeof(otaFailReason)-1] = 0;
      return;
    }
    esp_err_t e = esp_ota_begin(otaPushPart, otaTotalBytes, &otaHandle);
    if (e != ESP_OK) {
      snprintf((char*)otaFailReason, sizeof(otaFailReason), "OTA begin失败(0x%x)", (unsigned)e);
      otaFailReason[sizeof(otaFailReason)-1] = 0;
      return;
    }
    otaPushReceiving = true;
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (!otaHandle || otaFailReason[0]) { otaDoneBytes += u.currentSize; return; }   // 异常/已失败: 丢弃数据
    uint32_t off = 0;
    while (off < u.currentSize) {
      uint32_t take = u.currentSize - off;
      if (take > 16384 - otaPushBufLen) take = 16384 - otaPushBufLen;
      memcpy(otaPushBuf + otaPushBufLen, u.buf + off, take);
      otaPushBufLen += take;
      off += take;
      if (otaPushBufLen == 16384) {
        esp_err_t e = otaPushFlush();
        if (e != ESP_OK) {
          snprintf((char*)otaFailReason, sizeof(otaFailReason), "分区写入失败(0x%x @%u)", (unsigned)e, (unsigned)otaDoneBytes);
          otaFailReason[sizeof(otaFailReason)-1] = 0;
          return;
        }
      }
    }
    otaDoneBytes += u.currentSize;
    unsigned long now = millis();
    if (pushLastSpeed == 0) { pushLastSpeed = now; pushLastBytes = otaDoneBytes; }
    if (now - pushLastSpeed >= 1000) {
      otaSpeedBps = (uint32_t)((uint64_t)(otaDoneBytes - pushLastBytes) * 1000 / (now - pushLastSpeed));
      pushLastBytes = otaDoneBytes;
      pushLastSpeed = now;
    }
    esp_task_wdt_reset();
  } else if (u.status == UPLOAD_FILE_END) {
    // 剩余缓冲写入
    if (otaHandle && !otaFailReason[0] && otaPushBufLen > 0) {
      esp_err_t e = otaPushFlush();
      if (e != ESP_OK) {
        snprintf((char*)otaFailReason, sizeof(otaFailReason), "分区写入失败(0x%x @%u)", (unsigned)e, (unsigned)otaDoneBytes);
        otaFailReason[sizeof(otaFailReason)-1] = 0;
      }
    }
    otaPushReceiving = false;
    Serial.printf("[ota] 推送接收完成: %u/%u\n", (unsigned)otaDoneBytes, (unsigned)otaTotalBytes);
  }
}

// POST /ota 完成回调: 校验+设启动分区, 回复手机 (先校验后回复, 结果与设备一致)
static void otaPushDone() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  // multipart上传无精确Content-Length: 以"收到END且写入过数据"为成功依据
  bool ok = (otaHandle != 0) && (otaFailReason[0] == 0) && (otaDoneBytes > 0);
  if (ok) {
    server.send(200, "text/plain", "OTA OK");
    otaPushFinish(true, nullptr);
  } else {
    server.send(500, "text/plain", "OTA FAIL");
    otaPushFinish(false, (const char*)otaFailReason);
  }
}

// OPTIONS 预检 (浏览器跨源POST前会先发)
static void otaPushOptions() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type, X-Firmware-Size");
  server.sendHeader("Access-Control-Max-Age", "86400");
  server.send(200, "text/plain", "");
}

// 启动手机推送模式: 释放内存→连WiFi→注册上传接口→显示等待页(本机IP)
static void otaStartPush() {
  otaDownloading = true;
  otaNetDownload = false;   // 手机推送: 不启用HttpsOTA/停滞检测
  uiState = UI_OTA_PUSH;
  otaDoneBytes = 0;
  otaTotalBytes = 0;
  otaSpeedBps = 0;
  otaDlFinished = false;
  otaDlResult = false;
  otaFailReason[0] = 0;
  otaPushReceiving = false;
  esp_task_wdt_init(60, true);   // 放宽看门狗: 连接/接收可能长阻塞
  // 释放大块内存, 为上传缓冲/TLS腾堆 (进度已由 closeBook 落盘)
  if (bookOpen) { closeBook(); reorderLibrary(); }
  if (wordOpen) closeWordBook();
  picBuffersFree();
  otaPushBuf = (uint8_t*)malloc(16384);
  if (!otaPushBuf) { otaFailResult("内存不足(推送缓冲)"); return; }
  // 重新连接 WiFi (开机检查后已断开)
  loadWiFiCredentials();
  if (!connectSavedWifi("OTA手机推送")) { free(otaPushBuf); otaPushBuf = nullptr; otaFailResult("WiFi连接失败"); return; }
  WiFi.setSleep(false);                    // 关闭WiFi省电
  WiFi.setTxPower(WIFI_POWER_19_5dBm);     // 发射功率拉满
  // 注册上传接口 (覆盖配网模式的同名路由, 无冲突)
  server.on("/ota", HTTP_POST, otaPushDone, otaPushUpload);
  server.on("/ota", HTTP_OPTIONS, otaPushOptions);
  server.begin();
  // 创建 Core0 进度/等待页刷新任务
  if (xTaskCreatePinnedToCore(otaUiTask, "otaUi", 4096, nullptr, 1, &otaUiTaskHandle, 0) != pdPASS) {
    server.stop();
    free(otaPushBuf); otaPushBuf = nullptr;
    otaFailResult("进度任务创建失败");
    return;
  }
  otaDrawPage(otaDrawPushContent, true);   // 等待页 (显示本机IP)
  Serial.printf("[ota] 等待手机推送: http://%s/ota\n", WiFi.localIP().toString().c_str());
}

// ==================== 本机身份: 序列号(PID) / UID 持久化 ====================
// 常量 DEVICE_PID / DEVICE_UID 由出厂烧录显式指定 (UID 同型号相同);
// 开机时若 EEPROM 无记录则写入常量并置标志位, 已有记录则读取原值不覆盖。
void ensureDeviceIdentity() {
  // ---- 序列号 PID ----
  if (EEPROM.read(EEPROM_PID_FLAG_ADDR) == 0x5A) {
    for (int i = 0; i < 16; i++) devicePid[i] = (char)EEPROM.read(EEPROM_PID_ADDR + i);
    devicePid[16] = '\0';
  } else {
    strncpy(devicePid, DEVICE_PID, sizeof(devicePid) - 1);
    devicePid[sizeof(devicePid) - 1] = '\0';
    for (int i = 0; i < 16; i++) EEPROM.write(EEPROM_PID_ADDR + i, devicePid[i]);
    EEPROM.write(EEPROM_PID_FLAG_ADDR, 0x5A);
    EEPROM.commit();
    Serial.printf("序列号已写入EEPROM: %s\n", devicePid);
  }
  // ---- UID ----
  if (EEPROM.read(EEPROM_UID_FLAG_ADDR) == 0x5A) {
    for (int i = 0; i < 5; i++) deviceUid[i] = (char)EEPROM.read(EEPROM_UID_ADDR + i);
    deviceUid[5] = '\0';
  } else {
    strncpy(deviceUid, DEVICE_UID, sizeof(deviceUid) - 1);
    deviceUid[sizeof(deviceUid) - 1] = '\0';
    for (int i = 0; i < 5; i++) EEPROM.write(EEPROM_UID_ADDR + i, deviceUid[i]);
    EEPROM.write(EEPROM_UID_FLAG_ADDR, 0x5A);
    EEPROM.commit();
    Serial.printf("UID已写入EEPROM: %s\n", deviceUid);
  }
}

// ==================== SD 卡目录确保 (新卡开机后创建全部可能用到的路径) ====================
void ensureSdDirs() {
  if (!sdPowerEnabled) return;
  const char* dirs[] = {
    NOVEL_DIR, PIC_DIR, WORD_LIB_DIR, WORD_DIR, INDEX_DIR,
    "/Novels/PagesFiles",
    LOG_DIR, LOG_ERROR_DIR,
    "/SystemFile/SDFile", "/SystemFile/SDFile/PagesFiles",
  };
  for (unsigned k = 0; k < sizeof(dirs) / sizeof(dirs[0]); k++) {
    if (!SD_MMC.exists(dirs[k])) {
      if (SD_MMC.mkdir(dirs[k])) Serial.printf("已创建目录: %s\n", dirs[k]);
      else Serial.printf("创建目录失败: %s\n", dirs[k]);
    }
  }
}

// ==================== 导入文件 (局域网网页推送) ====================
// 网页 http://<IP>/tools/sync: 选择文件(可多选) → 点"同步到设备" → XHR 逐个上传
// 设备端按扩展名归类: txt/md/csv → /Novels, 图片 → /picture, liwarewords → /Words
// 接收时 Core0 任务刷进度条 (与 OTA 推送同模式); 长按MID退出服务

static void importDrawWelcome();
static void importDrawProgress();
static void importDrawPage(void (*content)(), bool full) {
  if (!epdPowered) epdPowerOn();
  if (full) display.setFullWindow();
  else display.setPartialWindow(0, 0, SCREEN_W, SCREEN_H);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    content();
  } while (display.nextPage());
  display.setFullWindow();
}

static void importDrawWelcome() {
  centerText("已成功开启服务", u8g2_font_wqy14_t_gb2312, 13);
  centerText("请连接到和设备同一Wi-Fi下", u8g2_font_wqy12_t_gb2312, 31);
  centerText("打开 electron.liware.top/tools/sync", u8g2_font_wqy12_t_gb2312, 45);
  char line[64];
  snprintf(line, sizeof(line), "输入本机IP: %s", WiFi.localIP().toString().c_str());
  centerText(line, u8g2_font_wqy12_t_gb2312, 59);
  centerText("上传文件后点击同步按钮", u8g2_font_wqy12_t_gb2312, 73);
  centerText("即可推送到设备", u8g2_font_wqy12_t_gb2312, 87);
  if (importLastMsg[0]) centerText(importLastMsg, u8g2_font_wqy12_t_gb2312, 101);
  centerText("长按MID退出", u8g2_font_wqy12_t_gb2312, 115);
}

static void importDrawProgress() {
  centerText("正在接收文件", u8g2_font_wqy14_t_gb2312, 16);
  int barX = 20, barY = 34, barW = SCREEN_W - 40, barH = 12;
  display.drawRect(barX, barY, barW, barH, GxEPD_BLACK);
  int pct = 0;
  if (importTotalBytes > 0) pct = (int)((uint64_t)importDoneBytes * 100 / importTotalBytes);
  if (pct > 100) pct = 100;
  int fillW = (barW - 2) * pct / 100;
  if (fillW > 0) display.fillRect(barX + 1, barY + 1, fillW, barH - 2, GxEPD_BLACK);
  char line[64];
  char ds[16], ts[16];
  formatFileSize(importDoneBytes, ds, sizeof(ds));
  formatFileSize(importTotalBytes, ts, sizeof(ts));
  if (importTotalBytes > 0) snprintf(line, sizeof(line), "%s / %s  (%d%%)", ds, ts, pct);
  else snprintf(line, sizeof(line), "已接收 %s", ds);
  centerText(line, u8g2_font_wqy12_t_gb2312, barY + barH + 16);
  String fn = truncateName(String(importFileName), 280, u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  u8g2Fonts.setCursor(8, barY + barH + 34);
  u8g2Fonts.print(fn);
  centerText("接收期间请勿断电", u8g2_font_wqy12_t_gb2312, barY + barH + 54);
}

// 网页: 文件同步工具 (txt/图片/词库)
static void importHandlePage() {
  String html = R"rawliteral(<!DOCTYPE html>
<html lang="zh">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Liware Electron 文件同步</title>
<style>
body{font-family:sans-serif;max-width:640px;margin:0 auto;padding:16px;background:#f7f8fa}
h1{font-size:20px;margin:8px 0}
p{font-size:13px;color:#555;margin:6px 0}
input[type=file]{width:100%;padding:10px;border:1px solid #ccc;border-radius:8px;background:#fff;box-sizing:border-box}
button{width:100%;padding:13px;margin-top:14px;font-size:16px;background:#2f6fed;color:#fff;border:none;border-radius:8px}
button:disabled{background:#999}
#bar{height:10px;background:#e3e6ea;border-radius:5px;margin-top:14px;overflow:hidden}
#bar>div{height:100%;width:0;background:#2f6fed;transition:width .2s}
#info{margin-top:10px;font-size:14px;color:#333;white-space:pre-wrap;line-height:1.6}
.ok{color:#17a24a}.err{color:#d33}
</style>
</head>
<body>
<h1>Liware Electron 文件同步</h1>
<p>支持: .txt .md .csv (小说) / .png .jpg .jpeg .bmp (图片) / .liwarewords (词库)</p>
<input type="file" id="f" multiple accept=".txt,.md,.csv,.png,.jpg,.jpeg,.bmp,.liwarewords">
<button id="b" onclick="sync()">同步到设备</button>
<div id="bar"><div id="fill"></div></div>
<div id="info"></div>
<script>
function sync(){
  var f=document.getElementById('f');
  if(!f.files.length){alert('请先选择文件');return;}
  var btn=document.getElementById('b');btn.disabled=true;
  var files=Array.from(f.files);var i=0;
  var fill=document.getElementById('fill');
  var info=document.getElementById('info');
  info.textContent='';
  function esc(s){var d=document.createElement('div');d.textContent=s;return d.innerHTML;}
  function next(){
    if(i>=files.length){
      info.innerHTML+='<div class="ok">全部完成 ('+files.length+' 个文件)</div>';
      btn.disabled=false;fill.style.width='0';return;
    }
    var file=files[i++];
    info.innerHTML+='<div>上传 ('+i+'/'+files.length+'): '+esc(file.name)+'</div>';
    var xhr=new XMLHttpRequest();
    xhr.open('POST','/upload?name='+encodeURIComponent(file.name),true);
    xhr.upload.onprogress=function(e){
      if(e.lengthComputable){fill.style.width=(e.loaded/e.total*100)+'%';}
    };
    xhr.onload=function(){
      if(xhr.status==200){info.innerHTML+='<div class="ok">&#10003; '+esc(file.name)+'</div>';}
      else{info.innerHTML+='<div class="err">&#10007; '+esc(file.name)+' ('+esc(xhr.responseText||('HTTP '+xhr.status))+')</div>';}
      fill.style.width='0';
      next();
    };
    xhr.onerror=function(){info.innerHTML+='<div class="err">&#10007; '+esc(file.name)+' (网络错误)</div>';next();};
    xhr.send(file);
  }
  next();
}
</script>
</body>
</html>)rawliteral";
  server.send(200, "text/html; charset=utf-8", html);
}

static void importCorsOptions() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.sendHeader("Access-Control-Max-Age", "86400");
  server.send(200, "text/plain", "");
}

// 中止当前接收 (上传回调内不可 send, 仅记录状态)
static void importAbort(const char* why) {
  if (importFile) { importFile.close(); importFile = File(); }
  importReceiving = false;
  importFileOk = false;
  snprintf(importLastMsg, sizeof(importLastMsg), "接收失败: %s", why ? why : "未知错误");
  logWrite("[Warning]", "导入文件失败: %s", importLastMsg);
}

// 上传回调 (分块写入 SD; 扩展名决定目标目录)
static void importUploadHandler() {
  HTTPUpload& u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    // 文件名 (去路径) 与扩展名
    String name = String(server.arg("name").length() > 0 ? server.arg("name") : u.filename);
    int slash = name.lastIndexOf('/');
    if (slash >= 0) name = name.substring(slash + 1);
    int bs = name.lastIndexOf('\\');
    if (bs >= 0) name = name.substring(bs + 1);
    name.trim();
    if (name.length() == 0 || name.length() >= FILENAME_MAX_LEN) { importAbort("文件名无效"); return; }
    String ext = getExtension(name);
    const char* dir = nullptr;
    if (ext == "txt" || ext == "md" || ext == "csv") dir = NOVEL_DIR;
    else if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "bmp") dir = PIC_DIR;
    else if (ext == "liwarewords") dir = WORD_LIB_DIR;
    else {
      String why = "不支持的格式: " + ext;
      importAbort(why.c_str());
      return;
    }
    // SD 上电
    if (!sdPowerEnabled) sdPowerOn("导入文件写入SD");
    if (!sdPowerEnabled) { importAbort("SD不可用"); return; }
    if (!SD_MMC.exists(dir)) SD_MMC.mkdir(dir);
    strncpy(importFileName, name.c_str(), FILENAME_MAX_LEN - 1);
    importFileName[FILENAME_MAX_LEN - 1] = '\0';
    importFile = SD_MMC.open(String(dir) + "/" + name, FILE_WRITE);
    if (!importFile) { importAbort("创建文件失败"); return; }
    importDoneBytes = 0;
    importTotalBytes = u.totalSize;
    importReceiving = true;
    importFileOk = false;
    logWrite("[Info]", "导入文件开始: %s (%uB)", importFileName, (unsigned)importTotalBytes);
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (importFile && u.currentSize > 0) {
      importFile.write(u.buf, u.currentSize);
      importDoneBytes += u.currentSize;
    }
  } else if (u.status == UPLOAD_FILE_END) {
    bool wasReceiving = importReceiving;
    if (importFile) { importFile.close(); importFile = File(); }
    importReceiving = false;
    if (wasReceiving) {   // START 被 abort 时保持失败状态
      importFileOk = true;
      importFileCount++;
      snprintf(importLastMsg, sizeof(importLastMsg), "已导入 %u 个文件", importFileCount);
      logWrite("[Info]", "导入文件完成: %s (%uB)", importFileName, (unsigned)importDoneBytes);
      if (sdPowerEnabled) sdPowerOff("导入文件完成");
    }
  } else if (u.status == UPLOAD_FILE_ABORTED) {
    importAbort("传输中断");
  }
}

static void importUploadDone() {
  if (importFileOk) server.send(200, "text/plain", "OK");
  else server.send(500, "text/plain", importLastMsg);
}

// Core0 进度刷新任务 (等待页/进度条局刷, 每3s; 与 OTA 推送任务同模式)
static void importUiTask(void*) {
  unsigned long lastUi = 0;
  while (true) {
    if (uiState == UI_IMPORT && millis() - lastUi >= 3000) {
      lastUi = millis();
      if (importReceiving) importDrawPage(importDrawProgress, false);
      else if (importActive) importDrawPage(importDrawWelcome, false);
    }
    esp_task_wdt_reset();
    vTaskDelay(300 / portTICK_PERIOD_MS);
  }
}

// 进入导入模式失败: 提示并退回设置页
static void importFailExit(const char* msg) {
  esp_task_wdt_init(5, true);
  Serial.printf("[import] 启动失败: %s\n", msg);
  logWrite("[Warning]", "导入服务启动失败: %s", msg);
  uiState = UI_SETTINGS;
  showStatus(msg);
  refreshScreen(true);
}

// 启动导入服务: 释放内存 → 连WiFi → 注册路由 → 等待页
static void importStart() {
  importActive = false;
  importReceiving = false;
  importFileOk = false;
  importFileCount = 0;
  importLastMsg[0] = '\0';
  uiState = UI_IMPORT;
  esp_task_wdt_init(60, true);   // 放宽看门狗: 连接/接收可能长阻塞
  if (bookOpen) { closeBook(); reorderLibrary(); }
  if (wordOpen) closeWordBook();
  picBuffersFree();
  loadWiFiCredentials();
  if (wifiCredCount == 0 || !connectSavedWifi("导入文件服务", 3)) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    importFailExit("WiFi连接失败, 请先配网");
    return;
  }
  WiFi.setSleep(false);
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  server.on("/tools/sync", HTTP_GET, importHandlePage);
  server.on("/tools/sync", HTTP_OPTIONS, importCorsOptions);
  server.on("/upload", HTTP_POST, importUploadDone, importUploadHandler);
  server.on("/upload", HTTP_OPTIONS, importCorsOptions);
  server.begin();
  importActive = true;
  lastInteraction = millis();
  lastBatteryDraw = millis();
  // Core0 进度/等待页刷新任务
  if (xTaskCreatePinnedToCore(importUiTask, "importUi", 4096, nullptr, 1, &importUiTaskHandle, 0) != pdPASS) {
    importUiTaskHandle = nullptr;
    server.stop();
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    esp_task_wdt_init(5, true);
    importFailExit("进度任务创建失败");
    return;
  }
  importDrawPage(importDrawWelcome, true);
  Serial.printf("[import] 导入服务已开启: http://%s/tools/sync\n", WiFi.localIP().toString().c_str());
}

// 退出导入服务 (长按MID): 停服务/断WiFi/重扫书库词库
static void importStop() {
  importActive = false;
  importReceiving = false;
  if (importFile) { importFile.close(); importFile = File(); }
  if (importUiTaskHandle) { vTaskDelete(importUiTaskHandle); importUiTaskHandle = nullptr; }
  server.stop();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  esp_task_wdt_init(5, true);
  if (importFileCount > 0 && sdPowerEnabled) {
    scanBooks();
    scanPictures();
    scanWordBooks();
  }
  if (sdPowerEnabled) sdPowerOff("导入服务退出");
  importFileCount = 0;
  Serial.println("[import] 导入服务已关闭");
}

// ==================== 关于本机 ====================
static void drawAboutPage() {
  centerText("关于本机", u8g2_font_wqy14_t_gb2312, 14);
  char line[64];
  int y = 34;
  snprintf(line, sizeof(line), "序列号: %s", devicePid[0] ? devicePid : "未生成");
  centerText(line, u8g2_font_wqy12_t_gb2312, y); y += 14;
  snprintf(line, sizeof(line), "系统版本: %s", SystemVersion);
  centerText(line, u8g2_font_wqy12_t_gb2312, y); y += 14;
  if (aboutSdTotal > 0) {
    char t[16], u[16];
    formatFileSize(aboutSdTotal, t, sizeof(t));
    formatFileSize(aboutSdUsed, u, sizeof(u));
    snprintf(line, sizeof(line), "SD卡: %s / %s", u, t);
  } else {
    snprintf(line, sizeof(line), "SD卡: 不可用");
  }
  centerText(line, u8g2_font_wqy12_t_gb2312, y); y += 14;
  snprintf(line, sizeof(line), "MAC: %s", WiFi.macAddress().c_str());
  centerText(line, u8g2_font_wqy12_t_gb2312, y); y += 14;
  snprintf(line, sizeof(line), "UID: %s", deviceUid[0] ? deviceUid : "未生成");
  centerText(line, u8g2_font_wqy12_t_gb2312, y); y += 14;
  centerText("按MID返回", u8g2_font_wqy12_t_gb2312, 118);
}

// 写入RTC (参考时钟固件: 关写保护→清halt→延时→写入→延时→开写保护→回读验证)
// 验证跳过秒数比较, 避免写入/回读间的秒跳变误判
bool writeRTCFromTM(struct tm tm) {
  Time::Day dayOfWeek = Time::kSunday;
  switch (tm.tm_wday) {
    case 0: dayOfWeek = Time::kSunday; break;
    case 1: dayOfWeek = Time::kMonday; break;
    case 2: dayOfWeek = Time::kTuesday; break;
    case 3: dayOfWeek = Time::kWednesday; break;
    case 4: dayOfWeek = Time::kThursday; break;
    case 5: dayOfWeek = Time::kFriday; break;
    case 6: dayOfWeek = Time::kSaturday; break;
  }
  Time newTime(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
               tm.tm_hour, tm.tm_min, tm.tm_sec, dayOfWeek);
  rtc.writeProtect(false);
  rtc.halt(false);
  delay(10);
  rtc.time(newTime);
  delay(10);
  rtc.writeProtect(true);

  Time t = rtc.time();
  return (t.yr == newTime.yr && t.mon == newTime.mon && t.date == newTime.date &&
          t.hr == newTime.hr && t.min == newTime.min);
}

bool syncTimeFromNTP() {
  if (WiFi.status() != WL_CONNECTED) return false;
  Serial.println("正在同步NTP时间...");
  logWrite("[Info]", "NTP时间同步开始");
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer, "time.nist.gov");
  struct tm timeinfo;
  int retry = 0;
  bool gotTime = false;
  unsigned long syncStart = millis();
  while (!gotTime && retry < 20) {
    delay(500);
    retry++;
    if (millis() - syncStart > 30000) break;
    gotTime = getLocalTime(&timeinfo);
  }
  if (!gotTime) {
    Serial.println("NTP同步失败");
    logWrite("[Warning]", "NTP同步失败");
    return false;
  }
  bool ok = writeRTCFromTM(timeinfo);
  Serial.println(ok ? "NTP同步成功, 已写入RTC" : "RTC写入失败");
  logWrite(ok ? "[Info]" : "[Error]", ok ? "NTP同步成功, 已写入RTC" : "RTC写入失败");
  return ok;
}

void handleRoot() {
  String html = R"rawliteral(
<!DOCTYPE html><html><head><meta charset="UTF-8"><meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Liware Neutron Gen1 配置</title><style>
body{background:#121212;color:#e0e0e0;font-family:Segoe UI,sans-serif;margin:0;padding:20px}
.container{max-width:500px;margin:0 auto;background:#1e1e1e;padding:25px;border-radius:12px}
h2{color:#bb86fc;text-align:center}
label{display:block;margin-bottom:8px;color:#b0b0b0}
select,input[type="text"],input[type="password"]{width:100%;padding:12px;margin-bottom:20px;border:1px solid #333;border-radius:6px;background:#2c2c2c;color:#fff;font-size:16px;box-sizing:border-box}
button{background:#bb86fc;color:#121212;border:none;padding:12px 20px;border-radius:6px;font-size:16px;font-weight:bold;cursor:pointer;width:100%}
.status{margin-top:20px;padding:12px;border-radius:6px;background:#2a2a2a;border-left:4px solid #bb86fc}
</style></head><body><div class="container">
<h2>⚡ Liware Neutron Gen1</h2>
<form id="cf"><label>选择WiFi网络</label>
<select id="ss" onchange="onSel()"><option value="">-- 选择WiFi网络 --</option>
<option value="__CUSTOM__">📝 自定WiFi</option></select>
<div id="me" style="display:none"><label>SSID</label><input type="text" id="si" maxlength="32"></div>
<label>密码</label><input type="password" id="pi" maxlength="32">
<button type="button" onclick="save()">💾 保存并连接</button></form>
<div class="status" id="st">就绪</div></div>
<script>
var scan=)rawliteral" + cachedScanJson + R"rawliteral(;
window.onload=function(){var s=document.getElementById('ss');if(scan&&scan.length){scan.forEach(function(n){var o=document.createElement('option');o.value=n.ssid;o.textContent=n.ssid+' ('+n.rssi+'dBm)';s.appendChild(o);});document.getElementById('st').innerHTML='已加载 '+scan.length+' 个WiFi';}else{document.getElementById('st').innerHTML='未扫描到WiFi,请手动输入';}};
function onSel(){var s=document.getElementById('ss');document.getElementById('me').style.display=(s.value==='__CUSTOM__')?'block':'none';}
async function save(){var s=document.getElementById('ss'),si=document.getElementById('si'),pi=document.getElementById('pi');
var ssid=(s.value==='__CUSTOM__')?si.value.trim():s.value;if(!ssid){document.getElementById('st').innerHTML='请输入SSID';return;}
var fd=new FormData();fd.append('ssid',ssid);fd.append('password',pi.value);
var r=await fetch('/save',{method:'POST',body:fd});document.getElementById('st').innerHTML=await r.text();}
</script></body></html>
)rawliteral";
  server.send(200, "text/html", html);
}

void handleScan() {
  int n = WiFi.scanNetworks();
  String json = "[";
  for (int i = 0; i < n; i++) {
    if (i > 0) json += ",";
    json += "{\"ssid\":\"" + WiFi.SSID(i) + "\",\"rssi\":" + String(WiFi.RSSI(i)) + "}";
  }
  json += "]";
  WiFi.scanDelete();
  server.send(200, "application/json", json);
}

void handleSave() {
  if (!server.hasArg("ssid")) { server.send(400, "text/plain", "缺少参数"); return; }
  String ssid = server.arg("ssid");
  String password = server.hasArg("password") ? server.arg("password") : "";
  addWiFiCredential(ssid, password);
  saveWiFiCredentials();
  server.send(200, "text/plain", "已保存, 正在连接...");
  Serial.printf("已保存WiFi: %s\n", ssid.c_str());
  WiFi.disconnect();
  delay(300);
  WiFi.begin(ssid.c_str(), password.c_str());
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 40) {
    delay(500);
    attempts++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("连接成功, 同步NTP");
    bool ok = syncTimeFromNTP();
    // 配网成功后顺带检查在线更新 (距上次检查>=12小时才查; 且不在"暂不更新"24h窗口内才弹窗)
    if (otaCheckDue()) otaFound = otaCheckForUpdate();
    server.stop();
    dnsServer.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
    apMode = false;
    if (otaFound && otaDeferWindowPassed()) {
      uiState = UI_OTA_PROMPT;
      otaSel = 0;
    } else {
      uiState = UI_LIBRARY;
    }
    refreshScreen(true);
    (void)ok;
  } else {
    Serial.println("连接失败, 保持配网模式");
  }
}

void startConfigPortal() {
  Serial.println("启动配网模式 (AP)");
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks();
  String json = "[";
  for (int i = 0; i < n; i++) {
    if (i > 0) json += ",";
    json += "{\"ssid\":\"" + WiFi.SSID(i) + "\",\"rssi\":" + String(WiFi.RSSI(i)) + "}";
  }
  json += "]";
  cachedScanJson = json;
  WiFi.scanDelete();

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, "");
  dnsServer.start(53, "*", WiFi.softAPIP());
  server.on("/", handleRoot);
  server.on("/scan", handleScan);
  server.on("/save", HTTP_POST, handleSave);
  server.onNotFound([]() {
    server.sendHeader("Location", "http://192.168.4.1/", true);
    server.send(302, "text/plain", "");
  });
  server.begin();
  apStartTime = millis();
  apMode = true;

  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    u8g2Fonts.setFont(u8g2_font_wqy16_t_gb2312);
    u8g2Fonts.setCursor(20, 50);
    u8g2Fonts.print("配置模式");
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(20, 75);
    u8g2Fonts.print("连接WiFi: " AP_SSID);
    u8g2Fonts.setCursor(20, 95);
    u8g2Fonts.print("打开 192.168.4.1 配置");
  } while (display.nextPage());
}

// ==================== 全屏刷新调度 ====================

void refreshScreen(bool fullRefresh) {
  if (!epdPowered) return;
  display.setRotation(currentRotation());
  // 播放页不走 paged 循环: 封面按图片模式输出 (FS抖动/4G/8G/16G 灰度驱动)
  if (fullRefresh) display.setFullWindow();
  else display.setPartialWindow(0, 0, SCREEN_W, SCREEN_H);
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setFontDirection(0);
    switch (uiState) {
      case UI_LIBRARY: drawLibrary(); break;
      case UI_PICTURES: drawPictures(); break;
      case UI_PIC_VIEW:
        // 唤醒/局刷等兜底: 仅黑白模式可在 paged 循环内重绘
        // (灰度模式由唤醒路径直接调用 picDisplayOut, 不经过此处)
        display.fillScreen(GxEPD_WHITE);
        if (picMode == 0 && picOut) display.drawBitmap(0, 0, picOut, SCREEN_W, SCREEN_H, GxEPD_BLACK);
        break;
      case UI_SETTINGS: drawSettingsMain(); break;
      case UI_SUBMENU: drawSubMenu(); break;
      case UI_SUBSUB: drawSubSub(); break;
      case UI_QUICK_JUMP: {
        drawTopBar("快速跳转");
        const char* items[] = { "快速翻页", "目录", "退回到书库", "返回" };
        int itemTop = CONTENT_TOP + 10;
        for (int i = 0; i < 4; i++) {
          bool selected = (i == subSel);
          if (selected) {
            display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
            u8g2Fonts.setForegroundColor(GxEPD_WHITE);
            u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
          } else {
            u8g2Fonts.setForegroundColor(GxEPD_BLACK);
            u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
          }
          u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
          u8g2Fonts.setCursor(10, itemTop + 12);
          u8g2Fonts.print(items[i]);
          itemTop += ROW_H + 4;
        }
        u8g2Fonts.setForegroundColor(GxEPD_BLACK);
        u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
        break;
      }
      case UI_QUICK_PAGE: {
        if (!quickJumpActive) {
          // 快速翻页: 步长选择 (可见5项, 滚动)
          drawTopBar("快速翻页步长");
          if (subSel < quickPageScroll) quickPageScroll = subSel;
          else if (subSel >= quickPageScroll + 5) quickPageScroll = subSel - 4;
          int itemTop = CONTENT_TOP + 10;
          for (int i = 0; i < 5; i++) {
            int idx = quickPageScroll + i;
            if (idx >= QUICK_STEPS_COUNT) break;
            bool selected = (idx == subSel);
            if (selected) {
              display.fillRect(0, itemTop, SCREEN_W, ROW_H, GxEPD_BLACK);
              u8g2Fonts.setForegroundColor(GxEPD_WHITE);
              u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
            } else {
              u8g2Fonts.setForegroundColor(GxEPD_BLACK);
              u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
            }
            char buf[16];
            snprintf(buf, sizeof(buf), "%u页", QUICK_STEPS[idx]);
            u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
            u8g2Fonts.setCursor(10, itemTop + 12);
            u8g2Fonts.print(buf);
            itemTop += ROW_H + 3;
          }
          u8g2Fonts.setForegroundColor(GxEPD_BLACK);
          u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
          centerText("MID确认进入快速跳转", u8g2_font_wqy12_t_gb2312, HINT_Y);
        }
        break;
      }
      case UI_READING: {
        // 阅读页面绘制 (唤醒等路径兜底)
        updateChargeStatus();
        CachedPage pg;
        bool ok = getPage(book.currentPage, pg);
        drawReadingContent(pg, ok);
        drawReadingBottom(quickJumpActive);
        break;
      }
      case UI_WORD_LIBRARY: drawWordLibrary(); break;
      case UI_WORD_READING: drawWordReading(); break;
      case UI_WORD_JUMP: drawWordJump(); break;
      case UI_WORD_SETTINGS: drawWordSettings(); break;
      case UI_WORD_REVIEW: drawWordReview(); break;
      // ===== OTA 在线更新 =====
      case UI_OTA_PROMPT:
        display.fillScreen(GxEPD_WHITE);
        otaDrawPromptContent();
        break;
      case UI_OTA_DOWNLOAD:
        display.fillScreen(GxEPD_WHITE);
        otaDrawDownloadContent();
        break;
      case UI_OTA_PUSH:
        display.fillScreen(GxEPD_WHITE);
        if (otaPushReceiving) otaDrawDownloadContent();
        else otaDrawPushContent();
        break;
      case UI_OTA_RESULT:
        display.fillScreen(GxEPD_WHITE);
        otaDrawResultContent();
        break;
      case UI_OTA_FAIL:
        display.fillScreen(GxEPD_WHITE);
        otaDrawFailContent();
        break;
      case UI_WIFI_PROMPT:
        display.fillScreen(GxEPD_WHITE);
        wifiPromptDraw();
        break;
      case UI_IMPORT:
        display.fillScreen(GxEPD_WHITE);
        if (importReceiving) importDrawProgress();
        else importDrawWelcome();
        break;
      case UI_ABOUT:
        display.fillScreen(GxEPD_WHITE);
        drawAboutPage();
        break;
      case UI_HOME:
        // 主界面: 若单词进度缓存失效, 先刷新 (SD读取放绘制循环外)
        if (wordInfoDirty) refreshWordHomeInfo();
        drawHome();
        break;
      case UI_INDEXING:
        drawIndexing();
        break;
      case UI_SDFAIL:
        centerText("SD卡读取失败", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2 - 10);
        centerText("请按下MID来重置设备", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 12);
        break;
      case UI_SDFLUSHFAIL:
        centerText("进度保存失败", u8g2_font_wqy14_t_gb2312, SCREEN_H / 2 - 14);
        centerText("建议手动按下电路板RST键复位", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 8);
        centerText("按MID关闭", u8g2_font_wqy12_t_gb2312, SCREEN_H / 2 + 26);
        break;
      default: break;
    }
  } while (display.nextPage());
  display.setFullWindow();
}

// 全刷判定: 按刷新频次档位 (列表/卡片/阅读)
bool shouldFullRefresh() {
  uint8_t threshold;
  if (bookOpen) threshold = REFRESH_PROFILES[refreshIdx].reading;
  else threshold = (libraryStyle == 1) ? REFRESH_PROFILES[refreshIdx].card
                                       : REFRESH_PROFILES[refreshIdx].list;
  if (navStepCount >= threshold) {
    navStepCount = 0;
    return true;
  }
  return false;
}

// ==================== 设置保存 ====================
void saveSettings() {
  EEPROM.write(EEPROM_LIBRARY_STYLE_ADDR, (uint8_t)libraryStyle);
  EEPROM.write(EEPROM_ROTATION_ADDR, rotationInverted ? 1 : 0);
  EEPROM.write(EEPROM_SCREEN_OFF_ADDR, screenOffIdx);
  EEPROM.write(EEPROM_SLEEP_ADDR, sleepIdx);
  EEPROM.write(EEPROM_REFRESH_ADDR, refreshIdx);
  // 阅读偏好打包: 缩进/页码/状态栏/字号/字体
  uint8_t prefs = (prefIndent ? 0x01 : 0) | (prefPageNum ? 0x02 : 0) |
                  ((prefTopBar & 0x03) << 2) |
                  ((fontSizeIdx & 0x03) << 4) |
                  ((fontFamilyIdx & 0x03) << 6);
  EEPROM.write(EEPROM_PREFS_ADDR, prefs);
  EEPROM.write(EEPROM_PICMODE_ADDR, picMode);
  EEPROM.write(EEPROM_SLEEPMODE_ADDR, sleepDisplayMode);
  EEPROM.write(EEPROM_PICDENSITY_ADDR, picDensity);
  EEPROM.write(EEPROM_PICDENSITY_ADDR + 1, picContrast);
  EEPROM.write(EEPROM_WORD_SORT_ADDR, wordSort);
  EEPROM.commit();
}

// 读取阅读偏好 (EEPROM, 0xFF=从未写入→全默认)
void loadReadingPrefs() {
  uint8_t prefs = EEPROM.read(EEPROM_PREFS_ADDR);
  prefIndent    = (prefs & 0x01) != 0;
  prefPageNum   = (prefs & 0x02) != 0;
  prefTopBar    = (prefs >> 2) & 0x03;
  if (prefTopBar > 2) prefTopBar = 0;
  fontSizeIdx   = (prefs >> 4) & 0x03;
  if (fontSizeIdx > 2) fontSizeIdx = 1;
  fontFamilyIdx = (prefs >> 6) & 0x03;
  if (fontFamilyIdx > 2) fontFamilyIdx = 0;
  picMode = EEPROM.read(EEPROM_PICMODE_ADDR);
  if (picMode > 3) picMode = 0;   // 0=抖动 1=4灰度 2=8灰度 3=16灰度, 超出重置
  sleepDisplayMode = EEPROM.read(EEPROM_SLEEPMODE_ADDR);
  if (sleepDisplayMode > 3) sleepDisplayMode = 3;
  picDensity = EEPROM.read(EEPROM_PICDENSITY_ADDR);
  {
    static const int ds[] = { 25, 50, 75, 100, 125 };
    bool ok = false;
    for (int i = 0; i < 5; i++) if (picDensity == ds[i]) ok = true;
    if (!ok) picDensity = 100;
  }
  picContrast = EEPROM.read(EEPROM_PICDENSITY_ADDR + 1);
  {
    static const int cs[] = { 25, 50, 100, 150, 175, 200 };
    bool ok = false;
    for (int i = 0; i < 6; i++) if (picContrast == cs[i]) ok = true;
    if (!ok) picContrast = 100;
  }
}

// ==================== 深度睡眠时钟模式 ====================
// 参照 schedule/Neutron_EPDClock_V2.cpp 的逻辑:
// 定时器唤醒 → 刷新休眠画面 → 睡到下一分钟58秒
// MID触摸唤醒 → 解锁会话(显示提示, UP-DN序列)

// ==================== 休眠唤醒恢复 (回到上一页面) ====================
// 深度睡眠会丢失DRAM, 进休眠前把当前页面状态写入EEPROM,
// 触摸解锁/USB唤醒后恢复到休眠前的页面 (阅读页恢复到书+页码, 菜单恢复原菜单)

// 按 LAST_BOOK_FILE 恢复上次阅读的书籍 (需已 scanBooks; 页码由 loadProgress 恢复)
bool resumeLastBook() {
  if (books.empty()) return false;
  if (!sdPowerEnabled) sdPowerOn("恢复上次阅读的书籍");
  if (!sdPowerEnabled) return false;
  syncPageEntries();   // 同步页码文件 (SD已上电), 保证页码表最新
  String name = "";
  // 优先 SPIFFS 页码表 (主存储): 取最近打开的 (timeMinutes 最大, 且在当前卡存在)
  uint32_t bestTm = 0;
  for (auto &pe : pageEntries) {
    for (size_t i = 0; i < books.size(); i++) {
      if (strcmp(pe.filename, books[i].filename) == 0) {
        if (pe.timeMinutes >= bestTm) { bestTm = pe.timeMinutes; name = pe.filename; }
        break;
      }
    }
  }
  if (name.isEmpty()) {
    // 兜底: 旧格式 LAST_BOOK_FILE
    if (SD_MMC.exists(LAST_BOOK_FILE)) {
      File lb = SD_MMC.open(LAST_BOOK_FILE);
      if (lb) { name = lb.readStringUntil('\n'); lb.close(); name.trim(); }
    }
  }
  if (name.isEmpty()) return false;
  for (size_t i = 0; i < books.size(); i++) {
    if (name == books[i].filename) {
      Serial.printf("恢复上次阅读: %s\n", name.c_str());
      if (openBook(name)) {
        if (uiState != UI_INDEXING) uiState = UI_READING;   // 同步完成; 异步构建由loop收尾
        return true;
      }
      return false;
    }
  }
  return false;
}

// 进休眠前保存当前页面状态
void saveUiResumeState() {
  uint8_t st = (uint8_t)uiState;
  uint8_t p1 = 0, p2 = 0;
  switch (uiState) {
    case UI_HOME:      p1 = (uint8_t)homeSel; break;
    case UI_LIBRARY:   p1 = (uint8_t)selectedIndex; break;
    case UI_PICTURES:
    case UI_PIC_VIEW:  st = UI_PICTURES; p1 = (uint8_t)picSel; break;  // 图片查看恢复为列表+选中
    case UI_READING:   p1 = 0; break;
    case UI_SETTINGS:  p1 = (uint8_t)settingsSel; break;
    case UI_SUBMENU:   p1 = (uint8_t)subMenuKind;
                       p2 = (uint8_t)((subMenuKind == SUB_TOC) ? tocSel : subSel); break;
    case UI_SUBSUB:    p1 = (uint8_t)prefItem; p2 = (uint8_t)subSubSel; break;
    case UI_QUICK_JUMP:
    case UI_QUICK_PAGE:
    case UI_TOC:       st = UI_READING; p1 = 0; break;   // 快速跳转临时页: 恢复为阅读
    case UI_WORD_LIBRARY:
    case UI_WORD_READING:
    case UI_WORD_JUMP:
    case UI_WORD_SETTINGS:
    case UI_WORD_REVIEW:
      // 词库页面: 唤醒后恢复为主界面"单词"入口 (词库需重新扫描)
      st = UI_HOME; p1 = 2; break;
    default:           st = UI_HOME; p1 = 0; break;      // NTP等: 恢复为主界面
  }
  if (bookOpen) p2 |= 0x80;   // bit7: 阅读上下文标志
  EEPROM.write(EEPROM_RESUME_STATE, st);
  EEPROM.write(EEPROM_RESUME_P1, p1);
  EEPROM.write(EEPROM_RESUME_P2, p2);
  EEPROM.write(EEPROM_RESUME_MAGIC, 0x5A);
  EEPROM.commit();
  Serial.printf("保存页面状态: ui=%d p1=%d p2=%d\n", st, p1, p2);
}

// 唤醒后恢复到休眠前的页面 (需已 scanBooks/scanPictures)
void restoreUiResumeState() {
  if (EEPROM.read(EEPROM_RESUME_MAGIC) != 0x5A) { uiState = UI_HOME; homeSel = 0; return; }
  uint8_t st = EEPROM.read(EEPROM_RESUME_STATE);
  uint8_t p1 = EEPROM.read(EEPROM_RESUME_P1);
  uint8_t p2 = EEPROM.read(EEPROM_RESUME_P2);
  bool wasBookOpen = (p2 & 0x80) != 0;

  switch (st) {
    case UI_READING:
    case UI_SETTINGS:
    case UI_SUBMENU:
    case UI_SUBSUB:
      if (wasBookOpen && resumeLastBook()) {
        switch (st) {
          case UI_READING:
            if (uiState != UI_INDEXING) uiState = UI_READING;   // 异步索引构建中保持进度页
            break;
          case UI_SETTINGS:
            uiState = UI_SETTINGS;
            settingsSel = p1 < settingsCount() ? p1 : 0;
            break;
          case UI_SUBMENU: {
            SubMenuKind kind = (SubMenuKind)p1;
            // 图片设置类菜单只能在图片上下文, 书上下文恢复时退回设置主页
            if (kind == SUB_PICMODE || kind == SUB_PICALGO ||
                kind == SUB_PICDENSITY || kind == SUB_PICCONTRAST) {
              uiState = UI_SETTINGS;
              settingsSel = 0;
              break;
            }
            uiState = UI_SUBMENU;
            subMenuKind = kind;
            if (kind == SUB_TOC) tocSel = p2 & 0x7F;
            else subSel = p2 & 0x7F;
            break;
          }
          case UI_SUBSUB:
            uiState = UI_SUBSUB;
            prefItem = (PrefItem)p1;
            subSubSel = p2 & 0x7F;
            break;
        }
      } else {
        uiState = UI_HOME;
        homeSel = 0;
      }
      break;
    case UI_LIBRARY:
      uiState = UI_LIBRARY;
      selectedIndex = (p1 < (int)books.size()) ? p1 : 0;
      scrollOffset = 0;
      break;
    case UI_PICTURES:
    case UI_PIC_VIEW:
      uiState = UI_PICTURES;
      picSel = (p1 < (int)picFiles.size()) ? p1 : 0;
      picScroll = 0;
      break;
    case UI_HOME:
    default:
      uiState = UI_HOME;
      homeSel = (p1 < HOME_NAMES_COUNT) ? p1 : 0;
      break;
  }
  Serial.printf("恢复页面: ui=%d\n", (int)uiState);
}

// 冷启动LOGO (参考 schedule/EPDtestSimple_V1.cpp 双LOGO一页 + TidelOS版本信息):
// 图标1 LiwareTechlogo3232 + LiwareTech/锂物科技, 图标2 LiwareTidelOSLogo_newStyle + TidelOS/版本号
void showBootLogo() {
  display.setRotation(currentRotation());
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    // 计算两块的布局 (图标32x32 + 右侧文字)
    u8g2Fonts.setFont(u8g2_font_4x6_tf);
    int16_t w1a = u8g2Fonts.getUTF8Width("LiwareTech");
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    int16_t w1b = u8g2Fonts.getUTF8Width("锂物科技");
    u8g2Fonts.setFont(u8g2_font_4x6_tf);
    int16_t w1c = u8g2Fonts.getUTF8Width(SystemVersion);
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    int16_t blockW = 32 + 2 + max(max(w1a, w1b), w1c);
    int16_t startX = (SCREEN_W - blockW) / 2;
    int16_t startY = 18;
    int16_t spacingY = 12;

    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);

    // 图标1
    display.drawBitmap(startX, startY, LiwareTechlogo3232, 32, 32, GxEPD_BLACK);
    u8g2Fonts.setFont(u8g2_font_4x6_tf);
    u8g2Fonts.setCursor(startX + 34, startY + 13);
    u8g2Fonts.print("LiwareTech");
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(startX + 34, startY + 29);
    u8g2Fonts.print("锂物科技");

    // 图标2: TidelOS + 版本信息 (参考 TidelOS 启动页: Powered By / LOGO / 版本号 / TidelOS)
    int16_t icon2Y = startY + 32 + spacingY;
    display.drawBitmap(startX, icon2Y, LiwareTidelOSLogo_newStyle, 32, 32, GxEPD_BLACK);
    // 顶部 Powered By
    u8g2Fonts.setFont(u8g2_font_4x6_tf);
    u8g2Fonts.setCursor(startX + 34, icon2Y + 8);
    u8g2Fonts.print("Powered By");
    // TidelOS
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    u8g2Fonts.setCursor(startX + 34, icon2Y + 21);
    u8g2Fonts.print("TidelOS");
    // 版本号
    u8g2Fonts.setCursor(startX + 34, icon2Y + 30);
    u8g2Fonts.setFont(u8g2_font_4x6_tf);
    u8g2Fonts.print(SystemVersion); 
  } while (display.nextPage());
  delay(2500);   // 停留展示
}

// 低电量休眠页底部弹窗 (黑底白字)
void drawLowBatteryBar() {
  display.fillRect(0, SCREEN_H - 14, SCREEN_W, 14, GxEPD_BLACK);
  u8g2Fonts.setForegroundColor(GxEPD_WHITE);
  u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  int tw = u8g2Fonts.getUTF8Width("电量严重不足, 充电可唤醒");
  u8g2Fonts.setCursor((SCREEN_W - tw) / 2, SCREEN_H - 3);
  u8g2Fonts.print("电量严重不足, 充电可唤醒");
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
}

// NTP 同步辅助: 用已保存凭据连接WiFi并校准RTC (失败静默)
void syncTimeIfPossible() {
  loadWiFiCredentials();
  if (wifiCredCount == 0) return;
  if (connectSavedWifi("NTP时间校准")) {
    syncTimeFromNTP();
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}

// 本月日历绘制 (RTC 时间; t.day: 1=周日 ... 7=周六)
// 解锁提示小栏 (在 firstPage/nextPage 循环内调用): 底部黑底白字
void drawUnlockHintBarInPage() {
  display.fillRect(0, SCREEN_H - 14, SCREEN_W, 14, GxEPD_BLACK);
  u8g2Fonts.setForegroundColor(GxEPD_WHITE);
  u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  int tw = u8g2Fonts.getUTF8Width("依次按下UP-DN来解锁设备");
  u8g2Fonts.setCursor((SCREEN_W - tw) / 2, SCREEN_H - 3);
  u8g2Fonts.print("依次按下UP-DN来解锁设备");
  u8g2Fonts.setForegroundColor(GxEPD_BLACK);
  u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
}

// 解锁提示小栏 → 画进 picGray 灰度缓冲 (封面唤醒时与图片同页一次全刷)
void drawUnlockHintBarToGray() {
  if (!picGray) return;
  for (int y = SCREEN_H - 14; y < SCREEN_H; y++)        // 底部 14px 黑底
    for (int x = 0; x < SCREEN_W; x++)
      picGray[y * SCREEN_W + x] = 0;
  u8g2Fonts.begin(grayCanvas);                          // 文字画进内存画布
  u8g2Fonts.setFontMode(1);                             // 透明: 只画字形像素
  u8g2Fonts.setForegroundColor(1);                      // 白 → 灰度255
  u8g2Fonts.setBackgroundColor(0);
  u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
  int tw = u8g2Fonts.getUTF8Width("依次按下UP-DN来解锁设备");
  u8g2Fonts.setCursor((SCREEN_W - tw) / 2, SCREEN_H - 3);
  u8g2Fonts.print("依次按下UP-DN来解锁设备");
  u8g2Fonts.begin(display);                             // 绑回真实屏幕
  u8g2Fonts.setFontMode(0);
}

void drawCalendarPage(bool showHint) {
  display.setRotation(currentRotation());   // 方向跟随系统"屏幕角度"设置
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
    u8g2Fonts.setFontDirection(0);
    Time t = readRtcTime();
    if (t.mon < 1 || t.mon > 12) { displayClock(showHint); break; }
    static const uint8_t mdays[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int days = mdays[t.mon - 1];
    bool leap = (t.yr % 4 == 0 && t.yr % 100 != 0) || (t.yr % 400 == 0);
    if (t.mon == 2 && leap) days = 29;
    int firstWday = (((int)t.day - ((int)t.date - 1) % 7 - 1) % 7 + 7) % 7;  // 0=周日

    // 标题
    char title[24];
    snprintf(title, sizeof(title), "%d年%d月", t.yr, t.mon);
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    int tw = u8g2Fonts.getUTF8Width(title);
    u8g2Fonts.setCursor((SCREEN_W - tw) / 2, 13);
    u8g2Fonts.print(title);
    // 星期行
    static const char *wd[] = {"日","一","二","三","四","五","六"};
    u8g2Fonts.setFont(u8g2_font_wqy12_t_gb2312);
    for (int c = 0; c < 7; c++) {
      int cx = 2 + c * 42 + (42 - u8g2Fonts.getUTF8Width(wd[c])) / 2;
      u8g2Fonts.setCursor(cx, 28);
      u8g2Fonts.print(wd[c]);
    }
    // 日期格子: 42x15
    u8g2Fonts.setFont(u8g2_font_6x12_tf);
    for (int d = 0; d < days; d++) {
      int col = (firstWday + d) % 7;
      int row = (firstWday + d) / 7;
      int x = 2 + col * 42;
      int y = 38 + row * 15;
      int num = d + 1;
      bool today = (num == (int)t.date);
      if (today) {
        display.fillRect(x, y, 42, 14, GxEPD_BLACK);
        u8g2Fonts.setForegroundColor(GxEPD_WHITE);
        u8g2Fonts.setBackgroundColor(GxEPD_BLACK);
      }
      char nb[4];
      snprintf(nb, sizeof(nb), "%d", num);
      int nw = u8g2Fonts.getUTF8Width(nb);
      u8g2Fonts.setCursor(x + (42 - nw) / 2, y + 11);
      u8g2Fonts.print(nb);
      if (today) {
        u8g2Fonts.setForegroundColor(GxEPD_BLACK);
        u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
      }
    }
    if (showHint) drawUnlockHintBarInPage();   // 覆盖底部
  } while (display.nextPage());
  display.setFullWindow();
}

// 休眠画面: 按 sleepDisplayMode 显示; showHint=true 时底部加解锁提示栏
// 整页方向跟随系统"屏幕角度"设置, 提示栏始终在页面底部
// 回退优先级: 设置的画面 → 日历 → 时钟(最低)。
// 封面模式不再被CD检测预判拦截: 直接尝试读取封面(CD误判时也能显示),
// 真正读不到才回退日历; 时钟模式不依赖SD, 直接显示时钟。
// 注意: 触摸唤醒时 sdState 仍是开机初始值 SD_MISSING(卡其实在位),
// 不能据此误判"SD不可用"。
void displaySleepScreen(bool showHint) {
  display.setRotation(currentRotation());
  switch (sleepDisplayMode) {
    case 0:   // 白色屏幕
      display.setFullWindow();
      display.firstPage();
      do {
        display.fillScreen(GxEPD_WHITE);
        if (showHint) drawUnlockHintBarInPage();
        if (lowBatteryShutdown) drawLowBatteryBar();
      } while (display.nextPage());
      display.setFullWindow();
      break;
    case 1:   // 本月日历
      drawCalendarPage(showHint);
      if (lowBatteryShutdown) {
        // 日历页末尾补画低电量弹窗 (需要局部覆盖底部)
        display.setPartialWindow(0, SCREEN_H - 14, SCREEN_W, 14);
        display.firstPage();
        do { drawLowBatteryBar(); } while (display.nextPage());
        display.setFullWindow();
      }
      break;
    case 2:   // 封面图片: 优先尝试封面, 失败回退日历 (不再直接回退时钟)
      // 提示栏画入封面灰度缓冲, 图片+小栏同一次全刷完成 (不再图刷+局刷两次)
      if (!showSleepCover(showHint)) drawCalendarPage(showHint);
      if (lowBatteryShutdown) {
        display.setPartialWindow(0, SCREEN_H - 14, SCREEN_W, 14);
        display.firstPage();
        do { drawLowBatteryBar(); } while (display.nextPage());
        display.setFullWindow();
      }
      break;
    default:  // 显示时钟 (默认休眠显示): 不依赖SD, 直接显示; 仅RTC异常时由日历内部兜底
      displayClock(showHint);
      if (lowBatteryShutdown) {
        display.setPartialWindow(0, SCREEN_H - 14, SCREEN_W, 14);
        display.firstPage();
        do { drawLowBatteryBar(); } while (display.nextPage());
        display.setFullWindow();
      }
      break;
  }
}

// 触摸唤醒占位回调: touchAttachInterrupt 的 userFunc 传 NULL 会被视为"解除中断"
// (阈值被置为最大值, 唤醒源失效), 必须传真实函数指针
void touchWakeCallback() {}

uint32_t calculateSleepToMinute58(int currentSec) {
  int targetSec = 58;
  int sleepSec = (currentSec < targetSec) ? (targetSec - currentSec)
                                          : (60 - currentSec + targetSec);
  if (sleepSec < 5) sleepSec = 5;
  return (uint32_t)sleepSec;
}

// 进入深度睡眠 (不返回)
void goClockDeepSleep(uint32_t seconds) {
  if (seconds == 0) seconds = 5;
  Serial.printf("深度睡眠 %u 秒\n", seconds);
  picBuffersFree();   // 封面缓冲用完释放 (定时唤醒路径也走到这里)
  epdPowerOff();
  display.hibernate();
  delay(1000);                       // 等待画面稳定
  digitalWrite(EPD_PIN, HIGH);       // 彻底断开EPD电源
  if (!sdPowerEnabled) digitalWrite(VCC_PIN, LOW);   // 无需SD时关闭供电轨
  touchAttachInterrupt(TOUCH_MI, touchWakeCallback, touchWakeThreshold);  // MID触摸唤醒 (阈值校准自适应)
  esp_sleep_enable_touchpad_wakeup();
  esp_sleep_enable_timer_wakeup(seconds * 1000000ULL);          // 定时唤醒刷休眠画面
  // 唤醒源:
  //  - MID触摸唤醒 (常开)
  //  - 定时唤醒 (刷新休眠画面)
  //  - USB插入唤醒: VBUS(35) 从低变高 (ext1 ANY_HIGH, USB经分压到2.5V→高电平);
  //    仅未插电时启用, 已插电时把定时周期缩短到60s, 由定时唤醒捕捉"充满"事件。
  updateChargeStatus();              // 刷新电池电压
  if (batteryVoltage > 2.2f) {
    if (seconds > 60) seconds = 60;   // 插电入睡: 60s轮询充满事件 (USB供电, 不担心耗电)
  } else {
    esp_sleep_enable_ext1_wakeup((1ULL << VBUS_ADC_PIN), ESP_EXT1_WAKEUP_ANY_HIGH);
  }
  esp_deep_sleep_start();
}

// 进入深度睡眠 (不返回)
// 按休眠设置显示对应画面后再睡; 非时钟模式长周期唤醒(不NTP), 时钟模式每分钟刷新
void enterClockMode() {
  logWrite("[Info]", "进入休眠(深度睡眠)");
  // 等待封面缓存同步完成 (Core0任务): 避免休眠读到半写的缓存 → 解码失败 → 日历
  if (coverSyncRunning) {
    unsigned long waitUntil = millis() + 3000UL;
    while (coverSyncRunning && millis() < waitUntil) delay(10);
  }
  saveUiResumeState();   // 记录当前页面, 唤醒后恢复到上一页面
  if (bookOpen) {
    saveProgressAll(true);   // RTCRAM+SD 全量同步 + 进休眠前强写一次EEPROM (低频, 磨损可忽略)
    if (quickJumpActive) { quickJumpActive = false; sdPowerOff("快速翻页退出"); }
  }
  if (wordOpen) {
    // 词库打开中: 背诵模式先保存结果, 再释放缓冲并断电 (深睡会清DRAM)
    if (wordDictate) wordFinishDictate();
    closeWordBook();
    sdPowerOff("休眠关闭词库");
  }
  // 深睡会清空DRAM: 提前释放页缓存与图片缓冲, 给休眠封面解码腾出连续堆
  // (否则350页缓存≈196KB占堆, 封面65KB申请失败 → 休眠画面回退日历)
  if (pageCache) { free(pageCache); pageCache = nullptr; }
  windowSize = 0;
  cacheValid = false;
  if (!epdPowered) epdPowerOn();
  displaySleepScreen(false);   // 先显示所选休眠画面 (手动/自动休眠均如此)
  picBuffersFree();            // 封面/图片缓冲用完即释放 (深睡也会清RAM, 双保险)
  uint32_t sleepSec;
  if (sleepDisplayMode == 3) sleepSec = calculateSleepToMinute58(readRtcTime().sec);
  else sleepSec = 3600;        // 非时钟模式: 1小时唤醒刷一次画面即可
  goClockDeepSleep(sleepSec);
}

// ==================== 触摸处理 ====================
void displayReadingPageEx_readCurrent();   // 前置声明

void handleTouchUp() {
  switch (uiState) {
    case UI_HOME:
      // 主界面: 顺序 阅读-图库-单词-天气-游戏-设置, 循环
      homeSel = (homeSel > 0) ? homeSel - 1 : HOME_NAMES_COUNT - 1;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_LIBRARY:
      // 循环导航: 第一条按UP回到最后一条 (首项为"图片"入口)
      if (libraryItemCount() <= 0) return;
      selectedIndex = (selectedIndex > 0) ? selectedIndex - 1 : libraryItemCount() - 1;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_PICTURES:
      if (picFiles.empty()) break;
      picSel = (picSel > 0) ? picSel - 1 : (int)picFiles.size() - 1;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_PIC_VIEW:
      // 旋转图片: UP=顺时针90°, 重新适配屏幕 (切图请退出列表重选)
      if (picGray) picRotateDisplay(true);
      break;
    case UI_SETTINGS:
      // 循环导航: 第一条按UP回到最后一条
      settingsSel = (settingsSel > 0) ? settingsSel - 1 : settingsCount() - 1;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_SUBMENU:
      if (subMenuKind == SUB_TOC) {
        tocSel = (tocSel > 0) ? tocSel - 1 : subMenuCount() - 1;
        navStepCount++;
        refreshScreen(shouldFullRefresh());
      } else {
        subSel = (subSel > 0) ? subSel - 1 : subMenuCount() - 1;
        navStepCount++;
        refreshScreen(shouldFullRefresh());
      }
      break;
    case UI_SUBSUB:
      subSubSel = (subSubSel > 0) ? subSubSel - 1 : prefItemCount(prefItem) - 1;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_QUICK_JUMP:
      subSel = (subSel > 0) ? subSel - 1 : 3;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_QUICK_PAGE:
      if (!quickJumpActive) {
        // 步长选择 (循环)
        subSel = (subSel > 0) ? subSel - 1 : QUICK_STEPS_COUNT - 1;
        navStepCount++;
        refreshScreen(shouldFullRefresh());
      } else {
        // 快速跳转: 上翻 step 页
        uint32_t target = (book.currentPage >= QUICK_STEPS[quickStepIdx])
            ? book.currentPage - QUICK_STEPS[quickStepIdx] : 0;
        quickJumpTo(target);
      }
      break;
    case UI_READING:
      if (quickJumpActive) {
        // 快速翻页模式: 短按也按步长跳
        uint32_t target = (book.currentPage >= QUICK_STEPS[quickStepIdx])
            ? book.currentPage - QUICK_STEPS[quickStepIdx] : 0;
        quickJumpTo(target);
      } else if (book.currentPage > 0) {
        // SD故障且已读到缓存边界: 无法继续, 保存页码并提示重置
        if (sdFailDuringReading &&
            !(cacheValid && book.currentPage - 1 >= cacheStart)) {
          enterSdFailPrompt();
          break;
        }
        book.currentPage--;
        navStepCount++;
        displayReadingPage(shouldFullRefresh());
        saveProgressRtc();      // 每100页写RTCRAM (翻页本身只更新内存)
        saveProgressEeprom();   // 每100次翻页写EEPROM
        saveProgressSpiffs();   // 每50页写SPIFFS页码表 (节流)
        prefetchCheck();
      }
      break;
    case UI_WORD_LIBRARY:
      if (wordBooks.empty()) break;
      wordSel = (wordSel > 0) ? wordSel - 1 : (int)wordBooks.size() - 1;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_WORD_READING:
      if (jumpActive) jumpActive = false;   // 翻页: 取消跳转预览
      if (wordPos > 0) { wordPos--; wordRevealed = false; navStepCount++; displayWordPage(shouldFullRefresh()); }
      break;
    case UI_WORD_JUMP:
      wordJumpSelect(0);   // UP = 上块
      break;
    case UI_WORD_SETTINGS:
      if (wordSubKind != 0)
        wordSubSel = (wordSubSel > 0) ? wordSubSel - 1 : wordSubCount() - 1;
      else
        wordSetSel = (wordSetSel > 0) ? wordSetSel - 1 : wordSetCount() - 1;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_WORD_REVIEW:
      if (wordReviewPage > 0) { wordReviewPage--; navStepCount++; refreshScreen(shouldFullRefresh()); }
      break;
    // ===== OTA =====
    case UI_OTA_PROMPT:
      otaSel = (otaSel > 0) ? otaSel - 1 : 3;
      navStepCount++;
      refreshScreen(false);   // 局刷切换按钮高亮
      break;
    case UI_OTA_FAIL:
      otaFailSel = (otaFailSel > 0) ? otaFailSel - 1 : 1;
      refreshScreen(false);   // 局刷切换按钮高亮
      break;
    case UI_WIFI_PROMPT:
      wifiPromptSel = (wifiPromptSel > 0) ? wifiPromptSel - 1 : 2;
      refreshScreen(false);
      break;
    case UI_IMPORT:
    case UI_ABOUT:
      break;   // 导入/关于页: UP/DN 无操作
    case UI_OTA_RESULT:
      break;   // 结果页 MID 关闭 (见 handleTouchMi)
    default: break;
  }
}

void handleTouchDn() {
  switch (uiState) {
    case UI_HOME:
      // 主界面: 顺序 阅读-图库-单词-天气-游戏-设置, 循环
      homeSel = (homeSel < HOME_NAMES_COUNT - 1) ? homeSel + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_LIBRARY:
      // 循环导航: 最后一条按DN回到第一条 (首项为"图片"入口)
      if (libraryItemCount() <= 0) return;
      selectedIndex = (selectedIndex < libraryItemCount() - 1) ? selectedIndex + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_PICTURES:
      if (picFiles.empty()) break;
      picSel = (picSel < (int)picFiles.size() - 1) ? picSel + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_PIC_VIEW:
      // 旋转图片: DN=逆时针90°, 重新适配屏幕
      if (picGray) picRotateDisplay(false);
      break;
    case UI_SETTINGS:
      // 循环导航: 最后一条按DN回到第一条
      settingsSel = (settingsSel < settingsCount() - 1) ? settingsSel + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_SUBMENU:
      if (subMenuKind == SUB_TOC) {
        tocSel = (tocSel < subMenuCount() - 1) ? tocSel + 1 : 0;
        navStepCount++;
        refreshScreen(shouldFullRefresh());
      } else {
        subSel = (subSel < subMenuCount() - 1) ? subSel + 1 : 0;
        navStepCount++;
        refreshScreen(shouldFullRefresh());
      }
      break;
    case UI_SUBSUB:
      subSubSel = (subSubSel < prefItemCount(prefItem) - 1) ? subSubSel + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_QUICK_JUMP:
      subSel = (subSel < 3) ? subSel + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_QUICK_PAGE:
      if (!quickJumpActive) {
        // 步长选择 (循环)
        subSel = (subSel < QUICK_STEPS_COUNT - 1) ? subSel + 1 : 0;
        navStepCount++;
        refreshScreen(shouldFullRefresh());
      } else {
        uint32_t target = book.currentPage + QUICK_STEPS[quickStepIdx];
        if (target >= book.totalPages) target = book.totalPages - 1;
        quickJumpTo(target);
      }
      break;
    case UI_READING:
      if (quickJumpActive) {
        // 快速翻页模式: 短按也按步长跳
        uint32_t target = book.currentPage + QUICK_STEPS[quickStepIdx];
        if (target >= book.totalPages) target = book.totalPages - 1;
        quickJumpTo(target);
      } else if (book.currentPage < book.totalPages - 1) {
        // SD故障且已读到缓存边界: 无法继续, 保存页码并提示重置
        if (sdFailDuringReading &&
            !(cacheValid && book.currentPage + 1 <= cacheEnd)) {
          enterSdFailPrompt();
          break;
        }
        book.currentPage++;
        navStepCount++;
        displayReadingPage(shouldFullRefresh());
        saveProgressRtc();      // 每100页写RTCRAM (翻页本身只更新内存)
        saveProgressEeprom();   // 每100次翻页写EEPROM
        saveProgressSpiffs();   // 每50页写SPIFFS页码表 (节流)
        prefetchCheck();
      }
      break;
    case UI_WORD_LIBRARY:
      if (wordBooks.empty()) break;
      wordSel = (wordSel < (int)wordBooks.size() - 1) ? wordSel + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_WORD_READING:
      if (jumpActive) jumpActive = false;   // 翻页: 取消跳转预览
      if (wordDictate && wordPos == wordTotal - 1) {
        // 背诵模式翻到最后一词: DOWN 进入核对 (列出全部默写单词, 待掌握的加星号)
        // 核对页逐条读文件: 进入时上电, 退出核对时由 wordFinishDictate 断电
        if (!sdPowerEnabled) sdPowerOn("进入核对");
        wordReviewPage = 0;
        uiState = UI_WORD_REVIEW;
        navStepCount = 0;
        refreshScreen(true);
      } else if (wordPos < wordTotal - 1) {
        wordPos++; wordRevealed = false;
        navStepCount++;
        displayWordPage(shouldFullRefresh());
      }
      break;
    case UI_WORD_JUMP:
      wordJumpSelect(2);   // DN = 下块
      break;
    case UI_WORD_SETTINGS:
      if (wordSubKind != 0)
        wordSubSel = (wordSubSel < wordSubCount() - 1) ? wordSubSel + 1 : 0;
      else
        wordSetSel = (wordSetSel < wordSetCount() - 1) ? wordSetSel + 1 : 0;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_WORD_REVIEW: {
      // 核对页: 全部单词按显示顺序, 每页6条
      int perPage = 6;
      int pages = ((int)wordTotal + perPage - 1) / perPage;
      if (pages < 1) pages = 1;
      if (wordReviewPage < pages - 1) { wordReviewPage++; navStepCount++; refreshScreen(shouldFullRefresh()); }
      break;
    }
    // ===== OTA =====
    case UI_OTA_PROMPT:
      otaSel = (otaSel < 3) ? otaSel + 1 : 0;
      navStepCount++;
      refreshScreen(false);
      break;
    case UI_OTA_FAIL:
      otaFailSel = (otaFailSel < 1) ? otaFailSel + 1 : 0;
      refreshScreen(false);
      break;
    case UI_WIFI_PROMPT:
      wifiPromptSel = (wifiPromptSel < 2) ? wifiPromptSel + 1 : 0;
      refreshScreen(false);
      break;
    case UI_IMPORT:
    case UI_ABOUT:
      break;   // 导入/关于页: UP/DN 无操作
    case UI_OTA_RESULT:
      break;
    default: break;
  }
}

void handleTouchUpLong() {
  switch (uiState) {
    case UI_HOME:
      // 主界面长按: 整行跳转 (3格)
      homeSel -= 3;
      if (homeSel < 0) homeSel = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_LIBRARY: {
      if (libraryItemCount() <= 0) return;
      int visible = (libraryStyle == 1) ? VISIBLE_CARDS : VISIBLE_LIST;
      int prev = selectedIndex;
      selectedIndex -= visible;
      if (selectedIndex < 0) selectedIndex = 0;
      if (selectedIndex == prev) return;   // 已到顶部, 不再刷新
      scrollOffset = selectedIndex;
      int vis = (libraryStyle == 1) ? VISIBLE_CARDS : VISIBLE_LIST;
      if (scrollOffset + vis > libraryItemCount()) { scrollOffset = libraryItemCount() - vis; if (scrollOffset < 0) scrollOffset = 0; }
      navStepCount++;                       // 计操作数, 定期全刷
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_PICTURES: {
      if (picFiles.empty()) break;
      int visible = VISIBLE_LIST;
      int prev = picSel;
      picSel -= visible;
      if (picSel < 0) picSel = 0;
      if (picSel == prev) return;
      picScroll = picSel;
      if (picScroll + visible > (int)picFiles.size()) { picScroll = (int)picFiles.size() - visible; if (picScroll < 0) picScroll = 0; }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_SETTINGS:
    {
      int prev = settingsSel;
      settingsSel -= 6;
      if (settingsSel < 0) settingsSel = 0;
      if (settingsSel == prev) return;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_SUBMENU:
      if (subMenuKind == SUB_TOC) {
        int prev = tocSel;
        tocSel -= 5;
        if (tocSel < 0) tocSel = 0;
        if (tocSel == prev) return;
      } else {
        int prev = subSel;
        subSel -= 5;
        if (subSel < 0) subSel = 0;
        if (subSel == prev) return;
      }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_SUBSUB:
    {
      int prev = subSubSel;
      subSubSel -= prefItemCount(prefItem);
      if (subSubSel < 0) subSubSel = 0;
      if (subSubSel == prev) return;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_READING:
      if (quickJumpActive) {
        // 快速翻页模式: 长按也按步长跳
        uint32_t target = (book.currentPage >= QUICK_STEPS[quickStepIdx])
            ? book.currentPage - QUICK_STEPS[quickStepIdx] : 0;
        quickJumpTo(target);
      } else {
        uiState = UI_QUICK_JUMP;
        subSel = 0;
        navStepCount = 0;
        refreshScreen(true);
      }
      break;
    case UI_WORD_LIBRARY: {
      if (wordBooks.empty()) break;
      int prev = wordSel;
      wordSel -= VISIBLE_LIST;
      if (wordSel < 0) wordSel = 0;
      if (wordSel == prev) return;
      wordScroll = wordSel;
      if (wordScroll + VISIBLE_LIST > (int)wordBooks.size()) { wordScroll = (int)wordBooks.size() - VISIBLE_LIST; if (wordScroll < 0) wordScroll = 0; }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_WORD_READING:
      if (jumpActive) jumpActive = false;
      if (wordDictate) {
        // 背诵模式: 长按翻一页
        if (wordPos > 0) { wordPos--; wordRevealed = false; navStepCount++; displayWordPage(shouldFullRefresh()); }
      } else {
        // 普通模式: 长按进入"跳转至" (仅按字母顺序排序下有效)
        if (wordSort == 1) {
          jumpFirstLevel = true; jumpLo = 0; jumpHi = 25;
          uiState = UI_WORD_JUMP;
          navStepCount = 0;
          refreshScreen(true);
        } else {
          showStatus("跳转至仅在按字母顺序排序下可用");
          refreshScreen(true);
        }
      }
      break;
    case UI_WORD_SETTINGS:
      if (wordSubKind != 0) wordSubSel = 0;
      else { wordSetSel -= 5; if (wordSetSel < 0) wordSetSel = 0; }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_WORD_REVIEW:
      if (wordReviewPage > 0) { wordReviewPage--; navStepCount++; refreshScreen(shouldFullRefresh()); }
      break;
    default: break;
  }
}

void handleTouchDnLong() {
  switch (uiState) {
    case UI_HOME:
      // 主界面长按: 整行跳转 (3格)
      homeSel += 3;
      if (homeSel >= HOME_NAMES_COUNT) homeSel = HOME_NAMES_COUNT - 1;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_LIBRARY: {
      if (libraryItemCount() <= 0) return;
      int visible = (libraryStyle == 1) ? VISIBLE_CARDS : VISIBLE_LIST;
      int prev = selectedIndex;
      selectedIndex += visible;
      if (selectedIndex >= libraryItemCount()) selectedIndex = libraryItemCount() - 1;
      if (selectedIndex == prev) return;   // 已到底部, 不再刷新
      scrollOffset = selectedIndex;
      int vis = (libraryStyle == 1) ? VISIBLE_CARDS : VISIBLE_LIST;
      if (scrollOffset + vis > libraryItemCount()) { scrollOffset = libraryItemCount() - vis; if (scrollOffset < 0) scrollOffset = 0; }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_PICTURES: {
      if (picFiles.empty()) break;
      int visible = VISIBLE_LIST;
      int prev = picSel;
      picSel += visible;
      if (picSel >= (int)picFiles.size()) picSel = (int)picFiles.size() - 1;
      if (picSel == prev) return;
      picScroll = picSel;
      if (picScroll + visible > (int)picFiles.size()) { picScroll = (int)picFiles.size() - visible; if (picScroll < 0) picScroll = 0; }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_SETTINGS:
    {
      int prev = settingsSel;
      settingsSel += 6;
      if (settingsSel >= settingsCount()) settingsSel = settingsCount() - 1;
      if (settingsSel == prev) return;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_SUBMENU:
      if (subMenuKind == SUB_TOC) {
        int prev = tocSel;
        tocSel += 5;
        if (tocSel >= subMenuCount()) tocSel = subMenuCount() - 1;
        if (tocSel == prev) return;
      } else {
        int prev = subSel;
        subSel += 5;
        if (subSel >= subMenuCount()) subSel = subMenuCount() - 1;
        if (subSel == prev) return;
      }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_SUBSUB:
    {
      int prev = subSubSel;
      subSubSel += prefItemCount(prefItem);
      if (subSubSel >= prefItemCount(prefItem)) subSubSel = prefItemCount(prefItem) - 1;
      if (subSubSel == prev) return;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_READING:
      if (quickJumpActive) {
        // 快速翻页模式: 长按也按步长跳
        uint32_t target = book.currentPage + QUICK_STEPS[quickStepIdx];
        if (target >= book.totalPages) target = book.totalPages - 1;
        quickJumpTo(target);
      } else {
        uiState = UI_QUICK_JUMP;
        subSel = 0;
        navStepCount = 0;
        refreshScreen(true);
      }
      break;
    case UI_WORD_LIBRARY: {
      if (wordBooks.empty()) break;
      int prev = wordSel;
      wordSel += VISIBLE_LIST;
      if (wordSel >= (int)wordBooks.size()) wordSel = (int)wordBooks.size() - 1;
      if (wordSel == prev) return;
      wordScroll = wordSel;
      if (wordScroll + VISIBLE_LIST > (int)wordBooks.size()) { wordScroll = (int)wordBooks.size() - VISIBLE_LIST; if (wordScroll < 0) wordScroll = 0; }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_WORD_READING:
      if (jumpActive) jumpActive = false;
      if (wordDictate) {
        // 背诵模式: 长按翻一页
        if (wordPos < wordTotal - 1) { wordPos++; wordRevealed = false; navStepCount++; displayWordPage(shouldFullRefresh()); }
      } else {
        // 普通模式: 长按进入"跳转至" (仅按字母顺序排序下有效)
        if (wordSort == 1) {
          jumpFirstLevel = true; jumpLo = 0; jumpHi = 25;
          uiState = UI_WORD_JUMP;
          navStepCount = 0;
          refreshScreen(true);
        } else {
          showStatus("跳转至仅在按字母顺序排序下可用");
          refreshScreen(true);
        }
      }
      break;
    case UI_WORD_SETTINGS:
      if (wordSubKind != 0) wordSubSel = wordSubCount() - 1;
      else { wordSetSel += 5; if (wordSetSel >= wordSetCount()) wordSetSel = wordSetCount() - 1; }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_WORD_REVIEW: {
      int perPage = 6;
      int pages = ((int)wordTotal + perPage - 1) / perPage;
      if (pages < 1) pages = 1;
      if (wordReviewPage < pages - 1) { wordReviewPage++; navStepCount++; refreshScreen(shouldFullRefresh()); }
      break;
    }
    default: break;
  }
}

// MID 短按
void handleTouchMi() {
  switch (uiState) {
    case UI_HOME: {
      // 主界面: MID进入选中功能
      switch (homeSel) {
        case 0: {  // 阅读 → 书库
          if (sdFileMoveRunning) { showStatus("正在整理文件…"); refreshScreen(true); break; }
          if (books.empty()) {
            bool needPower = !sdPowerEnabled;
            if (needPower) sdPowerOn("扫描书库");
            if (sdPowerEnabled) {
              scanBooks();
              if (needPower) sdPowerOff("书库扫描完成");
            }
          }
          uiState = UI_LIBRARY;
          navStepCount = 0;
          lastInteraction = millis();
          refreshScreen(true);
          break;
        }
        case 1: {  // 图库 → 图片浏览
          if (sdFileMoveRunning) { showStatus("正在整理文件…"); refreshScreen(true); break; }
          bool needPower = !sdPowerEnabled;
          if (needPower) sdPowerOn("扫描图库");
          bool has = false;
          if (sdPowerEnabled) {
            has = scanPictures();
            if (needPower) sdPowerOff("图库扫描完成");
          }
          if (has) {
            picSel = 0;
            picScroll = 0;
            uiState = UI_PICTURES;
            navStepCount = 0;
            refreshScreen(true);
          } else {
            showStatus(needPower ? "SD卡不可用" : "未找到图片");
            refreshScreen(true);
          }
          break;
        }
        case 2: {  // 单词 → 词库
          if (sdFileMoveRunning) { showStatus("正在整理文件…"); refreshScreen(true); break; }
          bool needPower = !sdPowerEnabled;
          if (needPower) sdPowerOn("扫描词库");
          bool has = false;
          if (sdPowerEnabled) {
            has = scanWordBooks();
            if (needPower) sdPowerOff("词库扫描完成");
          }
          if (has) {
            wordSel = 0;
            wordScroll = 0;
            uiState = UI_WORD_LIBRARY;
            navStepCount = 0;
            // 记录本次进入时间 (催学习彩蛋计时, EEPROM持久)
            Time t = readRtcTime();
            if (t.yr >= 2024 && t.yr <= 2099) {
              wordLastVisit = (uint32_t)ymdToDays(t.yr, t.mon, t.date) * 1440 + t.hr * 60 + t.min;
              EEPROM.put(EEPROM_WORD_LASTVISIT_ADDR, wordLastVisit);
              EEPROM.commit();
            }
            wordNag[0] = '\0';   // 已进入, 关闭催学习
            lastInteraction = millis();
            refreshScreen(true);
          } else {
            showStatus(needPower ? "SD卡不可用" : "未找到词库");
            refreshScreen(true);
          }
          break;
        }
        case 3:   // 天气 (未实现)
        case 4:   // 游戏 (未实现)
          showStatus("功能开发中");
          refreshScreen(true);
          break;
        case 5:   // 设置
          uiState = UI_SETTINGS;
          settingsSel = 0;
          settingsScroll = 0;
          navStepCount = 0;
          refreshScreen(true);
          break;
      }
      break;
    }
    case UI_LIBRARY: {
      // 打开选中书籍 (书库与图库解耦, 无图片入口)
      if (books.empty()) return;
      if (selectedIndex >= (int)books.size()) break;
      String fn = books[selectedIndex].filename;
      if (openBook(fn)) {
        if (uiState != UI_INDEXING) {
          // 索引已存在, 同步完成
          uiState = UI_READING;
          navStepCount = 0;
          lastInteraction = millis();
          displayReadingPage(true);
        }
        // 异步构建中: openBook 已切换到进度页, 完成后由 loop 接管
      } else {
        showStatus("打开失败");
        refreshScreen(true);
      }
      break;
    }
    case UI_SETTINGS: {
      int e = mapEntry(settingsSel);
      switch (e) {
        case SET_ANGLE:
          subMenuKind = SUB_ANGLE; subSel = rotationInverted ? 1 : 0;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_SCREEN_OFF:
          subMenuKind = SUB_SCREEN_OFF; subSel = screenOffIdx;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_SLEEP:
          subMenuKind = SUB_SLEEP; subSel = sleepIdx;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_REFRESH:
          subMenuKind = SUB_REFRESH; subSel = refreshIdx;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_LIBRARYSTYLE:
          subMenuKind = SUB_LIBRARYSTYLE; subSel = libraryStyle;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_BACK_LIBRARY:
          // 关闭设置返回书库
          uiState = UI_LIBRARY;
          navStepCount = 0;
          refreshScreen(true);
          break;
        case SET_DELETE_BOOK: {
          // 删除本书: 先取目标名, 进入 UP→DN 确认序列 (loop 驱动, 不阻塞触摸)
          if (bookOpen) {
            deleteConfirmName = String(book.filename);
          } else {
            if (selectedIndex < 0 || selectedIndex >= (int)books.size()) break;
            deleteConfirmName = String(books[selectedIndex].filename);
          }
          showStatus("请按顺序按下UP-DN来确认");
          deleteConfirmPending = true;
          deleteConfirmGotUP = false;
          deleteConfirmDeadline = millis() + 10000UL;
          break;
        }
        case SET_SYNC_TIME: {
          // 通过本地保存的WiFi凭据连接, 同步NTP时间到DS1302 RTC
          Serial.println("时间同步: 开始");
          lastInteraction = millis();   // 阻塞联网: 重置空闲计时, 防EPD断电/休眠
          lastBatteryDraw = millis();
          showStatus("正在连接WiFi…");
          loadWiFiCredentials();
          bool ok = false;
          if (wifiCredCount > 0 && connectSavedWifi("设置页手动同步")) {
            showStatus("正在同步NTP…");
            ok = syncTimeFromNTP();
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
          }
          if (ok) {
            showStatus("时间同步成功");
            Serial.println("时间同步成功");
          } else {
            showStatus(wifiCredCount > 0 ? "时间同步失败" : "未保存WiFi凭据");
            Serial.println(wifiCredCount > 0 ? "时间同步失败" : "未保存WiFi凭据");
          }
          delay(1500);   // 短暂展示结果后返回设置页
          uiState = UI_SETTINGS;
          refreshScreen(true);
          break;
        }
        case SET_OTA_CHECK: {
          // 手动检查更新: 无视12小时节流, 立即联网检查
          if (otaDownloading || indexRunning || indexFinished || uiState == UI_OTA_PUSH) {
            showStatus("系统忙, 请稍后再试");
            refreshScreen(true);
            break;
          }
          // 阻塞操作期间不响应按键: 前后重置空闲计时, 防止结果页一显示就被EPD断电/休眠
          lastInteraction = millis();
          lastBatteryDraw = millis();
          showStatus("正在连接WiFi…");
          loadWiFiCredentials();
          bool found = false;
          if (wifiCredCount > 0 && connectSavedWifi("设置页手动检查更新", 5)) {   // 只试最近5个凭据, 避免最坏75秒
            showStatus("正在检查更新…");
            found = otaCheckForUpdate();
            WiFi.disconnect(true);
            WiFi.mode(WIFI_OFF);
          }
          lastInteraction = millis();   // 结果页显示前再次重置休眠计时
          lastBatteryDraw = millis();
          if (found) {
            // 发现新版本: 弹出更新提示 (无视"暂不更新"24h窗口, 用户主动检查)
            Serial.printf("[ota] 手动检查发现新版本 %s\n", otaNewVersion);
            uiState = UI_OTA_PROMPT;
            otaSel = 0;
            refreshScreen(true);
          } else {
            showStatus(wifiCredCount > 0 ? "未发现新版本" : "未保存WiFi凭据");
            Serial.println(wifiCredCount > 0 ? "未发现新版本" : "未保存WiFi凭据");
            delay(1500);   // 短暂展示结果后返回设置页
            uiState = UI_SETTINGS;
            refreshScreen(true);
          }
          break;
        }
        case SET_ABOUT: {
          // 关于本机: 读取SD容量后显示 (读完即断电)
          aboutSdTotal = 0;
          aboutSdUsed = 0;
          if (sdPowerEnabled || digitalRead(SD_CD) == LOW) {
            bool need = !sdPowerEnabled;
            if (need) sdPowerOn("读取SD容量");
            if (sdPowerEnabled) {
              aboutSdTotal = SD_MMC.cardSize();
              aboutSdUsed = SD_MMC.usedBytes();
              if (need) sdPowerOff("SD容量读取完成");
            }
          }
          uiState = UI_ABOUT;
          navStepCount = 0;
          refreshScreen(true);
          break;
        }
        case SET_IMPORT:
          // 导入文件: 开启局域网网页推送服务
          importStart();
          break;
        case SET_QUICKPAGE:
          subMenuKind = SUB_QUICKPAGE; subSel = quickStepIdx;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_TOC:
          subMenuKind = SUB_TOC;
          tocSel = 0;
          for (size_t i = 0; i < chapters.size(); i++) {
            if (chapters[i].page <= book.currentPage) tocSel = i;
            else break;
          }
          tocScroll = 0;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_REBUILD:
          subMenuKind = SUB_REBUILD; subSel = 0;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_FONTSIZE:
          subMenuKind = SUB_FONTSIZE; subSel = fontSizeIdx;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_FONTFAMILY:
          subMenuKind = SUB_FONTFAMILY; subSel = fontFamilyIdx;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_PREFS:
          subMenuKind = SUB_PREFS; subSel = 0;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_SLEEPDISPLAY:
          subMenuKind = SUB_SLEEPDISPLAY; subSel = (sleepDisplayMode > 3) ? 3 : sleepDisplayMode;
          uiState = UI_SUBMENU; navStepCount++; refreshScreen(shouldFullRefresh()); break;
        case SET_MANUAL_SLEEP:
          enterClockMode(); break;
        case SET_EXIT:
          // 退出 = 回到主界面 (阅读模式先关闭书籍保存进度)
          saveSettings();
          if (bookOpen) closeBook();
          reorderLibrary();
          uiState = UI_HOME;
          navStepCount = 0;
          refreshScreen(true);
          break;
        case SET_HOME:
          // 退回到主界面 (所有快捷设置均含此项)
          saveSettings();
          if (bookOpen) {
            closeBook();
            reorderLibrary();
          }
          uiState = UI_HOME;
          navStepCount = 0;
          refreshScreen(true);
          break;
        case SET_CLOSE:
          saveSettings();
          if (bookOpen) {
            if (layoutDirty) {
              // 排版已变更: 异步重建索引(进度页), 完成后自动回阅读
              startLayoutRebuild();
            } else {
              uiState = UI_READING;
              displayReadingPage(true);
            }
          } else {
            uiState = UI_LIBRARY;
            refreshScreen(true);
          }
          break;
      }
      break;
    }
    case UI_SUBMENU: {
      if (subMenuKind == SUB_TOC) {
        // 目录: 跳转章节
        if ((int)chapters.size() > 0 && tocSel < (int)chapters.size()) {
          uint32_t target = chapters[tocSel].page;
          if (target >= book.totalPages) target = book.totalPages - 1;
          book.currentPage = target;
          showStatus("加载中…");
          rebuildWindow(book.currentPage);
          if (sdFailDuringReading) { enterSdFailPrompt(); break; }   // SD故障: 提示重置
          saveProgressRtc();
          saveProgressEeprom();
          saveProgressSpiffs();
          uiState = UI_READING;
          displayReadingPage(true);
        }
        break;
      }
      if (subMenuKind == SUB_REBUILD) {
        if (subSel == 0) {
          // 重建缓存
          showStatus("加载中…");
          rebuildWindow(book.currentPage);
          uiState = UI_READING;
          displayReadingPage(true);
        } else {
          // 重建整部书籍: 确认序列
          showStatus("请按顺序按下UP-DN来确认");
          bool gotUP = false;
          unsigned long seqStart = millis();
          while (millis() - seqStart < 10000) {
            if (BTNUP && !gotUP) { gotUP = true; BTNUP = false; }
            else if (BTNDN && gotUP) {
              // 确认: 删除索引 + 清进度 + 重建
              BTNDN = false;
              bool needPower = !sdPowerEnabled;
              if (needPower) sdPowerOn();
              if (sdPowerEnabled) {
                // 删除当前布局索引 + 旧格式索引 + 缓存校验文件, 清进度, 重建
                char idxName[48];
                makeIndexName(idxName, sizeof(idxName));
                if (SD_MMC.exists(idxName)) SD_MMC.remove(idxName);
                char sysName[64];
                snprintf(sysName, sizeof(sysName), "%s%s", idxName, SYSTEM_DATA_SUFFIX);
                if (SD_MMC.exists(sysName)) SD_MMC.remove(sysName);
                char oldIdx[32];
                snprintf(oldIdx, sizeof(oldIdx), INDEX_DIR "/%08x.idx", book.fingerprint);
                if (SD_MMC.exists(oldIdx)) SD_MMC.remove(oldIdx);
                if (SD_MMC.exists(LAST_PAGE_FILE)) SD_MMC.remove(LAST_PAGE_FILE);
                if (needPower) sdPowerOff();
              }
              rtc.writeRamBulk((const uint8_t*)"\0\0\0\0\0\0\0\0", 8);
              EEPROM.put(EEPROM_PAGE_ADDR, (uint32_t)0);
              EEPROM.put(EEPROM_BOOKFINGER_ADDR, (uint32_t)0);
              EEPROM.commit();
              showStatus("构建索引…");
              bool needPower2 = !sdPowerEnabled;
              if (needPower2) sdPowerOn();
              if (sdPowerEnabled) {
                book.currentPage = 0;
                if (startIndexBuild(String(book.filename), 0)) {
                  // 双核异步重建: 进度页 + Core0任务, loop 收尾进入阅读
                  pendingOpenPage = 0;
                  uiState = UI_INDEXING;
                  display.setFullWindow();
                  display.firstPage();
                  do {
                    display.fillScreen(GxEPD_WHITE);
                    u8g2Fonts.setFontMode(1);
                    u8g2Fonts.setForegroundColor(GxEPD_BLACK);
                    u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
                    drawIndexing();
                  } while (display.nextPage());
                  display.setFullWindow();
                  if (xTaskCreatePinnedToCore(indexBuildTask, "idxBuild", 8192, nullptr, 1, &indexTaskHandle, 0) != pdPASS) {
                    indexTaskHandle = nullptr;
                    Serial.println("索引任务创建失败, 单核分片构建");
                  }
                  return;   // 构建完成后由 loop 的 finishOpenBook 收尾
                }
                rebuildWindow(0);
                if (needPower2) sdPowerOff();
              }
              uiState = UI_READING;
              displayReadingPage(true);
              return;
            }
            delay(10);
          }
          // 超时取消
          uiState = UI_SUBMENU;
          subMenuKind = SUB_REBUILD;
          refreshScreen(true);
        }
        break;
      }
      if (subMenuKind == SUB_PREFS) {
        if (subSel == 0) { prefItem = PREF_INDENT; subSubSel = prefIndent ? 0 : 1; uiState = UI_SUBSUB; navStepCount++; refreshScreen(shouldFullRefresh()); }
        else if (subSel == 1) { prefItem = PREF_PAGENUM; subSubSel = prefPageNum ? 0 : 1; uiState = UI_SUBSUB; navStepCount++; refreshScreen(shouldFullRefresh()); }
        else if (subSel == 2) { prefItem = PREF_TOPBAR; subSubSel = prefTopBar; uiState = UI_SUBSUB; navStepCount++; refreshScreen(shouldFullRefresh()); }
        else {
          // 返回设置主页: 不立即重建, 待"关闭便捷设置"或长按MID退出时统一重建
          uiState = UI_SETTINGS;
          navStepCount++;
          refreshScreen(shouldFullRefresh());
        }
        break;
      }
      // 普通子菜单确认
      switch (subMenuKind) {
        case SUB_ANGLE:
          rotationInverted = (subSel == 1); break;
        case SUB_SCREEN_OFF:
          screenOffIdx = subSel; break;
        case SUB_SLEEP:
          sleepIdx = subSel; break;
        case SUB_REFRESH:
          refreshIdx = subSel; break;
        case SUB_LIBRARYSTYLE:
          libraryStyle = subSel; break;
        case SUB_QUICKPAGE:
          quickStepIdx = subSel;
          // 确认后直接进入快速翻页跳转
          uiState = UI_READING;
          quickJumpActive = true;
          navStepCount = 0;
          sdPowerOn();
          displayReadingPageEx_readCurrent();
          return;
        case SUB_FONTSIZE:
          if (fontSizeIdx != subSel) { fontSizeIdx = subSel; layoutDirty = true; rebuildAsciiWidths(); }
          break;
        case SUB_FONTFAMILY:
          if (fontFamilyIdx != subSel) { fontFamilyIdx = subSel; layoutDirty = true; }
          break;
        case SUB_PICMODE:
          if (subSel == 0) {
            // 算法
            subMenuKind = SUB_PICALGO;
            subSel = (picMode > 3) ? 0 : picMode;
            uiState = UI_SUBMENU;
            navStepCount++;
            refreshScreen(shouldFullRefresh());
            return;
          }
          if (subSel == 1) {
            // 差异化对比
            static const int cs[] = { 25, 50, 100, 150, 175, 200 };
            subMenuKind = SUB_PICCONTRAST;
            subSel = 0;
            for (int i = 0; i < 6; i++) if (picContrast == cs[i]) subSel = i;
            uiState = UI_SUBMENU;
            navStepCount++;
            refreshScreen(shouldFullRefresh());
            return;
          }
          if (subSel == 2) {
            // 设为封面: 记录当前选中图片为休眠封面, 并立即触发SPIFFS缓存同步
            if (!picFiles.empty()) {
              bool needPower = !sdPowerEnabled;
              if (needPower) sdPowerOn("保存封面设置");
              if (sdPowerEnabled) {
                if (!SD_MMC.exists(INDEX_DIR)) SD_MMC.mkdir(INDEX_DIR);
                File cf = SD_MMC.open(COVER_FILE, FILE_WRITE);
                if (cf) { cf.print(picFiles[picSel]); cf.close(); }
                coverName = picFiles[picSel];
                coverCacheEnsure();   // 新封面 → 后台复制到SPIFFS缓存
                if (needPower) sdPowerOff("封面设置保存完成");
              }
            }
            uiState = UI_PICTURES;
            refreshScreen(true);
            return;
          }
          if (subSel == 3) {
            // 退回到主界面 (图库与书库解耦, 不提供返回书库)
            uiState = UI_HOME;
            navStepCount = 0;
            refreshScreen(true);
            return;
          }
          break;
        case SUB_PICALGO:
          picMode = (subSel > 3) ? 0 : subSel; break;
        case SUB_PICDENSITY: {
          static const int ds[] = { 25, 50, 75, 100, 125 };
          picDensity = (subSel < 5) ? ds[subSel] : 100;
          break;
        }
        case SUB_PICCONTRAST: {
          static const int cs[] = { 25, 50, 100, 150, 175, 200 };
          picContrast = (subSel < 6) ? cs[subSel] : 100;
          break;
        }
        case SUB_SLEEPDISPLAY:
          sleepDisplayMode = (subSel > 3) ? 3 : subSel; break;
        default: break;
      }
      saveSettings();
      lastInteraction = millis();
      // 便捷设置: 层级切换不再每次全刷, 计操作数到档位才全刷 (与主界面一致)。
      // 例外: 屏幕角度切换后必须全刷 (整屏方向变化); 图片相关确认后回图片列表也全刷。
      bool fullNow = (subMenuKind == SUB_ANGLE);
      switch (subMenuKind) {
        case SUB_PICMODE: case SUB_PICALGO: case SUB_PICDENSITY: case SUB_PICCONTRAST:
          uiState = UI_PICTURES; fullNow = true; break;
        default: uiState = UI_SETTINGS; break;
      }
      if (fullNow) { navStepCount = 0; refreshScreen(true); }
      else { navStepCount++; refreshScreen(shouldFullRefresh()); }
      break;
    }
    case UI_SUBSUB: {
      switch (prefItem) {
        case PREF_INDENT:
          if (prefIndent != (subSubSel == 0)) { prefIndent = (subSubSel == 0); layoutDirty = true; }
          break;
        case PREF_PAGENUM:
          prefPageNum = (subSubSel == 0);
          break;
        case PREF_TOPBAR:
          prefTopBar = subSubSel;
          break;
      }
      saveSettings();
      uiState = UI_SUBMENU;
      subMenuKind = SUB_PREFS;
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    }
    case UI_QUICK_JUMP:
      if (subSel == 0) {
        // 快速翻页: 先选步长
        uiState = UI_QUICK_PAGE;
        quickJumpActive = false;
        subSel = quickStepIdx;
        refreshScreen(true);
      } else if (subSel == 1) {
        // 目录
        subMenuKind = SUB_TOC;
        tocSel = 0;
        for (size_t i = 0; i < chapters.size(); i++) {
          if (chapters[i].page <= book.currentPage) tocSel = i;
          else break;
        }
        tocScroll = 0;
        uiState = UI_SUBMENU;
        refreshScreen(true);
      } else if (subSel == 2) {
        // 退回到书库
        closeBook();
        reorderLibrary();
        uiState = UI_LIBRARY;
        navStepCount = 0;
        refreshScreen(true);
      } else {
        uiState = UI_READING;
        refreshScreen(true);
      }
      break;
    case UI_QUICK_PAGE:
      if (!quickJumpActive) {
        // 步长确认 → 进入跳转阶段
        quickStepIdx = subSel;
        quickJumpActive = true;
        navStepCount = 0;
        sdPowerOn();   // 快速翻页期间SD不掉电
        uiState = UI_READING;
        displayReadingPageEx_readCurrent();
      } else {
        // MID: 保留进度, 退出快速翻页
        quickJumpActive = false;
        navStepCount = 0;
        // 当前页可能在窗口外, 重建窗口 (重建期间SD本已上电, 顺带写SD进度)
        if (!(cacheValid && book.currentPage >= cacheStart && book.currentPage <= cacheEnd)) {
          showStatus("加载中…");
          rebuildWindow(book.currentPage);
          if (sdFailDuringReading) { enterSdFailPrompt(); return; }   // SD故障: 提示重置
        }
        sdPowerOff("快速翻页退出");
        saveProgressRtc();      // 每100页写RTCRAM
        saveProgressEeprom();   // 每100次翻页写EEPROM
        saveProgressSpiffs();   // 每50页写SPIFFS页码表
        uiState = UI_READING;
        displayReadingPage(true);
      }
      break;
    case UI_PICTURES:
      // 打开选中图片
      if (picFiles.empty()) break;
      showStatus("加载图片…");
      if (showPicture(picSel)) {
        uiState = UI_PIC_VIEW;
        navStepCount = 0;
        lastInteraction = millis();
      } else {
        uiState = UI_PICTURES;
        refreshScreen(true);
      }
      break;
    case UI_PIC_VIEW:
      // 短按MID: 全刷当前图, 减少残影
      navStepCount = 0;
      picDisplayOut();
      break;
    case UI_WORD_LIBRARY: {
      if (wordBooks.empty()) return;
      if (wordSel >= (int)wordBooks.size()) break;
      if (wordBooks[wordSel].totalWords == 0) { showStatus("词库文件损坏"); refreshScreen(true); break; }
      if (openWordBook(String(wordBooks[wordSel].filename), false)) {
        uiState = UI_WORD_READING;
        navStepCount = 0;
        lastInteraction = millis();
        refreshScreen(true);
      } else {
        showStatus("打开失败");
        refreshScreen(true);
      }
      break;
    }
    case UI_WORD_READING:
      if (jumpActive) {
        // 跳转预览: 短按MID = 保留此页面
        jumpActive = false;
        navStepCount = 0;
        refreshScreen(true);
      } else if (wordDictate) {
        // 背诵模式: 短按MID = 暂时露出单词 + 标注待掌握
        wordRevealed = !wordRevealed;
        uint32_t idx = wordOrder[wordPos];
        if (wordRevealed && wordWeakNew && !wordWeakNew[idx])
          wordWeakNew[idx] = 1;
        navStepCount = 0;
        refreshScreen(true);
      } else {
        // 普通模式: 短按MID = 全刷当前词
        navStepCount = 0;
        refreshScreen(true);
      }
      break;
    case UI_WORD_JUMP:
      wordJumpSelect(1);   // MID = 中块
      break;
    case UI_WORD_SETTINGS:
      if (wordSubKind == 0) {
        // 主列表: 进入子菜单
        if (wordSetSel == 0) { wordSubKind = 1; wordSubSel = (wordSort <= 2) ? wordSort : 0; }
        else if (wordSetSel == 1) { wordSubKind = 2; wordSubSel = 0; }
        else if (wordSetSel == 2) { wordSubKind = 3; wordSubSel = wordDictate ? 0 : 1; }
        else if (wordSetSel == 3) {
          // 返回 (单词/词库)
          wordSubKind = 0;
          if (wordSetFromRead) { uiState = UI_WORD_READING; refreshScreen(true); }
          else { uiState = UI_WORD_LIBRARY; refreshScreen(true); }
          return;
        } else if (wordSetSel == 4) {
          if (wordSetFromRead) {
            // 退出词库 → 回词库列表 (重扫刷新通关数)
            if (wordOpen) closeWordBook();
            if (sdPowerEnabled) { scanWordBooks(); sdPowerOff("退出词库"); }
            uiState = UI_WORD_LIBRARY;
            navStepCount = 0;
            refreshScreen(true);
          } else {
            // 词库页: 退回到主界面
            if (wordOpen) { closeWordBook(); sdPowerOff("退出词库"); }
            uiState = UI_HOME;
            wordInfoDirty = true;
            navStepCount = 0;
            refreshScreen(true);
          }
          return;
        } else {
          // 退回到主界面 (阅读页第6项)
          if (wordOpen) { closeWordBook(); sdPowerOff("退出词库"); }
          uiState = UI_HOME;
          wordInfoDirty = true;
          navStepCount = 0;
          refreshScreen(true);
          return;
        }
        navStepCount++;
        refreshScreen(shouldFullRefresh());
        break;
      }
      // ---- 子菜单确认 ----
      if (wordSubKind == 1) {
        // 排序: 文件顺序/字母顺序/乱序
        wordSort = (uint8_t)(wordSubSel > 2 ? 0 : wordSubSel);
        EEPROM.write(EEPROM_WORD_SORT_ADDR, wordSort);
        EEPROM.commit();
        if (wordOpen) wordReapplySort();
        wordSubKind = 0;
      } else if (wordSubKind == 2) {
        // 开始学习: 开 = 设为正背诵词库 (同时仅能一本书, 类似图片"设为封面")
        String target = wordSetFromRead ? wordFileName
                          : ((wordSel < (int)wordBooks.size()) ? String(wordBooks[wordSel].filename) : "");
        if (wordSubSel == 0) {
          if (target.length() > 0) {
            bool needPower = !sdPowerEnabled;
            if (needPower) sdPowerOn("保存学习设置");
            if (sdPowerEnabled) {
              if (!SD_MMC.exists(WORD_DIR)) SD_MMC.mkdir(WORD_DIR);
              File cf = SD_MMC.open(WORD_ACTIVE_FILE, FILE_WRITE);
              if (cf) { cf.print(target); cf.close(); }
              if (needPower) sdPowerOff("学习设置已保存");
              strncpy(wordActiveName, target.c_str(), FILENAME_MAX_LEN - 1);
              wordActiveName[FILENAME_MAX_LEN - 1] = '\0';
              wordInfoDirty = true;
            }
          }
        } else {
          if (SD_MMC.exists(WORD_ACTIVE_FILE)) SD_MMC.remove(WORD_ACTIVE_FILE);
          wordActiveName[0] = '\0';
          wordActiveMastered = 0; wordActiveTotal = 0;
          wordInfoDirty = true;
        }
        wordSubKind = 0;
      } else if (wordSubKind == 3) {
        // 背诵模式
        if (wordSubSel == 0) {
          // 开: 未打开词库则先打开该词库, 自动跳到第一词
          if (!wordOpen) {
            String target = (wordSel < (int)wordBooks.size()) ? String(wordBooks[wordSel].filename) : "";
            if (target.length() > 0 && openWordBook(target, true)) {
              wordInfoDirty = true;
              uiState = UI_WORD_READING;
              navStepCount = 0;
              displayWordPage(true);
              return;
            }
          } else {
            wordDictate = true;
            wordPos = 0;
            wordRevealed = false;
            memset(wordWeakNew, 0, wordTotal);
            uiState = UI_WORD_READING;
            navStepCount = 0;
            displayWordPage(true);
            return;
          }
        } else {
          wordDictate = false;
        }
        wordSubKind = 0;
      }
      navStepCount++;
      refreshScreen(shouldFullRefresh());
      break;
    case UI_WORD_REVIEW:
      // 核对完毕: 退出背诵并写入待掌握文件
      wordFinishDictate();
      uiState = UI_WORD_READING;
      navStepCount = 0;
      displayWordPage(true);
      break;
    // ===== OTA: 更新提示按钮确认 =====
    case UI_OTA_PROMPT:
      if (otaSel == 0) {
        // 现在更新 → 联网下载 + 进度刷新 (双核)
        otaStartDownload();
      } else if (otaSel == 1) {
        // 通过手机推送 → 局域网接收网页推送的固件
        otaStartPush();
      } else if (otaSel == 2) {
        // 暂不更新 → 记录时间, 24小时内不再弹更新窗口
        uint32_t now = nowMinutes();
        if (now > 0) {
          EEPROM.put(EEPROM_OTA_DEFER_TIME_ADDR, now);
          EEPROM.commit();
          Serial.printf("[ota] 暂不更新, 24小时内不再提示 (defer=%u)\n", (unsigned)now);
        }
        uiState = UI_HOME;
        homeSel = 0;
        navStepCount = 0;
        refreshScreen(true);
      } else {
        // 跳过该版本 → 记录并回主界面 (以后不再提示此版本)
        otaWriteSkip(otaNewVersion);
        uiState = UI_HOME;
        homeSel = 0;
        navStepCount = 0;
        refreshScreen(true);
      }
      break;
    case UI_OTA_RESULT:
      // 更新成功/失败弹窗: MID 关闭返回主界面
      uiState = UI_HOME;
      homeSel = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_IMPORT:
      // 导入页短按MID: 无操作 (接收期间防误触; 退出用长按)
      break;
    case UI_ABOUT:
      // 关于本机: MID 返回设置页
      uiState = UI_SETTINGS;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_OTA_FAIL:
      // 更新失败报错弹窗: 重新尝试 / 退出更新
      if (otaFailSel == 0) {
        // 重新尝试 → 重新走联网下载流程
        otaStartDownload();
      } else {
        // 退出更新 → 回主界面 (WiFi已断开)
        otaDownloading = false;
        uiState = UI_HOME;
        homeSel = 0;
        navStepCount = 0;
        refreshScreen(true);
      }
      break;
    case UI_WIFI_PROMPT:
      // WiFi定期提示弹窗: 连接Wi-Fi / 不连接Wi-Fi / 下次开机时提示我
      if (wifiPromptSel == 0) {
        // 连接Wi-Fi → 手机配网流程 (AP门户)
        uiState = UI_NTP;
        startConfigPortal();
      } else if (wifiPromptSel == 1) {
        // 不连接Wi-Fi → 记录提示日, 5天后再提示
        wifiPromptRecordDay();
        uiState = UI_HOME;
        homeSel = 0;
        navStepCount = 0;
        refreshScreen(true);
      } else {
        // 下次开机时提示我
        EEPROM.write(EEPROM_WIFI_PROMPT_NEXT_ADDR, 1);
        EEPROM.commit();
        uiState = UI_HOME;
        homeSel = 0;
        navStepCount = 0;
        refreshScreen(true);
      }
      break;
    case UI_READING:
      if (quickJumpActive) {
        // 快速翻页模式: MID = 保留进度并退出
        quickJumpActive = false;
        navStepCount = 0;
        if (!(cacheValid && book.currentPage >= cacheStart && book.currentPage <= cacheEnd)) {
          showStatus("加载中…");
          rebuildWindow(book.currentPage);
          if (sdFailDuringReading) { enterSdFailPrompt(); return; }   // SD故障: 提示重置
        }
        sdPowerOff("快速翻页退出");
        saveProgressRtc();      // 每100页写RTCRAM
        saveProgressEeprom();   // 每100次翻页写EEPROM
        saveProgressSpiffs();   // 每50页写SPIFFS页码表
        displayReadingPage(true);
      } else {
        // 短按MID: 全刷当前页, 减少残影 (快速跳转菜单由长按UP/DN进入)
        navStepCount = 0;
        displayReadingPage(true);
      }
      break;
    default: break;
  }
}

// 以当前页全刷显示 (快速翻页进入/步长确认用)
void displayReadingPageEx_readCurrent() {
  CachedPage pg;
  bool ok = false;
  if (cacheValid && book.currentPage >= cacheStart && book.currentPage <= cacheEnd) {
    pg = pageCache[book.currentPage - cacheStart];
    ok = pg.lineCount > 0;
  } else {
    if (sdFailDuringReading || !sdPowerEnabled) {
      markReadingSdFail();
      enterSdFailPrompt();
      return;
    }
    if (!sdPowerEnabled) sdPowerOn();
    ok = readPageFromSD(book.currentPage, pg);
    if (!ok) {
      markReadingSdFail();
      enterSdFailPrompt();
      return;
    }
  }
  display.setFullWindow();
  display.firstPage();
  do {
    display.fillScreen(GxEPD_WHITE);
    u8g2Fonts.setFontMode(1);
    u8g2Fonts.setFontDirection(0);
    updateChargeStatus();
    drawReadingContent(pg, ok);
    drawReadingBottom(true);
  } while (display.nextPage());
  display.setFullWindow();
}

// 长按 MID
void handleTouchMiLong() {
  switch (uiState) {
    case UI_HOME:
      // 主界面长按MID: 进入便捷设置
      uiState = UI_SETTINGS;
      settingsSel = 0;
      settingsScroll = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_LIBRARY:
      uiState = UI_SETTINGS;
      settingsSel = 0;
      settingsScroll = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_SETTINGS:
      // 退出设置页; 排版已变更则异步重建索引(进度页), 完成后自动回阅读
      if (bookOpen) {
        if (layoutDirty) {
          startLayoutRebuild();
        } else {
          uiState = UI_READING;
          displayReadingPage(true);
        }
      } else {
        uiState = UI_LIBRARY;
        refreshScreen(true);
      }
      break;
    case UI_SUBMENU:
      if (subMenuKind == SUB_TOC) { uiState = UI_READING; refreshScreen(true); }
      else if (subMenuKind == SUB_PICMODE || subMenuKind == SUB_PICALGO ||
               subMenuKind == SUB_PICDENSITY || subMenuKind == SUB_PICCONTRAST) {
        uiState = UI_PICTURES; refreshScreen(true);
      }
      else { uiState = UI_SETTINGS; navStepCount++; refreshScreen(shouldFullRefresh()); }
      break;
    case UI_PICTURES:
      // 图片显示设置
      subMenuKind = SUB_PICMODE;
      subSel = picMode;
      uiState = UI_SUBMENU;
      refreshScreen(true);
      break;
    case UI_PIC_VIEW:
      // 长按MID退出图片查看
      picBuffersFree();   // 退出查看: 释放图片缓冲 (回列表/阅读)
      uiState = UI_PICTURES;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_READING:
      // 阅读器便捷设置
      uiState = UI_SETTINGS;
      settingsSel = 0;
      settingsScroll = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_WORD_LIBRARY:
      // 词库页长按MID: 词库便捷设置
      wordSetFromRead = false;
      wordSetSel = 0;
      wordSubKind = 0;
      uiState = UI_WORD_SETTINGS;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_WORD_READING:
      if (jumpActive) {
        // 跳转预览: 长按MID = 返回前一页面
        wordPos = jumpFromPos;
        jumpActive = false;
        navStepCount = 0;
        displayWordPage(true);
      } else if (wordDictate) {
        // 背诵模式: 长按MID退出 (防作弊: 不进入设置), 写入待掌握文件
        wordFinishDictate();
        navStepCount = 0;
        displayWordPage(true);
      } else {
        // 单词页长按MID: 便捷设置
        wordSetFromRead = true;
        wordSetSel = 0;
        wordSubKind = 0;
        uiState = UI_WORD_SETTINGS;
        navStepCount = 0;
        refreshScreen(true);
      }
      break;
    case UI_WORD_JUMP:
      // 长按MID退出查找 (不跳转, 回原位置)
      uiState = UI_WORD_READING;
      navStepCount = 0;
      displayWordPage(true);
      break;
    case UI_WORD_SETTINGS:
      if (wordSubKind != 0) {
        // 子菜单 → 返回设置主列表
        wordSubKind = 0;
        navStepCount++;
        refreshScreen(shouldFullRefresh());
      } else {
        // 退出设置: 返回词库/单词 (返回单词页时缓存可能已失效, 走取数路径)
        if (wordSetFromRead) { uiState = UI_WORD_READING; navStepCount = 0; displayWordPage(true); }
        else { uiState = UI_WORD_LIBRARY; refreshScreen(true); }
      }
      break;
    case UI_WORD_REVIEW:
      // 长按MID退出核对 (视为背诵结束)
      wordFinishDictate();
      uiState = UI_WORD_READING;
      navStepCount = 0;
      displayWordPage(true);
      break;
    case UI_QUICK_JUMP:
    case UI_QUICK_PAGE:
      if (quickJumpActive) { quickJumpActive = false; sdPowerOff(); }
      uiState = UI_READING;
      refreshScreen(true);
      break;
    // ===== OTA: 长按MID =====
    case UI_OTA_PROMPT:
      // 长按 = 暂不更新 (等同按钮2)
      uiState = UI_HOME;
      homeSel = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_OTA_PUSH:
      // 长按 = 取消推送模式, 重启回正常状态 (干净退出临时状态)
      Serial.println("[ota] 用户取消手机推送, 重启");
      ESP.restart();
      break;
    case UI_IMPORT:
      // 长按 = 退出导入服务, 返回设置页
      importStop();
      uiState = UI_SETTINGS;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_ABOUT:
      // 长按 = 返回设置页
      uiState = UI_SETTINGS;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_OTA_RESULT:
      // 长按 = 关闭弹窗返回主界面
      uiState = UI_HOME;
      homeSel = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_OTA_FAIL:
      // 长按 = 退出更新 (等同按钮2)
      otaDownloading = false;
      uiState = UI_HOME;
      homeSel = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    case UI_WIFI_PROMPT:
      // 长按 = 不连接Wi-Fi (等同选项2)
      wifiPromptRecordDay();
      uiState = UI_HOME;
      homeSel = 0;
      navStepCount = 0;
      refreshScreen(true);
      break;
    default: break;
  }
}

// ==================== 初始化 ====================
void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("Liware Electron Reader 2.9 T5D — v4");
#if defined(EPD_T5D_PANEL_VARIANT)
  Serial.printf("屏幕变体: GDEW029T5D variant %d (%s)\n", (int)EPD_T5D_PANEL_VARIANT,
                EPD_T5D_PANEL_VARIANT == 1 ? "新屏" : "老屏");
#endif

  pinMode(VCC_PIN, OUTPUT);
  digitalWrite(VCC_PIN, LOW);
  pinMode(EPD_PIN, OUTPUT);
  digitalWrite(EPD_PIN, LOW);
  pinMode(SD_CD, INPUT_PULLUP);
  pinMode(CHG_STAT_PIN, INPUT);
  pinMode(FULL_STAT_PIN, INPUT);

  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);

  EEPROM.begin(EEPROM_SIZE);
  ensureDeviceIdentity();   // 序列号(PID)/UID: 不存在则生成并一次性写入EEPROM
  spiffsReady = SPIFFS.begin(true);   // 内部暂存区 (SD不可用时的日志缓冲); 失败自动格式化
  if (!spiffsReady) Serial.println("SPIFFS挂载失败, 日志暂存仅保留在RAM");
  libraryStyle = (short)EEPROM.read(EEPROM_LIBRARY_STYLE_ADDR);
  if (libraryStyle != 0 && libraryStyle != 1) libraryStyle = 0;
  rotationInverted = (EEPROM.read(EEPROM_ROTATION_ADDR) == 1);
  screenOffIdx = EEPROM.read(EEPROM_SCREEN_OFF_ADDR);
  if (screenOffIdx >= SCREEN_OFF_COUNT) screenOffIdx = 2;
  sleepIdx = EEPROM.read(EEPROM_SLEEP_ADDR);
  if (sleepIdx >= SLEEP_COUNT) sleepIdx = 2;
  refreshIdx = EEPROM.read(EEPROM_REFRESH_ADDR);
  if (refreshIdx >= REFRESH_COUNT) refreshIdx = 2;
  loadReadingPrefs();   // 字号/字体/缩进/页码/状态栏 记忆
  wordSort = EEPROM.read(EEPROM_WORD_SORT_ADDR);
  if (wordSort > 2) wordSort = 0;
  EEPROM.get(EEPROM_WORD_LASTVISIT_ADDR, wordLastVisit);
  if (wordLastVisit == 0xFFFFFFFF || wordLastVisit > 20000000UL) wordLastVisit = 0;   // 未初始化/越界 → 无效

  epdPowerOn();
  display.setRotation(currentRotation());

  initTidelUI();   // LiwareSmartPrint 字体注册(字符缓存)
  rebuildAsciiWidths();   // 预计算ASCII宽度表 (Core0构建任务只查表, 不碰u8g2)

  // 图片浏览缓冲: 不再预分配 (约65KB) — 常驻会挤爆堆, 导致 350 页页缓存
  // 分配失败。改为按需分配: 看图/休眠封面时 picBuffersAlloc(), 阅读时释放。

  enableRtcTrickleCharge();   // 涓流充电+清halt+开写保护 (参考时钟固件, 保证走时)

  calibrateTouch();

  // ===== 深度睡眠唤醒原因分发 =====
  esp_sleep_wakeup_cause_t wakeup_reason = esp_sleep_get_wakeup_cause();
  coldBoot = (wakeup_reason == ESP_SLEEP_WAKEUP_UNDEFINED);   // 上电/复位 = 冷启动
  logWrite("[Info]", "系统启动 wake=%d cold=%d", (int)wakeup_reason, coldBoot ? 1 : 0);
  if (wakeup_reason == ESP_SLEEP_WAKEUP_TIMER) {
    // 定时唤醒: 按休眠设置刷新画面
    Serial.println("定时唤醒: 刷新休眠画面");
    epdPowerOn();
    uint32_t sleepSec;
    if (sleepDisplayMode == 3) {
      // 时钟模式: 每分钟刷新, 每5次(约5分钟)联网校准RTC
      RTC_DATA_ATTR static uint8_t wakeCount = 0;
      wakeCount++;
      if (wakeCount >= 5) {
        wakeCount = 0;
        syncTimeIfPossible();
      }
      displaySleepScreen(false);
      sleepSec = calculateSleepToMinute58(readRtcTime().sec);
    } else {
      // 非时钟模式: 无需每分钟刷新, 也无需定时同步时间 (唤醒时再校一次)
      displaySleepScreen(false);
      sleepSec = 3600;
    }
    goClockDeepSleep(sleepSec);
    return;   // 不返回 (深度睡眠中)
  }
  if (wakeup_reason == ESP_SLEEP_WAKEUP_TOUCHPAD) {
    // MID触摸唤醒: 显示休眠画面+底部解锁提示栏, loop 处理解锁序列
    Serial.println("触摸唤醒: 解锁会话");
    epdPowerOn();
    displaySleepScreen(true);   // 底部提示栏, 不再回退到时钟模式
    picBuffersFree();           // 封面已显示, 释放缓冲 (解锁恢复阅读时堆更足)
    uiState = UI_UNLOCK;
    unlockWaitUP = false;
    unlockErrors = 0;
    unlockStartTime = millis();
    lastInteraction = millis();
    lastBatteryDraw = millis();
    return;   // 交回 loop
  }

  // ===== 冷启动: 显示LOGO (上电/复位; Deepsleep唤醒不显示) =====
  if (coldBoot) {
    epdPowerOn();
    showBootLogo();
  }

  // ===== 冷启动: 联网 (NTP同步 + OTA检查) =====
  // 有保存的WiFi凭据时总是尝试联网: RTC无效则顺带同步时间,
  // 同时检查在线更新 (用户要求开机联网时检查)。
  loadWiFiCredentials();
  bool needNtp = !isRTCValid();
  bool wifiConnected = false;
  if (wifiCredCount > 0) {
    if (needNtp) showStatus("正在同步时间…");
    if (connectSavedWifi("开机联网(NTP/OTA检查)")) {
      wifiConnected = true;
      if (needNtp) syncTimeFromNTP();
      // OTA 检查: 距上次成功检查 >= 12小时 才检查 (开机检查同样受限; RTC无效/从未检查则不限制)
      if (otaCheckDue()) {
        otaFound = otaCheckForUpdate();
      } else {
        Serial.println("[ota] 距上次检查不足12小时, 本次开机跳过检查");
      }
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
    }
  }
  // ===== WiFi 未连接: 每5天弹窗提示 (不再自动进配网模式) =====
  // 弹窗选项: 连接Wi-Fi → 手机配网流程; 不连接Wi-Fi → 5天后再提示; 下次开机时提示我
  if (!wifiConnected && uiState != UI_NTP) {
    if (wifiPromptShouldShow()) {
      uiState = UI_WIFI_PROMPT;
      wifiPromptSel = 0;
      Serial.println("[wifi] 未连接WiFi, 弹出定期提示");
    }
  }

  // 扫描SD
  if (digitalRead(SD_CD) == LOW) {
    sdPowerOn("开机扫描SD卡");
    if (sdPowerEnabled) {
      ensureSdDirs();   // 新卡/缺目录时先创建全部路径
      scanBooks();
      scanPictures();   // 顺带更新封面名/图片列表 (封面缓存一致性检查用)
      sdState = SD_OK;
      // 页码文件: 换卡检测 (SPIFFS备份到SD SDFile) + 双向同步 (SD上电时机, 不额外开电)
      handlePossibleCardChange();
      syncPageEntries();
      importWiFiFromSd();   // 检测 SD \SystemFile\SDFile\WiFi.liwareSysFile 并导入
      coverCacheEnsure();   // 封面与SPIFFS缓存不一致 → 后台同步 (Core0, 不阻塞)
      logCleanupOld();   // 每周清理过期日志 (仅普通日志, ErrorData 不清理)
      // 启动根目录→/Novels /Words 整理任务 (Core0); SD保持上电, 完成后由 loop 断电+重扫
      if (!sdFileMoveStart()) sdPowerOff("开机扫描完成");
      // 注: flushPendingSdSave (补写故障期间进度) 已由 sdPowerOn 成功路径执行
    }
  } else {
    sdState = SD_MISSING;
  }

  // 开机检测: EEPROM 中仍有未保存的 书名+页码 (SD恢复写入失败/不可用)
  // → 保留补写标志, 弹窗提示"保存失败, 建议手动RST硬复位", 按MID关闭窗口
  if (uiState != UI_NTP && EEPROM.read(EEPROM_SDPEND_ADDR) == 1) {
    uiState = UI_SDFLUSHFAIL;
    logWrite("[Warning]", "开机检测到未保存进度且SD不可用, 弹出保存失败提示");
  }

  // ===== OTA 重启检测: 上次更新完成并重启 → 显示成功/失败弹窗 =====
  // (更新成功才会重启; 若重启后运行分区与更新前相同, 说明异常断电, 报失败)
  if (EEPROM.read(EEPROM_OTA_PENDING_ADDR) == 0x5A) {
    EEPROM.write(EEPROM_OTA_PENDING_ADDR, 0);
    uint8_t prev = EEPROM.read(EEPROM_OTA_PREV_ADDR);
    EEPROM.commit();
    const esp_partition_t* running = esp_ota_get_running_partition();
    uint8_t cur = running ? (uint8_t)running->subtype : 0;
    otaResultOk = (cur != prev);
    uiState = UI_OTA_RESULT;
    logWrite("[Info]", "OTA重启检测: 分区 %u -> %u, %s",
             (unsigned)prev, (unsigned)cur, otaResultOk ? "更新成功" : "更新失败");
  }

  lastInteraction = millis();
  lastBatteryDraw = millis();
  if (uiState != UI_NTP) {
    // 弹窗优先 (WiFi提示/OTA提示/OTA结果/OTA失败/保存失败提示), 不恢复原页面
    if (uiState != UI_SDFLUSHFAIL && uiState != UI_OTA_RESULT && uiState != UI_OTA_PROMPT &&
        uiState != UI_OTA_FAIL && uiState != UI_WIFI_PROMPT) {
      if (coldBoot) {
        // 冷启动: 进入主界面 (LOGO已显示)
        uiState = UI_HOME;
        homeSel = 0;
      } else {
        // 非冷启动 (如USB插入唤醒): 恢复到休眠前的页面
        restoreUiResumeState();
      }
    }
    if (otaFound && uiState == UI_HOME && otaDeferWindowPassed()) {
      // 开机联网检查发现新版本 (且不在"暂不更新"24h窗口内):
      // 优先检查SD卡根目录 firmware.bin, 若SHA256与远程一致 → 不下载不弹窗, 直接本地更新
      if (otaRemoteSha[0] && digitalRead(SD_CD) == LOW) {
        esp_task_wdt_init(60, true);   // SHA256全文件读取可能耗时数秒
        bool needSdPower = !sdPowerEnabled;
        if (needSdPower) sdPowerOn("检查SD卡固件");
        bool matched = sdPowerEnabled && otaSdFirmwareMatches();
        if (matched) {
          Serial.printf("[ota] SD卡固件与远程一致, 直接本地更新 (%s)\n", otaNewVersion);
          otaSdUpdate();   // SD保持上电 (otaSdUpdate 内部读取并写入, 完成后重启)
          return;          // 更新完成后由 otaUiTask 重启; 本函数不再返回
        }
        if (needSdPower) sdPowerOff("SD固件检查完成");
        esp_task_wdt_init(5, true);   // 恢复看门狗
      }
      // 常规: 弹出更新提示
      uiState = UI_OTA_PROMPT;
      otaSel = 0;
    }
    refreshScreen(true);
  }
}

// ==================== 主循环 ====================
void loop() {
  // ===== OTA 双核下载中: 下载在 Core1 任务, 进度局刷在 Core0 任务 =====
  // 手机推送模式下本循环同时驱动 WebServer 接收上传;
  // 其余时间仅维持看门狗, 不处理触摸/低电压休眠/SD等, 避免干扰下载;
  // 结束标志由 otaUiTask 清掉 (成功路径直接重启)
  if (otaDownloading) {
    if (uiState == UI_OTA_PUSH) server.handleClient();   // 手机推送: 处理固件上传
    esp_task_wdt_reset();
    delay(10);
    return;
  }
  // 导入文件模式: 驱动 WebServer 接收上传 (上传回调分块写入SD, Core0任务刷进度)
  if (uiState == UI_IMPORT) {
    server.handleClient();
  }
  static unsigned long lastSample = 0;

  if (millis() - lastSample >= SAMPLE_PERIOD_MS) {
    lastSample = millis();
    int pressed_count = 0;
    for (int i = 0; i < 3; i++) {
      int raw = touchRead(ch[i].pin);
      if (ch[i].filtered == 0) ch[i].filtered = (float)raw;
      else ch[i].filtered += (raw - ch[i].filtered) * EMA_ALPHA;
      bool phys_pressed = (ch[i].filtered <= ch[i].press_threshold);
      bool phys_released = (ch[i].filtered >= ch[i].release_threshold);
      // 未按下时阈值缓慢跟随基线漂移 (温度/湿度补偿), 灵敏度不会随时间失效;
      // 按住期间暂停跟随, 阈值保持不动
      if (!phys_pressed) {
        ch[i].press_threshold   += (ch[i].filtered - 1.0f - ch[i].press_threshold) * 0.0005f;
        ch[i].release_threshold += (ch[i].filtered - 0.5f - ch[i].release_threshold) * 0.0005f;
      }
      if (phys_pressed) { ch[i].press_cnt++; ch[i].release_cnt = 0; }
      else if (phys_released) { ch[i].release_cnt++; ch[i].press_cnt = 0; }
      if (phys_pressed) pressed_count++;
    }
    if (pressed_count >= 2) {
      for (int i = 0; i < 3; i++) {
        ch[i].pressed = false; ch[i].press_cnt = 0;
        ch[i].release_cnt = 0; ch[i].long_used = false;
      }
      // 多指同时按下: 长按状态视为无效, 全局长按/松开标志一并清除
      BTNUPlong = BTNDNlong = BTNMIlong = false;
      BTNUPrel = BTNDNrel = false;
    } else {
      for (int i = 0; i < 3; i++) updateChannel(i);
    }
  }

  // ===== 电池电压/充电状态刷新 (ADC+数字IO, 每500ms; 所有状态均响应) =====
  static unsigned long lastBattCheck = 0;
  if (millis() - lastBattCheck >= 500) {
    lastBattCheck = millis();
    updateChargeStatus();   // 刷新电池电压/充电状态
  }

  // ===== 低电压检测: 电池<3.4V 且未充电 → 直接休眠 (弹窗提示, 充电可唤醒) =====
  static unsigned long lastLowBatCheck = 0;
  if (batteryVoltage > 0 && batteryVoltage < 3.4 && !usbPresent &&
      uiState != UI_NTP && uiState != UI_UNLOCK && uiState != UI_INDEXING &&
      uiState != UI_IMPORT &&   // 导入服务中不低电休眠, 防上传中断
      !indexRunning && !indexFinished && !deleteConfirmPending &&
      millis() - lastLowBatCheck >= 5000) {
    lastLowBatCheck = millis();
    Serial.printf("低电压休眠: %.2fV\n", batteryVoltage);
    lowBatteryShutdown = true;
    enterClockMode();
    return;   // 不返回 (深度睡眠)
  }
  if (batteryVoltage >= 3.4) lowBatteryShutdown = false;

  // ===== SD卡故障提示页 (缓存已读完): 按下MID键断电复位 =====
  if (uiState == UI_SDFAIL) {
    if (BTNMI) {
      BTNMI = false;
      restartWithPowerCycle();
      return;   // 不返回 (esp_restart)
    }
    // 其余按键忽略, 不推进状态
    BTNUP = BTNDN = BTNMI = false;
    BTNUPlong = BTNDNlong = BTNMIlong = false;
    BTNUPrel = BTNDNrel = false;   // 长按松开标志同步清除
    delay(1);
    return;
  }

  // ===== 开机保存失败提示页 (SD仍不可用): 按MID关闭窗口 =====
  if (uiState == UI_SDFLUSHFAIL) {
    if (BTNMI) {
      BTNMI = false;
      uiState = UI_HOME;
      homeSel = 0;
      refreshScreen(true);
    }
    // 其余按键忽略
    BTNUP = BTNDN = BTNMI = false;
    BTNUPlong = BTNDNlong = BTNMIlong = false;
    BTNUPrel = BTNDNrel = false;
    delay(1);
    return;
  }

  // ===== 配网模式 =====
  if (uiState == UI_NTP) {
    dnsServer.processNextRequest();
    server.handleClient();
    if (millis() - apStartTime > CONFIG_PORTAL_TIMEOUT) {
      Serial.println("配网超时, 重启");
      esp_restart();
    }
    delay(5);
    return;
  }

  // ===== 双核索引构建: Core0 任务处理文件, 本循环(Core1)刷进度+收尾 =====
  if (indexRunning || indexFinished) {
    // 构建期间忽略触摸输入, 清空残留标志
    BTNUP = BTNDN = BTNMI = false;
    BTNUPlong = BTNDNlong = BTNMIlong = false;
    BTNUPrel = BTNDNrel = false;   // 长按松开标志同步清除

    if (indexFinished) {
      // 构建任务已完成, 收尾 (EPD/SD 都在本核, 任务已自删, 无并发)
      indexFinished = false;
      if (indexOk) {
        finishOpenBook();
      } else {
        sdPowerOff();
        uiState = UI_LIBRARY;
        lastInteraction = millis();   // 重置空闲计时
        showStatus("索引构建失败");
        refreshScreen(true);
      }
    } else {
      if (!indexTaskHandle) {
        // 任务创建失败的兜底: 本核分片构建 (理论极少)
        idxBuildChunk();
      }
      // 定期局部刷新进度条 (EPD局刷约1s; 双核下与Core0构建并行, 不拖慢构建)
      static unsigned long lastIdxDraw = 0;
      if (millis() - lastIdxDraw >= 800) {
        lastIdxDraw = millis();
        display.setPartialWindow(0, 0, SCREEN_W, SCREEN_H);
        display.firstPage();
        do {
          display.fillScreen(GxEPD_WHITE);
          u8g2Fonts.setFontMode(1);
          u8g2Fonts.setForegroundColor(GxEPD_BLACK);
          u8g2Fonts.setBackgroundColor(GxEPD_WHITE);
          drawIndexing();
        } while (display.nextPage());
        display.setFullWindow();
      }
    }
    delay(1);
    return;
  }

  // ===== 解锁会话 (MID触摸唤醒后) =====
  if (uiState == UI_UNLOCK) {
    // 无操作超时 → 回时钟模式(深度睡眠); 超时时间跟随"屏幕断电时间"设置
    if (millis() - unlockStartTime >= SCREEN_OFF_OPTIONS[screenOffIdx] * 1000UL) {
      Serial.println("解锁超时, 重新休眠");
      enterClockMode();
      return;
    }
    if (BTNUP && !unlockWaitUP) {
      BTNUP = false;
      unlockWaitUP = true;              // 序列第一步: UP
    } else if (BTNDN && unlockWaitUP) {
      // 序列正确: UP → DN → 解锁
      BTNDN = false;
      unlockWaitUP = false;
      BTNUP = BTNMI = false;
      BTNUPlong = BTNDNlong = BTNMIlong = false;
    BTNUPrel = BTNDNrel = false;   // 长按松开标志同步清除
      lastInteraction = millis();
      lastBatteryDraw = millis();
      // ===== 解锁成功 → 恢复到休眠前的页面 =====
      // 深度睡眠后DRAM已丢失, books/图片列表需重新扫描; 唤醒时校准一次时间
      syncTimeIfPossible();
      if (digitalRead(SD_CD) == LOW) {
        sdPowerOn("解锁后重扫书库/图库");
        if (sdPowerEnabled) {
          ensureSdDirs();   // 新卡/缺目录时先创建全部路径
          scanBooks();
          scanPictures();
          handlePossibleCardChange();   // 换卡检测 (唤醒后也可能换卡)
          syncPageEntries();            // 页码文件双向同步
          importWiFiFromSd();           // WiFi 凭据导入
          coverCacheEnsure();   // 封面缓存一致性检查 (不一致后台同步)
          sdPowerOff("解锁后扫描完成");
        }
      }
      restoreUiResumeState();   // 回到上次页面 (阅读/菜单/主界面等)
      refreshScreen(true);
      Serial.println("解锁成功, 页面已恢复");
    } else if (BTNDN && !unlockWaitUP) {
      // 错误: 未按UP先按DN
      BTNDN = false;
      unlockErrors++;
      Serial.printf("解锁错误 %u/%d\n", unlockErrors, UNLOCK_MAX_ERRORS);
      if (unlockErrors >= UNLOCK_MAX_ERRORS) {
        Serial.println("错误过多, 重新休眠");
        enterClockMode();
        return;
      }
    } else if (BTNUP && unlockWaitUP) {
      // 错误: 已按UP又按UP (重复)
      BTNUP = false;
      unlockErrors++;
      Serial.printf("解锁错误 %u/%d\n", unlockErrors, UNLOCK_MAX_ERRORS);
      if (unlockErrors >= UNLOCK_MAX_ERRORS) {
        Serial.println("错误过多, 重新休眠");
        enterClockMode();
        return;
      }
    }
    // MID 短按/长按忽略, 不推进序列也不算错误
    BTNUP = BTNDN = BTNMI = false;
    BTNUPlong = BTNDNlong = BTNMIlong = false;
    BTNUPrel = BTNDNrel = false;   // 长按松开标志同步清除
    delay(1);
    return;
  }

  // ===== SD卡故障: 按下MID键 → 关闭全部供电, 放电500ms后软复位 =====
  if (sdState == SD_FAIL && BTNMI && uiState == UI_LIBRARY &&
      !deleteConfirmPending && !indexRunning && !indexFinished) {
    BTNMI = false;
    restartWithPowerCycle();
    return;   // 不返回 (esp_restart)
  }

  // ===== SD 自动重试: 上电失败不锁死 =====
  // 睡眠唤醒/图片与小说切换时偶发的初始化失败多为卡片上电时序问题,
  // 这里在卡片在位时周期性重试 (掉电复位+多次begin), 成功后自动重扫书库/图片并局刷。
  // 阅读中SD故障时不重试 (缓存可读, 等待读完提示重置); 提示页上也不重试。
  if (sdState == SD_FAIL && !sdFailDuringReading && !indexRunning && !indexFinished &&
      uiState != UI_NTP && uiState != UI_UNLOCK && uiState != UI_IMPORT &&
      uiState != UI_INDEXING && uiState != UI_SDFAIL &&
      digitalRead(SD_CD) == LOW && millis() >= sdRetryAt) {
    sdRetryAt = millis() + 2000UL;
    sdPowerOn("SD故障自动重试");
    if (sdPowerEnabled) {
      if (uiState == UI_SDFLUSHFAIL && EEPROM.read(EEPROM_SDPEND_ADDR) != 1) {
        // 重试成功且进度已补写(标志已清) → 自动退出"保存失败"弹窗
        uiState = UI_HOME;
        homeSel = 0;
        refreshScreen(true);
      } else if (uiState == UI_LIBRARY) {
        scanBooks();
        refreshScreen(false);
      } else if (uiState == UI_PICTURES) {
        scanPictures();
        refreshScreen(false);
      }
    }
  }

  // ===== 开机文件整理任务完成: SD断电 + 重扫书库/词库 =====
  if (sdFileMoveDone) {
    sdFileMoveDone = false;
    if (sdFileMoveHadWork) {
      scanBooks();
      scanWordBooks();
      wordInfoDirty = true;
    }
    sdPowerOff("文件整理完成");
    Serial.println("开机文件整理完成");
    if (uiState == UI_HOME) refreshScreen(true);
  }

  // ===== 常规模式 =====
  bool anyKey = BTNUP || BTNDN || BTNMI || BTNUPlong || BTNDNlong || BTNMIlong;

  if (!epdPowered && anyKey) {
    epdPowerOn();
    if (uiState == UI_PIC_VIEW) {
      // 图片查看页唤醒: 按模式重放 (灰度模式不走 paged 循环); 同图重放无需清屏
      picDisplayOut(false);
    } else {
      refreshScreen(true);
    }
  }
  if (anyKey) lastInteraction = millis();

  // ===== 删除本书确认序列 (UP→DN, 10s超时; 放在按键分发前, 状态机不阻塞触摸采样) =====
  if (deleteConfirmPending) {
    if (millis() >= deleteConfirmDeadline) {
      // 超时取消
      deleteConfirmPending = false;
      deleteConfirmName = "";
      uiState = UI_SETTINGS;
      refreshScreen(true);
    } else if (BTNUP && !deleteConfirmGotUP) {
      BTNUP = false;
      deleteConfirmGotUP = true;
      lastInteraction = millis();
    } else if (BTNDN && deleteConfirmGotUP) {
      BTNDN = false;
      executeDeleteBook();
    }
    // 确认期间的按键全部消费, 不再分发
    BTNUP = BTNDN = BTNMI = false;
    BTNUPlong = BTNDNlong = BTNMIlong = false;
    BTNUPrel = BTNDNrel = false;   // 长按松开标志同步清除
    delay(1);
    return;
  }

  // ===== 长按持续滚动 (列表类页面): 长按后每2秒翻一页, 直到松开 =====
  // 触摸层已提供"长按松开"标志 BTNUPrel/BTNDNrel (见 updateChannel)
  {
    bool upLong  = rotationInverted ? BTNDNlong : BTNUPlong;
    bool dnLong  = rotationInverted ? BTNUPlong : BTNDNlong;
    static bool longUpHeld = false, longDnHeld = false;
    static unsigned long lastLongRepeat = 0;
    // 支持长按持续滚动的页面 (列表/菜单)
    bool longScrollable = (uiState == UI_LIBRARY || uiState == UI_PICTURES ||
                           uiState == UI_SETTINGS || uiState == UI_SUBMENU ||
                           uiState == UI_SUBSUB || uiState == UI_WORD_LIBRARY ||
                           uiState == UI_WORD_SETTINGS);
    // 视觉方向 (屏幕翻转时UP/DN物理位置互换)
    bool upRel  = rotationInverted ? BTNDNrel : BTNUPrel;
    bool dnRel  = rotationInverted ? BTNUPrel : BTNDNrel;

    if (longScrollable) {
      if (upLong) { upLong = false; BTNUPlong = false; longUpHeld = true; lastLongRepeat = millis(); handleTouchUpLong(); }
      if (dnLong) { dnLong = false; BTNDNlong = false; longDnHeld = true; lastLongRepeat = millis(); handleTouchDnLong(); }
      if (upRel)  { upRel = false; longUpHeld = false; }
      if (dnRel)  { dnRel = false; longDnHeld = false; }
      // 持续按住: 每2秒重复翻页
      if ((longUpHeld || longDnHeld) && (millis() - lastLongRepeat >= 2000)) {
        lastLongRepeat = millis();
        if (longUpHeld) handleTouchUpLong();
        if (longDnHeld) handleTouchDnLong();
      }
    } else {
      // 非列表页面 (阅读/主界面等): 长按按原一次性处理
      longUpHeld = longDnHeld = false;
    }
    // 物理松开兜底: UP/DN 通道均已不在按下状态 → 强制结束长按持续滚动
    // (防止释放标志丢失时"长按松开后一直认为长按触发无法清除")
    if (!ch[0].pressed && !ch[1].pressed) { longUpHeld = false; longDnHeld = false; }
    // 残留的松开标志清掉, 避免下次误判
    BTNUPrel = BTNDNrel = false;
    if (upLong) { BTNUPlong = false; handleTouchUpLong(); }
    if (dnLong) { BTNDNlong = false; handleTouchDnLong(); }
  }

  if (anyKey) {
    bool upShort = rotationInverted ? BTNDN : BTNUP;
    bool dnShort = rotationInverted ? BTNUP : BTNDN;
    bool miShort = BTNMI;
    bool miLong  = BTNMIlong;

    BTNUP = BTNDN = false;
    BTNMI = BTNMIlong = false;

    if (upShort) handleTouchUp();
    if (dnShort) handleTouchDn();
    if (miShort) handleTouchMi();
    if (miLong) handleTouchMiLong();
  }

  // 无操作 m 秒后 EPD 断电 (导入服务页除外: 等待上传期间保持屏幕显示)
  if (epdPowered && uiState != UI_NTP && uiState != UI_IMPORT &&
      (millis() - lastInteraction >= SCREEN_OFF_OPTIONS[screenOffIdx] * 1000UL)) {
    epdPowerOff();
  }

  // 自动休眠 → 时钟模式(深度睡眠) (导入服务页除外: 服务运行中不可休眠)
  if (uiState != UI_NTP && uiState != UI_IMPORT &&
      (millis() - lastInteraction >= SLEEP_OPTIONS[sleepIdx] * 60000UL)) {
    enterClockMode();
  }

  // 电池 60s 局刷 (图片查看/导入页跳过: 导入页由 importUiTask 刷新, 避免双重刷新)
  if (epdPowered && uiState != UI_NTP && uiState != UI_PIC_VIEW && uiState != UI_IMPORT &&
      (millis() - lastBatteryDraw >= 60000)) {
    lastBatteryDraw = millis();
    if (uiState == UI_READING && !quickJumpActive) displayReadingPage(false);
    else refreshScreen(false);
  }

  // 开机状态每5分钟联网校准RTC (保证时间不错得太离谱; 失败静默, 下周期重试)
  static unsigned long lastNtpSync = 0;
  if (uiState != UI_NTP && uiState != UI_INDEXING && uiState != UI_UNLOCK &&
      uiState != UI_WIFI_PROMPT && uiState != UI_IMPORT &&   // 导入期间不碰WiFi, 防踢掉服务连接
      (millis() - lastNtpSync >= 300000UL)) {
    lastNtpSync = millis();
    if (isRTCValid()) syncTimeIfPossible();
  }

  // ===== 周期性OTA检查: 距上次成功检查 >= 12小时 检查一次 =====
  // 仅在主界面执行 (连WiFi检查会阻塞数秒, 不打断阅读/其他页面; 时间到后回主界面即补查)
  static unsigned long lastOtaPeriodic = 0;
  if (uiState == UI_HOME && !otaDownloading && !indexRunning && !indexFinished &&
      (millis() - lastOtaPeriodic >= 60000UL)) {   // 每分钟检查一次时间条件
    lastOtaPeriodic = millis();
    if (otaCheckDue()) {
      lastInteraction = millis();   // 检查可能阻塞数秒, 重置空闲计时防误断电
      loadWiFiCredentials();
      if (wifiCredCount > 0) {
        Serial.println("[ota] 距上次检查已满12小时, 周期性检查更新");
        if (connectSavedWifi("周期性检查更新")) {
          if (otaCheckForUpdate()) {
            // 发现新版本: 不在"暂不更新"24h窗口内才弹窗
            if (otaFound && otaDeferWindowPassed()) {
              Serial.printf("[ota] 周期检查发现新版本 %s, 弹出提示\n", otaNewVersion);
              if (!epdPowered) epdPowerOn();   // 检查期间可能已超时断电
              uiState = UI_OTA_PROMPT;
              otaSel = 0;
              refreshScreen(true);
            }
          }
          WiFi.disconnect(true);
          WiFi.mode(WIFI_OFF);
        }
      }
    }
  }

  delay(1);
}
