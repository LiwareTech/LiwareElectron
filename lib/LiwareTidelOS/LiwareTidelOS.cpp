/*
*******  LiwareTidelOS v1.0  *******

LiwareTidelOS.cpp

Implementation of LiwareTidelOS - UI Animation Easing Library
Contains internal cache management, LRU eviction logic, and
frame calculation for instant, linear, and ease-out modes.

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

#include "LiwareTidelOS.h"
#include <math.h>

#if defined(ESP32)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

// ----- 动画缓存管理 -----
static UI_struct ui_cache[UI_CACHE_SIZE];
static uint32_t ui_last_used[UI_CACHE_SIZE];
static uint32_t ui_tick = 0;
#define FLOAT_EPSILON 1e-5f

static bool calc_animation(UI_struct &ui, int x, int x_trg, float UIspeed, short UImode)
{
    if (UImode < 0 || UImode > 2)
        return false;
    if (UImode == UI_MODE_EASE_OUT && UIspeed <= 0.0f)
        return false;

    ui.x_init = x;
    ui.x_trg = x_trg;
    ui.UIspeed = UIspeed;
    ui.UImode = UImode;
    ui.valid = true;

    float fx = (float)x;
    float fx_trg = (float)x_trg;

    switch (UImode)
    {
    case UI_MODE_INSTANT:
        for (int i = 0; i <= UI_FRAME_COUNT; ++i)
            ui.x_now[i] = fx_trg;
        break;
    case UI_MODE_LINEAR:
    {
        float speed = (UIspeed == 0.0f) ? UI_FRAME_COUNT : UIspeed;
        float step = (fx_trg - fx) / speed;
        bool converged = false;
        for (int i = 0; i < UI_FRAME_COUNT; ++i)
        {
            float progress = (float)i / (float)(UI_FRAME_COUNT - 1);
            float val = fx + step * progress * (speed - 1);
            if (!converged && fabs(fx_trg - val) < 1.0f)
                converged = true;
            ui.x_now[i] = converged ? fx_trg : val;
        }
        ui.x_now[UI_FRAME_COUNT] = fx_trg;
        break;
    }
    case UI_MODE_EASE_OUT:
    {
        // 渐缓逼近 + 平滑收尾
        ui.x_now[0] = fx;
        bool converged = false;
        int trans_start = -1; // 开始过渡的帧索引
        float trans_start_val = 0;
        int trans_frames = 0; // 过渡帧数

        for (int i = 1; i < UI_FRAME_COUNT; ++i)
        {
            if (converged)
            {
                // 处于平滑收尾阶段
                if (trans_frames > 0 && i <= trans_start + trans_frames)
                {
                    float t = (float)(i - trans_start) / (float)(trans_frames);
                    ui.x_now[i] = trans_start_val + (fx_trg - trans_start_val) * t;
                }
                else
                {
                    ui.x_now[i] = fx_trg;
                }
                continue;
            }

            float prev = ui.x_now[i - 1];
            float val = prev + (fx_trg - prev) / UIspeed;

            // 当剩余距离小于1像素时，启动平滑收尾
            if (fabs(fx_trg - val) < 1.0f)
            {
                converged = true;
                trans_start = i;
                trans_start_val = val;
                int remaining = UI_FRAME_COUNT - i; // 从 i+1 起可用的帧数
                int N = (int)UIspeed;               // floor
                if (N > remaining)
                    N = remaining;
                trans_frames = N;  // 将在接下来 N 帧内线性过渡
                ui.x_now[i] = val; // 当前帧保持计算值
            }
            else
            {
                ui.x_now[i] = val;
            }
        }
        ui.x_now[UI_FRAME_COUNT] = fx_trg; // 最后一帧强制为目标值
        break;
    }
    default:
        return false;
    }
    return true;
}

int UI_register()
{
    for (int i = 0; i < UI_CACHE_SIZE; ++i)
        if (!ui_cache[i].valid)
        {
            ui_cache[i].valid = true;
            ui_last_used[i] = ++ui_tick;
            return i;
        }

    int oldest = 0;
    for (int i = 1; i < UI_CACHE_SIZE; ++i)
        if (ui_last_used[i] < ui_last_used[oldest])
            oldest = i;
    ui_cache[oldest].valid = false;
    ui_last_used[oldest] = ++ui_tick;
    return oldest;
}

bool UI_startCalc(short UI_sign, int x, int x_trg, float UIspeed, short UImode)
{
    if (UI_sign < 0 || UI_sign >= UI_CACHE_SIZE)
        return false;
    UI_struct &ui = ui_cache[UI_sign];
    if (ui.valid && ui.x_init == x && ui.x_trg == x_trg &&
        fabs(ui.UIspeed - UIspeed) < FLOAT_EPSILON && ui.UImode == UImode)
    {
        ui_last_used[UI_sign] = ++ui_tick;
        return true;
    }
    bool ok = calc_animation(ui, x, x_trg, UIspeed, UImode);
    if (ok)
        ui_last_used[UI_sign] = ++ui_tick;
    return ok;
}

float getUIFrameData(short UI_sign, int frame)
{
    if (UI_sign < 0 || UI_sign >= UI_CACHE_SIZE || frame < 0 || frame > UI_FRAME_COUNT)
        return 0.0f;
    return ui_cache[UI_sign].valid ? ui_cache[UI_sign].x_now[frame] : 0.0f;
}


float UIfastCalc(int x, int x_trg, float UIspeed)
{
    return x + (x_trg - x) / UIspeed;
}


// ----- 多核任务调度（ESP32） -----
#if defined(ESP32)

// 包装 std::function<void()> 到 FreeRTOS 任务
static void taskWrapperFunc(void *param)
{
    auto *func = static_cast<std::function<void()> *>(param);
    if (*func)
        (*func)();
    delete func; // 释放函数对象
    vTaskDelete(NULL);
}

void startTask(int core, std::function<void()> taskFunction, uint32_t stackSize)
{
    if (!taskFunction)
        return;
    if (core != 0 && core != 1)
        core = 1;

    // 堆上分配函数对象，任务执行后自动释放
    auto *taskFuncPtr = new std::function<void()>(std::move(taskFunction));
    xTaskCreatePinnedToCore(
        taskWrapperFunc,
        "LiwareTask",
        stackSize,
        taskFuncPtr,
        1,
        NULL,
        core);
}

// 兼容旧的无参数版本，转换为 std::function
void startTask(int core, void (*taskFunc)(), uint32_t stackSize)
{
    startTask(core, std::function<void()>(taskFunc), stackSize);
}

void FreeFrameCache() {
    for (int i = 0; i < UI_CACHE_SIZE; ++i) {
        ui_cache[i].valid = false;
        ui_last_used[i] = 0;
    }
    ui_tick = 0;
}

#else
// 非 ESP32 退化实现
void startTask(int core, std::function<void()> taskFunction, uint32_t stackSize)
{
    if (taskFunction)
        taskFunction();
}
void startTask(int core, void (*taskFunc)(), uint32_t stackSize)
{
    if (taskFunc)
        taskFunc();
}
#endif



// ===== NEW FUNCTIONS =====

#if defined(ESP32)
#include <freertos/task.h>
#include <cstdio>
#include <cstring>

#define SAMPLE_INTERVAL_MS 50
#define WINDOW_MS 1000
#define SAMPLES_PER_WINDOW (WINDOW_MS / SAMPLE_INTERVAL_MS) // 20

// 每个核心的监测数据结构
struct CoreMonitor {
    uint8_t samples[SAMPLES_PER_WINDOW]; // 0=idle, 1=busy
    int head;
    int busy_count;          // 窗口内忙碌样本总数
    int total_samples;       // 已采集样本数（窗口未满时小于 SAMPLES_PER_WINDOW）
    unsigned long last_call_time;
    TaskHandle_t task_handle;
    bool current_busy;       // 最近一次采样的忙碌状态（用于 getCoreStatus）
};

static CoreMonitor monitors[2] = {0};

// 监测任务函数（参数为 core 编号）
static void monitorTask(void *pvParameters) {
    int core = (int)(intptr_t)pvParameters;
    CoreMonitor &m = monitors[core];
    TickType_t lastWakeTime = xTaskGetTickCount();
    const TickType_t period = pdMS_TO_TICKS(SAMPLE_INTERVAL_MS);

    while (1) {
        vTaskDelayUntil(&lastWakeTime, period);

        unsigned long now = millis();

        // 超时检查：最后一次调用后超过 1000ms
        if (now - m.last_call_time >= WINDOW_MS) {
            // 停止监测，清空缓冲区
            m.head = 0;
            m.busy_count = 0;
            m.total_samples = 0;
            m.current_busy = false;
            m.task_handle = NULL;
            vTaskDelete(NULL);
            return;
        }

        // 采样当前核心的状态（当前运行的任务是否为空闲任务）
        TaskHandle_t currentTask = xTaskGetCurrentTaskHandle();
        const char *taskName = pcTaskGetTaskName(currentTask);
        char idleName[6];
        snprintf(idleName, sizeof(idleName), "IDLE%d", core);
        bool isIdle = (strcmp(taskName, idleName) == 0);
        uint8_t busy = isIdle ? 0 : 1;

        // 更新环形缓冲区
        if (m.total_samples >= SAMPLES_PER_WINDOW) {
            // 窗口已满，移除即将被覆盖的旧样本
            m.busy_count -= m.samples[m.head];
        } else {
            m.total_samples++;
        }
        m.samples[m.head] = busy;
        m.busy_count += busy;
        m.current_busy = busy; // 记录最近状态
        m.head = (m.head + 1) % SAMPLES_PER_WINDOW;
    }
}

// 确保监测已启动（若未启动则创建任务）
static void ensureMonitoring(int core) {
    if (core < 0 || core > 1) return;
    CoreMonitor &m = monitors[core];
    unsigned long now = millis();
    m.last_call_time = now; // 更新调用时间，延长窗口

    if (m.task_handle == NULL) {
        // 启动监测任务，绑定到指定核心
        xTaskCreatePinnedToCore(
            monitorTask,
            core == 0 ? "Mon0" : "Mon1",
            2048,
            (void*)(intptr_t)core,
            1,          // 低优先级
            &m.task_handle,
            core
        );
        // 初始化缓冲区
        m.head = 0;
        m.busy_count = 0;
        m.total_samples = 0;
        m.current_busy = false;
    }
}

// ----- 对外接口 -----

bool getCoreStatus(short core) {
#if defined(ESP32)
    if (core != 0 && core != 1) return true;

    // 优先使用官方 API（如果存在）
#ifdef xTaskGetCurrentTaskHandleForCore
    TaskHandle_t current = xTaskGetCurrentTaskHandleForCore(core);
    if (current == NULL) return true;
    const char *name = pcTaskGetTaskName(current);
    char idle[6];
    snprintf(idle, sizeof(idle), "IDLE%d", core);
    return (strcmp(name, idle) != 0); // 非空闲返回 true（忙碌）
#else
    // 回退：若监测已启动，使用最近采样的状态，否则保守返回 true（忙碌）
    if (monitors[core].task_handle != NULL) {
        return monitors[core].current_busy;
    } else {
        return true; // 无法获取，认为忙碌
    }
#endif
#else
    return true;
#endif
}

short getCoreUsed(short core) {
#if defined(ESP32)
    if (core != 0 && core != 1) return 100;
    ensureMonitoring(core); // 启动或重置超时
    CoreMonitor &m = monitors[core];
    int validSamples = (m.total_samples < SAMPLES_PER_WINDOW) ? m.total_samples : SAMPLES_PER_WINDOW;
    if (validSamples == 0) return 0; // 暂无数据
    int busy = m.busy_count;
    int percent = (busy * 100) / validSamples;
    if (percent > 100) percent = 100;
    return (short)percent;
#else
    return 100;
#endif
}

int getRAMused() {
#if defined(ESP32)
    size_t total = ESP.getHeapSize();
    size_t free  = ESP.getFreeHeap();
    size_t used  = total - free;
    return used / 1024;
#else
    return 0;
#endif
}

int getRAMsize() {
#if defined(ESP32)
    return ESP.getHeapSize() / 1024;
#else
    return 0;
#endif
}

#endif // ESP32