#include "tools.h"
#include <math.h>
#include <float.h>
#include <inttypes.h>

int tool_seq(Tool *t, int argc, char **argv);
int tool_sleep(Tool *t, int argc, char **argv);
int tool_env(Tool *t, int argc, char **argv);

static int invalid(Tool *t, const char *arg)
{
    diagnostic(t, arg, "invalid option or argument", EINVAL);
    return 1;
}

static bool digit(char c) { return c >= '0' && c <= '9'; }

/* 仅十进制有限数，允许科学记数法；返回未消费的后缀。 */
static bool decimal_value(const char *s, double *value, const char **suffix, int *precision)
{
    const char *p = s;
    if (*p == '+' || *p == '-') ++p;
    bool found = false;
    while (digit(*p)) { found = true; ++p; }
    int prec = 0;
    if (*p == '.') {
        ++p;
        while (digit(*p)) { found = true; if (prec < 10000) ++prec; ++p; }
    }
    if (!found) return false;
    if (*p == 'e' || *p == 'E') {
        ++p;
        bool neg = *p == '-';
        if (*p == '-' || *p == '+') ++p;
        if (!digit(*p)) return false;
        int exp = 0;
        while (digit(*p)) { if (exp < 10000) exp = exp * 10 + *p - '0'; ++p; }
        prec += neg ? exp : -exp;
    }
    char *end;
    errno = 0;
    double x = strtod(s, &end);
    if (end != p || errno == ERANGE || !isfinite(x)) return false;
    *value = x; *suffix = p;
    if (precision) *precision = prec > 0 ? prec : 0;
    return true;
}

/* 校验完整格式后才交给格式化函数：拒绝动态宽度、长度修饰、位置参数及多转换。 */
static bool format_valid(const char *fmt)
{
    unsigned conversions = 0;
    for (const char *p = fmt; *p; ++p) {
        if (*p != '%') continue;
        ++p;
        if (*p == '%') continue;
        if (++conversions > 1) return false;
        while (*p && strchr("-+ #0", *p)) ++p;
        unsigned width = 0;
        while (digit(*p)) {
            width = width * 10 + (unsigned)(*p++ - '0');
            if (width > 10000) return false;
        }
        if (*p == '.') {
            ++p;
            unsigned prec = 0;
            while (digit(*p)) {
                prec = prec * 10 + (unsigned)(*p++ - '0');
                if (prec > 10000) return false;
            }
        }
        if (!*p || !strchr("eEfFgG", *p)) return false;
    }
    return conversions == 1;
}

static bool integer_value(const char *s, int64_t *value)
{
    const char *p = s;
    if (*p == '+' || *p == '-') ++p;
    if (!digit(*p)) return false;
    while (digit(*p)) ++p;
    if (*p) return false;
    errno = 0;
    intmax_t n = strtoimax(s, NULL, 10);
    if (errno == ERANGE || n < INT64_MIN || n > INT64_MAX) return false;
    *value = (int64_t)n;
    return true;
}

static int seq_integer(Tool *t, int count, char **argv, const int64_t *values,
                       const char *sep, bool equal)
{
    int64_t first = count >= 2 ? values[0] : 1;
    int64_t step = count == 3 ? values[1] : 1;
    int64_t last = values[count - 1];
    if (!step) return invalid(t, NULL);
    if (step > 0 ? first > last : first < last) return 0;
    int width = 0;
    if (equal) {
        const char *bounds[] = {count >= 2 ? argv[0] : "1", argv[count - 1]};
        for (size_t i = 0; i < 2; ++i) {
            size_t n = strlen(bounds[i] + (bounds[i][0] == '+'));
            if (n > 10000) return invalid(t, NULL);
            if ((int)n > width) width = (int)n;
        }
    }
    bool printed = false;
    for (int64_t x = first; !t->output_failed;) {
        BwStrBuf line = {0};
        if (!bw_sb_appendf(&line, "%0*" PRId64, width, x)) {
            diagnostic(t, NULL, "formatting failed", ENOMEM);
            bw_sb_destroy(&line);
            break;
        }
        if (printed) say(t, sep);
        emit(t, line.data, line.len);
        bw_sb_destroy(&line);
        printed = true;
        /* 无符号距离即为两个有序端点之间的数学差值，避免有符号溢出。 */
        uint64_t distance = step > 0 ? (uint64_t)last - (uint64_t)x : (uint64_t)x - (uint64_t)last;
        uint64_t stride = step > 0 ? (uint64_t)step : 0 - (uint64_t)step;
        if (stride > distance) break;
        x += step;
    }
    if (printed) say(t, "\n");
    return t->failed;
}

