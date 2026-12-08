#include "pal/bw_pal_codec.h"
#include "base/bw_utf8.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void eq_wide(const uint16_t *w, size_t n, const char *expected)
{
    BwStrBuf s; bw_sb_init(&s);
    assert(bw_utf16_to_utf8(w, n, &s));
    assert(s.len == strlen(expected));
    assert(!memcmp(s.data, expected, s.len));
    bw_sb_destroy(&s);
}
static void argv_tests(void)
{
    const char *args[] = {"C:\\Program Files\\test.exe", "", "a b", "a\tb", "a\"b", "a b\\", "x\\\"y", "中文😀", "/F", "/dev/null"};
    uint16_t *w; size_t n;
    assert(bw_win_encode_argv_ucrt(args, sizeof(args)/sizeof(args[0]), &w, &n) == BW_CODEC_OK);
    eq_wide(w, n, "\"C:\\Program Files\\test.exe\" \"\" \"a b\" \"a\tb\" \"a\\\"b\" \"a b\\\\\" \"x\\\\\\\"y\" 中文😀 /F /dev/null");
    assert(w[n] == 0); free(w);
    char *longarg = malloc(32768);
    assert(longarg);
    memset(longarg, 'x', 32767); longarg[32767] = 0;
    const char *large[] = {"x", longarg};
    assert(bw_win_encode_argv_ucrt(large, 2, &w, &n) == BW_CODEC_ERR_TOO_LONG);
    longarg[32764] = 0;
    assert(bw_win_encode_argv_ucrt(large, 2, &w, &n) == BW_CODEC_OK);
    assert(n == 32766); free(w); free(longarg);
}
static void batch_tests(void)
{
    const char *args[] = {"", "hello world", "中文", "/F", "a\\b"};
    uint16_t *w; size_t n;
    assert(bw_win_encode_cmd_batch("C:\\Windows\\System32\\cmd.exe", "C:\\a b.cmd", args, 5, &w, &n) == BW_CODEC_OK);
    eq_wide(w, n, "\"C:\\Windows\\System32\\cmd.exe\" /d /v:off /s /c \"\"C:\\a b.cmd\" \"\" \"hello world\" \"中文\" \"/F\" \"a\\b\"\"");
    free(w);
    const char *relaxed[] = {"hello world", "a\tb", "C:\\tool\\"};
    assert(bw_win_encode_cmd_batch("cmd.exe", "C:\\Program Files (x86)\\tool\\npm.cmd",
                                   relaxed, sizeof(relaxed)/sizeof(relaxed[0]), &w, &n) == BW_CODEC_OK);
    eq_wide(w, n, "\"cmd.exe\" /d /v:off /s /c \"\"C:\\Program Files (x86)\\tool\\npm.cmd\" \"hello world\" \"a\tb\" \"C:\\tool\\\"\"");
    free(w);
    const char *bad[] = {"\r", "\n", "%", "!", "^", "&", "|", "<", ">", "\"", "\x01", "\x7f", "\xff"};
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
        assert(bw_win_encode_cmd_batch("cmd.exe", "a.cmd", &bad[i], 1, &w, &n) == BW_CODEC_ERR_UNSAFE_BATCH_CHAR);
        assert(bw_win_encode_cmd_batch("cmd.exe", bad[i], NULL, 0, &w, &n) == BW_CODEC_ERR_UNSAFE_BATCH_CHAR);
    }
    const char *paren_args[] = {"(", ")", "foo (bar)"};
    for (size_t i = 0; i < sizeof(paren_args)/sizeof(paren_args[0]); ++i)
        assert(bw_win_encode_cmd_batch("cmd.exe", "a.cmd", &paren_args[i], 1, &w, &n) == BW_CODEC_ERR_UNSAFE_BATCH_CHAR);
    char longarg[8192]; memset(longarg, 'a', sizeof(longarg)-1); longarg[sizeof(longarg)-1] = 0;
    const char *large[] = {longarg};
    assert(bw_win_encode_cmd_batch("cmd.exe", "a.cmd", large, 1, &w, &n) == BW_CODEC_ERR_TOO_LONG);
}
static void env_tests(void)
{
    const BwEnvKV env[] = {
        {"z", 1, "last", 4}, {"Path", 4, "old", 3}, {"=C:", 3, "C:\\foo", 6},
        {"=ExitCode", 9, "00000000", 8}, {"=::", 3, "::\\", 3},
        {"PATH", 4, "new", 3}, {"a", 1, "", 0}, {"é", 2, "旧", 3}, {"É", 2, "新", 3}
    };
    uint16_t *w; size_t n;
    assert(bw_win_build_env_block(env, sizeof(env)/sizeof(env[0]), &w, &n) == BW_CODEC_OK);
    const char *expected[] = {"=::=::\\", "=C:=C:\\foo", "=ExitCode=00000000", "a=", "PATH=new", "z=last", "É=新"};
    size_t off = 0;
    for (size_t i = 0; i < sizeof(expected)/sizeof(expected[0]); i++) {
        size_t j = off; while (j < n && w[j]) j++;
        assert(j < n); eq_wide(w+off, j-off, expected[i]); off = j+1;
    }
    assert(off+1 == n && w[off] == 0); free(w);
    assert(bw_win_build_env_block(NULL, 0, &w, &n) == BW_CODEC_OK && n == 2 && !w[0] && !w[1]); free(w);
    const BwEnvKV bad[] = {{"bad=name", 8, "", 0}};
    assert(bw_win_build_env_block(bad, 1, &w, &n) == BW_CODEC_ERR_INVALID);
    const BwEnvKV lone_eq[] = {{"=", 1, "x", 1}};
    assert(bw_win_build_env_block(lone_eq, 1, &w, &n) == BW_CODEC_ERR_INVALID);
    const BwEnvKV nul[] = {{"a", 1, "x\0y", 3}};
    assert(bw_win_build_env_block(nul, 1, &w, &n) == BW_CODEC_ERR_INVALID);
}
static void path_eq(BwStrBuf *s, const char *cwd, const char *p, const char *expected)
{
    assert(bw_win_resolve_path(cwd, p, true, s) == BW_CODEC_OK);
    assert(!strcmp(s->data, expected));
}
static void path_tests(void)
{
    BwStrBuf s; bw_sb_init(&s);
    path_eq(&s, "C:\\a\\b", "../c/./d", "C:\\a\\c\\d");
    path_eq(&s, "C:\\a\\b", "\\foo", "C:\\foo");
    path_eq(&s, "C:\\a", "D:/x/../../y", "D:\\y");
    path_eq(&s, "C:\\a", "//srv/share/../../x", "\\\\srv\\share\\x");
    path_eq(&s, "\\\\srv\\share\\a", "\\foo", "\\\\srv\\share\\foo");
    path_eq(&s, "C:\\a", "C:foo", "C:\\a\\foo");
    path_eq(&s, "C:\\a", "\\\\?\\C:\\x", "\\\\?\\C:\\x");
    path_eq(&s, "C:\\a", "\\\\?\\C:\\x.", "\\\\?\\C:\\x.");
    path_eq(&s, "C:\\a", "//?/unc/srv/share/x/../y", "\\\\?\\UNC\\srv\\share\\y");
    assert(bw_win_resolve_path("C:\\a", "D:relative", true, &s) == BW_CODEC_ERR_INVALID);
    assert(bw_win_resolve_path("C:\\a", "\\\\?\\", true, &s) == BW_CODEC_ERR_INVALID);
    assert(bw_win_resolve_path("C:\\a", "\\\\?\\UNC\\", true, &s) == BW_CODEC_ERR_INVALID);

    assert(bw_win_resolve_path("C:\\a", "//srv/pipe/name", true, &s) == BW_CODEC_ERR_INVALID);
    assert(bw_win_resolve_path("C:\\a", "//?/UNC/srv/PiPe/name", true, &s) == BW_CODEC_ERR_INVALID);
    char longpath[250]; memset(longpath, 'a', sizeof(longpath)-1); longpath[sizeof(longpath)-1] = 0;
    assert(bw_win_resolve_path("C:\\", longpath, true, &s) == BW_CODEC_OK);
    assert(!strncmp(s.data, "\\\\?\\C:\\", 7));
    assert(bw_win_resolve_path("\\\\srv\\share", longpath, true, &s) == BW_CODEC_OK);
    assert(!strncmp(s.data, "\\\\?\\UNC\\srv\\share\\", 18));
    assert(bw_win_resolve_path("C:\\", longpath, false, &s) == BW_CODEC_OK);
    assert(!strncmp(s.data, "C:\\", 3));
    assert(bw_is_dev_null_target("/dev/null", 9));
    assert(!bw_is_dev_null_target("/DEV/null", 9));
    assert(!bw_is_dev_null_target("/dev/null/", 10));
    assert(!bw_is_dev_null_target("NUL", 3));
    bw_sb_destroy(&s);
}
static void shebang_tests(void)
{
    BwStrBuf i, a; bw_sb_init(&i); bw_sb_init(&a);
    const char *s = "#! \t/usr/bin/env  bash -e  \r\nbody";
    assert(bw_parse_shebang(s, strlen(s), &i, &a));
    assert(!strcmp(i.data, "/usr/bin/env") && !strcmp(a.data, "bash -e"));
    assert(bw_parse_shebang("#!/bin/sh", 9, &i, &a) && a.len == 0);
    assert(!bw_parse_shebang("#! \r\n", 5, &i, &a));
    assert(!bw_parse_shebang("echo hi", 7, &i, &a));
    bw_sb_destroy(&i); bw_sb_destroy(&a);
}
int main(void)
{
    argv_tests(); batch_tests(); env_tests(); path_tests(); shebang_tests();
    return 0;
}
