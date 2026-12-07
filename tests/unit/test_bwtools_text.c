#undef NDEBUG
#include <assert.h>
#include "tools.h"

int tool_tee(Tool *t, int argc, char **argv);
int tool_tr(Tool *t, int argc, char **argv);
int tool_cut(Tool *t, int argc, char **argv);
int tool_sort(Tool *t, int argc, char **argv);
int tool_uniq(Tool *t, int argc, char **argv);
int tool_seq(Tool *t, int argc, char **argv);
int tool_sleep(Tool *t, int argc, char **argv);
int tool_env(Tool *t, int argc, char **argv);

static bool write_all(BwFd *fd, const void *data, size_t len, int *error)
{
    while (len) {
        ptrdiff_t n = bw_fd_write(fd, data, len, error);
        if (n <= 0) return false;
        data = (const char *)data + n; len -= (size_t)n;
    }
    return true;
}

void diagnostic(Tool *t, const char *path, const char *message, int error)
{
    BwStrBuf s = {0};
    t->failed = true;
    assert(bw_sb_appendf(&s, "%s: %s: %s (%d)\n", t->name, path ? path : "", message, error));
    assert(write_all(t->err, s.data, s.len, NULL));
    bw_sb_destroy(&s);
}

bool emit(Tool *t, const void *data, size_t len)
{
    if (t->output_failed) return false;
    int e = 0;
    if (!write_all(t->out, data, len, &e)) {
        t->output_failed = true;
        diagnostic(t, NULL, "写入失败", e);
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
    if (!fd) diagnostic(t, path, "打开失败", e);
    return fd;
}

ptrdiff_t read_input(Tool *t, BwFd *fd, const char *path, void *buf, size_t len)
{
    int e = 0;
    ptrdiff_t n = bw_fd_read(fd, buf, len, &e);
    if (n < 0) diagnostic(t, path, "读取失败", e);
    return n;
}

static BwStrBuf dir, out, errors, self;
static bool broken_output, require_unread;
typedef int (*Command)(Tool *, int, char **);

static void file_write(const char *path, const void *data, size_t len)
{
    BwFd *fd = bw_fd_open_raw(dir.data, path, BW_OPEN_WRITE_TRUNC, NULL);
    assert(fd && write_all(fd, data, len, NULL));
    bw_fd_release(fd);
}

static void file_read(const char *path, BwStrBuf *s)
{
    BwFd *fd = bw_fd_open_raw(dir.data, path, BW_OPEN_READ, NULL);
    assert(fd);
    bw_sb_clear(s);
    char buf[16384];
    ptrdiff_t n;
    while ((n = bw_fd_read(fd, buf, sizeof(buf), NULL)) > 0)
        assert(bw_sb_append(s, buf, (size_t)n));
    assert(n == 0);
    bw_fd_release(fd);
}

static void remove_file(const char *path) { assert(bw_pal_unlink(dir.data, path, false, NULL)); }

static int run(Command command, const void *data, size_t len, int argc, char **argv)
{
    file_write("input", data, len);
    file_write("output", "", 0);
    BwFd *in = bw_fd_open_raw(dir.data, "input", BW_OPEN_READ, NULL);
    BwFd *output = bw_fd_open_raw(dir.data, "output", BW_OPEN_WRITE_TRUNC, NULL);
    BwFd *err = bw_fd_open_raw(dir.data, "error", BW_OPEN_WRITE_TRUNC, NULL);
    assert(in && output && err);
    if (broken_output) {
        BwFd *r;
        bw_fd_release(output);
        assert(bw_fd_pipe(&r, &output, NULL));
        bw_fd_release(r);
    }
    Tool t = {"测试", dir.data, in, output, err, false, false};
    int status = command(&t, argc, argv);
    if (require_unread && len) {
        unsigned char c;
        assert(bw_fd_read(in, &c, 1, NULL) == 1 && c == *(const unsigned char *)data);
    }
    bw_fd_release(in); bw_fd_release(output); bw_fd_release(err);
    file_read("output", &out);
    file_read("error", &errors);
    return status;
}

#define ARGS(...) (int)(sizeof((char *[]){NULL, __VA_ARGS__}) / sizeof(char *) - 1), ((char *[]){NULL, __VA_ARGS__}) + 1
/* 零操作数测试显式传入 argc=0。 */
#define RUN(command, data, ...) run(command, data, sizeof(data)-1, ARGS(__VA_ARGS__))
#define OK(command, input_data, expected, ...) do { \
    assert(RUN(command, input_data, __VA_ARGS__) == 0); \
    assert(!errors.len && out.len == sizeof(expected)-1); \
    assert(!out.len || !memcmp(out.data, expected, out.len)); \
} while (0)
#define FAIL(command, code, ...) do { \
    require_unread = true; \
    assert(RUN(command, "untouched", __VA_ARGS__) == code); \
    assert(errors.len && !out.len); \
    require_unread = false; \
} while (0)
#define FILE_IS(path, expected) do { \
    BwStrBuf s = {0}; file_read(path, &s); \
    assert(s.len == sizeof(expected)-1 && (!s.len || !memcmp(s.data, expected, s.len))); \
    bw_sb_destroy(&s); \
} while (0)