int tool_seq(Tool *t, int argc, char **argv)
{
    const char *sep = "\n", *fmt = NULL;
    bool equal = false, options = true;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: seq [-w] [-s STRING] [-f FORMAT] [FIRST [INCREMENT]] LAST\n  -w equal width; -s separator; -f numeric format\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1] && !digit(a[1]) && a[1] != '.') {
            for (size_t j = 1; a[j]; ++j) {
                if (a[j] == 'w') equal = true;
                else if (a[j] == 's' || a[j] == 'f') {
                    const char *v = a[j+1] ? a+j+1 : (++i < argc ? argv[i] : NULL);
                    if (!v) return invalid(t, a);
                    if (a[j] == 's') sep = v; else fmt = v;
                    break;
                } else return invalid(t, a);
            }
        } else argv[count++] = a;
    }
    if (!count || count > 3 || (fmt && (equal || !format_valid(fmt)))) return invalid(t, fmt);
    int64_t integers[3];
    bool exact = !fmt;
    for (int i = 0; exact && i < count; ++i) exact = integer_value(argv[i], &integers[i]);
    if (exact) return seq_integer(t, count, argv, integers, sep, equal);
    double first = 1, step = 1, last, values[3];
    int precision[3] = {0};
    for (int i = 0; i < count; ++i) {
        const char *end;
        if (!decimal_value(argv[i], &values[i], &end, &precision[i]) || *end)
            return invalid(t, argv[i]);
    }
    if (count >= 2) first = values[0];
    if (count == 3) step = values[1];
    last = values[count - 1];
    if (step == 0) return invalid(t, NULL);
    int prec = count >= 2 ? precision[0] : 0;
    if (count == 3 && precision[1] > prec) prec = precision[1];
    if (!fmt && prec > 10000) return invalid(t, NULL);
    if (equal && (prec || trunc(last) != last)) return invalid(t, NULL);
    if ((step > 0 && first > last) || (step < 0 && first < last)) return 0;
    int width = 0;
    if (equal) {
        BwStrBuf a = {0}, b = {0};
        /* Windows UCRT 与 MinGW 80 位 long double ABI 不一致，统一使用标准 IEEE double。 */
        bool ok = bw_sb_appendf(&a, "%.0f", first) && bw_sb_appendf(&b, "%.0f", last);
        if (ok) width = (int)(a.len > b.len ? a.len : b.len);
        /* 整数文本显式指定的前导零也属于等宽输出宽度。 */
        const char *bounds[] = {count >= 2 ? argv[0] : "1", argv[count - 1]};
        for (size_t j = 0; j < sizeof(bounds) / sizeof(bounds[0]); ++j) {
            const char *v = bounds[j], *p = v;
            if (*p == '+') { ++v; ++p; }
            if (*p == '-') ++p;
            while (digit(*p)) ++p;
            if (!*p && p - v > width) {
                if (p - v > 10000) ok = false;
                else width = (int)(p - v);
            }
        }
        bw_sb_destroy(&a); bw_sb_destroy(&b);
        if (!ok) { diagnostic(t, NULL, "formatting failed", ENOMEM); return 1; }
    }
    bool printed = false;
    double prev = first;
    for (uint64_t i = 0; !t->output_failed; ++i) {
        double x = fma((double)i, step, first);
        /* 仅容许浮点表示误差，不将明显超出范围的值输出。 */
        double scale = fabs(first) + fabs(last) + fabs(x);
        double tolerance = scale * (8 * DBL_EPSILON);
        if (tolerance > fabs(step) * 0.25) tolerance = fabs(step) * 0.25;
        if (!isfinite(x) || (step > 0 ? x - last > tolerance : last - x > tolerance)) break;
        if (i && (step > 0 ? x <= prev : x >= prev)) {
            diagnostic(t, NULL, "increment too small", 0); break;
        }
        if (i && fabs(x - last) <= tolerance) x = last;
        else if (x == 0 || (i && fabs(x) <= tolerance)) x = 0; /* 消除计算舍入产生的负零。 */
        BwStrBuf line = {0};
        bool ok = fmt ? bw_sb_appendf(&line, fmt, x) :
            equal ? bw_sb_appendf(&line, "%0*.0f", width, x) :
            bw_sb_appendf(&line, "%.*f", prec, x);
        if (!ok) {
            diagnostic(t, NULL, "formatting failed", ENOMEM); bw_sb_destroy(&line); break;
        }
        if (printed) say(t, sep);
        emit(t, line.data, line.len);
        bw_sb_destroy(&line);
        printed = true; prev = x;
        if (x == last) break;
        if (i == UINT64_MAX) { diagnostic(t, NULL, "sequence length overflow", 0); break; }
    }
    if (printed) say(t, "\n");
    return t->failed;
}

