// ============================================================
// Fonts.h — LiwareSmartPrint 字体注册表 (LiwareTech)
// ------------------------------------------------------------
// 按 LiwareTidelUI 手册注册字体。大部分字体用于自动兜底切换:
// 主字体缺字时 LiwareSmartPrint 自动在同高度字体列表中寻找。
//
// 自定义字体 (src/ 下):
//   Source_Han_Sans_B12.c   — 思源黑体 12px (GB2312 全字符)
//   Montserrat_Bold_24.c    — Montserrat 粗体 24px (拉丁)
//   Montserrat_SemiBold_12.c— Montserrat 半粗 12px (拉丁, 默认)
// 注意: 这些 .h 依赖 U8g2lib.h, 为避免与 U8g2_for_Adafruit_GFX
// 冲突, 这里直接 extern 声明数组符号, 不 include 其头文件。
// ============================================================

#ifndef LIWARE_FONTS_H
#define LIWARE_FONTS_H

#include <U8g2_for_Adafruit_GFX.h>

// ========== 自定义字体符号 (src/*.c) ==========
extern const uint8_t Source_Han_Sans_B12[];
extern const uint8_t Montserrat_Bold_24[];
extern const uint8_t Montserrat_SemiBold_12[];
extern const uint8_t u8g2_font_IPA_12[];   // 国际音标 12px (tools/make_ipa_font.py 生成)

// ========== 中文 ==========
#define Font_Chinese12 u8g2_font_wqy12_t_gb2312
#define Font_Chinese14 u8g2_font_wqy14_t_gb2312
#define Font_Chinese16 u8g2_font_wqy16_t_gb2312

// ========== 思源黑体 ==========
#define Font_Source_Han_sans_Bold_12 Source_Han_Sans_B12

// ========== 英文 / 数字 ==========
#define Font_English_4x6 u8g2_font_4x6_tr

// ========== 日文 (12px / 16px 三套) ==========
#define Font_Janpanese12_1 u8g2_font_b12_t_japanese1
#define Font_Janpanese12_2 u8g2_font_b12_t_japanese2
#define Font_Janpanese12_3 u8g2_font_b12_t_japanese3
#define Font_Janpanese16_1 u8g2_font_b16_t_japanese1
#define Font_Janpanese16_2 u8g2_font_b16_t_japanese2
#define Font_Janpanese16_3 u8g2_font_b16_t_japanese3

// ========== 韩文 / Emoji ==========
#define Font_Korean1 u8g2_font_unifont_t_korean1
#define Font_Korean2 u8g2_font_unifont_t_korean2
#define Font_emoji u8g2_font_unifont_t_emoticons

// ========== 其他 ==========
#define Font_BigTime u8g2_font_inb27_mn
#define Font_DateWeather u8g2_font_wqy12_t_gb2312

// ========== Montserrat ==========
#define Font_MontserratBold24 Montserrat_Bold_24
#define Font_MontserratSemiBold_12 Montserrat_SemiBold_12

#endif // LIWARE_FONTS_H