static void test_tee(void)
{
    const char binary[] = "中文\r\n\0\x1a\nlast";
    OK(tool_tee, binary, binary, "-i", "--", "中文 文件", "copy");
    FILE_IS("中文 文件", binary); FILE_IS("copy", binary);
    OK(tool_tee, binary, binary, "--", "-");
    FILE_IS("-", binary);
    remove_file("-");
    OK(tool_tee, "!", "!", "-a", "copy");
    FILE_IS("copy", "中文\r\n\0\x1a\nlast!");
    assert(RUN(tool_tee, binary, "missing/dir/file", "copy") == 1);
    assert(errors.len && out.len == sizeof(binary)-1 && !memcmp(out.data, binary, out.len));
    FILE_IS("copy", binary);
    broken_output = true;
    assert(RUN(tool_tee, binary, "copy") == 1 && errors.len);
    broken_output = false;
    FILE_IS("copy", binary);
    FAIL(tool_tee, 1, "copy", "-X");
    FILE_IS("copy", binary);
    assert(run(tool_tee, "", 0, 0, NULL) == 0 && !out.len);
    remove_file("copy"); remove_file("中文 文件");
}

static void test_tr(void)
{
    OK(tool_tr, "abc XYZ\r\n\0\x1a中文", "ABC XYZ\r\n\0\x1a中文", "a-z", "A-Z");
    OK(tool_tr, "aAzZ09\n", "AAZZ09\n", "[:lower:]", "[:upper:]");
    OK(tool_tr, "a\0\x1a\r\nb\t", "ab\t", "-d", "\\000\\032\\r\\012");
    OK(tool_tr, "a\a\b\f\v\\z", "a12345z", "\\a\\b\\f\\v\\\\", "1-5");
    OK(tool_tr, "aaa   bb\n\n", "aaa bb\n", "-s", "[:space:]");
    OK(tool_tr, "aaabbcc", "x", "-s", "a-c", "x");
    OK(tool_tr, "a1a22b333", "123", "-ds", "[:alpha:]", "[:digit:]");
    OK(tool_tr, "A1!\0\x1a\r\n中文", "1", "-cd", "[:digit:]");
    OK(tool_tr, "A1!\0\x1a\r\n中文", "A1!", "-Cd", "[:graph:]");
    OK(tool_tr, "aF6g!\t \r\n", "aF6", "-cd", "[:xdigit:]");
    OK(tool_tr, "a1!\t \r\n", "a1\t \r\n", "-d", "[:punct:]");
    OK(tool_tr, "a1!\t \r\n", "!\t \r\n", "-d", "[:alnum:]");
    OK(tool_tr, "a1!\t \r\n", "a1!\r\n", "-d", "[:blank:]");
    OK(tool_tr, "a1!\t \r\n\0", "a1! ", "-d", "[:cntrl:]");
    OK(tool_tr, "a1!\t \r\n\0", "\t\r\n\0", "-d", "[:print:]");
    OK(tool_tr, "a-b", "axb", "--", "-", "x");
    FAIL(tool_tr, 1, "-X", "a");
    FAIL(tool_tr, 1, "a");
    FAIL(tool_tr, 1, "-d", "a", "b");
    FAIL(tool_tr, 1, "-ds", "a");
    FAIL(tool_tr, 1, "a", "b", "c");
    FAIL(tool_tr, 1, "z-a", "x");
    FAIL(tool_tr, 1, "[:unknown:]", "x");
    FAIL(tool_tr, 1, "a", "");
    char *large = malloc(40000); assert(large);
    memset(large, 'x', 40000);
    assert(run(tool_tr, large, 40000, ARGS("-s", "x")) == 0 && out.len == 1 && *out.data == 'x');
    free(large);
}