int tool_sleep(Tool *t, int argc, char **argv)
{
    if (argc && !strcmp(argv[0], "--help")) return tool_help(t, "Usage: sleep NUMBER[SUFFIX]...\n  s seconds (default), m minutes, h hours, d days\n  --help  display this help and exit\n");
    int i = 0;
    if (argc && !strcmp(argv[0], "--")) ++i;
    if (i == argc) return invalid(t, NULL);
    double total = 0;
    for (; i < argc; ++i) {
        const char *end;
        double value;
        if (!decimal_value(argv[i], &value, &end, NULL) || value < 0) return invalid(t, argv[i]);
        double multiplier = 1000;
        if (*end) {
            if (end[1]) return invalid(t, argv[i]);
            switch (*end) {
                case 's': break;
                case 'm': multiplier *= 60; break;
                case 'h': multiplier *= 3600; break;
                case 'd': multiplier *= 86400; break;
                default: return invalid(t, argv[i]);
            }
        }
        total += value * multiplier;
        if (!isfinite(total) || total >= 18446744073709551616.0) return invalid(t, argv[i]);
    }
    total = ceil(total);
    if (total >= 18446744073709551616.0) return invalid(t, NULL);
    if (!bw_pal_sleep_ms((uint64_t)total, NULL)) {
        diagnostic(t, NULL, "wait failed", 0); return 1;
    }
    return 0;
}

typedef struct {
    BwEnvKV *items;
    size_t count, cap;
    bool failed;
} Environment;

