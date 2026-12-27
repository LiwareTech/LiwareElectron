// ============================================================
// LiwareElectron Gen1 Standard — 电子单词卡 UI 层 (WordCardUI)
// ------------------------------------------------------------
// 基于本机**原生框架**重写 (不照搬 Lite 的绘制代码):
//   · 显示: GxEPD2_BW (display) + U8g2_for_Adafruit_GFX (u8g2Fonts)
//   · 排版: styleText() 锁字体, 避免与 TidelUI 的智能兜底打架
//   · 刷新: 全刷 setFullWindow() / 局刷 setPartialWindow()
//
// 词卡专用绘制必须**逐字符控字体**(行1 首词 16px + 其余 12px;
// 音标行 IPA 12px + 中文/ASCII wqy12), 所以这里直接用 u8g2Fonts,
// 不走 TidelUI 的整句智能排版。
// ============================================================
#ifndef WORDCARDUI_H
#define WORDCARDUI_H

#include "WordCard.h"

namespace wc {

// ---------------- 词卡界面状态 ----------------
enum WcScreen : uint8_t {
  WC_SCR_LIBRARY = 0,   // 词库列表
  WC_SCR_READING,       // 阅读页
  WC_SCR_JUMP,          // 跳转至
  WC_SCR_SETTINGS,      // 设置
  WC_SCR_REVIEW         // 核对
};
static WcScreen g_scr = WC_SCR_LIBRARY;

// 阅读页行基线 (照 Lite)
static const int16_t ROW_Y[6] = { 30, 48, 62, 76, 90, 104 };

// 设置页
static int  g_setSel    = 0;
static int  g_subKind   = 0;     // 0 主列表 / 1 排序 / 2 开始学习 / 3 背诵
static int  g_subSel    = 0;
static bool g_setFromRead = false;   // 从阅读页进的设置 (标题与条目不同)

// 跳转页 (2026-10-13 改为一屏平铺 26 个字母, 不再有"三分区间"那套状态)
static bool     g_jumpActive = false;
static uint32_t g_jumpFromPos = 0;

// 核对页
static int g_reviewPage = 0;

// 底部/提示
static char g_hint[40] = { 0 };

// ============================================================
// 字符工具
// ============================================================
static inline int u8len(uint8_t c) {
  if (c < 0x80) return 1;
  if ((c & 0xE0) == 0xC0) return 2;
  if ((c & 0xF0) == 0xE0) return 3;
  if ((c & 0xF8) == 0xF0) return 4;
  return 1;
}
// 取一个 UTF-8 码点, 返回消耗字节数 (0 = 结束)
static int u8cp(const char* s, uint32_t& cp) {
  const uint8_t c = (uint8_t)s[0];
  if (c == 0) { cp = 0; return 0; }
  const int n = u8len(c);
  if (n == 1) { cp = c; return 1; }
  cp = c & (0xFF >> (n + 1));
  for (int i = 1; i < n; i++) {
    const uint8_t cc = (uint8_t)s[i];
    if ((cc & 0xC0) != 0x80) { cp = c; return 1; }   // 非法序列: 当单字节处理
    cp = (cp << 6) | (cc & 0x3F);
  }
  return n;
}

// ============================================================
// 单词卡通用的文字样式入口
//   ★ 必须同时设好**前景色/背景色/字体模式**:
//     TidelUI.useFontHeight() 只锁字高, 不管颜色; 而 smartPrint 里会 setFont,
//     若颜色没设, 就会沿用上一次设置的值 → 出现"文字反色"。
//   ★ 用 useFont(FONT_CN, 12) 而不是 styleText(): 后者锁定的首选字体是
//     Font_Chinese12 本身 (无 IPA/符号), 这里要的是"12px 字高链",
//     缺失字符 (★ 等) 由同高度字体兜底。
// ============================================================
static void wcStyle(uint16_t fg, uint16_t bg) {
  TidelUI.useFont(FONT_CN, 12);          // 12px 字高链 (中文/日/韩/符号自动兜底)
  u8g2Fonts.setForegroundColor(fg);
  u8g2Fonts.setBackgroundColor(bg);
  u8g2Fonts.setFontMode(0);
}
static inline void wcStyleInk()  { wcStyle(C_INK(),  C_PAPER()); }
static inline void wcStylePaper(){ wcStyle(C_PAPER(), C_INK()); }

// 按像素宽度截断 (超宽加 "...")
//   ★ 用 TidelUI.getStrWidth 测量: 与 TidelUI.smartPrint 的排版完全一致
//     (smartPrint 会逐字符按字高挑字体, 中文/日文/韩文/符号都能兜底;
//      直接用 u8g2Fonts.getUTF8Width 会因为"选定字体缺字"而算错宽度)
static void fitText(const char* src, char* dst, size_t dstSize, int16_t maxW) {
  if (!src || !dst || dstSize == 0) return;
  dst[0] = 0;
  if (maxW <= 0) return;

  // ★ 只锁字高**不改颜色**: fitText 常被"焦点反色行"调用,
  //   若在这里设成墨色/纸底, 会把调用方刚设好的反色覆盖掉。
  TidelUI.useFont(FONT_CN, 12);
  if (TidelUI.getStrWidth(src) <= maxW) {
    snprintf(dst, dstSize, "%s", src);
    return;
  }
  const int16_t ellW = TidelUI.getStrWidth("...");
  const int16_t lim  = (maxW > ellW + 4) ? (int16_t)(maxW - ellW) : maxW;

  size_t o = 0;
  int16_t w = 0;
  const char* p = src;
  while (*p) {
    uint32_t cp = 0;
    const int n = u8cp(p, cp);
    if (n == 0) break;
    char ch[5] = { 0 };
    memcpy(ch, p, n);
    const int16_t cw = (int16_t)TidelUI.getCharWidth(ch);
    if (w + cw > lim) break;
    if (o + (size_t)n + 4 >= dstSize) break;
    memcpy(dst + o, p, n);
    o += (size_t)n;
    w += cw;
    p += n;
  }
  if (maxW > ellW) { dst[o] = 0; strncat(dst, "...", dstSize - o - 1); }
  else dst[o] = 0;
}

// 居中打印 (智能排版, 字高 12)。颜色请先用 wcStyle*() 设好。
static void centerAt(const char* s, int16_t y, int16_t cx) {
  TidelUI.useFont(FONT_CN, 12);
  const int16_t w = (int16_t)TidelUI.getStrWidth(s);
  u8g2Fonts.setCursor(cx - w / 2, y);
  TidelUI.smartPrint(s);
}

// 在当前位置用智能排版打印 (字高 12)
static void wcPrint(const char* s) {
  TidelUI.useFont(FONT_CN, 12);
  TidelUI.smartPrint(s);
}

// 量宽度 (与 wcPrint 同一套排版)
static int16_t wcWidth(const char* s) {
  TidelUI.useFont(FONT_CN, 12);
  return (int16_t)TidelUI.getStrWidth(s);
}

// ============================================================
// 顶栏 (与音乐页一致: 左 WiFi/BT 图标 + 时间, 右电池)
// ============================================================
static void wcTopBar(const char* title) {
  const int16_t w = drawRadioIcons(6, 1);
  wcStyleInk();
  u8g2Fonts.setCursor(6 + w + 4, 14);
  u8g2Fonts.print(g_timeStr);          // 纯数字, 用 6x12 数字字体

  if (title && title[0]) centerAt(title, 14, 148);   // 标题走智能排版

  drawBatteryIcon(280, 5, C_INK(), C_PAPER());
  drawBatteryText(276, 14, C_INK(), C_PAPER());
}

// ============================================================
// 1. 词库列表
// ============================================================
#define WC_LIST_ROWS    6
#define WC_ROW_H        16
#define WC_LIST_TOP     18

static void drawBookRow(int row, int idx) {
  const int16_t y  = WC_LIST_TOP + row * WC_ROW_H;
  const bool    sel = (idx == g_bookSel);
  const BookEntry& b = g_books[idx];

  display.fillRect(0, y, 296, WC_ROW_H, sel ? C_INK() : C_PAPER());
  const uint16_t fg = sel ? C_PAPER() : C_INK();
  const uint16_t bg = sel ? C_INK()   : C_PAPER();

  // 右侧状态文本
  char right[32];
  if (b.totalWords == 0)                          snprintf(right, sizeof(right), "文件损坏");
  else if (b.started && b.mastered >= b.totalWords) snprintf(right, sizeof(right), "已过关  共%u词", (unsigned)b.totalWords);
  else                                            snprintf(right, sizeof(right), "%u / %u", (unsigned)b.mastered, (unsigned)b.totalWords);

  wcStyle(fg, bg);
  const int16_t rw = (int16_t)TidelUI.getStrWidth(right);
  const int16_t rx = 296 - 6 - rw;
  u8g2Fonts.setCursor(rx, y + 12);
  TidelUI.smartPrint(right);

  // 左侧词库名 (去扩展名)
  char nm[WC_NAME_MAX];
  snprintf(nm, sizeof(nm), "%s", b.filename);
  char* dot = strrchr(nm, '.');
  if (dot) *dot = 0;

  char shown[WC_NAME_MAX];
  wcStyle(fg, bg);
  fitText(nm, shown, sizeof(shown), rx - 6 - 6);
  u8g2Fonts.setCursor(6, y + 12);
  TidelUI.smartPrint(shown);
}

// ★★ 2026-10-13: 词库列表也改成**整页对齐** (与选歌页/蓝牙页统一) ★★
//   旧行为: 光标到第 6 行再按 DN → 列表只向上滚一行; 而跨页时必须整屏全刷,
//   花一次全刷只前进一项太亏。现在: 光标移出可视区就把光标所在的那一整页显示出来。
static void wcBookScrollFix() {
  if (g_bookCount <= 0) { g_bookScroll = 0; return; }
  int top = (g_bookSel / WC_LIST_ROWS) * WC_LIST_ROWS;
  // 末页不足一整屏 → 顶部对齐到末尾 (列表始终填满, 不留空行)
  const int maxTop = (g_bookCount > WC_LIST_ROWS) ? (g_bookCount - WC_LIST_ROWS) : 0;
  if (top > maxTop) top = maxTop;
  if (top < 0) top = 0;
  g_bookScroll = top;
}

// 词库列表的底部提示条。
// ★★ 文案必须与 wordKeyLong() 里"长按 MID 实际会做什么"严格一致 ★★
//   · 完全没有词库文件 → 长按 MID = 退出回主界面
//   · 有词库但一个都还没打开过 → 长按 MID 同样是退出 (进不了设置, 见那边的注释);
//     想进设置就先按 MID 打开一个词库, 之后长按 MID 就是"进设置"
//   · 已打开过词库 → 长按 MID = 进设置
static void wcDrawLibHint() {
  wcStyleInk();
  if (g_bookCount == 0)  centerAt("MID重新扫描   长按MID退出", 124, 148);
  else if (!g_open)      centerAt("UP/DN选择 MID打开  长按MID退出", 124, 148);
  else                   centerAt("UP/DN选择 MID打开  长按MID设置", 124, 148);
}

static void drawWordLibrary(bool full) {
  if (full) {
    display.setFullWindow();
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      wcTopBar("我的词库");

      if (g_bookCount == 0) {
        wcStyleInk();
        centerAt("未找到词库文件", 56, 148);
        centerAt("请把 .liwarewords 放入 /Words", 78, 148);
      } else {
        wcBookScrollFix();                 // ★ 整页对齐 (见上)

        for (int i = 0; i < WC_LIST_ROWS; i++) {
          const int idx = g_bookScroll + i;
          if (idx >= g_bookCount) break;
          drawBookRow(i, idx);
        }
        // ★ 右侧 1px 分页滚动条 (必须在行之后画: 词库行是 296 全宽)
        drawPageScrollbar((int16_t)WC_LIST_TOP, (int16_t)(WC_LIST_ROWS * WC_ROW_H),
                          g_bookScroll, g_bookCount, WC_LIST_ROWS);
      }
      wcDrawLibHint();                   // ★ 空词库时显示"长按MID退出"
    } while (display.nextPage());
  } else {
    // 只刷列表区 + 底部提示
    display.setPartialWindow(0, WC_LIST_TOP, 296, 128 - WC_LIST_TOP);
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      // ★ 空词库时也必须把"未找到词库文件"那两行重画回来:
      //   这个局刷窗口覆盖了它们 (y=56/78 落在 WC_LIST_TOP 之后), fillScreen 会
      //   先擦掉, 而下面的行循环在 g_bookCount==0 时一行都不画 → 屏幕上只剩底部提示。
      if (g_bookCount == 0) {
        wcStyleInk();
        centerAt("未找到词库文件", 56, 148);
        centerAt("请把 .liwarewords 放入 /Words", 78, 148);
      } else {
        for (int i = 0; i < WC_LIST_ROWS; i++) {
          const int idx = g_bookScroll + i;
          if (idx >= g_bookCount) break;
          drawBookRow(i, idx);
        }
        // ★ 右侧 1px 分页滚动条 (局刷窗口覆盖了它, 必须重画)
        drawPageScrollbar((int16_t)WC_LIST_TOP, (int16_t)(WC_LIST_ROWS * WC_ROW_H),
                          g_bookScroll, g_bookCount, WC_LIST_ROWS);
      }
      wcDrawLibHint();
    } while (display.nextPage());
    display.setFullWindow();
  }
}