static void test_cut(void)
{
    OK(tool_cut, "abcdef\n123456", "abdf\n1246\n", "-b", "4,1-2,2,6-");
    OK(tool_cut, "abcdef\n", "ab|ef\n", "-b", "-2,5-", "--output-delimiter=|");
    OK(tool_cut, "A\0\x1a\r\n", "\0\x1a\r\n", "-b2-");
    OK(tool_cut, "a中文😀z\r\n", "中文😀\r\n", "-c", "2-4,6");
    OK(tool_cut, "a,b,,d,\nplain\n,,\n", "b||\nplain\n|\n", "-d,", "-f", "2,3,5", "--output-delimiter=|");
    OK(tool_cut, "a:b:c\nplain\n", "a\0c\n", "-sf1,3", "-d:", "--output-delimiter=");
    OK(tool_cut, "a\tb\n\n", "b\n\n", "-f2");
    file_write("中文", "abc\n", 4);
    OK(tool_cut, "xyz", "ab\nxy\n", "-b1-2", "--", "中文", "-");
    remove_file("中文");
    FAIL(tool_cut, 1, "-b0");
    FAIL(tool_cut, 1, "-b1-0");
    FAIL(tool_cut, 1, "-b-");
    FAIL(tool_cut, 1, "-b2-1");
    FAIL(tool_cut, 1, "-b1,,2");
    FAIL(tool_cut, 1, "-b1,");
    FAIL(tool_cut, 1, "-b1", "-c2");
    FAIL(tool_cut, 1, "-f1", "-d", "ab");
    FAIL(tool_cut, 1, "-b1", "-s");
    FAIL(tool_cut, 1, "-X");
    FAIL(tool_cut, 1, "-b");
}

static void test_sort(void)
{
    OK(tool_sort, "z\na\na\nB\n", "z\na\nB\n", "-ru");
    OK(tool_sort, "b\na\nB\nA\n[\n", "a\nb\n[\n", "-fu");
    OK(tool_sort, "  b\n a\na\n", " a\n  b\n", "-bu");
    OK(tool_sort, "02\n2\n-1\n.5\n0.50\n10\n", "-1\n.5\n02\n10\n", "-nu");
    OK(tool_sort, "9007199254740993\n9007199254740992\n", "9007199254740992\n9007199254740993\n", "-n");
    OK(tool_sort, "x,002\ny,2.0\nz,1\n", "z,1\nx,002\n", "-t,", "-k2,2", "-n", "-u");
    OK(tool_sort, "x,2\ny,2\nz,9\n", "z,9\nx,2\n", "-t,", "-k2,2nr", "-u");
    OK(tool_sort, "a,2\nb,2\nc,1\n", "c,1\nb,2\na,2\n", "-t,", "-k2,2n", "-k1,1r");
    OK(tool_sort, "z  2\na 1\nq 02\n", "a 1\nz  2\n", "-k2,2", "-nu");
    OK(tool_sort, "b\0中文\0a\x1a\r\0", "a\x1a\r\0b\0中文\0", "-z");
    OK(tool_sort, "b\0a\n", "b\0a\n", "--");
    OK(tool_sort, "a\nb\n", "", "-c");
    assert(RUN(tool_sort, "b\na\n", "-c") == 1 && errors.len && !out.len);
    assert(RUN(tool_sort, "a\na\n", "-cu") == 1 && errors.len && !out.len);
    file_write("中文", "3\n1\n2\n", 6);
    OK(tool_sort, "", "", "-no", "中文", "中文");
    FILE_IS("中文", "1\n2\n3\n");
    OK(tool_sort, "0\n", "0\n1\n2\n3\n", "-n", "--", "中文", "-");
    FAIL(tool_sort, 2, "-o", "中文", "-X");
    FILE_IS("中文", "1\n2\n3\n");
    remove_file("中文");
    FAIL(tool_sort, 2, "-k0");
    FAIL(tool_sort, 2, "-k2,1");
    FAIL(tool_sort, 2, "-k1q");
    FAIL(tool_sort, 2, "-t", "ab");
    FAIL(tool_sort, 2, "-o");
    FAIL(tool_sort, 2, "-c", "-o", "new");
    size_t size = 64u * 1024u * 1024u;
    char *large = malloc(size); assert(large);
    memset(large, 'x', size);
    assert(run(tool_sort, large, size, 0, NULL) == 2 && errors.len && !out.len);
    free(large);
}

