// ============================================================
// Fonts.h — 多语言字体注册表 (LiwareTech / LiwareTidelUI)
// ------------------------------------------------------------
// ★ 这里列出的**全部是 U8g2 内置字体**, 数据就在
//   lib/U8g2_for_Adafruit_GFX/src/u8g2_fonts.c 里, 无需额外字库文件。
//
// 用法 (见 main.cpp setup):
//   为每个高度注册一个"以 nullptr 结尾"的字体数组,
//   LiwareSmartPrint 会**逐字符**按该顺序挑选第一个含该字的字体 ——
//   于是中文/日文/韩文/Emoji 混排能自动兜底, 不用手动切字体。
//
// 注意顺序: 中文放最前 (常用优先), 日文三套覆盖不同字集, 最后才轮到
// 英文/数字兜底字体。
// ============================================================
#ifndef LIWARE_FONTS_H
#define LIWARE_FONTS_H

#include <U8g2_for_Adafruit_GFX.h>

// ========== 中文 ==========
#define Font_Chinese12 u8g2_font_wqy12_t_gb2312
#define Font_Chinese14 u8g2_font_wqy14_t_gb2312
#define Font_Chinese16 u8g2_font_wqy16_t_gb2312

// ========== 英文 / 数字 ==========
#define Font_English_4x6 u8g2_font_4x6_tr

// ========== 日文 (12px / 16px 各三套, 覆盖不同字集) ==========
#define Font_Janpanese12_1 u8g2_font_b12_t_japanese1
#define Font_Janpanese12_2 u8g2_font_b12_t_japanese2
#define Font_Janpanese12_3 u8g2_font_b12_t_japanese3
#define Font_Janpanese16_1 u8g2_font_b16_t_japanese1
#define Font_Janpanese16_2 u8g2_font_b16_t_japanese2
#define Font_Janpanese16_3 u8g2_font_b16_t_japanese3

// ========== 韩文 / Emoji / 符号 ==========
#define Font_Korean1 u8g2_font_unifont_t_korean1
#define Font_Korean2 u8g2_font_unifont_t_korean2
#define Font_emoji   u8g2_font_unifont_t_emoticons

// ★★ 常用符号 / Emoji 字库 (2026-10-19 新增) ★★
//   覆盖 unifont 的 "Symbols" 区: U+2000-U+23FF、U+2500-U+25FF(几何图形)、
//   U+2600-U+26FF(杂项符号)、U+2700-U+27BF(dingbats)。
//   常用例: ♡ ♥ ☆ ★ ○ ● ◎ ◇ ◆ □ ■ △ ▲ → ← ↑ ↓ ☻ ☺ ✓ ✗ ⚠ ☀ ☁ ♪ ♫ …
//   ★ 它是 16x16 的 unifont 网格, 但和 Font_emoji 一样可以放进 12px 链 ——
//     布局高度由 useFont(font, 12) 的 **height 参数**决定, 不看链内字体的实际网格;
//     符号本身笔画小 (实际约占 10~12px), 视觉上和 12px 正文是协调的。
//   ★ 放在 Font_emoji **之后** (表情优先走 emoticons, 这里只接符号),
//     放在 Font_English_4x6 **之前** (别让 4x6 抢先兜底)。
#define Font_Symbol12 u8g2_font_unifont_t_symbols

// ========== 本项目专用 (纯数字, 不参与多语言兜底) ==========
#define Font_BigClock u8g2_font_logisoso38_tn   // 综合组件大号时间
#define Font_HugeClock u8g2_font_logisoso62_tn  // ★ 休眠时钟的大号时间 (38px 的 ~1.6 倍)
#define Font_Volt     u8g2_font_6x12_tf         // 电池电压

#endif  // LIWARE_FONTS_H
