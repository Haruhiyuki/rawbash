#include "tools.h"

bool separator(char c) { return c == '/' || c == '\\'; }

static bool drive(const char *s)
{
    return ((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z')) && s[1] == ':';
}

bool join_path(BwStrBuf *out, const char *dir, const char *name)
{
    bw_sb_clear(out);
#ifdef _WIN32
    const char slash = '\\';
    bool has_sep = *dir && separator(dir[strlen(dir) - 1]);
#else
    const char slash = '/';
    bool has_sep = *dir && dir[strlen(dir) - 1] == '/';
#endif
    return bw_sb_append_cstr(out, dir) &&
        (!*dir || has_sep || bw_sb_push_char(out, slash)) &&
        bw_sb_append_cstr(out, name);
}

/* 绝对路径的根边界：UNC 共享本身不应被当成待创建的父目录。 */
static size_t root_length(const char *p)
{
#ifdef _WIN32
    size_t start = 0;
    if (strlen(p) >= 4 && separator(p[0]) && separator(p[1]) &&
            p[2] == '?' && separator(p[3])) start = 4;
    if (drive(p + start)) return start + (separator(p[start + 2]) ? 3 : 2);
    if (start && strlen(p + start) >= 4 && !memcmp(p + start, "UNC\\", 4)) start += 4;
    else if (!start && separator(p[0]) && separator(p[1])) start = 2;
    else return separator(p[0]) ? 1 : 0;
    for (int part = 0; part < 2; ++part) {
        while (p[start] && !separator(p[start])) ++start;
        if (p[start]) ++start;
    }
    return start;
#else
    return p[0] == '/' ? 1 : 0;
#endif
}

static bool path_separator(char c)
{
#ifdef _WIN32
    return separator(c);
#else
    return c == '/';
#endif
}

bool make_directory(Tool *t, const char *path, bool parents)
{
    int e = 0;
    if (!parents) {
        if (bw_pal_mkdir(t->cwd, path, &e)) return true;
        diagnostic(t, path, "cannot create directory", e);
        return false;
    }
    BwStrBuf full = {0};
    bool ok = false;
    if (!*path || !bw_pal_resolve_path(t->cwd, path, &full)) {
        diagnostic(t, path, "invalid directory", EINVAL);
        goto done;
    }
    size_t root = root_length(full.data);
    for (size_t i = root; i <= full.len; ++i) {
        if (i < full.len && !path_separator(full.data[i])) continue;
        char saved = full.data[i];
        full.data[i] = 0;
        if (i > root && !bw_pal_mkdir(t->cwd, full.data, &e)) {
            BwStat st;
            if (!bw_pal_stat(t->cwd, full.data, true, &st) || !st.is_dir) {
                diagnostic(t, full.data, "cannot create directory", e);
                goto done;
            }
        }
        full.data[i] = saved;
    }
    BwStat st;
    ok = bw_pal_stat(t->cwd, full.data, true, &st) && st.is_dir;
    if (!ok) diagnostic(t, path, "Not a directory", ENOTDIR);
done:
    bw_sb_destroy(&full);
    return ok;
}

int tool_mkdir(Tool *t, int argc, char **argv)
{
    int count = 0;
    bool parents = false, options = true;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: mkdir [-p] DIRECTORY...\n  -p create missing parent directories\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                if (a[j] != 'p') { diagnostic(t, a, "invalid option", 0); return 1; }
                parents = true;
            }
        } else {
            if (!*a) { diagnostic(t, a, "empty directory name", EINVAL); return 1; }
            argv[count++] = a;
        }
    }
    if (!count) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    for (int i = 0; i < count; ++i) make_directory(t, argv[i], parents);
    return t->failed;
}

static void path_value(Tool *t, const char *s, size_t n, bool zero)
{
    emit(t, s, n);
    emit(t, zero ? "\0" : "\n", 1);
}