// ============================================================
// 2. 阅读页
// ============================================================
// ★ 走 IPA_12 字库的字符集 —— 必须与 tools/sync/make_ipa_font.py 的 CHARS 一致
//   2026-10-21 修复: 原来只判 U+0250-02FF, 于是 /ŋ/(U+014B) 缺字、
//   /æ/(U+00E6) 回退到 wqy12 后字宽不同, 与后面的音标**重叠**。
static inline bool wcIsIpaChar(uint32_t cp) {
  if (cp >= 0x250 && cp <= 0x2FF) return true;   // IPA 扩展 + 修饰字母
  switch (cp) {
    case 0x00C6: case 0x00E6:   // Æ æ
    case 0x00D0: case 0x00F0:   // Ð ð
    case 0x00D8: case 0x00F8:   // Ø ø
    case 0x00DE: case 0x00FE:   // Þ þ
    case 0x00DF: case 0x00FF:   // ß ÿ
    case 0x0141: case 0x0142:   // Ł ł
    case 0x014B:                // ŋ  ★ 用户反馈缺失的字符
    case 0x0152: case 0x0153:   // Œ œ
      return true;
    default:
      return false;
  }
}

// 音标行: IPA 字符用 IPA_12, 其余用 wqy12 (逐字符切换)
//   ★ 必须自己设颜色: setFont 不会动前景/背景色, 不设就会沿用上一次的值。
static void drawPhoneticLine(const char* s, int16_t x, int16_t y, uint16_t fg, uint16_t bg) {
  u8g2Fonts.setForegroundColor(fg);
  u8g2Fonts.setBackgroundColor(bg);
  u8g2Fonts.setFontMode(0);

  int16_t cx = x;
  const char* p = s;
  while (*p) {
    uint32_t cp = 0;
    const int n = u8cp(p, cp);
    if (n == 0) break;
    char ch[5] = { 0 };
    memcpy(ch, p, n);

    const bool ipa = wcIsIpaChar(cp);
    if (ipa) {
      u8g2Fonts.setFont(u8g2_font_IPA_12);
    } else {
      // 中文/ASCII 走 12px 智能链 (逐字符挑字体, 中文不会丢)
      TidelUI.useFont(FONT_CN, 12);
    }
    u8g2Fonts.setCursor(cx, y);
    if (ipa) u8g2Fonts.print(ch);
    else     TidelUI.smartPrint(ch);
    // ★ 逐字排版要的是**步进**(笔前进多少), 不是墨迹右边界:
    //   getStrWidth(ch) 对 CJK 比步进小 1px, 拿它当步进会让音标行越来越紧。
    cx += ipa ? u8g2Fonts.getUTF8Width(ch)
              : (int16_t)TidelUI.getCharAdvance(ch);
    p += n;
    if (cx > 296 - 2) break;
  }
}

