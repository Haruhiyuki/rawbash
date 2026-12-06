#include "tools.h"
#include <time.h>

typedef struct {
    bool all, almost, long_format, human, directory, reverse, recursive, classify;
    bool printed, headings;
} ListOptions;

typedef struct {
    char **names;
    size_t n, cap;
    bool oom;
} Entries;

static bool collect(const char *name, bool is_dir, void *userdata)
{
    (void)is_dir;
    Entries *e = userdata;
    if (e->n == e->cap) {
        if (e->cap > SIZE_MAX / (2 * sizeof(*e->names))) goto fail;
        size_t cap = e->cap ? e->cap * 2 : 16;
        char **p = realloc(e->names, cap * sizeof(*p));
        if (!p) goto fail;
        e->names = p; e->cap = cap;
    }
    char *s = malloc(strlen(name) + 1);
    if (!s) goto fail;
    strcpy(s, name);
    e->names[e->n++] = s;
    return true;
fail:
    e->oom = true;
    return false;
}

static int compare_names(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int compare_reverse(const void *a, const void *b) { return compare_names(b, a); }

static void destroy_entries(Entries *e)
{
    for (size_t i = 0; i < e->n; ++i) free(e->names[i]);
    free(e->names);
}

static bool format_size(BwStrBuf *out, uint64_t size, bool human)
{
    if (!human || size < 1024) return bw_sb_appendf(out, "%" PRIu64, size);
    const char *units = " KMGTPE";
    unsigned unit = 0;
    double value = (double)size;
    while (value >= 1024 && unit < 6) { value /= 1024; ++unit; }
    if (value < 10) return bw_sb_appendf(out, "%.1f%c", value, units[unit]);
    return bw_sb_appendf(out, "%.0f%c", value, units[unit]);
}

static void display(Tool *t, const ListOptions *o, const char *name, const BwStat *st)
{
    BwStrBuf line = {0};
    bool ok = true;
    if (o->long_format) {
        char mode[] = "----------";
        if (st->is_symlink) memcpy(mode, "lrwxrwxrwx", 10);
        else {
            mode[0] = st->is_dir ? 'd' : '-';
            if (st->readable) mode[1] = mode[4] = mode[7] = 'r';
            if (st->writable) mode[2] = 'w';
            if (st->executable || st->is_dir) mode[3] = mode[6] = mode[9] = 'x';
        }
        time_t sec = (time_t)st->mtime_sec;
        struct tm *utc = gmtime(&sec);
        char stamp[32] = "0000-00-00 00:00";
        if (utc) (void)strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", utc);
        ok = bw_sb_appendf(&line, "%s ", mode) &&
            format_size(&line, st->size, o->human) &&
            bw_sb_appendf(&line, " %s ", stamp);
    }
    ok = ok && bw_sb_append_cstr(&line, name) &&
        (!o->classify || !st->is_dir || bw_sb_push_char(&line, '/')) &&
        bw_sb_push_char(&line, '\n');
    if (ok) emit(t, line.data, line.len);
    else diagnostic(t, name, "memory exhausted", ENOMEM);
    bw_sb_destroy(&line);
}

static bool visible(const ListOptions *o, const char *name, const BwStat *st)
{
    if (o->all) return true;
    if (o->almost) return strcmp(name, ".") && strcmp(name, "..");
    return name[0] != '.' && !st->is_hidden;
}

static bool entry_stat(Tool *t, const char *dir, const char *name, BwStrBuf *path, BwStat *st)
{
    if (!join_path(path, dir, name)) {
        diagnostic(t, dir, "memory exhausted", ENOMEM);
        return false;
    }
    if (!bw_pal_stat(t->cwd, path->data, false, st)) {
        diagnostic(t, path->data, "cannot access file", 0);
        return false;
    }
    return true;
}

static void list_directory(Tool *t, ListOptions *o, const char *dir, unsigned depth)
{
    BwStat root;
    if (!bw_pal_stat(t->cwd, dir, false, &root) || !root.is_dir || root.is_symlink) {
        diagnostic(t, dir, "not a traversable directory", ENOTDIR);
        return;
    }
    if (depth > 64) { diagnostic(t, dir, "recursion depth exceeds 64", 0); return; }
    Entries e = {0};
    BwStrBuf resolved = {0}, path = {0};
    const char *base_dir = bw_pal_resolve_path(t->cwd, dir, &resolved) ? resolved.data : dir;
    if (o->headings) {
        if (o->printed) say(t, "\n");
        say(t, dir); say(t, ":\n");
    }
    o->printed = true;
    if (o->all) { collect(".", true, &e); collect("..", true, &e); }
    if (!e.oom && !bw_pal_readdir(t->cwd, base_dir, collect, &e))
        diagnostic(t, dir, "cannot read directory", 0);
    if (e.oom) { diagnostic(t, dir, "memory exhausted", ENOMEM); goto done; }
    if (e.n > 1) qsort(e.names, e.n, sizeof(*e.names), o->reverse ? compare_reverse : compare_names);
    for (size_t i = 0; i < e.n && !t->output_failed; ++i) {
        BwStat st;
        if (entry_stat(t, base_dir, e.names[i], &path, &st) && visible(o, e.names[i], &st))
            display(t, o, e.names[i], &st);
    }
    if (o->recursive) for (size_t i = 0; i < e.n && !t->output_failed; ++i) {
        const char *name = e.names[i];
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        BwStat st;
        if (entry_stat(t, base_dir, name, &path, &st) && visible(o, name, &st) &&
                st.is_dir && !st.is_symlink) {
            BwStrBuf child = {0};
            if (!join_path(&child, dir, name)) diagnostic(t, dir, "memory exhausted", ENOMEM);
            else list_directory(t, o, child.data, depth + 1);
            bw_sb_destroy(&child);
        }
    }
done:
    destroy_entries(&e);
    bw_sb_destroy(&resolved);
    bw_sb_destroy(&path);
}

int tool_ls(Tool *t, int argc, char **argv)
{
    ListOptions o = {0};
    bool options = true;
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) { return tool_help(t, "Usage: ls [-aAlhdrRF] [FILE]...\n  -a/-A show hidden entries; -l long format; -h human sizes; -d directory itself; -r reverse; -R recursive; -F classify\n  --help  display this help and exit\n"); }
        if (options && !strcmp(a, "--")) options = false;
        else if (options && a[0] == '-' && a[1]) {
            for (size_t j = 1; a[j]; ++j) switch (a[j]) {
                case 'a': o.all = true; o.almost = false; break;
                case 'A': o.almost = true; o.all = false; break;
                case '1': o.long_format = false; break;
                case 'l': o.long_format = true; break;
                case 'h': o.human = true; break;
                case 'd': o.directory = true; break;
                case 'r': o.reverse = true; break;
                case 'R': o.recursive = true; break;
                case 'F': o.classify = true; break;
                default: diagnostic(t, a, "invalid option", 0); return 1;
            }
        } else argv[count++] = a;
    }
    char *default_paths[] = {"."};
    if (!count) { argv = default_paths; count = 1; }
    if (count > 1) qsort(argv, (size_t)count, sizeof(*argv), o.reverse ? compare_reverse : compare_names);
    o.headings = count > 1 || o.recursive;
    /* 先输出普通文件，再输出目录组；显式参数不受隐藏属性过滤。 */
    for (int i = 0; i < count && !t->output_failed; ++i) {
        BwStat st;
        if (!bw_pal_stat(t->cwd, argv[i], false, &st)) {
            diagnostic(t, argv[i], "cannot access file", 0);
            argv[i] = NULL;
        } else if (o.directory || !st.is_dir || st.is_symlink) {
            display(t, &o, argv[i], &st);
            o.printed = true;
            argv[i] = NULL;
        }
    }
    for (int i = 0; i < count && !t->output_failed; ++i)
        if (argv[i]) list_directory(t, &o, argv[i], 0);
    return t->failed;
}
