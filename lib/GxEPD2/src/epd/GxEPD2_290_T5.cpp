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

#include "GxEPD2_290_T5.h"   // 本文件就是 T5D 类的权威定义与实现 (见头文件顶部说明)

// ========================= 屏幕型号特定参数 =========================
// 如果定义了 WFT0290CZ10，则使用增强型 LUT 和电源配置
// 否则默认使用 WFS0290CF19 的原版设置

  // 第一块屏：部分更新 LUT 的相位长度增加（加深黑色）
  #define Tx19 0x38   // 原为 0x38
  // VCOM 电压提高 (0x12 参考 Display_EPD_W21)
  #define VCOM_VALUE 0x12
  // 启用电源增强配置
  #define ENABLE_POWER_BOOST

GxEPD2_290_T5D::GxEPD2_290_T5D(int16_t cs, int16_t dc, int16_t rst, int16_t busy) :
  GxEPD2_EPD(cs, dc, rst, busy, LOW, 10000000, WIDTH, HEIGHT, panel, hasColor, hasPartialUpdate, hasFastPartialUpdate)
{
}

void GxEPD2_290_T5D::clearScreen(uint8_t value)
{
  writeScreenBuffer(value);
  refresh(true);
  writeScreenBufferAgain(value);
}

void GxEPD2_290_T5D::writeScreenBuffer(uint8_t value)
{
  if (!_using_partial_mode) _Init_Part();
  if (_initial_write) _writeScreenBuffer(0x10, value); // set previous
  _writeScreenBuffer(0x13, value); // set current
  _initial_write = false; // initial full screen buffer clean done
}

void GxEPD2_290_T5D::writeScreenBufferAgain(uint8_t value)
{
  if (!_using_partial_mode) _Init_Part();
  _writeScreenBuffer(0x13, value); // set current
}

void GxEPD2_290_T5D::_writeScreenBuffer(uint8_t command, uint8_t value)
{
  _writeCommand(command);
  _startTransfer();
  for (uint32_t i = 0; i < uint32_t(WIDTH) * uint32_t(HEIGHT) / 8; i++)
  {
    _transfer(value);
  }
  _endTransfer();
}

