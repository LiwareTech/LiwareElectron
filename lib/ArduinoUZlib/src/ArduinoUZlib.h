// ============================================================
// ArduinoUZlib.h — gzip 解压入口 (vendored, 见 ../PATCH.md)
// ------------------------------------------------------------
//   decompress(): 把一整段 gzip 流 (含头尾, 末尾 4 字节必须是 ISIZE)
//                 解压到内部 malloc 的输出缓冲。
//   参数: in_buf/in_size 输入; dest/out_size 输出 (成功时 dest 由库分配,
//         调用方负责 free(dest); 失败时 dest 一定为 NULL, out_size = 0)。
//   返回: >0 解压字节数; <0 错误码 (TINF_DATA_ERROR / TINF_CHKSUM_ERROR)。
//   ★ 输出已补 '\0', 可以直接当 C 字符串用。
// ============================================================
#ifndef _ARDUINO_UZLIB_
#define _ARDUINO_UZLIB_
#include <Arduino.h>
#include "uzlib.h"

class ArduinoUZlib {
public:
    ArduinoUZlib();
    static int32_t decompress(uint8_t *in_buf, uint32_t in_size, uint8_t *&dest, uint32_t &out_size);
};

#endif