static void test_uniq(void)
{
    OK(tool_uniq, "a\na\nb\na", "      2 a\n      1 b\n      1 a\n", "-c");
    OK(tool_uniq, "A\na\nb\nc\nc\n", "A\nc\n", "-di");
    OK(tool_uniq, "a\na\nb\nc\nc\n", "b\n", "-u");
    OK(tool_uniq, "a\na\nb\n", "", "-du");
    OK(tool_uniq, "1 abc\n2 abc\n3 xyz\n", "1 abc\n3 xyz\n", "-f1");
    OK(tool_uniq, "1 中文\n2 中文\n3 日文\n", "1 中文\n3 日文\n", "-s2");
    OK(tool_uniq, "1中文\n2中文\n", "1中文\n", "-s1", "--", "-", "-");
    OK(tool_uniq, "中a\n国a\n", "中a\n", "-s1");
    OK(tool_uniq, "\0\x1a\r\n\0\x1a\r\n\0\n", "\0\x1a\r\n\0\n", "--");
    file_write("中文", "a\na\nb\n", 6);
    OK(tool_uniq, "", "", "中文", "copy");
    FILE_IS("copy", "a\nb\n");
    assert(RUN(tool_uniq, "", "中文", "中文") == 1 && errors.len);
    FILE_IS("中文", "a\na\nb\n");
    BwStrBuf original={0}, alias={0};
    bool copied=true;
    assert(bw_pal_resolve_path(dir.data,"中文",&original) &&
           bw_pal_resolve_path(dir.data,"hard-alias",&alias));
    assert(bw_pal_hardlink_or_copy(original.data,alias.data,&copied,NULL) && !copied);
    assert(RUN(tool_uniq, "", "中文", "hard-alias") == 1 && errors.len);
    FILE_IS("中文", "a\na\nb\n");
    FILE_IS("hard-alias", "a\na\nb\n");
    remove_file("hard-alias"); bw_sb_destroy(&original); bw_sb_destroy(&alias);
    remove_file("中文"); remove_file("copy");
    FAIL(tool_uniq, 1, "-X");
    FAIL(tool_uniq, 1, "-s-1");
    FAIL(tool_uniq, 1, "-f");
    FAIL(tool_uniq, 1, "a", "b", "c");
}