void GxEPD2_290_T5D::writeImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  _writeImage(0x13, bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_290_T5D::writeImageForFullRefresh(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  _writeImage(0x10, bitmap, x, y, w, h, invert, mirror_y, pgm);
  _writeImage(0x13, bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_290_T5D::writeImageAgain(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  _writeImage(0x13, bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_290_T5D::_writeImage(uint8_t command, const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (_initial_write) writeScreenBuffer(); // initial full screen buffer clean
  delay(1); // yield() to avoid WDT on ESP8266 and ESP32
  int16_t wb = (w + 7) / 8; // width bytes, bitmaps are padded
  x -= x % 8; // byte boundary
  w = wb * 8; // byte boundary
  int16_t x1 = x < 0 ? 0 : x; // limit
  int16_t y1 = y < 0 ? 0 : y; // limit
  int16_t w1 = x + w < int16_t(WIDTH) ? w : int16_t(WIDTH) - x; // limit
  int16_t h1 = y + h < int16_t(HEIGHT) ? h : int16_t(HEIGHT) - y; // limit
  int16_t dx = x1 - x;
  int16_t dy = y1 - y;
  w1 -= dx;
  h1 -= dy;
  if ((w1 <= 0) || (h1 <= 0)) return;
  if (!_using_partial_mode) _Init_Part();
  _writeCommand(0x91); // partial in
  _setPartialRamArea(x1, y1, w1, h1);
  _writeCommand(command);
  _startTransfer();
  for (int16_t i = 0; i < h1; i++)
  {
    for (int16_t j = 0; j < w1 / 8; j++)
    {
      uint8_t data;
      // use wb, h of bitmap for index!
      int16_t idx = mirror_y ? j + dx / 8 + ((h - 1 - (i + dy))) * wb : j + dx / 8 + (i + dy) * wb;
      if (pgm)
      {
#if defined(__AVR) || defined(ESP8266) || defined(ESP32)
        data = pgm_read_byte(&bitmap[idx]);
#else
        data = bitmap[idx];
#endif
      }
      else
      {
        data = bitmap[idx];
      }
      if (invert) data = ~data;
      _transfer(data);
    }
  }
  _endTransfer();
  _writeCommand(0x92); // partial out
  delay(1); // yield() to avoid WDT on ESP8266 and ESP32
}

void GxEPD2_290_T5D::writeImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                    int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  _writeImagePart(0x13, bitmap, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_290_T5D::writeImagePartAgain(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
    int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  _writeImagePart(0x13, bitmap, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_290_T5D::_writeImagePart(uint8_t command, const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                    int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (_initial_write) writeScreenBuffer(); // initial full screen buffer clean
  delay(1); // yield() to avoid WDT on ESP8266 and ESP32
  if ((w_bitmap < 0) || (h_bitmap < 0) || (w < 0) || (h < 0)) return;
  if ((x_part < 0) || (x_part >= w_bitmap)) return;
  if ((y_part < 0) || (y_part >= h_bitmap)) return;
  int16_t wb_bitmap = (w_bitmap + 7) / 8; // width bytes, bitmaps are padded
  x_part -= x_part % 8; // byte boundary
  w = w_bitmap - x_part < w ? w_bitmap - x_part : w; // limit
  h = h_bitmap - y_part < h ? h_bitmap - y_part : h; // limit
  x -= x % 8; // byte boundary
  w = 8 * ((w + 7) / 8); // byte boundary, bitmaps are padded
  int16_t x1 = x < 0 ? 0 : x; // limit
  int16_t y1 = y < 0 ? 0 : y; // limit
  int16_t w1 = x + w < int16_t(WIDTH) ? w : int16_t(WIDTH) - x; // limit
  int16_t h1 = y + h < int16_t(HEIGHT) ? h : int16_t(HEIGHT) - y; // limit
  int16_t dx = x1 - x;
  int16_t dy = y1 - y;
  w1 -= dx;
  h1 -= dy;
  if ((w1 <= 0) || (h1 <= 0)) return;
  if (!_using_partial_mode) _Init_Part();
  _writeCommand(0x91); // partial in
  _setPartialRamArea(x1, y1, w1, h1);
  _writeCommand(command);
  _startTransfer();
  for (int16_t i = 0; i < h1; i++)
  {
    for (int16_t j = 0; j < w1 / 8; j++)
    {
      uint8_t data;
      // use wb_bitmap, h_bitmap of bitmap for index!
      int16_t idx = mirror_y ? x_part / 8 + j + dx / 8 + ((h_bitmap - 1 - (y_part + i + dy))) * wb_bitmap : x_part / 8 + j + dx / 8 + (y_part + i + dy) * wb_bitmap;
      if (pgm)
      {
#if defined(__AVR) || defined(ESP8266) || defined(ESP32)
        data = pgm_read_byte(&bitmap[idx]);
#else
        data = bitmap[idx];
#endif
      }
      else
      {
        data = bitmap[idx];
      }
      if (invert) data = ~data;
      _transfer(data);
    }
  }
  _endTransfer();
  _writeCommand(0x92); // partial out
  delay(1); // yield() to avoid WDT on ESP8266 and ESP32
}

void GxEPD2_290_T5D::writeImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (black)
  {
    writeImage(black, x, y, w, h, invert, mirror_y, pgm);
  }
}

void GxEPD2_290_T5D::writeImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                    int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (black)
  {
    writeImagePart(black, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
  }
}

void GxEPD2_290_T5D::writeNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (data1)
  {
    writeImage(data1, x, y, w, h, invert, mirror_y, pgm);
  }
}

void GxEPD2_290_T5D::drawImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeImage(bitmap, x, y, w, h, invert, mirror_y, pgm);
  refresh(x, y, w, h);
  writeImageAgain(bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_290_T5D::drawImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                   int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeImagePart(bitmap, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
  refresh(x, y, w, h);
  writeImagePartAgain(bitmap, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_290_T5D::drawImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (black)
  {
    drawImage(black, x, y, w, h, invert, mirror_y, pgm);
  }
}

void GxEPD2_290_T5D::drawImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                   int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (black)
  {
    drawImagePart(black, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
  }
}

void GxEPD2_290_T5D::drawNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (data1)
  {
    drawImage(data1, x, y, w, h, invert, mirror_y, pgm);
  }
}

void GxEPD2_290_T5D::refresh(bool partial_update_mode)
{
  if (partial_update_mode) refresh(0, 0, WIDTH, HEIGHT);
  else
  {
    if (_using_partial_mode) _Init_Full();
    _Update_Full();
    _initial_refresh = false; // initial full update done
  }
}

void GxEPD2_290_T5D::refresh(int16_t x, int16_t y, int16_t w, int16_t h)
{
  if (_initial_refresh) return refresh(false); // initial update needs be full update
  // intersection with screen
  int16_t w1 = x < 0 ? w + x : w; // reduce
  int16_t h1 = y < 0 ? h + y : h; // reduce
  int16_t x1 = x < 0 ? 0 : x; // limit
  int16_t y1 = y < 0 ? 0 : y; // limit
  w1 = x1 + w1 < int16_t(WIDTH) ? w1 : int16_t(WIDTH) - x1; // limit
  h1 = y1 + h1 < int16_t(HEIGHT) ? h1 : int16_t(HEIGHT) - y1; // limit
  if ((w1 <= 0) || (h1 <= 0)) return; 
  // make x1, w1 multiple of 8
  w1 += x1 % 8;
  if (w1 % 8 > 0) w1 += 8 - w1 % 8;
  x1 -= x1 % 8;
  if (!_using_partial_mode) _Init_Part();
  _writeCommand(0x91); // partial in
  _setPartialRamArea(x1, y1, w1, h1);
  _Update_Part();
  _writeCommand(0x92); // partial out
}

void GxEPD2_290_T5D::powerOff(void)
{
  _PowerOff();
}

void GxEPD2_290_T5D::hibernate()
{
  _PowerOff();
  if (_rst >= 0)
  {
    _writeCommand(0x07); // deep sleep
    _writeData(0xA5);    // check code
    _hibernating = true;
  }
}

void GxEPD2_290_T5D::_setPartialRamArea(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
  uint16_t xe = (x + w - 1) | 0x0007; // byte boundary inclusive (last byte)
  uint16_t ye = y + h - 1;
  x &= 0xFFF8; // byte boundary
  _writeCommand(0x90); // partial window
  //_writeData(x / 256);
  _writeData(x % 256);
  //_writeData(xe / 256);
  _writeData(xe % 256);
  _writeData(y / 256);
  _writeData(y % 256);
  _writeData(ye / 256);
  _writeData(ye % 256);
  _writeData(0x01); // don't see any difference
  //_writeData(0x00); // don't see any difference
}

void GxEPD2_290_T5D::_PowerOn()
{
  if (!_power_is_on)
  {
    _writeCommand(0x04);
    _waitWhileBusy("_PowerOn", power_on_time);
  }
  _power_is_on = true;
}

void GxEPD2_290_T5D::_PowerOff()
{
  _writeCommand(0x02); // power off
  _waitWhileBusy("_PowerOff", power_off_time);
  _power_is_on = false;
  _using_partial_mode = false;
}

void GxEPD2_290_T5D::_InitDisplay()
{
  if (_hibernating) _reset();
  _writeCommand(0x00); // panel setting
  _writeData(0x1f);    // LUT from OTP, 128x296
  _writeCommand(0x61); //resolution setting
  _writeData (WIDTH);
  _writeData (HEIGHT >> 8);
  _writeData (HEIGHT & 0xFF);
  _writeCommand(0x50); // VCOM AND DATA INTERVAL SETTING
  // ★ VBD[1:0] = 屏外那一圈的边框电压源, 用 setBorderBlack() 切换:
  //     0x97 → bit1:0 = 11 = VBDW (白边, 原厂默认)
  //     0x94 → bit1:0 = 00 = VBDB (黑边)
  //   DDX(5:4)=01 与 VCOM 间隔位(3:2)=01 保持不变。
  _writeData(_borderBlack ? 0x94 : 0x97);
  // 备查: WBmode:VBDF 17|D7 VBDW 97 VBDB 57   WBRmode:VBDF F7 VBDW 77 VBDB 37  VBDR B7
}

// ======================== 部分更新 LUT（根据屏幕型号条件编译） ========================

#ifdef WFT0290CZ10
  // 第一块屏：增大相位长度，加深黑色 (Tx19 已定义为 0x50)
#else
  // 第二块屏：原版 LUT (Tx19 = 0x38)
#endif
// 注意：无论哪种型号，数组内容相同，但 Tx19 宏不同，因此无需分两份定义。
// 以下为共用数组，其中第二字节为 Tx19 宏。
const unsigned char GxEPD2_290_T5D::lut_20_vcomDC_partial[] PROGMEM =
{
  0x00, Tx19, 0x01, 0x00, 0x00, 0x01,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00,
};

const unsigned char GxEPD2_290_T5D::lut_21_ww_partial[] PROGMEM =
{
  0x00, Tx19, 0x01, 0x00, 0x00, 0x01,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

const unsigned char GxEPD2_290_T5D::lut_22_bw_partial[] PROGMEM =
{
  0x80, Tx19, 0x01, 0x00, 0x00, 0x01,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

const unsigned char GxEPD2_290_T5D::lut_23_wb_partial[] PROGMEM =
{
  0x40, Tx19, 0x01, 0x00, 0x00, 0x01,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

const unsigned char GxEPD2_290_T5D::lut_24_bb_partial[] PROGMEM =
{
  0x00, Tx19, 0x01, 0x00, 0x00, 0x01,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

// ======================== 4G 灰度 LUT（根据屏幕型号条件编译） ========================

#ifdef WFT0290CZ10
  // 第一块屏：增加所有黑色相关帧数（BB、BW、VCOM）
  const unsigned char GxEPD2_290_T5D::lut_20_vcom0_4G[] PROGMEM =
  {
    0x00, 0x10, 0x00, 0x00, 0x00, 0x01,
    0x60, 0x20, 0x20, 0x00, 0x00, 0x01,
    0x00, 0x20, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x1A, 0x10, 0x01, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_21_ww_4G[] PROGMEM =
  {
    0x40, 0x10, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x20, 0x20, 0x00, 0x00, 0x01,
    0x10, 0x20, 0x10, 0x00, 0x00, 0x01,
    0xA0, 0x1A, 0x01, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_22_bw_4G[] PROGMEM =
  {
    0x40, 0x10, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x20, 0x20, 0x00, 0x00, 0x01,
    0x00, 0x20, 0x10, 0x00, 0x00, 0x01,
    0x99, 0x0C, 0x01, 0x03, 0x04, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_23_wb_4G[] PROGMEM =
  {
    0x40, 0x10, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x20, 0x20, 0x00, 0x00, 0x01,
    0x00, 0x20, 0x10, 0x00, 0x00, 0x01,
    0x99, 0x0B, 0x04, 0x04, 0x01, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_24_bb_4G[] PROGMEM =
  {
    0x80, 0x10, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x20, 0x20, 0x00, 0x00, 0x01,
    0x20, 0x20, 0x10, 0x00, 0x00, 0x01,
    0x50, 0x1A, 0x01, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
#else
  // 第二块屏：原版 4G LUT
  const unsigned char GxEPD2_290_T5D::lut_20_vcom0_4G[] PROGMEM =
  {
    0x00, 0x0A, 0x00, 0x00, 0x00, 0x01,
    0x60, 0x14, 0x14, 0x00, 0x00, 0x01,
    0x00, 0x14, 0x00, 0x00, 0x00, 0x01,
    0x00, 0x13, 0x0A, 0x01, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_21_ww_4G[] PROGMEM =
  {
    0x40, 0x0A, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x14, 0x14, 0x00, 0x00, 0x01,
    0x10, 0x14, 0x0A, 0x00, 0x00, 0x01,
    0xA0, 0x13, 0x01, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_22_bw_4G[] PROGMEM =
  {
    0x40, 0x0A, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x14, 0x14, 0x00, 0x00, 0x01,
    0x00, 0x14, 0x0A, 0x00, 0x00, 0x01,
    0x99, 0x0C, 0x01, 0x03, 0x04, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_23_wb_4G[] PROGMEM =
  {
    0x40, 0x0A, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x14, 0x14, 0x00, 0x00, 0x01,
    0x00, 0x14, 0x0A, 0x00, 0x00, 0x01,
    0x99, 0x0B, 0x04, 0x04, 0x01, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
  const unsigned char GxEPD2_290_T5D::lut_24_bb_4G[] PROGMEM =
  {
    0x80, 0x0A, 0x00, 0x00, 0x00, 0x01,
    0x90, 0x14, 0x14, 0x00, 0x00, 0x01,
    0x20, 0x14, 0x0A, 0x00, 0x00, 0x01,
    0x50, 0x13, 0x01, 0x00, 0x00, 0x01,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  };
#endif

// ======================== 核心初始化函数（含电源增强） ========================

void GxEPD2_290_T5D::_Init_Full()
{
  _InitDisplay();
  _PowerOn();
  _using_partial_mode = false;
}

void GxEPD2_290_T5D::_Init_Part()
{
  _InitDisplay();

#ifdef ENABLE_POWER_BOOST
  // 针对 WFT0290CZ10 增加电源配置（参考 Display_EPD_W21）
  _writeCommand(0x01);     // POWER SETTING
  _writeData(0x03);
  _writeData(0x00);
  _writeData(0x2b);
  _writeData(0x2b);
  _writeData(0x03);

  _writeCommand(0x06);     // BOOST SOFT START
  _writeData(0x17);
  _writeData(0x17);
  _writeData(0x17);

  _writeCommand(0x30);     // PLL / Temperature control
  _writeData(0x3C);        // 3A 100Hz, 29 150Hz, 39 200Hz, 31 171Hz
#endif

  _writeCommand(0x00); //panel setting
  _writeData(hasFastPartialUpdate ? 0xbf : 0x1f); // for test with OTP LUT

  _writeCommand(0x82); //vcom_DC setting
  _writeData(VCOM_VALUE);   // 对于 CZ10 用 0x12，CF19 用 0x08

  _writeCommand(0x50);
  // ★ 这里是 CDI 的**第二次**写入 (_InitDisplay() 里已经写过一次), 会覆盖边框设置:
  //   原值 0x17 与 0x97 的 VBD[1:0] 同为 11 (白边), 只差高 6 位。
  //   所以边框只要改低 2 位即可, 高 6 位保持本函数原本的 0x17 不动, 避免动到
  //   DDX / VCOM 间隔 (注释里记过"改成 0x97 会使边框发花")。
  _writeData(_borderBlack ? 0x14 : 0x17);
  // 备查: WBmode:VBDF 17|D7 VBDW 97 VBDB 57   WBRmode:VBDF F7 VBDW 77 VBDB 37  VBDR B7

  _writeCommand(0x20);
  _writeDataPGM(lut_20_vcomDC_partial, sizeof(lut_20_vcomDC_partial));
  _writeCommand(0x21);
  _writeDataPGM(lut_21_ww_partial, sizeof(lut_21_ww_partial));
  _writeCommand(0x22);
  _writeDataPGM(lut_22_bw_partial, sizeof(lut_22_bw_partial));
  _writeCommand(0x23);
  _writeDataPGM(lut_23_wb_partial, sizeof(lut_23_wb_partial));
  _writeCommand(0x24);
  _writeDataPGM(lut_24_bb_partial, sizeof(lut_24_bb_partial));

  _PowerOn();
  _using_partial_mode = true;
}

void GxEPD2_290_T5D::_Update_Full()
{
  _writeCommand(0x12); //display refresh
  _waitWhileBusy("_Update_Full", full_refresh_time);
}

void GxEPD2_290_T5D::_Update_Part()
{
  _writeCommand(0x12); //display refresh
  _waitWhileBusy("_Update_Part", partial_refresh_time);
}

// ======================== 灰度模式扩展 ========================
// 4G 初始化: 对齐 GxEPD2_4G 库 (GDEW029T5 / UC8151) 的 _InitDisplay() + _Init_4G():
//   PSR = 0xbf + 0x0d (寄存器 LUT + VCOM to 0V fast), PLL = 0x3a (100Hz),
//   **不写** 0x82 VCOM_DC (沿用 _Init_Part 的 0x08; 原实现写 VCOM_VALUE=0x12,
//   电压偏高会把白底推灰)。
// ★ 另修两处:
//   1) 配置电源/升压/PLL 之前必须先 _PowerOff(), 否则这些设置被忽略 → 白底推不白;
//   2) LUT 帧数缩放的循环边界必须是 i+3<n: 用 i<n 时 n=44 会取到 i=43,
//      写 lut[43..46] 越界破坏栈 —— pct != 100 时必然
//      "Stack smashing protect failure" 崩溃。
void GxEPD2_290_T5D::_Init_4G()
{
  // 从黑白模式首次切入灰度: 只做**一次刷黑**, 不再反复清屏。
  //   黑态是最确定的复位点, 能彻底盖掉上一帧残留; 随后加长的 4G 帧数
  //   (_greyScale) 再把白底与灰阶从黑推到目标 —— 白底够不够白由帧数决定,
  //   所以一次清屏就够, 不需要"刷白/刷黑交替"那种多轮清理。
  if (!_greyActive)
  {
    clearScreenStrong(0x00);   // ★ 刷黑 (而非刷白)
    _greyActive = true;        // 注意: 必须放在 clearScreenStrong() 之后
  }

  if (_hibernating) _reset();

  _PowerOff();   // ★ 电源/升压/PLL 必须在断电状态下配置

  _writeCommand(0x01); // POWER SETTING
  _writeData(0x03);
  _writeData(0x00);
  _writeData(0x2b);
  _writeData(0x2b);
  _writeData(0x03);

  _writeCommand(0x06); // boost soft start
  _writeData(0x17);
  _writeData(0x17);
  _writeData(0x17);

  _writeCommand(0x00); // panel setting
  _writeData(0xbf);    // LUT from registers
  _writeData(0x0d);    // VCOM to 0V fast

  _writeCommand(0x30); // PLL setting
  _writeData(0x3a);    // 100Hz

  _writeCommand(0x61); // resolution setting
  _writeData(WIDTH);
  _writeData(HEIGHT >> 8);
  _writeData(HEIGHT & 0xFF);

  _writeCommand(0x50); // VCOM AND DATA INTERVAL SETTING (CDI: DDX=01)
  // ★ 与 _Init_Part 一致: VBD[1:0] 控制屏外边框颜色 (0x94=黑边 / 0x97=白边)。
  //   灰度整屏刷新会重写 CDI, 所以这里也必须跟着走, 否则暗色模式下边框会闪变。
  _writeData(_borderBlack ? 0x94 : 0x97);

  // 4G LUT: 基础波形从 PROGMEM 拷出, 帧数字节按 "浓度 × 倍率" 缩放
  //   ★★ _greyScale 是关键 (默认 4) ★★
  //   原版 4G 表的帧数偏小 → 驱动时长不足 → 白底只能推到浅灰("白推不白")。
  //   实测: ×2 有改善 / **×4 最好(白纯净、灰阶分明)** / ×6·×8 过驱出颗粒感。
  uint8_t lut[44];
  const uint16_t pct   = _greyDensity;
  const uint16_t scale = _greyScale;
  for (int t = 0; t < 5; t++) {
    const unsigned char *src = (t == 0) ? lut_20_vcom0_4G : (t == 1) ? lut_21_ww_4G
                             : (t == 2) ? lut_22_bw_4G : (t == 3) ? lut_23_wb_4G : lut_24_bb_4G;
    const int n = (t == 0) ? 44 : 42;
    for (int i = 0; i < n; i++) lut[i] = pgm_read_byte(&src[i]);
    for (int i = 1; i + 3 < n; i += 6) {   // ★ 边界 i+3<n (原 i<n 会越界崩栈)
      for (int k = 0; k < 4; k++) {
        uint32_t d = (uint32_t)lut[i + k] * pct / 100 * scale;
        lut[i + k] = (d > 255) ? 255 : (uint8_t)d;
      }
    }
    _writeCommand(0x20 + t);
    _writeData(lut, n);
  }

  _PowerOn();
  _using_partial_mode = true;
}

void GxEPD2_290_T5D::setGreyDensity(uint8_t pct)
{
  _greyDensity = pct;
}

// LUT 帧数倍率: 1 = 原版表; 4 = 本板实测最佳 (白最纯净、灰阶最分明)
void GxEPD2_290_T5D::setGreyScale(uint8_t k)
{
  _greyScale = (k == 0) ? 1 : k;
}

void GxEPD2_290_T5D::writeImage_4G(const uint8_t bitmap[], uint8_t bpp, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  uint16_t ppb = (bpp == 2 ? 4 : (bpp == 4 ? 2 : (bpp == 8 ? 1 : 0)));
  uint8_t mask = (bpp == 2 ? 0xC0 : (bpp == 4 ? 0xF0 : 0xFF));
  uint8_t grey1 = (bpp == 2 ? 0x80 : 0xA0);
  if (ppb == 0) return;
  if (_initial_write) writeScreenBuffer(); // initial full screen buffer clean
  delay(1);
  int16_t wbc = (w + 7) / 8;
  x -= x % 8;
  w = wbc * 8;
  int16_t wb = (w + ppb - 1) / ppb; // width bytes of bitmap
  int16_t x1 = x < 0 ? 0 : x;
  int16_t y1 = y < 0 ? 0 : y;
  int16_t w1 = x + w < int16_t(WIDTH) ? w : int16_t(WIDTH) - x;
  int16_t h1 = y + h < int16_t(HEIGHT) ? h : int16_t(HEIGHT) - y;
  int16_t dx = x1 - x;
  int16_t dy = y1 - y;
  w1 -= dx;
  h1 -= dy;
  if ((w1 <= 0) || (h1 <= 0)) return;
  _Init_4G();
  _writeCommand(0x91); // partial in
  _setPartialRamArea(x1, y1, w1, h1);
  _writeCommand(0x10); // previous plane
  for (int16_t i = 0; i < h1; i++)
  {
    for (int16_t j = 0; j < w1 / ppb; j += bpp)
    {
      uint8_t out_byte = 0;
      for (int16_t k = 0; k < bpp; k++)
      {
        uint8_t in_byte;
        uint32_t idx = mirror_y ? j + k + dx / ppb + uint32_t((h - 1 - (i + dy))) * wb : j + k + dx / ppb + uint32_t(i + dy) * wb;
        in_byte = pgm ? pgm_read_byte(&bitmap[idx]) : bitmap[idx];
        if (invert) in_byte = ~in_byte;
        for (int16_t n = 0; n < ppb; n++)
        {
          out_byte <<= 1;
          uint8_t nibble = in_byte & mask;
          if (nibble == mask) out_byte |= 0x01;        // white
          else if (nibble == 0x00) out_byte |= 0x00;   // black
          else if (nibble >= grey1) out_byte |= 0x01;  // gray1
          else out_byte |= 0x00;                       // gray2
          in_byte <<= bpp;
        }
      }
      _writeData(out_byte);
    }
  }
  _writeCommand(0x13); // current plane
  for (int16_t i = 0; i < h1; i++)
  {
    for (int16_t j = 0; j < w1 / ppb; j += bpp)
    {
      uint8_t out_byte = 0;
      for (int16_t k = 0; k < bpp; k++)
      {
        uint8_t in_byte;
        uint32_t idx = mirror_y ? j + k + dx / ppb + uint32_t((h - 1 - (i + dy))) * wb : j + k + dx / ppb + uint32_t(i + dy) * wb;
        in_byte = pgm ? pgm_read_byte(&bitmap[idx]) : bitmap[idx];
        if (invert) in_byte = ~in_byte;
        for (int16_t n = 0; n < ppb; n++)
        {
          out_byte <<= 1;
          uint8_t nibble = in_byte & mask;
          if (nibble == mask) out_byte |= 0x01;        // white
          else if (nibble == 0x00) out_byte |= 0x00;   // black
          else if (nibble >= grey1) out_byte |= 0x00;  // gray1
          else out_byte |= 0x01;                       // gray2
          in_byte <<= bpp;
        }
      }
      _writeData(out_byte);
    }
  }
  _writeCommand(0x92); // partial out
  delay(1);
}

void GxEPD2_290_T5D::writeGreyPlanes(const uint8_t* planePrev, const uint8_t* planeCur)
{
  uint32_t bytes = uint32_t(WIDTH) * uint32_t(HEIGHT) / 8;
  _Init_4G();
  _writeCommand(0x91); // partial in
  _setPartialRamArea(0, 0, WIDTH, HEIGHT);
  _writeCommand(0x10);
  _startTransfer();
  for (uint32_t i = 0; i < bytes; i++) _transfer(planePrev[i]);
  _endTransfer();
  _writeCommand(0x13);
  _startTransfer();
  for (uint32_t i = 0; i < bytes; i++) _transfer(planeCur[i]);
  _endTransfer();
  _writeCommand(0x92); // partial out
  delay(1);
}

void GxEPD2_290_T5D::setGreyLUT(uint8_t wwFrames, uint8_t bbFrames, uint8_t wbFrames, uint8_t bwFrames, uint8_t vcomFrames)
{
  uint8_t lut[42];
  memset(lut, 0, sizeof(lut));
  lut[0] = 0x55; // 全部 VDH (向黑)
  lut[5] = wwFrames > 0 ? 1 : 0;
  lut[1] = wwFrames;
  _writeCommand(0x24); _writeData(lut, 42); // (0,0) → 0x24
  lut[1] = bbFrames;
  lut[5] = bbFrames > 0 ? 1 : 0;
  _writeCommand(0x21); _writeData(lut, 42); // (1,1) → 0x21
  lut[1] = wbFrames;
  lut[5] = wbFrames > 0 ? 1 : 0;
  _writeCommand(0x22); _writeData(lut, 42); // (0,1) → 0x22
  lut[1] = bwFrames;
  lut[5] = bwFrames > 0 ? 1 : 0;
  _writeCommand(0x23); _writeData(lut, 42); // (1,0) → 0x23
  uint8_t vcom[44];
  memset(vcom, 0, sizeof(vcom));
  vcom[1] = vcomFrames;
  vcom[5] = vcomFrames > 0 ? 1 : 0;
  _writeCommand(0x20); _writeData(vcom, 44);
}

void GxEPD2_290_T5D::refreshGrey()
{
  _writeCommand(0x12);
  _waitWhileBusy("_Update_Grey", full_refresh_time);
}

// ======================== 退出灰度模式 ========================
// ★★ 每个灰度刷新 (writeImage_4G / writeGreyPlanes) 之后都要调一次 ★★
// ------------------------------------------------------------
// 根因 (2026-10-18 实测):
//   · _Init_4G() 把 PSR(0x00) 设成 0xbf = **用寄存器 LUT**, 并把 0x20..0x24
//     换成灰度波形; setGreyLUT() 更是把 4 个槽的帧数直接写成 0(只留 BB 槽),
//     最后把 EPD 层的 _using_partial_mode 置成 true。
//   · 而 writeImage() / writeImageForFullRefresh() / refresh() 的开头全是
//       if (!_using_partial_mode) _Init_Part();
//     → 标志已经是 true, 于是 _Init_Part() **不会执行**, PSR 仍是 0xbf,
//       0x20..0x24 仍是那张灰度 LUT。
//   · 结果: 之后的黑白局刷/全刷都在用灰度波形跑 —— 帧数为 0 的槽完全不驱动,
//     新内容画不上去、旧内容也擦不掉, 每刷一次叠一层残影, 屏幕越用越脏。
//     (4G 档因为 5 张表帧数都非 0, 症状轻得多, 但同样不是标准波形)
// 本方法只做"复位标志 + 断电", 不写寄存器也不动屏幕内容:
//   下一次普通刷新会重新 _Init_Part() 把 partial LUT 写回去;
//   writeImage_4G() / writeGreyPlanes() 是无条件调 _Init_4G() 的, 所以再进灰度
//   也不会被这次复位影响 (_greyActive 保持 true, 不会多刷一次黑屏)。
void GxEPD2_290_T5D::endGreyMode()
{
  _PowerOff();                  // 与原来各灰度路径末尾的 powerOff() 等价
  _using_partial_mode = false;  // ★ 关键: 让下次刷新重新初始化 LUT/PSR
}

// 屏外那一圈的边框颜色 (0x50 CDI 的 VBD[1:0])
//   on=false → 0x97 VBDW 白边 (原厂默认)
//   on=true  → 0x94 VBDB 黑边
// 立即下发一次, 之后 _Init_Full / _Init_Part / _Init_4G 都会沿用 _borderBlack。
void GxEPD2_290_T5D::setBorderBlack(bool on)
{
  _borderBlack = on;
  if (_hibernating) return;   // 深度睡眠中寄存器不可写; 唤醒后的 _Init_* 会带上新值
  _writeCommand(0x50);        // VCOM AND DATA INTERVAL SETTING
  _writeData(_borderBlack ? 0x94 : 0x97);
}

// OTP LUT 全屏强刷 (value: 0xFF = 白, 0x00 = 黑), 用于清残影。
//   刷黑比刷白更适合做"灰度前的复位点": 黑态确定、能盖掉上一帧任何残留,
//   之后白底与灰阶靠加长的 4G 帧数从黑推上去 —— 白够不够白直接由帧数决定。
void GxEPD2_290_T5D::clearScreenStrong(uint8_t value)
{
  _Init_Full();
  _writeScreenBuffer(0x10, value);
  _writeScreenBuffer(0x13, value);
  _Update_Full();
  _initial_write = true;
}