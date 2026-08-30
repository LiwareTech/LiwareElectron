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

#include "GxEPD2_290_T5D.h"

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
#if EPD_T5D_PANEL_VARIANT == 1
  // 新屏: 深睡前先把 CDI 切到 WBR mode (GD demo)
  _writeCommand(0x50);
  _writeData(0xf7);
#endif
  _PowerOff();
  if (_rst >= 0)
  {
    _writeCommand(0x07); // deep sleep
    _writeData(0xA5);    // check code
    _hibernating = true;
  }
#if EPD_T5D_PANEL_VARIANT == 1
  delay(100);   // 新屏: demo 注明深睡后至少 100ms
#endif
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
#if EPD_T5D_PANEL_VARIANT == 1
  // 新屏: GD demo 3 次复位脉冲 (RST 低10ms 高10ms ×3)
  _reset();
  for (int i = 0; i < 2; i++) {
    digitalWrite(_rst, LOW);
    delay(10);
    digitalWrite(_rst, HIGH);
    delay(10);
  }
  _waitWhileBusy("_InitDisplay", 100);
#else
  if (_hibernating) _reset();
#endif
  _writeCommand(0x00); // panel setting
  _writeData(0x1f);    // LUT from OTP, 128x296
#if EPD_T5D_PANEL_VARIANT == 1
  _writeData(0x0d);    // 新屏: PSR 第二参数 (GD demo)
#endif
  _writeCommand(0x61); //resolution setting
  _writeData (WIDTH);
  _writeData (HEIGHT >> 8);
  _writeData (HEIGHT & 0xFF);
  _writeCommand(0x50); // VCOM AND DATA INTERVAL SETTING
  _writeData(0x97);    // WBmode:VBDF 17|D7 VBDW 97 VBDB 57   WBRmode:VBDF F7 VBDW 77 VBDB 37  VBDR B7
}

//partial screen update LUT
// 局部刷新相位时长: 老屏=0x38(调试值32) / 新屏=0x19(GD demo 原值25)
#if EPD_T5D_PANEL_VARIANT == 1
#define Tx19 0x19
#else
#define Tx19 0x38   // original value is 0x19 (25), 老屏调试值 0x38 (32)
#endif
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

void GxEPD2_290_T5D::_Init_Full()
{
  _InitDisplay();
  _PowerOn();
  _using_partial_mode = false;
}

