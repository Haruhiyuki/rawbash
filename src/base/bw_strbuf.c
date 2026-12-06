#include "base/bw_strbuf.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void bw_sb_init(BwStrBuf *sb)
{
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

void bw_sb_destroy(BwStrBuf *sb)
{
    free(sb->data);
    bw_sb_init(sb);
}

void bw_sb_clear(BwStrBuf *sb)
{
    sb->len = 0;
    if (sb->data != NULL) {
        sb->data[0] = '\0';
    }
}

bool bw_sb_reserve(BwStrBuf *sb, size_t extra)
{
    size_t needed, cap;
    char *data;
    if (extra >= SIZE_MAX - sb->len) {
        return false;
    }
    needed = sb->len + extra + 1;
    if (needed <= sb->cap) {
        return true;
    }
    cap = sb->cap == 0 ? 32 : sb->cap;
    while (cap < needed) {
        if (cap > SIZE_MAX / 2) {
            cap = needed;
            break;
        }
        cap *= 2;
    }
    data = realloc(sb->data, cap);
    if (data == NULL) {
        return false;
    }
    sb->data = data;
    sb->cap = cap;
    sb->data[sb->len] = '\0';
    return true;
}

bool bw_sb_push_char(BwStrBuf *sb, char c)
{
    if (!bw_sb_reserve(sb, 1)) {
        return false;
    }
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
    return true;
}

bool bw_sb_append(BwStrBuf *sb, const void *data, size_t len)
{
    size_t offset = 0;
    bool aliased = false;
    /* 扩容前记录内部来源的偏移，支持缓冲区自追加。 */
    if (len != 0 && sb->data != NULL) {
        uintptr_t start = (uintptr_t)sb->data;
        uintptr_t source = (uintptr_t)data;
        if (source >= start && source - start < sb->cap) {
            offset = (size_t)(source - start);
            aliased = true;
        }
    }
    if (!bw_sb_reserve(sb, len)) {
        return false;
    }
    if (len != 0) {
        const void *source = aliased ? sb->data + offset : data;
        memmove(sb->data + sb->len, source, len);
    }
    sb->len += len;
    sb->data[sb->len] = '\0';
    return true;
}

bool bw_sb_append_cstr(BwStrBuf *sb, const char *s)
{
    return bw_sb_append(sb, s, strlen(s));
}

bool bw_sb_appendf(BwStrBuf *sb, const char *fmt, ...)
{
    va_list args, copy;
    int count, written;
    char *tmp;
    bool ok;
    va_start(args, fmt);
    va_copy(copy, args);
    count = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (count < 0 || (uintmax_t)count >= (uintmax_t)SIZE_MAX) {
        va_end(args);
        return false;
    }
    /* 中间缓冲避免格式字符串或参数引用 sb 时被 realloc 破坏。 */
    tmp = malloc((size_t)count + 1);
    if (tmp == NULL) {
        va_end(args);
        return false;
    }
    written = vsnprintf(tmp, (size_t)count + 1, fmt, args);
    va_end(args);
    ok = written == count && bw_sb_append(sb, tmp, (size_t)count);
    free(tmp);
    return ok;
}

char *bw_sb_detach(BwStrBuf *sb, size_t *out_len)
{
    char *data = sb->data;
    if (data == NULL) {
        data = malloc(1);
        if (data == NULL) {
            return NULL;
        }
        data[0] = '\0';
    }
    if (out_len != NULL) {
        *out_len = sb->len;
    }
    bw_sb_init(sb);
    return data;
}
