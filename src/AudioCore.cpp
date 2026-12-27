// ============================================================
// LiwareElectron Gen1 Standard — 音频核心实现 (AudioCore.cpp)
// ------------------------------------------------------------
// **完整移植**自 modules/BTAudio 的音频管线 (按要求不做精简):
//   · 异步 SD 预读 (2MB PSRAM, Core1 优先级 4, 与解码在时间上重叠)
//   · >16bit 源 → s32 解码 + TPDF 三角抖动降到 16bit (24bit/96kHz 可用)
//   · 整数倍降采样 (2/4/8:1) + 16.16 定点线性插值重采样 → 输出采样率
//   · SBC 采样率自检 (实测协商值 ≠ 喂入值时自动切换并重开当前曲目)
//   · 吞吐诊断 (解码产出帧率 / SD 读速率 / SD 占用率)
//
// 数据流:
//   SD(File) → srcRead (WAV 直读 / dr_flac / dr_mp3)
//     → 16bit 立体声 (@源采样率)
//     → [可选] N:1 平均降采样 (2/4/8) → ≤48kHz
//     → 16.16 定点线性插值重采样 → 44100Hz
//     → PSRAM 环形缓冲 (SPSC 无锁) → A2DP 数据回调 → SBC → 耳机
// ============================================================
#include "AudioCore.h"

#include <SD_MMC.h>
#include "Storage.h"     // ★ 2026-11-05: SD / 机身存储统一访问层
#include <esp_heap_caps.h>
#include "dr_flac.h"     // 声明 (实现编译单元是 decode_impl.cpp)
#include "dr_mp3.h"

namespace ac {

// ==================== 配置 ====================
#define OUT_RATE_DEFAULT 44100u           // 默认送给 SBC 的采样率
#define OUT_RATE_MAX     96000u           // 允许的最大输出采样率
#define RING_SIZE  (128u * 1024u)         // 128KB ≈ 371ms @44.1k 立体声 (2 的幂)
#define DEC_FRAMES 1152                   // 单次解码最大帧数
#define RS_MAX     2048                   // 单次重采样输出上限 (帧)

// ★★ 三块"只在特定格式下才用"的辅助缓冲的字节数 (延迟分配, 见 ensureMem) ★★
//   · AVG_BYTES   : 整数倍降采样输出 (>48kHz 源才用)
//   · FLAC32_BYTES: 24bit FLAC 的 s32 解码区 (仅 s_bits > 16 的 FLAC)
//   · WAV24_BYTES : 24bit WAV 的原始 3 字节样本区 (仅 24bit WAV)
#define AVG_BYTES    (DEC_FRAMES * 2 * sizeof(int16_t))
#define FLAC32_BYTES (DEC_FRAMES * 2 * sizeof(int32_t))
#define WAV24_BYTES  (DEC_FRAMES * 2 * 3)

// ★ 输出采样率是**运行时可变**的: A2DP 真正的采样率来自 AVDTP 协商 (本机能力表 ×
//   耳机能力表), 不一定等于 44100 —— 谈成 48k 却按 44.1k 喂就会持续欠载/卡死。
//   数据回调里带实测自检, 发现协商值不同会自动切换并重开当前曲目。
static volatile uint32_t s_outRate = OUT_RATE_DEFAULT;

// ==================== 内存 ====================
// s_memBytes = **当前持有**的音频缓冲总字节 (分配 +, 释放 -, 供串口诊断用)
static uint32_t s_memBytes = 0;

// 热路径上的小缓冲优先内部 RAM (不经 cache, 零等待); 大缓冲走 PSRAM
static void* acAlloc(size_t n, bool big) {
  if (!n) return nullptr;
  void* p = big ? heap_caps_malloc(n, MALLOC_CAP_SPIRAM   | MALLOC_CAP_8BIT)
                : heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!p) p = big ? heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
                  : heap_caps_malloc(n, MALLOC_CAP_SPIRAM   | MALLOC_CAP_8BIT);
  if (p) s_memBytes += (uint32_t)n;
  return p;
}

// 归还一块缓冲并同步 s_memBytes (指针置空 → 调用方靠判空知道"缓冲不在")
template <typename T>
static void acFree(T*& p, size_t n) {
  if (!p) return;
  free((void*)p);
  p = nullptr;
  if (s_memBytes >= (uint32_t)n) s_memBytes -= (uint32_t)n;
  else                           s_memBytes  = 0;
}

// ==================== 环形缓冲 (单生产者/单消费者, 无锁) ====================
static uint8_t* s_ring = nullptr;
static volatile uint32_t s_rHead = 0;     // 只由解码任务写
static volatile uint32_t s_rTail = 0;     // 只由 A2DP 回调写

static inline uint32_t ringUsed() { return (s_rHead - s_rTail) & (RING_SIZE - 1); }
static void ringReset() { s_rHead = s_rTail = 0; }

static uint32_t ringWrite(const uint8_t* d, uint32_t n) {
  if (!s_ring) return n;
  const uint32_t head  = s_rHead;
  const uint32_t freeN = RING_SIZE - 1 - ((head - s_rTail) & (RING_SIZE - 1));
  if (n > freeN) n = freeN;
  uint32_t first = RING_SIZE - head;
  if (first > n) first = n;
  memcpy(s_ring + head, d, first);
  if (n > first) memcpy(s_ring, d + first, n - first);
  s_rHead = (head + n) & (RING_SIZE - 1);
  return n;
}

static uint32_t ringRead(uint8_t* d, uint32_t n) {
  if (!s_ring) return 0;
  const uint32_t tail = s_rTail;
  uint32_t used = (s_rHead - tail) & (RING_SIZE - 1);
  if (n > used) n = used;
  n &= ~3u;                                  // 4 字节对齐 (16bit 立体声帧)
  uint32_t first = RING_SIZE - tail;
  if (first > n) first = n;
  memcpy(d, s_ring + tail, first);
  if (n > first) memcpy(d + first, s_ring, n - first);
  s_rTail = (tail + n) & (RING_SIZE - 1);
  return n;
}

// ==================== 位深: 32bit(左对齐) → 16bit + TPDF 抖动 ====================
// 抖动噪声源用 xorshift32 (几个周期/次) —— esp_random() 太慢, 喂不动热路径。
static uint32_t s_ditherState = 0x2545F491u;
static inline uint32_t ditherRand() {
  uint32_t s = s_ditherState;
  s ^= s << 13; s ^= s >> 17; s ^= s << 5;
  s_ditherState = s;
  return s;
}
static inline int16_t ditherToS16(int32_t x) {
  const int32_t hi = x >> 16;                                                    // 算术右移
  const int32_t n  = (int32_t)(ditherRand() >> 16) - (int32_t)(ditherRand() >> 16);  // ±65535
  int32_t v = hi + ((n + 0x8000) >> 16);   // 噪声折算到 16bit 域 → {-1,0,+1} 三角分布
  if (v > 32767)  v = 32767;
  if (v < -32768) v = -32768;
  return (int16_t)v;
}

// ==================== 音频源状态 ====================
enum SrcType : uint8_t { SRC_NONE = 0, SRC_WAV, SRC_FLAC, SRC_MP3 };

static File      s_file;
// ★★ SD 按需上电钩子 (2026-10-14) ★★
//   主循环的空闲断电 (sdTick) 会卸载卡省电, 而音频打开文件是**异步**发生在
//   解码任务里的 —— 每次 srcOpen 之前必须确保卡已挂载, 否则就是
//   "File system is not mounted / 打开失败"。由 main.cpp 在 setup 里注入。
static bool (*s_sdEnsureHook)() = nullptr;
void setSdEnsureHook(bool (*fn)()) { s_sdEnsureHook = fn; }

static SrcType   s_type = SRC_NONE;
static uint32_t  s_rate = 0;              // 源采样率
static uint16_t  s_ch   = 0;
static uint16_t  s_bits = 0;
// ★★ 源文件的声道数 (FLAC 可能是 3~8 声道, 如 5.1) ★★
//   s_ch 始终是**输出**声道数 (1 或 2), 下游 rsConvert / downsampleAvg / A2DP
//   全都按 2 声道硬编码; s_srcCh 只给 flacRead 用: 多声道时按它算步长、抽出前 2 路。
static uint16_t  s_srcCh = 0;
static int       s_avgN = 1;              // 整数倍降采样因子

static drflac*   s_flac   = nullptr;
static drmp3*    s_mp3    = nullptr;      // ~30KB → **堆分配**, 放 .bss 会把 DRAM 顶爆
static int32_t*  s_flac32 = nullptr;
static uint8_t*  s_wav24  = nullptr;
static int16_t*  s_decBuf = nullptr;
static int16_t*  s_avgBuf = nullptr;
static int16_t*  s_rsOut  = nullptr;

// 重采样状态 (16.16 定点线性插值)
static uint64_t s_rsPos = 0;
static uint64_t s_rsInc = 0;
static uint32_t s_rsInGlobal = 0;
static int16_t  s_rsHist[2] = { 0, 0 };

// ==================== 播放状态 (跨核共享) ====================
static volatile bool     s_reqStop   = false;
static volatile bool     s_reqPlay   = false;
static char              s_reqPath[192] = { 0 };
static char              s_curPath[192] = { 0 };   // 当前正在播的路径 (自检重开时用)
static volatile bool     s_playing   = false;
static volatile bool     s_paused    = false;
static volatile bool     s_srcOk     = false;
// ★ 2026-12-08: >96kHz 或 >24bit 的曲目打开后默认暂停, 等用户按 MID 再开播
static volatile bool     s_manualStart = false;
// ★ 2026-12-08: 声道融合 (左右平均成单声道)
static volatile bool     s_monoMix = false;
static volatile uint32_t s_outFrames = 0;
static volatile uint32_t s_underruns = 0;
static volatile uint8_t  s_vol       = 21;   // 当前音量 (0..s_volMax)
static volatile uint8_t  s_volMax    = 21;
// ★ 输出端(数字)音量增益, 由 setVolume() 换算好, 回调里直接乘 —— 回调是实时
//   路径, 不要在里面做 log/pow 这类浮点运算。
//   映射曲线的用意: 监听习惯上音量应该按**对数**变化, 线性衰减会把低档压死
//   (1/21 ≈ −26dB, 等于没声音)。这里把最低档定在 −30dB 左右。
//     档位       增益
//     21 (满)    1.000  (0dB)
//     15         ~0.57
//     9          ~0.29
//     1          ~0.032 (−30dB)
static volatile int32_t  s_gainQ16   = 65536;  // 16.16 定点增益 (65536 = 不变)

