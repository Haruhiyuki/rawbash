#include "tools.h"

#define FS_MAX_DEPTH 64u

typedef struct {
    bool force, recursive, empty_dir, verbose, no_clobber;
    bool parents, no_create, missing, quiet, zero, temp_dir, exclusive, moving;
    const char *target;
} FsOptions;

/* 完整解析选项后才允许任何文件系统副作用；参数表由调用者提供。 */
static int parse_options(Tool *t, int argc, char **argv, const char *allowed,
                         char target_option, FsOptions *o, const char *usage)
{
    int count = 0;
    bool options = true;
    for (int i = 0; i < argc; ++i) {
        char *a = argv[i];
        if (options && !strcmp(a, "--help")) return tool_help(t, usage) ? -1 : -2;
        if (options && !strcmp(a, "--")) { options = false; continue; }
        if (!options || a[0] != '-' || !a[1]) {
            argv[count++] = a;
            continue;
        }
        for (size_t j = 1; a[j]; ++j) {
            char c = a[j];
            if (!strchr(allowed, c)) {
                diagnostic(t, a, "invalid option", 0);
                return -1;
            }
            if (target_option && c == target_option) {
                const char *value = a[j + 1] ? a + j + 1 : (++i < argc ? argv[i] : NULL);
                if (!value || !*value || !strcmp(value, "--") || o->target) {
                    diagnostic(t, a, "missing or duplicate target directory", EINVAL);
                    return -1;
                }
                o->target = value;
                break;
            }
            switch (c) {
                case 'f': o->force = true; o->no_clobber = false; break;
                case 'n': o->no_clobber = true; o->force = false; break;
                case 'r': case 'R': o->recursive = true; break;
                case 'd': o->empty_dir = true; break;
                case 'v': o->verbose = true; break;
                case 'p': o->parents = true; break;
                case 'c': o->no_create = true; break;
                case 'm': o->missing = true; break;
                case 'e': o->missing = false; break;
                case 'q': o->quiet = true; break;
                case 'z': o->zero = true; break;
                case 't': o->temp_dir = true; break;
                default: break;
            }
        }
    }
    return count;
}

static bool slash(char c) { return c == '/' || c == '\\'; }

static bool native_slash(char c)
{
#ifdef _WIN32
    return slash(c);
#else
    return c == '/';
#endif
}

static bool drive(const char *p)
{
    return ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':';
}

static char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

/* 包括扩展长度驱动器路径、UNC 共享根和设备路径前缀。 */
static size_t root_length(const char *p, size_t n)
{
    size_t i = 0;
    if (n >= 4 && slash(p[0]) && slash(p[1]) && (p[2] == '?' || p[2] == '.') && slash(p[3])) {
        i = 4;
        if (n >= i + 2 && drive(p + i)) {
            i += 2;
            while (i < n && slash(p[i])) ++i;
            return i;
        }
        if (n >= i + 4 && ascii_lower(p[i]) == 'u' && ascii_lower(p[i + 1]) == 'n' &&
            ascii_lower(p[i + 2]) == 'c' && slash(p[i + 3])) i += 4;
        else {
            /* Volume{GUID} 等设备根也不得递归删除。 */
            while (i < n && !slash(p[i])) ++i;
            while (i < n && slash(p[i])) ++i;
            return i;
        }
    } else if (n >= 2 && drive(p)) {
        i = 2;
        while (i < n && slash(p[i])) ++i;
        return i;
    } else if (n >= 2 && slash(p[0]) && slash(p[1]) && (n == 2 || !slash(p[2]))) {
        i = 2;
    } else {
        while (i < n && slash(p[i])) ++i;
        return i;
    }
    for (int part = 0; part < 2; ++part) {
        while (i < n && !slash(p[i])) ++i;
        while (i < n && slash(p[i])) ++i;
    }
    return i;
}

static bool protected_path(const char *path)
{
    size_t n = strlen(path);
    size_t root = root_length(path, n);
    while (n > root && slash(path[n - 1])) --n;
    if (n <= root) return true;
    size_t start = n;
    while (start > root && !slash(path[start - 1])) --start;
#ifdef _WIN32
    /* 非扩展 Win32 路径可能折叠末段的空格或点；保守拒绝这种歧义。 */
    size_t i = start;
    while (i < n && (path[i] == '.' || path[i] == ' ')) ++i;
    if (i == n) return true;
#endif
    return (n - start == 1 && path[start] == '.') ||
           (n - start == 2 && path[start] == '.' && path[start + 1] == '.');
}

