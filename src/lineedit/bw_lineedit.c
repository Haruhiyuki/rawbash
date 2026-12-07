#include "lineedit/bw_lineedit.h"
#include "lineedit/bw_complete.h"
#include "base/bw_utf8.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    char *line;
    size_t len;
} HistoryEntry;

struct BwHistory {
    HistoryEntry *entries;
    size_t len;
    size_t max_entries;
    size_t cap;
    size_t loaded;
};

size_t bw_history_parse_limit(const char *value, size_t fallback)
{
    size_t limit = 0;
    if (!value || !*value) return fallback;
    for (; *value; value++) {
        if (*value < '0' || *value > '9') return fallback;
        size_t digit = (size_t)(*value - '0');
        if (limit > (SIZE_MAX - digit) / 10) return fallback;
        limit = limit * 10 + digit;
    }
    return limit <= SIZE_MAX / sizeof(HistoryEntry) ? limit : fallback;
}

BwHistory *bw_history_create(size_t max_entries)
{
    if (max_entries > SIZE_MAX / sizeof(HistoryEntry)) return NULL;
    BwHistory *h = malloc(sizeof(*h));
    if (!h) return NULL;
    h->cap = max_entries < 16 ? max_entries : 16;
    h->entries = h->cap ? calloc(h->cap, sizeof(*h->entries)) : NULL;
    if (h->cap && !h->entries) {
        free(h);
        return NULL;
    }
    h->len = 0;
    h->loaded = 0;
    h->max_entries = max_entries;
    return h;
}

void bw_history_clear(BwHistory *h)
{
    if (!h) return;
    for (size_t i = 0; i < h->len; i++) free(h->entries[i].line);
    h->len = 0;
    h->loaded = 0;
}

void bw_history_destroy(BwHistory *h)
{
    if (!h) return;
    bw_history_clear(h);
    free(h->entries);
    free(h);
}

void bw_history_set_limit(BwHistory *h, size_t max_entries)
{
    if (!h || max_entries > SIZE_MAX / sizeof(HistoryEntry)) return;
    if (h->len > max_entries) {
        size_t drop = h->len - max_entries;
        for (size_t i = 0; i < drop; ++i) free(h->entries[i].line);
        memmove(h->entries, h->entries + drop, max_entries * sizeof(*h->entries));
        h->len = max_entries;
        h->loaded = h->loaded > drop ? h->loaded - drop : 0;
    }
    h->max_entries = max_entries;
}