// ---- 吞吐诊断 (解码任务每秒更新, 供 GUI / 串口查看) ----
//   decFps < outRate 就必然欠载 —— 这是判断瓶颈在解码还是在 SD 最直接的指标。
static volatile uint32_t s_decFps      = 0;   // 解码实际产出帧/秒
static volatile uint32_t s_sdRate      = 0;   // 最近 1 秒 SD 读入字节
static volatile uint32_t s_sdUsRate    = 0;   // 最近 1 秒 SD 读耗时 us (占空比)
static volatile uint32_t s_streamBytes = 0;   // 累计已推送字节
static uint32_t          s_decTpLast   = 0;
static uint32_t          s_sdTpLast    = 0;
static uint32_t          s_sdUsTpLast  = 0;
static unsigned long     s_decTpAt     = 0;

// ==================== 小工具 ====================
static inline uint16_t rd16le(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd32le(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
// FATFS 的 read() 可能短读, 循环读满 (文件尾返回已读字节数)
static size_t readFull(File& f, void* buf, size_t n) {
  uint8_t* p = (uint8_t*)buf;
  size_t got = 0;
  while (got < n) {
    int r = f.read(p + got, n - got);
    if (r <= 0) break;
    got += (size_t)r;
  }
  return got;
}

// ==================== 异步 SD 预读 (Core1, 优先级 4 > 解码的 3) ====================
// ★★ 参数是实测调出来的, 不要简化 ★★
//   把 "SD → PSRAM" 拆成独立任务, 与解码任务用环形缓冲解耦:
//      生产者 (Core1, 优先级 4): File::read → 2MB PSRAM 环形缓冲
//      消费者 (Core1, 优先级 3): flacReadCb → memcpy 出去, 不碰 SD
//   SD 读是**阻塞式**的 (等 DMA 完成), 阻塞期间 CPU1 自动交给解码任务,
//   于是 SD 传输与解码在时间上重叠。
//
//   为什么放 Core1: Core0 上跑着 Bluedroid + SBC 编码 + A2DP 发送, 持续繁忙 ——
//   同一张卡 Core0 只有 0.9~1.0 MB/s, Core1 能到 2.6 MB/s (SD 读最怕被打断)。
//   为什么块要够大: 256KB/次 → 2.6 MB/s, 32KB/次 → 0.4 MB/s
//   (每次读的固定开销约 60ms, 块越小越亏)。所以这里"攒够 256KB 才读、尽量读满"。
//
//   线程模型: 单生产者/单消费者 (SPSC), 只用两个单调递增计数器同步
//   (32 位对齐读写在 Xtensa 上是原子的), 不需要锁。
#define PRE_BYTES  (2048u * 1024u)      // 2MB, 必须是 2 的幂
#define PRE_MASK   (PRE_BYTES - 1u)

static uint8_t* s_preBuf    = nullptr;  // PSRAM 预读环形缓冲
static volatile uint32_t s_preWr   = 0; // 生产者写计数 (单调递增)
static volatile uint32_t s_preRd   = 0; // 消费者读计数 (单调递增)
static volatile uint32_t s_preBase = 0; // 缓冲逻辑起点对应的文件偏移
static volatile bool     s_preRun  = false;
static volatile bool     s_preBusy = false;   // 正在读文件 (关文件前要等它退出)
static volatile bool     s_preEof  = false;
static volatile bool     s_preReset  = false; // seek 请求
static volatile uint32_t s_preSeekTo = 0;
// reset 之后的第一块只读 64KB: 切歌时 drflac_open 只要文件头, 而"攒够 256KB
// 再读"要等 SD 读完大块, 会拖过消费者的等待上限。首块拿够后立刻恢复大块读。
static volatile bool     s_preFirstRead = true;
static volatile uint32_t s_sdBytes = 0;       // 累计 SD 读入字节 (诊断)
static volatile uint32_t s_sdUs    = 0;       // 累计 SD 读耗时 us (诊断)
// 预读任务句柄: flacSetup() 靠它判断"预读到底有没有起来"
static TaskHandle_t s_preTask = nullptr;

// ==================== SD 访问互斥 ====================
// ★ SD_MMC 不是线程安全的: 预读任务 (Core1/P4) 与解码任务 (Core1/P3) 都在读卡,
//   主循环若同时读/写同一个卷 (歌词偏移存档 / 封面解码) 就会并发下发 sdmmc 传输。
//   这把锁把这些**文件访问**串行化, 且不需要停掉播放。
static SemaphoreHandle_t s_sdMutex = nullptr;

// 只在 AudioCore 内部用的小工具: 作用域内自动持锁
struct SdLockGuard {
  bool held;
  explicit SdLockGuard(uint32_t ms = 2000) : held(sdLock(ms)) {}
  ~SdLockGuard() { if (held) sdUnlock(); }
  SdLockGuard(const SdLockGuard&) = delete;
  SdLockGuard& operator=(const SdLockGuard&) = delete;
};

// 生产者: SD → PSRAM
static void preReadTask(void*) {
  for (;;) {
    if (!s_preRun || !s_preBuf) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }

    if (s_preReset) {                        // seek: 重新定位并清空缓冲
      s_preBusy = true;
      {                                      // ★ SD 互斥: 别与主循环的读卡撞车
        SdLockGuard lk;
        if (!lk.held) { s_preBusy = false; vTaskDelay(1); continue; }
        s_file.seek(s_preSeekTo);
      }
      s_preBusy = false;
      s_preBase  = s_preSeekTo;
      s_preRd    = 0;
      s_preWr    = 0;
      s_preEof   = false;
      s_preReset = false;
      continue;
    }
    if (s_preEof) { vTaskDelay(pdMS_TO_TICKS(5)); continue; }

    // 缓冲被消费空 → 读写下标一起归零: 下次从头部**连续读满整块**,
    // 而不是被环形回绕切成一百多 KB 的碎片。
    // ★ 归零前必须把"逻辑起点"推进 wr, 否则 s_preBase 会停在上一次 reset 的位置,
    //   之后 flacTellCb()/退回同步读时的定位都会少算"已经播过去的这一段"。
    //   (消费者在 avail==0 时不会动 s_preRd, 所以这里归零是安全的。)
    if (s_preRd == s_preWr) {
      s_preBase += s_preWr;
      s_preRd = 0;
      s_preWr = 0;
    }

    const uint32_t used  = s_preWr - s_preRd;
    const uint32_t space = PRE_BYTES - used;
    // 首块只需要 64KB (drflac_open 只要文件头); 攒够 256KB 才读会让切歌时
    // 首块等大块 SD 读完, 拖过消费者的等待上限。
    const uint32_t minChunk = s_preFirstRead ? 65536u : 262144u;
    if (space < minChunk) { vTaskDelay(1); continue; }

    const uint32_t wr = s_preWr & PRE_MASK;
    size_t chunk = PRE_BYTES - wr;                      // 一路读到缓冲末尾
    if (chunk > space) chunk = space;
    if (s_preFirstRead && chunk > 65536u) chunk = 65536u;   // ★ 首块只读 64KB

    s_preBusy = true;
    const uint32_t t0 = (uint32_t)micros();
    // 循环读满: FATFS/驱动可能短读, 一次 read 拿不满请求量就继续要
    size_t want = chunk, got = 0;
    {
      // ★ SD 互斥: 整块读期间持锁 (取不到就下一轮再来, 绝不并发下发传输)
      SdLockGuard lk;
      if (!lk.held) { s_preBusy = false; vTaskDelay(1); continue; }
      while (got < want) {
        const int r = (int)s_file.read(s_preBuf + wr + got, want - got);
        if (r <= 0) break;
        got += (size_t)r;
      }
    }
    s_sdUs += (uint32_t)micros() - t0;
    s_preBusy = false;

    if (got == 0) { s_preEof = true; continue; }
    s_sdBytes += (uint32_t)got;
    s_preWr   += (uint32_t)got;
    s_preFirstRead = false;      // ★ 头部已就绪, 之后恢复大块读
    // 与解码任务同核且优先级更高: 每读完一块主动让一次, 解码不会被饿死
    taskYIELD();
  }
}

// 停止预读并等它从文件读里退出来 (关文件 / 切歌前必须调)
//   ★ 上限 2500ms: 生产者读块时持 SD 锁, 而主循环最长可占 2s (sdLock(2000))。
//     上限太短会在生产者还没退出时就去 close() 一个正在被读的文件 ——
//     之后所有读都失败, 表现为 drflac_open 直接失败。
static void preStop() {
  s_preRun = false;
  for (int i = 0; i < 2500 && s_preBusy; i++) vTaskDelay(1);
}

// ============================================================
// ★ 2026-11-20: FLAC 打开阶段"强制同步读"调试开关
//   0 = 正常: 打开时走预读缓冲
//   1 = 打开阶段强制同步读 (只认 f->position(), 无并发歧义),
//       打开成功后再启用预读、从第一帧开始顺序预读
//   用途: 再怀疑预读缓冲的 seek 出问题时, 置 1 跑一次就能排除/坐实。
//   当初的根因 (SEEK_END 超时) 已修, 平时保持 0。
// ============================================================
#define FLAC_OPEN_FORCE_SYNC 0
// ★ 2026-11-20: 打开期逐次 read/seek/tell 轨迹。
//   根因已修 (SEEK_END 虚拟化 + preReset 等 busy + reset 期间拒读), 平时关掉,
//   否则每首歌 60+ 行、灰度刷新期间还在刷串口。
//   ★ 元数据块扫描和 firstFrame 对比**不受这个开关影响**, 始终打印 —— 那两行
//     是判断"有没有又跑偏"最省事的依据, 留着。
//   需要重新排查时改成 1 即可 (会打印 [FLAC-R]/[FLAC-S]/[FLAC-T] 全量轨迹)。
#define FLAC_DIAG_VERBOSE    0

// ============================================================
// FLAC 打开期诊断 (常备检查, 开销可忽略)
//   两项输出 (不受 FLAC_DIAG_VERBOSE 影响):
//     ① flacProbeHeader(): 独立同步读扫 fLaC + 全部元数据块, 打印每个块的
//        type/off/len 与**真实第一帧位置**
//     ② 打开后与 dr_flac 的 firstFLACFramePosInBytes 自动比对, 不一致就喊 ★★★
//   read/seek/tell 逐次轨迹由 FLAC_DIAG_VERBOSE 控制 (默认关)。
// ============================================================
static volatile bool     s_flacDiag      = false;  // drflac_open 期间 = true
static uint32_t          s_diagReadCalls = 0;
static uint32_t          s_diagReadBytes = 0;

// 用同步读独立解析 FLAC 头 (纯诊断, 不碰预读缓冲)
//   返回真实第一帧位置 (0 = 解析失败/未知)
static uint32_t flacProbeHeader() {
  if (!s_file) return 0;
  // ★ 生产者若还卡在 SD 读里 (preStop 超时), 绝不能和它同时操作同一个 File
  if (s_preBusy) { Serial.println("[FLAC诊断] 预读任务仍在读卡, 跳过探针"); return 0; }
  SdLockGuard lk;
  if (!lk.held) { Serial.println("[FLAC诊断] SD 忙, 跳过"); return 0; }

  const uint32_t fileSize = (uint32_t)s_file.size();
  uint8_t hdr[4];
  s_file.seek(0);
  if (s_file.read(hdr, 4) != 4 || memcmp(hdr, "fLaC", 4) != 0) {
    Serial.println("[FLAC诊断] 开头不是 fLaC (可能带 ID3 / Ogg 封装), 跳过");
    s_file.seek(0);
    return 0;
  }

  static const char* TN[8] = { "STREAMINFO", "PADDING", "APPLICATION", "SEEKTABLE",
                               "VORBIS_COMMENT", "CUESHEET", "PICTURE", "RESERVED" };
  Serial.printf("[FLAC诊断] 文件 %u 字节, 扫描元数据块:\n", (unsigned)fileSize);
  uint32_t pos  = 4;
  uint32_t real = 0;
  for (int i = 0; i < 32; i++) {
    if (!s_file.seek(pos) || s_file.read(hdr, 4) != 4) {
      Serial.printf("[FLAC诊断]   ✗ 在 %u 处读块头失败\n", (unsigned)pos);
      break;
    }
    const uint8_t  last = hdr[0] & 0x80;
    const uint8_t  type = hdr[0] & 0x7F;
    const uint32_t len  = ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
    Serial.printf("[FLAC诊断]   块#%d type=%u(%s) 数据off=%u len=%u last=%u\n",
                  i + 1, (unsigned)type, (type < 8) ? TN[type] : "?",
                  (unsigned)(pos + 4), (unsigned)len, (unsigned)last);
    if (pos + 4 + len > fileSize) {
      Serial.printf("[FLAC诊断]   ✗ 块长越界: off=%u len=%u 文件=%u\n",
                    (unsigned)(pos + 4), (unsigned)len, (unsigned)fileSize);
      break;
    }
    pos += 4 + len;
    if (last) {
      real = pos;
      Serial.printf("[FLAC诊断]   → 真实第一帧位置 = %u 字节 (%.2f%%)\n",
                    (unsigned)pos, fileSize ? (100.0 * (double)pos / (double)fileSize) : 0.0);
      break;
    }
  }
  s_file.seek(0);   // 复位, 交给 dr_flac
  return real;
}

// 请求生产者重新定位 (seek)。在消费者上下文调用。
//   ★ 2026-11-20: 改为返回 bool —— 超时(false) 时调用方必须当成"seek 失败",
//     绝不能继续从旧缓冲里读 (那正是元数据游走跑偏的根源)。
static bool preReset(uint32_t fileOff) {
  s_preBase      = fileOff;
  s_preRd        = 0;
  s_preWr        = 0;
  s_preEof       = false;
  s_preSeekTo    = fileOff;
  s_preReset     = true;
  s_preFirstRead = true;      // 首块读小一点, 让 drflac_open 快速拿到头部
  // ★ 等待 = "生产者处理完 reset" 且 "它当前那次读已退出"。
  //   只等 reset 不够: 生产者卡在 2MB 大块读里时看不到 reset, 超时后
  //   dr_flac 会拿旧位置的数据解析, 导致整首歌打不开。上限 3s。
  bool ok = true;
  if (s_preRun && s_preBuf) {
    const uint32_t t0 = millis();
    for (int i = 0; i < 3000 && (s_preReset || s_preBusy); i++) vTaskDelay(1);
    ok = !s_preReset;
    if (s_flacDiag)
      Serial.printf("[FLAC-S]   preReset(%u): %ums %s (reset=%d busy=%d)\n",
                    (unsigned)fileOff, (unsigned)(millis() - t0),
                    ok ? "完成" : "★超时★", (int)s_preReset, (int)s_preBusy);
  } else {
    // ★ 预读没起来时生产者不会替我们 seek —— 这里直接把文件指针挪到目标位置,
    //   否则 drflac_open 会从上次残留的位置开始读。
    if (s_flacDiag)
      Serial.printf("[FLAC-S]   preReset(%u): 预读不可用 → 直接 seek 文件指针\n",
                    (unsigned)fileOff);
    SdLockGuard lk;
    if (lk.held && s_file) s_file.seek(fileOff);
  }
  return ok;
}

// ==================== FLAC ====================
// 数据来自预读缓冲 (不直接碰 SD); 预读不可用时自动退回同步读。
static size_t flacReadCb(void* ud, void* buf, size_t n) {
  File* f = (File*)ud;
  if (!f) return 0;
  uint8_t* out = (uint8_t*)buf;
  size_t got = 0;

  // ★ 2026-11-20 诊断: 只在 drflac_open 期间记录, 播放阶段零开销
  const bool     diag     = s_flacDiag;
  const uint32_t diagPos  = (uint32_t)(s_preBase + s_preRd);   // 逻辑读位置
  uint32_t       diagCall = 0;
  if (diag) { diagCall = ++s_diagReadCalls; s_diagReadBytes += (uint32_t)n; }

  if (!s_preBuf || !s_preRun) {              // 预读不可用 → 同步读
    const uint32_t t0 = (uint32_t)micros();
    SdLockGuard lk;                          // ★ SD 互斥 (主循环可能正在写卡)
    if (!lk.held) return 0;
    got = readFull(*f, out, n);
    s_sdUs    += (uint32_t)micros() - t0;
    s_sdBytes += (uint32_t)got;
    if (diag && diagCall <= 60)
      Serial.printf("[FLAC-R] #%u 同步读 n=%u got=%u fp=%u→%u\n",
                    (unsigned)diagCall, (unsigned)n, (unsigned)got,
                    (unsigned)diagPos, (unsigned)f->position());
    return got;
  }

  int spin = 0;
  const uint32_t waitT0 = millis();
  while (got < n) {
    // ★ 2026-11-20: seek 没落地时, 缓冲里可能是**旧位置**的残留数据
    //   (preReset 改了 base、清了 rd/wr, 但生产者可能还在读旧块, 读完会
    //    wr += got → "新 base + 旧数据")。这种数据喂给 dr_flac 就是垃圾块头
    //   (机制见下面 SEEK_END 那段的说明)。
    //   所以 reset 挂起期间只等不读; 等不到就和"无数据"一样退回同步读。
    if (s_preReset) {
      if (millis() - waitT0 > 5000) {
        Serial.printf("[音频] ⚠ 预读 reset 5s 未落地 (busy=%d) → 本曲退回同步读\n",
                      (int)s_preBusy);
        s_preRun = false;
        for (int i = 0; i < 2500 && s_preBusy; i++) vTaskDelay(1);
        {
          SdLockGuard lk;
          if (lk.held && s_file) s_file.seek(s_preBase + s_preRd);
        }
        break;
      }
      if (++spin < 300) taskYIELD();
      else { vTaskDelay(1); spin = 0; }
      continue;
    }
    const uint32_t avail = s_preWr - s_preRd;
    if (avail == 0) {
      if (s_preEof) break;                   // 文件尾
      // ★ 2026-10-28 兜底: 预读任务没起来 / 生产者异常时, 这里会永远等下去
      //   (s_preEof 永远不会被置位) → 解码任务卡死 → 播放无声。
      // ★ 2026-11-04: 2s → 5s。切歌时主循环可能正持 SD 锁解封面/元数据,
      //   生产者要等锁 + 读首块 (已缩到 64KB); 2s 经常不够 → drflac_open 失败。
      if (millis() - waitT0 > 5000) {
        Serial.printf("[音频] ⚠ 预读 5s 无数据 (busy=%d reset=%d eof=%d) → 本曲退回同步读\n",
                      (int)s_preBusy, (int)s_preReset, (int)s_preEof);
        s_preRun = false;
        // ★★ 2026-11-17: 切同步读之前, 先把文件指针拉回"消费者位置" ★★
        //   生产者是按 2MB 大块往前读的, 文件真实指针已经超前了"预读了但还没被
        //   消费"的那一段 (最多 2MB)。不拉回来的话, 同步读会从生产者的位置继续,
        //   这一段音频就被整段跳过 (FLAC 上表现为"中间少了几秒~几十秒")。
        //   先等生产者退出当前那次 read, 再在 SD 锁里往回 seek 到 s_preBase+s_preRd。
        for (int i = 0; i < 2500 && s_preBusy; i++) vTaskDelay(1);
        {
          SdLockGuard lk;
          if (lk.held && s_file) s_file.seek(s_preBase + s_preRd);
        }
        break;
      }
      // 数据还没到: 先自旋让出 (数据一到立刻继续, 不必等满一整个 tick);
      // 长时间等不到才真睡 1ms —— 否则 1ms 的粒度会白白吃掉解码算力。
      if (++spin < 300) taskYIELD();
      else { vTaskDelay(1); spin = 0; }
      continue;
    }
    spin = 0;
    const uint32_t rd = s_preRd & PRE_MASK;
    size_t take = n - got;
    if (take > avail) take = avail;
    if (take > PRE_BYTES - rd) take = PRE_BYTES - rd;   // 不跨环形回绕点
    memcpy(out + got, s_preBuf + rd, take);
    s_preRd += (uint32_t)take;
    got += take;
  }
  if (diag && diagCall <= 60)
    Serial.printf("[FLAC-R] #%u 预读读 n=%u got=%u @%u → %u | base=%u rd=%u wr=%u eof=%d\n",
                  (unsigned)diagCall, (unsigned)n, (unsigned)got,
                  (unsigned)diagPos, (unsigned)(s_preBase + s_preRd),
                  (unsigned)s_preBase, (unsigned)s_preRd, (unsigned)s_preWr, (int)s_preEof);
  return got;
}
// ★ dr_flac 问"文件多大"时用的虚拟位置:
//   它打开文件时的固定套路是 onSeek(0, SEEK_END) → onTell(&fileSize) → onSeek(42, SET)。
//   若让预读任务真的 seek 到文件末尾, 既要等一次大块读、又可能超时,
//   随后还要再挪回来。这里只记下位置, 由 flacTellCb 报给 dr_flac;
//   缓冲原封不动, 之后的 onSeek(42, SET) 直接命中缓冲, 一次 SD 都不用碰。
static volatile int64_t s_seekEndTell = -1;

static drflac_bool32 flacSeekCb(void* ud, int off, drflac_seek_origin origin) {
  File* f = (File*)ud;
  if (!f) return DRFLAC_FALSE;

  const bool  diag = s_flacDiag;
  const char* os   = (origin == DRFLAC_SEEK_SET) ? "SET"
                   : (origin == DRFLAC_SEEK_END) ? "END" : "CUR";

  if (origin == DRFLAC_SEEK_END) {          // ★ 只记位置, 不挪预读/文件指针
    s_seekEndTell = (int64_t)f->size() + off;
    if (diag)
      Serial.printf("[FLAC-S] END %d → 只记虚拟位置 %lld (不挪预读)\n",
                    off, (long long)s_seekEndTell);
    return DRFLAC_TRUE;
  }

  // 同步读分支: 基准只能是 f->position()。
  //   预读关闭时数据由 readFull() 直接推进文件指针, s_preBase/s_preRd 不会更新;
  //   拿它们当"当前位置"算 SEEK_CUR 会错位: 第一跳少 4 字节块头, 把 SEEKTABLE
  //   末尾 4 字节当块头读出假块长, 元数据游走直接飞到文件中间。
  if (!s_preBuf || !s_preRun) {
    SdLockGuard lk;                                       // ★ SD 互斥 (无预读)
    if (!lk.held) return DRFLAC_FALSE;
    int64_t want;
    if (origin == DRFLAC_SEEK_SET)      want = off;
    else if (origin == DRFLAC_SEEK_END) want = (int64_t)f->size() + off;
    else                                want = (int64_t)f->position() + off;
    if (want < 0) want = 0;
    if (!f->seek((uint32_t)want)) return DRFLAC_FALSE;
    s_preBase = (uint32_t)want;          // 逻辑位置同步 (诊断 / 模式切换用)
    s_preRd = s_preWr = 0;
    if (diag)
      Serial.printf("[FLAC-S] %s %d | 同步读模式 → 文件指针 %u\n",
                    os, off, (unsigned)want);
    return DRFLAC_TRUE;
  }

  const int64_t cur = (int64_t)s_preBase + (int64_t)s_preRd;    // 预读: 逻辑位置
  int64_t want;
  if (origin == DRFLAC_SEEK_SET)      want = off;
  else if (origin == DRFLAC_SEEK_END) want = (int64_t)f->size() + off;
  else                                want = cur + off;
  if (want < 0) want = 0;

  // ★ 落在已有缓冲内 → 只挪读指针, 完全不碰 SD
  const int64_t rel = want - (int64_t)s_preBase;
  if (rel >= (int64_t)s_preRd && rel < (int64_t)s_preWr) {
    s_preRd = (uint32_t)rel;
    if (diag)
      Serial.printf("[FLAC-S] %s %d | 预读 cur=%lld want=%lld 命中缓冲 → rd=%u\n",
                    os, off, (long long)cur, (long long)want, (unsigned)s_preRd);
    return DRFLAC_TRUE;
  }
  if (diag)
    Serial.printf("[FLAC-S] %s %d | 预读 cur=%lld want=%lld 未命中(rel=%lld rd=%u wr=%u) → preReset\n",
                  os, off, (long long)cur, (long long)want,
                  (long long)rel, (unsigned)s_preRd, (unsigned)s_preWr);
  const bool ok = preReset((uint32_t)want);
  if (!ok) {
    // ★ seek 没落地时**绝不能**假装成功 —— 否则 dr_flac 会把旧位置残留的
    //   数据当新位置解析, 块头读错 → 假块长 → 起播点飞到文件中间。
    //   这里如实返回失败, 让上层重试/报错。
    if (diag)
      Serial.printf("[FLAC-S] %s %d → preReset 超时, 返回 FALSE\n", os, off);
    return DRFLAC_FALSE;
  }
  return DRFLAC_TRUE;
}
// tell 报**逻辑位置**: 预读启动后文件真实指针已超前, 必须报 base+rd;
// 同步读时文件指针才是逻辑位置, 必须报 f->position()。
static drflac_bool32 flacTellCb(void* ud, drflac_int64* cur) {
  File* f = (File*)ud;
  if (!f || !cur) return DRFLAC_FALSE;
  // ★ 2026-11-20: SEEK_END 之后的那次 tell 报"虚拟的文件末尾", 用掉即清
  if (s_seekEndTell >= 0) {
    *cur = s_seekEndTell;
    s_seekEndTell = -1;
    if (s_flacDiag)
      Serial.printf("[FLAC-T] tell → %lld (SEEK_END 虚拟位置)\n", (long long)*cur);
    return DRFLAC_TRUE;
  }
  const bool synced = (!s_preBuf || !s_preRun);
  if (synced) {
    *cur = (drflac_int64)f->position();
  } else {
    *cur = (drflac_int64)(s_preBase + s_preRd);
  }
  if (s_flacDiag)
    Serial.printf("[FLAC-T] tell → %lld (%s)\n",
                  (long long)*cur, synced ? "同步读/文件指针" : "预读base+rd");
  return DRFLAC_TRUE;
}

static bool flacSetup() {
  preStop();                    // 换文件: 先停掉上一次的预读 (生产者可能正在读文件)

  // ★★ 2026-11-20: 打开期的三层诊断 (见上方说明块) ★★
  //   ★ 探针必须在 preStop() 之后 —— 此刻生产者已从 s_file.read 退出,
  //     探针独占文件句柄; 否则两个任务同时操作 SD_MMC File 会互相踩位置。
  s_flacDiag      = FLAC_DIAG_VERBOSE;   // ★ 逐次 read/seek 轨迹 (默认关, 见宏说明)
  s_diagReadCalls = 0;
  s_diagReadBytes = 0;
  Serial.printf("[FLAC诊断] ===== 打开 %s =====\n",
                s_reqPath[0] ? s_reqPath : "(未知)");
  const uint32_t diagRealFirst = flacProbeHeader();

  // ★ 顺序: 先启动预读, 再请求 seek。
  //   preReset() 只在 s_preRun 已为 true 时才等生产者完成 seek; 反过来写的话
  //   drflac_open 的第一次读会拿到上一次播放的残留数据 → 解析失败 → 起播无声。
  // ★ s_preRun 只在预读任务**真的建出来**时才置 true:
  //   内部堆紧张时 xTaskCreate 可能失败; 若无条件置 true, flacReadCb 会死等
  //   永远不会到来的数据 (s_preEof 也不置位) → drflac_open 永久卡住。
  s_preRun = (s_preTask != nullptr);
#if FLAC_OPEN_FORCE_SYNC
  // ★ 打开阶段强制同步读: 元数据块游走只用 f->position(), 不碰预读计数器
  if (s_preRun) Serial.println("[FLAC诊断] 打开期强制同步读 (FLAC_OPEN_FORCE_SYNC=1)");
  s_preRun = false;
#endif
  if (!s_preRun) Serial.println("[音频] 预读任务不存在 → 本次 FLAC 直接同步读");
  preReset(0);                  // ★ 再请求"缓冲归零 + 文件定位到 0"(本次会等生产者)

  s_flac = drflac_open(flacReadCb, flacSeekCb, flacTellCb, &s_file, nullptr);
  if (!s_flac) {
    Serial.println("[音频] drflac_open 失败 → 用 relaxed 模式再试一次");
    // ★ 2026-11-04: 第一次失败很可能是因为"预读超时被关掉"(s_preRun=false),
    //   此时 preReset 不会再等生产者, 重试只会走同步读、拿不到 SD 锁就返回 0。
    //   这里**重新启用预读**再 reset 一次, 让 relaxed 重试也有正常数据源。
    if (s_preTask && !s_preRun) {
      Serial.println("[音频] 重新启用预读后再试");
      s_preRun = true;
    }
    preReset(0);
    s_flac = drflac_open_relaxed(flacReadCb, flacSeekCb, flacTellCb,
                                 drflac_container_native, &s_file, nullptr);
  }
  if (!s_flac) {
    // 失败必须留痕: 否则串口只能看到"没有声音", 分不清是打开失败还是没起播。
    Serial.printf("[FLAC诊断] ✗ 打开失败 (read 共 %u 次 / %u 字节)\n",
                  (unsigned)s_diagReadCalls, (unsigned)s_diagReadBytes);
    s_flacDiag = false;
    return false;
  }
  Serial.printf("[FLAC诊断] dr_flac 解析完成: firstFrame=%u, read %u 次 / %u 字节\n",
                (unsigned)s_flac->firstFLACFramePosInBytes,
                (unsigned)s_diagReadCalls, (unsigned)s_diagReadBytes);
  // ★ 2026-11-20: 自动比对 —— 偏了就醒目地喊出来, 不用人工算
  if (diagRealFirst) {
    const uint32_t got  = (uint32_t)s_flac->firstFLACFramePosInBytes;
    const int64_t  diff = (int64_t)got - (int64_t)diagRealFirst;
    if (diff == 0) {
      Serial.printf("[FLAC诊断] ✓ 定位正确 (与真实第一帧 %u 一致)\n", (unsigned)diagRealFirst);
    } else {
      // 用"平均码率"把字节偏差折算成秒 (够诊断用)
      double secs = 0.0;
      const uint32_t fsz = (uint32_t)s_file.size();
      if (s_flac->sampleRate > 0 && s_flac->totalPCMFrameCount > 0 && fsz > diagRealFirst) {
        const double dur  = (double)s_flac->totalPCMFrameCount / (double)s_flac->sampleRate;
        const double rate = (double)(fsz - diagRealFirst) / dur;
        if (rate > 0.0) secs = (double)diff / rate;
      }
      Serial.printf("[FLAC诊断] ★★★ 定位跑偏: dr_flac=%u 真实=%u 偏差=%d 字节 (约 %.1f 秒) ★★★\n",
                    (unsigned)got, (unsigned)diagRealFirst, (int)diff, secs);
    }
  }
  s_flacDiag = false;
#if FLAC_OPEN_FORCE_SYNC
  // ★ 打开完成 → 恢复预读: 从第一帧位置开始**顺序**预读。
  //   之后播放全程只做顺序读 (dr_flac 只在打开阶段用 seek), 缓冲计数器
  //   不再需要跟生产者博弈 seek, 竞态窗口消失。
  if (s_preTask && s_preBuf) {
    const uint32_t firstFrame = (uint32_t)s_flac->firstFLACFramePosInBytes;
    s_preRun = true;
    {
      SdLockGuard lk;
      if (lk.held && s_file) s_file.seek(firstFrame);
    }
    preReset(firstFrame);
    Serial.printf("[FLAC诊断] 已恢复预读 (从第一帧 %u 字节开始顺序读)\n",
                  (unsigned)firstFrame);
  }
#endif
  s_rate  = s_flac->sampleRate;
  s_srcCh = s_flac->channels;
  s_bits  = s_flac->bitsPerSample;
  // 多声道 (5.1 等) 只取前 2 声道 (FL/FR): e-ink 播放器是耳机立体声输出,
  // 前 2 路通常就是主音乐, 不做下混 (避免溢出与额外算力), 按时基抽取即可。
  //   s_ch 始终是**输出**声道数 (1/2), s_srcCh 才是源声道数 (只有 flacRead 用)。
  if (!(s_rate > 0 && s_srcCh >= 1)) {
    Serial.printf("[音频] ✗ FLAC 参数不支持: %uHz %uch\n",
                  (unsigned)s_rate, (unsigned)s_srcCh);
    return false;
  }
  s_ch = (s_srcCh >= 2) ? 2 : 1;

  // 诊断用: dr_flac 认定的"第一帧字节偏移"。正常应等于 fLaC + 各元数据块总长
  // (带内嵌封面通常几百 KB ~ 1MB); 和文件大小对照即可确认有没有从中间起播。
  Serial.printf("[音频] FLAC 解码起点 %u / %u 字节 (预读: %s)\n",
                (unsigned)s_flac->firstFLACFramePosInBytes, (unsigned)s_file.size(),
                (s_preRun && s_preBuf) ? "开" : "关(同步读)");

  if (s_srcCh > 2) {
    // 多声道要"先解到交错缓冲再抽取", 借用 32bit 解码区当临时区;
    // 拿不到就只能放弃这首歌。
    if (!s_flac32) s_flac32 = (int32_t*)acAlloc(FLAC32_BYTES, true);
    if (!s_flac32) {
      Serial.printf("[音频] ✗ %uch FLAC 需要交错缓冲, PSRAM 不足\n",
                    (unsigned)s_srcCh);
      return false;
    }
    Serial.printf("[音频] FLAC %uch → 只取前 2 声道 (其余丢弃), %uHz %ubit\n",
                  (unsigned)s_srcCh, (unsigned)s_rate, (unsigned)s_bits);
  }
  return true;
}

// FLAC 读取 (含多声道抽取)
//   多声道 (5.1 等) 只取前 2 声道: dr_flac 输出的交错帧是 frames*srcCh 个样本,
//   而下游 (rsConvert / downsampleAvg / A2DP 回调) 全按 **2 声道硬编码** ——
//   所以这里必须把第 0/1 路抽出来重排成 2 声道交错, 其余声道直接丢弃 (不做下混)。
//   临时区借用 s_flac32 (FLAC32_BYTES = 1152*2*4 = 9216 B):
//       s32 时可用 2304 个样本 | s16 时可用 4608 个样本
//     所以单次能解的帧数 = 样本容量 / 源声道数 (6ch + s16 → 768 帧)。
//   返回帧数少于 maxFrames 是正常的 (上层按返回值消费)。
static int flacRead(int16_t* out, int maxFrames) {
  const int  srcCh = (s_srcCh >= 1) ? (int)s_srcCh : 1;
  const bool multi = (srcCh > 2);

  // 单次解码帧数: 多声道要按借用缓冲的容量收窄, 免得把自己撑爆
  int want = maxFrames;
  if (multi) {
    const int capSamples = (int)(FLAC32_BYTES /
                                 ((s_bits > 16) ? sizeof(int32_t) : sizeof(int16_t)));
    int lim = capSamples / srcCh;
    if (lim < 1) lim = 1;
    if (want > lim) want = lim;
  }

  // ---- >16bit 源: 32bit 通道解码 + 抖动降位深 (保真度最好) ----
  if (s_bits > 16 && s_flac32) {
    drflac_uint64 n = drflac_read_pcm_frames_s32(s_flac, (drflac_uint64)want, s_flac32);
    if (n == 0) return -2;
    const int frames = (int)n;
    if (multi) {
      for (int i = 0; i < frames; i++) {
        const int b = i * srcCh;
        out[i * 2]     = ditherToS16(s_flac32[b]);
        out[i * 2 + 1] = ditherToS16(s_flac32[b + 1]);
      }
    } else if (s_ch == 1) {
      for (int i = 0; i < frames; i++) {
        const int16_t x = ditherToS16(s_flac32[i]);
        out[i * 2] = x; out[i * 2 + 1] = x;
      }
    } else {
      const int total = frames * 2;
      for (int i = 0; i < total; i++) out[i] = ditherToS16(s_flac32[i]);
    }
    return frames;
  }

  // ---- ≤16bit 源: 原生 s16 ----
  if (multi) {
    // 不能直接读进 out (它只有 maxFrames*2 个样本, 会被 srcCh 路交错撑爆)
    int16_t* tmp = (int16_t*)s_flac32;
    if (!tmp) return -1;
    drflac_uint64 n = drflac_read_pcm_frames_s16(s_flac, (drflac_uint64)want, tmp);
    if (n == 0) return -2;
    const int frames = (int)n;
    for (int i = 0; i < frames; i++) {
      const int b = i * srcCh;
      out[i * 2]     = tmp[b];
      out[i * 2 + 1] = tmp[b + 1];
    }
    return frames;
  }

  drflac_uint64 n = drflac_read_pcm_frames_s16(s_flac, (drflac_uint64)maxFrames, out);
  if (n == 0) return -2;
  if (s_ch == 1)
    for (int i = (int)n - 1; i >= 0; i--) { out[i * 2] = out[i]; out[i * 2 + 1] = out[i]; }
  return (int)n;
}

// ==================== MP3 (dr_mp3) ====================
// ★ MP3/WAV 是**解码任务直接读卡** (不走预读), 所以每次 read/seek 都要过 SD 互斥,
//   否则主循环写歌词存档时两个任务会同时下发 sdmmc 传输 → 死机。
static size_t mp3ReadCb(void* ud, void* buf, size_t n) {
  File* f = (File*)ud;
  if (!f) return 0;
  SdLockGuard lk;
  if (!lk.held) return 0;
  return (size_t)f->read((uint8_t*)buf, n);
}
static drmp3_bool32 mp3SeekCb(void* ud, int off, drmp3_seek_origin origin) {
  File* f = (File*)ud;
  if (!f) return DRMP3_FALSE;
  SdLockGuard lk;
  if (!lk.held) return DRMP3_FALSE;
  bool ok;
  if (origin == DRMP3_SEEK_SET) {
    ok = f->seek((uint32_t)off);
  } else if (origin == DRMP3_SEEK_END) {
    int64_t p = (int64_t)f->size() + off;
    if (p < 0) p = 0;
    ok = f->seek((uint32_t)p);
  } else {
    int64_t p = (int64_t)f->position() + off;
    if (p < 0) p = 0;
    ok = f->seek((uint32_t)p);
  }
  return ok ? DRMP3_TRUE : DRMP3_FALSE;
}
static drmp3_bool32 mp3TellCb(void* ud, drmp3_int64* cur) {
  File* f = (File*)ud;
  if (!f) return DRMP3_FALSE;
  *cur = (drmp3_int64)f->position();
  return DRMP3_TRUE;
}

static bool mp3Setup() {
  // ★ drmp3 结构体约 30KB (内嵌解码 scratch), 必须**堆分配**:
  //   放 .bss 会让固件的 DRAM 段直接溢出。
  if (!s_mp3) {
    // ★ 30KB 的结构体**优先 PSRAM**: 内部 RAM 要留给 Bluedroid。
    //   MP3 解码很轻, 放 PSRAM 的性能损失可忽略。
    s_mp3 = (drmp3*)heap_caps_malloc(sizeof(drmp3), MALLOC_CAP_SPIRAM);
    if (!s_mp3) s_mp3 = (drmp3*)heap_caps_malloc(sizeof(drmp3), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_mp3) { Serial.println("[音频] MP3 解码器内存不足"); return false; }
  }
  {
    SdLockGuard lk;              // ★ 只锁这一次 seek; drmp3_init 内部的回调各自加锁
    if (!lk.held) return false;
    s_file.seek(0);
  }
  // 签名: drmp3_init(mp3, onRead, onSeek, onTell, onMeta, pUserData, allocCb)
  if (!drmp3_init(s_mp3, mp3ReadCb, mp3SeekCb, mp3TellCb, nullptr, &s_file, nullptr)) return false;
  s_rate = s_mp3->sampleRate;
  s_ch   = s_mp3->channels;
  s_bits = 16;
  s_srcCh = s_ch;                 // MP3 最多 2 声道, 这里只为字段一致
  return s_rate > 0 && s_ch >= 1 && s_ch <= 2;
}

static int mp3Read(int16_t* out, int maxFrames) {
  drmp3_uint64 n = drmp3_read_pcm_frames_s16(s_mp3, (drmp3_uint64)maxFrames, out);
  if (n == 0) return -2;
  if (s_ch == 1)
    for (int i = (int)n - 1; i >= 0; i--) { out[i * 2] = out[i]; out[i * 2 + 1] = out[i]; }
  return (int)n;
}

// ==================== WAV (16 / 24bit PCM 直读) ====================
static bool wavSetup() {
  SdLockGuard lk;                       // ★ 整个头部解析期间持锁 (只读几十字节)
  if (!lk.held) return false;
  uint8_t hdr[12];
  if (!s_file.seek(0)) return false;
  if (readFull(s_file, hdr, 12) != 12) return false;
  if (memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) return false;

  bool gotFmt = false, gotData = false;
  while (true) {
    uint8_t ch[8];
    if (readFull(s_file, ch, 8) != 8) break;
    const uint32_t size = rd32le(ch + 4);
    if (!memcmp(ch, "fmt ", 4)) {
      uint8_t fm[16];
      if (readFull(s_file, fm, 16) != 16) return false;
      const uint16_t afmt = rd16le(fm);
      s_ch   = rd16le(fm + 2);
      s_rate = rd32le(fm + 4);
      s_bits = rd16le(fm + 14);
      gotFmt = true;
      if (afmt != 1) { Serial.printf("[音频] WAV 非 PCM (%u)\n", (unsigned)afmt); return false; }
      if (s_bits != 16 && s_bits != 24) {
        Serial.printf("[音频] WAV %ubit 不支持 (仅 16/24bit)\n", (unsigned)s_bits);
        return false;
      }
      if (size > 16) s_file.seek(s_file.position() + size - 16);
    } else if (!memcmp(ch, "data", 4)) {
      gotData = true;
      break;
    } else {
      s_file.seek(s_file.position() + size + (size & 1));
    }
  }
  s_srcCh = s_ch;                 // WAV 也只支持 1/2 声道, 字段保持一致
  return gotFmt && gotData && s_rate > 0 && s_ch >= 1 && s_ch <= 2;
}

static int wavRead(int16_t* out, int maxFrames) {
  SdLockGuard lk;                       // ★ WAV 是解码任务直读卡 → 必须过互斥
  if (!lk.held) return -1;
  // ---- 24bit PCM: 3 字节小端 → 符号扩展 → 左对齐 32bit → 抖动降 16bit ----
  if (s_bits == 24) {
    if (!s_wav24) return -1;
    const int ch = s_ch;
    const size_t want = (size_t)maxFrames * (size_t)ch * 3u;
    const int n = (int)readFull(s_file, s_wav24, want);
    if (n <= 0) return -2;
    const int frames = n / (ch * 3);
    if (frames <= 0) return -2;
    if (ch == 1) {
      for (int i = 0; i < frames; i++) {
        const uint8_t* p = s_wav24 + (size_t)i * 3;
        int32_t v = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16));
        if (v & 0x800000) v -= 0x1000000;
        int16_t x = ditherToS16((int32_t)((uint32_t)v << 8));
        out[i * 2] = x; out[i * 2 + 1] = x;
      }
    } else {
      for (int i = 0; i < frames * 2; i++) {
        const uint8_t* p = s_wav24 + (size_t)i * 3;
        int32_t v = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16));
        if (v & 0x800000) v -= 0x1000000;
        out[i] = ditherToS16((int32_t)((uint32_t)v << 8));
      }
    }
    return frames;
  }

  // ---- 16bit PCM ----
  if (s_ch == 2) {
    const int n = (int)s_file.read((uint8_t*)out, (size_t)maxFrames * 4);
    if (n <= 0) return -2;
    return n / 4;
  }
  const int n = (int)s_file.read((uint8_t*)out, (size_t)maxFrames * 2);
  if (n <= 0) return -2;
  const int frames = n / 2;
  for (int i = frames - 1; i >= 0; i--) { out[i * 2] = out[i]; out[i * 2 + 1] = out[i]; }
  return frames;
}