static bool guard_delete(Tool *t, const char *path)
{
    BwStrBuf full = {0};
    bool ok = !protected_path(path) &&
        bw_pal_resolve_path(t->cwd, path, &full) && !protected_path(full.data);
    bw_sb_destroy(&full);
    if (!ok) diagnostic(t, path, "refusing to operate on root, dot directory or invalid path", EINVAL);
    return ok;
}

static bool child_path(BwStrBuf *out, const char *parent, const char *child)
{
    bw_sb_clear(out);
    size_t n = strlen(parent);
#ifdef _WIN32
    const char sep = '\\';
#else
    const char sep = '/';
#endif
    return bw_sb_append_cstr(out, parent) &&
           (!n || native_slash(parent[n - 1]) || bw_sb_push_char(out, sep)) &&
           bw_sb_append_cstr(out, child);
}

static void show_path(Tool *t, const char *path, bool zero)
{
    say(t, path);
    emit(t, zero ? "\0" : "\n", 1);
}

static void show_pair(Tool *t, const char *src, const char *dst)
{
    say(t, src);
    say(t, " -> ");
    show_path(t, dst, false);
}

static bool remove_one(Tool *t, const char *path, const FsOptions *o, unsigned depth);
static bool copy_one(Tool *t, const char *src, const char *dst, const FsOptions *o, unsigned depth);

typedef struct {
    Tool *t;
    const FsOptions *options;
    const char *src, *dst;
    unsigned depth;
    bool ok;
} Walk;

static void removed_path(const char *path, void *ud)
{
    show_path(ud, path, false);
}

static bool remove_one(Tool *t, const char *path, const FsOptions *o, unsigned depth)
{
    BwStat st;
    int e = 0;
    bool ok;
    if (o->recursive) {
        ok = bw_pal_remove_tree(t->cwd, path, o->force, o->verbose ? removed_path : NULL, t, &e);
        if (!ok) diagnostic(t, path, "cannot remove recursively", e);
        return ok;
    }
    if (depth >= FS_MAX_DEPTH) {
        diagnostic(t, path, "recursion depth limit exceeded", EINVAL);
        return false;
    }
    if (!bw_pal_stat(t->cwd, path, false, &st)) {
        /* stat 不返回错误码；unlink 不会递归，并可区分不存在与权限错误。 */
        ok = bw_pal_unlink(t->cwd, path, false, &e);
    } else if (st.is_symlink || !st.is_dir) {
        ok = bw_pal_unlink(t->cwd, path, o->force && st.is_regular, &e);
    } else {
        if (!o->recursive && !o->empty_dir) {
            diagnostic(t, path, "is a directory; use -r or -d", EISDIR);
            return false;
        }
        ok = bw_pal_rmdir(t->cwd, path, &e);
    }
    if (!ok && o->force && e == ENOENT) return true;
    if (!ok) diagnostic(t, path, "cannot remove", e);
    else if (o->verbose) show_path(t, path, false);
    return ok;
}

int tool_rm(Tool *t, int argc, char **argv)
{
    FsOptions o = {0};
    int n = parse_options(t, argc, argv, "frRdv", 0, &o, "Usage: rm [-frRdv] FILE...\n  -f ignore missing files; -r/-R recursive; -d remove empty directories; -v verbose\n  --help  display this help and exit\n");
    if (n < 0) return n == -2 ? 0 : 1;
    if (!n && !o.force) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    /* 所有请求根路径均预检，避免前项已删除才发现危险后项。 */
    for (int i = 0; i < n; ++i) if (!guard_delete(t, argv[i])) return 1;
    for (int i = 0; i < n; ++i) (void)remove_one(t, argv[i], &o, 0);
    return t->failed;
}

static bool equal_char(char a, char b)
{
#ifdef _WIN32
    if (slash(a) && slash(b)) return true;
    return ascii_lower(a) == ascii_lower(b);
#else
    return a == b;
#endif
}