// 遮盖一整行 (背诵模式的行 1)
static void drawLineMasked(int16_t x, int16_t y, int16_t w) {
  display.fillRect(x, y - 12, w, 15, C_INK());
}

// 其他形式行: 只遮盖连续英文字母段 (中文标签/数字保留)
//   ★ 背诵的本意就是"把要背的英文遮掉、用黑块占位", 所以遮盖段**不画字**。
static void drawVariantMasked(const char* s, int16_t x, int16_t y, int16_t maxW) {
  int16_t cx = x;
  const char* p = s;
  wcStyleInk();
  while (*p) {
    uint32_t cp = 0;
    const int n = u8cp(p, cp);
    if (n == 0) break;
    const bool alpha = (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
    if (alpha) {
      // 连续字母段: 量出宽度 → 整段涂黑 (不画字)
      const char* q = p;
      int16_t w = 0;
      char seg[128] = { 0 };
      int sl = 0;
      while (*q && sl < (int)sizeof(seg) - 5) {
        uint32_t c2 = 0;
        const int m = u8cp(q, c2);
        const bool a2 = (c2 >= 'A' && c2 <= 'Z') || (c2 >= 'a' && c2 <= 'z');
        if (!a2) break;
        for (int k = 0; k < m; k++) seg[sl++] = q[k];
        q += m;
      }
      seg[sl] = 0;
      // ★ 黑块要盖住这段字母**画出来占的整段** → 用笔总进, 而不是墨迹右边界
      //   (这样遮盖行与正常行的后续文字位置完全对齐)
      w = (int16_t)TidelUI.getStrAdvance(seg);
      if (cx + w > x + maxW) w = x + maxW - cx;
      if (w > 0) display.fillRect(cx, y - 11, w, 14, C_INK());
      cx += w;
      p = q;
      if (cx >= x + maxW) break;
    } else {
      char ch[5] = { 0 };
      memcpy(ch, p, n);
      u8g2Fonts.setForegroundColor(C_INK());
      u8g2Fonts.setBackgroundColor(C_PAPER());
      u8g2Fonts.setFontMode(0);
      TidelUI.useFont(FONT_CN, 12);
      u8g2Fonts.setCursor(cx, y);
      TidelUI.smartPrint(ch);
      cx += (int16_t)TidelUI.getCharAdvance(ch);   // ★ 步进, 不是墨宽 (理由见音标行)
      p += n;
      if (cx >= x + maxW) break;
    }
  }
  wcStyleInk();     // 还原, 免得把颜色状态留给后面
}

static void drawWordReading(const char* title) {
  const int16_t x = 4;
  const bool hide = g_dictate && !g_revealed;

  // ---- 行1: 首词 16px + 其余 12px ----
  if (g_lineLen[0] > 0) {
    // 切出"第一个单词" (到首个空格或 '/' 之前)
    char first[64] = { 0 };
    int fi = 0;
    while (fi < (int)g_lineLen[0] && fi < 63) {
      const char c = g_line[0][fi];
      if (c == ' ' || c == '/' || c == '\t') break;
      first[fi] = c;
      fi++;
    }
    first[fi] = 0;
    const char* rest = g_line[0] + fi;

    // 先量出整行宽度 (首词 16px + 其余 12px)
    u8g2Fonts.setFont(u8g2_font_wqy16_t_gb2312);
    const int16_t w1 = u8g2Fonts.getUTF8Width(first);
    TidelUI.useFont(FONT_CN, 12);
    const int16_t w2 = (*rest) ? (int16_t)TidelUI.getStrWidth(rest) : 0;

    if (hide) {
      // ★ 背诵模式 = 把要背的整行**涂黑遮住** (露出音标/释义供回忆),
      //   所以这里只画黑块、不画任何字。
      display.fillRect(x - 1, ROW_Y[0] - 14, w1 + w2 + 3, 17, C_INK());
    } else {
      u8g2Fonts.setForegroundColor(C_INK());
      u8g2Fonts.setBackgroundColor(C_PAPER());
      u8g2Fonts.setFontMode(0);
      u8g2Fonts.setFont(u8g2_font_wqy16_t_gb2312);
      u8g2Fonts.setCursor(x, ROW_Y[0]);
      u8g2Fonts.print(first);
      if (*rest) {
        TidelUI.useFont(FONT_CN, 12);
        u8g2Fonts.setCursor(x + w1, ROW_Y[0]);
        TidelUI.smartPrint(rest);
      }
    }
    wcStyleInk();
  }

  // ---- 行2: 音标 (背诵时整行盖黑, 露出音标供回忆) ----
  if (g_lineLen[1] > 0) {
    if (hide) {
      TidelUI.useFont(FONT_CN, 12);
      drawLineMasked(x, ROW_Y[1], (int16_t)TidelUI.getStrWidth(g_line[1]));
    } else {
      drawPhoneticLine(g_line[1], x, ROW_Y[1], C_INK(), C_PAPER());
    }
  }

  // ---- 行3~5: 释义 (12px, 超宽截断) ----
  char buf[WC_LINE_MAX];
  for (int r = 2; r <= 4; r++) {
    if (g_lineLen[r] == 0) continue;              // 空行不渲染 (与 Lite 一致)
    wcStyleInk();
    fitText(g_line[r], buf, sizeof(buf), 296 - x - 4);
    u8g2Fonts.setCursor(x, ROW_Y[r]);
    TidelUI.smartPrint(buf);
  }

  // ---- 行6: 其他形式(词族) (背诵时只盖英文) ----
  if (g_lineLen[5] > 0) {
    wcStyleInk();
    if (hide) drawVariantMasked(g_line[5], x, ROW_Y[5], 296 - x - 4);
    else {
      fitText(g_line[5], buf, sizeof(buf), 296 - x - 4);
      u8g2Fonts.setCursor(x, ROW_Y[5]);
      u8g2Fonts.print(buf);
    }
  }

  // ---- 右上"待掌握"标记 ----
  {
    const char* tag = nullptr;
    if (isWeakOld(g_pos))      tag = "★待掌握单词";
    else if (isWeakNew(g_pos)) tag = "待掌握单词";
    if (tag) {
      const int16_t w = wcWidth(tag);
      u8g2Fonts.setCursor(296 - w - 4, ROW_Y[0]);
      wcPrint(tag);
    }
  }

  // ---- 最后一词 + 背诵: 右侧"去核对"按钮 ----
  if (g_dictate && g_total > 0 && g_pos == g_total - 1) {
    display.drawRect(202, 42, 90, 46, C_INK());
    wcStyleInk();
    centerAt("点击DOWN", 60, 247);
    centerAt("按钮去核对", 78, 247);
  }

  // ---- 底部 ----
  if (g_jumpActive) {
    wcStyleInk();
    centerAt("若想保留到此页面,请按下MID", 106, 148);
    centerAt("否则长按MID返回前一页面", 124, 148);
  } else {
    char page[32];
    snprintf(page, sizeof(page), "第 %u/%u 词", (unsigned)(g_pos + 1), (unsigned)g_total);
    wcStyleInk();
    centerAt(page, 124, 148);
  }

  (void)title;
}

// 阅读页刷新: full=true 整屏, false 只刷内容区 (顶栏保持)
static bool g_readingDrawn = false;      // 顶栏是否已经画好

static void drawWordPage(bool full) {
  if (!g_open || !loadCurrent()) {
    // 取数失败: 保持旧画面
    return;
  }
  char nm[WC_NAME_MAX];
  displayName(nm, sizeof(nm));

  if (full) {
    display.setFullWindow();
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      wcTopBar(nm);
      drawWordReading(nm);
    } while (display.nextPage());
    g_readingDrawn = true;
  } else {
    display.setPartialWindow(0, 18, 296, 128 - 18);
    display.firstPage();
    do {
      display.fillScreen(C_PAPER());
      drawWordReading(nm);
    } while (display.nextPage());
    display.setFullWindow();
  }
}