static void basename_one(Tool *t, const char *path, const char *suffix, bool zero)
{
    size_t n = strlen(path), start = drive(path) ? 2 : 0;
    while (n > start && separator(path[n - 1])) --n;
    if (n == start && path[n] && separator(path[n])) {
        path_value(t, path + n, 1, zero);
        return;
    }
    while (n > start && !separator(path[n - 1])) {
        size_t i = n;
        while (i > start && !separator(path[i - 1])) --i;
        start = i;
        break;
    }
    size_t len = n - start;
    if (suffix) {
        size_t sn = strlen(suffix);
        if (sn < len && !memcmp(path + n - sn, suffix, sn)) len -= sn;
    }
    path_value(t, path + start, len, zero);
}

int tool_basename(Tool *t, int argc, char **argv)
{
    bool all = false, zero = false, options = true;
    const char *suffix = NULL;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: basename NAME [SUFFIX] | -a NAME...\n  -a multiple names; -s SUFFIX remove suffix; -z NUL terminator\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                if (a[j] == 'a') all = true;
                else if (a[j] == 'z') zero = true;
                else if (a[j] == 's') {
                    if (a[j + 1]) suffix = a + j + 1;
                    else if (++i < argc) suffix = argv[i];
                    else { diagnostic(t, a, "missing suffix", 0); return 1; }
                    all = true;
                    break;
                } else { diagnostic(t, a, "invalid option", 0); return 1; }
            }
        } else argv[count++] = a;
    }
    if (!count || (!all && count > 2)) { diagnostic(t, NULL, "wrong number of operands", 0); return 1; }
    if (!all && count == 2) suffix = argv[--count];
    for (int i = 0; i < count; ++i) basename_one(t, argv[i], suffix, zero);
    return t->failed;
}

static size_t path_root_len(const char *path)
{
    size_t n = strlen(path);
    if (n >= 4 && separator(path[0]) && separator(path[1]) &&
            (path[2] == '?' || path[2] == '.') && separator(path[3])) {
        if (n >= 8 && (path[4] == 'U' || path[4] == 'u') && (path[5] == 'N' || path[5] == 'n') &&
                (path[6] == 'C' || path[6] == 'c') && separator(path[7])) {
            size_t i = 8;
            while (i < n && !separator(path[i])) ++i;
            if (i < n && separator(path[i])) ++i;
            while (i < n && !separator(path[i])) ++i;
            if (i < n && separator(path[i])) ++i;
            return i;
        }
        if (n >= 6 && drive(path + 4)) return (n >= 7 && separator(path[6])) ? 7 : 6;
        return 4;
    }
    if (n >= 2 && separator(path[0]) && separator(path[1]) && !separator(path[2])) {
        size_t i = 2;
        while (i < n && !separator(path[i])) ++i;
        if (i < n && separator(path[i])) {
            ++i;
            while (i < n && !separator(path[i])) ++i;
            if (i < n && separator(path[i])) ++i;
            return i;
        }
    }
    size_t root = drive(path) ? 2 : 0;
    if (separator(path[root])) ++root;
    return root;
}

static void dirname_one(Tool *t, const char *path, bool zero)
{
    size_t n = strlen(path), root = path_root_len(path);
    while (n > root && separator(path[n - 1])) --n;
    while (n > root && !separator(path[n - 1])) --n;
    while (n > root && separator(path[n - 1])) --n;
    if (!n) path_value(t, ".", 1, zero);
    else path_value(t, path, n, zero);
}

int tool_dirname(Tool *t, int argc, char **argv)
{
    bool zero = false, options = true;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: dirname [-z] NAME...\n  -z end each output with NUL\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) {
                if (a[j] != 'z') { diagnostic(t, a, "invalid option", 0); return 1; }
                zero = true;
            }
        } else argv[count++] = a;
    }
    if (!count) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    for (int i = 0; i < count; ++i) dirname_one(t, argv[i], zero);
    return t->failed;
}