/* 只比较完整路径组件，避免 foo 与 foobar 被误判为同一目录。 */
static bool same_or_below(const char *root, const char *path)
{
    size_t n = strlen(root);
    while (n && native_slash(root[n - 1])) --n;
    for (size_t i = 0; i < n; ++i) {
        if (!path[i] || !equal_char(root[i], path[i])) return false;
    }
    return !path[n] || native_slash(path[n]);
}

static bool parent_path(BwStrBuf *p)
{
#ifdef _WIN32
    size_t root = root_length(p->data, p->len);
#else
    size_t root = p->data[0] == '/' ? 1u : 0u;
#endif
    size_t n = p->len;
    while (n > root && native_slash(p->data[n - 1])) --n;
    while (n > root && !native_slash(p->data[n - 1])) --n;
    while (n > root && native_slash(p->data[n - 1])) --n;
    if (!n || n == p->len) return false;
    p->len = n;
    p->data[n] = 0;
    return true;
}

/* 目标尚不存在时，依次检查已存在的祖先的真实路径，以发现链接别名。 */
static bool safe_copy_dir(Tool *t, const char *src, const char *dst)
{
    BwStrBuf origin = {0}, target = {0}, canonical = {0};
    int e = 0;
    bool ok = false;
    if (!bw_pal_realpath(t->cwd, src, true, &origin, &e) ||
        !bw_pal_resolve_path(t->cwd, dst, &target)) {
        diagnostic(t, src, "cannot verify copy path", e);
        goto done;
    }
    do {
        if (bw_pal_realpath(t->cwd, target.data, true, &canonical, &e)) {
            if (same_or_below(origin.data, canonical.data)) {
                diagnostic(t, dst, "cannot copy a directory into itself", EINVAL);
                goto done;
            }
            ok = true;
            break;
        }
        if (e != ENOENT && e != ENOTDIR) break;
    } while (parent_path(&target));
    if (!ok) diagnostic(t, dst, "cannot verify destination parent", e);
done:
    bw_sb_destroy(&origin);
    bw_sb_destroy(&target);
    bw_sb_destroy(&canonical);
    return ok;
}

static bool copy_child(const char *name, bool is_dir, void *userdata)
{
    (void)is_dir;
    Walk *w = userdata;
    BwStrBuf s = {0}, d = {0};
    bool ok = child_path(&s, w->src, name) && child_path(&d, w->dst, name);
    if (!ok) diagnostic(w->t, w->src, "memory exhausted", ENOMEM);
    else ok = copy_one(w->t, s.data, d.data, w->options, w->depth + 1);
    bw_sb_destroy(&s);
    bw_sb_destroy(&d);
    if (!ok) w->ok = false;
    return true;
}

typedef struct MoveEntry {
    struct MoveEntry *next;
    char *name;
} MoveEntry;
typedef struct { MoveEntry *first, *last; bool ok; } MoveEntries;
static bool collect_move_entry(const char *name, bool dir, void *ud)
{
    (void)dir;
    MoveEntries *entries = ud;
    size_t n = strlen(name);
    MoveEntry *entry = malloc(sizeof(*entry)+n+1);
    if (!entry) { entries->ok = false; return false; }
    entry->next = NULL;
    entry->name = (char *)(entry + 1);
    memcpy(entry->name, name, n+1);
    if (entries->last) entries->last->next = entry;
    else entries->first = entry;
    entries->last = entry;
    return true;
}
static bool move_children(Tool *t, Walk *w)
{
    MoveEntries entries = {NULL, NULL, true};
    bool ok = bw_pal_readdir(t->cwd, w->src, collect_move_entry, &entries) && entries.ok;
    if (ok) {
        for (MoveEntry *entry = entries.first; entry; entry = entry->next)
            (void)copy_child(entry->name, false, w);
    }
    while (entries.first) {
        MoveEntry *entry = entries.first;
        entries.first = entry->next;
        free(entry);
    }
    return ok;
}