// ==================== 打开 / 关闭 / 读取 ====================
static void srcClose() {
  preStop();                    // ★ 先停预读再关文件, 否则生产者可能正在读已关闭的 File
  if (s_type == SRC_MP3 && s_mp3) drmp3_uninit(s_mp3);
  if (s_flac) { drflac_close(s_flac); s_flac = nullptr; }
  if (s_file) {
    SdLockGuard lk;             // ★ 关文件也必须过 SD 互斥 (主循环可能正在写卡)
    if (lk.held) s_file.close();
  }
  s_type = SRC_NONE;
  s_rate = 0; s_ch = 0; s_bits = 0; s_srcCh = 0; s_avgN = 1;
}

static bool srcOpen(const char* path) {
  srcClose();
  // ★ 打开文件前先确保 SD 卡已挂载:
  //   主循环的空闲断电 (main.cpp 的 sdTick) 会卸载卡省电, 而 play() 是**异步**的
  //   —— 真正打开文件发生在解码任务里, 那时卡可能已经被断了。
  //   这里兜底一次按需上电, 任何调用路径都不会撞上 "File system is not mounted"。
  if (s_sdEnsureHook && !s_sdEnsureHook()) {
    Serial.println("[音频] ✗ SD 未就绪 (上电失败), 打不开文件");
    return false;
  }
  {
    SdLockGuard lk;             // ★ 打开文件同样过 SD 互斥
    if (!lk.held) { Serial.println("[音频] SD 忙, 打开失败"); return false; }
    s_file = stg::open(path, FILE_READ);
  }
  if (!s_file) { Serial.printf("[音频] 打开失败: %s\n", path); return false; }

  // ★ 2026-11-11: 打开新文件后强制重置预读状态。
  //   上一首可能残留 s_preBase / s_preRd (同步读路径下没人清), flacTellCb 会把
  //   残留值当"已读位置"报给 dr_flac → 它以为已经读过 N 字节, 直接从中间开始。
  s_preBase  = 0;
  s_preRd    = 0;
  s_preWr    = 0;
  s_preEof   = false;
  s_preReset = false;
  s_file.seek(0);

  const char* dot = strrchr(path, '.');
  bool ok = false;
  SrcType t = SRC_NONE;
  if      (dot && !strcasecmp(dot, ".wav"))  { ok = wavSetup();  t = SRC_WAV;  }
  else if (dot && !strcasecmp(dot, ".flac")) { ok = flacSetup(); t = SRC_FLAC; }
  else if (dot && !strcasecmp(dot, ".mp3"))  { ok = mp3Setup();  t = SRC_MP3;  }
  if (!ok) { srcClose(); return false; }
  s_type = t;

  // 整数倍降采样因子 (2 的幂, 上限 8): 192k→4:1→48k, 96k→2:1→48k, 44.1k→1:1
  s_avgN = 1;
  while (s_rate / (uint32_t)s_avgN > 48000u && s_avgN < 8) s_avgN *= 2;

  s_rsPos = 0; s_rsInGlobal = 0; s_rsHist[0] = s_rsHist[1] = 0;
  const uint32_t eff = s_rate / (uint32_t)s_avgN;
  s_rsInc = ((uint64_t)eff << 16) / s_outRate;
  if (!s_rsInc) s_rsInc = 1;

  snprintf(s_curPath, sizeof(s_curPath), "%s", path);   // 记住当前曲目 (自检重开时要用)

  Serial.printf("[音频] %s | %uHz %ubit %uch → %uHz%s\n", path,
                (unsigned)s_rate, (unsigned)s_bits, (unsigned)s_ch, (unsigned)s_outRate,
                s_avgN > 1 ? " (先整数倍降采样)" : "");
  return true;
}

