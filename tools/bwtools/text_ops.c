#include "tools.h"
#include "base/bw_utf8.h"

int tool_tee(Tool *t, int argc, char **argv);
int tool_tr(Tool *t, int argc, char **argv);
int tool_cut(Tool *t, int argc, char **argv);
int tool_sort(Tool *t, int argc, char **argv);
int tool_uniq(Tool *t, int argc, char **argv);

#define CHUNK 16384
#define LIMIT (64u * 1024u * 1024u)

static int bad(Tool *t, const char *arg, int status)
{
    diagnostic(t, arg, "invalid option or argument", EINVAL);
    return status;
}

static bool write_file(Tool *t, BwFd *fd, const char *path, const void *data, size_t len)
{
    const char *p = data;
    while (len) {
        int e = 0;
        ptrdiff_t n = bw_fd_write(fd, p, len, &e);
        if (n <= 0) {
            diagnostic(t, path, "write error", e);
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

int tool_tee(Tool *t, int argc, char **argv)
{
    bool append = false, options = true;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: tee [-ai] [FILE]...\n  -a append; -i ignore interrupts (accepted)\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                if (a[j] == 'a') append = true;
                else if (a[j] != 'i') return bad(t, a, 1);
            }
        } else argv[count++] = a;
    }
    BwFd **files = calloc((size_t)count + 1, sizeof(*files));
    if (!files) { diagnostic(t, NULL, "memory exhausted", ENOMEM); return 1; }
    for (int i = 0; i < count; ++i) {
        int e = 0;
        /* tee 的操作数始终是文件名；GNU tee 将 "-" 也视作普通文件。 */
        files[i] = bw_fd_open_raw(t->cwd, argv[i], append ? BW_OPEN_WRITE_APPEND : BW_OPEN_WRITE_TRUNC, &e);
        if (!files[i]) diagnostic(t, argv[i], "cannot open", e);
    }
    unsigned char buf[CHUNK];
    ptrdiff_t n;
    while ((n = read_input(t, t->in, "-", buf, sizeof(buf))) > 0) {
        emit(t, buf, (size_t)n);
        bool live = !t->output_failed;
        for (int i = 0; i < count; ++i) if (files[i]) {
            if (!write_file(t, files[i], argv[i], buf, (size_t)n)) {
                bw_fd_release(files[i]); files[i] = NULL;
            } else live = true;
        }
        if (!live) break;
    }
    for (int i = 0; i < count; ++i) if (files[i]) bw_fd_release(files[i]);
    free(files);
    return t->failed;
}

static bool blank(unsigned char c) { return c == ' ' || c == '\t'; }
static bool space(unsigned char c) { return c == ' ' || (c >= 9 && c <= 13); }
static bool digit(unsigned char c) { return c >= '0' && c <= '9'; }
static unsigned char fold(unsigned char c) { return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 'a' - 'A') : c; }

static bool char_class(const char *name, size_t len, unsigned char c, bool *valid)
{
    bool lower = c >= 'a' && c <= 'z', upper = c >= 'A' && c <= 'Z';
    bool alpha = lower || upper, printable = c >= 32 && c <= 126;
    bool graph = c >= 33 && c <= 126;
#define CLASS(s, expr) if (len == sizeof(s)-1 && !memcmp(name, s, len)) return (expr)
    CLASS("lower", lower);
    CLASS("upper", upper);
    CLASS("digit", digit(c));
    CLASS("alpha", alpha);
    CLASS("alnum", alpha || digit(c));
    CLASS("space", space(c));
    CLASS("blank", blank(c));
    CLASS("punct", graph && !alpha && !digit(c));
    CLASS("xdigit", digit(c) || (fold(c) >= 'a' && fold(c) <= 'f'));
    CLASS("cntrl", c < 32 || c == 127);
    CLASS("print", printable);
    CLASS("graph", graph);
#undef CLASS
    *valid = false;
    return false;
}

