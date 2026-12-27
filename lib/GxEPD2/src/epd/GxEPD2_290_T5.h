// Display Library for SPI e-paper panels from Dalian Good Display and boards from Waveshare.
// Requires HW SPI and Adafruit_GFX. Caution: these e-papers require 3.3V supply AND data lines!
//
// based on Demo Example from Good Display: http://www.e-paper-display.com/download_list/downloadcategoryid=34&isMode=false.html
// Controller: UC8151D : https://v4.cecdn.yun300.cn/100001_1909185148/UC8151D.pdf
//
// Author: Jean-Marc Zingg
//
// Version: see library.properties
//
// Library: https://github.com/ZinggJM/GxEPD2

#ifndef _GxEPD2_290_T5_H_
#define _GxEPD2_290_T5_H_

#include "../GxEPD2_EPD.h"

// 屏幕型号选择：在包含本头文件之前，取消注释以下宏之一，或通过编译选项定义
// #define WFT0290CZ10   // 第一块屏，需增强驱动（黑色更深，灰阶更明显）
// #define WFS0290CF19   // 第二块屏，使用默认LUT（不定义任何宏时，默认此型号）

class GxEPD2_290_T5D : public GxEPD2_EPD
{
  public:
    // attributes
    static const uint16_t WIDTH = 128;
    static const uint16_t WIDTH_VISIBLE = WIDTH;
    static const uint16_t HEIGHT = 296;
    static const GxEPD2::Panel panel = GxEPD2::GDEW029T5D;
    static const bool hasColor = false;
    static const bool hasPartialUpdate = true;
    static const bool hasFastPartialUpdate = true;
    static const uint16_t power_on_time = 100; // ms, e.g. 96606us
    static const uint16_t power_off_time = 50; // ms, e.g. 39711us
    static const uint16_t full_refresh_time = 3500; // ms, e.g. 3251067us
    static const uint16_t partial_refresh_time = 750; // ms, e.g. 704907us
    // constructor
    GxEPD2_290_T5D(int16_t cs, int16_t dc, int16_t rst, int16_t busy);
    // methods (virtual)
    //  Support for Bitmaps (Sprites) to Controller Buffer and to Screen
    void clearScreen(uint8_t value = 0xFF); // init controller memory and screen (default white)
    void writeScreenBuffer(uint8_t value = 0xFF); // init controller memory (default white)
    void writeScreenBufferAgain(uint8_t value = 0xFF); // init previous buffer controller memory (default white)
    // write to controller memory, without screen refresh; x and w should be multiple of 8
    void writeImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImageForFullRefresh(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                        int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                        int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // for differential update: set current and previous buffers equal (for fast partial update to work correctly)
    void writeImageAgain(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeImagePartAgain(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                             int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // write sprite of native data to controller memory, without screen refresh; x and w should be multiple of 8
    void writeNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // write to controller memory, with screen refresh; x and w should be multiple of 8
    void drawImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void drawImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                       int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void drawImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void drawImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                       int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    // write sprite of native data to controller memory, with screen refresh; x and w should be multiple of 8
    void drawNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void refresh(bool partial_update_mode = false); // screen refresh from controller memory to full screen
    void refresh(int16_t x, int16_t y, int16_t w, int16_t h); // screen refresh from controller memory, partial screen
    void powerOff(); // turns off generation of panel driving voltages, avoids screen fading over time
    void hibernate(); // turns powerOff() and sets controller to deep sleep for minimum power use, ONLY if wakeable by RST (rst >= 0)
    // ===== 灰度模式扩展 (UC8151D: 双平面 + 自定义LUT) =====
    // 4G: 2bpp灰度 → 双平面(0x10旧/0x13新) + 4级LUT, 一次刷新出4级灰度
    // 8G/16G: 时间灰度, 多轮刷新(每轮3级), 参照 antirez/uc8151_micropython
    // 浓度: 缩放LUT驱动帧数, 让最深色变淡(整屏偏白)或变浓(偏黑)
    void _Init_4G(); // 灰度模式初始化: PSR LUT_REG + 4G LUT(按当前浓度) + PowerOn
    void setGreyDensity(uint8_t pct); // 浓度 25..125%, 影响4G LUT帧数
    void setGreyScale(uint8_t k);     // ★ LUT 帧数倍率 (默认 4, 见 .cpp 说明)
    void writeImage_4G(const uint8_t bitmap[], uint8_t bpp, int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void writeGreyPlanes(const uint8_t* planePrev, const uint8_t* planeCur); // 8G/16G: 全屏双平面 (面板坐标, 位1=黑)
    void setGreyLUT(uint8_t wwFrames, uint8_t bbFrames, uint8_t wbFrames, uint8_t bwFrames, uint8_t vcomFrames); // 8G/16G: 动态时长LUT
    void refreshGrey(); // 灰度刷新 (0x12 + full wait)
    // ★★ 退出灰度模式 (2026-10-18): 灰度刷新之后**必须**调一次 ★★
    //   灰度通道会把 PSR 设成 0xbf(寄存器 LUT) 并把 0x20..0x24 换成灰度波形,
    //   同时把 EPD 层的 _using_partial_mode 置为 true; 而所有普通写入函数的开头
    //   都是 `if (!_using_partial_mode) _Init_Part();` —— 不复位这个标志, 之后
    //   所有黑白刷新都会拿着灰度 LUT 去刷:
    //       · 帧数为 0 的槽根本不驱动 → 新内容画不上、旧内容擦不掉;
    //       · 每局刷一次就叠一层残影 → 屏幕越用越脏 (实测: 8/16 灰度后歌曲
    //         信息刷不出来, 且整屏逐渐变灰)。
    //   本方法只复位标志 (不动寄存器、不清屏), 下一次普通刷新会自己
    //   _Init_Part() 恢复 partial LUT; 而 _Init_4G()/writeGreyPlanes() 都是
    //   无条件调用 _Init_4G() 的, 所以再进灰度也不受影响。
    void endGreyMode();
    void clearScreenStrong(uint8_t value = 0xFF); // OTP LUT 全屏强刷: 0xFF=白, 0x00=黑
    // ★ 屏外那一圈的边框颜色: VBD[1:0] (0x50 CDI 命令)
    //     false = 0x97 → VBDW 白边 (原厂默认)
    //     true  = 0x94 → VBDB 黑边
    //   与 _greyScale 不同, 这个位不会被自动重写, 所以本方法会**立即**下发 CDI,
    //   之后的全刷/局刷/灰度刷新都会沿用同一个值。
    void setBorderBlack(bool on);
  private:
    uint8_t _greyDensity = 100;   // 灰度驱动浓度 (%)
    uint8_t _greyScale   = 6;     // ★ LUT 帧数倍率 —— 原版表帧数偏小, 驱动时长
                                  //   不足会把白底推灰; ×4 仍略灰, 提到 ×6
    bool    _greyActive  = false; // 是否已切入灰度模式 (首次进入时清屏一次)
    bool    _borderBlack = false; // ★ 边框颜色 (false=白边 0x97 / true=黑边 0x94)
    void _writeScreenBuffer(uint8_t command, uint8_t value);
    void _writeImage(uint8_t command, const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void _writeImagePart(uint8_t command, const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                         int16_t x, int16_t y, int16_t w, int16_t h, bool invert = false, bool mirror_y = false, bool pgm = false);
    void _setPartialRamArea(uint16_t x, uint16_t y, uint16_t w, uint16_t h);
    void _PowerOn();
    void _PowerOff();
    void _InitDisplay();
    void _Init_Full();
    void _Init_Part();
    void _Update_Full();
    void _Update_Part();
  private:
    static const unsigned char lut_20_vcomDC_partial[];
    static const unsigned char lut_21_ww_partial[];
    static const unsigned char lut_22_bw_partial[];
    static const unsigned char lut_23_wb_partial[];
    static const unsigned char lut_24_bb_partial[];
    static const unsigned char lut_20_vcom0_4G[];
    static const unsigned char lut_21_ww_4G[];
    static const unsigned char lut_22_bw_4G[];
    static const unsigned char lut_23_wb_4G[];
    static const unsigned char lut_24_bb_4G[];
};

#endif