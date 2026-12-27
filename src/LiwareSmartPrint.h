/*
*******  LiwareAtom Smart Print  *******

LiwareSmartPrint.h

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
        const uint8_t* font;     // 实际绘制用的字体，nullptr 表示链里没这个字（画 '?'）
        // ★ 缓存键必须带上"首选字体": 同一个 height 下可以有多条字体链,
        //   例如 12px 链 = {中文12, 日文×3, 韩文×2, Emoji, Font_English_4x6}。
        //   只用 (text, height) 做键时, 同一个字符在"以中文12为首选"和
        //   "以英文4x6为首选"两种场景下会互相命中 —— 表现为某个 ASCII 字符
        //   (如 '9') 在 12px 行里突然变成 4x6 大小。keyFont 记录当时的首选字体。
        const uint8_t* keyFont;  // 缓存时的首选字体 (决定从哪条链开始找)
        int height;              // 缓存时的有效高度
        uint8_t mode;            // ★ 缓存时的字体模式 (自动/锁字体/锁高度);
                                 //   自动模式允许跨高度兜底, 锁定模式不允许,
                                 //   所以同一个 (keyFont, height) 也可能挑出不同字体
        // ★ 字形度量 (都相对笔起点) —— 旧实现这里只存一个"墨宽+1"的标量,
        //   那个值既不是步进也不是墨迹边界, 测量结果和 smartPrint() 画出来的不一致:
        //     · 排版是按 advance 推进笔的,
        //     · 右对齐/居中要的是墨迹边界 inkLeft / inkRight。
        int16_t advance;         // 步进 delta_x: 画完这个字笔前进多少
        int16_t inkLeft;         // 墨迹左边界 (= glyph_x_offset)
        int16_t inkRight;        // 墨迹右边界 (= glyph_x_offset + glyph_width); 无墨时 = inkLeft
    };
    CharCacheEntry charCache[CHAR_CACHE_SIZE];
    int charCacheLRU[CHAR_CACHE_SIZE];
    int charCacheCount;

    // 句子缓存（LRU，32项）
    static const int SENTENCE_CACHE_SIZE = 32;
    struct SentenceCacheEntry {
        uint32_t hash;           // 句子哈希
        // ★ 句子缓存必须带上"字体上下文": 同一个字符串在不同字号/字体链下宽度不同。
        //   旧实现只按字符串哈希做键 —— 于是 "HH:MM" 若在 12px 上下文里先被量过,
        //   62px 时钟再问就会拿到 12px 的宽度 (居中/右对齐全错)。
        const uint8_t* keyFont;  // 缓存时的首选字体
        int height;              // 缓存时的有效高度
        uint8_t mode;            // 缓存时的字体模式
        int width;               // 真实墨迹右边界 (与 getStrWidth 的返回值同义)
    };
    SentenceCacheEntry sentenceCache[SENTENCE_CACHE_SIZE];
    int sentenceCacheOrder[SENTENCE_CACHE_SIZE];
    int sentenceCacheCount;

    // 内部辅助函数
    int utf8_char_len(const char *s);
    const uint8_t* findBestFontForChar(const char* buf);  // 不再需要参数，内部根据模式决定
    void touchCharCache(int idx);                          // 把某条目提升为最近使用
    void updateCharCache(const char* text, const uint8_t* font, const uint8_t* keyFont,
                         int height, uint8_t mode,
                         int16_t advance, int16_t inkLeft, int16_t inkRight);
    // ★ 解析单个字符: 先查缓存, 未命中就按 smartPrint() 的规则挑字体并量字形。
    //   返回**实际绘制用的字体**; nullptr = 链里没这个字 (smartPrint 会画 '?')。
    //   ★ 缺字时出参给的是**兜底字体里 '?'** 的度量 —— '?' 画出来了就该占宽度,
    //     旧实现把缺失字符记成宽度 0, 于是测量值比实际画面窄。
    const uint8_t* resolveChar(const char* buf, const uint8_t* keyFont, int height, uint8_t mode,
                               int16_t* advance, int16_t* inkLeft, int16_t* inkRight);
    // 量一个字形: 步进 / 墨迹左右边界 (display 的字体会被切到 font)
    void measureGlyph(const uint8_t* font, uint16_t enc,
                      int16_t* advance, int16_t* inkLeft, int16_t* inkRight);
    // ★ 按 smartPrint() 的排版规则走一遍字符串, 得到真实墨迹包围盒。
    //   返回墨迹右边界 (笔起点 → 最右墨迹像素); 空串 / 全无墨返回 0。
    //   advance != nullptr 时另外给出笔总进 (各字符步进之和)。
    int scanInk(const char* str, int* inkLeft, int* inkRight, int* advance = nullptr);
    uint32_t hash32(const char* str);
    int findSentenceCache(uint32_t hash, const uint8_t* keyFont, int height, uint8_t mode);
    void updateSentenceCache(uint32_t hash, const uint8_t* keyFont, int height, uint8_t mode,
                             int width);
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

    // 智能扫描：算字符串真实宽度（不绘制），同时填充字符缓存。
    // 返回 = **墨迹右边界**（笔起点 → 最右墨迹像素），与 smartPrint() 画出来的完全一致。
    int smartScan(const char* str);

    // 获取单个 UTF-8 字符的宽度（会自动扫描并缓存）
    int getCharWidth(const char* utf8_char);

    // 获取整个字符串的宽度（带句子缓存）
    //   ★ 返回的是**真实墨迹右边界**（笔起点 → 最右墨迹像素），口径与 u8g2 的
    //     getUTF8Width() 一致, 也就是"这段文字画出来到哪结束"。
    //     右对齐    → x = right - getStrWidth(s)   ← 最后一个墨迹像素正好落在 right
    //     截断/适配 → 直接用返回值比 maxW 比较     ← 比的是可见墨迹, 不会溢出
    //     居中      → 别用它 (它只管右边界, 右侧留白会让文字偏左);
    //                 居中请用 getCenteredCursorX()
    //   ★ 旧实现返回的是"逐字符墨宽累加 + 每字符 1px"的值: 既漏掉字间步进(空隙),
    //     又把缺失字符(实际画成 '?')记成 0 宽度, 于是量出来的值和画面不符。
    int getStrWidth(const char* str);

    // ★ 字符串的"真实墨迹"包围盒 (相对笔起点) —— 精确居中 / 对齐用
    //     inkLeft  = 笔起点 → 最左墨迹像素
    //     inkRight = 笔起点 → 最右墨迹像素 (= getStrWidth 的返回值)
    //   返回可见墨迹宽度 (inkRight - inkLeft); 空串 / 无可用字体返回 0。
    //   ★ 调用前必须先用 setCurrentFont() / useFont() / styleText() 定好字体上下文。
    //   ★ 与 getStrWidth() 的区别: 后者只给右边界, 居中还需要左边界才能让
    //     "左右白边相等" (数字字体尤其明显: logisoso62 每个数字左侧留白 4~5px,
    //     '1' 甚至留 13px)。
    int getStrInkBounds(const char* str, int* inkLeft, int* inkRight);

    // 便捷版: 让字符串的**墨迹**在 centerX 处水平居中, 返回需要的笔起点 x
    //   (x = centerX - (inkLeft + inkRight + 1) / 2, 四舍五入到最近像素)
    int16_t getCenteredCursorX(const char* str, int16_t centerX);

    // ★ 单字符的**步进** (画完这个字笔要前进多少) —— 手工逐字排版必须用它。
    //   为什么不能用 getStrWidth(ch): 那给的是**墨迹右边界**, 对 CJK 比步进小 1px
    //   (wqy12: 墨迹 0..11 而步进 12), 拿它当步进会让字间距越来越紧、甚至贴在一起。
    //   (旧实现那个 "+1 经验值, 避免字符粘连" 正是歪打正着补上了这个差)
    int getCharAdvance(const char* utf8_char);

    // ★ 整个字符串的**笔总进** (各字符步进之和), 用于"遮盖/占位"这类要覆盖整段文字的场合
    int getStrAdvance(const char* str);

    // 现代 UI 辅助函数
    void drawRoundedBox(int x, int y, int w, int h, int r, bool fill = true);
    void drawShadowBox(int x, int y, int w, int h, int blur = 1);
};

// 全局对象，保持 TidelUI.xxx() 调用风格
extern LiwareSmartPrint TidelUI;

#endif