static int srcRead(int16_t* out, int maxFrames) {
  switch (s_type) {
    case SRC_WAV:  return wavRead(out, maxFrames);
    case SRC_FLAC: return flacRead(out, maxFrames);
    case SRC_MP3:  return mp3Read(out, maxFrames);
    default:       return -1;
  }
}

// ==================== 降采样 / 重采样 ====================
// N:1 平均降采样 (n 恒为 2 的幂 → 用移位代替除法, Xtensa 没有硬件除法)
static int downsampleAvg(const int16_t* in, int inFrames, int16_t* out, int n) {
  const int outF = inFrames / n;
  int shift = 0;
  while ((1 << shift) < n) shift++;
  for (int i = 0; i < outF; i++) {
    int32_t sl = 0, sr = 0;
    const int16_t* p = in + (size_t)i * n * 2;
    for (int j = 0; j < n; j++) { sl += p[j * 2]; sr += p[j * 2 + 1]; }
    out[i * 2]     = (int16_t)(sl >> shift);
    out[i * 2 + 1] = (int16_t)(sr >> shift);
  }
  return outF;
}

// 16.16 定点线性插值重采样 → OUT_RATE
static int rsConvert(const int16_t* in, int inFrames) {
  if (!s_rsOut || inFrames <= 0) return 0;
  int o = 0;
  while (o < RS_MAX) {
    const uint32_t gi = (uint32_t)(s_rsPos >> 16);
    const uint32_t f  = (uint32_t)(s_rsPos & 0xFFFF);
    const int64_t idx = (int64_t)gi - (int64_t)s_rsInGlobal;
    if (idx + 1 >= inFrames) break;
    int16_t l0, r0;
    if (idx == -1) { l0 = s_rsHist[0]; r0 = s_rsHist[1]; }
    else           { l0 = in[idx * 2];  r0 = in[idx * 2 + 1]; }
    const int16_t l1 = in[(idx + 1) * 2], r1 = in[(idx + 1) * 2 + 1];
    s_rsOut[o * 2]     = (int16_t)(l0 + (((int32_t)(l1 - l0) * (int32_t)f) >> 16));
    s_rsOut[o * 2 + 1] = (int16_t)(r0 + (((int32_t)(r1 - r0) * (int32_t)f) >> 16));
    o++;
    s_rsPos += s_rsInc;
  }
  s_rsHist[0] = in[(inFrames - 1) * 2];
  s_rsHist[1] = in[(inFrames - 1) * 2 + 1];
  s_rsInGlobal += (uint32_t)inFrames;
  return o;
}