// ============================================================
// 3. 跳转至 (仅字母排序可用)
// ------------------------------------------------------------
// ★★ 2026-10-14 按反馈重做: 回到"三分逐级收敛", 但每块显示**字母串** ★★
//   需求原文: "不是这样的全排列, 而是像原来的三分方式类似的, 不过不是 A~C 这样
//              显示, 而是 ABC 这样全排列方便查找"。
//   所以:
//     · 每一轮把当前字母区间平均劈成 ≤3 块, **每块直接列出它包含的字母**
//       (26 个 → "ABCDEFGHI" / "JKLMNOPQR" / "STUVWXYZ");
//     · UP / MID / DN 三键**直接对应上/中/下三块** (老实现的巧思, 保留),
//       选中的块只含 1 个字母时立刻跳过去, 否则收敛到该块再来一轮;
//     · 区间只剩 ≤3 个字母时改成"每行一个字母", 于是再按一次必定落到单字母。
//   ★ 为什么这版不会像老实现那样死循环: 块大小 = ceil(n/3), 对一切 n ≥ 2 都
//     **严格小于 n**, 所以每一轮区间都在变小; n ≤ 3 时更是直接一行一字母。
//     老实现的病根是 len==2 时"块0"仍含两个字母 → 区间原地踏步, 界面纹丝不动。
// ============================================================
#define JUMP_TOP   30      // 第一块的 y
#define JUMP_BH    28      // 每块高度 (含间隔)
#define JUMP_BX    6
#define JUMP_BW    284

static int g_jumpLo = 0;   // 当前收敛区间的字母范围 (0=a .. 25=z)
static int g_jumpHi = 25;

// 把 [lo, hi] 劈成 ≤3 块; 返回块数, blk[i][0/1] = 第 i 块的起止字母
//   ★ 绘制与按键共用这一份分块逻辑, 两边绝不会算岔 (老实现就是各算各的才出鬼)
static int jumpSplit(int lo, int hi, int blk[3][2]) {
  const int n = hi - lo + 1;
  int bc = 0;
  if (n <= 3) {                                  // 很少了 → 一行一个字母
    for (int i = 0; i < n; i++) { blk[bc][0] = blk[bc][1] = lo + i; bc++; }
    return bc;
  }
  const int per = (n + 2) / 3;                   // 向上取整, 保证块数 ≤ 3
  for (int i = 0; i < 3; i++) {
    const int a = lo + i * per;
    if (a > hi) break;
    int b = a + per - 1;
    if (b > hi) b = hi;
    blk[bc][0] = a; blk[bc][1] = b; bc++;
  }
  return bc;
}

