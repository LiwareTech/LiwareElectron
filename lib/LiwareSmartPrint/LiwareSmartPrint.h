/*
*******  LiwareAtom Smart Print  *******

LiwareSmartPrint.h

Code Ver. 1.1.0


For u8g2lib

==========================================
Info:
Lastest : Jul 18, 2026
Update By Leo - LiwareTech

Update log:
Jul 17, 2026 | Ver. 1.0.0 | Beta | 测试版
Jul 18, 2026 | Ver. 1.0.0 | Beta | 测试版


Copyright (c) 2025 - 2026 LiwareTech. All Rights Reserved.
*/


#ifndef LIWARE_SMART_PRINT_H
#define LIWARE_SMART_PRINT_H

#include <Arduino.h>
// 适配: 本库原本面向原生 U8G2, 此处改为面向 U8g2_for_Adafruit_GFX
// (GxEPD2 显示链路), 见 LiwareSmartPrint.cpp 中的绘制适配
#include <U8g2_for_Adafruit_GFX.h>
#include <string>
#include <vector>
#include <map>

// 字体映射结构，用于按高度批量注册字体
struct FontMap {
    int height;                  // 字体高度
    const uint8_t** fonts;       // nullptr 结尾的字体指针数组
};

class LiwareSmartPrint {
private:
    // 字体选择模式
    enum FontMode {
        MODE_AUTO,       // 自动模式（原有行为）
        MODE_USE_FONT,   // 锁定指定字体，同高度 fallback
        MODE_USE_HEIGHT  // 锁定指定高度，fallback 仅限该高度
    };

    U8G2_FOR_ADAFRUIT_GFX* display;   // 显示对象 (U8g2_for_Adafruit_GFX 适配)
    const uint8_t* currentFont;  // 当前设定的字体
    short Font_Height;           // 当前字体高度

    // 锁定模式相关状态
    FontMode fontMode;
    const uint8_t* lockedFont;
    int lockedHeight;

    // 字体库存储：高度 -> 该高度下的字体列表
    std::map<int, std::vector<const uint8_t*>> fontsByHeight;
    // 后备字体列表（按高度优先级排列）
    std::vector<const uint8_t*> fallbackList;
    // 字体到高度的反向映射
    std::map<const uint8_t*, int> fontToHeight;

    // 单字符缓存（LRU，512项）
    static const int CHAR_CACHE_SIZE = 512;
    struct CharCacheEntry {
        char text[5];            // UTF-8 字符（最多 4 字节）
        const uint8_t* font;     // 使用的字体，nullptr 表示缺失字符
        int height;              // 缓存时的 Font_Height（有效高度）
        int width;               // 字符宽度，0 表示缺失
    };
    CharCacheEntry charCache[CHAR_CACHE_SIZE];
    int charCacheLRU[CHAR_CACHE_SIZE];
    int charCacheCount;

    // 句子缓存（LRU，32项）
    static const int SENTENCE_CACHE_SIZE = 32;
    struct SentenceCacheEntry {
        uint32_t hash;           // 句子哈希
        int width;               // 总宽度
    };
    SentenceCacheEntry sentenceCache[SENTENCE_CACHE_SIZE];
    int sentenceCacheOrder[SENTENCE_CACHE_SIZE];
    int sentenceCacheCount;

    // 内部辅助函数
    int utf8_char_len(const char *s);
    const uint8_t* findBestFontForChar(const char* buf);  // 不再需要参数，内部根据模式决定
    void updateCharCache(const char* text, const uint8_t* font, int height, int width);
    uint32_t hash32(const char* str);
    int findSentenceCache(uint32_t hash);
    void updateSentenceCache(uint32_t hash, int width);
    const uint8_t* getFallbackFont();

public:
    LiwareSmartPrint();
    ~LiwareSmartPrint();

    // 设置 U8g2_for_Adafruit_GFX 显示对象（必须首先调用，且需已 begin(gfx)）
    void setDisplay(U8G2_FOR_ADAFRUIT_GFX* disp);

    // 设置当前默认字体与高度（自动模式下作为首选字体）
    void setCurrentFont(const uint8_t* font, int height);

    // 注册字体映射（按高度批量注册）
    void registerFontMap(const FontMap* maps, int count);

    // 为指定高度注册一个以 nullptr 结尾的字体数组
    void registerFontsForHeight(int height, const uint8_t* fonts[]);

    // 设置后备字体优先级顺序（按高度）
    void setSupportHeights(const int* heights, int count);

    // ---------- 新增字体锁定功能 ----------
    // 锁定首选字体和高度，fallback 仅限同高度字体
    void useFont(const uint8_t* font, int height);
    // 锁定高度，不指定首选字体，按该高度字体列表顺序尝试
    void useFontHeight(int height);
    // 恢复自动模式（原有行为）
    void autoFont();
    // ------------------------------------

    // 智能打印：自动选择合适的字体输出字符串
    void smartPrint(const char* str);

    // 智能扫描：计算字符串宽度（不绘制），同时填充缓存
    int smartScan(const char* str);

    // 获取单个 UTF-8 字符的宽度（会自动扫描并缓存）
    int getCharWidth(const char* utf8_char);

    // 获取整个字符串的宽度（带句子缓存）
    int getStrWidth(const char* str);

    // 现代 UI 辅助函数
    void drawRoundedBox(int x, int y, int w, int h, int r, bool fill = true);
    void drawShadowBox(int x, int y, int w, int h, int blur = 1);
};

// 全局对象，保持 TidelUI.xxx() 调用风格
extern LiwareSmartPrint TidelUI;

#endif