static bool name_equal(const char *a, size_t an, const char *b, size_t bn)
{
    if (an != bn) return false;
    for (size_t i = 0; i < an; ++i) {
        unsigned char x = (unsigned char)a[i], y = (unsigned char)b[i];
#ifdef _WIN32
        if (x >= 'a' && x <= 'z') x = (unsigned char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (unsigned char)(y - 'a' + 'A');
#endif
        if (x != y) return false;
    }
    return true;
}

static size_t env_index(const Environment *e, const char *name, size_t len)
{
    for (size_t i = 0; i < e->count; ++i)
        if (name_equal(e->items[i].name, e->items[i].name_len, name, len)) return i;
    return e->count;
}

static void env_delete(Environment *e, size_t i)
{
    if (i == e->count) return;
    free((void *)e->items[i].name); free((void *)e->items[i].value);
    --e->count;
    memmove(e->items + i, e->items + i + 1, (e->count - i) * sizeof(*e->items));
}

static char *duplicate(const char *s, size_t len)
{
    if (len == SIZE_MAX) return NULL;
    char *p = malloc(len + 1);
    if (p) { memcpy(p, s, len); p[len] = 0; }
    return p;
}

static void env_set(const char *name, size_t nl, const char *value, size_t vl, void *ud)
{
    Environment *e = ud;
    if (e->failed) return;
    size_t i = env_index(e, name, nl);
#ifdef _WIN32
    if (name_equal(name, nl, "PATH", 4)) name = "PATH";
#endif
    char *n = duplicate(name, nl), *v = duplicate(value, vl);
    if (!n || !v) goto fail;
    if (i == e->count) {
        if (e->count == e->cap) {
            if (e->cap > SIZE_MAX / 2 / sizeof(*e->items)) goto fail;
            size_t cap = e->cap ? e->cap * 2 : 32;
            BwEnvKV *p = realloc(e->items, cap * sizeof(*e->items));
            if (!p) goto fail;
            e->items = p; e->cap = cap;
        }
        ++e->count;
    } else {
        free((void *)e->items[i].name); free((void *)e->items[i].value);
    }
    e->items[i] = (BwEnvKV){n, nl, v, vl};
    return;
fail:
    free(n); free(v); e->failed = true;
}

static const char *env_get(const Environment *e, const char *name)
{
    size_t i = env_index(e, name, strlen(name));
    return i < e->count ? e->items[i].value : NULL;
}

static int env_spawn(Tool *t, const Environment *e, size_t argc, const char *const *argv, unsigned depth)
{
    if (depth > 8) { diagnostic(t, argv[0], "interpreter recursion limit exceeded", 0); return 126; }
    BwStrBuf exe = {0}, interp = {0}, arg = {0};
    int error = 0, status = 126;
    BwExeKind kind = bw_pal_find_exe(t->cwd, argv[0], env_get(e, "PATH"), env_get(e, "PATHEXT"),
                                   &exe, &interp, &arg, &error);
    if (kind == BW_EXE_NONE) {
        status = error == ENOENT && !depth ? 127 : 126;
        diagnostic(t, argv[0], status == 127 ? "command not found" : "cannot execute", error);
    } else if (kind == BW_EXE_SHEBANG) {
        const char **args = calloc(argc + 3, sizeof(*args));
        if (args) {
            size_t n = 0;
            args[n++] = interp.data;
            if (arg.len) args[n++] = arg.data;
            args[n++] = exe.data;
            for (size_t i = 1; i < argc; ++i) args[n++] = argv[i];
            status = env_spawn(t, e, n, args, depth + 1);
            free(args);
        } else diagnostic(t, argv[0], "memory exhausted", ENOMEM);
    } else {
        BwSpawnOpts opts = {exe.data, argv, argc, t->cwd, e->items, e->count,
                            t->in, t->out, t->err, NULL, kind == BW_EXE_BATCH};
        BwProc *proc = bw_pal_spawn(&opts, &error);
        if (!proc) diagnostic(t, argv[0], "cannot execute", error);
        else {
            if (!bw_pal_wait(proc, NULL, &status, &error)) {
                diagnostic(t, argv[0], "wait failed", error); status = 126;
            }
            bw_pal_proc_destroy(proc);
        }
    }
    bw_sb_destroy(&exe); bw_sb_destroy(&interp); bw_sb_destroy(&arg);
    return status;
}

int tool_env(Tool *t, int argc, char **argv)
{
    bool clear = false;
    int i = 0, ndel = 0, status = 1;
    const char **deletes = calloc((size_t)argc + 1, sizeof(*deletes));
    Environment e = {0};
    if (!deletes) goto oom;
    for (; i < argc; ++i) {
        const char *a = argv[i];
        if (!strcmp(a, "--help")) { free(deletes); return tool_help(t, "Usage: env [-i] [-u NAME] [NAME=VALUE]... [COMMAND [ARG]...]\n  -i clear environment; -u NAME unset a variable\n  --help  display this help and exit\n"); }
        if (!strcmp(a, "--")) { ++i; break; }
        if (!strcmp(a, "-")) { clear = true; continue; }
        if (a[0] != '-') break;
        for (size_t j = 1; a[j]; ++j) {
            if (a[j] == 'i') clear = true;
            else if (a[j] == 'u') {
                const char *name = a[j+1] ? a+j+1 : (++i < argc ? argv[i] : "");
                if (!*name || strchr(name, '=')) { invalid(t, a); goto done; }
                deletes[ndel++] = name; break;
            } else { invalid(t, a); goto done; }
        }
    }
    if (!clear) bw_pal_iter_host_env(env_set, &e);
    if (e.failed) goto oom;
    for (int j = 0; j < ndel; ++j) env_delete(&e, env_index(&e, deletes[j], strlen(deletes[j])));
    for (; i < argc; ++i) {
        const char *eq = strchr(argv[i], '=');
        if (!eq) break;
        if (eq == argv[i]) { invalid(t, argv[i]); goto done; }
        env_set(argv[i], (size_t)(eq - argv[i]), eq + 1, strlen(eq + 1), &e);
        if (e.failed) goto oom;
    }
    if (i < argc) status = env_spawn(t, &e, (size_t)(argc - i), (const char *const *)(argv + i), 0);
    else {
        for (size_t j = 0; j < e.count && !t->output_failed; ++j) {
            emit(t, e.items[j].name, e.items[j].name_len); say(t, "=");
            emit(t, e.items[j].value, e.items[j].value_len); say(t, "\n");
        }
        status = t->failed;
    }
    goto done;
oom:
    diagnostic(t, NULL, "memory exhausted", ENOMEM);
done:
    while (e.count) env_delete(&e, e.count - 1);
    free(e.items); free(deletes);
    return status;
}
