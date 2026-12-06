#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#undef NDEBUG
#include <assert.h>
#include "pal/bw_pal.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static char directory[] = "/tmp/bwtools-test-XXXXXX";
static BwStrBuf out, err;
static const char *tool, *bash;

static void write_file(const char *name, const void *data, size_t len)
{
    BwFd *fd = bw_fd_open_raw(directory, name, BW_OPEN_WRITE_TRUNC, NULL);
    assert(fd && bw_fd_write(fd, data, len, NULL) == (ptrdiff_t)len);
    bw_fd_release(fd);
}
static void read_file(const char *name, BwStrBuf *s)
{
    BwFd *fd = bw_fd_open_raw(directory, name, BW_OPEN_READ, NULL);
    assert(fd);
    bw_sb_clear(s);
    char b[16384]; ptrdiff_t n;
    while ((n = bw_fd_read(fd, b, sizeof(b), NULL)) > 0) assert(bw_sb_append(s, b, (size_t)n));
    assert(n == 0);
    bw_fd_release(fd);
}
static int run(const char *exe, const char *path, const char *const *args, size_t n, bool broken)
{
    BwEnvKV env[] = {{"PATH", 4, path, strlen(path)}};
    BwFd *in = bw_fd_open_raw(directory, "input", BW_OPEN_READ, NULL);
    BwFd *output = bw_fd_open_raw(directory, "output", BW_OPEN_WRITE_TRUNC, NULL);
    BwFd *error = bw_fd_open_raw(directory, "error", BW_OPEN_WRITE_TRUNC, NULL);
    assert(in && output && error);
    if (broken) {
        BwFd *r;
        bw_fd_release(output);
        assert(bw_fd_pipe(&r, &output, NULL));
        bw_fd_release(r);
    }
    BwJob *job = bw_job_create();
    assert(job);
    BwSpawnOpts opts = {exe, args, n, directory, env, 1, in, output, error, job, false};
    BwProc *p = bw_pal_spawn(&opts, NULL);
    assert(p);
    bw_fd_release(in); bw_fd_release(output); bw_fd_release(error);
    int code;
    assert(bw_pal_wait(p, NULL, &code, NULL));
    bw_pal_proc_destroy(p); bw_job_destroy(job);
    read_file("output", &out); read_file("error", &err);
    return code;
}
#define N(a) (sizeof(a) / sizeof((a)[0]))
#define CALL(...) run(tool, "/usr/bin:/bin", (const char *const[]){tool, __VA_ARGS__}, N(((const char *const[]){tool, __VA_ARGS__})), false)
static void output_is(const void *data, size_t len)
{
    if (out.len != len || (len && memcmp(out.data, data, len))) {
        fprintf(stderr, "实际输出 %zu 字节 [%s]，预期 %zu 字节\n", out.len, out.data, len);
        abort();
    }
    if (err.len) { fprintf(stderr, "非预期 stderr: %s\n", err.data); abort(); }
}
#define EXPECT(s, ...) do { assert(CALL(__VA_ARGS__) == 0); output_is(s, sizeof(s)-1); } while (0)
static void shell(const char *path, const char *script, const char *expected)
{
    const char *args[] = {bash, "-c", script};
    int code = run(bash, path, args, N(args), false);
    if (code) fprintf(stderr, "bash: %s -> %d: %s\n", script, code, err.data);
    assert(code == 0);
    output_is(expected, strlen(expected));
}
static bool exists(const char *name)
{
    BwStat s;
    return bw_pal_stat(directory, name, false, &s);
}
static void remove_file(const char *name)
{
    BwStrBuf p = {0}; assert(bw_pal_resolve_path(directory, name, &p));
    assert(unlink(p.data) == 0); bw_sb_destroy(&p);
}
static void remove_dir(const char *name)
{
    BwStrBuf p = {0}; assert(bw_pal_resolve_path(directory, name, &p));
    assert(rmdir(p.data) == 0); bw_sb_destroy(&p);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    tool = argv[1]; bash = argv[2];
    assert(mkdtemp(directory));
    const char binary[] = "a\r\n\0\x1a\nlast";
    write_file("input", binary, sizeof(binary)-1);
    write_file("中文 文件", binary, sizeof(binary)-1);
    EXPECT("basename\ncat\ncp\ncut\ndiff\ndirname\nenv\nfind\ngrep\nhead\nls\nmkdir\nmktemp\nmv\nrealpath\nrm\nrmdir\nsed\nseq\nsleep\nsort\ntail\ntee\ntouch\ntr\nuniq\nwc\nxargs\n", "--list");
    EXPECT("bwtools 0.1.0 (bash-win)\n", "--version");
    char regex_line[1500]; memset(regex_line,'a',sizeof(regex_line));
    write_file("regex-limit",regex_line,sizeof(regex_line));
    write_file("regex-hit","a\n",2);
    assert(CALL("grep","-Eq","a+","regex-limit","regex-hit")==2);
    assert(CALL("grep","-Eq","a+","regex-hit","regex-limit")==2);
    remove_file("regex-limit"); remove_file("regex-hit");
    EXPECT(binary, "cat");
    EXPECT(binary, "cat", "--", "中文 文件");
    EXPECT("     1\ta\r\n     2\t\0\x1a\n     3\tlast", "cat", "-n");
    EXPECT("a\r\n\0\x1a\n", "head", "-n", "-1");
    EXPECT("a\r\n", "head", "-1");
    EXPECT("a\r\n", "head", "-n", "+1");
    EXPECT("a\r\n\0", "head", "-c", "4");
    EXPECT("a\r\n\0\x1a\nla", "head", "-c", "-2");
    EXPECT("last", "tail", "-1");
    EXPECT("\0\x1a\nlast", "tail", "-n", "+2");
    EXPECT("last", "tail", "-c", "4");
    EXPECT("\0\x1a\nlast", "tail", "-c", "+4");
    EXPECT("==> 中文 文件 <==\na\r\n", "head", "-v", "-1", "中文 文件");
    EXPECT("==> 中文 文件 <==\na\r\n\n==> input <==\na\r\n", "head", "-1", "中文 文件", "input");
    EXPECT("lastlast", "tail", "-q", "-1", "中文 文件", "input");
    assert(CALL("head", "中文 文件", "-n", "oops") != 0 && err.len && !out.len);
    EXPECT("2 3 10\n", "wc");
    write_file("utf8", "中文 x\n", 9);
    EXPECT("1 2 5 9 6 utf8\n", "wc", "-lwmcL", "utf8");
    EXPECT("2 3 10 中文 文件\n2 3 10 中文 文件\n4 6 20 total\n", "wc", "中文 文件", "中文 文件");
    EXPECT("bar\n", "basename", "C:\\foo\\bar.txt", ".txt");
    EXPECT("\\\n", "basename", "C:\\");
    EXPECT("dir\0foo\0", "basename", "-az", "dir/", "/foo");
    EXPECT("C:\\foo\nC:\\\n.\n/\n", "dirname", "C:\\foo\\bar", "C:\\", "file", "/");
    EXPECT("dir\0", "dirname", "-z", "dir/file");
    EXPECT("", "mkdir", "-p", "树 空格/sub", "树 空格/sub");
    assert(exists("树 空格/sub"));
    assert(CALL("mkdir", "树 空格") != 0 && err.len);
    assert(CALL("mkdir", "-p", "中文 文件") != 0 && err.len);
    assert(CALL("mkdir", "untouched", "-X") != 0 && err.len && !exists("untouched"));
    write_file("树 空格/a", "", 0); write_file("树 空格/.hidden", "", 0);
    EXPECT("a\nsub/\n", "ls", "-1F", "树 空格");
    EXPECT(".hidden\na\nsub\n", "ls", "-A", "树 空格");
    EXPECT("sub\na\n", "ls", "-r", "树 空格");
    EXPECT(".\n..\n.hidden\na\nsub\n", "ls", "-a", "树 空格");
    EXPECT("树 空格/\n", "ls", "-dF", "树 空格");
    EXPECT("树 空格:\na\nsub\n\n树 空格/sub:\n", "ls", "-R", "树 空格");
    BwStrBuf link = {0};
    assert(bw_sb_appendf(&link, "%s/树 空格/sub/loop", directory));
    assert(symlink("..", link.data) == 0);
    EXPECT("树 空格:\na\nsub\n\n树 空格/sub:\nloop\n", "ls", "-R", "树 空格");
    assert(unlink(link.data) == 0); bw_sb_destroy(&link);
    assert(CALL("ls", "-lh", "树 空格/a") == 0 && !err.len);
    assert(strstr(out.data, " 0 ") && strstr(out.data, "树 空格/a\n"));
    const char *commands[] = {"basename", "cat", "cp", "cut", "diff", "dirname", "env", "find", "grep", "head", "ls", "mkdir", "mktemp", "mv", "realpath", "rm", "rmdir", "sed", "seq", "sleep", "sort", "tail", "tee", "touch", "tr", "uniq", "wc", "xargs"};
    for (size_t i = 0; i < N(commands); ++i) {
        assert(CALL(commands[i], "-X") != 0 && err.len && !out.len);
        assert(strstr(err.data, "Try '") && strstr(err.data, " --help' for more information."));
        assert(CALL(commands[i], "--help") == 0 && !err.len);
        assert(!strncmp(out.data, "Usage: ", 7) && strstr(out.data, commands[i]) && strstr(out.data, "--help"));
    }
    assert(CALL("--help") == 0 && !err.len && strstr(out.data, "Usage: bwtools"));
    for (size_t i=0; i<N(commands); ++i) assert(strstr(out.data,commands[i]));
    assert(CALL("cat", "-n", "--help") == 0 && !err.len && strstr(out.data,"Usage: cat"));
    EXPECT("--help\n", "basename", "--", "--help");
    assert(CALL("rm", "--help", "中文 文件") == 0 && exists("中文 文件"));
    char *large = malloc(1024*1024); assert(large);
    memset(large, 'x', 1024*1024);
    large[0] = 0; large[1] = 26; large[1024*1024-1] = 'z';
    write_file("input", large, 1024*1024);
    assert(CALL("cat") == 0); output_is(large, 1024*1024);
    assert(CALL("tail", "-c", "16385") == 0); output_is(large+1024*1024-16385, 16385);
    assert(CALL("head", "-c", "-16385") == 0); output_is(large, 1024*1024-16385);
    assert(CALL("tail", "-n", "1") == 0); output_is(large, 1024*1024);
    const char *cat_args[] = {tool, "cat"};
    assert(run(tool, "/usr/bin:/bin", cat_args, N(cat_args), true) != 0 && err.len);
    memset(large, 'x', 1024*1024);
    for (size_t i = 7; i < 1024*1024; i += 8) large[i] = '\n';
    write_file("input", large, 1024*1024);
    assert(CALL("tail", "-n", "2050") == 0); output_is(large+1024*1024-16400, 16400);
    assert(CALL("head", "-n", "-2050") == 0); output_is(large, 1024*1024-16400);
    free(large);

    assert(CALL("--install", "bin 空格") == 0 && !err.len);
    for (size_t i = 0; i < N(commands); ++i) assert(strstr(out.data, commands[i]));
    assert(CALL("--install", "bin 空格") != 0 && err.len);
    BwStrBuf installed = {0};
    assert(bw_sb_appendf(&installed, "%s/bin 空格/cat", directory));
    const char *entry_args[] = {installed.data, "中文 文件"};
    assert(run(installed.data, "/usr/bin:/bin", entry_args, N(entry_args), false) == 0);
    output_is(binary, sizeof(binary)-1);
    bw_sb_destroy(&installed);
    EXPECT("", "mkdir", "conflict");
    write_file("conflict/tail", "keep", 4);
    assert(CALL("--install", "conflict") != 0 && err.len);
    assert(!exists("conflict/basename") && !exists("conflict/cat"));
    read_file("conflict/tail", &out); assert(out.len == 4 && !memcmp(out.data, "keep", 4));
    BwStrBuf path = {0};
    assert(bw_sb_appendf(&path, "%s/bin 空格:/usr/bin:/bin", directory));
    write_file("text", "ok\n", 3);
    BwStrBuf expected = {0};
    assert(bw_sb_appendf(&expected, "%s/bin 空格/cat\nok\n%s/bin 空格/cat\nok\n", directory, directory));
    shell(path.data, "p=$(command -v cat); echo \"$p\"; \"$p\" text; p=$(type -P cat); echo \"$p\"; \"$p\" text", expected.data);
    bw_sb_destroy(&expected);
    shell(path.data, "PATH=''; command -v cat || echo isolated; unset PATH; command -v cat || echo isolated", "isolated\nisolated\n");
    shell(path.data, "command -p -v cat", access("/usr/bin/cat", X_OK) == 0 ? "/usr/bin/cat\n" : "/bin/cat\n");
    shell(path.data, "command -p cat text", "ok\n");
    shell(path.data, "cat text >> text 2>/dev/null; echo $?", "1\n");
    read_file("text", &out); assert(out.len == 3 && !memcmp(out.data, "ok\n", 3));
    EXPECT("\\\\server\\share\\\n\\\\?\\C:\\\n", "dirname", "\\\\server\\share\\a", "\\\\?\\C:\\file");
    shell("/usr/bin:/bin", "echo \"$PATH\"", "/usr/bin:/bin\n");
    bw_sb_destroy(&path);
    for (size_t i = 0; i < N(commands); ++i) {
        BwStrBuf p = {0}; assert(bw_sb_appendf(&p, "bin 空格/%s", commands[i]));
        remove_file(p.data); bw_sb_destroy(&p);
    }
    remove_dir("bin 空格"); remove_file("conflict/tail"); remove_dir("conflict");
    remove_file("树 空格/a"); remove_file("树 空格/.hidden"); remove_dir("树 空格/sub"); remove_dir("树 空格");
    remove_file("text"); remove_file("utf8"); remove_file("中文 文件");
    remove_file("input"); remove_file("output"); remove_file("error");
    assert(rmdir(directory) == 0);
    bw_sb_destroy(&out); bw_sb_destroy(&err);
    return 0;
}
