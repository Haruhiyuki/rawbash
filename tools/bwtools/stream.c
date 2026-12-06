#include "tools.h"
#include "base/bw_utf8.h"
#define CHUNK 16384

int tool_cat(Tool *t, int argc, char **argv)
{
    bool number = false, options = true;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: cat [OPTION]... [FILE]...\n  -n number output lines; read standard input if FILE is absent or -\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                if (a[j] != 'n') { diagnostic(t, a, "invalid option", 0); return 1; }
                number = true;
            }
        } else argv[count++] = a;
    }
    bool start = true;
    uint64_t line = 1;
    for (int i = 0; i < (count ? count : 1) && !t->output_failed; ++i) {
        const char *path = count ? argv[i] : "-";
        BwFd *fd = input(t, path);
        if (!fd) continue;
        if (bw_fd_same_file(fd, t->out)) {
            diagnostic(t, path, "input file is output file", 0);
            bw_fd_release(fd);
            continue;
        }
        char buf[CHUNK];
        ptrdiff_t n;
        while (!t->output_failed && (n = read_input(t, fd, path, buf, sizeof(buf))) > 0) {
            if (!number) emit(t, buf, (size_t)n);
            else for (size_t j = 0; j < (size_t)n && !t->output_failed;) {
                if (start) {
                    BwStrBuf label = {0};
                    if (!bw_sb_appendf(&label, "%6" PRIu64 "\t", line++))
                        diagnostic(t, path, "memory exhausted", ENOMEM);
                    else emit(t, label.data, label.len);
                    bw_sb_destroy(&label);
                    start = false;
                }
                const char *end = memchr(buf + j, '\n', (size_t)n - j);
                size_t k = end ? (size_t)(end - buf) + 1 : (size_t)n;
                emit(t, buf + j, k - j);
                start = end != NULL;
                j = k;
            }
        }
        bw_fd_release(fd);
    }
    return t->failed;
}

typedef struct {
    uint64_t count;
    bool bytes, from_start, negative;
    int header;
} Cut;

static bool parse_number(const char *s, bool head, bool bytes, Cut *cut)
{
    bool plus = *s == '+', minus = *s == '-';
    if (plus || minus) ++s;
    if (!*s || (head && bytes && plus) || (!head && minus)) return false;
    uint64_t n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || n > (UINT64_MAX - (unsigned)(*s - '0')) / 10) return false;
        n = n * 10 + (unsigned)(*s - '0');
    }
    cut->count = n; cut->bytes = bytes;
    cut->from_start = plus && !head; cut->negative = minus;
    return true;
}

/* 环形字节队列：仅保存尚不能确定是否属于最后 N 字节/行的部分。 */
typedef struct { char *data; size_t cap, start, len; } Ring;

static bool ring_append(Ring *r, const char *s, size_t n)
{
    if (n > SIZE_MAX - r->len) return false;
    if (r->len + n > (64u * 1024u * 1024u)) return false;
    if (r->len + n > r->cap) {
        size_t cap = r->cap ? r->cap : CHUNK;
        while (cap < r->len + n) {
            if (cap > SIZE_MAX / 2) { cap = r->len + n; break; }
            cap *= 2;
        }
        char *data = malloc(cap);
        if (!data) return false;
        if (r->len) {
            size_t first = r->cap - r->start;
            if (first > r->len) first = r->len;
            memcpy(data, r->data + r->start, first);
            memcpy(data + first, r->data, r->len - first);
        }
        free(r->data);
        r->data = data; r->cap = cap; r->start = 0;
    }
    size_t end = (r->start + r->len) % r->cap;
    size_t first = r->cap - end;
    if (first > n) first = n;
    memcpy(r->data + end, s, first);
    memcpy(r->data, s + first, n - first);
    r->len += n;
    return true;
}

static void ring_drop(Tool *t, Ring *r, size_t n, bool output)
{
    while (n) {
        size_t k = r->cap - r->start;
        if (k > n) k = n;
        if (output) emit(t, r->data + r->start, k);
        r->start = (r->start + k) % r->cap;
        r->len -= k;
        n -= k;
    }
}

