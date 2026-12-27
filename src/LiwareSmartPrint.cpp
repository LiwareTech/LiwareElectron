/*
*******  LiwareAtom Smart Print  *******

LiwareSmartPrint.cpp

Code Ver. 1.1.1


For u8g2lib

==========================================
Info:
Lastest : Oct 9, 2026
Update By Leo - LiwareTech

Update log:
Jul 17, 2026 | Ver. 1.0.0 | Beta | 测试版
Jul 18, 2026 | Ver. 1.0.0 | Beta | 测试版
Oct  9, 2026 | Ver. 1.1.1 | 测量口径修正 | getStrWidth() 改为返回**真实墨迹右边界**
                                             (逐字符墨宽累加+1 的旧口径与 smartPrint() 实际排版不符);
                                             字符/句子缓存键补上字体上下文 (字号/模式/首选字体);
                                             缺字兜底画 '?' 时按兜底字体的 '?' 计入宽度 (旧实现记 0)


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

void LiwareSmartPrint::touchCharCache(int idx) {
    // 找到它在 LRU 里的位置, 提升到最前 (命中时用, 不再重写条目本身)
    int pos = -1;
    for (int i = 0; i < charCacheCount; i++) {
        if (charCacheLRU[i] == idx) { pos = i; break; }
    }
    if (pos <= 0) return;
    for (int j = pos; j > 0; j--) charCacheLRU[j] = charCacheLRU[j-1];
    charCacheLRU[0] = idx;
}

void LiwareSmartPrint::updateCharCache(const char* text, const uint8_t* font, const uint8_t* keyFont,
                                      int height, uint8_t mode,
                                      int16_t advance, int16_t inkLeft, int16_t inkRight) {
    // 查找是否已存在 (键 = text + keyFont + height + mode)
    int foundIdx = -1;
    for (int i = 0; i < charCacheCount; i++) {
        int idx = charCacheLRU[i];
        if (strcmp(charCache[idx].text, text) == 0 &&
            charCache[idx].height == height &&
            charCache[idx].mode == mode &&
            charCache[idx].keyFont == keyFont) {
            foundIdx = i;
            break;
        }
    }
    int idx;
    if (foundIdx >= 0) {
        idx = charCacheLRU[foundIdx];
        // 提升至最近使用
        for (int j = foundIdx; j > 0; j--) charCacheLRU[j] = charCacheLRU[j-1];
        charCacheLRU[0] = idx;
    } else {
        if (charCacheCount < CHAR_CACHE_SIZE) {
            idx = charCacheCount++;
        } else {
            idx = charCacheLRU[CHAR_CACHE_SIZE-1];   // 满了: 最旧项让位
        }
        strncpy(charCache[idx].text, text, 4);
        charCache[idx].text[4] = '\0';
        charCache[idx].keyFont = keyFont;
        charCache[idx].height = height;
        charCache[idx].mode = mode;
        // 其余条目整体后移一位, 新条目插到最前
        for (int j = charCacheCount-1; j > 0; j--) charCacheLRU[j] = charCacheLRU[j-1];
        charCacheLRU[0] = idx;
    }
    charCache[idx].font     = font;
    charCache[idx].advance  = advance;
    charCache[idx].inkLeft  = inkLeft;
    charCache[idx].inkRight = inkRight;
}

uint32_t LiwareSmartPrint::hash32(const char* str) {
    uint32_t h = 0;
    while (*str) h = h * 33 + (unsigned char)(*str++);
    return h;
}

int LiwareSmartPrint::findSentenceCache(uint32_t hash, const uint8_t* keyFont, int height,
                                        uint8_t mode) {
    for (int i = 0; i < sentenceCacheCount; i++) {
        int idx = sentenceCacheOrder[i];
        // ★ 键必须含字体上下文: 光比哈希会把"12px 量过的 HH:MM"当成"62px 的宽度"
        if (sentenceCache[idx].hash == hash &&
            sentenceCache[idx].height == height &&
            sentenceCache[idx].mode == mode &&
            sentenceCache[idx].keyFont == keyFont) {
            // 提升至最近使用
            for (int j = i; j > 0; j--) sentenceCacheOrder[j] = sentenceCacheOrder[j-1];
            sentenceCacheOrder[0] = idx;
            return sentenceCache[idx].width;
        }
    }
    return -1;
}

void LiwareSmartPrint::updateSentenceCache(uint32_t hash, const uint8_t* keyFont, int height,
                                           uint8_t mode, int width) {
    // 同一个字符串在不同字体上下文下是**两条**记录
    int foundIdx = -1;
    for (int i = 0; i < sentenceCacheCount; i++) {
        int idx = sentenceCacheOrder[i];
        if (sentenceCache[idx].hash == hash &&
            sentenceCache[idx].height == height &&
            sentenceCache[idx].mode == mode &&
            sentenceCache[idx].keyFont == keyFont) {
            foundIdx = i;
            break;
        }
    }
    int idx;
    if (foundIdx >= 0) {
        idx = sentenceCacheOrder[foundIdx];
        for (int j = foundIdx; j > 0; j--) sentenceCacheOrder[j] = sentenceCacheOrder[j-1];
        sentenceCacheOrder[0] = idx;
    } else {
        if (sentenceCacheCount < SENTENCE_CACHE_SIZE) {
            idx = sentenceCacheCount++;
        } else {
            idx = sentenceCacheOrder[SENTENCE_CACHE_SIZE-1];   // 满了: 最旧项让位
        }
        sentenceCache[idx].hash = hash;
        sentenceCache[idx].keyFont = keyFont;
        sentenceCache[idx].height = height;
        sentenceCache[idx].mode = mode;
        for (int j = sentenceCacheCount-1; j > 0; j--) sentenceCacheOrder[j] = sentenceCacheOrder[j-1];
        sentenceCacheOrder[0] = idx;
    }
    sentenceCache[idx].width = width;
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
    // ★ 缓存键 = text + keyFont + height + mode。keyFont 与 findBestFontForChar() 内部的
    //   "首选字体" 取值保持一致, 否则同一字符会在不同字体链之间错误复用缓存。
    const uint8_t* keyFont = (fontMode == MODE_USE_FONT) ? lockedFont
                           : (fontMode == MODE_AUTO)      ? currentFont
                                                          : nullptr;
    const uint8_t mode = (uint8_t)fontMode;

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
            // ★ 字体解析与测量统一走 resolveChar(): 测量和绘制用的是**同一套**规则,
            //   不会再出现"量出来的宽度和画出来的不一样"。
            const uint8_t* font = resolveChar(buf, keyFont, effectiveHeight, mode,
                                              nullptr, nullptr, nullptr);
            if (font) {
                display->setFont(font);
                display->print(buf);
            } else {
                // ★ 链里没有这个字 → 兜底字体画 '?'
                //   (它的宽度已按 '?' 记进缓存, 见 resolveChar)
                const uint8_t* fallback = getFallbackFont();
                if (fallback) display->setFont(fallback);
                display->print("?");
            }
        }
        str += len;
    }

    if (savedFont) display->setFont(savedFont);
    Font_Height = savedHeight;
}

// ==================== 排版核心: 字形解析 + 墨迹测量 ====================
// ---- UTF-8 → Unicode 码点 ----
//   ★ 必须与 u8g2 的 utf8_next() **逐位一致**, 否则"量到的字"和"画出来的字"会不同:
//     它用 16 位累加器 (encoding 是 uint16_t), 4 字节序列的高位会被截断 —— 这里照抄。
static uint16_t lspUtf8ToCodepoint(const char* s, int len) {
    const unsigned char* u = (const unsigned char*)s;
    if (len <= 1) return (uint16_t)u[0];
    uint16_t e = (len == 2) ? (uint16_t)(u[0] & 0x1F)
               : (len == 3) ? (uint16_t)(u[0] & 0x0F)
                            : (uint16_t)(u[0] & 0x07);
    for (int i = 1; i < len; i++) e = (uint16_t)((e << 6) | (u[i] & 0x3F));
    return e;
}

void LiwareSmartPrint::measureGlyph(const uint8_t* font, uint16_t enc,
                                    int16_t* advance, int16_t* inkLeft, int16_t* inkRight) {
    if (advance)  *advance  = 0;
    if (inkLeft)  *inkLeft  = 0;
    if (inkRight) *inkRight = 0;
    if (!display || !font) return;

    // ★ 先把 glyph_width 归零: enc 缺字形时 u8g2_GetGlyphWidth() 直接返回 0
    //   且**不会**刷新 glyph_width, 留着上一个字符的值会算错。
    display->u8g2.font_decode.glyph_width = 0;
    display->setFont(font);
    const int adv = (int)u8g2_GetGlyphWidth(&display->u8g2, enc);   // 步进 delta_x
    const int gw  = (int)display->u8g2.font_decode.glyph_width;     // 墨迹宽
    const int gx  = (int)display->u8g2.glyph_x_offset;              // 左侧留白

    if (advance)  *advance  = (int16_t)adv;
    if (inkLeft)  *inkLeft  = (int16_t)gx;
    // 无墨 (gw <= 0, 例如空格) 时右边界 = 左边界 → scanInk 判定为"没有墨迹"
    if (inkRight) *inkRight = (int16_t)(gx + (gw > 0 ? gw : 0));
}

const uint8_t* LiwareSmartPrint::resolveChar(const char* buf, const uint8_t* keyFont, int height,
                                             uint8_t mode, int16_t* advance, int16_t* inkLeft,
                                             int16_t* inkRight) {
    if (advance)  *advance  = 0;
    if (inkLeft)  *inkLeft  = 0;
    if (inkRight) *inkRight = 0;
    if (!display || !buf || buf[0] == '\0') return nullptr;

    // ① 命中缓存 (键 = text + keyFont + height + mode)
    // ★ 2026-10-22: 比较顺序改为**先字高/模式/字体、最后 strcmp** ——
    //   缓存里绝大多数条目属于别的字号/字体链, 先比 height 能直接跳过,
    //   避免每个字符都做 512 次字符串比较 (阅读页一屏 160+ 字符时差别明显)。
    for (int i = 0; i < charCacheCount; i++) {
        const int idx = charCacheLRU[i];
        if (charCache[idx].height == height &&
            charCache[idx].mode == mode &&
            charCache[idx].keyFont == keyFont &&
            strcmp(charCache[idx].text, buf) == 0) {
            touchCharCache(idx);
            if (advance)  *advance  = charCache[idx].advance;
            if (inkLeft)  *inkLeft  = charCache[idx].inkLeft;
            if (inkRight) *inkRight = charCache[idx].inkRight;
            return charCache[idx].font;   // nullptr = 缺失 (画 '?')
        }
    }

    // ② 未命中: 按 smartPrint() 的规则挑字体
    const int len = utf8_char_len(buf);
    const uint8_t* font = findBestFontForChar(buf);
    int16_t adv = 0, il = 0, ir = 0;
    if (font) {
        measureGlyph(font, lspUtf8ToCodepoint(buf, len), &adv, &il, &ir);
    } else {
        // ★ 缺字: smartPrint() 会用**兜底字体**画一个 '?', 这里就按那个 '?' 的字形量,
        //   这样 '?' 占的宽度会被算进去 (旧实现把缺失字符记成宽度 0, 测量值偏窄)。
        const uint8_t* fb = getFallbackFont();
        if (fb) measureGlyph(fb, (uint16_t)'?', &adv, &il, &ir);
    }

    if (advance)  *advance  = adv;
    if (inkLeft)  *inkLeft  = il;
    if (inkRight) *inkRight = ir;
    updateCharCache(buf, font, keyFont, height, mode, adv, il, ir);
    return font;
}

// ==================== smartScan / 墨迹扫描 ====================
// ★ 与 smartPrint() 用**同一套**规则走一遍字符串:
//   逐字符挑字体 → 按实际步进 (advance) 推进笔 → 记下墨迹左右边界。
//   返回墨迹右边界; inkLeft / inkRight 给出完整包围盒 (供精确居中用)。
int LiwareSmartPrint::scanInk(const char* str, int* inkLeft, int* inkRight, int* advance) {
    if (inkLeft)  *inkLeft  = 0;
    if (inkRight) *inkRight = 0;
    if (advance)  *advance  = 0;
    if (!display || !str || !*str) return 0;

    const uint8_t* savedFont = currentFont;
    int savedHeight = Font_Height;
    int effectiveHeight = (fontMode == MODE_AUTO) ? Font_Height : lockedHeight;
    const uint8_t* keyFont = (fontMode == MODE_USE_FONT) ? lockedFont
                           : (fontMode == MODE_AUTO)      ? currentFont
                                                          : nullptr;
    const uint8_t mode = (uint8_t)fontMode;

    int pen = 0;                    // 笔位置: 每字符 += 真实步进 (delta_x)
    int left = 0, right = 0;        // 墨迹左右边界 (相对笔起点)
    bool hasInk = false;

    while (*str) {
        int len = utf8_char_len(str);
        if (len == 0) break;
        char buf[5];
        strncpy(buf, str, len);
        buf[len] = '\0';
        str += len;

        // 控制字符不绘制, 也不占位置
        if (len == 1 && (buf[0] < 0x20 || buf[0] == 0x7F)) continue;

        int16_t adv = 0, il = 0, ir = 0;
        resolveChar(buf, keyFont, effectiveHeight, mode, &adv, &il, &ir);

        if (ir > il) {              // 该字符有墨迹
            const int l = pen + il, r = pen + ir;
            if (!hasInk) { left = l; right = r; hasInk = true; }
            else {
                if (l < left)  left  = l;
                if (r > right) right = r;
            }
        }
        pen += adv;
    }

    if (savedFont) display->setFont(savedFont);
    Font_Height = savedHeight;

    if (advance) *advance = pen;   // 笔总进 = 各字符步进之和 (与有没有墨迹无关)
    if (!hasInk) return 0;
    if (inkLeft)  *inkLeft  = left;
    if (inkRight) *inkRight = right;
    return right;                  // 墨迹右边界 = 笔起点 → 最右墨迹像素
}

int LiwareSmartPrint::smartScan(const char* str) {
    int l = 0, r = 0;
    return scanInk(str, &l, &r);
}

int LiwareSmartPrint::getCharAdvance(const char* utf8_char) {
    if (!display || !utf8_char || !*utf8_char) return 0;
    // ★ 只取**第一个**字符: resolveChar 的缓存键就是传进去的这串字节,
    //   多传几个字符会把缓存写脏。
    const int len = utf8_char_len(utf8_char);
    if (len == 0) return 0;
    char buf[5];
    strncpy(buf, utf8_char, len);
    buf[len] = '\0';

    const int height = (fontMode == MODE_AUTO) ? Font_Height : lockedHeight;
    const uint8_t* keyFont = (fontMode == MODE_USE_FONT) ? lockedFont
                           : (fontMode == MODE_AUTO)      ? currentFont
                                                          : nullptr;
    const uint8_t mode = (uint8_t)fontMode;

    int16_t adv = 0;
    resolveChar(buf, keyFont, height, mode, &adv, nullptr, nullptr);
    return (int)adv;
}

int LiwareSmartPrint::getStrAdvance(const char* str) {
    int adv = 0;
    scanInk(str, nullptr, nullptr, &adv);
    return adv;
}

int LiwareSmartPrint::getCharWidth(const char* utf8_char) {
    return getStrWidth(utf8_char);   // 复用句子缓存
}

int LiwareSmartPrint::getStrWidth(const char* str) {
    if (!display || !str) return 0;
    // ★ 句子缓存的键必须带字体上下文: 同一个字符串在不同字号/字体链下宽度不同,
    //   只按哈希比会把"12px 量过的 HH:MM"当成"62px 的宽度"。
    const int height = (fontMode == MODE_AUTO) ? Font_Height : lockedHeight;
    const uint8_t* keyFont = (fontMode == MODE_USE_FONT) ? lockedFont
                           : (fontMode == MODE_AUTO)      ? currentFont
                                                          : nullptr;
    const uint8_t mode = (uint8_t)fontMode;

    uint32_t h = hash32(str);
    int cached = findSentenceCache(h, keyFont, height, mode);
    if (cached >= 0) return cached;

    int l = 0, r = 0;
    int width = scanInk(str, &l, &r);          // = 墨迹右边界
    updateSentenceCache(h, keyFont, height, mode, width);
    return width;
}

// ==================== 真实墨迹包围盒 (精确居中/对齐) ====================
// 与 getStrWidth() 共用同一次扫描 (scanInk), 只是额外给出左边界。
int LiwareSmartPrint::getStrInkBounds(const char* str, int* inkLeft, int* inkRight) {
    int l = 0, r = 0;
    scanInk(str, &l, &r);
    if (inkLeft)  *inkLeft  = l;
    if (inkRight) *inkRight = r;
    return r - l;
}

int16_t LiwareSmartPrint::getCenteredCursorX(const char* str, int16_t centerX) {
    int l = 0, r = 0;
    getStrInkBounds(str, &l, &r);
    // 墨迹中心 = 笔起点 + (l + r) / 2, 令它落在 centerX 上。
    // ★ 用 (l + r + 1) / 2 而不是 (l + r) / 2: 后者是向下取整, 当 l+r 为奇数时
    //   会把文字多推 1px, 左右白边就差 2px; 四舍五入后左右差 ≤1px。
    return (int16_t)(centerX - (l + r + 1) / 2);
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