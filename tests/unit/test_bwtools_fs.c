#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#undef NDEBUG
#include <assert.h>
#include "tools.h"
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>

int tool_rm(Tool *, int, char **);
int tool_cp(Tool *, int, char **);
int tool_mv(Tool *, int, char **);
int tool_touch(Tool *, int, char **);
int tool_rmdir(Tool *, int, char **);
int tool_realpath(Tool *, int, char **);
int tool_mktemp(Tool *, int, char **);

static char fixture[] = "/tmp/bash-win-fs-test-XXXXXX";
static BwStrBuf output, errors;

static bool write_all(BwFd *fd, const void *data, size_t len)
{
    while (len) {
        ptrdiff_t n = bw_fd_write(fd, data, len, NULL);
        if (n <= 0) return false;
        data = (const char *)data + n;
        len -= (size_t)n;
    }
    return true;
}

/* 与独立工具入口相同的最小 Tool 辅助，不链接 main.c 或任何 Shell 模块。 */
void diagnostic(Tool *t, const char *path, const char *message, int error)
{
    t->failed = true;
    BwStrBuf s = {0};
    assert(bw_sb_appendf(&s, "%s: %s: %s (%d)\n", t->name, path ? path : "", message, error));
    assert(write_all(t->err, s.data, s.len));
    bw_sb_destroy(&s);
}

bool emit(Tool *t, const void *data, size_t len)
{
    if (!write_all(t->out, data, len)) {
        t->failed = t->output_failed = true;
        return false;
    }
    return true;
}
bool say(Tool *t, const char *s) { return emit(t, s, strlen(s)); }

static void write_file(const char *p, const void *data, size_t len)
{
    BwFd *fd = bw_fd_open_raw(fixture, p, BW_OPEN_WRITE_TRUNC, NULL);
    assert(fd && write_all(fd, data, len));
    bw_fd_release(fd);
}

static void read_file(const char *p, BwStrBuf *out)
{
    BwFd *fd = bw_fd_open_raw(fixture, p, BW_OPEN_READ, NULL);
    assert(fd);
    bw_sb_clear(out);
    char buf[2048];
    ptrdiff_t n;
    while ((n = bw_fd_read(fd, buf, sizeof(buf), NULL)) > 0)
        assert(bw_sb_append(out, buf, (size_t)n));
    assert(n == 0);
    bw_fd_release(fd);
}

static bool exists(const char *p)
{
    BwStat st;
    return bw_pal_stat(fixture, p, false, &st);
}

static bool is_dir(const char *p)
{
    BwStat st;
    return bw_pal_stat(fixture, p, false, &st) && st.is_dir;
}

static void content(const char *p, const void *data, size_t n)
{
    BwStrBuf b = {0};
    read_file(p, &b);
    assert(b.len == n && (!n || !memcmp(b.data, data, n)));
    bw_sb_destroy(&b);
}
static void mkdir_one(const char *p) { assert(bw_pal_mkdir(fixture, p, NULL)); }

static void make_link(const char *target, const char *name, bool hard)
{
    BwStrBuf path = {0}, src = {0};
    assert(bw_pal_resolve_path(fixture, name, &path));
    if (hard) {
        assert(bw_pal_resolve_path(fixture, target, &src));
        assert(link(src.data, path.data) == 0);
    } else assert(symlink(target, path.data) == 0);
    bw_sb_destroy(&path);
    bw_sb_destroy(&src);
}

typedef int (*Command)(Tool *, int, char **);
static int run(Command fn, const char *name, int n, char **args)
{
    Tool t = {name, fixture, NULL,
        bw_fd_open_raw(fixture, ".output", BW_OPEN_WRITE_TRUNC, NULL),
        bw_fd_open_raw(fixture, ".errors", BW_OPEN_WRITE_TRUNC, NULL), false, false};
    assert(t.out && t.err);
    int rc = fn(&t, n, args);
    bw_fd_release(t.out);
    bw_fd_release(t.err);
    read_file(".output", &output);
    read_file(".errors", &errors);
    assert(rc == (t.failed ? 1 : 0));
    return rc;
}

#define CALL(cmd, ...) run(tool_##cmd, #cmd, (int)(sizeof((char *[]){__VA_ARGS__}) / sizeof(char *)), (char *[]){__VA_ARGS__})
#define OK(cmd, ...) do { int rc = CALL(cmd, __VA_ARGS__); if (rc) fprintf(stderr, "%s\n", errors.data); assert(rc == 0); } while (0)
#define ERR(cmd, ...) do { assert(CALL(cmd, __VA_ARGS__) == 1); assert(errors.len > 0); } while (0)