/* 八进制最多三位；普通未知转义按其字面字节处理。 */
static unsigned char set_byte(const char **p)
{
    unsigned char c = (unsigned char)*(*p)++;
    if (c != '\\' || !**p) return c;
    c = (unsigned char)*(*p)++;
    const char *esc = "ntrabfv\\";
    const char *v = strchr(esc, c);
    if (v) return (unsigned char)"\n\t\r\a\b\f\v\\"[v - esc];
    if (c >= '0' && c <= '7') {
        unsigned value = c - '0';
        for (int i = 1; i < 3 && **p >= '0' && **p <= '7'; ++i) {
            unsigned next = value * 8 + (unsigned)(**p - '0');
            if (next > 255) break;
            value = next; ++*p;
        }
        return (unsigned char)value;
    }
    return c;
}

static bool expand_set(const char *p, BwStrBuf *set)
{
    while (*p) {
        if (p[0] == '[' && p[1] == ':') {
            const char *end = strstr(p + 2, ":]");
            if (!end) return false;
            bool valid = true;
            for (unsigned i = 0; i < 256; ++i) {
                if (char_class(p + 2, (size_t)(end - p - 2), (unsigned char)i, &valid) &&
                    !bw_sb_push_char(set, (char)i)) return false;
                if (!valid) return false;
            }
            p = end + 2;
        } else {
            unsigned a = set_byte(&p), b = a;
            if (*p == '-' && p[1]) {
                ++p; b = set_byte(&p);
                if (b < a) return false;
            }
            for (unsigned i = a; i <= b; ++i)
                if (!bw_sb_push_char(set, (char)i)) return false;
        }
    }
    return true;
}

int tool_tr(Tool *t, int argc, char **argv)
{
    bool del = false, squeeze = false, complement = false, options = true;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: tr [-cds] SET1 [SET2]\n  -c complement; -d delete; -s squeeze repeated bytes\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                if (a[j] == 'd') del = true;
                else if (a[j] == 's') squeeze = true;
                else if (a[j] == 'c' || a[j] == 'C') complement = true;
                else return bad(t, a, 1);
            }
        } else argv[count++] = a;
    }
    if (count < 1 || count > 2 || (del && count != (squeeze ? 2 : 1)) ||
        (!del && !squeeze && count != 2)) return bad(t, NULL, 1);
    BwStrBuf a = {0}, b = {0};
    if (!expand_set(argv[0], &a) || (count == 2 && !expand_set(argv[1], &b))) goto invalid;
    bool selected[256] = {false}, squeezed[256] = {false};
    unsigned char map[256];
    for (unsigned i = 0; i < 256; ++i) map[i] = (unsigned char)i;
    for (size_t i = 0; i < a.len; ++i) selected[(unsigned char)a.data[i]] = true;
    if (complement) {
        bw_sb_clear(&a);
        for (unsigned i = 0; i < 256; ++i) {
            selected[i] = !selected[i];
            if (selected[i] && !bw_sb_push_char(&a, (char)i)) goto invalid;
        }
    }
    if (!del && count == 2) {
        if (!b.len && a.len) goto invalid;
        for (size_t i = 0; i < a.len; ++i)
            map[(unsigned char)a.data[i]] = (unsigned char)b.data[i < b.len ? i : b.len - 1];
    }
    if (squeeze) {
        BwStrBuf *s = count == 2 ? &b : &a;
        for (size_t i = 0; i < s->len; ++i) squeezed[(unsigned char)s->data[i]] = true;
    }
    unsigned char buf[CHUNK];
    int previous = -1;
    ptrdiff_t n;
    while (!t->output_failed && (n = read_input(t, t->in, "-", buf, sizeof(buf))) > 0) {
        size_t written = 0;
        for (size_t i = 0; i < (size_t)n; ++i) {
            unsigned char c = buf[i];
            if (del && selected[c]) continue;
            c = map[c];
            if (squeeze && squeezed[c] && previous == c) continue;
            buf[written++] = c; previous = c;
        }
        emit(t, buf, written);
    }
    bw_sb_destroy(&a); bw_sb_destroy(&b);
    return t->failed;
