// ============================================================
// ArduinoUZlib.cpp — 上游 ArduinoUZlib + 本工程的嵌入式安全补丁
// ------------------------------------------------------------
//   来源: https://github.com/tignioj/ArduinoUZlib (main, 2026-11 拉取)
//   解压算法来自 uzlib (Joergen Ibsen / Paul Sokolovsky, zlib license),
//   src/*.c 一行未改。
//
//   ★ 本文件与上游的差异 (仅错误路径, 每个改动都标了 [PATCH]):
//     1. 上游出错会 printf + exit(1) —— 在 ESP32 上等于 abort/重启,
//        一个坏掉的天气响应就能把设备打重启。这里改成返回负数错误码
//        (TINF_DATA_ERROR / TINF_CHKSUM_ERROR), 由调用方决定怎么处理;
//     2. malloc 失败 / 头解析失败 / 解压失败 / CRC 校验失败时
//        free() 已分配的输出缓冲, 并把 dest 置空、out_size 清 0 (不泄漏);
//     3. 成功时在输出末尾补一个 '\0' (缓冲本来就多分配了 1 字节), 方便
//        调用方直接当字符串用;
//     4. 去掉 printf (日志由调用方用 Serial 打, 便于统一格式);
//     5. 对 gzip 尾部 ISIZE 加 64KB 上限: 上游直接拿它 malloc, 坏数据/恶意
//        数据可以让它申请一个巨大的缓冲。
//
//   返回: >0 = 解压出的字节数; <0 = 失败 (TINF_* 错误码)。
// ============================================================
#include "ArduinoUZlib.h"

#define OUT_CHUNK_SIZE 1

// [PATCH 5] 解压输出上限 (天气 JSON 实际只有 2~4KB; 64KB 已非常宽松)
#define UZLIB_MAX_OUT (64UL * 1024UL)

ArduinoUZlib::ArduinoUZlib() {}

// https://github.com/pfalcon/uzlib/blob/master/examples/tgunzip/tgunzip.c
int32_t ArduinoUZlib::decompress(uint8_t *in_buf, uint32_t in_size,
                                 uint8_t *&dest, uint32_t &out_size) {
    dest = NULL;
    out_size = 0;
    if (in_buf == NULL || in_size < 18) {        // gzip 头 10 + 尾 8
        return TINF_DATA_ERROR;                  // [PATCH 1] 原来 exit(1)
    }

    unsigned char *source = (unsigned char *)in_buf;
    const uint32_t len = in_size;

    // gzip 尾部最后 4 字节 = 原始数据长度 ISIZE (小端)
    uint32_t dlen = (uint32_t)source[len - 4]
                  | ((uint32_t)source[len - 3] << 8)
                  | ((uint32_t)source[len - 2] << 16)
                  | ((uint32_t)source[len - 1] << 24);
    if (dlen == 0 || dlen > UZLIB_MAX_OUT) {     // [PATCH 5]
        return TINF_DATA_ERROR;
    }

    const uint32_t capacity = dlen + 1;          // +1: 末尾放 '\0' [PATCH 3]
    dest = (unsigned char *)malloc(capacity);
    if (dest == NULL) {                          // [PATCH 1/2] 原来 exit(1)
        return TINF_DATA_ERROR;
    }

    struct uzlib_uncomp d;
    uzlib_uncompress_init(&d, NULL, 0);
    d.source = source;
    d.source_limit = source + len - 4;
    d.source_read_cb = NULL;

    int res = uzlib_gzip_parse_header(&d);
    if (res != TINF_OK) {                        // [PATCH 1/2] 原来 exit(1)
        free(dest);
        dest = NULL;
        return (res < 0) ? res : TINF_DATA_ERROR;
    }

    d.dest_start = d.dest = dest;
    uint32_t remaining = capacity;               // ISIZE + 1 (最后一字节留给 TINF_DONE)
    while (remaining) {
        const unsigned int chunk_len =
            (remaining < OUT_CHUNK_SIZE) ? (unsigned int)remaining : OUT_CHUNK_SIZE;
        d.dest_limit = d.dest + chunk_len;
        res = uzlib_uncompress_chksum(&d);
        remaining -= chunk_len;
        if (res != TINF_OK) {
            break;
        }
    }

    if (res != TINF_DONE) {                      // [PATCH 1/2] 原来 exit(-res)
        free(dest);
        dest = NULL;
        out_size = 0;
        return (res < 0) ? res : TINF_DATA_ERROR;
    }

    out_size = (uint32_t)(d.dest - dest);
    // ISIZE 与实际解压长度不符 (坏数据) 时 out_size 可能顶到 capacity ——
    // 那样就写不了 '\0' 了, 直接按失败处理, 避免越界写 1 字节。
    if (out_size >= capacity) {
        free(dest);
        dest = NULL;
        out_size = 0;
        return TINF_DATA_ERROR;
    }
    dest[out_size] = 0;                          // [PATCH 3]
    return (int32_t)out_size;
}