// full = true  : 整屏全刷 (刚进跳转页, 需要连顶栏与底部提示一起画)
// full = false : **只局刷"字母块"那一块区域** (2026-10-14 按需求)
//   ★ 原来每收敛一级都走全刷 —— 电子纸全刷 3.4s, 从 26 个字母收敛到单个字母
//     要按 2~3 次, 等于十几秒都在刷屏, 又慢又费电。
//   现在: 顶栏在收敛过程中**根本不变**(始终是"跳转至"), 所以只局刷
//     "字母块 + 底部提示"这一段 (y = JUMP_TOP-4 一直到屏幕底, 高 ≈ 102px)。
//     底部提示必须一起刷 —— 块数从 3 收敛到 1 时它的文字会从
//     "UP上段 MID中段 DN下段" 变成 "MID 跳转 长按MID退出", 不刷就会停在旧文字。
#define JUMP_PART_Y   (JUMP_TOP - 4)
#define JUMP_PART_H   (128 - JUMP_PART_Y)

static void drawWordJump(bool full = true) {
  int blk[3][2];
  const int bc = jumpSplit(g_jumpLo, g_jumpHi, blk);

  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, JUMP_PART_Y, 296, JUMP_PART_H);

  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    if (full) wcTopBar("跳转至");            // 局刷时顶栏不动, 别重画

    for (int i = 0; i < bc; i++) {
      const int16_t y = JUMP_TOP + i * JUMP_BH;
      display.drawRect(JUMP_BX, y, JUMP_BW, JUMP_BH - 4, C_INK());

      // 该块包含的字母串, 例如 "ABCDEFGHI" (大写更醒目)
      char t[32];
      int  o = 0;
      for (int c = blk[i][0]; c <= blk[i][1] && o < 28; c++) t[o++] = (char)('A' + c);
      t[o] = 0;

      wcStyleInk();
      centerAt(t, (int16_t)(y + (JUMP_BH - 4) / 2 + 4), (int16_t)(JUMP_BX + JUMP_BW / 2));
    }

    // 底部: 三键对应三块 (块数不足时只提示实际存在的键)
    //   ★ 两种模式都要画: 局刷窗口覆盖了它, 而它的文字会随块数变化
    wcStyleInk();
    if (bc >= 3)      centerAt("UP上段  MID中段  DN下段", 124, 148);
    else if (bc == 2) centerAt("UP上段  MID/DN下段", 124, 148);
    else              centerAt("MID 跳转   长按MID退出", 124, 148);
  } while (display.nextPage());

  if (!full) display.setFullWindow();
}

static void jumpToLetter(int letter) {
  if (!g_first) return;
  uint32_t pos = g_total - 1;
  for (uint32_t i = 0; i < g_total; i++) {
    if (g_first[i] >= (uint8_t)('a' + letter)) { pos = i; break; }
  }
  g_jumpFromPos = g_pos;
  g_pos         = pos;
  g_jumpActive  = true;
  g_scr         = WC_SCR_READING;
  g_lineIdx     = 0xFFFFFFFFu;
  drawWordPage(true);
}

// 选中第 blkIdx 块: 只含 1 个字母就跳过去, 否则收敛到该块再列一轮
static void jumpPick(int blkIdx) {
  int blk[3][2];
  const int bc = jumpSplit(g_jumpLo, g_jumpHi, blk);
  if (bc <= 0) return;
  if (blkIdx >= bc) blkIdx = bc - 1;      // 块数不足 (DN 按到空位) → 取最后一块
  if (blkIdx < 0)   blkIdx = 0;

  const int lo = blk[blkIdx][0], hi = blk[blkIdx][1];
  if (lo == hi) { jumpToLetter(lo); return; }

  g_jumpLo = lo;
  g_jumpHi = hi;
  Serial.printf("[单词] 跳转收敛: %c~%c (%d 个字母)\n",
                (char)('a' + lo), (char)('a' + hi), hi - lo + 1);
  drawWordJump(false);                       // ★ 收敛只局刷字母块 (顶栏/提示没变)
}

// ============================================================
// 4. 设置页
// ============================================================
// ★ 2026-10-21 新增「重置本词库进度」: 清空 .lwstate + 回到第 1 词
static const char* const SET_NAMES[] = {
  "排序", "开始学习", "背诵模式", "重置本词库进度", "返回", "退出词库", "退回到主界面"
};

// 列表入口 6 项 (最后一项显示为"退回到主界面"); 阅读入口 7 项
static int setCount() { return g_setFromRead ? 7 : 6; }

// ★ 设置项从 5/6 项变 6/7 项, 一屏放不下 (128px 高) → 6 行滚动窗口
#define SET_ROWS 6
static int g_setTop = 0;              // 窗口顶部项下标

// 重置当前词库的背诵进度: 删除 .lwstate + 内存位图清零 + 回到第 1 词
static void resetBookProgress() {
  if (!g_open || g_total == 0) {
    Serial.println("[单词] 重置进度: 当前没有打开的词库");
    return;
  }
  char path[WC_NAME_MAX + 32];
  statePath(g_name, path, sizeof(path));
  const bool removed = stg::remove(path);

  if (g_weakNew) memset(g_weakNew, 0, g_total);
  if (g_weak)    memset(g_weak, 0, g_total);
  g_pos      = 0;
  g_revealed = false;
  g_dictate  = false;                  // ★ 重置后退出背诵模式

  // ★★ 2026-10-21: 同步"已过关"等缓存状态 ★★
  //   词库列表里的 mastered/started 是 scanBooks() 时算好缓存的; 只删状态文件
  //   而不更新缓存, 列表上仍会显示"已过关 共N词"。
  for (int i = 0; i < g_bookCount; i++) {
    if (!strcmp(g_books[i].filename, g_name)) {
      g_books[i].mastered = 0;
      g_books[i].started  = false;
      break;
    }
  }
  if (g_activeName[0] && !strcmp(g_activeName, g_name)) g_activeMastered = 0;

  metaSaveAll();                       // 位置也一并落盘

  Serial.printf("[单词] 已重置《%s》的背诵进度 (%s, 回到第 1 词)\n",
                g_name, removed ? "状态文件已删除" : "状态文件本就不存在");
}

// full = true → 整屏全刷 (3.4s, 只在进入/退出/标题变化时用)
// full = false → 只局刷内容区 (1.2s), 顶栏保持不动 —— 翻项/切开关走这条
// ---- 设置子菜单: 项名与单行绘制 ----
//   ★ 抽成函数是为了让"改选择"能**只刷变过的那两行** (见 refreshSubRows)
static int subItems(const char** items) {
  int cnt = 2;
  if (g_subKind == 1) {                       // 排序方式
    items[0] = SORT_NAMES[0]; items[1] = SORT_NAMES[1]; items[2] = SORT_NAMES[2];
    cnt = 3;
  } else if (g_subKind == 2) {                // 开始学习
    items[0] = "开 (设为当前词库)"; items[1] = "关";
  } else {                                    // 背诵模式
    items[0] = "开 (自动跳到第一词)"; items[1] = "关";
  }
  return cnt;
}