invalid:
    bw_sb_destroy(&a); bw_sb_destroy(&b);
    return bad(t, NULL, 1);
}

typedef struct {
    Tool *t;
    BwFd *fd;
    const char *path;
    unsigned char sep;
    char buf[CHUNK];
    size_t pos, end, max_cap;
    bool eof;
} Reader;

/* 一条记录不含分隔符；最后无分隔符的记录也正常返回。 */
static int next_record(Reader *r, BwStrBuf *line)
{
    bw_sb_clear(line);
    while (!r->eof) {
        if (r->pos == r->end) {
            ptrdiff_t n = read_input(r->t, r->fd, r->path, r->buf, sizeof(r->buf));
            if (n < 0) return -1;
            if (!n) { r->eof = true; break; }
            r->pos = 0; r->end = (size_t)n;
        }
        char *p = r->buf + r->pos;
        char *end = memchr(p, r->sep, r->end - r->pos);
        size_t len = end ? (size_t)(end - p) : r->end - r->pos;
        size_t max = r->max_cap ? r->max_cap : LIMIT;
        if (line->len >= max || len >= max - line->len) goto too_large;
        size_t needed = line->len + len + 1;
        if (needed > line->cap) {
            size_t cap = line->cap ? line->cap : 32;
            if (cap > max) cap = max;
            while (cap < needed) cap = cap > max / 2 ? max : cap * 2;
            char *data = realloc(line->data, cap);
            if (!data) goto too_large;
            line->data = data; line->cap = cap;
        }
        if (!bw_sb_append(line, p, len)) {
too_large:
            diagnostic(r->t, r->path, "record exceeds memory limit", ENOMEM);
            return -1;
        }
        r->pos += len + (end != NULL);
        if (end) return 1;
    }
    return line->len ? 1 : 0;
}

static bool number(const char **p, size_t *n)
{
    *n = 0;
    const char *s = *p;
    if (!digit((unsigned char)*s)) return false;
    while (digit((unsigned char)*s)) {
        unsigned d = (unsigned)(*s - '0');
        if (*n > (SIZE_MAX - d) / 10) return false;
        *n = *n * 10 + d; ++s;
    }
    *p = s;
    return true;
}

typedef struct { size_t lo, hi; } Range;
static int range_cmp(const void *a, const void *b)
{
    size_t x = ((const Range *)a)->lo, y = ((const Range *)b)->lo;
    return (x > y) - (x < y);
}

static bool parse_ranges(const char *p, Range **out, size_t *count)
{
    size_t n = 1;
    for (const char *s = p; *s; ++s) if (*s == ',') ++n;
    if (n > SIZE_MAX / sizeof(Range)) return false;
    Range *ranges = malloc(n * sizeof(*ranges));
    if (!ranges) return false;
    for (size_t i = 0; i < n; ++i) {
        size_t lo = 1, hi;
        bool has_lo = *p != '-';
        if (has_lo && (!number(&p, &lo) || !lo)) goto fail;
        hi = lo;
        if (*p == '-') {
            ++p;
            if (!*p || *p == ',') {
                if (!has_lo) goto fail;
                hi = SIZE_MAX;
            } else if (!number(&p, &hi) || hi < lo) goto fail;
        }
        ranges[i] = (Range){lo, hi};
        if (i + 1 < n ? *p++ != ',' : *p != 0) goto fail;
    }
    qsort(ranges, n, sizeof(*ranges), range_cmp);
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        if (k && ranges[i].lo - 1 <= ranges[k - 1].hi) {
            if (ranges[i].hi > ranges[k - 1].hi) ranges[k - 1].hi = ranges[i].hi;
        } else ranges[k++] = ranges[i];
    }
    *out = ranges; *count = k;
    return true;
