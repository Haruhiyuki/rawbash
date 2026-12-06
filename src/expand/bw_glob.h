#ifndef BW_GLOB_H
#define BW_GLOB_H
#include "base/bw_strbuf.h"

/* 匹配完整字符串；不施加路径分隔符或隐藏文件限制。 */
bool bw_pattern_match(const char *pattern, size_t pat_len, const char *text, size_t text_len, bool nocase);
bool bw_pattern_trim_left(const char *text, size_t text_len, const char *pat, size_t pat_len, bool longest, BwStrBuf *out);
bool bw_pattern_trim_right(const char *text, size_t text_len, const char *pat, size_t pat_len, bool longest, BwStrBuf *out);
/* mode：0 首个，1 全部，2 前缀，3 后缀；替换中的未转义 & 表示匹配内容。 */
bool bw_pattern_subst(const char *text, size_t text_len, const char *pat, size_t pat_len,
                      const char *rep, size_t rep_len, int mode, BwStrBuf *out);

typedef struct { char **items; size_t count; size_t cap; } BwStrList;
void bw_strlist_init(BwStrList *l);
void bw_strlist_destroy(BwStrList *l);
bool bw_strlist_push(BwStrList *l, const char *s, size_t len);
/* cwd 为 PAL 绝对工作目录；不匹配时成功返回空新增集；新增路径按字节排序。 */
bool bw_glob_expand(const char *cwd, const char *pattern, size_t pat_len, bool globstar,
                    bool dotglob, bool nocaseglob, BwStrList *out);
#endif