static void test_rm(void)
{
    write_file("保留 文件", "safe", 4);
    ERR(rm, "-rf", "保留 文件", "-Z");
    content("保留 文件", "safe", 4);
    ERR(rm, "-rf", "保留 文件", "/");
    assert(exists("保留 文件"));
    ERR(rm, "-rf", ".");
    ERR(rm, "-rf", "..");
    ERR(rm, "-rf", "x/../");
    ERR(rm, "-rf", "x/.");
    ERR(rm, "-rf", "C:\\");
    ERR(rm, "-rf", "C:/");
    ERR(rm, "-rf", "\\\\srv\\share");
    ERR(rm, "-rf", "\\\\?\\C:\\");
    ERR(rm, "-rf", "\\\\?\\UNC\\srv\\share\\");
    ERR(rm, "-rf", "");
    assert(exists("保留 文件"));
    OK(rm, "-f");
    OK(rm, "-f", "not-found");
    ERR(rm, "not-found");
    mkdir_one("rm-dir");
    ERR(rm, "rm-dir");
    OK(rm, "-dv", "rm-dir");
    assert(!exists("rm-dir") && output.len > 0);
    mkdir_one("outside");
    write_file("outside/keep", "guard", 5);
    mkdir_one("tree");
    mkdir_one("tree/sub");
    write_file("tree/sub/data", "x", 1);
    make_link("../outside", "tree/junction", false);
    make_link("nonexistent", "tree/broken", false);
    make_link(".", "tree/loop", false);
    ERR(rm, "-d", "tree");
    OK(rm, "-rf", "tree");
    assert(!exists("tree"));
    content("outside/keep", "guard", 5);
    make_link("outside", "link", false);
    OK(rm, "-r", "link/");
    assert(!exists("link") && exists("outside/keep"));
    write_file("-file", "x", 1);
    OK(rm, "--", "-file");
    assert(!exists("-file"));
    /* 深度限制：拒绝无限下钻，深层文件必须保留。 */
    BwStrBuf deep = {0};
    assert(bw_sb_append_cstr(&deep, "deep"));
    mkdir_one(deep.data);
    for (int i = 0; i < 64; ++i) {
        assert(bw_sb_append_cstr(&deep, "/d"));
        mkdir_one(deep.data);
    }
    assert(bw_sb_append_cstr(&deep, "/keep"));
    write_file(deep.data, "!", 1);
    ERR(rm, "-rf", "deep");
    content(deep.data, "!", 1);
    assert(bw_pal_unlink(fixture, deep.data, false, NULL));
    deep.len -= 5;
    deep.data[deep.len] = 0;
    for (int i = 64; i >= 0; --i) {
        assert(bw_pal_rmdir(fixture, deep.data, NULL));
        if (i) { deep.len -= 2; deep.data[deep.len] = 0; }
    }
    bw_sb_destroy(&deep);
}

static void test_cp(void)
{
    unsigned char binary[40001];
    for (size_t i = 0; i < sizeof(binary); ++i) binary[i] = (unsigned char)(i % 256);
    binary[0] = 0; binary[1] = 0x1a; binary[2] = '\r'; binary[3] = '\n';
    write_file("源 数据", binary, sizeof(binary));
    ERR(cp, "源 数据", "bad-copy", "-x");
    assert(!exists("bad-copy"));
    OK(cp, "-v", "源 数据", "副本");
    assert(output.len > 0);
    content("副本", binary, sizeof(binary));
    ERR(cp, "源 数据", "./源 数据");
    content("源 数据", binary, sizeof(binary));
    make_link("源 数据", "hardlink", true);
    ERR(cp, "-f", "源 数据", "hardlink");
    content("hardlink", binary, sizeof(binary));
    write_file("副本", "old", 3);
    OK(cp, "-n", "源 数据", "副本");
    content("副本", "old", 3);
    OK(cp, "-nf", "源 数据", "副本");
    content("副本", binary, sizeof(binary));
    write_file("-cp-input", "dash", 4);
    OK(cp, "--", "-cp-input", "-cp-output");
    content("-cp-output", "dash", 4);
    ERR(cp, "missing-src", "missing-dst");
    assert(!exists("missing-dst"));
    ERR(cp, "源 数据", "副本", "missing-dir");
    assert(!exists("missing-dir"));
    mkdir_one("copies");
    OK(cp, "源 数据", "hardlink", "copies");
    content("copies/源 数据", binary, sizeof(binary));
    content("copies/hardlink", binary, sizeof(binary));
    mkdir_one("copy-tree");
    mkdir_one("copy-tree/sub");
    write_file("copy-tree/sub/data", binary, sizeof(binary));
    ERR(cp, "copy-tree", "new-tree");
    ERR(cp, "-r", "copy-tree", "copy-tree");
    ERR(cp, "-r", "copy-tree", "copy-tree/sub/new");
    assert(!exists("copy-tree/copy-tree") && !exists("copy-tree/sub/new"));
    make_link("copy-tree/sub", "copy-alias", false);
    ERR(cp, "-r", "copy-tree", "copy-alias/new");
    assert(!exists("copy-tree/sub/new"));
    OK(cp, "-R", "copy-tree/", "new-tree");
    content("new-tree/sub/data", binary, sizeof(binary));
    OK(cp, "-r", "copy-tree", "copies");
    content("copies/copy-tree/sub/data", binary, sizeof(binary));

    make_link("../outside", "copy-tree/junction", false);
    ERR(cp, "-r", "copy-tree", "link-copy");
    assert(!exists("link-copy/junction"));
    content("outside/keep", "guard", 5);
    make_link("outside/keep", "target-link", false);
    ERR(cp, "源 数据", "target-link");
    content("outside/keep", "guard", 5);
}