fail:
    free(ranges);
    return false;
}

static bool selected_at(const Range *r, size_t n, size_t *cursor, size_t pos)
{
    while (*cursor < n && pos > r[*cursor].hi) ++*cursor;
    return *cursor < n && pos >= r[*cursor].lo;
}

static void cut_record(Tool *t, BwStrBuf *line, char mode, unsigned char delim,
                       const char *output, size_t output_len, bool suppress,
                       const Range *ranges, size_t n)
{
    const char *s = line->data ? line->data : "";
    size_t cursor = 0, pos = 1;
    bool written = false;
    if (mode == 'f') {
        if (!memchr(s, delim, line->len)) {
            if (!suppress) { emit(t, s, line->len); say(t, "\n"); }
            return;
        }
        for (size_t i = 0; i <= line->len && !t->output_failed; ++pos) {
            const char *end = memchr(s + i, delim, line->len - i);
            size_t stop = end ? (size_t)(end - s) : line->len;
            if (selected_at(ranges, n, &cursor, pos)) {
                if (written) emit(t, output, output_len);
                emit(t, s + i, stop - i);
                written = true;
            }
            if (!end) break;
            i = stop + 1;
        }
    } else {
        size_t run = 0;
        bool previous = false;
        for (size_t i = 0; i < line->len && !t->output_failed; ++pos) {
            uint32_t cp;
            size_t len = mode == 'c' ? bw_utf8_decode(s + i, line->len - i, &cp) : 1;
            bool take = selected_at(ranges, n, &cursor, pos);
            if (take && !previous) {
                if (written && output) emit(t, output, output_len);
                run = i; written = true;
            } else if (!take && previous) emit(t, s + run, i - run);
            previous = take; i += len;
        }
        if (previous && !t->output_failed) emit(t, s + run, line->len - run);
    }
    say(t, "\n");
}

int tool_cut(Tool *t, int argc, char **argv)
{
    bool options = true, suppress = false, explicit_delim = false;
    char mode = 0, delim = '\t';
    const char *list = NULL, *output = NULL;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: cut (-b LIST | -c LIST | -f LIST) [FILE]...\n  -d DELIM field separator; -s suppress undelimited lines; --output-delimiter=STRING\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && !strncmp(a, "--output-delimiter=", 19)) output = a + 19;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                char c = a[j];
                if (c == 's') { suppress = true; continue; }
                if (c != 'b' && c != 'c' && c != 'f' && c != 'd') return bad(t, a, 1);
                const char *v = a[j+1] ? a+j+1 : (++i < argc ? argv[i] : NULL);
                if (!v) return bad(t, a, 1);
                if (c == 'd') {
                    if (strlen(v) != 1) return bad(t, a, 1);
                    delim = *v; explicit_delim = true;
                } else {
                    if (mode) return bad(t, a, 1);
                    mode = c; list = v;
                }
                break;
            }
        } else argv[count++] = a;
    }
    Range *ranges = NULL;
    size_t n = 0;
    if (!mode || (mode != 'f' && (suppress || explicit_delim)) || !parse_ranges(list, &ranges, &n))
        return bad(t, list, 1);
    size_t out_len = output ? strlen(output) : 0;
    if (output && !out_len) out_len = 1; /* 空字符串表示 NUL 分隔符。 */
    if (!output && mode == 'f') { output = &delim; out_len = 1; }
    BwStrBuf line = {0};
    for (int i = 0; i < (count ? count : 1) && !t->output_failed; ++i) {
        const char *path = count ? argv[i] : "-";
        BwFd *fd = input(t, path);
        if (!fd) continue;
        Reader r = {.t=t, .fd=fd, .path=path, .sep='\n'};
        while (!t->output_failed && next_record(&r, &line) > 0)
            cut_record(t, &line, mode, (unsigned char)delim, output, out_len, suppress, ranges, n);
        bw_fd_release(fd);
    }
    bw_sb_destroy(&line); free(ranges);
    return t->failed;
}