void GxEPD2_290_T5D::_Init_Part()
{
  _InitDisplay();
  _writeCommand(0x00); //panel setting
#if EPD_T5D_PANEL_VARIANT == 1
  _writeData(0xbf);
  _writeData(0x0d);    // 新屏: PSR 双参数
  // 新屏: GD demo 局部刷新完整时序 (power setting / boost / PLL / vcom_DC)
  _writeCommand(0x01); // power setting
  _writeData(0x03); _writeData(0x00); _writeData(0x2b); _writeData(0x2b); _writeData(0x03);
  _writeCommand(0x06); // boost soft start
  _writeData(0x17); _writeData(0x17); _writeData(0x17);
  _writeCommand(0x30); // PLL
  _writeData(0x3c);
  _writeCommand(0x82); // vcom_DC setting
  _writeData(0x12);
#else
  _writeData(hasFastPartialUpdate ? 0xbf : 0x1f); // for test with OTP LUT
  _writeCommand(0x82); //vcom_DC setting
  _writeData (0x08);
#endif
  _writeCommand(0x50);
  _writeData(0x17);    //WBmode:VBDF 17|D7 VBDW 97 VBDB 57   WBRmode:VBDF F7 VBDW 77 VBDB 37  VBDR B7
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

// ==================== 灰度模式扩展 ====================
// UC8151D 与 IL0373 命令集兼容: 灰度 = 双数据平面(0x10旧/0x13新) + 自定义LUT
// 4G: 一次刷新出4级灰度 (2bpp → prev/cur 平面 → WW/WB/BW/BB 波形)
// 8G: 时间灰度, 3轮刷新 (参照 antirez/uc8151_micropython)
// 4G LUT 波形参考 GxEPD2_4G (GDEW029T5/IL0373)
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

// 灰度模式初始化: PSR=LUT_REG + 4G LUT(帧数按浓度缩放) + 上电
// 浓度 = 驱动时间缩放: 25%→最深色只驱动1/4时间(整屏偏白), 125%→驱动更长(偏黑)
void GxEPD2_290_T5D::_Init_4G()
{
  _InitDisplay();
  _writeCommand(0x00); // panel setting
  _writeData(0xbf);    // LUT from registers
#if EPD_T5D_PANEL_VARIANT == 1
  _writeData(0x0d);    // 新屏: PSR 第二参数
#endif
  // 4G LUT: 基础波形从 PROGMEM 拷出, 帧数字节(每行6字节的[1..4])按浓度缩放
  uint8_t lut[44];
  uint8_t pct = _greyDensity;
  for (int t = 0; t < 5; t++) {
    const unsigned char *src = (t == 0) ? lut_20_vcom0_4G : (t == 1) ? lut_21_ww_4G
                             : (t == 2) ? lut_22_bw_4G : (t == 3) ? lut_23_wb_4G : lut_24_bb_4G;
    int n = (t == 0) ? 44 : 42;
    for (int i = 0; i < n; i++) lut[i] = pgm_read_byte(&src[i]);
    for (int i = 1; i < n; i += 6) {          // 每行帧数字节 d0..d3
      for (int k = 0; k < 4; k++) {
        uint16_t d = (uint16_t)lut[i + k] * pct / 100;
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

// 2bpp灰度 → 双平面 (0x10=旧/previous, 0x13=新/current), 面板坐标
// 灰度值: 每像素 bpp 位 (字节高位对齐): 00=黑 ... 11=白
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

// 8G: 发送全屏双平面 (面板坐标, 每字节8像素, 位1=黑)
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

// 8G/16G: 动态时长 LUT (行0: 全部向黑, 时长=frames; 帧数0=结束刷新不执行)
// WW/BB/WB/BW 各对应一种 (prev,cur) 组合, VCOM 表同步时长
//
// ★ 关键: LUT 命令分配必须匹配本驱动的 CDI 设置!
//   _InitDisplay() 写 CDI(0x50)=0x97 → DDX[1:0]=01。UC8151D 数据手册
//   (R50H 命令, KW 模式, DDX=01 默认组) 给出的 (OLD,NEW) 位对 → LUT 映射:
//       (0,0) → LUTBB(0x24)   (1,0) → LUTWB(0x23)
//       (0,1) → LUTBW(0x22)   (1,1) → LUTWW(0x21)
//   即与"标准"命名 (0,0)→LUTWW(0x21) 相反!
//   此前按标准映射写帧数, 导致: 本轮"不该动"的 (1,0) 像素实际拿到 wb 帧
//   (向黑), 每轮绝大多数像素(含纯白)都被往黑推 → 越刷越黑最后全黑;
//   而级别 g+3 的像素落到 0 帧 → 从不驱动。4G 正常是因为其 LUT 表名
//   (ww/bb) 恰好与 DDX=01 映射吻合。
//   按 DDX=01 映射分配命令地址:
//       (0,0)WW槽 ← 0x24 ← wwFrames;  (1,1)BB槽 ← 0x21 ← bbFrames;
//       (0,1)WB槽 ← 0x22 ← wbFrames;  (1,0)else ← 0x23 ← bwFrames(0=不动)
void GxEPD2_290_T5D::setGreyLUT(uint8_t wwFrames, uint8_t bbFrames, uint8_t wbFrames, uint8_t bwFrames, uint8_t vcomFrames)
{
  uint8_t lut[42];
  memset(lut, 0, sizeof(lut));
  lut[0] = 0x55; // 01|01|01|01 全部 VDH (向黑)
  lut[5] = wwFrames > 0 ? 1 : 0;
  lut[1] = wwFrames;
  _writeCommand(0x24); _writeData(lut, 42); // (0,0) → 0x24
  lut[1] = bbFrames;
  lut[5] = bbFrames > 0 ? 1 : 0;
  _writeCommand(0x21); _writeData(lut, 42); // (1,1) → 0x21
  lut[1] = wbFrames;
  lut[5] = wbFrames > 0 ? 1 : 0;
  _writeCommand(0x22); _writeData(lut, 42); // (0,1) → 0x22
  lut[1] = bwFrames;   // 0
  lut[5] = bwFrames > 0 ? 1 : 0;   // 0
  _writeCommand(0x23); _writeData(lut, 42); // (1,0) → 0x23: 帧数0 → 不执行
  uint8_t vcom[44];
  memset(vcom, 0, sizeof(vcom));
  vcom[1] = vcomFrames;
  vcom[5] = vcomFrames > 0 ? 1 : 0;
  _writeCommand(0x20); _writeData(vcom, 44); // VCOM
}

// 灰度刷新 (全刷, 保证灰度效果)
void GxEPD2_290_T5D::refreshGrey()
{
  _writeCommand(0x12); //display refresh
  _waitWhileBusy("_Update_Grey", full_refresh_time);
}

// OTP LUT 全刷白: 彻底清除残影 (灰度/图片切换前调用, 约3.5s)
void GxEPD2_290_T5D::clearScreenStrong()
{
  _Init_Full();   // PSR=0x1F, OTP LUT, PowerOn
  _writeScreenBuffer(0x10, 0xFF);   // previous 全白
  _writeScreenBuffer(0x13, 0xFF);   // current 全白
  _Update_Full();                   // OTP 全刷 → 纯白屏
  _initial_write = true;
}
