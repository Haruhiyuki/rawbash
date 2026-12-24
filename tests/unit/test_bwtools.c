#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#undef NDEBUG
#include <assert.h>
#include "pal/bw_pal.h"
#include <stdarg.h>
#include <inttypes.h>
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

/* 八个新增工具经正常多调用入口执行，覆盖二进制和进程退出契约。 */
static void test_extra_commands(const char *binary, size_t binary_len)
{
    EXPECT("YQ0KABoKbGFzdA==\n", "base64");
    EXPECT("YQ0K\nABoK\nbGFz\ndA==\n", "base64", "-w", "4");
    EXPECT("YQ0KABoKbGFzdA==", "base64", "--wrap=0");
    write_file("encoded", "YQ0K \r\nABoKbGFzdA==\n", sizeof("YQ0K \r\nABoKbGFzdA==\n")-1);
    assert(CALL("base64", "-d", "encoded") == 0);
    output_is(binary, binary_len);
    write_file("encoded", "a===", 4);
    assert(CALL("base64", "--decode", "encoded") != 0 && err.len);
    write_file("encoded", "YQ==x", 5);
    assert(CALL("base64", "-d", "encoded") != 0 && err.len);
    write_file("encoded", "YQ", 2);
    assert(CALL("base64", "-d", "encoded") != 0 && err.len);
    unsigned char block[65536];
    for (size_t i=0;i<sizeof(block);++i) block[i]=(unsigned char)i;
    write_file("bytes",block,sizeof(block));
    assert(CALL("base64","-w","1","bytes")==0 && !err.len);
    write_file("encoded",out.data,out.len);
    assert(CALL("base64","-d","encoded")==0);
    output_is(block,sizeof(block));
    remove_file("bytes");
    remove_file("encoded");

    write_file("hashdata", "abc", 3);
    EXPECT("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  hashdata\n",
           "sha256sum", "hashdata");
    assert(CALL("sha256sum") == 0);
    output_is("4009326a08802e88f84e5ba9df2d92bad9a9e09568dabd2e5d7a289aa2d2c240  -\n", 68);
    const char *manifest =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad *hashdata\n"
        "4009326a08802e88f84e5ba9df2d92bad9a9e09568dabd2e5d7a289aa2d2c240  input\n";
    write_file("manifest", manifest, strlen(manifest));
    EXPECT("hashdata: OK\ninput: OK\n", "sha256sum", "-c", "manifest");
    write_file("hash\\name\nline", "abc", 3);
    EXPECT("\\ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  hash\\\\name\\nline\n",
           "sha256sum", "hash\\name\nline");
    write_file("escaped-manifest",out.data,out.len);
    EXPECT("\\hash\\\\name\\nline: OK\n", "sha256sum", "-c", "escaped-manifest");
    remove_file("escaped-manifest"); remove_file("hash\\name\nline");
    write_file("hashdata", "", 0);
    EXPECT("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855  hashdata\n",
           "sha256sum", "hashdata");
    assert(CALL("sha256sum", "--check", "manifest") != 0);
    assert(strstr(out.data, "hashdata: FAILED\n") && strstr(out.data, "input: OK\n"));
    remove_file("manifest");

    EXPECT("", "ln", "input", "hard");
    EXPECT("", "ln", "-s", "input", "symbolic");
    BwStrBuf private_path={0};
    assert(bw_pal_resolve_path(directory,"hashdata",&private_path));
    assert(chmod(private_path.data,0600)==0);
    EXPECT("-rw------- 8180\n","stat","-c","%A %f","hashdata");
    bw_sb_destroy(&private_path);
    EXPECT("hard|10|regular file\n", "stat", "-c", "%n|%s|%F", "hard");
    EXPECT("symbolic link\n", "stat", "--format=%F", "symbolic");
    EXPECT("10 regular file\n", "stat", "-L", "-c", "%s %F", "symbolic");
    assert(CALL("stat", "-c", "%Y %A %f %t", "hard") == 0 && out.len && !err.len);
    assert(CALL("ln", "hashdata", "hard") != 0 && err.len);
    assert(CALL("ln", "-f", "input", "input") != 0 && err.len);
    assert(CALL("ln", "-f", "missing", "hard") != 0 && err.len);
    EXPECT("10\n", "stat", "-c", "%s", "hard");
    EXPECT("", "ln", "-f", "hashdata", "hard");
    EXPECT("0\n", "stat", "-c", "%s", "hard");
    assert(CALL("stat", "missing") != 0 && err.len);
    EXPECT("", "mkdir", "links");
    EXPECT("", "ln", "input", "hashdata", "links");
    EXPECT("10\n0\n", "stat", "-c", "%s", "links/input", "links/hashdata");
    remove_file("links/input"); remove_file("links/hashdata"); remove_dir("links");
    remove_file("hard"); remove_file("symbolic"); remove_file("hashdata");

    EXPECT("UTC +0000 %\n", "date", "-u", "+%Z %z %%");
    assert(CALL("date", "-u", "-I") == 0 && !err.len && out.len == 11);
    assert(out.data[4]=='-' && out.data[7]=='-' && out.data[10]=='\n');
    assert(CALL("date", "--utc", "-Iseconds") == 0 && !err.len);
    assert(strstr(out.data, "T") && strstr(out.data, "+00"));
    assert(CALL("date", "-u", "+%s %N %q") == 0 && !err.len);
    char *end = NULL;
    assert(strtoimax(out.data, &end, 10) > 1577836800 && *end == ' ');
    assert(strlen(end+1) == 13 && end[10]==' ' && !strcmp(end+11, "%q\n"));

    EXPECT("ok\n", "timeout", "1s", "/bin/echo", "ok");
    assert(CALL("timeout", "0.03", "/bin/sleep", "5") == 124 && !err.len);
    assert(CALL("timeout", "-s", "KILL", "-k", "0.1s", "0.03", "/bin/sleep", "5") == 124 && !err.len);
    assert(CALL("timeout", "1s", "/bin/sh", "-c", "exit 7") == 7);
    assert(CALL("timeout", "0.05", "/bin/sh", "-c", "(sleep 0.25; touch timeout-child) & wait") == 124);
    assert(bw_pal_sleep_ms(350,NULL) && !exists("timeout-child"));
    assert(CALL("timeout", "0", "/bin/sh", "-c", "exit 11") == 11);
    assert(CALL("timeout", "1s", "rawbash-no-such-command") == 127 && err.len);
    assert(CALL("timeout", "invalid", "/bin/sleep", "5") != 0 && err.len);

    EXPECT("/bin/sh\n", "which", "/bin/sh");
    assert(CALL("which", "-a", "sh") == 0 && strstr(out.data, "/bin/sh\n") && !err.len);
    assert(CALL("which", "sh", "rawbash-no-such-command") == 1 && strstr(out.data, "/bin/sh\n"));

    const char *records = "a:2\nb:3\na:4\n";
    write_file("awk-data", records, strlen(records));
    EXPECT("start\n1 a 2\n3 a 4\n12 6 3 3\n",
           "awk", "-F", ":", "-v", "m=2",
           "BEGIN { print \"start\" } { a[$1]+=$2*m; if(NR==2) next; print NR,$1,$2 } END {print a[\"a\"],a[\"b\"],NR,FNR}",
           "awk-data");
    EXPECT("a:2\nb:3\n", "awk", "/^a:2$/, /^b:/", "awk-data");
    EXPECT("1:b:3\n", "awk", "-F", ":", "$2==3 { print NF-1 \":\" $1 \":\" $2 }", "awk-data");
    EXPECT("0\n2\nBC abc 3 2 3\n2 XXb\n0\n1\n0\n",
           "awk", "BEGIN {for(i=0;i<5;i++){if(i==1)continue; if(i==3)break; print i} "
           "print toupper(substr(\"abc\",2,2)),tolower(\"ABC\"),length(\"foo\"),index(\"abc\",\"b\"),int(3.8); "
           "x=\"aab\"; print gsub(/a/,\"X\",x),x; print (2 in a); a[2]=1; print (2 in a); delete a[2]; print (2 in a)}");
    EXPECT("3:a:c\n6\n", "awk",
           "BEGIN {n=split(\"a,b,c\",a,\",\"); printf \"%d:%s:%s\\n\", n,a[1],a[3]; "
           "for(k in a) sum+=k; print sum}");
    EXPECT("2 XbX\n1 !XbX\n", "awk",
           "BEGIN{x=\"ab\"; print gsub(/a*/,\"X\",x),x; print sub(/^/,\"!\",x),x}");
    EXPECT("1 Xa\n2 XaaX\n", "awk",
           "BEGIN{x=\"aa\"; print gsub(/^a|z/,\"X\",x),x; x=\"zaaz\"; print gsub(/^a|z/,\"X\",x),x}");
    write_file("awk-rs1","a:b:",4);
    write_file("awk-rs2","c:d",3);
    EXPECT("A a\nA b\nB c\nB d\n", "awk","-v","RS=:","{print tag,$0}","tag=A","awk-rs1","tag=B","awk-rs2");
    EXPECT("a\nb\n", "awk","BEGIN{RS=\":\"} {print}","awk-rs1");
    EXPECT("0.33 2\n[0.3333] [2]\n", "awk",
           "BEGIN{OFMT=\"%.2f\"; CONVFMT=\"%.4f\"; x=1/3; print x,2; print \"[\" x \"]\",\"[\" 2 \"]\"}");
    remove_file("awk-rs1"); remove_file("awk-rs2");
    EXPECT("a|b\n", "awk", "-F", "[,:]+", "BEGIN{OFS=\"|\"; $0=\"a,::b\"; print $1,$2}");
    EXPECT("a\tb\n", "awk", "-v", "OFS=\\t", "BEGIN{print \"a\",\"b\"}");
    EXPECT("3 6 5\n", "awk",
           "BEGIN {i=0; while(i<3) i++; x=i; x*=2; x-=1; print i,sprintf(\"%d\",i*2),x}");
    EXPECT("", "awk", "-F", ":", "$2<4 {print $1 > \"awk-out\"}", "awk-data");
    read_file("awk-out", &out); output_is("a\nb\n", 4);
    /* 重定向只写文件，stdout 为空。 */
    remove_file("awk-out");
    const char *prog = "BEGIN{OFS=\"|\"} {print FILENAME,FNR,$1} END{exit 3}";
    write_file("awk-program", prog, strlen(prog));
    assert(CALL("awk", "-F", ":", "-f", "awk-program", "awk-data") == 3 && !err.len);
    output_is("awk-data|1|a\nawk-data|2|b\nawk-data|3|a\n", sizeof("awk-data|1|a\nawk-data|2|b\nawk-data|3|a\n")-1);
    assert(CALL("awk", "BEGIN { while(1) {} }") != 0 && err.len);
    assert(CALL("awk", "BEGIN { print 1/0 }") != 0 && err.len);
    assert(CALL("awk", "BEGIN { print ( }") != 0 && err.len);
    remove_file("awk-program"); remove_file("awk-data");
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    tool = argv[1]; bash = argv[2];
    assert(mkdtemp(directory));
    const char binary[] = "a\r\n\0\x1a\nlast";
    write_file("input", binary, sizeof(binary)-1);
    write_file("中文 文件", binary, sizeof(binary)-1);
    test_extra_commands(binary, sizeof(binary)-1);
    EXPECT("awk\nbase64\nbasename\ncat\ncp\ncut\ndate\ndiff\ndirname\nenv\nfind\ngrep\nhead\nln\nls\nmkdir\nmktemp\nmv\nrealpath\nrm\nrmdir\nsed\nseq\nsha256sum\nsleep\nsort\nstat\ntail\ntee\ntimeout\ntouch\ntr\nuniq\nwc\nwhich\nxargs\n", "--list");
    EXPECT("bwtools " RAWBASH_VERSION " (rawbash)\n", "--version");
    char regex_line[1500]; memset(regex_line,'a',sizeof(regex_line));
    write_file("regex-limit",regex_line,sizeof(regex_line));
    write_file("regex-hit","a\n",2);
    assert(CALL("grep","-Eq","a+","regex-limit","regex-hit")==0);
    assert(CALL("grep","-Eq","a+","regex-hit","regex-limit")==0);
    assert(CALL("grep","-q","a","absent","regex-hit")==0 && err.len && !out.len);
    EXPECT("","grep","-q","a","regex-hit","absent");
    assert(CALL("grep","-s","a","absent")==2 && !err.len);
    assert(CALL("grep","a","output")==2 && strstr(err.data,"also the output"));
    assert(CALL("grep","-q","a","output")==1 && !err.len && !out.len);
    assert(CALL("grep","a\\+[z-a]","regex-hit")==2 && strstr(err.data,"invalid range") &&
           strstr(err.data,"a\\+[z-a]") && !strstr(err.data,"Try "));
    write_file("regex-hit","a\0b\n",4);
    assert(CALL("grep","a","regex-hit")==0 && !out.len &&
           !strcmp(err.data,"grep: regex-hit: binary file matches\n"));
    EXPECT("a\0b\n","grep","-a","a","regex-hit");
    assert(CALL("grep","-Iv","zzz","regex-hit")==1 && !out.len && !err.len);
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
    const char *commands[] = {"awk", "base64", "basename", "cat", "cp", "cut", "date", "diff", "dirname", "env", "find", "grep", "head", "ln", "ls", "mkdir", "mktemp", "mv", "realpath", "rm", "rmdir", "sed", "seq", "sha256sum", "sleep", "sort", "stat", "tail", "tee", "timeout", "touch", "tr", "uniq", "wc", "which", "xargs"};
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
    shell(path.data, "printf 'a 2\\nb 3\\n' | awk '{s+=$2} END{print s}'", "5\n");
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
