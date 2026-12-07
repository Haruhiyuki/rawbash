#include "pal/bw_pal_codec.h"
#include "base/bw_utf8.h"
#include <stdlib.h>
#include <string.h>

static bool valid_utf8(const char *s, size_t n)
{
    if (!s) return n == 0;
    while (n) {
        uint32_t cp;
        size_t k = bw_utf8_decode(s, n, &cp);
        if (!k || !cp || (cp == 0xfffd &&
            (k != 3 || memcmp(s, "\xef\xbf\xbd", 3)))) return false;
        s += k;
        n -= k;
    }
    return true;
}

static BwCodecStatus finish_cmd(BwStrBuf *s, size_t max, uint16_t **out, size_t *len)
{
    if (!out || !len) return BW_CODEC_ERR_INVALID;
    if (!bw_utf8_to_utf16(s->data ? s->data : "", s->len, out, len))
        return BW_CODEC_ERR_OOM;
    if (*len >= max) {
        free(*out);
        *out = NULL;
        *len = 0;
        return BW_CODEC_ERR_TOO_LONG;
    }
    return BW_CODEC_OK;
}

static bool repeat(BwStrBuf *b, char ch, size_t n)
{
    while (n--) if (!bw_sb_push_char(b, ch)) return false;
    return true;
}

static bool ucrt_arg(BwStrBuf *b, const char *s, bool first)
{
    bool quote = !*s || strpbrk(s, " \t\"") != NULL;
    if (!quote) return bw_sb_append_cstr(b, s);
    if (!bw_sb_push_char(b, '"')) return false;
    /* argv[0] 由 CRT 特殊规则解析，不对反斜杠进行转义。 */
    if (first) return bw_sb_append_cstr(b, s) && bw_sb_push_char(b, '"');
    while (*s) {
        size_t n = 0;
        while (*s == '\\') { n++; s++; }
        if (!repeat(b, '\\', n) ||
            ((*s == '"' || !*s) && !repeat(b, '\\', n))) return false;
        if (*s == '"' && !bw_sb_push_char(b, '\\')) return false;
        if (*s && !bw_sb_push_char(b, *s++)) return false;
    }
    return bw_sb_push_char(b, '"');
}

BwCodecStatus bw_win_encode_argv_ucrt(const char *const *argv, size_t argc, uint16_t **out, size_t *len)
{
    if (!out || !len) return BW_CODEC_ERR_INVALID;
    *out = NULL; *len = 0;
    if (!argv || !argc) return BW_CODEC_ERR_INVALID;
    BwStrBuf b;
    bw_sb_init(&b);
    BwCodecStatus rc = BW_CODEC_OK;
    for (size_t i = 0; i < argc; i++) {
        if (!argv[i] || !valid_utf8(argv[i], strlen(argv[i])) ||
            (i == 0 && strchr(argv[i], '"'))) { rc = BW_CODEC_ERR_INVALID; break; }
        if ((i && !bw_sb_push_char(&b, ' ')) || !ucrt_arg(&b, argv[i], i == 0)) {
            rc = BW_CODEC_ERR_OOM; break;
        }
        if (b.len > 32767u * 4u) { rc = BW_CODEC_ERR_TOO_LONG; break; }
    }
    if (rc == BW_CODEC_OK) rc = finish_cmd(&b, 32767, out, len);
    bw_sb_destroy(&b);
    return rc;
}

static bool safe_batch_path(const char *s)
{
    if (!s || !valid_utf8(s, strlen(s))) return false;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        /* 路径允许合法的括号，但仍拒绝批处理敏感字符。 */
        if ((c < 32 && c != '\t') || c == 127 || strchr("\"%!^&|<>", c)) return false;
    }
    return true;
}

static bool safe_batch_arg(const char *s)
{
    return safe_batch_path(s) && !strpbrk(s, "()");
}

static bool batch_quoted(BwStrBuf *b, const char *s)
{
    return bw_sb_push_char(b, '"') && bw_sb_append_cstr(b, s) && bw_sb_push_char(b, '"');
}

