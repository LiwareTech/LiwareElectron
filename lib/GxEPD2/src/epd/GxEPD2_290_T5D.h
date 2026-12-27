// ============================================================
// GxEPD2_290_T5D.h — 转发头 (历史遗留清理)
// ------------------------------------------------------------
// 背景 (来自 LiwareElectron Lite):
//   当年 Lite 把 GxEPD2_290_T5.h / .cpp 的内容**整体覆盖**成了 T5D 驱动,
//   但文件名没改、include guard 也没改, 于是出现:
//     · GxEPD2_290_T5.h   定义 class GxEPD2_290_T5D (guard: _GxEPD2_290_T5D_H_)
//     · GxEPD2_290_T5D.h  又定义同一个类          (guard: 同名!)
//   GxEPD2_BW.h 先 include T5.h 占用了 guard, 后面这份 T5D.h 便整份被跳过,
//   导致 T5D.h / T5D.cpp 成为从不参与链接的死文件。
//
//   本工程已把 T5.h 的 guard 正名为 _GxEPD2_290_T5_H_,
//   并把 T5D.cpp 隔离为 .bak —— 只保留真正生效的 T5.h + T5.cpp。
//   这里只做转发: 任何 #include "GxEPD2_290_T5D.h" 仍能拿到正确的类定义,
//   同时避免"同一个类两份定义"破坏 ODR (一个定义规则)。
// ============================================================
#ifndef _GxEPD2_290_T5D_H_
#define _GxEPD2_290_T5D_H_

#include "GxEPD2_290_T5.h"

#endif // _GxEPD2_290_T5D_H_