enum { NUMERIC = 1, REVERSE = 2, FOLD = 4, BLANK = 8 };
typedef struct { size_t first, last; unsigned flags; } Key;
typedef struct {
    unsigned flags;
    bool separated;
    unsigned char sep;
    Key *keys;
    size_t nkeys;
} SortSpec;

static unsigned sort_flag(char c)
{
    switch (c) {
        case 'n': return NUMERIC;
        case 'r': return REVERSE;
        case 'f': return FOLD;
        case 'b': return BLANK;
        default: return 0;
    }
}

static bool parse_key(const char *p, Key *k)
{
    *k = (Key){0, SIZE_MAX, 0};
    if (!number(&p, &k->first) || !k->first) return false;
    unsigned f;
    while ((f = sort_flag(*p)) != 0) { k->flags |= f; ++p; }
    if (*p == ',') {
        ++p;
        if (!number(&p, &k->last) || k->last < k->first) return false;
        while ((f = sort_flag(*p)) != 0) { k->flags |= f; ++p; }
    }
    return !*p;
}

/* 默认字段包含其前导空白；指定 -t 时每个分隔符都产生字段。 */
static BwSlice key_slice(BwSlice s, const SortSpec *spec, Key k)
{
    size_t start = s.len, end = s.len, p = 0;
    for (size_t field = 1; p <= s.len; ++field) {
        size_t begin = p;
        if (spec->separated) {
            while (p < s.len && (unsigned char)s.data[p] != spec->sep) ++p;
        } else {
            while (p < s.len && blank((unsigned char)s.data[p])) ++p;
            while (p < s.len && !blank((unsigned char)s.data[p])) ++p;
        }
        if (field == k.first) start = begin;
        if (field == k.last) { end = p; break; }
        if (p == s.len) break;
        if (spec->separated) ++p;
    }
    return (BwSlice){s.data + start, end - start};
}

static BwSlice skip_blanks(BwSlice s)
{
    while (s.len && blank((unsigned char)*s.data)) { ++s.data; --s.len; }
    return s;
}

/* 十进制数值比较避免浮点精度损失，非数字前缀按零处理。 */
typedef struct {
    BwSlice integer, fraction;
    bool negative;
} Decimal;

static Decimal decimal(BwSlice s)
{
    s = skip_blanks(s);
    Decimal d = {0};
    if (s.len && *s.data == '-') { d.negative = true; ++s.data; --s.len; }
    while (s.len && *s.data == '0') { ++s.data; --s.len; }
    d.integer.data = s.data;
    while (s.len && digit((unsigned char)*s.data)) {
        ++d.integer.len; ++s.data; --s.len;
    }
    if (s.len && *s.data == '.') {
        ++s.data; --s.len; d.fraction.data = s.data;
        while (s.len && digit((unsigned char)*s.data)) {
            ++d.fraction.len; ++s.data; --s.len;
        }
        while (d.fraction.len && d.fraction.data[d.fraction.len - 1] == '0') --d.fraction.len;
    }
    if (!d.integer.len && !d.fraction.len) d.negative = false;
    return d;
}

static int lexical(BwSlice a, BwSlice b, bool ignore_case)
{
    size_t n = a.len < b.len ? a.len : b.len;
    for (size_t i = 0; i < n; ++i) {
        unsigned char x = (unsigned char)a.data[i], y = (unsigned char)b.data[i];
        if (ignore_case) {
            if (x >= 'a' && x <= 'z') x = (unsigned char)(x - 'a' + 'A');
            if (y >= 'a' && y <= 'z') y = (unsigned char)(y - 'a' + 'A');
        }
        if (x != y) return x < y ? -1 : 1;
    }
    return (a.len > b.len) - (a.len < b.len);
}