static void test_mv(void)
{
    write_file("mv-a", "new", 3);
    write_file("mv-b", "old", 3);
    ERR(mv, "mv-a", "mv-b", "-X");
    OK(mv, "-n", "mv-a", "mv-b");
    content("mv-a", "new", 3);
    content("mv-b", "old", 3);
    ERR(mv, "mv-a", "./mv-a");
    make_link("mv-a", "mv-hard", true);
    ERR(mv, "mv-a", "mv-hard");
    content("mv-a", "new", 3);
    content("mv-hard", "new", 3);
    OK(mv, "-fv", "mv-a", "mv-b");
    assert(!exists("mv-a") && output.len);
    content("mv-b", "new", 3);
    mkdir_one("mv-dir");
    write_file("move one", "1", 1);
    write_file("move two", "2", 1);
    ERR(mv, "move one", "move two", "missing-dir");
    assert(exists("move one") && exists("move two"));
    OK(mv, "-t", "mv-dir", "move one", "move two");
    assert(!exists("move one") && !exists("move two"));
    content("mv-dir/move one", "1", 1);
    content("mv-dir/move two", "2", 1);
    OK(mv, "--", "-cp-output", "-moved");
    content("-moved", "dash", 4);
    ERR(mv, "-t");
    ERR(mv, "-n", "missing-src", "mv-b");
    OK(mv, "mv-dir", "new-mv-dir");
    assert(!exists("mv-dir"));
    assert(is_dir("new-mv-dir"));
    make_link("outside", "move-link", false);
    OK(mv, "move-link", "moved-link");
    BwStat st;
    assert(bw_pal_stat(fixture, "moved-link", false, &st) && st.is_symlink);
    content("outside/keep", "guard", 5);
}

static void test_touch_rmdir(void)
{
    OK(touch, "-c", "never-created");
    assert(!exists("never-created"));
    ERR(touch, "touch-bad", "-x");
    assert(!exists("touch-bad"));
    OK(touch, "--", "touched", "-dash");
    content("touched", "", 0);
    content("-dash", "", 0);
    write_file("touch-existing", "unchanged", 9);
    BwStrBuf path = {0};
    assert(bw_pal_resolve_path(fixture, "touch-existing", &path));
    struct timespec ts[2] = {{100, 0}, {100, 0}};
    assert(utimensat(AT_FDCWD, path.data, ts, 0) == 0);
    OK(touch, "touch-existing", "another-touch");
    BwStat st;
    assert(bw_pal_stat(fixture, "touch-existing", false, &st) && st.mtime_sec > 100);
    content("touch-existing", "unchanged", 9);
    assert(exists("another-touch"));
    ERR(touch, "no-parent/file");
    bw_sb_destroy(&path);
    mkdir_one("empty-dir");
    ERR(rmdir, "empty-dir", "-x");
    assert(is_dir("empty-dir"));
    OK(rmdir, "empty-dir");
    assert(!exists("empty-dir"));
    mkdir_one("-dir");
    OK(rmdir, "--", "-dir");
    assert(!exists("-dir"));
    ERR(rmdir, "missing-dir");
    ERR(rmdir, ".");
    ERR(rmdir, "/");
    mkdir_one("a");
    mkdir_one("a/b");
    mkdir_one("a/b/c");
    OK(rmdir, "-p", "a/b/c/");
    assert(!exists("a"));
    mkdir_one("nonempty");
    mkdir_one("nonempty/child");
    write_file("nonempty/keep", "x", 1);
    OK(rmdir, "-p", "nonempty/child");
    assert(!exists("nonempty/child"));
    content("nonempty/keep", "x", 1);
    ERR(rmdir, "nonempty");
}