// ==================== 解码任务 (Core1) ====================
static void audioTask(void*) {
  uint32_t yieldCnt = 0;
  for (;;) {
    if (s_reqStop) {
      s_reqStop = false;
      srcClose();
      ringReset();
      s_srcOk = false;
      s_playing = false;
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (s_reqPlay) {
      s_reqPlay = false;
      char path[sizeof(s_reqPath)];
      memcpy(path, s_reqPath, sizeof(path));
      srcClose();
      const bool ok = srcOpen(path);
      ringReset();
      s_outFrames = 0;
      s_underruns = 0;
      s_manualStart = false;
      s_paused    = false;
      s_srcOk     = ok;
      s_playing   = ok;
      // ★ 2026-12-08 按需求: >96kHz 或 >24bit 的曲目打开后**默认暂停**,
      //   等用户按 MID 再开播。这类文件解码量是 44.1k/16bit 的数倍, 在蓝牙协商 /
      //   整屏灰度刷新期间直接开播容易互相抢 CPU, 出现卡顿甚至阻塞。
      if (ok && (s_rate > 96000u || s_bits > 24u)) {
        s_manualStart = true;
        s_paused      = true;
        Serial.printf("[音频] ⚠ %uHz %ubit 高规格 → 默认暂停 (按 MID 开始播放)\n",
                      (unsigned)s_rate, (unsigned)s_bits);
      }
      continue;
    }

    if (!s_srcOk) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    if (s_paused) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    if (!s_decBuf) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }

    // 单次解码帧数: 由重采样输出上限反推, 注意时基 (源帧数 = 降采样后帧数 × avgN)
    int maxIn = DEC_FRAMES;
    const uint32_t eff = s_rate / (uint32_t)s_avgN;
    if (eff > s_outRate) {
      int limEff = (int)((uint64_t)RS_MAX * s_outRate / eff);
      if (limEff < 32) limEff = 32;
      const int limSrc = limEff * s_avgN;
      if (limSrc < maxIn) maxIn = limSrc;
    }

    int frames = srcRead(s_decBuf, maxIn);
    if (frames <= 0) {                 // -1 错误 / -2 文件尾
      srcClose();
      ringReset();
      s_srcOk = false;
      s_playing = false;
      continue;
    }

    const int16_t* src = s_decBuf;
    if (s_avgN > 1 && s_avgBuf) {
      frames = downsampleAvg(s_decBuf, frames, s_avgBuf, s_avgN);
      src = s_avgBuf;
    }
    if (frames <= 0) continue;

    const int of = rsConvert(src, frames);
    if (of <= 0) continue;

    const uint32_t bytes = (uint32_t)of * 4;
    uint32_t off = 0;
    while (off < bytes) {
      const uint32_t n = ringWrite((uint8_t*)s_rsOut + off, bytes - off);
      if (n == 0) vTaskDelay(pdMS_TO_TICKS(2));    // 环缓满: 让出等消费
      off += n;
    }
    s_outFrames += (uint32_t)of;

    // 吞吐诊断: 每秒更新一次实际产出帧率与 SD 读速率 (供 GUI/串口查看)
    if (millis() - s_decTpAt >= 1000UL) {
      const uint32_t produced = s_outFrames - s_decTpLast;
      s_decFps    = (s_decFps * 3 + produced) / 4;    // 一阶平滑, 别被单次抖动带偏
      s_decTpLast = s_outFrames;
      s_sdRate    = s_sdBytes - s_sdTpLast;
      s_sdTpLast  = s_sdBytes;
      s_sdUsRate  = s_sdUs - s_sdUsTpLast;
      s_sdUsTpLast = s_sdUs;
      s_decTpAt   = millis();
    }

    if (++yieldCnt >= 64) { yieldCnt = 0; vTaskDelay(1); }   // 防 CPU1 空闲任务被饿死
  }
}