static void ring_drop_line(Tool *t, Ring *r, bool output)
{
    while (r->len) {
        size_t k = r->cap - r->start;
        if (k > r->len) k = r->len;
        char *end = memchr(r->data + r->start, '\n', k);
        if (end) k = (size_t)(end - (r->data + r->start)) + 1;
        ring_drop(t, r, k, output);
        if (end) break;
    }
}

static void cut_stream(Tool *t, BwFd *fd, const char *path, Cut cut, bool head)
{
    char buf[CHUNK];
    ptrdiff_t n;
    bool keep_end = (head && cut.negative) || (!head && !cut.from_start);
    uint64_t remaining = cut.count;
    if (cut.from_start && remaining) --remaining;
    if (!remaining && !keep_end && head) return;
    if (keep_end && !cut.count) {
        if (head) while (!t->output_failed && (n = read_input(t, fd, path, buf, sizeof(buf))) > 0)
            emit(t, buf, (size_t)n);
        return;
    }
    Ring r = {0};
    uint64_t lines = 0;
    bool start = true;
    while (!t->output_failed) {
        size_t req = (!keep_end && head && cut.bytes && remaining < sizeof(buf))
            ? (size_t)remaining : sizeof(buf);
        if (!req) break;
        n = read_input(t, fd, path, buf, req);
        if (n <= 0) break;
        size_t len = (size_t)n;
        if (!keep_end) {
            size_t k = 0;
            if (cut.bytes) {
                k = remaining < len ? (size_t)remaining : len;
                remaining -= k;
            } else {
                while (k < len && remaining) if (buf[k++] == '\n') --remaining;
            }
            if (head) {
                emit(t, buf, k);
                if (!remaining) break;
            } else emit(t, buf + k, len - k);
            continue;
        }
        if (cut.bytes) {
            if (!ring_append(&r, buf, len)) goto oom;
            if (r.len > cut.count) ring_drop(t, &r, r.len - (size_t)cut.count, head);
        } else {
            for (size_t j = 0; j < len && !t->output_failed;) {
                if (start) {
                    if (lines == cut.count) ring_drop_line(t, &r, head);
                    else ++lines;
                    start = false;
                }
                const char *end = memchr(buf + j, '\n', len - j);
                size_t k = end ? (size_t)(end - buf) + 1 : len;
                if (!ring_append(&r, buf + j, k - j)) goto oom;
                j = k; start = end != NULL;
            }
        }
    }
    if (keep_end && !head && !t->output_failed) ring_drop(t, &r, r.len, true);
    free(r.data);
    return;
oom:
    diagnostic(t, path, "memory exhausted", ENOMEM);
    free(r.data);
}

static int cut_command(Tool *t, int argc, char **argv, bool head)
{
    Cut cut = {10, false, false, false, 0};
    int count = 0;
    bool options = true, printed = false;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return head ? tool_help(t, "Usage: head [OPTION]... [FILE]...\n  -n NUM lines; -c NUM bytes; -q quiet headers; -v verbose headers\n  --help  display this help and exit\n") : tool_help(t, "Usage: tail [OPTION]... [FILE]...\n  -n NUM lines; -c NUM bytes; -q quiet headers; -v verbose headers\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            if (a[1] >= '0' && a[1] <= '9') {
                if (!parse_number(a + 1, head, false, &cut)) goto bad;
            } else for (size_t j = 1; a[j]; ++j) {
                if (a[j] == 'q') cut.header = -1;
                else if (a[j] == 'v') cut.header = 1;
                else if (a[j] == 'n' || a[j] == 'c') {
                    bool bytes = a[j] == 'c';
                    const char *value = a[j + 1] ? a + j + 1 : (++i < argc ? argv[i] : "");
                    if (!parse_number(value, head, bytes, &cut)) goto bad;
                    break;
                } else goto bad;
            }
        } else argv[count++] = a;
        continue;
bad:
        diagnostic(t, a, "invalid option or count", EINVAL);
        return 1;
    }
    for (int i = 0; i < (count ? count : 1) && !t->output_failed; ++i) {
        const char *path = count ? argv[i] : "-";
        BwFd *fd = input(t, path);
        if (!fd) continue;
        if (cut.header > 0 || (cut.header == 0 && count > 1)) {
            if (printed) say(t, "\n");
            say(t, "==> "); say(t, !strcmp(path, "-") ? "standard input" : path); say(t, " <==\n");
            printed = true;
        }
        cut_stream(t, fd, path, cut, head);
        bw_fd_release(fd);
    }
    return t->failed;
}

