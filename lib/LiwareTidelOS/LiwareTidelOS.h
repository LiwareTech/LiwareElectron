/*
*******  LiwareTidelOS v1.0  *******

LiwareTidelOS.h

Header for LiwareTidelOS - UI Animation Easing Library
Provides three easing modes: instant, linear, and ease-out.
Supports up to 15 animation channels with automatic LRU cache.

For Liware TidelOS v1.0
    Platform Independent | Arduino / ESP32

==========================================
Info:
Latest : Jul 12, 2026
Update By Leo - LiwareTech

Update log:
Jul 12, 2026 | Ver. 1.0.0 | Alpha | 调试版

Copyright (c) 2025 - 2026 LiwareTech. All Rights Reserved.
*/

#ifndef LIWARETIDELOS_H
#define LIWARETIDELOS_H

#include <Arduino.h>
#include <functional>  // 支持 lambda 与 std::function

// 缓动模式
#define UI_MODE_INSTANT   0
#define UI_MODE_LINEAR    1
#define UI_MODE_EASE_OUT  2

#define UI_CACHE_SIZE     20
#define UI_FRAME_COUNT    40

struct UI_struct {
    int   x_init;
    int   x_trg;
    float UIspeed;
    short UImode;
    bool  valid;
    float x_now[UI_FRAME_COUNT + 1];
};

int UI_register();
bool UI_startCalc(short UI_sign, int x, int x_trg, float UIspeed, short UImode);
float getUIFrameData(short UI_sign, int frame);
float UIfastCalc(int x_init, int x_trg, float UIspeed);

/**
 * @brief 在指定核心上运行一个无参数函数（保持兼容）
 */
void startTask(int core, void (*taskFunction)(), uint32_t stackSize = 4096);

/**
 * @brief 在指定核心上运行一个任意可调用对象（支持 lambda 带参数）
 * @param core         核心编号 (0 或 1)
 * @param taskFunction 可调用对象（std::function<void()>）
 * @param stackSize    任务栈大小（字节）
 */
void startTask(int core, std::function<void()> taskFunction, uint32_t stackSize = 4096);

/**
 * @brief 清空所有缓动动画缓存，重置寄存器分配指针
 */
void FreeFrameCache();

// ===== NEW FUNCTIONS =====

/**
 * @brief 获取指定核心的状态
 * @param core 核心编号 (0 或 1)
 * @return true 表示核心忙碌（非空闲），false 表示核心空闲
 */
bool getCoreStatus(short core);

/**
 * @brief 获取指定核心的 CPU 占用率
 * @param core 核心编号 (0 或 1)
 * @return 占用率，范围 0~100（1% 对应 1，100% 对应 100）
 *         若系统未开启运行时统计，则仅根据核心空闲状态返回 0 或 100。
 */
short getCoreUsed(short core);

/**
 * @brief 获取当前已使用的 RAM 大小
 * @return 已用内存，单位 KB
 */
int getRAMused();

/**
 * @brief 获取系统总 RAM 大小
 * @return 总内存，单位 KB
 */
int getRAMsize();

#endif