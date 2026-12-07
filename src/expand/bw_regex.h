#ifndef BW_REGEX_H
#define BW_REGEX_H
#include <stdbool.h>
#include <stddef.h>
typedef struct { size_t start; size_t end; bool matched; } BwRegexGroup;
typedef enum { BW_REGEX_MATCH = 0, BW_REGEX_NOMATCH = 1, BW_REGEX_ERR_SYNTAX = 2, BW_REGEX_ERR_LIMIT = 3 } BwRegexStatus;
/* 左端优先、最长匹配；偏移量为 UTF-8 字节数。0 号为全匹配。
 * 固定上限：512 个语法节点、31 个捕获组、100000 次状态访问、1024 层求值。 */
BwRegexStatus bw_regex_ere_match(const char *pattern, size_t pat_len, const char *text,
                                 size_t text_len, bool nocase, BwRegexGroup *groups,
                                 size_t max_groups, size_t *out_group_count);
/* 从原串的字节偏移开始搜索；锚点仍相对于完整原串。 */
BwRegexStatus bw_regex_ere_match_from(const char *pattern, size_t pat_len, const char *text,
                                      size_t text_len, size_t start_offset, bool nocase,
                                      BwRegexGroup *groups, size_t max_groups,
                                      size_t *out_group_count);
#endif