static bool copy_file(Tool *t, const char *src, const char *dst, bool exists, const FsOptions *o)
{
    int e = 0;
    BwFd *in = bw_fd_open_raw(t->cwd, src, BW_OPEN_READ, &e);
    BwFd *out = NULL;
    bool ok = false;
    if (!in) { diagnostic(t, src, "cannot open source", e); goto done; }
    if (exists && o->no_clobber) {
        BwFd *check = bw_fd_open_raw(t->cwd, dst, BW_OPEN_READ, NULL);
        bool same = check && bw_fd_same_file(in, check);
        bw_fd_release(check);
        if (same) diagnostic(t, dst, "source and destination are the same file", EINVAL);
        else ok = true;
        goto done;
    }
    out = bw_fd_open_raw(t->cwd, dst, (o->no_clobber || o->exclusive) && !exists ? BW_OPEN_WRITE_EXCL : BW_OPEN_RDWR, &e);
    if (!out && o->no_clobber && e == EEXIST) { ok = true; goto done; }
    if (!out && exists && o->force && !o->no_clobber) {
        /* 强制重建前也须确认旧目标不是源文件；无法读取身份时保守失败。 */
        BwFd *check = bw_fd_open_raw(t->cwd, dst, BW_OPEN_READ, NULL);
        bool distinct = check && !bw_fd_same_file(in, check);
        bool removed = distinct && bw_pal_unlink_same_file(t->cwd, dst, check, true, &e);
        bw_fd_release(check);
        if (!distinct) { diagnostic(t, dst, "cannot verify source and destination are distinct", EINVAL); goto done; }
        if (removed) out = bw_fd_open_raw(t->cwd, dst, BW_OPEN_WRITE_EXCL, &e);
    }
    if (!out) { diagnostic(t, dst, "cannot open destination", e); goto done; }
    if (bw_fd_same_file(in, out)) { diagnostic(t, dst, "source and destination are the same file", EINVAL); goto done; }
    if (!bw_fd_truncate(out, &e)) { diagnostic(t, dst, "cannot truncate destination", e); goto done; }
    unsigned char buf[16384];
    for (;;) {
        ptrdiff_t n = bw_fd_read(in, buf, sizeof(buf), &e);
        if (n < 0) { diagnostic(t, src, "read error", e); goto done; }
        if (!n) break;
        size_t pos = 0;
        while (pos < (size_t)n) {
            ptrdiff_t written = bw_fd_write(out, buf + pos, (size_t)n - pos, &e);
            if (written <= 0) { diagnostic(t, dst, "write error", e); goto done; }
            pos += (size_t)written;
        }
    }
    if (o->moving) {
        bw_fd_release(out); out = NULL;
        if (!bw_pal_unlink_same_file(t->cwd, src, in, false, &e)) {
            diagnostic(t, src, "source changed or removal failed; remaining source entries preserved", e); goto done;
        }
    }
    ok = true;
    if (o->verbose) show_pair(t, src, dst);
done:
    bw_fd_release(in);
    bw_fd_release(out);
    return ok;
}

static bool copy_one(Tool *t, const char *src, const char *dst, const FsOptions *o, unsigned depth)
{
    BwStat s, d;
    if (depth >= FS_MAX_DEPTH) {
        diagnostic(t, src, "recursion depth limit exceeded", EINVAL);
        return false;
    }
    if (!bw_pal_stat(t->cwd, src, false, &s)) {
        diagnostic(t, src, "cannot stat source", 0);
        return false;
    }
    /* PAL 没有复制链接原语：明确拒绝，绝不进入链接或 Junction。 */
    if (s.is_symlink || (!s.is_dir && !s.is_regular)) {
        diagnostic(t, src, "cannot copy symbolic link or special file", EINVAL);
        return false;
    }
    bool exists = bw_pal_stat(t->cwd, dst, false, &d);
    if (exists && o->exclusive) {
        diagnostic(t, dst, "cross-volume move destination exists", EEXIST);
        return false;
    }
    if (exists && (d.is_symlink || (!d.is_dir && !d.is_regular))) {
        if (o->no_clobber && !s.is_dir) return true;
        diagnostic(t, dst, "refusing to overwrite symbolic link or special file", EINVAL);
        return false;
    }
    if (!s.is_dir) {
        if (exists && d.is_dir) { diagnostic(t, dst, "destination is a directory", EISDIR); return false; }
        return copy_file(t, src, dst, exists, o);
    }
    if (!o->recursive) { diagnostic(t, src, "omitting directory (use -r)", EISDIR); return false; }
    if (!safe_copy_dir(t, src, dst)) return false;
    if (exists && !d.is_dir) { diagnostic(t, dst, "destination is not a directory", ENOTDIR); return false; }
    if (!exists) {
        int e = 0;
        if (!bw_pal_mkdir(t->cwd, dst, &e)) { diagnostic(t, dst, "cannot create directory", e); return false; }
        if (o->verbose) show_pair(t, src, dst);
    }
    Walk w = {t, o, src, dst, depth, true};
    if (!(o->moving ? move_children(t, &w) : bw_pal_readdir(t->cwd, src, copy_child, &w))) {
        diagnostic(t, src, "cannot read directory", 0);
        return false;
    }
    if (w.ok && o->moving) {
        int e = 0;
        if (!bw_pal_rmdir(t->cwd, src, &e)) { diagnostic(t, src, "cannot remove source directory; remaining entries preserved", e); return false; }
    }
    return w.ok;
}

