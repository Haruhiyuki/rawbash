#include "lineedit/bw_complete.h"
#include "base/bw_utf8.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *text; bool dir; } Candidate;
typedef struct {
    Candidate *items;
    size_t len, cap;
    const char *prefix;
    size_t prefix_len, var_marker;
    bool failed, icase;
} Candidates;

static const char *str(const BwStrBuf *b) { return b->data ? b->data : ""; }
static unsigned char fold_ascii(unsigned char ch)
{
    return ch >= 'A' && ch <= 'Z' ? (unsigned char)(ch + ('a' - 'A')) : ch;
}
static bool char_matches(unsigned char a, unsigned char b, bool icase)
{
    return icase ? fold_ascii(a) == fold_ascii(b) : a == b;
}
static bool prefix_matches(const char *text, const char *prefix, size_t len, bool icase)
{
    for (size_t i = 0; i < len; i++) {
        if (!text[i] || !char_matches(text[i], prefix[i], icase)) return false;
    }
    return true;
}
static size_t common_prefix_len(const char *a, const char *b, bool icase)
{
    size_t n = 0;
    while (a[n] && b[n] && char_matches(a[n], b[n], icase)) n++;
    return n;
}
static bool valid_var_name(const char *s, size_t n)
{
    if (!n || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (size_t i = 1; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (!(isalnum(ch) || ch == '_')) return false;
    }
    return true;
}
static bool add(const char *text, bool dir, void *ud)
{
    Candidates *c = ud;
    if (c->failed) return false;
    if (!text) return true;
    BwStrBuf normalized = {0};
    if (c->var_marker) {
        const char *name = text;
        if (*name == '$') name++;
        bool braced = *name == '{';
        if (braced) name++;
        size_t n = strlen(name);
        if (braced && n && name[n-1] == '}') n--;
        if (!valid_var_name(name, n)) return true;
        if (!bw_sb_append(&normalized, c->prefix, c->var_marker) ||
            !bw_sb_append(&normalized, name, n)) goto fail;
        text = normalized.data;
    }
    /* 不把目录项中的控制码当作终端命令或 shell 行编辑按键。 */
    for (size_t i = 0, n = strlen(text); i < n;) {
        uint32_t cp;
        i += bw_utf8_decode(text + i, n - i, &cp);
        if (bw_wcwidth(cp) < 0 && cp != '\t') {
            bw_sb_destroy(&normalized);
            return true;
        }
    }
    if (!prefix_matches(text, c->prefix, c->prefix_len, c->icase)) {
        bw_sb_destroy(&normalized);
        return true;
    }
    if (c->len == c->cap) {
        if (c->cap > SIZE_MAX / 2 / sizeof(Candidate)) goto fail;
        size_t cap = c->cap ? c->cap * 2 : 16;
        Candidate *p = realloc(c->items, cap * sizeof(*p));
        if (!p) goto fail;
        c->items = p; c->cap = cap;
    }
    size_t n = strlen(text);
    char *copy = malloc(n + 1);
    if (!copy) goto fail;
    memcpy(copy, text, n + 1);
    c->items[c->len++] = (Candidate){copy, dir};
    bw_sb_destroy(&normalized);
    return true;
fail:
    bw_sb_destroy(&normalized);
    c->failed = true;
    return false;
}
static int compare(const void *a, const void *b)
{
    return strcmp(((const Candidate *)a)->text, ((const Candidate *)b)->text);
}
typedef struct { Candidates *c; const char *cwd; size_t dir_len, seen; } PathSearch;
static bool path_entry(const char *name, bool dir, void *ud)
{
    PathSearch *p = ud;
    if (++p->seen > 2048) return false;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return true;
    if (name[0] == '.' && p->c->prefix[p->dir_len] != '.') return true;
    if (!prefix_matches(name, p->c->prefix + p->dir_len,
                        p->c->prefix_len - p->dir_len, p->c->icase)) return true;
    BwStrBuf full = {0};
    bool ok = bw_sb_append(&full, p->c->prefix, p->dir_len) && bw_sb_append_cstr(&full, name);
    if (ok) {
        if (!dir) {
            BwStat st;
            if (bw_pal_stat(p->cwd, full.data, true, &st)) dir = st.is_dir;
        }
        ok = add(full.data, dir, p->c);
    }
    if (!ok) p->c->failed = true;
    bw_sb_destroy(&full);
    return ok;
}
static void default_path(Candidates *c, const BwLineEditOpts *opts)
{
    size_t n = c->prefix_len;
    while (n && c->prefix[n-1] != '/' &&
           !(opts && opts->backslash_is_sep && c->prefix[n-1] == '\\')) n--;
    BwStrBuf cwd = {0}, dir = {0};
    const char *base = opts ? opts->cwd : NULL;
    if (!base && bw_pal_getcwd(&cwd)) base = cwd.data;
    if (base) {
        if (n ? bw_sb_append(&dir, c->prefix, n) : bw_sb_append_cstr(&dir, "."))
            (void)bw_pal_readdir(base, dir.data, path_entry, &(PathSearch){c, base, n, 0});
        else c->failed = true;
    }
    bw_sb_destroy(&dir); bw_sb_destroy(&cwd);
}

static bool separator(char c) { return c && strchr("|&;(", c) != NULL; }
static bool escape_needed(char c) { return c && strchr(" \t\n\\\"'`$&;|()<>*?[]{}!#~", c) != NULL; }
static bool escaped_append(BwStrBuf *b, const char *s, size_t n, bool variable)
{
    for (size_t i = 0; i < n; i++) {
        if (!variable && escape_needed(s[i]) && !bw_sb_push_char(b, '\\')) return false;
        if (!bw_sb_push_char(b, s[i])) return false;
    }
    return true;
}

static bool quoted_append(BwStrBuf *b, const char *s, size_t n, char quote)
{
    for (size_t i = 0; i < n; i++) {
        if (quote == '\'' && s[i] == '\'') {
            if (!bw_sb_append_cstr(b, "'\\''")) return false;
            continue;
        }
        if (quote == '"' && strchr("$`\\\"", s[i]) && !bw_sb_push_char(b, '\\')) return false;
        if (!bw_sb_push_char(b, s[i])) return false;
    }
    return true;
}

static size_t columns(const char *s)
{
    size_t n = 0, len = strlen(s);
    for (size_t i = 0; i < len;) {
        uint32_t cp;
        i += bw_utf8_decode(s + i, len - i, &cp);
        int w = bw_wcwidth(cp);
        if (w > 0) n += (size_t)w;
    }
    return n;
}

bool bw_complete_apply(BwStrBuf *line, size_t *cursor, const BwLineEditOpts *opts,
                       bool list, int width, BwStrBuf *listing)
{
    size_t start = 0;
    bool command = true, token = false, variable_start = false;
    bool win_path = opts && opts->backslash_is_sep;
    char quote = 0, quote_style = 0;
    BwStrBuf prefix = {0}, replacement = {0};
    Candidates c = {0};
    bool ok = false;
    /* 只分析光标左侧的 shell token；保留右侧尚未编辑的内容。 */
    for (size_t i = 0; i < *cursor; i++) {
        char ch = line->data[i];
        if (!quote && (isspace((unsigned char)ch) || separator(ch))) {
            if (token) command = false;
            if (separator(ch) || ch == '\n') command = true;
            token = false; start = i + 1; quote_style = 0; variable_start = false; bw_sb_clear(&prefix);
        } else {
            token = true;
            bool escaped = false;
            if (ch == '\\' && i + 1 < *cursor &&
                ((!quote && (!win_path || (line->data[i+1] != '\\' && escape_needed(line->data[i+1])))) ||
                 (quote == '"' && strchr("$`\\\"\n", line->data[i+1])) ||
                 (!quote && quote_style == '\'' && i > start &&
                  line->data[i-1] == '\'' && line->data[i+1] == '\''))) {
                ch = line->data[++i];
                escaped = true;
            } else if (ch == quote) { quote = 0; continue; }
            else if (!quote && (ch == '\'' || ch == '"')) {
                quote = ch;
                if (!quote_style) quote_style = ch;
                continue;
            }
            if (!prefix.len) variable_start = ch == '$' && !escaped && quote != '\'';
            if (!bw_sb_push_char(&prefix, ch)) goto done;
        }
    }
    c.prefix = str(&prefix); c.prefix_len = prefix.len;
    BwCompKind kind = BW_COMP_PATH;
    if (variable_start) {
        kind = BW_COMP_VAR;
        c.var_marker = c.prefix[1] == '{' ? 2 : 1;
    } else if (command && !strchr(c.prefix, '/') && !strchr(c.prefix, '\\')) kind = BW_COMP_COMMAND;
    c.icase = kind != BW_COMP_VAR && opts && opts->case_insensitive_fs;
    if (opts && opts->complete)
        opts->complete(kind, c.prefix, c.prefix_len, add, &c, opts->complete_userdata);
    if (!c.len && kind != BW_COMP_VAR) {
        kind = BW_COMP_PATH;
        default_path(&c, opts);
    }
    if (c.failed) goto done;
    if (!c.len) { ok = true; goto done; }
    qsort(c.items, c.len, sizeof(*c.items), compare);
    size_t count = 0;
    for (size_t i = 0; i < c.len; i++) {
        if (count && !strcmp(c.items[count-1].text, c.items[i].text)) {
            c.items[count-1].dir |= c.items[i].dir;
            free(c.items[i].text);
        } else c.items[count++] = c.items[i];
    }
    c.len = count;
    size_t common = strlen(c.items[0].text);
    for (size_t i = 1; i < count; i++) {
        size_t n = common_prefix_len(c.items[0].text, c.items[i].text, c.icase);
        if (n < common) common = n;
    }
    /* 公共前缀不得截断多字节字符。 */
    while (common && ((unsigned char)c.items[0].text[common] & 0xc0) == 0x80) common--;
    if (count == 1 || common > prefix.len) {
        size_t offset = count > 1 && c.icase ? prefix.len : 0;
        char use_quote = kind != BW_COMP_VAR ? quote_style : 0;
        if (!use_quote && kind == BW_COMP_PATH && win_path) {
            for (size_t i = 0; i < common; i++) {
                if (escape_needed(c.items[0].text[i])) {
                    use_quote = memchr(c.items[0].text, '\'', common) ? '"' : '\'';
                    break;
                }
            }
        }
        if (use_quote) {
            if (!bw_sb_push_char(&replacement, use_quote)) goto done;
            if (offset && !quoted_append(&replacement, prefix.data, offset, use_quote)) goto done;
            if (!quoted_append(&replacement, c.items[0].text + offset, common - offset, use_quote)) goto done;
        } else {
            if (offset && !escaped_append(&replacement, prefix.data, offset, false)) goto done;
            if (!escaped_append(&replacement, c.items[0].text + offset, common - offset, kind == BW_COMP_VAR)) goto done;
        }
        if (count == 1) {
            if (c.items[0].dir) {
                if (!common || (c.items[0].text[common-1] != '/' &&
                                !(win_path && c.items[0].text[common-1] == '\\')))
                    if (!bw_sb_push_char(&replacement, '/')) goto done;
            } else {
                if (c.var_marker == 2 && common && c.items[0].text[common-1] != '}')
                    if (!bw_sb_push_char(&replacement, '}')) goto done;
                if (use_quote && !bw_sb_push_char(&replacement, use_quote)) goto done;
                if (!bw_sb_push_char(&replacement, ' ')) goto done;
            }
        }
        size_t removed = *cursor - start, tail = line->len - *cursor;
        if (replacement.len > removed && !bw_sb_reserve(line, replacement.len - removed)) goto done;
        memmove(line->data + start + replacement.len, line->data + *cursor, tail + 1);
        memcpy(line->data + start, replacement.data, replacement.len);
        line->len = start + replacement.len + tail;
        *cursor = start + replacement.len;
    }
    if (list && count > 1) {
        size_t cell = 1;
        for (size_t i = 0; i < count; i++) {
            size_t w = columns(c.items[i].text) + (c.items[i].dir ? 1 : 0) + 2;
            if (w > cell) cell = w;
        }
        size_t cols = (size_t)width / cell;
        if (!cols) cols = 1;
        for (size_t i = 0; i < count; i++) {
            if (!bw_sb_append_cstr(listing, c.items[i].text)) goto done;
            if (c.items[i].dir && !bw_sb_push_char(listing, '/')) goto done;
            if ((i + 1) % cols == 0 || i + 1 == count) {
                if (!bw_sb_append_cstr(listing, "\r\n")) goto done;
            } else {
                size_t pad = cell - columns(c.items[i].text) - (c.items[i].dir ? 1 : 0);
                while (pad--) if (!bw_sb_push_char(listing, ' ')) goto done;
            }
        }
    }
    ok = true;
done:
    for (size_t i = 0; i < c.len; i++) free(c.items[i].text);
    free(c.items);
    bw_sb_destroy(&prefix); bw_sb_destroy(&replacement);
    return ok;
}
