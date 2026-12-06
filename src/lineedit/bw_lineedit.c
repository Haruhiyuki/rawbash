#include "lineedit/bw_lineedit.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *line;
    size_t len;
} HistoryEntry;

struct BwHistory {
    HistoryEntry *entries;
    size_t len;
    size_t max_entries;
};

BwHistory *bw_history_create(size_t max_entries)
{
    if (!max_entries) max_entries = 500;
    if (max_entries > SIZE_MAX / sizeof(HistoryEntry)) return NULL;
    BwHistory *h = malloc(sizeof(*h));
    if (!h) return NULL;
    h->entries = calloc(max_entries, sizeof(*h->entries));
    if (!h->entries) {
        free(h);
        return NULL;
    }
    h->len = 0;
    h->max_entries = max_entries;
    return h;
}

void bw_history_clear(BwHistory *h)
{
    if (!h) return;
    for (size_t i = 0; i < h->len; i++) free(h->entries[i].line);
    h->len = 0;
}

void bw_history_destroy(BwHistory *h)
{
    if (!h) return;
    bw_history_clear(h);
    free(h->entries);
    free(h);
}

bool bw_history_add(BwHistory *h, const char *line, size_t len)
{
    if (!h || (!line && len) || len == SIZE_MAX) return false;
    size_t i = 0;
    while (i < len && isspace((unsigned char)line[i])) i++;
    if (i == len) return true;
    if (h->len) {
        const HistoryEntry *last = &h->entries[h->len - 1];
        if (last->len == len && !memcmp(last->line, line, len)) return true;
    }
    char *copy = malloc(len + 1);
    if (!copy) return false;
    memcpy(copy, line, len);
    copy[len] = '\0';
    if (h->len == h->max_entries) {
        free(h->entries[0].line);
        h->len--;
        memmove(h->entries, h->entries + 1, h->len * sizeof(*h->entries));
    }
    h->entries[h->len++] = (HistoryEntry){copy, len};
    return true;
}

size_t bw_history_len(const BwHistory *h)
{
    return h ? h->len : 0;
}

const char *bw_history_get(const BwHistory *h, size_t index, size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!h || index >= h->len) return NULL;
    if (out_len) *out_len = h->entries[index].len;
    return h->entries[index].line;
}

static bool is_separator(char c)
{
    return c == '/' || c == '\\';
}

static bool append_basename(BwStrBuf *out, const char *cwd)
{
    size_t len = strlen(cwd);
    size_t end = len;
    while (end && is_separator(cwd[end - 1])) end--;
    /* 保留根目录表示，包括盘符根目录。 */
    if (!end || (end == 2 && cwd[1] == ':' && end < len)) {
        return bw_sb_append(out, cwd, len);
    }
    size_t start = end;
    while (start && !is_separator(cwd[start - 1])) start--;
    return bw_sb_append(out, cwd + start, end - start);
}

bool bw_prompt_render(const char *ps_fmt, const BwPromptCtx *ctx, BwStrBuf *out)
{
    if (!out) return false;
    bw_sb_clear(out);
    if (!ps_fmt || !ctx) return false;
    const char *cwd = ctx->cwd ? ctx->cwd : "";
    const char *user = ctx->user ? ctx->user : "";
    const char *host = ctx->host ? ctx->host : "";
    for (const char *p = ps_fmt; *p; p++) {
        bool ok;
        if (*p != '\\' || !p[1]) {
            ok = bw_sb_push_char(out, *p);
        } else {
            switch (*++p) {
            case 'w': ok = bw_sb_append_cstr(out, cwd); break;
            case 'W': ok = append_basename(out, cwd); break;
            case 'u': ok = bw_sb_append_cstr(out, user); break;
            case 'h': ok = bw_sb_append(out, host, strcspn(host, ".")); break;
            case '$': ok = bw_sb_push_char(out, '$'); break;
            case 'n': ok = bw_sb_push_char(out, '\n'); break;
            case '\\': ok = bw_sb_push_char(out, '\\'); break;
            case '[':
            case ']': ok = true; break;
            default: ok = bw_sb_append(out, p - 1, 2); break;
            }
        }
        if (!ok) {
            bw_sb_clear(out);
            return false;
        }
    }
    return bw_sb_reserve(out, 0);
}

static BwLineStatus read_stream(BwFd *fd, BwStrBuf *out)
{
    /* FD 没有回推接口；按单字节块读取，避免吞掉换行后的下一条命令。 */
    for (;;) {
        char ch;
        ptrdiff_t n = bw_fd_read(fd, &ch, 1, NULL);
        if (n == -2) return BW_LINE_INTERRUPTED;
        if (n < 0) return BW_LINE_ERROR;
        if (!n) return out->len ? BW_LINE_OK : BW_LINE_EOF;
        if (!bw_sb_push_char(out, ch)) return BW_LINE_ERROR;
        if (ch == '\n') return BW_LINE_OK;
    }
}

static void strip_newline(BwStrBuf *out)
{
    if (out->len && out->data[out->len - 1] == '\n') {
        out->len--;
        if (out->len && out->data[out->len - 1] == '\r') out->len--;
        out->data[out->len] = '\0';
    }
}

BwLineStatus bw_lineedit_read(BwConsole *console, BwFd *fd_in, BwFd *fd_out,
                             const char *prompt, BwHistory *hist,
                             BwCancelToken *cancel, BwStrBuf *out_line)
{
    if (!out_line) return BW_LINE_ERROR;
    bw_sb_clear(out_line);
    if (bw_cancel_is_set(cancel)) return BW_LINE_INTERRUPTED;
    if (!fd_in) return BW_LINE_ERROR;

    /* 在阻塞 I/O 前注册，退出时只注销本次注册，令牌由主循环管理。 */
    if (cancel && !bw_cancel_register_thread(cancel)) return BW_LINE_ERROR;
    bool interactive = console && bw_fd_is_tty(fd_in);
    BwLineStatus status;
    if (interactive) {
        size_t len = prompt ? strlen(prompt) : 0;
        if (len && (!fd_out || bw_fd_write(fd_out, prompt, len, NULL) != (ptrdiff_t)len)) {
            status = BW_LINE_ERROR;
        } else {
            ptrdiff_t n = bw_console_read_line_utf8(console, out_line);
            if (n == -2) status = BW_LINE_INTERRUPTED;
            else if (n < 0) status = BW_LINE_ERROR;
            else status = n ? BW_LINE_OK : BW_LINE_EOF;
        }
    } else {
        status = read_stream(fd_in, out_line);
    }
    if (cancel) bw_cancel_unregister_thread(cancel);
    if (bw_cancel_is_set(cancel)) status = BW_LINE_INTERRUPTED;
    if (status == BW_LINE_OK) {
        strip_newline(out_line);
        if (!bw_sb_reserve(out_line, 0) ||
            (interactive && hist && !bw_history_add(hist, out_line->data, out_line->len))) {
            status = BW_LINE_ERROR;
        }
    }
    if (status != BW_LINE_OK) bw_sb_clear(out_line);
    return status;
}
