#ifndef BW_STRBUF_H
#define BW_STRBUF_H

#include <stdbool.h>
#include <stddef.h>

/* cap 包含末尾 NUL 的空间；空且尚未分配时 data 可以为 NULL。 */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} BwStrBuf;

typedef struct {
    const char *data;
    size_t len;
} BwSlice;

void bw_sb_init(BwStrBuf *sb);
void bw_sb_destroy(BwStrBuf *sb);
void bw_sb_clear(BwStrBuf *sb);
bool bw_sb_reserve(BwStrBuf *sb, size_t extra);
bool bw_sb_push_char(BwStrBuf *sb, char c);
bool bw_sb_append(BwStrBuf *sb, const void *data, size_t len);
bool bw_sb_append_cstr(BwStrBuf *sb, const char *s);
bool bw_sb_appendf(BwStrBuf *sb, const char *fmt, ...);
char *bw_sb_detach(BwStrBuf *sb, size_t *out_len);

#endif