BwCodecStatus bw_win_encode_cmd_batch(const char *cmd, const char *batch, const char *const *args, size_t argc, uint16_t **out, size_t *len)
{
    if (!out || !len) return BW_CODEC_ERR_INVALID;
    *out = NULL; *len = 0;
    if (!cmd || !*cmd || !batch || !*batch || (argc && !args)) return BW_CODEC_ERR_INVALID;
    if (!safe_batch_path(cmd) || !safe_batch_path(batch)) return BW_CODEC_ERR_UNSAFE_BATCH_CHAR;
    BwStrBuf b;
    bw_sb_init(&b);
    BwCodecStatus rc = BW_CODEC_OK;
    if (!batch_quoted(&b, cmd) || !bw_sb_append_cstr(&b, " /d /v:off /s /c \"") ||
        !batch_quoted(&b, batch)) rc = BW_CODEC_ERR_OOM;
    for (size_t i = 0; rc == BW_CODEC_OK && i < argc; i++) {
        if (!safe_batch_arg(args[i])) rc = BW_CODEC_ERR_UNSAFE_BATCH_CHAR;
        else if (!bw_sb_push_char(&b, ' ') || !batch_quoted(&b, args[i])) rc = BW_CODEC_ERR_OOM;
    }
    if (rc == BW_CODEC_OK && !bw_sb_push_char(&b, '"')) rc = BW_CODEC_ERR_OOM;
    if (rc == BW_CODEC_OK) rc = finish_cmd(&b, 8192, out, len);
    bw_sb_destroy(&b);
    return rc;
}

static const struct { uint16_t lower, upper; } upper_table[] = {
#include "bw_ordinal_upper.inc"
};

static uint16_t upper(uint16_t c)
{
    size_t lo = 0, hi = sizeof(upper_table) / sizeof(upper_table[0]);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (upper_table[mid].lower < c) lo = mid + 1;
        else if (upper_table[mid].lower > c) hi = mid;
        else return upper_table[mid].upper;
    }
    return c;
}

