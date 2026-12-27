// ============================================================
// 音频解码器实现编译单元 (WAV 直读 / FLAC / MP3)
// ------------------------------------------------------------
// 许可证 (宽松, 无传染性, 适合半开源产品):
//   dr_flac.h  — David Reid dr_libs, 公有领域 (public domain)
//   dr_mp3.h   — David Reid dr_libs, 公有领域 (public domain)
// 注意: 不要引入 ESP32-audioI2S (GPL), 避免许可证传染。
// ============================================================

// ★★ DR_FLAC_BUFFER_SIZE 只能用默认值, 千万不要为了"减少 SD 读次数"把它改大 ★★
// ------------------------------------------------------------
// 踩过的坑 (2026-10-01, 真机 Stack canary 崩溃):
//   这个宏会撑大 drflac_bs.cacheL2[] 数组, 而 drflac_bs 被 **drflac_init_info
//   内嵌**, drflac_open() 又在**栈上**声明 drflac_init_info, drflac__init_private()
//   还要 memset 整个结构体 (dr_flac.h:7943):
//
//       drflac_open()                     → drflac_init_info init;   // 栈上!
//         drflac__init_private(&init,...) → DRFLAC_ZERO_MEMORY(pInit, sizeof(*pInit));
//
//   所以设成 16384 就等于在 audioDec 任务栈上一次性 memset 16KB+,
//   而该任务栈只有 16KB → "Stack canary watchpoint triggered (audioDec)",
//   backtrace 停在 drflac_open 里的 memset。
//
//   减少 SD 读次数的正确做法是**在外层加大块预读窗口**
//   (见 main.cpp 的 FLAC_WIN_BYTES / flacReadCb) —— 那里用的是堆上的 PSRAM,
//   不占栈。有了预读窗口后, 这里的 4KB 只是"从内存窗口往 dr_flac 搬"的粒度,
//   已经完全不碰 SD, 保留默认值即可。
#define DR_FLAC_BUFFER_SIZE 4096

// ★ 关掉逐字节的 CRC-16 校验: dr_flac 给**每个读入字节**都算一遍 CRC,
//   对播放场景是纯额外开销。代价是文件损坏时不再报错、而是把噪声播出来
//   (正常音乐文件无影响)。想恢复完整性校验把这行注释掉即可
//   (顺带也会恢复 seek 的二分查找能力)。
#define DR_FLAC_NO_CRC

#define DR_FLAC_IMPLEMENTATION
#include "dr_flac.h"

#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"