static bool destination(Tool *t, BwStrBuf *out, const char *src, const char *dst, bool directory)
{
    if (!directory) return bw_sb_append_cstr(out, dst);
    size_t end = strlen(src);
#ifdef _WIN32
    size_t root = root_length(src, end);
#else
    size_t root = src[0] == '/' ? 1u : 0u;
#endif
    while (end > root && native_slash(src[end - 1])) --end;
    size_t start = end;
    while (start > root && !native_slash(src[start - 1])) --start;
    if (end == start || (end - start == 2 && !memcmp(src + start, "..", 2))) {
        diagnostic(t, src, "invalid source basename", EINVAL);
        return false;
    }
    BwStrBuf name = {0};
    bool ok = bw_sb_append(&name, src + start, end - start) && child_path(out, dst, name.data);
    bw_sb_destroy(&name);
    return ok;
}

static bool same_move_path(Tool *t, const char *src, const char *dst, bool dst_exists)
{
    BwStrBuf a = {0}, b = {0};
    bool same = bw_pal_resolve_path(t->cwd, src, &a) && bw_pal_resolve_path(t->cwd, dst, &b) &&
        same_or_below(a.data, b.data) && same_or_below(b.data, a.data);
    bw_sb_destroy(&a);
    bw_sb_destroy(&b);
    BwStat s, d;
    if (!same && dst_exists && bw_pal_stat(t->cwd, src, false, &s) && s.is_regular &&
        bw_pal_stat(t->cwd, dst, false, &d) && d.is_regular) {
        BwFd *f = bw_fd_open_raw(t->cwd, src, BW_OPEN_READ, NULL);
        BwFd *g = bw_fd_open_raw(t->cwd, dst, BW_OPEN_READ, NULL);
        same = f && g && bw_fd_same_file(f, g);
        bw_fd_release(f);
        bw_fd_release(g);
    }
    return same;
}

static bool move_one(Tool *t, const char *src, const char *dst, const FsOptions *o)
{
    BwStat s, d;
    if (!bw_pal_stat(t->cwd, src, false, &s)) {
        diagnostic(t, src, "cannot stat source", 0);
        return false;
    }
    bool exists = bw_pal_stat(t->cwd, dst, false, &d);
    if (same_move_path(t, src, dst, exists)) {
        diagnostic(t, src, "source and destination are the same file", EINVAL);
        return false;
    }
    if (o->no_clobber && exists) return true;
    int e = 0;
    if (!bw_pal_rename(t->cwd, src, dst, !o->no_clobber, &e)) {
        if (o->no_clobber && e == EEXIST) return true;
        if (e == EXDEV) {
            /* 逐项复制成功才移除源，目录仅执行非递归删除。 */
            FsOptions copy = *o;
            copy.recursive = true;
            copy.moving = true;
            copy.verbose = false;
            /* 不允许将跳过的文件或已存在的目录视为成功复制，随后误删源。 */
            copy.exclusive = o->no_clobber || s.is_dir;
            copy.no_clobber = false;
            copy.force = !o->no_clobber;
            if (!copy_one(t, src, dst, &copy, 0)) return false;
        } else
        {
            diagnostic(t, src, "cannot move", e);
            return false;
        }
    }
    if (o->verbose) show_pair(t, src, dst);
    return true;
}