static void drawSubRow(const char* const* items, int i) {
  const int16_t y   = 48 + i * 16;
  const bool    sel = (i == g_subSel);
  display.fillRect(0, y, 296, 16, sel ? C_INK() : C_PAPER());
  wcStyle(sel ? C_PAPER() : C_INK(), sel ? C_INK() : C_PAPER());
  u8g2Fonts.setCursor(10, y + 12);
  wcPrint(items[i]);
}

// ★★ 只重画"变过的那两行"高亮条 (2026-10-14) ★★
//   原来改一次选择就整块刷 18..128 那一大条 (110px 高), 而实际上只有两行变了。
//   电子纸局刷耗时随行数走, 只刷 32px 比 110px 明显快 —— "排序方式"这种只有
//   3 行的页面尤其明显 (按一下几乎立刻有反馈)。
static void refreshSubRows(int r1, int r2) {
  const char* items[3];
  const int   cnt = subItems(items);
  int a = (r1 < r2) ? r1 : r2;
  int b = (r1 < r2) ? r2 : r1;
  if (a < 0)       a = 0;
  if (b > cnt - 1) b = cnt - 1;
  if (a > b) return;

  const int16_t y0 = 48 + a * 16;
  const int16_t y1 = 48 + (b + 1) * 16;
  display.setPartialWindow(0, y0, 296, y1 - y0);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    for (int i = a; i <= b; i++) drawSubRow(items, i);
  } while (display.nextPage());
  display.setFullWindow();
}

static void drawWordSettings(bool full = true) {
  if (full) display.setFullWindow();
  else      display.setPartialWindow(0, 18, 296, 128 - 18);
  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    wcTopBar(g_setFromRead ? "单词设置" : "词库设置");

    if (g_subKind == 0) {
      const int16_t top = 20;
      char val[32];
      for (int r = 0; r < SET_ROWS; r++) {
        const int i = g_setTop + r;
        if (i >= setCount()) break;
        const int16_t y = top + r * 16;
        const bool sel = (i == g_setSel);
        display.fillRect(0, y, 296, 16, sel ? C_INK() : C_PAPER());
        const uint16_t fg = sel ? C_PAPER() : C_INK();
        const uint16_t bg = sel ? C_INK()   : C_PAPER();

        const char* nm = SET_NAMES[i];
        if (!g_setFromRead && i == 5) nm = "退回到主界面";
        wcStyle(fg, bg);
        u8g2Fonts.setCursor(8, y + 12);
        wcPrint(nm);

        val[0] = 0;
        if (i == 0)      snprintf(val, sizeof(val), "%s", SORT_NAMES[g_sort]);
        else if (i == 1) snprintf(val, sizeof(val), "%s",
                                  (g_activeName[0] && strcmp(g_activeName, g_name) == 0) ? "开" : "关");
        else if (i == 2) snprintf(val, sizeof(val), "%s", g_dictate ? "开" : "关");
        if (val[0]) {
          const int16_t vw = wcWidth(val);
          u8g2Fonts.setCursor(296 - 8 - vw, y + 12);
          wcPrint(val);
        }
      }
      wcStyleInk();
      centerAt("MID进入  长按MID退出", 124, 148);
    } else {
      // 子菜单
      const char* title = (g_subKind == 1) ? "排序方式"
                        : (g_subKind == 2) ? "开始学习" : "背诵模式";
      wcStyleInk();
      centerAt(title, 34, 148);

      const char* items[3];
      const int cnt = subItems(items);

      for (int i = 0; i < cnt; i++) drawSubRow(items, i);
      wcStyleInk();
      centerAt("MID确认  长按MID返回", 124, 148);
    }
  } while (display.nextPage());
  display.setFullWindow();          // 恢复全窗口, 免得影响后续全刷
}

// ============================================================
// 5. 核对页
// ============================================================
static void drawWordReview() {
  const int perPage = 6;
  const int pages = (g_total + perPage - 1) / perPage;
  if (g_reviewPage >= pages) g_reviewPage = pages - 1;
  if (g_reviewPage < 0) g_reviewPage = 0;

  // ★ 取数必须在绘制循环之外: paged 循环可能重入, 且这里要逐条读词
  char buf[6][WC_LINE_MAX];
  uint8_t star[6];
  int  n = 0;
  uint32_t orderBase = (uint32_t)g_reviewPage * perPage;

  display.setFullWindow();
  for (int i = 0; i < perPage; i++) {
    const uint32_t pos = orderBase + i;
    if (pos >= g_total) break;
    star[i] = isWeakNew(pos) ? 1 : 0;
    if (!loadAt(pos)) { buf[i][0] = 0; continue; }
    // 只显示第 1 行 (与 Lite 一致)
    snprintf(buf[i], sizeof(buf[i]), "%s", g_line[0]);
    n++;
  }

  display.firstPage();
  do {
    display.fillScreen(C_PAPER());
    wcTopBar("单词核对");

    if (g_total == 0) {
      wcStyleInk();
      centerAt("没有单词", 64, 148);
      centerAt("按MID退出", 84, 148);
    } else {
      for (int i = 0; i < n; i++) {
        const int16_t y = 30 + i * 15;
        wcStyleInk();
        int16_t x = 6;
        if (star[i]) {
          // 行首标记: 用 ASCII '*' (wqy/gb2312 无 ★, 混合字体基线也更稳)
          //   注意: print() 用的是当前前景/背景色, 这里沿用上面 wcStyleInk() 设好的
          u8g2Fonts.setCursor(x, y);
          u8g2Fonts.print("*");
          x += 8;
          wcStyleInk();          // print 后把字体状态还给 12px 链
        }
        char shown[WC_LINE_MAX];
        fitText(buf[i], shown, sizeof(shown), 296 - 8 - x);
        u8g2Fonts.setCursor(x, y);
        wcPrint(shown);
      }
      wcStyleInk();
      if (g_reviewPage >= pages - 1) centerAt("显示完毕,按MID退出", 124, 148);
      else                           centerAt("按上下键翻页", 124, 148);
    }
    char pg[24];
    snprintf(pg, sizeof(pg), "%d/%d", g_reviewPage + 1, pages > 0 ? pages : 1);
  } while (display.nextPage());
}

// ============================================================
// 按键分发 (由 main.cpp 的 onShortPress / onLongPress 调用)
//   idx: 0 = UP, 1 = DN, 2 = MID
// ============================================================
// 进入/退出定义在本文件末尾, 这里先声明 (按键处理里要用)
static void wordAppEnter();
static void wordAppExit();

static void openSelectedBook() {
  const BookEntry& b = g_books[g_bookSel];
  if (b.totalWords == 0) {
    Serial.printf("[单词] 《%s》文件损坏, 拒绝打开\n", b.filename);
    return;
  }
  if (!openBook(b.filename, false)) return;
  g_scr = WC_SCR_READING;
  g_jumpActive = false;
  g_lineIdx = 0xFFFFFFFFu;
  drawWordPage(true);
}

