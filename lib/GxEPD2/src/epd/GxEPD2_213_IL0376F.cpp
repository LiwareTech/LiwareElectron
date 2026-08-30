#include "GxEPD2_213_IL0376F.h"
#include <Arduino.h>

const uint8_t GxEPD2_213_IL0376F::bw2grey[16] = {
  0x00,0x03,0x0C,0x0F,0x30,0x33,0x3C,0x3F,0xC0,0xC3,0xCC,0xCF,0xF0,0xF3,0xFC,0xFF
};

const uint8_t GxEPD2_213_IL0376F::lut_20_vcom0[15] = {0x0E,0x14,0x01,0x0A,0x06,0x04,0x0A,0x0A,0x0F,0x03,0x03,0x0C,0x06,0x0A,0x00};
const uint8_t GxEPD2_213_IL0376F::lut_21_w[15]      = {0x0E,0x14,0x01,0x0A,0x46,0x04,0x8A,0x4A,0x0F,0x83,0x43,0x0C,0x86,0x0A,0x04};
const uint8_t GxEPD2_213_IL0376F::lut_22_b[15]      = {0x0E,0x14,0x01,0x8A,0x06,0x04,0x8A,0x4A,0x0F,0x83,0x43,0x0C,0x06,0x4A,0x04};
const uint8_t GxEPD2_213_IL0376F::lut_23_g1[15]     = {0x8E,0x94,0x01,0x8A,0x06,0x04,0x8A,0x4A,0x0F,0x83,0x43,0x0C,0x06,0x0A,0x04};
const uint8_t GxEPD2_213_IL0376F::lut_24_g2[15]     = {0x8E,0x94,0x01,0x8A,0x86,0x04,0x8A,0x4A,0x0F,0x83,0x43,0x0C,0x86,0x0A,0x04};
const uint8_t GxEPD2_213_IL0376F::lut_25_vcom1[15]  = {0x03,0x1D,0x00,0x01,0x08,0x00,0x37,0x37,0x00,0x00,0x00,0x00,0x00,0x00,0x00};
const uint8_t GxEPD2_213_IL0376F::lut_26_red0[15]   = {0x83,0x5D,0x00,0x81,0x48,0x00,0x77,0x77,0x00,0x00,0x00,0x00,0x00,0x00,0x00};
const uint8_t GxEPD2_213_IL0376F::lut_27_red1[15]   = {0x03,0x1D,0x00,0x01,0x08,0x00,0x37,0x37,0x00,0x00,0x00,0x00,0x00,0x00,0x00};

GxEPD2_213_IL0376F::GxEPD2_213_IL0376F(int16_t cs, int16_t dc, int16_t rst, int16_t busy)
  : GxEPD2_EPD(cs, dc, rst, busy, LOW, 8000000, WIDTH, HEIGHT, panel, hasColor, hasPartialUpdate, hasFastPartialUpdate)
{
}

void GxEPD2_213_IL0376F::clearScreen(uint8_t value)
{
  writeScreenBuffer(value);
  refresh(true);
  writeScreenBuffer(value);
}

void GxEPD2_213_IL0376F::writeScreenBuffer(uint8_t value)
{
  _initial_write = false;
  if (!_using_partial_mode) _Init_Part();
  _writeCommand(0x10); // data start
  _startTransfer();
  // 每个字节扩展为两个字节发送
  for (uint32_t i = 0; i < uint32_t(WIDTH) * uint32_t(HEIGHT) / 8; i++)
  {
    uint8_t d = (value == 0x00) ? 0x00 : 0xFF;
    uint8_t hi = (d >> 4) & 0x0F;
    uint8_t lo = d & 0x0F;
    _transfer(bw2grey[hi]);
    _transfer(bw2grey[lo]);
  }
  _endTransfer();
  if (_initial_refresh)
  {
    // 不需要预设 previous，保持简单
  }
}

void GxEPD2_213_IL0376F::writeImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (_initial_write) writeScreenBuffer();
  delay(1);
  int16_t wb = (w + 7) / 8;
  x -= x % 8;
  w = wb * 8;
  int16_t x1 = x < 0 ? 0 : x;
  int16_t y1 = y < 0 ? 0 : y;
  int16_t w1 = x + w < WIDTH ? w : WIDTH - x;
  int16_t h1 = y + h < HEIGHT ? h : HEIGHT - y;
  int16_t dx = x1 - x;
  int16_t dy = y1 - y;
  w1 -= dx;
  h1 -= dy;
  if ((w1 <= 0) || (h1 <= 0)) return;

  if (!_using_partial_mode) _Init_Part();
  // 因不支持真局刷，直接全屏写（但仅更新目标区域的数据）
  _writeCommand(0x10);
  _startTransfer();
  for (int16_t i = 0; i < HEIGHT; i++)
  {
    for (int16_t j = 0; j < WIDTH / 8; j++)
    {
      uint8_t data = 0xFF; // 默认白色
      if ((j*8 >= x1) && (j*8 < x1 + w1) && (i >= y1) && (i < y1 + h1))
      {
        int16_t idx = mirror_y ? (j - dx/8) + ((h - 1 - (i - dy))) * wb : (j - dx/8) + (i - dy) * wb;
        if (pgm) data = pgm_read_byte(&bitmap[idx]);
        else data = bitmap[idx];
        if (invert) data = ~data;
      }
      uint8_t hi = (data >> 4) & 0x0F;
      uint8_t lo = data & 0x0F;
      _transfer(bw2grey[hi]);
      _transfer(bw2grey[lo]);
    }
  }
  _endTransfer();
  delay(1);
}