static int transfer(Tool *t, int argc, char **argv, bool move)
{
    FsOptions o = {0};
    int n = parse_options(t, argc, argv, move ? "fntv" : "rRfnv", move ? 't' : 0, &o, move ? "Usage: mv [-fnv] SOURCE... DEST | -t DIR SOURCE...\n  -f force; -n no clobber; -v verbose; -t DIR target directory\n  --help  display this help and exit\n" : "Usage: cp [-rRfnv] SOURCE... DEST\n  -r/-R recursive; -f force; -n no clobber; -v verbose\n  --help  display this help and exit\n");
    if (n < 0) return n == -2 ? 0 : 1;
    if (n < (o.target ? 1 : 2)) { diagnostic(t, NULL, "missing source or destination operand", 0); return 1; }
    const char *dst = o.target ? o.target : argv[--n];
    if (!*dst) { diagnostic(t, dst, "empty destination path", EINVAL); return 1; }
    BwStat st;
    bool dir = bw_pal_stat(t->cwd, dst, true, &st) && st.is_dir;
    if (!move && dir && bw_pal_stat(t->cwd, dst, false, &st) && st.is_symlink) {
        diagnostic(t, dst, "refusing to copy through directory link", EINVAL);
        return 1;
    }
    if ((o.target || n > 1) && !dir) {
        diagnostic(t, dst, "target must be an existing directory", ENOTDIR);
        return 1;
    }
    for (int i = 0; i < n; ++i) {
        if (!*argv[i] || (move && !guard_delete(t, argv[i]))) {
            if (!*argv[i]) diagnostic(t, argv[i], "empty source path", EINVAL);
            return 1;
        }
    }
    for (int i = 0; i < n; ++i) {
        BwStrBuf out = {0};
        if (!destination(t, &out, argv[i], dst, dir)) {
            diagnostic(t, dst, "cannot construct destination path", EINVAL);
        } else if (move) (void)move_one(t, argv[i], out.data, &o);
        else (void)copy_one(t, argv[i], out.data, &o, 0);
        bw_sb_destroy(&out);
    }
    return t->failed;
}

int tool_cp(Tool *t, int argc, char **argv) { return transfer(t, argc, argv, false); }
int tool_mv(Tool *t, int argc, char **argv) { return transfer(t, argc, argv, true); }

int tool_touch(Tool *t, int argc, char **argv)
{
    FsOptions o = {0};
    int n = parse_options(t, argc, argv, "c", 0, &o, "Usage: touch [-c] FILE...\n  -c do not create files\n  --help  display this help and exit\n");
    if (n < 0) return n == -2 ? 0 : 1;
    if (!n) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    for (int i = 0; i < n; ++i) {
        const char *p = argv[i];
        int e = 0;
        if (!*p) { diagnostic(t, p, "empty path", EINVAL); continue; }
        if (bw_pal_touch_time(t->cwd, p, &e)) continue;
        if (e == ENOENT && o.no_create) continue;
        if (e == ENOENT) {
            BwFd *fd = bw_fd_open_raw(t->cwd, p, BW_OPEN_RDWR, &e);
            if (fd) {
                bw_fd_release(fd);
                if (bw_pal_touch_time(t->cwd, p, &e)) continue;
            }
        }
        diagnostic(t, p, "cannot touch", e);
    }
    return t->failed;
}

static bool found_child(const char *name, bool is_dir, void *userdata)
{
    (void)name;
    (void)is_dir;
    *(bool *)userdata = true;
    return false;
}

