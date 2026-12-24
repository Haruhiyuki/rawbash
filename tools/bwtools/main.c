#include "tools.h"
#include "base/bw_utf8.h"
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <unistd.h>
#endif

static bool write_all(BwFd *fd, const void *data, size_t len, int *err)
{
    while (len) {
        ptrdiff_t n = bw_fd_write(fd, data, len, err);
        if (n <= 0) return false;
        data = (const char *)data + n;
        len -= (size_t)n;
    }
    return true;
}

void diagnostic(Tool *t, const char *path, const char *message, int error)
{
    BwStrBuf b = {0};
    t->failed = true;
    bool formatted;
    if (path && !strcmp(message, "invalid option") && path[0]=='-' && path[1] && !path[2])
        formatted=bw_sb_appendf(&b, "%s: invalid option -- '%c'",t->name,path[1]);
    else if (path && !strcmp(message, "invalid option") && path[0]=='-' && path[1]=='-')
        formatted=bw_sb_appendf(&b, "%s: unrecognized option '%s'",t->name,path);
    else formatted=bw_sb_appendf(&b, "%s: %s", t->name, message) &&
        (!path || bw_sb_appendf(&b, " '%s'", path));
    if (formatted &&
        (!error || bw_sb_appendf(&b, ": %s", strerror(error))) &&
        bw_sb_push_char(&b, '\n') &&
        (!(strstr(message, "option") || strstr(message, "operand") || strstr(message, "predicate")) ||
         bw_sb_appendf(&b, "Try '%s --help' for more information.\n", t->name)))
        (void)write_all(t->err, b.data, b.len, NULL);
    bw_sb_destroy(&b);
}

bool emit(Tool *t, const void *data, size_t len)
{
    if (t->output_failed) return false;
    int e = 0;
    if (!write_all(t->out, data, len, &e)) {
        t->output_failed = true;
        diagnostic(t, NULL, "write error", e);
        return false;
    }
    return true;
}

bool say(Tool *t, const char *s) { return emit(t, s, strlen(s)); }

BwFd *input(Tool *t, const char *path)
{
    int e = 0;
    BwFd *fd = !strcmp(path, "-") ? bw_fd_retain(t->in) :
        bw_fd_open_raw(t->cwd, path, BW_OPEN_READ, &e);
    if (!fd) diagnostic(t, path, "cannot open", e);
    return fd;
}

ptrdiff_t read_input(Tool *t, BwFd *fd, const char *path, void *buf, size_t len)
{
    int e = 0;
    ptrdiff_t n = bw_fd_read(fd, buf, len, &e);
    if (n < 0) diagnostic(t, path, "read error", e);
    return n;
}

typedef int (*AppletFn)(Tool *, int, char **);
static const struct { const char *name; AppletFn fn; } applets[] = {
    {"awk", tool_awk}, {"base64", tool_base64}, {"basename", tool_basename},
    {"cat", tool_cat}, {"cp", tool_cp}, {"cut", tool_cut},
    {"date", tool_date}, {"diff", tool_diff}, {"dirname", tool_dirname},
    {"env", tool_env}, {"find", tool_find}, {"grep", tool_grep},
    {"head", tool_head}, {"ln", tool_ln}, {"ls", tool_ls},
    {"mkdir", tool_mkdir}, {"mktemp", tool_mktemp}, {"mv", tool_mv},
    {"realpath", tool_realpath}, {"rm", tool_rm}, {"rmdir", tool_rmdir},
    {"sed", tool_sed}, {"seq", tool_seq}, {"sha256sum", tool_sha256sum},
    {"sleep", tool_sleep}, {"sort", tool_sort}, {"stat", tool_stat},
    {"tail", tool_tail}, {"tee", tool_tee}, {"timeout", tool_timeout},
    {"touch", tool_touch}, {"tr", tool_tr}, {"uniq", tool_uniq},
    {"wc", tool_wc}, {"which", tool_which}, {"xargs", tool_xargs}
};
#define COUNT (sizeof(applets) / sizeof(applets[0]))

static bool name_matches(const char *s, size_t n, const char *name)
{
    if (n != strlen(name)) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
        if (c != name[i]) return false;
    }
    return true;
}

static int find_applet(const char *arg, bool entry)
{
    const char *s = arg;
    if (entry)
        for (const char *p = arg; *p; ++p)
            if (separator(*p)) s = p + 1;
    size_t n = strlen(s);
    if (entry && n >= 4 && name_matches(s + n - 4, 4, ".exe")) n -= 4;
    for (size_t i = 0; i < COUNT; ++i)
        if (name_matches(s, n, applets[i].name)) return (int)i;
    return -1;
}

static bool remove_entry(const char *path)
{
    return bw_pal_unlink(NULL, path, true, NULL);
}

