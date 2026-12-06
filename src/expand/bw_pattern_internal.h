#ifndef BW_PATTERN_INTERNAL_H
#define BW_PATTERN_INTERNAL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* 返回括号表达式消耗字节数；0 表示无效的括号。 */
size_t bw_class_match(const char *, size_t, uint32_t, bool, bool, bool *);
#endif