// ==================== 任务 / 热缓冲: 按需创建 + 空闲释放 ====================
// ★ 2026-10-22: 内部 RAM 总共才 ~300KB, 音频的**任务栈 (20KB) + 热缓冲 (12.8KB)**
//   不该在"不听音乐"时一直占着。现在改为:
//     · 进入音乐上下文 (musicMemTick) / play() → ensureTasks() 创建
//     · 离开音乐上下文 → releaseIdle() 立即删除任务并释放热缓冲
//   两者都幂等; 任务删除后 stopSync()/play() 等已有判空保护, 不会崩。
// ============================================================
static TaskHandle_t s_audioTask = nullptr;
// (s_preTask 已上移到预读缓冲变量区, 供 flacSetup 判断预读是否可用)

bool ensureTasks() {
  if (!s_rsOut)  s_rsOut  = (int16_t*)acAlloc(RS_MAX * 2 * sizeof(int16_t), false);
  if (!s_decBuf) s_decBuf = (int16_t*)acAlloc(DEC_FRAMES * 2 * sizeof(int16_t), false);
  if (!s_rsOut || !s_decBuf) {
    Serial.println("[音频] ✗ 内部 RAM 热路径缓冲分配失败");
    return false;
  }
  // 解码任务栈 16KB: drflac_open() 会在栈上放 drflac_init_info, 栈不够会 canary 复位
  if (!s_audioTask &&
      xTaskCreatePinnedToCore(audioTask, "audioDec", 16384, nullptr, 3, &s_audioTask, 1) != pdPASS) {
    Serial.println("[音频] ✗ 解码任务创建失败");
    return false;
  }
  // 预读任务: Core1, 优先级 4 (略高于解码 3)
  if (!s_preTask &&
      xTaskCreatePinnedToCore(preReadTask, "sdPre", 4096, nullptr, 4, &s_preTask, 1) != pdPASS) {
    Serial.printf("[音频] ⚠ 预读任务创建失败 (退回同步读), 内部堆 %u 字节\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    // ★ 必须把 s_preRun 落下来 —— 否则 flacReadCb 会以为有人在填 PSRAM 缓冲,
    //   死等数据; 而 s_preEof 也不会被置位, drflac_open 会永久卡住。
    s_preRun = false;
  }
  return true;
}

void releaseIdle() {
  if (!s_audioTask && !s_preTask && !s_rsOut && !s_decBuf) return;
  stopSync();                                  // 先让任务收工
  if (s_audioTask) { vTaskDelete(s_audioTask); s_audioTask = nullptr; }
  if (s_preTask)   { vTaskDelete(s_preTask);   s_preTask   = nullptr; }
  vTaskDelay(pdMS_TO_TICKS(20));               // 让 IDLE 回收任务栈
  acFree(s_rsOut,  RS_MAX * 2 * sizeof(int16_t));
  acFree(s_decBuf, DEC_FRAMES * 2 * sizeof(int16_t));
  Serial.printf("[音频] 空闲释放 (任务栈 + 热缓冲) → 内部堆 %u 字节\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

// ==================== 公共 API ====================
bool init() {
  // ★ SD 互斥锁必须先建好: 解码/预读任务一起来就要用它
  if (!s_sdMutex) s_sdMutex = xSemaphoreCreateMutex();
  if (!s_sdMutex) Serial.println("[音频] ⚠ SD 互斥锁创建失败 (SD 访问将不加锁)");
  // ★ 任务/热缓冲不在开机创建:
  //   由 ensureTasks() 在**进入音乐上下文**时创建, releaseIdle() 离开时销毁,
  //   平时不占那 33KB 内部 RAM。
  Serial.println("[音频] 初始化完成 (任务与缓冲按需创建, 不在开机占用)");
  return true;
}

// ============================================================
// PSRAM 让出 / 恢复
// ------------------------------------------------------------
//   前提: ESP32 的 PSRAM 经 MMU 映射后**最多只有 4MB 能用** (8MB 的片子也只能当
//         4MB)。音频的"预读 2MB + 环缓 128KB"不该常驻 —— 音乐与阅读不同时使用,
//         所以大块只在音乐上下文里持有。
//   做法: init() 不分配任何 PSRAM; ensureMem() 在**第一次要用**时申请
//         (play() 与 main.cpp 的"进入音乐上下文"两条路都会调),
//         yieldMem() 离开音乐上下文时把**全部**大块还回堆 (先 stopSync 停播放)。
//         → 播放能力一点没减 (预读依然是 2MB), 只是"不再同时占着"。
//   ★ 安全性: 释放后 a2dpDataCb / ringRead / ringWrite / flacReadCb /
//     flacRead / wavRead(24bit) / downsampleAvg / preReadTask
//     都有对应的空指针判断, 所以"缓冲不在"只会表现为"没在放音"或
//     "退回降级路径", 不会崩。
// ============================================================
void yieldMem() {
  stopSync();                                  // 先停干净: 两个任务都不能再碰这些缓冲
  const uint32_t before = s_memBytes;
  acFree(s_ring,   RING_SIZE);
  acFree(s_preBuf, PRE_BYTES);
  acFree(s_avgBuf, AVG_BYTES);
  acFree(s_flac32, FLAC32_BYTES);
  acFree(s_wav24,  WAV24_BYTES);
  if (before != s_memBytes)
    Serial.printf("[音频] 让出 PSRAM %uKB (环缓 + 预读 + 辅助) → 现持 %u 字节, PSRAM 空闲 %u 字节\n",
                  (unsigned)((before - s_memBytes) >> 10), (unsigned)s_memBytes,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

// 需要时把大缓冲拿回来 (play() 会自动调; main.cpp 进音乐上下文时也会调)
//   ★ 幂等: 已经拿到的块不会再申请; 只申请缺的那几块。
bool ensureMem() {
  const bool first = (!s_ring && !s_preBuf);   // 本次是"从零到有" → 打一条汇总日志
  if (!s_ring)   s_ring   = (uint8_t*)acAlloc(RING_SIZE, true);
  if (!s_preBuf) s_preBuf = (uint8_t*)acAlloc(PRE_BYTES, true);
  if (!s_avgBuf) s_avgBuf = (int16_t*)acAlloc(AVG_BYTES, true);
  if (!s_flac32) s_flac32 = (int32_t*)acAlloc(FLAC32_BYTES, true);
  if (!s_wav24)  s_wav24  = (uint8_t*)acAlloc(WAV24_BYTES, true);

  if (!s_ring) {
    Serial.println("[音频] ✗ 环缓冲分配失败 (PSRAM 不足), 无法播放");
    return false;
  }
  if (first)
    Serial.printf("[音频] 申请 PSRAM 缓冲: 环缓 %uKB + 预读 %uKB + 辅助 %uKB"
                  " → 音频缓冲总计 %u 字节, PSRAM 空闲 %u 字节\n",
                  (unsigned)(RING_SIZE >> 10), (unsigned)(PRE_BYTES >> 10),
                  (unsigned)((AVG_BYTES + FLAC32_BYTES + WAV24_BYTES) >> 10),
                  (unsigned)s_memBytes,
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  if (!s_preBuf)
    Serial.println("[音频] ⚠ 预读缓冲没拿到 (PSRAM 紧), 本次退回同步读");
  if (!s_avgBuf || !s_flac32 || !s_wav24)
    Serial.println("[音频] ⚠ 辅助缓冲不全 (PSRAM 紧): 24bit / 降采样会走降级路径");
  return true;
}

void play(const char* path) {
  if (!path || !path[0]) return;
  // ★ 任务/热缓冲可能已被 releaseIdle() 回收 (离开音乐上下文时) → 这里补建
  if (!ensureTasks()) {
    Serial.println("[音频] ✗ 解码任务未就绪, 本次起播取消");
    return;
  }
  // ★ 缓冲可能被 yieldMem 让出去了 → 这里补回来; 真拿不到就别起播
  //   (否则解码任务会"假装播放": ringWrite 在无环缓时直接丢数据, 用户只看到没声音)
  if (!ensureMem()) {
    Serial.println("[音频] ✗ PSRAM 不足, 本次起播取消");
    return;
  }
  snprintf(s_reqPath, sizeof(s_reqPath), "%s", path);   // 先写路径
  s_reqPlay = true;                                     // 再置标志
}

void stop()       { s_reqStop = true; s_manualStart = false; }
void setPaused(bool on) {
  s_paused = on;
  if (!on) s_manualStart = false;   // ★ 用户手动继续 → 解除"待开始播放"状态
}
bool needManualStart() { return s_manualStart; }

// ★ 同步停止: 等解码任务真的处理完 stop 请求, 再兜底等一次预读退出。
//   供"要自己读 SD"的调用方使用 (封面解码 / 曲库解析), 避免两个任务同时读卡。
void stopSync() {
  // ★ 大缓冲还没申请 (= 开机后没进过音乐页 / 已被 yieldMem 让出去) → 没有播放要停。
  //   注意: 能起播的前提就是 ensureMem() 拿到了环缓, 所以"环缓为空"⇒"必然没在放"。
  if (!s_ring) return;
  s_reqStop = true;
  for (int i = 0; i < 300 && s_reqStop; i++) vTaskDelay(2);   // 最多等 600ms
  preStop();                              // 兜底: 确保生产者已从文件读里退出
}

// ★ SD 访问互斥: 见 AudioCore.h 的说明。
//   锁没建起来时一律"放行" —— 宁可退化回旧行为, 也不要让主循环卡死。
bool sdLock(uint32_t timeoutMs) {
  if (!s_sdMutex) return true;
  return xSemaphoreTake(s_sdMutex, pdMS_TO_TICKS(timeoutMs)) == pdTRUE;
}
void sdUnlock() {
  if (s_sdMutex) xSemaphoreGive(s_sdMutex);
}

bool     isPlaying()  { return s_playing; }
bool     isPaused()   { return s_paused; }
uint32_t outFrames()  { return s_outFrames; }
uint32_t underruns()  { return s_underruns; }
uint32_t outRate()    { return s_outRate; }

// 手动指定输出采样率 (等价于 BTAudio 的 `R<Hz>` 命令); 会重开当前曲目
void setOutRate(uint32_t hz) {
  if (hz >= 8000 && hz <= OUT_RATE_MAX) {
    s_outRate = hz;
    if (s_curPath[0]) play(s_curPath);
  }
}

// 吞吐诊断 (供 GUI 状态行 / 串口显示)
uint32_t decFps()      { return s_decFps; }
uint32_t sdRate()      { return s_sdRate; }
uint32_t sdUsRate()    { return s_sdUsRate; }
uint32_t streamBytes() { return s_streamBytes; }

// ★ 输出端(数字)音量 —— GUI 负责持久化到 NVS。
//   档位 → 16.16 定点增益查表 (对数感知曲线), 回调里只做一次乘法。
//   不能按档位线性缩放: 线性会把低档压死 (1/21 ≈ −26dB, 基本听不见)。
//
//   曲线**严格等比**: 档 1 = 2148 (−30dB), 档 21 = 65536 (0dB),
//   每档 ×1.18638 = +1.48dB, 20 个间隔完全均匀 —— 相邻两档的听感变化一致。
#define VOL_MAX_TABLE 21                 // 表覆盖 0..21 共 22 档
static const uint32_t VOL_GAIN_Q16[VOL_MAX_TABLE + 1] = {
  0,      /*  0 静音 */
  2148,   /*  1 −29.7dB */
  2548,   /*  2 */
  3023,   /*  3 */
  3587,   /*  4 */
  4255,   /*  5 −23.8dB */
  5048,   /*  6 */
  5989,   /*  7 */
  7105,   /*  8 */
  8430,   /*  9 −17.8dB */
  10001,  /* 10 */
  11865,  /* 11 */
  14076,  /* 12 */
  16699,  /* 13 −11.9dB */
  19812,  /* 14 */
  23504,  /* 15 */
  27885,  /* 16 */
  33082,  /* 17  −5.9dB */
  39248,  /* 18 */
  46562,  /* 19 */
  55241,  /* 20  −1.5dB */
  65536   /* 21 满档 = 0dB (不缩放) */
};

void setVolume(uint8_t vol, uint8_t maxVol) {
  if (maxVol == 0) maxVol = 1;
  if (vol > maxVol) vol = maxVol;
  s_volMax = maxVol;
  s_vol    = vol;

  // 只有 0..21 这一套表; GUI 的 VOL_MAX 就是 21。若将来改档位数,
  // 这里按比例折算到表上, 保证曲线形状不变。
  int idx = (maxVol == VOL_MAX_TABLE) ? (int)vol
                                      : (int)((uint32_t)vol * VOL_MAX_TABLE / maxVol);
  if (idx < 0) idx = 0;
  if (idx > VOL_MAX_TABLE) idx = VOL_MAX_TABLE;
  s_gainQ16 = (vol == 0) ? 0 : VOL_GAIN_Q16[idx];

  // 便于现场确认音量确实作用在**本机输出端** (而不是依赖耳机的 AVRCP 绝对音量)
  Serial.printf("[音量] 输出端增益 %d/%d 档 → %d%%\n",
                (int)s_vol, (int)s_volMax, (int)((s_gainQ16 * 100) >> 16));
}
uint8_t volume()    { return s_vol; }
uint8_t volumeMax() { return s_volMax; }

void setMonoMix(bool on) {
  s_monoMix = on;
  Serial.printf("[音频] 声道融合 %s\n", on ? "开 (左右混合成单声道)" : "关");
}
bool monoMix() { return s_monoMix; }

int32_t a2dpDataCb(uint8_t* buf, int32_t len) {
  if (!buf || len <= 0) return 0;

  // ---- SBC 采样率自检 ----
  // 统计 2 秒窗口内编码器索要的总字节: 16bit 立体声下 字节/秒 = 采样率 × 4。
  // 吸附到标准采样率 (误差 <3% 才认); 若与当前喂入值不一致, 自动切换并重开当前曲目 ——
  // 谈成 48k 却按 44.1k 喂会持续欠载/卡死 (见 IDF issue #5997)。
  {
    static uint32_t      accBytes = 0;
    static unsigned long winStart = 0;
    static bool          autoDone = false;
    accBytes += (uint32_t)len;
    const unsigned long now = millis();
    if (winStart == 0) winStart = now;
    if (now - winStart >= 2000UL) {
      const uint32_t rate = (uint32_t)((uint64_t)accBytes * 1000ULL / (now - winStart)) / 4u;
      accBytes = 0;
      winStart = now;
      if (!autoDone && rate > 8000 && rate < 100000) {
        static const uint32_t cand[] = { 16000, 22050, 24000, 32000, 44100, 48000 };
        uint32_t best = cand[0], bestD = 0xFFFFFFFF;
        for (unsigned i = 0; i < sizeof(cand) / sizeof(cand[0]); i++) {
          const uint32_t d = (rate > cand[i]) ? (rate - cand[i]) : (cand[i] - rate);
          if (d < bestD) { bestD = d; best = cand[i]; }
        }
        if (bestD * 100 / best < 3) {
          autoDone = true;
          Serial.printf("\n[SBC] 实测编码器索取 %u 字节/秒 → 协商采样率 ≈ %u Hz\n",
                        (unsigned)(rate * 4), (unsigned)best);
          if (best != s_outRate) {
            Serial.printf("[SBC] 与当前喂入的 %u Hz 不一致 → 自动改用 %u Hz 重新起播\n",
                          (unsigned)s_outRate, (unsigned)best);
            s_outRate = best;
            if (s_curPath[0]) play(s_curPath);      // 用新采样率重开当前曲目
          } else {
            Serial.printf("[SBC] 与当前喂入一致 (%u Hz), 无需调整\n", (unsigned)s_outRate);
          }
        }
      }
    }
  }

  // 没在播 / 暂停 / 环缓还没建好 → 补静音, 保证 A2DP 不断流
  if (!s_playing || !s_ring || s_paused) {
    memset(buf, 0, (size_t)len);
    return len;
  }
  const uint32_t n = ringRead(buf, (uint32_t)len);
  if (n < (uint32_t)len) {
    memset(buf + n, 0, (size_t)len - n);
    s_underruns++;
  }

  // ★ 2026-12-08: 声道融合 —— 左右取平均后同时写回, 变成单声道送两只耳
  if (s_monoMix && n >= 4) {
    int16_t* p = (int16_t*)buf;
    const uint32_t frames = n >> 2;                 // 16bit 立体声帧数
    for (uint32_t i = 0; i < frames; i++) {
      const int32_t m = ((int32_t)p[i * 2] + (int32_t)p[i * 2 + 1]) >> 1;
      p[i * 2]     = (int16_t)m;
      p[i * 2 + 1] = (int16_t)m;
    }
  }

  // ★ 输出端数字音量: 增益在 setVolume() 里按对数曲线算好 (s_gainQ16),
  //   这里只做乘法。满音量时增益恰为 65536 → 整段跳过, 不增加实时回调开销。
  //   注意: 全程不碰 AVRCP 绝对音量 (很多耳机不支持), 音量完全由本机输出端控制。
  if (s_gainQ16 != 65536 && n >= 4) {
    const int32_t gain = s_gainQ16;
    int16_t*      p    = (int16_t*)buf;
    const int     cnt  = (int)(n >> 1);
    for (int i = 0; i < cnt; i++) p[i] = (int16_t)(((int32_t)p[i] * gain) >> 16);
  }

  s_streamBytes += (uint32_t)len;
  return len;
}

}  // namespace ac
