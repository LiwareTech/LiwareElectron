/*
*******  LiwareAtom Smart Print  *******

LiwareSmartPrint.cpp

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

#include "LiwareSmartPrint.h"
#include <cstring>

// ==================== LiwareSmartPrint 实现 ====================

LiwareSmartPrint::LiwareSmartPrint()
    : display(nullptr), currentFont(nullptr), Font_Height(0),
      fontMode(MODE_AUTO), lockedFont(nullptr), lockedHeight(0),
      charCacheCount(0), sentenceCacheCount(0) {
    for (int i = 0; i < CHAR_CACHE_SIZE; i++) charCacheLRU[i] = -1;
    for (int i = 0; i < SENTENCE_CACHE_SIZE; i++) sentenceCacheOrder[i] = -1;
}

LiwareSmartPrint::~LiwareSmartPrint() {}

void LiwareSmartPrint::setDisplay(U8G2_FOR_ADAFRUIT_GFX* disp) {
    display = disp;
}

void LiwareSmartPrint::setCurrentFont(const uint8_t* font, int height) {
    if (display) {
        display->setFont(font);
        currentFont = font;
        Font_Height = height;
    }
}

void LiwareSmartPrint::registerFontMap(const FontMap* maps, int count) {
    for (int i = 0; i < count; i++) {
        int h = maps[i].height;
        const uint8_t** fonts = maps[i].fonts;
        while (*fonts) {
            fontsByHeight[h].push_back(*fonts);
            fontToHeight[*fonts] = h;
            fonts++;
        }
    }
}

void LiwareSmartPrint::registerFontsForHeight(int height, const uint8_t* fonts[]) {
    while (*fonts) {
        fontsByHeight[height].push_back(*fonts);
        fontToHeight[*fonts] = height;
        fonts++;
    }
}

void LiwareSmartPrint::setSupportHeights(const int* heights, int count) {
    fallbackList.clear();
    for (int i = 0; i < count; i++) {
        int h = heights[i];
        auto it = fontsByHeight.find(h);
        if (it != fontsByHeight.end()) {
            for (const uint8_t* font : it->second) {
                fallbackList.push_back(font);
            }
        }
    }
}

// ---------- 新增锁定函数 ----------
void LiwareSmartPrint::useFont(const uint8_t* font, int height) {
    fontMode = MODE_USE_FONT;
    lockedFont = font;
    lockedHeight = height;
}

void LiwareSmartPrint::useFontHeight(int height) {
    fontMode = MODE_USE_HEIGHT;
    lockedFont = nullptr;
    lockedHeight = height;
}

void LiwareSmartPrint::autoFont() {
    fontMode = MODE_AUTO;
    lockedFont = nullptr;
    lockedHeight = 0;
}
// ------------------------------------

int LiwareSmartPrint::utf8_char_len(const char *s) {
    unsigned char c = *s;
    if (c == 0) return 0;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c < 0xE0) return 2;
    if (c >= 0xE0 && c < 0xF0) return 3;
    if (c >= 0xF0 && c < 0xF8) return 4;
    return 1;
}

const uint8_t* LiwareSmartPrint::findBestFontForChar(const char* buf) {
    const uint8_t* preferredFont = nullptr;
    int preferredHeight = Font_Height;
    bool allowFallbackList = true;

    switch (fontMode) {
        case MODE_AUTO:
            preferredFont = currentFont;
            preferredHeight = Font_Height;
            allowFallbackList = true;
            break;
        case MODE_USE_FONT:
            preferredFont = lockedFont;
            preferredHeight = lockedHeight;
            allowFallbackList = false;
            break;
        case MODE_USE_HEIGHT:
            preferredFont = nullptr;
            preferredHeight = lockedHeight;
            allowFallbackList = false;
            break;
    }

    // 1. 优先使用首选字体
    if (preferredFont) {
        display->setFont(preferredFont);
        if (display->getUTF8Width(buf) > 0) return preferredFont;
    }

    // 2. 在同一高度下尝试其他字体
    auto it = fontsByHeight.find(preferredHeight);
    if (it != fontsByHeight.end()) {
        for (const uint8_t* font : it->second) {
            if (font == preferredFont) continue;
            display->setFont(font);
            if (display->getUTF8Width(buf) > 0) return font;
        }
    }

    // 3. 仅在自动模式下使用跨高度后备列表
    if (allowFallbackList) {
        for (const uint8_t* font : fallbackList) {
            bool alreadyTried = (font == preferredFont);
            if (!alreadyTried && it != fontsByHeight.end()) {
                for (const uint8_t* f : it->second) {
                    if (font == f) { alreadyTried = true; break; }
                }
            }
            if (alreadyTried) continue;
            display->setFont(font);
            if (display->getUTF8Width(buf) > 0) return font;
        }
    }

    return nullptr;
}

void LiwareSmartPrint::updateCharCache(const char* text, const uint8_t* font, int height, int width) {
    // 查找是否已存在
    int foundIdx = -1;
    for (int i = 0; i < charCacheCount; i++) {
        int idx = charCacheLRU[i];
        if (strcmp(charCache[idx].text, text) == 0 && charCache[idx].height == height) {
            foundIdx = i;
            break;
        }
    }
    if (foundIdx >= 0) {
        // 提升至最近使用
        int idx = charCacheLRU[foundIdx];
        for (int j = foundIdx; j > 0; j--) charCacheLRU[j] = charCacheLRU[j-1];
        charCacheLRU[0] = idx;
        return;
    }
    // 确定新条目位置（覆盖旧条目或新增）
    int newIdx;
    if (charCacheCount < CHAR_CACHE_SIZE) {
        newIdx = charCacheCount++;
    } else {
        newIdx = charCacheLRU[CHAR_CACHE_SIZE-1]; // 最旧项
        for (int j = CHAR_CACHE_SIZE-1; j > 0; j--) charCacheLRU[j] = charCacheLRU[j-1];
    }
    strncpy(charCache[newIdx].text, text, 4);
    charCache[newIdx].text[4] = '\0';
    charCache[newIdx].font = font;
    charCache[newIdx].height = height;
    charCache[newIdx].width = width;
    // 更新 LRU 顺序
    for (int j = charCacheCount-1; j > 0; j--) charCacheLRU[j] = charCacheLRU[j-1];
    charCacheLRU[0] = newIdx;
}

uint32_t LiwareSmartPrint::hash32(const char* str) {
    uint32_t h = 0;
    while (*str) h = h * 33 + (unsigned char)(*str++);
    return h;
}

int LiwareSmartPrint::findSentenceCache(uint32_t hash) {
    for (int i = 0; i < sentenceCacheCount; i++) {
        int idx = sentenceCacheOrder[i];
        if (sentenceCache[idx].hash == hash) {
            // 提升至最近使用
            for (int j = i; j > 0; j--) sentenceCacheOrder[j] = sentenceCacheOrder[j-1];
            sentenceCacheOrder[0] = idx;
            return sentenceCache[idx].width;
        }
    }
    return -1;
}

void LiwareSmartPrint::updateSentenceCache(uint32_t hash, int width) {
    int newIdx;
    if (sentenceCacheCount < SENTENCE_CACHE_SIZE) {
        newIdx = sentenceCacheCount++;
    } else {
        newIdx = sentenceCacheOrder[SENTENCE_CACHE_SIZE-1];
        for (int j = SENTENCE_CACHE_SIZE-1; j > 0; j--) sentenceCacheOrder[j] = sentenceCacheOrder[j-1];
    }
    sentenceCache[newIdx].hash = hash;
    sentenceCache[newIdx].width = width;
    for (int j = sentenceCacheCount-1; j > 0; j--) sentenceCacheOrder[j] = sentenceCacheOrder[j-1];
    sentenceCacheOrder[0] = newIdx;
}

const uint8_t* LiwareSmartPrint::getFallbackFont() {
    int targetHeight = Font_Height;
    if (fontMode == MODE_USE_FONT || fontMode == MODE_USE_HEIGHT) {
        targetHeight = lockedHeight;
    }

    auto it = fontsByHeight.find(targetHeight);
    if (it != fontsByHeight.end() && !it->second.empty())
        return it->second[0];

    // 锁定时也尝试全局后备列表，但要保证有字体可用
    if (!fallbackList.empty())
        return fallbackList[0];

    return nullptr;
}

// ==================== smartPrint ====================
void LiwareSmartPrint::smartPrint(const char* str) {
    if (!display) return;

    const uint8_t* savedFont = currentFont;
    int savedHeight = Font_Height;
    int effectiveHeight = (fontMode == MODE_AUTO) ? Font_Height : lockedHeight;

    while (*str) {
        int len = utf8_char_len(str);
        if (len == 0) break;
        char buf[5];
        strncpy(buf, str, len);
        buf[len] = '\0';

        bool is_control = (len == 1 && (buf[0] < 0x20 || buf[0] == 0x7F));
        if (is_control) {
            // 控制字符直接用当前字体打印
            if (currentFont) display->setFont(currentFont);
            display->print(buf);
        } else {
            const uint8_t* bestFont = nullptr;
            int charWidth = 0;

            // 检查字符缓存（使用 effectiveHeight）
            for (int i = 0; i < charCacheCount; i++) {
                int idx = charCacheLRU[i];
                if (strcmp(charCache[idx].text, buf) == 0 && charCache[idx].height == effectiveHeight) {
                    bestFont = charCache[idx].font;
                    charWidth = charCache[idx].width;
                    updateCharCache(buf, bestFont, effectiveHeight, charWidth);
                    break;
                }
            }

            if (bestFont) {
                if (charWidth == 0) {   // 缓存中标记为缺失字符
                    const uint8_t* fallback = getFallbackFont();
                    if (fallback) display->setFont(fallback);
                    display->print("?");
                } else {
                    display->setFont(bestFont);
                    display->print(buf);
                }
            } else {
                bestFont = findBestFontForChar(buf);   // 无参调用，内部根据模式判断
                if (bestFont) {
                    const uint8_t* oldFont = currentFont;
                    int oldHeight = Font_Height;
                    display->setFont(bestFont);
                    charWidth = display->getUTF8Width(buf);
                    charWidth += 1;   // 经验值，避免字符粘连
                    if (oldFont) display->setFont(oldFont);
                    currentFont = oldFont;
                    Font_Height = oldHeight;

                    updateCharCache(buf, bestFont, effectiveHeight, charWidth);
                    display->setFont(bestFont);
                    display->print(buf);
                } else {
                    updateCharCache(buf, nullptr, effectiveHeight, 0);
                    const uint8_t* fallback = getFallbackFont();
                    if (fallback) display->setFont(fallback);
                    display->print("?");
                }
            }
        }
        str += len;
    }

    if (savedFont) display->setFont(savedFont);
    Font_Height = savedHeight;
}

// ==================== smartScan ====================
int LiwareSmartPrint::smartScan(const char* str) {
    if (!display) return 0;

    const uint8_t* savedFont = currentFont;
    int savedHeight = Font_Height;
    int effectiveHeight = (fontMode == MODE_AUTO) ? Font_Height : lockedHeight;
    int totalWidth = 0;
    const char* p = str;

    while (*p) {
        int len = utf8_char_len(p);
        if (len == 0) break;
        char buf[5];
        strncpy(buf, p, len);
        buf[len] = '\0';

        bool is_control = (len == 1 && (buf[0] < 0x20 || buf[0] == 0x7F));
        if (!is_control) {
            const uint8_t* bestFont = nullptr;
            int charWidth = 0;

            // 检查字符缓存（使用 effectiveHeight）
            for (int i = 0; i < charCacheCount; i++) {
                int idx = charCacheLRU[i];
                if (strcmp(charCache[idx].text, buf) == 0 && charCache[idx].height == effectiveHeight) {
                    bestFont = charCache[idx].font;
                    charWidth = charCache[idx].width;
                    updateCharCache(buf, bestFont, effectiveHeight, charWidth);
                    break;
                }
            }

            if (bestFont) {
                if (charWidth == 0) {
                    // 缺失字符贡献 0 宽度
                } else {
                    totalWidth += charWidth;
                }
            } else {
                bestFont = findBestFontForChar(buf);
                if (bestFont) {
                    const uint8_t* oldFont = currentFont;
                    int oldHeight = Font_Height;
                    display->setFont(bestFont);
                    charWidth = display->getUTF8Width(buf);
                    charWidth += 1;
                    if (oldFont) display->setFont(oldFont);
                    currentFont = oldFont;
                    Font_Height = oldHeight;

                    updateCharCache(buf, bestFont, effectiveHeight, charWidth);
                    totalWidth += charWidth;
                } else {
                    updateCharCache(buf, nullptr, effectiveHeight, 0);
                    // 缺失字符宽度为 0
                }
            }
        }
        p += len;
    }

    if (savedFont) display->setFont(savedFont);
    Font_Height = savedHeight;
    return totalWidth;
}

int LiwareSmartPrint::getCharWidth(const char* utf8_char) {
    return getStrWidth(utf8_char);   // 复用句子缓存
}

int LiwareSmartPrint::getStrWidth(const char* str) {
    if (!display || !str) return 0;
    uint32_t h = hash32(str);
    int cached = findSentenceCache(h);
    if (cached >= 0) return cached;

    int width = smartScan(str);
    updateSentenceCache(h, width);
    return width;
}

// ==================== 现代 UI 辅助 ====================
// 适配: U8g2 的 drawBox/drawFrame/drawDisc 映射到 Adafruit GFX 的
// fillRect/drawRect/fillCircle (U8g2_for_Adafruit_GFX 的 u8g2.gfx)
// 黑白屏: 颜色统一用黑色 (0x0000)
#define LSP_BLACK 0x0000

void LiwareSmartPrint::drawRoundedBox(int x, int y, int w, int h, int r, bool fill) {
    if (!display || !display->u8g2.gfx) return;
    Adafruit_GFX* g = display->u8g2.gfx;
    if (r <= 0) {
        if (fill) g->fillRect(x, y, w, h, LSP_BLACK);
        else g->drawRect(x, y, w, h, LSP_BLACK);
        return;
    }
    if (fill) {
        g->fillRect(x + r, y, w - 2 * r, h, LSP_BLACK);
        g->fillRect(x, y + r, w, h - 2 * r, LSP_BLACK);
        g->fillCircle(x + r, y + r, r, LSP_BLACK);
        g->fillCircle(x + w - r - 1, y + r, r, LSP_BLACK);
        g->fillCircle(x + r, y + h - r - 1, r, LSP_BLACK);
        g->fillCircle(x + w - r - 1, y + h - r - 1, r, LSP_BLACK);
    } else {
        g->drawRect(x, y, w, h, LSP_BLACK);
    }
}

// 适配: 黑白屏上阴影直接用偏移的黑色实心框实现
void LiwareSmartPrint::drawShadowBox(int x, int y, int w, int h, int blur) {
    if (!display || !display->u8g2.gfx) return;
    Adafruit_GFX* g = display->u8g2.gfx;
    for (int i = 1; i <= blur; i++) {
        g->fillRect(x + i, y + i, w, h, LSP_BLACK);
    }
    drawRoundedBox(x, y, w, h, 3, true);
}

// ==================== 全局实例 ====================
LiwareSmartPrint TidelUI;