bool bw_history_add(BwHistory *h, const char *line, size_t len)
{
    if (!h || (!line && len) || len == SIZE_MAX) return false;
    if (!h->max_entries) return true;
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
        if (h->loaded) h->loaded--;
        memmove(h->entries, h->entries + 1, h->len * sizeof(*h->entries));
    } else if (h->len == h->cap) {
        size_t cap = h->cap > h->max_entries / 2 ? h->max_entries : (h->cap ? h->cap * 2 : 1);
        HistoryEntry *entries = realloc(h->entries, cap * sizeof(*entries));
        if (!entries) { free(copy); return false; }
        h->entries = entries;
        h->cap = cap;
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

static bool history_read(BwHistory *h, const char *cwd, const char *path, bool *exists)
{
    BwStat st = {0};
    if (bw_pal_stat(cwd, path, true, &st) && !st.is_regular) return false;
    int err = 0;
    BwFd *fd = bw_fd_open_raw(cwd, path, BW_OPEN_READ, &err);
    *exists = fd != NULL;
    if (!fd) return err == ENOENT;
    if (!h->max_entries) { bw_fd_release(fd); return true; }
    BwStrBuf line = {0};
    char buf[4096];
    ptrdiff_t n = 0;
    bool ok = true;
    while (ok && (n = bw_fd_read(fd, buf, sizeof(buf), NULL)) > 0) {
        for (size_t i = 0; ok && i < (size_t)n; i++) {
            if (buf[i] == '\n') {
                size_t len = line.len;
                if (len && line.data[len - 1] == '\r') len--;
                ok = bw_history_add(h, line.data, len);
                bw_sb_clear(&line);
            } else {
                ok = bw_sb_push_char(&line, buf[i]);
            }
        }
    }
    if (ok && n == 0 && line.len) ok = bw_history_add(h, line.data, line.len);
    bw_sb_destroy(&line);
    bw_fd_release(fd);
    return ok && n == 0;
}

bool bw_history_load_file(BwHistory *h, const char *cwd, const char *path)
{
    if (!h || !path || !*path) return false;
    bool exists = false;
    bool ok = history_read(h, cwd, path, &exists);
    h->loaded = h->len;
    return ok;
}

static bool history_write(BwFd *fd, const char *line, size_t len)
{
    while (len) {
        ptrdiff_t n = bw_fd_write(fd, line, len, NULL);
        if (n <= 0) return false;
        line += n;
        len -= (size_t)n;
    }
    return true;
}

static bool history_merge_lines(BwHistory *h, const HistoryEntry *entry)
{
    size_t start = 0;
    for (size_t i = 0; i < entry->len; i++) {
        if (entry->line[i] != '\n') continue;
        size_t len = i - start;
        if (len && entry->line[i - 1] == '\r') len--;
        if (!bw_history_add(h, entry->line + start, len)) return false;
        start = i + 1;
    }
    return bw_history_add(h, entry->line + start, entry->len - start);
}

bool bw_history_save_file(BwHistory *h, const char *cwd, const char *path, size_t max_lines)
{
    if (!h || !path || !*path) return false;
    BwHistory *merged = bw_history_create(max_lines);
    BwStrBuf target = {0}, lock = {0}, tmpl = {0}, temp = {0};
    bool ok = false, locked = false, exists = false;
    if (!merged || !bw_pal_realpath(cwd, path, false, &target, NULL) ||
        !bw_sb_append_cstr(&lock, target.data) || !bw_sb_append_cstr(&lock, ".rawbash-lock") ||
        !bw_sb_append_cstr(&tmpl, target.data) || !bw_sb_append_cstr(&tmpl, ".XXXXXX")) goto done;
    /* 串行合并并原子替换；避免两个正常退出的会话相互覆盖。 */
    bool recovered = false;
    for (size_t i = 0; i < 100; i++) {
        int err = 0;
        locked = bw_pal_mkdir(cwd, lock.data, &err);
        if (locked || err != EEXIST) break;
        BwStat st = {0};
        time_t now = time(NULL);
        if (!recovered && now != (time_t)-1 &&
            bw_pal_stat(cwd, lock.data, false, &st) && st.is_dir && !st.is_symlink &&
            difftime(now, (time_t)st.mtime_sec) > 10.0) {
            recovered = true;
            if (bw_pal_rmdir(cwd, lock.data, NULL)) {
                locked = bw_pal_mkdir(cwd, lock.data, &err);
                if (locked || err != EEXIST) break;
            }
        }
        bw_pal_sleep_ms(10, NULL);
    }
    if (!locked || !history_read(merged, cwd, target.data, &exists)) goto done;
    for (size_t i = h->loaded; i < h->len; i++) {
        if (!history_merge_lines(merged, &h->entries[i])) goto done;
    }
    BwFd *fd = bw_pal_mktemp_open(cwd, tmpl.data, &temp, NULL);
    if (!fd) goto done;
    ok = true;
    for (size_t i = 0; ok && i < merged->len; i++) {
        const HistoryEntry *entry = &merged->entries[i];
        ok = history_write(fd, entry->line, entry->len) && history_write(fd, "\n", 1);
    }
    bw_fd_release(fd);
    if (ok) {
        ok = exists ? bw_pal_replace_file(cwd, target.data, temp.data, NULL, NULL) :
            bw_pal_rename(cwd, temp.data, target.data, false, NULL);
    }
    if (!ok) bw_pal_unlink(cwd, temp.data, false, NULL);
    else h->loaded = h->len;
done:
    if (locked) bw_pal_rmdir(cwd, lock.data, NULL);
    bw_sb_destroy(&target);
    bw_sb_destroy(&lock);
    bw_sb_destroy(&tmpl);
    bw_sb_destroy(&temp);
    bw_history_destroy(merged);
    return ok;
}

static bool is_separator(char c)
{
    return c == '/' || c == '\\';
}

static bool append_sanitized(BwStrBuf *out, const char *s, size_t len)
{
    for (size_t i = 0; i < len;) {
        uint32_t cp;
        size_t n = bw_utf8_decode(s + i, len - i, &cp);
        if (bw_wcwidth(cp) < 0 || cp < 0x20 || cp == 0x7f) {
            if (!bw_sb_push_char(out, '?')) return false;
        } else {
            if (!bw_sb_append(out, s + i, n)) return false;
        }
        i += n;
    }
    return true;
}

static bool append_basename(BwStrBuf *out, const char *cwd)
{
    size_t len = strlen(cwd);
    size_t end = len;
    while (end && is_separator(cwd[end - 1])) end--;
    /* 保留根目录表示，包括盘符根目录。 */
    if (!end || (end == 2 && cwd[1] == ':' && end < len)) {
        return append_sanitized(out, cwd, len);
    }
    size_t start = end;
    while (start && !is_separator(cwd[start - 1])) start--;
    return append_sanitized(out, cwd + start, end - start);
}

static bool append_workdir(BwStrBuf *out, const char *cwd, const char *home)
{
    if (!home || !*home) return append_sanitized(out, cwd, strlen(cwd));
    bool win = (isalpha((unsigned char)home[0]) && home[1] == ':') ||
        (home[0] == '\\' && home[1] == '\\');
    size_t n = strlen(home);
    while (n > 1 && (home[n - 1] == '/' || (win && home[n - 1] == '\\'))) n--;
    size_t i = 0;
    while (i < n && cwd[i]) {
        unsigned char a = (unsigned char)cwd[i], b = (unsigned char)home[i];
        if (win) {
            if (is_separator((char)a) && is_separator((char)b)) { i++; continue; }
            a = (unsigned char)tolower(a);
            b = (unsigned char)tolower(b);
        }
        if (a != b) break;
        i++;
    }
    if (i != n || (cwd[i] && cwd[i] != '/' && !(win && cwd[i] == '\\') &&
                   !(n == 1 && home[0] == '/'))) return append_sanitized(out, cwd, strlen(cwd));
    if (!bw_sb_push_char(out, '~')) return false;
    if ((cwd[i] == '/' || (win && cwd[i] == '\\')) && !cwd[i + 1]) return true;
    if (n == 1 && home[0] == '/' && cwd[i] && !bw_sb_push_char(out, '/')) return false;
    return append_sanitized(out, cwd + i, strlen(cwd + i));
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
            case 'w': ok = append_workdir(out, cwd, ctx->home); break;
            case 'W': ok = append_basename(out, cwd); break;
            case 'u': ok = append_sanitized(out, user, strlen(user)); break;
            case 'h': ok = append_sanitized(out, host, strcspn(host, ".")); break;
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

typedef bool (*KeyReader)(void *, BwKeyEvent *);
typedef int (*WidthReader)(const void *);
typedef struct { size_t row, col; } Position;
typedef struct {
    BwFd *fd;
    Position cursor;
    size_t width;
    bool painted;
} Display;

static bool emit(BwFd *fd, const char *s, size_t n)
{
    return !fd || !n || bw_fd_write(fd, s, n, NULL) == (ptrdiff_t)n;
}
static const char *data(const BwStrBuf *b) { return b->data ? b->data : ""; }
static bool copy_line(BwStrBuf *b, const char *s, size_t n)
{
    bw_sb_clear(b);
    return bw_sb_append(b, s, n);
}
static size_t prev_cp(const BwStrBuf *b, size_t pos)
{
    if (!pos) return 0;
    size_t start = pos - 1, scanned = 0;
    while (start && scanned < 3 && ((unsigned char)b->data[start] & 0xc0) == 0x80) {
        start--;
        scanned++;
    }
    uint32_t cp;
    size_t n = bw_utf8_decode(b->data + start, pos - start, &cp);
    return start + n == pos ? start : pos - 1;
}
static size_t next_cp(const BwStrBuf *b, size_t pos)
{
    if (pos < b->len) {
        uint32_t cp;
        pos += bw_utf8_decode(b->data + pos, b->len - pos, &cp);
    }
    return pos;
}
static bool word_at(const BwStrBuf *b, size_t pos)
{
    unsigned char c = (unsigned char)b->data[pos];
    return c >= 128 || isalnum(c);
}
static size_t word_left(const BwStrBuf *b, size_t p)
{
    while (p && !word_at(b, prev_cp(b, p))) p = prev_cp(b, p);
    while (p && word_at(b, prev_cp(b, p))) p = prev_cp(b, p);
    return p;
}
static size_t word_right(const BwStrBuf *b, size_t p)
{
    while (p < b->len && !word_at(b, p)) p = next_cp(b, p);
    while (p < b->len && word_at(b, p)) p = next_cp(b, p);
    return p;
}
static size_t kill_word_left(const BwStrBuf *b, size_t p)
{
    /* Readline unix-word-rubout 以空白为词边界。 */
    while (p && isspace((unsigned char)b->data[prev_cp(b, p)])) p = prev_cp(b, p);
    while (p && !isspace((unsigned char)b->data[prev_cp(b, p)])) p = prev_cp(b, p);
    return p;
}
static void erase(BwStrBuf *b, size_t start, size_t end)
{
    if (start == end) return;
    memmove(b->data + start, b->data + end, b->len - end + 1);
    b->len -= end - start;
}
static bool insert_cp(BwStrBuf *b, size_t *p, uint32_t cp)
{
    if (bw_wcwidth(cp) < 0 || cp == 0) return true;
    char bytes[4];
    size_t n = bw_utf8_encode(cp, bytes);
    if (!bw_sb_reserve(b, n)) return false;
    memmove(b->data + *p + n, b->data + *p, b->len - *p + 1);
    memcpy(b->data + *p, bytes, n);
    *p += n; b->len += n;
    return true;
}
static void transpose(BwStrBuf *b, size_t *p)
{
    if (!*p || !b->len) return;
    size_t mid = *p == b->len ? prev_cp(b, *p) : *p;
    if (!mid) return;
    size_t start = prev_cp(b, mid), end = next_cp(b, mid);
    char tmp[4];
    size_t n = mid - start;
    if (!n || n > sizeof(tmp) || end <= mid || end > b->len) return;
    memcpy(tmp, b->data + start, n);
    memmove(b->data + start, b->data + mid, end - mid);
    memcpy(b->data + start + end - mid, tmp, n);
    *p = end;
}

static bool reposition(BwStrBuf *b, Position from, Position to)
{
    if (!bw_sb_push_char(b, '\r')) return false;
    if (from.row > to.row && !bw_sb_appendf(b, "\x1b[%zuA", from.row - to.row)) return false;
    if (to.row > from.row && !bw_sb_appendf(b, "\x1b[%zuB", to.row - from.row)) return false;
    return !to.col || bw_sb_appendf(b, "\x1b[%zuC", to.col);
}
static bool clear_display(Display *d, BwStrBuf *b)
{
    return (!d->painted || reposition(b, d->cursor, (Position){0, 0})) &&
        bw_sb_append_cstr(b, "\r\x1b[J");
}
/* 显式处理折行（包括末列和宽字符跨行），避免终端延迟折行状态。 */
static bool newline(BwStrBuf *b, Position *p)
{
    p->row++; p->col = 0;
    return bw_sb_append_cstr(b, "\r\n");
}
static bool paint_text(BwStrBuf *b, Position *p, size_t width, const char *s,
                       size_t len, bool ansi, size_t cursor, Position *at)
{
    for (size_t i = 0; i < len;) {
        if (i == cursor && at) *at = *p;
        if (ansi && s[i] == '\x1b' && i + 1 < len && s[i+1] == '[') {
            size_t end = i + 2;
            while (end < len && ((unsigned char)s[end] < 0x40 || (unsigned char)s[end] > 0x7e)) end++;
            if (end < len) {
                if (!bw_sb_append(b, s + i, end - i + 1)) return false;
                i = end + 1; continue;
            }
        }
        uint32_t cp;
        size_t n = bw_utf8_decode(s + i, len - i, &cp);
        int w = bw_wcwidth(cp);
        if (cp == '\n') {
            if (!newline(b, p)) return false;
        } else if (cp == '\r' && ansi) {
            if (!bw_sb_push_char(b, '\r')) return false;
            p->col = 0;
        } else {
            /* 历史中的控制字符以可见占位符显示，不解释为终端命令。 */
            if (w < 0) w = 1;
            if (p->col + (size_t)w > width && !newline(b, p)) return false;
            if (i == cursor && at) *at = *p;
            if (bw_wcwidth(cp) < 0) {
                if (!bw_sb_push_char(b, '?')) return false;
            } else if (!bw_sb_append(b, s + i, n)) return false;
            p->col += (size_t)w;
            if (p->col >= width && !newline(b, p)) return false;
        }
        i += n;
    }
    if (cursor == len && at) *at = *p;
    return true;
}
static bool draw(Display *d, const char *prompt, const BwStrBuf *line, size_t cursor,
                 const BwStrBuf *search, bool search_failed, const BwStrBuf *listing,
                 bool clear_screen, bool accepted)
{
    if (!d->fd) return true;
    BwStrBuf b = {0};
    Position p = {0, 0}, at = {0, 0};
    bool ok = false;
    if (clear_screen) {
        if (!bw_sb_append_cstr(&b, "\x1b[2J\x1b[H")) goto done;
    } else if (d->painted && !clear_display(d, &b)) goto done;
    if (listing && listing->len) {
        if (!paint_text(&b, &p, d->width, prompt, strlen(prompt), true, 0, NULL) ||
            !paint_text(&b, &p, d->width, data(line), line->len, false, 0, NULL) ||
            !newline(&b, &p) || !bw_sb_append(&b, listing->data, listing->len)) goto done;
        p = (Position){0, 0};
    }
    if (search) {
        const char *label = search_failed ? "(failed reverse-i-search)'" : "(reverse-i-search)'";
        if (!paint_text(&b, &p, d->width, label, strlen(label), false, 0, NULL) ||
            !paint_text(&b, &p, d->width, data(search), search->len, false, 0, NULL) ||
            !paint_text(&b, &p, d->width, "': ", 3, false, 0, NULL)) goto done;
    } else if (!paint_text(&b, &p, d->width, prompt, strlen(prompt), true, 0, NULL)) goto done;
    if (!paint_text(&b, &p, d->width, data(line), line->len, false, cursor, &at)) goto done;
    if (accepted) {
        if (!newline(&b, &p)) goto done;
        d->painted = false;
    } else {
        if (!reposition(&b, p, at)) goto done;
        d->cursor = at; d->painted = true;
    }
    ok = emit(d->fd, data(&b), b.len);
done:
    bw_sb_destroy(&b);
    return ok;
}

static bool history_load(const BwHistory *h, size_t i, BwStrBuf *line, size_t *cursor)
{
    size_t n;
    const char *s = bw_history_get(h, i, &n);
    if (!s || !copy_line(line, s, n)) return false;
    *cursor = line->len;
    return true;
}
static int search_history(const BwHistory *h, const BwStrBuf *query, size_t start,
                          size_t *match, BwStrBuf *line, size_t *cursor)
{
    while (start) {
        size_t i = --start, n;
        const char *s = bw_history_get(h, i, &n);
        if (s && strstr(s, data(query))) {
            if (!copy_line(line, s, n)) return -1;
            *cursor = line->len; *match = i;
            return 1;
        }
    }
    return 0;
}

static BwLineStatus run(KeyReader reader, void *reader_ctx, WidthReader width_reader,
                         BwFd *fd_out, const char *prompt, BwHistory *hist,
                         const BwLineEditOpts *opts, BwStrBuf *line)
{
    bw_sb_clear(line);
    if (!prompt) prompt = "";
    size_t cursor = 0, history_len = bw_history_len(hist), history_pos = history_len;
    size_t draft_cursor = 0, original_cursor = 0, query_cursor = 0, match = history_len;
    BwStrBuf draft = {0}, original = {0}, query = {0}, listing = {0};
    bool searching = false, search_failed = false, tab = false;
    BwLineStatus status = BW_LINE_ERROR;
    int width = width_reader ? width_reader(reader_ctx) : 80;
    Display display = {fd_out, {0, 0}, (size_t)(width > 1 ? width : 80), false};
    if (!draw(&display, prompt, line, cursor, NULL, false, NULL, false, false)) goto done;
    for (;;) {
        BwKeyEvent key;
        if (!reader(reader_ctx, &key)) goto done;
        bool previous_tab = tab;
        tab = key.kind == BW_KEY_TAB;
        bw_sb_clear(&listing);
        bool clear_screen = false;
        if (searching) {
            if (key.kind == BW_KEY_CHAR || key.kind == BW_KEY_BACKSPACE || key.kind == BW_KEY_CTRL_H ||
                key.kind == BW_KEY_CTRL_R) {
                size_t start = history_len;
                if (key.kind == BW_KEY_CHAR) {
                    if (!search_failed && match < history_len) start = match + 1;
                    if (!insert_cp(&query, &query_cursor, key.cp)) goto done;
                } else if (key.kind == BW_KEY_CTRL_R) {
                    start = search_failed ? 0 : match;
                } else if (query_cursor) {
                    query_cursor = prev_cp(&query, query_cursor);
                    erase(&query, query_cursor, query.len);
                }
                int found = search_history(hist, &query, start, &match, line, &cursor);
                if (found < 0) goto done;
                search_failed = found == 0;
                goto redraw;
            }
            searching = false;
            search_failed = false;
            if (key.kind == BW_KEY_CTRL_G || key.kind == BW_KEY_CTRL_C) {
                if (!copy_line(line, data(&original), original.len)) goto done;
                cursor = original_cursor;
                goto redraw;
            }
            if (key.kind == BW_KEY_ESC || key.kind == BW_KEY_LEFT || key.kind == BW_KEY_RIGHT)
                goto redraw;
        }
        switch (key.kind) {
        case BW_KEY_CHAR:
            if (!insert_cp(line, &cursor, key.cp)) goto done;
            break;
        case BW_KEY_LEFT: case BW_KEY_CTRL_B: cursor = prev_cp(line, cursor); break;
        case BW_KEY_RIGHT: case BW_KEY_CTRL_F: cursor = next_cp(line, cursor); break;
        case BW_KEY_HOME: case BW_KEY_CTRL_A: cursor = 0; break;
        case BW_KEY_END: case BW_KEY_CTRL_E: cursor = line->len; break;
        case BW_KEY_ALT_B: case BW_KEY_CTRL_LEFT: cursor = word_left(line, cursor); break;
        case BW_KEY_ALT_F: case BW_KEY_CTRL_RIGHT: cursor = word_right(line, cursor); break;
        case BW_KEY_BACKSPACE: case BW_KEY_CTRL_H: {
            size_t p = prev_cp(line, cursor);
            erase(line, p, cursor); cursor = p; break;
        }
        case BW_KEY_CTRL_D:
            if (!line->len) { status = BW_LINE_EOF; goto done; }
            /* 非空时与 Delete 一致。 */
            erase(line, cursor, next_cp(line, cursor)); break;
        case BW_KEY_DELETE: erase(line, cursor, next_cp(line, cursor)); break;
        case BW_KEY_CTRL_K: erase(line, cursor, line->len); break;
        case BW_KEY_CTRL_U: erase(line, 0, cursor); cursor = 0; break;
        case BW_KEY_CTRL_W: {
            size_t p = kill_word_left(line, cursor);
            erase(line, p, cursor); cursor = p; break;
        }
        case BW_KEY_CTRL_T: transpose(line, &cursor); break;
        case BW_KEY_CTRL_L: clear_screen = true; break;
        case BW_KEY_UP: case BW_KEY_CTRL_P:
            if (history_pos) {
                if (history_pos == history_len) {
                    if (!copy_line(&draft, data(line), line->len)) goto done;
                    draft_cursor = cursor;
                }
                if (!history_load(hist, --history_pos, line, &cursor)) goto done;
            }
            break;
        case BW_KEY_DOWN: case BW_KEY_CTRL_N:
            if (history_pos < history_len) {
                if (++history_pos == history_len) {
                    if (!copy_line(line, data(&draft), draft.len)) goto done;
                    cursor = draft_cursor;
                } else if (!history_load(hist, history_pos, line, &cursor)) goto done;
            }
            break;
        case BW_KEY_CTRL_R: {
            if (!copy_line(&original, data(line), line->len)) goto done;
            original_cursor = cursor;
            bw_sb_clear(&query); query_cursor = 0;
            match = history_len;
            searching = true;
            int found = search_history(hist, &query, history_len, &match, line, &cursor);
            if (found < 0) goto done;
            search_failed = found == 0;
            break;
        }
        case BW_KEY_TAB:
            if (!bw_complete_apply(line, &cursor, opts, previous_tab, (int)display.width, &listing)) goto done;
            break;
        case BW_KEY_ENTER:
            if (!draw(&display, prompt, line, line->len, NULL, false, NULL, false, true)) goto done;
            status = BW_LINE_OK; goto done;
        case BW_KEY_CTRL_C:
            bw_sb_clear(line);
            if (!draw(&display, prompt, line, 0, NULL, false, NULL, false, false) ||
                !emit(fd_out, "^C", 2)) goto done;
            status = BW_LINE_INTERRUPTED; goto done;
        case BW_KEY_INTERRUPTED: status = BW_LINE_INTERRUPTED; goto done;
        case BW_KEY_EOF: status = line->len ? BW_LINE_OK : BW_LINE_EOF; goto done;
        case BW_KEY_ERROR: goto done;
        default: break;
        }
redraw:
        if (width_reader) {
            width = width_reader(reader_ctx);
            if (width > 1) display.width = (size_t)width;
        }
        if (!draw(&display, prompt, line, cursor, searching ? &query : NULL, search_failed,
                  &listing, clear_screen, false)) goto done;
    }
done:
    bw_sb_destroy(&draft); bw_sb_destroy(&original); bw_sb_destroy(&query); bw_sb_destroy(&listing);
    if (status == BW_LINE_OK && !bw_sb_reserve(line, 0)) status = BW_LINE_ERROR;
    if (status != BW_LINE_OK) bw_sb_clear(line);
    return status;
}
typedef struct { const BwKeyEvent *keys; size_t count, pos; } KeySequence;
static bool sequence_key(void *ctx, BwKeyEvent *out)
{
    KeySequence *s = ctx;
    *out = s->pos < s->count ? s->keys[s->pos++] : (BwKeyEvent){BW_KEY_EOF, 0};
    return true;
}
BwLineStatus bw_lineedit_run_keys(const BwKeyEvent *keys, size_t key_count, BwFd *fd_out,
                                 const char *prompt, BwHistory *hist,
                                 const BwLineEditOpts *opts, BwStrBuf *out_line)
{
    if (!out_line || (!keys && key_count)) return BW_LINE_ERROR;
    KeySequence s = {keys, key_count, 0};
    BwLineStatus status = run(sequence_key, &s, NULL, fd_out, prompt, hist, opts, out_line);
    if (status == BW_LINE_OK && hist && !(opts && opts->no_history_add) &&
        !bw_history_add(hist, out_line->data, out_line->len)) {
        bw_sb_clear(out_line);
        status = BW_LINE_ERROR;
    }
    return status;
}

static bool console_key(void *ctx, BwKeyEvent *out) { return bw_console_read_key(ctx, out); }
static int console_width(const void *ctx) { return bw_console_width(ctx); }

BwLineStatus bw_lineedit_read_ex(BwConsole *console, BwFd *fd_in, BwFd *fd_out,
                                const char *prompt, BwHistory *hist,
                                BwCancelToken *cancel, const BwLineEditOpts *opts,
                                BwStrBuf *out_line)
{
    if (!out_line) return BW_LINE_ERROR;
    bw_sb_clear(out_line);
    if (bw_cancel_is_set(cancel)) return BW_LINE_INTERRUPTED;
    if (!fd_in) return BW_LINE_ERROR;

    if (cancel && !bw_cancel_register_thread(cancel)) return BW_LINE_ERROR;
    bool interactive = console && bw_fd_is_tty(fd_in);
    BwLineStatus status;
    if (interactive && fd_out && bw_fd_is_tty(fd_out)) {
        status = run(console_key, console, console_width, fd_out, prompt, hist, opts, out_line);
    } else if (interactive) {
        /* 输出重定向时保留传统行读取，不向文件写入 ANSI 序列。 */
        if (prompt && *prompt && (!fd_out || !emit(fd_out, prompt, strlen(prompt)))) status = BW_LINE_ERROR;
        else {
            ptrdiff_t n = bw_console_read_line_utf8(console, out_line);
            status = n == -2 ? BW_LINE_INTERRUPTED : n < 0 ? BW_LINE_ERROR :
                     n ? BW_LINE_OK : BW_LINE_EOF;
        }
    } else status = read_stream(fd_in, out_line);
    if (cancel) bw_cancel_unregister_thread(cancel);
    if (bw_cancel_is_set(cancel)) status = BW_LINE_INTERRUPTED;
    if (status == BW_LINE_OK) {
        if (!(interactive && fd_out && bw_fd_is_tty(fd_out))) strip_newline(out_line);
        if (!bw_sb_reserve(out_line, 0) ||
            (interactive && hist && !(opts && opts->no_history_add) &&
             !bw_history_add(hist, out_line->data, out_line->len)))
            status = BW_LINE_ERROR;
    }
    if (status != BW_LINE_OK) bw_sb_clear(out_line);
    return status;
}
BwLineStatus bw_lineedit_read(BwConsole *console, BwFd *fd_in, BwFd *fd_out,
                             const char *prompt, BwHistory *hist,
                             BwCancelToken *cancel, BwStrBuf *out_line)
{
    return bw_lineedit_read_ex(console, fd_in, fd_out, prompt, hist, cancel, NULL, out_line);
}
