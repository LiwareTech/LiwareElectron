// ============================================================
// LiwareElectron Gen1 Standard — 统一存储层 (Storage)
// ------------------------------------------------------------
//   目的: 让"没有插入 SD 卡"时，整机透明地改用**机身存储 (SPIFFS)**，
//         阅读 / 音乐 / 图库 / 脚本全部照常工作。
//
//   ★ 判断依据是**卡检测脚 (CD)**，不是"挂载失败":
//        SD_CD_PIN = 37 (经反相器, 高 = 卡在位)
//        高 → 有卡 → 走 SD_MMC (必要时 sdEnsure 挂载)
//        低 → 无卡 → 走 SPIFFS (绝不尝试挂载 SD, 免得每次访问都卡 1 秒)
//     "卡在位但挂载失败"(坏卡) 不回退 —— 由各模块自带的"SD 卡不可用"提示兜住。
//
//   ★ 用法: 原本 `SD_MMC.open(...)` 的地方全部换成 `stg::open(...)` 即可,
//     其余 exists/remove/mkdir/rmdir/rename 同理。
// ============================================================
#ifndef STORAGE_H
#define STORAGE_H

#include <Arduino.h>
#include <FS.h>
#include <SD_MMC.h>
#include <SPIFFS.h>

namespace stg {

// 卡检测脚 (与 main.cpp 的 SD_CD_PIN 保持一致; 经反相器: 高 = 卡在位)
static const int CD_PIN = 37;

static inline bool cardPresent() {
  pinMode(CD_PIN, INPUT);
  // ★ 2026-11-15: GPIO37 是 **input-only** 引脚 —— 它没有内部上拉/下拉,
  //   外部如果没有上下拉电阻, 无卡时引脚是悬空的, 单次读数会随机漂。
  //   这里连读 3 次取多数, 至少滤掉单次毛刺 (硬件上仍建议加 10k 下拉/上拉)。
  int hi = 0;
  for (int i = 0; i < 3; i++) {
    if (digitalRead(CD_PIN) == HIGH) hi++;
    delayMicroseconds(50);
  }
  return hi >= 2;                 // 高 = 卡在位
}

// SD 挂载入口由 main.cpp 注入 (sdEnsure: 上电 + 挂载 + 失败冷却)
static bool (*g_sdEnsureHook)() = nullptr;
static void setSdEnsureHook(bool (*fn)()) { g_sdEnsureHook = fn; }

// 真实 SD 是否可用: 有卡 + 已挂载 (必要时尝试挂一次)
static inline bool sdReady() {
  if (!cardPresent()) return false;
  if (SD_MMC.cardType() != CARD_NONE) return true;      // 已挂载, 直接用
  if (!g_sdEnsureHook) return false;
  const bool ok = g_sdEnsureHook();
  return ok && SD_MMC.cardType() != CARD_NONE;
}

// 机身存储 (SPIFFS) 惰性挂载: 只有无卡时才会被用到
static inline bool spiffsReady() {
  static int8_t st = -1;         // -1 未试, 0 失败, 1 成功
  if (st >= 0) return st == 1;
  st = SPIFFS.begin(true) ? 1 : 0;   // true = 挂载失败时格式化
  if (st == 1) {
    Serial.printf("[存储] SPIFFS 已挂载 (机身存储): 总 %u KB, 已用 %u KB\n",
                  (unsigned)(SPIFFS.totalBytes() / 1024),
                  (unsigned)(SPIFFS.usedBytes() / 1024));
  } else {
    Serial.println("[存储] ⚠ SPIFFS 挂载失败");
  }
  return st == 1;
}

static inline bool usingSpiffs() { return !sdReady() && spiffsReady(); }

// 当前文件系统: 有卡用 SD, 无卡用机身存储
static inline fs::FS* fsys() {
  if (sdReady()) return &SD_MMC;
  if (spiffsReady()) return &SPIFFS;
  return nullptr;
}

// ---- 与 SD_MMC 同名同参的转发 (替换全部直接调用) ----
static inline File open(const char* path, const char* mode = FILE_READ) {
  fs::FS* f = fsys();
  return f ? f->open(path, mode) : File();
}
static inline bool exists(const char* path) {
  fs::FS* f = fsys();
  return f && f->exists(path);
}
static inline bool remove(const char* path) {
  fs::FS* f = fsys();
  return f && f->remove(path);
}
static inline bool mkdir(const char* path) {
  fs::FS* f = fsys();
  return f && f->mkdir(path);
}
static inline bool rmdir(const char* path) {
  fs::FS* f = fsys();
  return f && f->rmdir(path);
}
static inline bool rename(const char* a, const char* b) {
  fs::FS* f = fsys();
  return f && f->rename(a, b);
}

}  // namespace stg

#endif  // STORAGE_H