// 其他 writeImagePart / writeNative 等简化为调用 writeImage，实际按需实现
void GxEPD2_213_IL0376F::writeImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                        int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeImage(bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::writeImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (black) writeImage(black, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::writeImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                        int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (black) writeImagePart(black, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::writeNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  if (data1) writeImage(data1, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::drawImage(const uint8_t bitmap[], int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeImage(bitmap, x, y, w, h, invert, mirror_y, pgm);
  refresh(x, y, w, h);
  writeImage(bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::drawImagePart(const uint8_t bitmap[], int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                       int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeImagePart(bitmap, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
  refresh(x, y, w, h);
  writeImagePart(bitmap, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::drawImage(const uint8_t* black, const uint8_t* color, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeImage(black, color, x, y, w, h, invert, mirror_y, pgm);
  refresh(x, y, w, h);
  writeImage(black, color, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::drawImagePart(const uint8_t* black, const uint8_t* color, int16_t x_part, int16_t y_part, int16_t w_bitmap, int16_t h_bitmap,
                                       int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeImagePart(black, color, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
  refresh(x, y, w, h);
  writeImagePart(black, color, x_part, y_part, w_bitmap, h_bitmap, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::drawNative(const uint8_t* data1, const uint8_t* data2, int16_t x, int16_t y, int16_t w, int16_t h, bool invert, bool mirror_y, bool pgm)
{
  writeNative(data1, data2, x, y, w, h, invert, mirror_y, pgm);
  refresh(x, y, w, h);
  writeNative(data1, data2, x, y, w, h, invert, mirror_y, pgm);
}

void GxEPD2_213_IL0376F::refresh(bool partial_update_mode)
{
  if (partial_update_mode) refresh(0, 0, WIDTH, HEIGHT);
  else
  {
    if (_using_partial_mode) _Init_Full();
    _Update_Full();
    _initial_refresh = false;
  }
}

void GxEPD2_213_IL0376F::refresh(int16_t x, int16_t y, int16_t w, int16_t h)
{
  if (_initial_refresh) return refresh(false);
  // 暂不支持真局刷，统一全刷
  if (!_using_partial_mode) _Init_Full();
  _Update_Full();
}

void GxEPD2_213_IL0376F::powerOff()
{
  _PowerOff();
}

void GxEPD2_213_IL0376F::hibernate()
{
  _PowerOff();
  if (_rst >= 0)
  {
    _writeCommand(0x07); // 深度睡眠命令
    _writeData(0xA5);
    _hibernating = true;
  }
}

// ---------- 私有方法 ----------
void GxEPD2_213_IL0376F::_setPartialRamArea(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
  // 暂未实现真局刷，留空
}

void GxEPD2_213_IL0376F::_PowerOn()
{
  if (!_power_is_on)
  {
    _writeCommand(0x04);
    _waitWhileBusy("_PowerOn", power_on_time);
  }
  _power_is_on = true;
}

void GxEPD2_213_IL0376F::_PowerOff()
{
  _writeCommand(0x02);
  _waitWhileBusy("_PowerOff", power_off_time);
  _power_is_on = false;
  _using_partial_mode = false;
}

void GxEPD2_213_IL0376F::_InitDisplay()
{
  if (_hibernating) _reset();
  _writeCommand(0x01);
  _writeData(0x07);
  _writeData(0x00);
  _writeData(0x08);
  _writeData(0x00);
  _writeCommand(0x06);
  _writeData(0x07);
  _writeData(0x07);
  _writeData(0x07);
  _writeCommand(0x00);
  _writeData(0xcf);
  _writeCommand(0x50);
  _writeData(0x37);
  _writeCommand(0x30);
  _writeData(0x39);
  _writeCommand(0x61);
  _writeData(WIDTH);
  _writeData(0x00);
  _writeData(HEIGHT);
  _writeCommand(0x82);
  _writeData(0x0E);
}

void GxEPD2_213_IL0376F::_Init_Full()
{
  _InitDisplay();
  _PowerOn();
  _writeCommand(0x20);
  _writeDataPGM(lut_20_vcom0, sizeof(lut_20_vcom0), 0);
  _writeCommand(0x21);
  _writeDataPGM(lut_21_w, sizeof(lut_21_w), 0);
  _writeCommand(0x22);
  _writeDataPGM(lut_22_b, sizeof(lut_22_b), 0);
  _writeCommand(0x23);
  _writeDataPGM(lut_23_g1, sizeof(lut_23_g1), 0);
  _writeCommand(0x24);
  _writeDataPGM(lut_24_g2, sizeof(lut_24_g2), 0);
  _writeCommand(0x25);
  _writeDataPGM(lut_25_vcom1, sizeof(lut_25_vcom1), 0);
  _writeCommand(0x26);
  _writeDataPGM(lut_26_red0, sizeof(lut_26_red0), 0);
  _writeCommand(0x27);
  _writeDataPGM(lut_27_red1, sizeof(lut_27_red1), 0);
  _using_partial_mode = false;
}

void GxEPD2_213_IL0376F::_Init_Part()
{
  _Init_Full(); // 简化：局部模式也使用完整 LUT
  _using_partial_mode = false; // 实际不支持真局刷
}

void GxEPD2_213_IL0376F::_Update_Full()
{
  _writeCommand(0x12);
  _waitWhileBusy("_Update_Full", full_refresh_time);
}

void GxEPD2_213_IL0376F::_Update_Part()
{
  _Update_Full();
}