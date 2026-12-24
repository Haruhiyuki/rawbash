#ifndef BW_REGEX_H
#define BW_REGEX_H
#include <stdbool.h>
#include <stddef.h>
typedef struct { size_t start; size_t end; bool matched; } BwRegexGroup;
typedef enum { BW_REGEX_MATCH = 0, BW_REGEX_NOMATCH = 1, BW_REGEX_ERR_SYNTAX = 2, BW_REGEX_ERR_LIMIT = 3,
    BW_REGEX_ERR_NOMEM, BW_REGEX_ERR_UNSUPPORTED } BwRegexStatus;
typedef enum {
    BW_RX_OK, BW_RX_SYNTAX, BW_RX_BRACKET, BW_RX_RANGE, BW_RX_CLASS,
    BW_RX_ESCAPE, BW_RX_BACKREF, BW_RX_COMPILE_LIMIT, BW_RX_EXEC_LIMIT, BW_RX_NOMEM
} BwRegexError;
typedef struct BwRegex BwRegex;
typedef struct BwRegexStream BwRegexStream;
typedef struct { void *data; size_t capacity; } BwRegexScratch;
enum { BW_RX_FIXED=1, BW_RX_ICASE=2, BW_RX_WORD=4, BW_RX_LINE=8 };
/* Compile owns a copy. Zero-initialize scratch and reuse it across patterns.
 * Offsets are bytes in the original text. NULL groups requests existence only. */
BwRegex *bw_regex_compile(const char *, size_t, unsigned flags, BwRegexError *);
void bw_regex_free(BwRegex *);
void bw_regex_scratch_destroy(BwRegexScratch *);
const char *bw_regex_message(BwRegexError);
size_t bw_regex_groups(const BwRegex *);
BwRegexStatus bw_regex_exec(const BwRegex *, BwRegexScratch *, const char *, size_t,
                            size_t offset, BwRegexGroup *, size_t capacity, BwRegexError *);
/* Streaming boolean matcher for a single record split across arbitrary chunks. */
BwRegexStream *bw_regex_stream_new(const BwRegex *);
void bw_regex_stream_reset(BwRegexStream *);
void bw_regex_stream_free(BwRegexStream *);
BwRegexStatus bw_regex_stream_feed(BwRegexStream *, const char *, size_t, bool is_end);
BwRegexStatus bw_regex_ere_match(const char *pattern, size_t pat_len, const char *text,
                                 size_t text_len, bool nocase, BwRegexGroup *groups,
                                 size_t max_groups, size_t *out_group_count);
/* 从原串的字节偏移开始搜索；锚点仍相对于完整原串。 */
BwRegexStatus bw_regex_ere_match_from(const char *pattern, size_t pat_len, const char *text,
                                      size_t text_len, size_t start_offset, bool nocase,
                                      BwRegexGroup *groups, size_t max_groups,
                                      size_t *out_group_count);
#endif