static void test_seq_sleep(void)
{
    OK(tool_seq, "", "1\n2\n3\n", "3");
    OK(tool_seq, "", "-2\n-1\n0\n1\n", "-2", "1");
    OK(tool_seq, "", "3,1,-1,-3\n", "-s,", "3", "-2", "-3");
    OK(tool_seq, "", "9007199254740992\n9007199254740993\n", "9007199254740992", "9007199254740993");
    OK(tool_seq, "", "9223372036854775806\n9223372036854775807\n", "9223372036854775806", "9223372036854775807");
    OK(tool_seq, "", "-9223372036854775807\n-9223372036854775808\n", "-9223372036854775807", "-1", "-9223372036854775808");
    OK(tool_seq, "", "9223372036854775807\n-1\n", "9223372036854775807", "-9223372036854775808", "-9223372036854775808");
    OK(tool_seq, "", "-01\n000\n001\n", "-w", "-01", "001");
    OK(tool_seq, "", "0.0\n0.1\n0.2\n0.3\n", "0", ".1", ".3");
    OK(tool_seq, "", "01\n04\n07\n10\n", "-w", "1", "3", "10");
    OK(tool_seq, "", "001\n002\n003\n", "-w", "001", "003");
    OK(tool_seq, "", "-0.3\n-0.2\n-0.1\n0.0\n0.1\n0.2\n0.3\n", "-0.3", ".1", ".3");
    OK(tool_seq, "", "-2\n00\n02\n04\n", "-w", "-2", "2", "4"); /* 宽度由端点决定 */
    OK(tool_seq, "", "v=+01.0%\nv=+02.0%\n", "-f", "v=%+05.1f%%", "2");
    OK(tool_seq, "", "1.0e+00\n2.0e+00\n", "-f%.1e", "2");
    OK(tool_seq, "", "", "3", "1");
    FAIL(tool_seq, 1, "1", "0", "2");
    FAIL(tool_seq, 1, "-f%s", "2");
    FAIL(tool_seq, 1, "-f%n", "2");
    FAIL(tool_seq, 1, "-f%f%f", "2");
    FAIL(tool_seq, 1, "-f%*f", "2");
    FAIL(tool_seq, 1, "-f%9999999f", "2");
    FAIL(tool_seq, 1, "-f%Lf", "2");
    FAIL(tool_seq, 1, "-f%", "2");
    FAIL(tool_seq, 1, "-X", "2");
    FAIL(tool_seq, 1, "1", "2", "3", "4");
    FAIL(tool_seq, 1, "NaN");
    assert(run(tool_seq, "", 0, 0, NULL) == 1 && errors.len);
    OK(tool_sleep, "", "", "0.01");
    OK(tool_sleep, "", "", "--", "0s", "0.0001m", "0h", "0d");
    FAIL(tool_sleep, 1, "-1");
    FAIL(tool_sleep, 1, "0", "1x");
    FAIL(tool_sleep, 1, "1e999");
    FAIL(tool_sleep, 1, "18446744073709552");
    FAIL(tool_sleep, 1, "-X");
    assert(run(tool_sleep, "", 0, 0, NULL) == 1 && errors.len);
}