static int numeric_cmp(BwSlice a, BwSlice b)
{
    Decimal x = decimal(a), y = decimal(b);
    if (x.negative != y.negative) return x.negative ? -1 : 1;
    int c = (x.integer.len > y.integer.len) - (x.integer.len < y.integer.len);
    if (!c) c = lexical(x.integer, y.integer, false);
    if (!c) {
        size_t n = x.fraction.len > y.fraction.len ? x.fraction.len : y.fraction.len;
        for (size_t i = 0; i < n; ++i) {
            char u = i < x.fraction.len ? x.fraction.data[i] : '0';
            char v = i < y.fraction.len ? y.fraction.data[i] : '0';
            if (u != v) { c = u < v ? -1 : 1; break; }
        }
    }
    return x.negative ? -c : c;
}

static int compare_key(BwSlice a, BwSlice b, unsigned flags)
{
    if (flags & BLANK) { a = skip_blanks(a); b = skip_blanks(b); }
    int c = flags & NUMERIC ? numeric_cmp(a, b) : lexical(a, b, (flags & FOLD) != 0);
    return flags & REVERSE ? -c : c;
}

static int compare_lines(const BwStrBuf *a, const BwStrBuf *b, const SortSpec *s, bool unique)
{
    BwSlice x = {a->data ? a->data : "", a->len}, y = {b->data ? b->data : "", b->len};
    int c = 0;
    if (!s->nkeys) c = compare_key(x, y, s->flags);
    for (size_t i = 0; i < s->nkeys && !c; ++i) {
        Key k = s->keys[i];
        c = compare_key(key_slice(x, s, k), key_slice(y, s, k), k.flags ? k.flags : s->flags);
    }
    if (!c && !unique) c = compare_key(x, y, s->flags & REVERSE);
    return c;
}

/* 显式携带比较上下文，稳定归并排序，不使用全局或线程局部状态。 */
static void merge_sort(BwStrBuf *lines, BwStrBuf *tmp, size_t n, const SortSpec *s, bool unique)
{
    if (n < 2) return;
    size_t mid = n / 2;
    merge_sort(lines, tmp, mid, s, unique);
    merge_sort(lines + mid, tmp + mid, n - mid, s, unique);
    size_t a = 0, b = mid, i = 0;
    while (a < mid && b < n)
        tmp[i++] = compare_lines(&lines[a], &lines[b], s, unique) <= 0 ? lines[a++] : lines[b++];
    while (a < mid) tmp[i++] = lines[a++];
    while (b < n) tmp[i++] = lines[b++];
    memcpy(lines, tmp, n * sizeof(*lines));
}

static bool output_record(Tool *t, BwFd *fd, const char *path, const BwStrBuf *line, unsigned char sep)
{
    if (!fd) return emit(t, line->data, line->len) && emit(t, &sep, 1);
    return write_file(t, fd, path, line->data, line->len) && write_file(t, fd, path, &sep, 1);
}

