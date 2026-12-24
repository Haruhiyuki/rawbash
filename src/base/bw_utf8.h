#ifndef BW_UTF8_H
#define BW_UTF8_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/bw_strbuf.h"

/* 若以 UTF-8 BOM (EF BB BF) 开头则返回 3，否则返回 0。 */
size_t bw_utf8_bom_size(const char *s, size_t len);
/* 空输入返回 0；非法序列消费一个字节并产生 U+FFFD。 */
size_t bw_utf8_decode(const char *s, size_t len, uint32_t *out_cp);
/* 非 Unicode 标量值编码为 U+FFFD。 */
size_t bw_utf8_encode(uint32_t cp, char out[4]);
/* out_len 不含终止 NUL；输出为 malloc 分配的 UTF-16 码元。 */
bool bw_utf8_to_utf16(const char *src, size_t src_len, uint16_t **out_buf, size_t *out_len);
/* 结果追加至 out；孤立代理转换为 U+FFFD。 */
bool bw_utf16_to_utf8(const uint16_t *src, size_t src_len, BwStrBuf *out);
/* 控制字符返回 -1，组合标记返回 0，常见全宽字符返回 2。 */
int bw_wcwidth(uint32_t cp);

#endif