static void test_realpath_mktemp(void)
{
    BwStrBuf expected = {0};
    assert(bw_pal_realpath(fixture, "outside", true, &expected, NULL));
    assert(bw_sb_push_char(&expected, '\n'));
    OK(realpath, "outside");
    assert(output.len == expected.len && !memcmp(output.data, expected.data, expected.len));
    bw_sb_clear(&expected);
    assert(bw_pal_realpath(fixture, "missing/../not-created/file", false, &expected, NULL));
    assert(bw_sb_push_char(&expected, 0));
    OK(realpath, "-mz", "missing/../not-created/file");
    assert(output.len == expected.len && !memcmp(output.data, expected.data, expected.len));
    ERR(realpath, "-e", "not-created/file");
    assert(CALL(realpath, "-q", "not-created/file") == 1 && errors.len == 0 && output.len == 0);
    ERR(realpath, "outside", "-x");
    assert(output.len == 0);
    OK(realpath, "--", "-moved");
    assert(output.len > 0);
    OK(realpath, "-z", "outside", "源 数据");
    size_t nul = 0;
    for (size_t i = 0; i < output.len; ++i) if (!output.data[i]) ++nul;
    assert(nul == 2 && output.data[output.len - 1] == 0);
    bw_sb_destroy(&expected);

    mkdir_one("temp dir");
    OK(mktemp, "-d", "-p", "temp dir", "目录.XXXXXX");
    assert(output.len > 1 && output.data[output.len - 1] == '\n');
    output.data[output.len - 1] = 0;
    assert(!strncmp(output.data, "temp dir/目录.", strlen("temp dir/目录.")));
    assert(is_dir(output.data));
    BwStrBuf first = {0};
    assert(bw_sb_append_cstr(&first, output.data));
    OK(mktemp, "-dp", "temp dir", "目录.XXXXXX");
    output.data[output.len - 1] = 0;
    assert(strcmp(first.data, output.data) && is_dir(output.data));
    bw_sb_destroy(&first);
    OK(mktemp, "file.XXX");
    output.data[output.len - 1] = 0;
    assert(exists(output.data) && !is_dir(output.data));
    content(output.data, "", 0);
    OK(mktemp, "--", "-temp.XXXX");
    output.data[output.len - 1] = 0;
    assert(exists(output.data));
    ERR(mktemp, "no-template");
    ERR(mktemp, "bad.XX");
    ERR(mktemp, "-p");
    ERR(mktemp, "-p", "temp dir", "../escape.XXX");
    ERR(mktemp, "a.XXX", "b.XXX");
    ERR(mktemp, "bad.XXX", "-x");
    assert(output.len == 0);
    assert(CALL(mktemp, "-q", "bad") == 1 && errors.len == 0);
    assert(setenv("TMPDIR", fixture, 1) == 0);
    OK(mktemp, "-t", "prefix.XXXXX");
    output.data[output.len - 1] = 0;
    assert(!strncmp(output.data, fixture, strlen(fixture)) && exists(output.data));
    int rc = run(tool_mktemp, "mktemp", 0, NULL);
    assert(rc == 0 && output.len > 1);
    output.data[output.len - 1] = 0;
    assert(!strncmp(output.data, fixture, strlen(fixture)) && exists(output.data));
}

int main(void)
{
    assert(mkdtemp(fixture));
    const char *names[]={"rm","cp","mv","touch","rmdir","realpath","mktemp"};
    Command fns[]={tool_rm,tool_cp,tool_mv,tool_touch,tool_rmdir,tool_realpath,tool_mktemp};
    for (size_t i=0;i<sizeof(fns)/sizeof(*fns);++i) {
        char *args[]={"--help"};
        assert(run(fns[i],names[i],1,args)==0 && !errors.len);
        assert(strstr(output.data,"Usage: ") && strstr(output.data,names[i]));
    }
    test_rm();
    test_cp();
    test_mv();
    test_touch_rmdir();
    test_realpath_mktemp();
    /* 关闭捕获 FD 后从固定测试沙箱之外清理，不删除当前目录。 */
    Tool t = {"rm", "/tmp", NULL, bw_fd_std(1), bw_fd_std(2), false, false};
    char *args[] = {"-rf", fixture};
    assert(tool_rm(&t, 2, args) == 0);
    bw_fd_release(t.out);
    bw_fd_release(t.err);
    bw_sb_destroy(&output);
    bw_sb_destroy(&errors);
    puts("全部 7 个文件系统命令单元测试通过");
    return 0;
}