int tool_sort(Tool *t, int argc, char **argv)
{
    SortSpec spec = {0};
    bool options = true, unique = false, check = false;
    unsigned char sep = '\n';
    const char *output = NULL;
    int count = 0, status = 2;
    BwStrBuf *lines = NULL, *tmp = NULL, line = {0};
    size_t n = 0, cap = 0, bytes = 0;
    BwFd *dst = NULL;
    spec.keys = calloc((size_t)argc + 1, sizeof(*spec.keys));
    if (!spec.keys) goto oom;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { free(spec.keys); return tool_help(t, "Usage: sort [OPTION]... [FILE]...\n  -n numeric; -r reverse; -f ignore case; -b ignore leading blanks; -u unique\n  -c check; -k KEY key; -t DELIM separator; -o FILE output; -z NUL records\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                char c = a[j];
                unsigned f = sort_flag(c);
                if (f) spec.flags |= f;
                else if (c == 'u') unique = true;
                else if (c == 'c') check = true;
                else if (c == 'z') sep = 0;
                else if (c == 'o' || c == 't' || c == 'k') {
                    const char *v = a[j+1] ? a+j+1 : (++i < argc ? argv[i] : NULL);
                    if (!v) goto invalid;
                    if (c == 'o') output = v;
                    else if (c == 't') {
                        if (strlen(v) != 1) goto invalid;
                        spec.sep = (unsigned char)*v; spec.separated = true;
                    } else {
                        if (!parse_key(v, &spec.keys[spec.nkeys])) goto invalid;
                        ++spec.nkeys;
                    }
                    break;
                } else goto invalid;
            }
        } else argv[count++] = a;
        continue;
invalid:
        bad(t, a, 2);
        goto done;
    }
    if (check && (output || count > 1)) { bad(t, NULL, 2); goto done; }
    for (int f = 0; f < (count ? count : 1); ++f) {
        const char *path = count ? argv[f] : "-";
        BwFd *fd = input(t, path);
        if (!fd) goto done;
        Reader r = {.t=t, .fd=fd, .path=path, .sep=sep};
        int result;
        for (;;) {
            size_t used = check && n ? lines[0].cap : bytes;
            size_t remaining = LIMIT - cap * 2 * sizeof(*lines) - used;
            r.max_cap = remaining ? remaining : 1;
            result = next_record(&r, &line);
            if (result <= 0) break;
            if (check && n) {
                int cmp = compare_lines(&lines[0], &line, &spec, unique);
                if (cmp > 0 || (unique && !cmp)) {
                    diagnostic(t, path, "input is not sorted or contains duplicate keys", 0);
                    status = 1;
                    bw_fd_release(fd); goto done;
                }
                bw_sb_destroy(&lines[0]); lines[0] = line; line = (BwStrBuf){0};
                continue;
            }
            if (n == cap) {
                size_t next = cap ? cap * 2 : 16;
                if (next > LIMIT / (2 * sizeof(*lines)) ||
                    bytes > LIMIT - next * 2 * sizeof(*lines)) {
                    bw_fd_release(fd); goto oom;
                }
                BwStrBuf *p = realloc(lines, next * sizeof(*lines));
                if (!p) { bw_fd_release(fd); goto oom; }
                lines = p; cap = next;
            }
            if (line.cap > LIMIT - cap * 2 * sizeof(*lines) - bytes) {
                bw_fd_release(fd); goto oom;
            }
            bytes += line.cap;
            lines[n++] = line; line = (BwStrBuf){0};
        }
        bw_fd_release(fd);
        if (result < 0) goto done;
    }
    if (check) { status = 0; goto done; }
    if (n > 1) {
        tmp = malloc(n * sizeof(*tmp));
        if (!tmp) goto oom;
        merge_sort(lines, tmp, n, &spec, unique);
    }
    /* 所有输入已关闭，才允许截断输出文件（包括原位排序）。 */
    if (output && strcmp(output, "-")) {
        int e = 0;
        dst = bw_fd_open_raw(t->cwd, output, BW_OPEN_WRITE_TRUNC, &e);
        if (!dst) { diagnostic(t, output, "cannot open", e); goto done; }
    }
    for (size_t i = 0; i < n; ++i) {
        if (unique && i && !compare_lines(&lines[i-1], &lines[i], &spec, true)) continue;
        if (!output_record(t, dst, output, &lines[i], sep)) goto done;
    }
    status = 0;
    goto done;
oom:
    diagnostic(t, NULL, "sort exceeds memory limit", ENOMEM);
done:
    if (dst) bw_fd_release(dst);
    for (size_t i = 0; i < n; ++i) bw_sb_destroy(&lines[i]);
    free(lines); free(tmp); free(spec.keys); bw_sb_destroy(&line);
    return status;
}