static void test_env(void)
{
    OK(tool_env, "", "", "-i");
    OK(tool_env, "", "A=中文\nB=\n", "-i", "-u", "PATH", "A=old", "A=中文", "B=");
    OK(tool_env, "", "A=1\n", "-", "-u", "DOES_NOT_EXIST", "A=1");
    assert(run(tool_env, "", 0, 0, NULL) == 0 && out.len && !errors.len);
    assert(RUN(tool_env, "", "-u", "PATH") == 0 && !errors.len);
    assert(!out.data || (strncmp(out.data, "PATH=", 5) && !strstr(out.data, "\nPATH=")));
    FAIL(tool_env, 1, "-X");
    FAIL(tool_env, 1, "-u");
    FAIL(tool_env, 1, "-u", "A=B");
    FAIL(tool_env, 1, "-i", "=bad");
    assert(RUN(tool_env, "", "-i", "-u", "PATH", "not-a-real-command") == 127 && errors.len);
    file_write("nonexec", "not executable", 14);
    assert(RUN(tool_env, "", "-i", "./nonexec") == 126 && errors.len);
    remove_file("nonexec");
    /* 真实 PAL 启动当前测试程序，验证环境覆盖、三个标准流和退出码。 */
    const char payload[] = "中文\0\x1a\r\n";
    char *args[] = {"-i", "ASAN_OPTIONS=symbolize=0", "BW_TEXT_TEST=child", self.data, "--child"};
    assert(run(tool_env, payload, sizeof(payload)-1, 5, args) == 37);
    assert(out.len == sizeof(payload)-1 && !memcmp(out.data, payload, out.len));
    assert(errors.len == 5 && !memcmp(errors.data, "child", 5));
    const char *base = strrchr(self.data, '/');
    assert(base);
    BwStrBuf path = {0};
    assert(bw_sb_append_cstr(&path, "PATH=") && bw_sb_append(&path, self.data, (size_t)(base-self.data)));
    char *relative[] = {"-i", path.data, "ASAN_OPTIONS=symbolize=0", "BW_TEXT_TEST=child", (char *)base+1, "--child"};
    assert(run(tool_env, payload, sizeof(payload)-1, 6, relative) == 37);
    assert(out.len == sizeof(payload)-1 && !memcmp(out.data, payload, out.len));
    bw_sb_destroy(&path);
    BwStrBuf link = {0};
    assert(bw_pal_resolve_path(dir.data, "env-child", &link));
    assert(bw_pal_hardlink_or_copy(self.data, link.data, NULL, NULL));
    assert(RUN(tool_env, payload, "-i", "PATH=.", "ASAN_OPTIONS=symbolize=0",
               "BW_TEXT_TEST=child", "env-child", "--child") == 37);
    assert(out.len == sizeof(payload)-1 && !memcmp(out.data, payload, out.len));
    remove_file("env-child");
    bw_sb_destroy(&link);
}

static void child_env(const char *name, size_t nl, const char *value, size_t vl, void *userdata)
{
    bool *found = userdata;
    if (nl == 4 && !memcmp(name, "PATH", nl)) return;
    if (nl == 12 && !memcmp(name, "ASAN_OPTIONS", nl)) return;
    assert(nl == 12 && !memcmp(name, "BW_TEXT_TEST", nl));
    assert(vl == 5 && !memcmp(value, "child", vl));
    *found = true;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--child")) {
        bool found = false;
        bw_pal_iter_host_env(child_env, &found);
        assert(found);
        BwFd *in = bw_fd_std(0), *out_fd = bw_fd_std(1), *err = bw_fd_std(2);
        char buf[128];
        ptrdiff_t n;
        while ((n = bw_fd_read(in, buf, sizeof(buf), NULL)) > 0)
            assert(write_all(out_fd, buf, (size_t)n, NULL));
        assert(n == 0 && write_all(err, "child", 5, NULL));
        bw_fd_release(in); bw_fd_release(out_fd); bw_fd_release(err);
        return 37;
    }
    BwStrBuf tmp = {0}, name = {0};
    assert(bw_pal_temp_dir(&tmp));
    assert(bw_pal_mktemp(tmp.data, "bash-win-text-test-XXXXXX", true, &name, NULL));
    assert(bw_pal_resolve_path(tmp.data, name.data, &dir));
    bw_sb_destroy(&tmp); bw_sb_destroy(&name);
    assert(bw_pal_self_exe(&self));
    const char *names[]={"tee","tr","cut","sort","uniq","seq","sleep","env"};
    int (*fns[])(Tool *, int, char **)={tool_tee,tool_tr,tool_cut,tool_sort,tool_uniq,tool_seq,tool_sleep,tool_env};
    for (size_t i=0;i<sizeof(fns)/sizeof(*fns);++i) {
        require_unread=true;
        assert(RUN(fns[i], "untouched", "--help")==0 && !errors.len);
        require_unread=false;
        assert(strstr(out.data,"Usage: ") && strstr(out.data,names[i]));
    }
    test_tee(); test_tr(); test_cut(); test_sort(); test_uniq(); test_seq_sleep(); test_env();
    remove_file("input"); remove_file("output"); remove_file("error");
    assert(bw_pal_rmdir(dir.data, dir.data, NULL));
    bw_sb_destroy(&dir); bw_sb_destroy(&out); bw_sb_destroy(&errors); bw_sb_destroy(&self);
    return 0;
}