static void install(Tool *t, const char *dir)
{
    BwStrBuf self = {0}, target = {0}, entries[COUNT] = {{0}};
    bool copied[COUNT] = {false};
    size_t created = 0;
    if (!bw_pal_self_exe(&self) || !bw_pal_resolve_path(t->cwd, dir, &target)) {
        diagnostic(t, dir, "cannot resolve installation path", EINVAL);
        goto done;
    }
    if (!make_directory(t, dir, true)) goto done;
    for (size_t i = 0; i < COUNT; ++i) {
        if (!join_path(&entries[i], target.data, applets[i].name)
#ifdef _WIN32
            || !bw_sb_append_cstr(&entries[i], ".exe")
#endif
        ) {
            diagnostic(t, dir, "memory exhausted", ENOMEM);
            goto rollback;
        }
        BwStat st;
        if (bw_pal_stat(t->cwd, entries[i].data, false, &st)) {
            diagnostic(t, entries[i].data, "destination already exists", EEXIST);
            goto rollback;
        }
    }
    for (size_t i = 0; i < COUNT; ++i) {
        int e = 0;
        if (!bw_pal_hardlink_or_copy(self.data, entries[i].data, &copied[i], &e)) {
            diagnostic(t, entries[i].data, "cannot install", e);
            goto rollback;
        }
        ++created;
    }
    for (size_t i = 0; i < COUNT; ++i) {
        say(t, entries[i].data);
        say(t, copied[i] ? " (copy)\n" : " (hardlink)\n");
    }
    goto done;
rollback:
    while (created) {
        --created;
        if (!remove_entry(entries[created].data))
            diagnostic(t, entries[created].data, "cannot remove during rollback", 0);
    }
done:
    for (size_t i = 0; i < COUNT; ++i) bw_sb_destroy(&entries[i]);
    bw_sb_destroy(&target);
    bw_sb_destroy(&self);
}

static int dispatch(int argc, char **argv)
{
    BwStrBuf cwd = {0};
    Tool t = {"bwtools", NULL, bw_fd_std(0), bw_fd_std(1), bw_fd_std(2), false, false};
    int result = 0;
    if (!bw_pal_getcwd(&cwd)) diagnostic(&t, NULL, "cannot get current directory", 0);
    else {
        t.cwd = cwd.data;
        int i = argc ? find_applet(argv[0], true) : -1;
        int skip = 1;
        if (i < 0 && argc > 1) { i = find_applet(argv[1], false); skip = 2; }
        if (i >= 0) {
            t.name = applets[i].name;
            result = applets[i].fn(&t, argc - skip, argv + skip);
            /* grep -q succeeds on a hit even after an earlier input error. */
            if (applets[i].fn == tool_grep && !result) t.failed = false;
        } else if (argc == 2 && !strcmp(argv[1], "--help")) {
            say(&t, "Usage: bwtools COMMAND [ARGS] | --list | --version | --install DIR\n"
                    "  COMMAND --help  display command usage\n"
                    "  --install DIR   create command entry points\n"
                    "Commands:\n");
            for (size_t j = 0; j < COUNT; ++j) {
                say(&t, applets[j].name); say(&t, (j+1)%7 && j+1<COUNT ? " " : "\n");
            }
        } else if (argc == 2 && !strcmp(argv[1], "--list")) {
            for (size_t j = 0; j < COUNT; ++j) { say(&t, applets[j].name); say(&t, "\n"); }
        } else if (argc == 2 && !strcmp(argv[1], "--version")) {
            say(&t, "bwtools " RAWBASH_VERSION " (rawbash)\n");
        } else if (argc == 3 && !strcmp(argv[1], "--install") && argv[2][0]) {
            install(&t, argv[2]);
        } else if (argc > 1) {
            diagnostic(&t, argv[1], "unknown command; try 'bwtools --help' for more information", 0);
        } else {
            diagnostic(&t, NULL, "Usage: bwtools COMMAND [ARGS] | --list | --version | --install DIR | --help", 0);
        }
    }
    bw_fd_release(t.in); bw_fd_release(t.out); bw_fd_release(t.err);
    bw_sb_destroy(&cwd);
    return result ? result : (t.failed ? 1 : 0);
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
    char **args = calloc((size_t)argc + 1, sizeof(*args));
    int result = 1;
    if (!args) return 1;
    int i = 0;
    for (; i < argc; ++i) {
        BwStrBuf s = {0};
        if (!bw_utf16_to_utf8((const uint16_t *)argv[i], wcslen(argv[i]), &s) ||
            !bw_sb_reserve(&s, 0)) { bw_sb_destroy(&s); break; }
        args[i] = bw_sb_detach(&s, NULL);
    }
    if (i == argc) {
        /* 选项解析会原地压缩参数表；保留原始所有权列表用于释放。 */
        char **working = malloc(((size_t)argc + 1) * sizeof(*working));
        if (working) {
            memcpy(working, args, ((size_t)argc + 1) * sizeof(*working));
            result = dispatch(argc, working);
            free(working);
        }
    }
    while (i) free(args[--i]);
    free(args);
    return result;
}
#else
int main(int argc, char **argv) { return dispatch(argc, argv); }
#endif