static BwSlice uniq_key(const BwStrBuf *line, size_t fields, size_t chars)
{
    BwSlice s = {line->data ? line->data : "", line->len};
    while (fields && s.len) {
        while (s.len && blank((unsigned char)*s.data)) { ++s.data; --s.len; }
        while (s.len && !blank((unsigned char)*s.data)) { ++s.data; --s.len; }
        --fields;
    }
    while (chars && s.len) {
        uint32_t cp;
        size_t n = bw_utf8_decode(s.data, s.len, &cp);
        s.data += n; s.len -= n; --chars;
    }
    return s;
}

static bool uniq_output(Tool *t, BwFd *fd, const char *path, const BwStrBuf *line,
                         uint64_t count, bool prefix, bool duplicates, bool singles)
{
    if ((count == 1 && !singles) || (count > 1 && !duplicates)) return true;
    if (prefix) {
        BwStrBuf label = {0};
        if (!bw_sb_appendf(&label, "%7llu ", (unsigned long long)count)) {
            diagnostic(t, path, "memory exhausted", ENOMEM); return false;
        }
        bool ok = fd ? write_file(t, fd, path, label.data, label.len) : emit(t, label.data, label.len);
        bw_sb_destroy(&label);
        if (!ok) return false;
    }
    return output_record(t, fd, path, line, '\n');
}

int tool_uniq(Tool *t, int argc, char **argv)
{
    bool options = true, prefix = false, d = false, u = false, ignore = false;
    size_t fields = 0, chars = 0;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: uniq [-cdui] [-f N] [-s N] [INPUT [OUTPUT]]\n  -c count; -d repeated; -u unique; -i ignore case; -f skip fields; -s skip characters\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                char c = a[j];
                if (c == 'c') prefix = true;
                else if (c == 'd') d = true;
                else if (c == 'u') u = true;
                else if (c == 'i') ignore = true;
                else if (c == 'f' || c == 's') {
                    const char *v = a[j+1] ? a+j+1 : (++i < argc ? argv[i] : "");
                    if (!number(&v, c == 'f' ? &fields : &chars) || *v) return bad(t, a, 1);
                    break;
                } else return bad(t, a, 1);
            }
        } else argv[count++] = a;
    }
    if (count > 2) return bad(t, NULL, 1);
    const char *path = count ? argv[0] : "-", *output = count > 1 ? argv[1] : "-";
    BwFd *fd = input(t, path), *dst = NULL;
    if (!fd) return 1;
    if (strcmp(output, "-")) {
        int e = 0;
        dst = bw_fd_open_raw(t->cwd, output, BW_OPEN_RDWR, &e);
        if (!dst || bw_fd_same_file(fd, dst) || !bw_fd_truncate(dst, &e)) {
            diagnostic(t, output, "cannot safely open output file", e);
            bw_fd_release(dst); bw_fd_release(fd); return 1;
        }
    }
    BwStrBuf previous = {0}, line = {0};
    Reader r = {.t=t, .fd=fd, .path=path, .sep='\n'};
    uint64_t repeats = 0;
    bool ok = true;
    while (ok && next_record(&r, &line) > 0) {
        if (repeats && !lexical(uniq_key(&previous, fields, chars), uniq_key(&line, fields, chars), ignore)) {
            if (repeats == UINT64_MAX) { diagnostic(t, path, "count overflow", 0); ok = false; }
            else ++repeats;
            continue;
        }
        if (repeats) ok = uniq_output(t, dst, output, &previous, repeats, prefix, !u, !d);
        BwStrBuf swap = previous; previous = line; line = swap; repeats = 1;
    }
    if (ok && repeats) uniq_output(t, dst, output, &previous, repeats, prefix, !u, !d);
    bw_sb_destroy(&previous); bw_sb_destroy(&line);
    if (dst) bw_fd_release(dst);
    bw_fd_release(fd);
    return t->failed;
}
