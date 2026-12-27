// ============================================================
// LiwareElectron Gen1 Standard — 音频核心 (AudioCore)
// ------------------------------------------------------------
// 从 modules/BTAudio 移植的音频解码 + A2DP 推流部分, 适配到 GUI 固件:
//   · 解码任务 (Core1) 把 WAV / FLAC / MP3 解成 16bit 立体声,
//     需要时先做整数倍降采样 (2/4/8:1) 再用 16.16 定点线性插值重采样到 44.1kHz;
//   · 结果写进 PSRAM 环形缓冲 (无锁 SPSC);
//   · A2DP Source 的数据回调从环缓冲取 PCM (回调由 BtCore 注册)。
//
// ★ 与 GUI 的分工: GUI 只调 play() / stop() / setPaused(), 不碰内部状态。
//
// ★ 为什么解码必须独立任务: 墨水屏整屏全刷要 3.4s, 期间 Arduino loop 被阻塞;
//   解码任务优先级 (3) 高于 loop (1), 所以在 Core1 上不会被饿死, 播放不断流。
//
// ★ 命名空间 ac: 避免与 GUI 的一堆全局名冲突。
// ============================================================
#ifndef AUDIOCORE_H
#define AUDIOCORE_H

#include <Arduino.h>

namespace ac {

// 初始化: 只建 SD 互斥锁, **不创建任务/缓冲** (在 setup() 里调用一次)。
//   ★ 2026-10-22: 内部 RAM 只有 ~300KB, 音频任务栈 (22KB) 与热缓冲 (12.8KB)
//     改为进入音乐上下文时 ensureTasks() 创建, 离开时 releaseIdle() 销毁。
bool init();

// ★ 任务/热缓冲按需创建与空闲释放 (幂等; 任务不在时 stopSync()/play() 等有判空保护)
bool ensureTasks();
void releaseIdle();

// 请求播放某个音频文件 (相对 SD 挂载点的路径, 如 "/Music/a.flac")。
// 异步: 立刻返回, 实际打开/解码由解码任务完成。
void play(const char* path);

// 停止播放并关闭文件
void stop();

// ★ 停止播放并**等到真正停下来** (解码任务收工 + 预读任务退出文件读)。
//   读 SD 之前必须保证没有别的任务在读它 —— SD_MMC 不是线程安全的,
//   两个任务同时读会出现 sdmmc_read_blocks failed (实测)。
void stopSync();

// ============================================================
// ★★ PSRAM 让出 / 恢复 (2026-10-14 新增, 2026-10-15 改为"开机不占") ★★
// ------------------------------------------------------------
//   为什么需要: ESP32 的 PSRAM 经 MMU 映射后**最多只有 4MB 可用** (8MB 的片子
//   也只能当 4MB 用)。音频的"预读 2MB + 环缓 128KB + 辅助 20KB"原来一开机就
//   占掉 2.16MB —— 没进音乐页也占着, 阅读器/图库想要 MB 级缓冲必然失败。
//   设计前提: **音乐与阅读不同时使用** —— 所以进阅读器/图库之前把大块让出去,
//   下次要用音频时 ensureMem() 自动重新分配, 播放能力完全不变 (预读依然是 2MB)。
//
//   yieldMem():  停播放 + 释放全部 PSRAM 大块 (可反复调用, 幂等, 无占用时零日志)
//   ensureMem(): 确保大块都在 (play() 内部已自动调用; 进音乐上下文时也会调)
//   ★ init() 之后、首次 ensureMem() 之前, 这些缓冲都是 nullptr —— 所有使用点
//     都有判空保护, 表现为"没在放音"或降级路径, 不会崩。
// ============================================================
void yieldMem();
bool ensureMem();

// ★ SD 按需上电钩子: 主循环空闲时会卸载卡省电, 而"打开音频文件"是**异步**发生在
//   解码任务里的 —— 所以 srcOpen 之前会回调这个钩子确保卡已挂载,
//   否则就是 "[E][vfs_api.cpp:24] open(): File system is not mounted"。
//   main.cpp 在 setup() 里注入 sdEnsure()。
void setSdEnsureHook(bool (*fn)());

// ============================================================
// ★★ SD 访问互斥 (2026-10-13 新增) ★★
// ------------------------------------------------------------
//   为什么需要: SD_MMC **不是线程安全的**。播放时卡上有两类读者:
//     · FLAC 播放 → 预读任务 (Core1/P4) 一直在 s_file.read 大块数据;
//     · MP3/WAV 播放 → 解码任务 (Core1/P3) 直接 s_file.read。
//   主循环这时若也去动卡 (歌词同步偏移存档 / 封面解码 / 曲库扫描),
//   两边就会同时下发 sdmmc 传输 → 实测表现为
//     "在歌词页按 UP/DN 直接死机"、"进入播放页有时解不出封面"。
//   stopSync() 能解决这件事, 但它会把歌也停掉; 本锁只串行化**文件访问**,
//   音频不中断 (预读缓冲 2MB ≈ 11s, 解码环缓 128KB ≈ 370ms)。
//
//   用法 (任何不在音频任务里的 SD 访问都包住):
//       if (ac::sdLock(1000)) { ...SD 操作...; ac::sdUnlock(); }
//   返回 false = 超时没拿到锁 → **放弃这次 SD 操作**, 绝不要强上。
// ============================================================
bool sdLock(uint32_t timeoutMs = 1000);
void sdUnlock();

// 暂停 / 继续
void setPaused(bool on);

// ★ 数字音量 (vol: 0..maxVol)。**满音量时完全跳过乘法**, 不给推流回调增加任何开销;
//   低于满音量才对 16bit 样本做 16.16 定点增益。音量值由 GUI 持久化 (NVS)。
void    setVolume(uint8_t vol, uint8_t maxVol);
uint8_t volume();
uint8_t volumeMax();

// ★ 2026-12-08: 声道融合 —— 把左右声道平均成单声道后同时推给左右耳
//   (适合单声道录音/人声在单侧的曲目; 只在 A2DP 回调里做一次平均, 开销可忽略)
void setMonoMix(bool on);
bool monoMix();

bool     isPlaying();
bool     isPaused();
// ★ 2026-12-08: 高规格曲目 (>96kHz 或 >24bit) 打开后默认暂停, 等用户手动开始时
//   这里返回 true。setPaused(false) / stop() / 换歌都会清掉它。
//   这样解码任务不会在蓝牙协商/整屏刷新期间抢 CPU 造成阻塞。
bool     needManualStart();
uint32_t outFrames();      // 已产出的输出帧数 (立体声帧)
uint32_t underruns();      // 欠载次数
uint32_t outRate();        // 当前输出采样率 (默认 44100, 会随 A2DP 协商自动调整)
void     setOutRate(uint32_t hz);   // 手动指定输出采样率 (会重开当前曲目)

// 吞吐诊断
uint32_t decFps();         // 解码实际产出帧/秒 (应 ≥ outRate, 否则必然欠载)
uint32_t sdRate();         // 最近 1 秒 SD 读入字节
uint32_t sdUsRate();       // 最近 1 秒 SD 读耗时 us (占空比)
uint32_t streamBytes();    // 累计已推送字节

// A2DP Source 数据回调: 由 BtCore 通过 esp_a2d_source_register_data_callback 注册。
// 返回实际填充的字节数 (不足时补静音, 保证 A2DP 不断流)。
int32_t a2dpDataCb(uint8_t* buf, int32_t len);

}  // namespace ac

#endif  // AUDIOCORE_H