static void wordKeyShort(int idx) {
  switch (g_scr) {
    // ---------------- 词库列表 ----------------
    case WC_SCR_LIBRARY: {
      if (g_bookCount <= 0) {
        if (idx == 2) wordAppEnter();          // MID: 重新扫描
        return;
      }
      if (idx == 0)      g_bookSel = (g_bookSel + g_bookCount - 1) % g_bookCount;
      else if (idx == 1) g_bookSel = (g_bookSel + 1) % g_bookCount;
      else               { openSelectedBook(); return; }

      // ★ 滚动 (整页对齐); 每翻 5 页做一次全刷 (按"翻页次数"计路程, 见 main.cpp)
      const int oldScroll = g_bookScroll;
      wcBookScrollFix();
      if (g_bookScroll != oldScroll && listStepShouldFull(g_stepWordLib))
        drawWordLibrary(true);         // 第 5 页: 全刷清残影
      else
        drawWordLibrary(false);        // 其余: 局刷列表区
      return;
    }

    // ---------------- 阅读页 ----------------
    case WC_SCR_READING: {
      if (!g_open || g_total == 0) { if (idx == 2) { g_scr = WC_SCR_LIBRARY; drawWordLibrary(true); } return; }

      if (g_dictate) {
        // 背诵模式
        if (idx == 0) {                       // UP: 上一词
          if (g_pos > 0) g_pos--;
          g_revealed = false; g_jumpActive = false;
          drawWordPage(false);
        } else if (idx == 1) {                // DN: 下一词 / 最后一词→核对
          if (g_pos + 1 >= g_total) {
            g_reviewPage = 0;
            g_scr = WC_SCR_REVIEW;
            Serial.println("[单词] 进入核对页");
            drawWordReview();
          } else {
            g_pos++;
            g_revealed = false; g_jumpActive = false;
            drawWordPage(false);
          }
        } else {                              // MID: 露出/遮盖 + 标记待掌握
          g_revealed = !g_revealed;
          if (g_revealed) {
            const uint32_t i = curIndex();
            if (g_weakNew[i] == 0) {
              g_weakNew[i] = 1;
              Serial.printf("[单词] 标记待掌握: %s\n", g_line[0]);
            }
          }
          drawWordPage(false);
        }
        return;
      }

      // 普通阅读
      if (idx == 0) {                         // UP: 上一词
        if (g_pos > 0) g_pos--;
        g_jumpActive = false;
        g_lineIdx = 0xFFFFFFFFu;
        drawWordPage(false);
      } else if (idx == 1) {                  // DN: 下一词
        if (g_pos + 1 < g_total) g_pos++;
        g_jumpActive = false;
        g_lineIdx = 0xFFFFFFFFu;
        drawWordPage(false);
      } else {                                // MID: 跳转页已激活→保留; 否则整屏重绘
        if (!g_jumpActive) { g_lineIdx = 0xFFFFFFFFu; drawWordPage(true); }
        else               { g_jumpActive = false; drawWordPage(false); }
      }
      return;
    }

    // ---------------- 跳转至 ----------------
    // 跳转页: 三键直接对应上/中/下三块 (UP=上块 DN=下块 MID=中块)
    case WC_SCR_JUMP:
      jumpPick(idx == 0 ? 0 : (idx == 1 ? 2 : 1));
      return;

    // ---------------- 设置 ----------------
    case WC_SCR_SETTINGS: {
      if (g_subKind == 0) {
        const int cnt = setCount();

        // ★ UP/DN: 移动光标, 并让 6 行窗口跟着滚动
        if (idx == 0 || idx == 1) {
          if (idx == 0) g_setSel = (g_setSel + cnt - 1) % cnt;
          else          g_setSel = (g_setSel + 1) % cnt;
          if (g_setSel < g_setTop) g_setTop = g_setSel;
          if (g_setSel >= g_setTop + SET_ROWS) g_setTop = g_setSel - SET_ROWS + 1;
          if (g_setTop < 0) g_setTop = 0;
          drawWordSettings(false);
          return;
        }

        // MID: 进入子菜单 / 执行动作
        if (g_setSel == 0)      { g_subKind = 1; g_subSel = g_sort; }
        else if (g_setSel == 1) { g_subKind = 2; g_subSel = (g_activeName[0] && strcmp(g_activeName, g_name) == 0) ? 0 : 1; }
        else if (g_setSel == 2) { g_subKind = 3; g_subSel = g_dictate ? 0 : 1; }
        else if (g_setSel == 3) {                 // ★ 重置本词库背诵进度
          resetBookProgress();
          g_subKind = 0;
          drawWordSettings(false);
          return;
        }
        else if (g_setSel == 4) {                 // 返回
          if (g_setFromRead && g_open) { g_scr = WC_SCR_READING; drawWordPage(true); }
          else                         { g_scr = WC_SCR_LIBRARY; drawWordLibrary(true); }
          return;
        } else if (g_setSel == 5) {
          // ★ 第 6 项语义取决于入口:
          //   列表入口 → 屏幕显示"退回到主界面" (真的退出单词功能)
          //   阅读入口 → "退出词库" (回词库列表)
          if (!g_setFromRead) {
            Serial.println("[单词] 设置 → 退回到主界面");
            wordAppExit();
            g_screen = SCR_MAIN;
            drawFull();
            return;
          }
          closeBook();
          g_scr = WC_SCR_LIBRARY;
          drawWordLibrary(true);
          return;
        } else {                                  // 第 7 项 (仅阅读入口): 退回到主界面
          wordAppExit();
          g_screen = SCR_MAIN;
          drawFull();
          return;
        }
        drawWordSettings(false);
        return;
      }

      // 子菜单
      const int cnt = (g_subKind == 1) ? 3 : 2;
      if (idx == 0 || idx == 1) {
        // ★★ 只刷"变过的那两行"高亮条 (2026-10-14) ★★
        //   原来这里调 drawWordSettings(false) —— 整块刷 18..128 共 110px 高,
        //   而实际只有两行的反色变了。"排序方式"只有 3 行, 整块刷纯属多余。
        const int oldSel = g_subSel;
        g_subSel = (idx == 0) ? ((g_subSel + cnt - 1) % cnt) : ((g_subSel + 1) % cnt);
        refreshSubRows(oldSel, g_subSel);
        return;
      }
      {
        if (g_subKind == 1) {                 // 排序
          g_sort = (uint8_t)g_subSel;
          applySort();
          g_lineIdx = 0xFFFFFFFFu;
          Serial.printf("[单词] 排序 = %s\n", SORT_NAMES[g_sort]);
        } else if (g_subKind == 2) {          // 开始学习
          setActiveBook(g_name, g_subSel == 0);
          Serial.printf("[单词] 开始学习 = %s\n", g_subSel == 0 ? "开" : "关");
        } else {                              // 背诵模式
          if (g_subSel == 0) {
            if (!g_dictate) {
              g_dictate  = true;
              g_pos      = 0;
              g_revealed = false;
              if (g_weakNew) memset(g_weakNew, 0, g_total);
            }
            Serial.println("[单词] 进入背诵模式");
            g_subKind = 0;
            metaSaveAll();                        // ★ 模式变更立即落盘
            g_scr = WC_SCR_READING;
            g_lineIdx = 0xFFFFFFFFu;
            drawWordPage(true);
            return;
          }
          g_dictate = false;
          Serial.println("[单词] 退出背诵模式");
        }
        g_subKind = 0;
        metaSaveAll();                        // ★ 设置变更立即落盘 (排序/学习开关/背诵模式)
        drawWordSettings(true);
        return;
      }
      drawWordSettings(true);
      return;
    }

    // ---------------- 核对页 ----------------
    case WC_SCR_REVIEW: {
      const int perPage = 6;
      const int pages = (g_total + perPage - 1) / perPage;
      if (idx == 0)      { if (g_reviewPage > 0) g_reviewPage--; drawWordReview(); }
      else if (idx == 1) { if (g_reviewPage < pages - 1) g_reviewPage++; drawWordReview(); }
      else {
        // MID: 结束背诵 → 回阅读页
        finishDictate();
        g_scr = WC_SCR_READING;
        g_lineIdx = 0xFFFFFFFFu;
        drawWordPage(true);
      }
      return;
    }
  }
}

