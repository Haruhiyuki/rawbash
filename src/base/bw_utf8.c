#include "base/bw_utf8.h"

#include <stdlib.h>

#define BW_REPLACEMENT 0xfffdu

static bool is_scalar(uint32_t cp)
{
    return cp <= 0x10ffffu && !(cp >= 0xd800u && cp <= 0xdfffu);
}

size_t bw_utf8_bom_size(const char *s, size_t len)
{
    if (!s || len < 3) {
        return 0;
    }
    return ((unsigned char)s[0] == 0xefu &&
            (unsigned char)s[1] == 0xbbu &&
            (unsigned char)s[2] == 0xbfu) ? 3u : 0u;
}

size_t bw_utf8_decode(const char *s, size_t len, uint32_t *out_cp)
{
    unsigned char first;
    uint32_t cp, minimum;
    size_t count;
    *out_cp = BW_REPLACEMENT;
    if (len == 0) {
        return 0;
    }
    first = (unsigned char)s[0];
    if (first < 0x80u) {
        *out_cp = first;
        return 1;
    }
    if (first >= 0xc2u && first <= 0xdfu) {
        cp = first & 0x1fu;
        count = 2;
        minimum = 0x80u;
    } else if (first >= 0xe0u && first <= 0xefu) {
        cp = first & 0x0fu;
        count = 3;
        minimum = 0x800u;
    } else if (first >= 0xf0u && first <= 0xf4u) {
        cp = first & 0x07u;
        count = 4;
        minimum = 0x10000u;
    } else {
        return 1;
    }
    if (len < count) {
        return 1;
    }
    for (size_t i = 1; i < count; ++i) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0xc0u) != 0x80u) {
            return 1;
        }
        cp = (cp << 6) | (c & 0x3fu);
    }
    if (cp < minimum || !is_scalar(cp)) {
        return 1;
    }
    *out_cp = cp;
    return count;
}

size_t bw_utf8_encode(uint32_t cp, char out[4])
{
    if (!is_scalar(cp)) {
        cp = BW_REPLACEMENT;
    }
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xc0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xe0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3fu));
        out[2] = (char)(0x80u | (cp & 0x3fu));
        return 3;
    }
    out[0] = (char)(0xf0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3fu));
    out[3] = (char)(0x80u | (cp & 0x3fu));
    return 4;
}

bool bw_utf8_to_utf16(const char *src, size_t src_len, uint16_t **out_buf, size_t *out_len)
{
    size_t pos = 0, used = 0;
    uint16_t *buf;
    /* 每个输入字节最多产生一个 UTF-16 码元。 */
    if (src_len >= SIZE_MAX / sizeof(*buf)) {
        return false;
    }
    buf = malloc((src_len + 1) * sizeof(*buf));
    if (buf == NULL) {
        return false;
    }
    while (pos < src_len) {
        uint32_t cp;
        pos += bw_utf8_decode(src + pos, src_len - pos, &cp);
        if (cp < 0x10000u) {
            buf[used++] = (uint16_t)cp;
        } else {
            cp -= 0x10000u;
            buf[used++] = (uint16_t)(0xd800u | (cp >> 10));
            buf[used++] = (uint16_t)(0xdc00u | (cp & 0x3ffu));
        }
    }
    buf[used] = 0;
    *out_buf = buf;
    if (out_len != NULL) {
        *out_len = used;
    }
    return true;
}

bool bw_utf16_to_utf8(const uint16_t *src, size_t src_len, BwStrBuf *out)
{
    /* 每个码元最多贡献三字节；先预留，避免分配失败导致部分追加。 */
    if (src_len > SIZE_MAX / 3 || !bw_sb_reserve(out, src_len * 3)) {
        return false;
    }
    for (size_t i = 0; i < src_len; ++i) {
        uint32_t cp = src[i];
        char bytes[4];
        size_t count;
        if (cp >= 0xd800u && cp <= 0xdbffu && i + 1 < src_len &&
            src[i + 1] >= 0xdc00u && src[i + 1] <= 0xdfffu) {
            cp = 0x10000u + ((cp - 0xd800u) << 10) + (src[++i] - 0xdc00u);
        }
        count = bw_utf8_encode(cp, bytes);
        if (!bw_sb_append(out, bytes, count)) {
            return false;
        }
    }
    return true;
}

int bw_wcwidth(uint32_t cp)
{
    if (cp == 0) {
        return 0;
    }
    if (cp < 0x20u || (cp >= 0x7fu && cp < 0xa0u) || !is_scalar(cp)) {
        return -1;
    }
    /* 常见组合标记、零宽格式字符及变体选择符。 */
    if ((cp >= 0x0300u && cp <= 0x036fu) ||
        (cp >= 0x0483u && cp <= 0x0489u) ||
        (cp >= 0x0591u && cp <= 0x05bdu) || cp == 0x05bfu ||
        (cp >= 0x05c1u && cp <= 0x05c2u) ||
        (cp >= 0x05c4u && cp <= 0x05c5u) || cp == 0x05c7u ||
        (cp >= 0x0610u && cp <= 0x061au) ||
        (cp >= 0x064bu && cp <= 0x065fu) || cp == 0x0670u ||
        (cp >= 0x1160u && cp <= 0x11ffu) ||
        (cp >= 0x1ab0u && cp <= 0x1affu) ||
        (cp >= 0x1dc0u && cp <= 0x1dffu) ||
        (cp >= 0x200bu && cp <= 0x200fu) ||
        (cp >= 0x202au && cp <= 0x202eu) ||
        (cp >= 0x2060u && cp <= 0x206fu) ||
        (cp >= 0x20d0u && cp <= 0x20ffu) ||
        (cp >= 0x302au && cp <= 0x302fu) ||
        (cp >= 0x3099u && cp <= 0x309au) ||
        (cp >= 0xfe00u && cp <= 0xfe0fu) ||
        (cp >= 0xfe20u && cp <= 0xfe2fu) || cp == 0xfeffu ||
        (cp >= 0x1f3fbu && cp <= 0x1f3ffu) ||
        (cp >= 0xe0100u && cp <= 0xe01efu)) {
        return 0;
    }
    /* 常用东亚宽字符及 Emoji；不进行字素簇布局。 */
    if ((cp >= 0x1100u && cp <= 0x115fu) ||
        cp == 0x2329u || cp == 0x232au ||
        (cp >= 0x2e80u && cp <= 0xa4cfu && cp != 0x303fu) ||
        (cp >= 0xac00u && cp <= 0xd7a3u) ||
        (cp >= 0xf900u && cp <= 0xfaffu) ||
        (cp >= 0xfe10u && cp <= 0xfe19u) ||
        (cp >= 0xfe30u && cp <= 0xfe6fu) ||
        (cp >= 0xff01u && cp <= 0xff60u) ||
        (cp >= 0xffe0u && cp <= 0xffe6u) ||
        (cp >= 0x1f300u && cp <= 0x1faffu) ||
        (cp >= 0x20000u && cp <= 0x3fffdu)) {
        return 2;
    }
    return 1;
}