typedef struct { uint16_t *name, *value; size_t nl, vl, index; } EnvEntry;
static int env_cmp(const void *pa, const void *pb)
{
    const EnvEntry *a = pa, *b = pb;
    size_t i = 0;
    for (; i < a->nl && i < b->nl; i++) {
        uint16_t x = upper(a->name[i]), y = upper(b->name[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return a->nl == b->nl ? 0 : a->nl < b->nl ? -1 : 1;
}
static int env_sort(const void *pa, const void *pb)
{
    int rc = env_cmp(pa, pb);
    const EnvEntry *a = pa, *b = pb;
    return rc ? rc : a->index == b->index ? 0 : a->index < b->index ? -1 : 1;
}

BwCodecStatus bw_win_build_env_block(const BwEnvKV *items, size_t count, uint16_t **out, size_t *len)
{
    if (!out || !len) return BW_CODEC_ERR_INVALID;
    *out = NULL; *len = 0;
    if (count && !items) return BW_CODEC_ERR_INVALID;
    EnvEntry *e = calloc(count ? count : 1, sizeof(*e));
    if (!e) return BW_CODEC_ERR_OOM;
    BwCodecStatus rc = BW_CODEC_OK;
    for (size_t i = 0; i < count; i++) {
        const BwEnvKV *v = &items[i];
        if (!v->name_len || !valid_utf8(v->name, v->name_len) ||
            !valid_utf8(v->value, v->value_len) ||
            memchr(v->name + 1, '=', v->name_len - 1) ||
            (v->name[0] == '=' && !(v->name_len == 3 && v->name[2] == ':' &&
              ((v->name[1] >= 'A' && v->name[1] <= 'Z') || (v->name[1] >= 'a' && v->name[1] <= 'z'))))) {
            rc = BW_CODEC_ERR_INVALID; goto done;
        }
        e[i].index = i;
        if (!bw_utf8_to_utf16(v->name, v->name_len, &e[i].name, &e[i].nl) ||
            !bw_utf8_to_utf16(v->value ? v->value : "", v->value_len, &e[i].value, &e[i].vl)) {
            rc = BW_CODEC_ERR_OOM; goto done;
        }
    }
    qsort(e, count, sizeof(*e), env_sort);
    size_t total = count ? 1 : 2;
    for (size_t i = 0; i < count; i++) {
        if (i + 1 < count && !env_cmp(&e[i], &e[i+1])) continue;
        if (total > SIZE_MAX - 2 || e[i].nl > SIZE_MAX - total - 2 ||
            e[i].vl > SIZE_MAX - total - e[i].nl - 2) {
            rc = BW_CODEC_ERR_TOO_LONG; goto done;
        }
        total += e[i].nl + e[i].vl + 2;
    }
    *out = calloc(total, sizeof(**out));
    if (!*out) { rc = BW_CODEC_ERR_OOM; goto done; }
    *len = total;
    size_t pos = 0;
    for (size_t i = 0; i < count; i++) {
        if (i + 1 < count && !env_cmp(&e[i], &e[i+1])) continue;
        memcpy(*out + pos, e[i].name, e[i].nl * sizeof(**out)); pos += e[i].nl;
        (*out)[pos++] = '=';
        memcpy(*out + pos, e[i].value, e[i].vl * sizeof(**out)); pos += e[i].vl + 1;
    }
done:
    for (size_t i = 0; i < count; i++) { free(e[i].name); free(e[i].value); }
    free(e);
    return rc;
}

static bool slash(char c) { return c == '/' || c == '\\'; }
static bool drive(const char *s) {
    return ((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z')) && s[1] == ':';
}
/* 返回绝对根长度（含根后的分隔符，若存在）。 */
static size_t root_len(const char *s)
{
    if (drive(s) && slash(s[2])) return 3;
    if (!slash(s[0]) || !slash(s[1])) return 0;
    size_t i = 2;
    size_t start = i;
    while (s[i] && !slash(s[i])) i++;
    if (i == start || !s[i]) return 0;
    i++; start = i;
    while (s[i] && !slash(s[i])) i++;
    if (i == start) return 0;
    return i + (s[i] != 0);
}

static BwCodecStatus normalize_prefix(BwStrBuf *b, const char *s)
{
    if (!bw_sb_append_cstr(b, s)) return BW_CODEC_ERR_OOM;
    for (size_t i = 0; i < b->len; i++) if (b->data[i] == '/') b->data[i] = '\\';
    if (!strncmp(b->data, "\\\\?\\", 4)) {
        size_t skip = 4;
        if (b->len >= 8 && upper((uint16_t)(unsigned char)b->data[4]) == 'U' &&
            upper((uint16_t)(unsigned char)b->data[5]) == 'N' &&
            upper((uint16_t)(unsigned char)b->data[6]) == 'C' && b->data[7] == '\\') {
            skip = 6;
            b->data[6] = '\\';
        } else if (!drive(b->data+4) || !slash(b->data[6])) {
            return BW_CODEC_ERR_INVALID;
        }
        memmove(b->data, b->data+skip, b->len-skip+1);
        b->len -= skip;
    } else if (!strncmp(b->data, "\\\\.\\", 4)) {
        /* 不接受设备命名空间；这里只解析文件系统路径。 */
        return BW_CODEC_ERR_INVALID;
    }
    return BW_CODEC_OK;
}

BwCodecStatus bw_win_resolve_path(const char *cwd, const char *path, bool prefix, BwStrBuf *out)
{
    if (!path || !out || (cwd && !valid_utf8(cwd, strlen(cwd))) ||
        !valid_utf8(path, strlen(path))) return BW_CODEC_ERR_INVALID;
    BwStrBuf c, p, full, norm;
    bw_sb_init(&c); bw_sb_init(&p); bw_sb_init(&full); bw_sb_init(&norm);
    BwCodecStatus rc = BW_CODEC_ERR_OOM;
    if (cwd && *cwd) {
        rc = normalize_prefix(&c, cwd);
        if (rc != BW_CODEC_OK) goto done;
    }
    rc = normalize_prefix(&p, path);
    if (rc != BW_CODEC_OK) goto done;
    rc = BW_CODEC_ERR_OOM;
    const char *s = p.data ? p.data : "";
    const char *base = c.data ? c.data : "";
    size_t cr = root_len(base), pr = root_len(s);
    if (pr) {
        if (!bw_sb_append_cstr(&full, s)) goto done;
    } else {
        if (!cr || (slash(s[0]) && slash(s[1]))) { rc = BW_CODEC_ERR_INVALID; goto done; }
        if (drive(s)) {
            if (!drive(base) || upper((uint16_t)s[0]) != upper((uint16_t)base[0])) {
                rc = BW_CODEC_ERR_INVALID; goto done;
            }
            s += 2;
        }
        size_t n = slash(s[0]) ? cr : c.len;
        if (!bw_sb_append(&full, base, n) ||
            !bw_sb_push_char(&full, '\\') || !bw_sb_append_cstr(&full, s)) goto done;
    }
    size_t root = root_len(full.data);
    if (!root) { rc = BW_CODEC_ERR_INVALID; goto done; }
    if (full.data[0] == '\\' && full.data[1] == '\\') {
        const char *share = strchr(full.data + 2, '\\') + 1;
        size_t n = strcspn(share, "\\");
        while (n && (share[n-1] == '.' || share[n-1] == ' ')) --n;
        /* UNC 的 PIPE 共享不是文件系统，禁止绕过端点登记与 SQOS 检查。 */
        if (n == 4 && upper((uint16_t)(unsigned char)share[0]) == 'P' &&
            upper((uint16_t)(unsigned char)share[1]) == 'I' &&
            upper((uint16_t)(unsigned char)share[2]) == 'P' &&
            upper((uint16_t)(unsigned char)share[3]) == 'E') {
            rc = BW_CODEC_ERR_INVALID; goto done;
        }
    }
    if (!bw_sb_append(&norm, full.data, root)) goto done;
    for (size_t i = root; i < full.len;) {
        while (i < full.len && slash(full.data[i])) i++;
        size_t j = i;
        while (i < full.len && !slash(full.data[i])) i++;
        size_t n = i - j;
        if (!n || (n == 1 && full.data[j] == '.')) continue;
        if (n == 2 && !memcmp(full.data + j, "..", 2)) {
            while (norm.len > root && norm.data[norm.len-1] != '\\') norm.len--;
            if (norm.len > root) norm.len--;
            norm.data[norm.len] = 0;
            continue;
        }
        if (norm.data[norm.len-1] != '\\' && !bw_sb_push_char(&norm, '\\')) goto done;
        if (!bw_sb_append(&norm, full.data+j, n)) goto done;
    }
    uint16_t *wide = NULL;
    size_t wn = 0;
    if (!bw_utf8_to_utf16(norm.data, norm.len, &wide, &wn)) goto done;
    free(wide);
    bool extended = prefix && (wn >= 240 ||
        (slash(path[0]) && slash(path[1]) && path[2] == '?' && slash(path[3])));
    size_t added = extended ? (norm.data[0] == '\\' ? 6u : 4u) : 0;
    if (wn >= 32767u - added) { rc = BW_CODEC_ERR_TOO_LONG; goto done; }
    bw_sb_clear(out);
    if (extended) {
        if (norm.data[0] == '\\') {
            if (!bw_sb_append_cstr(out, "\\\\?\\UNC\\") || !bw_sb_append_cstr(out, norm.data+2)) goto done;
        } else if (!bw_sb_append_cstr(out, "\\\\?\\") || !bw_sb_append_cstr(out, norm.data)) goto done;
    } else if (!bw_sb_append_cstr(out, norm.data)) goto done;
    rc = BW_CODEC_OK;
done:
    bw_sb_destroy(&c); bw_sb_destroy(&p); bw_sb_destroy(&full); bw_sb_destroy(&norm);
    return rc;
}

bool bw_is_dev_null_target(const char *p, size_t n)
{
    return p && n == 9 && !memcmp(p, "/dev/null", 9);
}

static bool ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }
bool bw_parse_shebang(const char *data, size_t len, BwStrBuf *interp, BwStrBuf *arg)
{
    bw_sb_clear(interp); bw_sb_clear(arg);
    if (!data || len < 2 || memcmp(data, "#!", 2)) return false;
    size_t end = 2, i = 2;
    while (end < len && data[end] != '\n') {
        if (!data[end]) return false;
        end++;
    }
    while (end > i && ws(data[end-1])) end--;
    while (i < end && ws(data[i])) i++;
    size_t start = i;
    while (i < end && !ws(data[i])) i++;
    if (start == i || !bw_sb_append(interp, data+start, i-start)) return false;
    while (i < end && ws(data[i])) i++;
    return bw_sb_append(arg, data+i, end-i);
}