static void wordKeyLong(int idx) {
  switch (g_scr) {
    // 词库列表: 长按 MID → 设置; 进不了设置时 → **退出回主界面**
    // ★★ 2026-10-13 修复"卡里没有单词文件时进得来出不去" ★★
    //   原来是 `if (idx == 2 && g_open)`: 而 g_open 只有 openBook() 成功打开过
    //   一个词库才会为 true。SD 卡里没有任何 .liwarewords 时, MID 短按只会
    //   重新扫描、永远打不开词库 → g_open 恒为 false → 长按 MID 什么都不做,
    //   设置页进不去, 自然也就没有"退回到主界面"那一项, 用户只能重启设备。
    //   现在: 只要能进设置就照旧进设置, **进不去的时候长按 MID 就是唯一的出路 = 退出**。
    //   (有词库但还没打开过也一样: 先 MID 打开一个, 返回列表后长按即可进设置。)
    case WC_SCR_LIBRARY:
      if (idx == 2) {
        if (g_open) {
          g_setFromRead = false; g_setSel = 0; g_subKind = 0; g_setTop = 0;
          g_scr = WC_SCR_SETTINGS;
          drawWordSettings();
          return;
        }
        Serial.printf("[单词] %s → 长按 MID 退出回主界面\n",
                      (g_bookCount > 0) ? "尚未打开任何词库" : "卡里没有词库文件");
        wordAppExit();
        g_screen = SCR_MAIN;
        drawFull();
      }
      return;

    // 阅读页: 长按 UP → 跳转页 (仅字母排序); 长按 MID → 背诵结束 / 进设置
    case WC_SCR_READING:
      if (idx == 0) {
        if (g_sort != WC_SORT_ALPHA) { Serial.println("[单词] 跳转至仅在按字母顺序排序下可用"); return; }
        g_jumpLo = 0; g_jumpHi = 25;       // ★ 从全部 26 个字母开始逐级收敛
        g_scr = WC_SCR_JUMP;
        drawWordJump(true);                // ★ 刚进来: 整屏全刷一次 (连顶栏与提示)
        return;
      }
      if (idx == 2) {
        if (g_dictate) {
          // 背诵中长按 MID: 结束背诵, 写状态, 留在阅读页
          finishDictate();
          g_lineIdx = 0xFFFFFFFFu;
          drawWordPage(true);
        } else if (g_jumpActive) {
          g_pos = g_jumpFromPos;
          g_jumpActive = false;
          g_lineIdx = 0xFFFFFFFFu;
          drawWordPage(true);
        } else {
          g_setFromRead = true; g_setSel = 0; g_subKind = 0; g_setTop = 0;
          g_scr = WC_SCR_SETTINGS;
          drawWordSettings(true);
        }
        return;
      }
      // 长按 UP/DN 也当作一次翻页
      wordKeyShort(idx == 0 ? 0 : 1);
      return;

    // 跳转页: 长按 MID 退出查找; 长按 UP/DN 也当作一次移动 (与阅读页同一个习惯)
    case WC_SCR_JUMP:
      if (idx == 2) { g_scr = WC_SCR_READING; drawWordPage(true); }
      else          wordKeyShort(idx == 0 ? 0 : 1);
      return;

    // 设置: 长按 MID 返回上一层
    case WC_SCR_SETTINGS:
      if (idx == 2) {
        if (g_subKind != 0) { g_subKind = 0; }
        else if (g_setFromRead && g_open) { g_scr = WC_SCR_READING; drawWordPage(true); return; }
        else { g_scr = WC_SCR_LIBRARY; drawWordLibrary(true); return; }
        drawWordSettings(true);
      }
      return;

    // 核对页: 长按 MID 同短按
    case WC_SCR_REVIEW:
      if (idx == 2) wordKeyShort(2);
      return;
  }
}

// ============================================================
// 进入 / 退出
// ============================================================
// 从主界面进入: 扫描词库 → 列表页
static void wordAppEnter() {
  Serial.println("[单词] 进入单词卡");
  metaLoad();                     // ★ 先读回设置 (排序 / 位置 / 当前学习词库)
  g_bookSel = 0; g_bookScroll = 0;
  g_stepWordLib = 0;            // ★ 重新计"5 页全刷"的路程
  const int n = scanBooks();
  // ★ 光标默认停在"正在学习的词库"上 —— 免得每次进来都要从头找
  if (n > 0 && g_activeName[0]) {
    for (int i = 0; i < n; i++) {
      if (!strcmp(g_books[i].filename, g_activeName)) {
        g_bookSel = i;
        wcBookScrollFix();
        Serial.printf("[单词] 光标定位到当前学习词库: %s\n", g_activeName);
        break;
      }
    }
  }
  g_scr = WC_SCR_LIBRARY;
  drawWordLibrary(true);
}

static void wordAppExit() {
  // ★ 退出即落盘: 排序 / 读到哪个词 / 是否背诵 / 当前学习词库 (WordData 文件)
  metaSaveAll();
  closeBook();
  // ★ 2026-10: 词库列表/设置表共 ~344KB PSRAM, 退出就还回去
  //   (顺序不能反: 先 metaSaveAll 再释放, 否则设置丢失)
  releaseBooks();
  g_jumpActive = false;
  g_scr = WC_SCR_LIBRARY;
}

}  // namespace wc

#endif  // WORDCARDUI_H