int tool_rmdir(Tool *t, int argc, char **argv)
{
    FsOptions o = {0};
    int n = parse_options(t, argc, argv, "p", 0, &o, "Usage: rmdir [-p] DIRECTORY...\n  -p remove empty parent directories too\n  --help  display this help and exit\n");
    if (n < 0) return n == -2 ? 0 : 1;
    if (!n) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    for (int i = 0; i < n; ++i) if (!guard_delete(t, argv[i])) return 1;
    for (int i = 0; i < n; ++i) {
        BwStrBuf p = {0};
        if (!bw_sb_append_cstr(&p, argv[i])) {
            diagnostic(t, argv[i], "memory exhausted", ENOMEM);
            continue;
        }
        bool first = true;
        do {
            int e = 0;
            if (!first) {
                /* 级联只删除空父目录；无需依赖平台对非空目录的错误码映射。 */
                BwStat st;
                bool nonempty = false;
                if (bw_pal_stat(t->cwd, p.data, false, &st) && st.is_symlink) break;
                if (bw_pal_readdir(t->cwd, p.data, found_child, &nonempty) && nonempty) break;
            }
            if (!bw_pal_rmdir(t->cwd, p.data, &e)) {
                if (first || (e != ENOTEMPTY && e != EEXIST))
                    diagnostic(t, p.data, "cannot remove directory", e);
                break;
            }
            first = false;
        } while (o.parents && parent_path(&p) && !protected_path(p.data));
        bw_sb_destroy(&p);
    }
    return t->failed;
}

int tool_realpath(Tool *t, int argc, char **argv)
{
    FsOptions o = {0};
    int n = parse_options(t, argc, argv, "meqz", 0, &o, "Usage: realpath [-meqz] FILE...\n  -m allow missing components; -e require existence; -q quiet; -z NUL terminator\n  --help  display this help and exit\n");
    if (n < 0) return n == -2 ? 0 : 1;
    if (!n) { diagnostic(t, NULL, "missing operand", 0); return 1; }
    for (int i = 0; i < n; ++i) {
        BwStrBuf p = {0};
        int e = 0;
        if (bw_pal_realpath(t->cwd, argv[i], !o.missing, &p, &e)) show_path(t, p.data, o.zero);
        else if (o.quiet) t->failed = true;
        else diagnostic(t, argv[i], "cannot resolve path", e);
        bw_sb_destroy(&p);
    }
    return t->failed;
}

int tool_mktemp(Tool *t, int argc, char **argv)
{
    FsOptions o = {0};
    int n = parse_options(t, argc, argv, "dptq", 'p', &o, "Usage: mktemp [-dtq] [-p DIR] [TEMPLATE]\n  -d directory; -p DIR parent; -t system temporary directory; -q quiet\n  --help  display this help and exit\n");
    if (n < 0) return n == -2 ? 0 : 1;
    if (n > 1) { diagnostic(t, NULL, "too many templates", EINVAL); return 1; }
    const char *tmpl = n ? argv[0] : "tmp.XXXXXXXXXX";
    BwStrBuf temp = {0}, path = {0}, result = {0};
    int e = 0;
    bool ok = false;
    const char *parent = o.target;
    if (!parent && (o.temp_dir || !n)) {
        if (!bw_pal_temp_dir(&temp)) { e = EINVAL; goto done; }
        parent = temp.data;
    }
    if (!*tmpl || (parent && (slash(tmpl[0]) || drive(tmpl)))) { e = EINVAL; goto done; }
    /* -t 仅接受文件名模板；-p 的相对模板也不得通过 .. 逃离指定目录。 */
    if (parent) {
        const char *p = tmpl;
        while (*p) {
            const char *start = p;
            while (*p && !native_slash(*p)) ++p;
            if ((p - start == 2 && !memcmp(start, "..", 2)) || (o.temp_dir && *p)) {
                e = EINVAL;
                goto done;
            }
            if (*p) ++p;
        }
        if (!child_path(&path, parent, tmpl)) { e = ENOMEM; goto done; }
    } else if (!bw_sb_append_cstr(&path, tmpl)) { e = ENOMEM; goto done; }
    ok = bw_pal_mktemp(t->cwd, path.data, o.empty_dir, &result, &e);
    if (ok) show_path(t, result.data, false);
done:
    if (!ok) {
        if (o.quiet) t->failed = true;
        else diagnostic(t, tmpl, "cannot create temporary file or directory", e);
    }
    bw_sb_destroy(&temp);
    bw_sb_destroy(&path);
    bw_sb_destroy(&result);
    return t->failed;
}