int tool_head(Tool *t, int argc, char **argv) { return cut_command(t, argc, argv, true); }
int tool_tail(Tool *t, int argc, char **argv) { return cut_command(t, argc, argv, false); }

typedef struct { uint64_t l, w, c, m, longest, column; bool word; } Counts;

static void wc_codepoint(Counts *c, uint32_t cp)
{
    ++c->m;
    if (cp == '\n' || cp == '\r' || cp == '\f') {
        if (c->column > c->longest) c->longest = c->column;
        c->column = 0;
    } else if (cp == '\t') c->column += 8 - c->column % 8;
    else {
        int width = bw_wcwidth(cp);
        if (width > 0) c->column += (unsigned)width;
    }
    if (cp == ' ' || (cp >= 9 && cp <= 13)) c->word = false;
    else if (!c->word) { ++c->w; c->word = true; }
}

static Counts count_stream(Tool *t, BwFd *fd, const char *path)
{
    char buf[CHUNK + 4];
    size_t pending = 0;
    Counts c = {0};
    ptrdiff_t n;
    while ((n = read_input(t, fd, path, buf + pending, CHUNK)) > 0) {
        c.c += (uint64_t)n;
        for (size_t j = pending; j < pending + (size_t)n; ++j) if (buf[j] == '\n') ++c.l;
        size_t len = pending + (size_t)n, i = 0;
        /* 保留可能跨块的 UTF-8 序列尾巴。 */
        while (i + 4 <= len) {
            uint32_t cp;
            i += bw_utf8_decode(buf + i, len - i, &cp);
            wc_codepoint(&c, cp);
        }
        pending = len - i;
        memmove(buf, buf + i, pending);
    }
    for (size_t i = 0; i < pending;) {
        uint32_t cp;
        i += bw_utf8_decode(buf + i, pending - i, &cp);
        wc_codepoint(&c, cp);
    }
    if (c.column > c.longest) c.longest = c.column;
    return c;
}

static void print_counts(Tool *t, Counts c, unsigned flags, const char *name)
{
    uint64_t numbers[] = {c.l, c.w, c.m, c.c, c.longest};
    BwStrBuf line = {0};
    bool first = true, ok = true;
    for (unsigned i = 0; i < 5 && ok; ++i) if (flags & (1u << i)) {
        ok = bw_sb_appendf(&line, "%s%" PRIu64, first ? "" : " ", numbers[i]);
        first = false;
    }
    if (name) ok = ok && bw_sb_appendf(&line, " %s", name);
    if (ok && bw_sb_push_char(&line, '\n')) emit(t, line.data, line.len);
    else diagnostic(t, name, "memory exhausted", ENOMEM);
    bw_sb_destroy(&line);
}

int tool_wc(Tool *t, int argc, char **argv)
{
    unsigned flags = 0;
    bool options = true;
    int count = 0;
    const char *opts = "lwmcL";
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: wc [-lwmcL] [FILE]...\n  -l lines; -w words; -m characters; -c bytes; -L maximum line length\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                const char *p = strchr(opts, a[j]);
                if (!p) { diagnostic(t, a, "invalid option", 0); return 1; }
                flags |= 1u << (unsigned)(p - opts);
            }
        } else argv[count++] = a;
    }
    if (!flags) flags = 11;
    Counts total = {0};
    for (int i = 0; i < (count ? count : 1) && !t->output_failed; ++i) {
        const char *path = count ? argv[i] : "-";
        BwFd *fd = input(t, path);
        if (!fd) continue;
        Counts c = count_stream(t, fd, path);
        bw_fd_release(fd);
        print_counts(t, c, flags, count ? path : NULL);
        total.l += c.l; total.w += c.w; total.c += c.c; total.m += c.m;
        if (c.longest > total.longest) total.longest = c.longest;
    }
    if (count > 1) print_counts(t, total, flags, "total");
    return t->failed;
}
