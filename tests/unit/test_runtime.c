#include "runtime/bw_runtime.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif

static BwExecResult normal(int status)
{
    return (BwExecResult){BW_FLOW_NORMAL, status, 0};
}
static BwExecResult b_true(BwShell *sh, int argc, const char *const *argv)
{
    (void)sh; (void)argc; (void)argv; return normal(0);
}
static BwExecResult b_false(BwShell *sh, int argc, const char *const *argv)
{
    (void)sh; (void)argc; (void)argv; return normal(1);
}
static BwExecResult b_echo(BwShell *sh, int argc, const char *const *argv)
{
    for (int i = 1; i < argc; ++i) {
        if (i > 1 && bw_ctx_write_fd(sh, 1, " ", 1) < 0) return normal(1);
        if (bw_ctx_write_fd(sh, 1, argv[i], strlen(argv[i])) < 0) return normal(1);
    }
    return normal(bw_ctx_write_fd(sh, 1, "\n\n", 2) < 0);
}
static BwExecResult b_both(BwShell *sh, int argc, const char *const *argv)
{
    (void)argc; (void)argv;
    return normal(bw_ctx_write_fd(sh, 1, "out\n", 4) < 0 || bw_ctx_write_fd(sh, 2, "err\n", 4) < 0);
}
static BwExecResult b_cd(BwShell *sh, int argc, const char *const *argv)
{
    return normal(argc != 2 || !bw_shell_chdir(sh, argv[1], true));
}
static BwExecResult b_local(BwShell *sh, int argc, const char *const *argv)
{
    if (argc != 2) return normal(1);
    const char *eq = strchr(argv[1], '=');
    if (!eq || (size_t)(eq - argv[1]) >= 64) return normal(1);
    char key[64]; memcpy(key, argv[1], (size_t)(eq - argv[1])); key[eq - argv[1]] = 0;
    return normal(!bw_var_declare_local(sh, key) || !bw_var_set(sh, key, eq + 1));
}
static BwExecResult b_copy(BwShell *sh, int argc, const char *const *argv)
{
    (void)argc; (void)argv;
    char buf[4096]; ptrdiff_t n;
    while ((n = bw_fd_read(bw_ctx_get_fd(sh, 0), buf, sizeof(buf), NULL)) > 0)
        if (bw_ctx_write_fd(sh, 1, buf, (size_t)n) < 0) return normal(1);
    return normal(n < 0);
}
static BwExecResult b_jump(BwShell *sh, int argc, const char *const *argv)
{
    (void)sh;
    int n = argc > 1 ? atoi(argv[1]) : 1;
    if (!strcmp(argv[0], "return")) return (BwExecResult){BW_FLOW_RETURN, n, 0};
    if (!strcmp(argv[0], "exit")) return (BwExecResult){BW_FLOW_EXIT_SHELL, n, 0};
    return (BwExecResult){!strcmp(argv[0], "break") ? BW_FLOW_BREAK : BW_FLOW_CONTINUE, 0, n};
}
static BwExecResult b_store(BwShell *sh, int argc, const char *const *argv)
{
    (void)argc; (void)argv;
    BwStrBuf value = {0}; char buf[4096]; ptrdiff_t n;
    while ((n = bw_fd_read(bw_ctx_get_fd(sh, 0), buf, sizeof(buf), NULL)) > 0)
        if (!bw_sb_append(&value, buf, (size_t)n)) { bw_sb_destroy(&value); return normal(1); }
    bool ok = n == 0 && bw_var_set(sh, "stored", value.data ? value.data : "");
    bw_sb_destroy(&value);
    return normal(!ok);
}
static BwExecResult b_block(BwShell *sh, int argc, const char *const *argv)
{
    (void)argc; (void)argv;
    if (bw_ctx_write_fd(sh, 3, "x", 1) != 1) return normal(1);
    char byte;
    return normal(bw_fd_read(bw_ctx_get_fd(sh, 0), &byte, 1, NULL) < 0);
}
typedef struct { BwFd *notify; BwCancelToken *token; } CancelCase;
static void cancel_worker(void *ud)
{
    CancelCase *c = ud; char byte;
    if (bw_fd_read(c->notify, &byte, 1, NULL) == 1) bw_cancel_trigger(c->token);
}
static bool record_job(const BwJobInfo *info, void *ud)
{
    BwJobInfo *saved = ud;
    *saved = *info; saved->desc = NULL;
    return false;
}
static BwBuiltinFn lookup(const char *s, size_t n)
{
    (void)n;
    if (!strcmp(s, "true") || !strcmp(s, ":")) return b_true;
    if (!strcmp(s, "false")) return b_false;
    if (!strcmp(s, "echo")) return b_echo;
    if (!strcmp(s, "both")) return b_both;
    if (!strcmp(s, "cd")) return b_cd;
    if (!strcmp(s, "local")) return b_local;
    if (!strcmp(s, "copy")) return b_copy;
    if (!strcmp(s, "store")) return b_store;
    if (!strcmp(s, "block")) return b_block;
    if (!strcmp(s, "return") || !strcmp(s, "break") || !strcmp(s, "continue") || !strcmp(s, "exit")) return b_jump;
    return NULL;
}
static BwExecResult eval(BwShell *sh, const char *s)
{
    return bw_shell_eval(sh, s, strlen(s), "运行时测试");
}
static void check(BwShell *sh, const char *s)
{
    BwExecResult r = eval(sh, s);
    if (r.status || r.flow != BW_FLOW_NORMAL) fprintf(stderr, "测试脚本失败 (%d,%d): %s\n", r.status, r.flow, s);
    assert(r.status == 0 && r.flow == BW_FLOW_NORMAL);
}
static void value(BwShell *sh, const char *name, const char *expected)
{
    const char *v = bw_var_get(sh, name);
    if (!v || strcmp(v, expected)) fprintf(stderr, "变量 %s：预期 <%s>，实际 <%s>\n", name, expected, v ? v : "未定义");
    assert(v && !strcmp(v, expected));
}
static void pipeline_status(BwShell *sh, const char *index, const char *expected)
{
    const char *v = bw_var_array_get(sh, "PIPESTATUS", index);
    assert(v && !strcmp(v, expected));
}
static void file_value(BwShell *sh, const char *name, const char *expected)
{
    BwFd *f = bw_fd_open(bw_shell_cwd(sh), name, BW_OPEN_READ, NULL);
    assert(f);
    char buf[128]; ptrdiff_t n = bw_fd_read(f, buf, sizeof(buf), NULL);
    assert(n >= 0 && (size_t)n == strlen(expected) && !memcmp(buf, expected, (size_t)n));
    bw_fd_release(f);
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    BwShell *sh = bw_shell_create();
    assert(sh);
    bw_shell_set_builtin_lookup(sh, lookup);
    assert(bw_var_set(sh, "PROBE", argv[1]));
    const char *slash = strrchr(argv[1], '/'), *backslash = strrchr(argv[1], '\\');
    if (backslash && (!slash || backslash > slash)) slash = backslash;
    assert(slash);
    BwStrBuf probe_dir = {0};
    assert(bw_sb_append(&probe_dir, argv[1], (size_t)(slash - argv[1])));
    assert(bw_var_set(sh, "PROBEDIR", probe_dir.data));
    assert(bw_var_set(sh, "PROBENAME", slash + 1));
    const char *oldpath = bw_var_get(sh, "PATH");
    BwStrBuf path_copy = {0};
    assert(oldpath && bw_sb_append_cstr(&path_copy, oldpath));
    check(sh, "x=$(PATH=\"$PROBEDIR\" \"$PROBENAME\" --dump-env PATH)");
    assert(strstr(bw_var_get(sh, "x"), probe_dir.data));
    value(sh, "PATH", path_copy.data);
    /* shebang 解释器按命令级 PATH 查找，脚本路径作为解释器参数。 */
    BwFd *script_fd = bw_fd_open(bw_shell_cwd(sh), "runtime-shebang", BW_OPEN_WRITE_TRUNC, NULL);
    assert(script_fd);
    BwStrBuf shebang = {0};
    assert(bw_sb_appendf(&shebang, "#!%s --dump-args\n", slash + 1));
    assert(bw_fd_write(script_fd, shebang.data, shebang.len, NULL) == (ptrdiff_t)shebang.len);
    bw_fd_release(script_fd); bw_sb_destroy(&shebang);
#ifndef _WIN32
    assert(chmod("runtime-shebang", 0700) == 0);
#endif
    check(sh, "x=$(PATH=\"$PROBEDIR\" ./runtime-shebang argument)");
    assert(strstr(bw_var_get(sh, "x"), "ARG_TEXT[1]=argument"));
    assert(remove("runtime-shebang") == 0);
    bw_sb_destroy(&path_copy); bw_sb_destroy(&probe_dir);
    check(sh, "i=0; x=\"$((i+=1))${i}\"");
    value(sh, "x", "11");
    check(sh, "a=(one two three); a[5]=six; a+=(seven); x=\"${a[@]}\"; n=${#a[@]}");
    value(sh, "x", "one two three six seven"); value(sh, "n", "5");
    assert(bw_var_set_attr(sh, "assoc", BW_VAR_ASSOC_ARRAY, true));
    check(sh, "assoc[hello]=world; x=${assoc[hello]}");
    value(sh, "x", "world");
    check(sh, "assoc=([foo]=bar [baz]=qux); x=${assoc[foo]}; n=${#assoc[@]}");
    value(sh, "x", "bar"); value(sh, "n", "2");
    BwStrList keys = {0};
    assert(bw_var_array_keys(sh, "assoc", &keys) && keys.count == 2);
    bw_strlist_destroy(&keys);
    assert(bw_var_set_attr(sh, "numbers", BW_VAR_INDEXED_ARRAY | BW_VAR_INTEGER, true));
    assert(bw_var_array_set(sh, "numbers", "2", "7"));
    assert(!bw_var_declare_global(sh, "numbers", "2+", 0, 0));
    assert(bw_var_array_len(sh, "numbers") == 1 && !bw_var_array_get(sh, "numbers", "0"));
    assert(!strcmp(bw_var_array_get(sh, "numbers", "2"), "7"));
    assert(bw_var_set_attr(sh, "ival", BW_VAR_INTEGER, true));
    assert(bw_var_set(sh, "ival", "2+3"));
    value(sh, "ival", "5");
    assert(bw_var_set_attr(sh, "ival", BW_VAR_READONLY, true));
    assert(!bw_var_set(sh, "ival", "1") && !bw_var_unset(sh, "ival"));
    BwShell *clone = bw_shell_clone_subshell(sh, true);
    assert(clone && bw_var_array_set(clone, "assoc", "foo", "child"));
    assert(!strcmp(bw_var_array_get(sh, "assoc", "foo"), "bar"));
    assert(bw_var_set(clone, "=C:", "C:\\path"));
    assert(bw_var_set_attr(clone, "=C:", BW_VAR_EXPORT, true));
    BwEnvKV *exports = NULL; size_t export_count = 0;
    assert(bw_var_iter_exports(clone, NULL, 0, &exports, &export_count));
    bool found = false;
    for (size_t i = 0; i < export_count; ++i) if (!strcmp(exports[i].name, "=C:")) found = true;
    assert(found);
    free(exports); bw_shell_destroy(clone);
    check(sh, "outer=global; f() { local outer=local; g; }; g() { seen=$outer; outer=changed; }; f");
    value(sh, "outer", "global"); value(sh, "seen", "local");
    check(sh, "f() { local outer=local; outer=(a b); observed=${outer[1]}; return 7; bad=1; }; f || captured=$?");
    value(sh, "outer", "global"); value(sh, "observed", "b"); value(sh, "captured", "7");
    check(sh, "for i in a b; do for j in c d; do seen=$i$j; break 2; done; bad=1; done");
    value(sh, "seen", "ac");
    check(sh, "i=0; for x in a b c; do ((i+=1)); continue; bad=1; done");
    value(sh, "i", "3");
    assert(!bw_var_get(sh, "bad"));
    assert(eval(sh, "depth() { if (($1>0)); then depth \"$(($1-1))\"; fi; }; depth 70").status != 0);
    check(sh, "depth 2");
    check(sh, "x=$(echo hello)");
    value(sh, "x", "hello");
    check(sh, "x=$(\"$PROBE\" --dump-args /F /c /dev/null)");
    assert(strstr(bw_var_get(sh, "x"), "ARG_TEXT[0]=/F"));
    assert(strstr(bw_var_get(sh, "x"), "ARG_TEXT[1]=/c"));
    assert(strstr(bw_var_get(sh, "x"), "ARG_TEXT[2]=/dev/null"));
    check(sh, "x=$(\"$PROBE\" --write-bytes 4 13)");
    value(sh, "x", "\r\r\r\r");
    check(sh, "v=CRLF\r\nx=$v\r\n");
    value(sh, "x", "CRLF");
    check(sh, "x=$(\"$PROBE\" --echo-stdin <&-)");
    value(sh, "x", "");
    assert(eval(sh, "\"$PROBE\" --write-bytes 8 65 >&-").status != 0);
    check(sh, "x=$(echo $BASH_SUBSHELL); y=$( (echo $BASH_SUBSHELL) | copy )");
    value(sh, "x", "1"); value(sh, "y", "2");
    check(sh, "x=$(FOO=1 \"$PROBE\" --dump-env FOO)");
    assert(strstr(bw_var_get(sh, "x"), "ENV:FOO=1"));
    assert(!bw_var_get(sh, "FOO"));
    check(sh, "x=$(both >runtime-redir-a 2>&1); y=$(both 2>&1 >runtime-redir-b)");
    value(sh, "x", ""); value(sh, "y", "err");
    file_value(sh, "runtime-redir-a", "out\nerr\n"); file_value(sh, "runtime-redir-b", "out\n");
    check(sh, "[[ -e runtime-redir-a && -f runtime-redir-a && -r runtime-redir-a && -w runtime-redir-a && -s runtime-redir-a && ! -L runtime-redir-a && -x \"$PROBE\" ]]");
    bw_shell_opts(sh)->noclobber = true;
    assert(eval(sh, "echo bad >runtime-redir-a").status == 1);
    file_value(sh, "runtime-redir-a", "out\nerr\n");
    check(sh, "echo ignored >/dev/null");
    check(sh, "echo replaced >|runtime-redir-a");
    bw_shell_opts(sh)->noclobber = false;
    file_value(sh, "runtime-redir-a", "replaced\n\n");
    (void)remove("runtime-redir-f");
    check(sh, "f() { echo body; } >runtime-redir-f");
    BwStat st = {0};
    assert(!bw_pal_stat(bw_shell_cwd(sh), "runtime-redir-f", true, &st));
    check(sh, "f");
    file_value(sh, "runtime-redir-f", "body\n\n");
    assert(remove("runtime-redir-f") == 0);
    check(sh, "x=$(exec >runtime-redir-exec; echo durable)");
    value(sh, "x", "");
    file_value(sh, "runtime-redir-exec", "durable\n\n");
    assert(remove("runtime-redir-exec") == 0);
    check(sh, "exec 3>runtime-redir-c; echo fd >&3; exec 3>&-");
    file_value(sh, "runtime-redir-c", "fd\n\n");
    check(sh, "{ exec 3>runtime-redir-persist; } >/dev/null; echo persisted >&3; exec 3>&-");
    file_value(sh, "runtime-redir-persist", "persisted\n\n");
    assert(remove("runtime-redir-persist") == 0);
    assert(remove("runtime-redir-a") == 0); assert(remove("runtime-redir-b") == 0); assert(remove("runtime-redir-c") == 0);
    check(sh, "x=$(\"$PROBE\" --write-bytes 200000 65 | copy | (copy) | \"$PROBE\" --echo-stdin)");
    assert(strlen(bw_var_get(sh, "x")) == 200000);
    check(sh, "\"$PROBE\" --write-bytes 200000 65 | \"$PROBE\" --early-close");
    pipeline_status(sh, "1", "0");
    check(sh, "\"$PROBE\" --write-bytes 200000 65 | runtime-no-such-command-2026 | copy >/dev/null");
    pipeline_status(sh, "1", "127"); pipeline_status(sh, "2", "0");
    bw_shell_opts(sh)->pipefail = true;
    assert(eval(sh, "\"$PROBE\" --write-bytes 200000 65 | runtime-no-such-command-2026 | copy >/dev/null").status == 127);
    assert(eval(sh, "\"$PROBE\" --exit-code 7 | false | \"$PROBE\" --exit-code 0").status == 1);
    pipeline_status(sh, "0", "7"); pipeline_status(sh, "1", "1"); pipeline_status(sh, "2", "0");
    bw_shell_opts(sh)->pipefail = false;
    check(sh, "echo isolated | store");
    assert(!bw_var_get(sh, "stored"));
    bw_shell_opts(sh)->lastpipe = true;
    check(sh, "echo parent | store");
    value(sh, "stored", "parent\n\n");
    bw_shell_opts(sh)->lastpipe = false;
    BwStrBuf script = {0};
    assert(bw_sb_append_cstr(&script, "x=$(\"$PROBE\" --echo-stdin <<'EOF'\n"));
    for (size_t i = 0; i < 128 * 1024; ++i) assert(bw_sb_push_char(&script, 'a'));
    assert(bw_sb_append_cstr(&script, "\nEOF\n)"));
    check(sh, script.data);
    assert(strlen(bw_var_get(sh, "x")) == 128 * 1024);
    bw_sb_clear(&script);
    assert(bw_sb_append_cstr(&script, "true <<'EOF'\n"));
    for (size_t i = 0; i < 128 * 1024; ++i) assert(bw_sb_push_char(&script, 'b'));
    assert(bw_sb_append_cstr(&script, "\nEOF\n"));
    check(sh, script.data);
    bw_sb_clear(&script);
    assert(bw_sb_append_cstr(&script, "exec 3<<'EOF'\n"));
    for (size_t i = 0; i < 128 * 1024; ++i) assert(bw_sb_push_char(&script, 'c'));
    assert(bw_sb_append_cstr(&script, "\nEOF\nstore <&3; exec 3<&-"));
    check(sh, script.data);
    assert(strlen(bw_var_get(sh, "stored")) == 128 * 1024 + 1);
    bw_sb_destroy(&script);
    BwStrBuf oldcwd = {0};
    assert(bw_sb_append_cstr(&oldcwd, bw_shell_cwd(sh)));
    check(sh, "x=$( (cd ..; \"$PROBE\" --dump-cwd) | (cd .; copy; \"$PROBE\" --dump-cwd) )");
    assert(!strcmp(bw_shell_cwd(sh), oldcwd.data));
    BwStrBuf parent = {0}, expected = {0};
    assert(bw_pal_resolve_path(oldcwd.data, "..", &parent));
    assert(bw_sb_appendf(&expected, "CWD=%s\nCWD=%s", parent.data, oldcwd.data));
    value(sh, "x", expected.data);
    bw_sb_destroy(&parent); bw_sb_destroy(&expected); bw_sb_destroy(&oldcwd);
    check(sh, "[[ -d . && -n hello && ! -z x && ( 5 -gt 3 || 1 -eq 2 ) && abc == a* && abc != b* && a < b && z > b ]]");
    check(sh, "[[ a*xyz == 'a*'* && abc != 'a*' && 2 -ne 3 && 2 -le 2 && 3 -ge 2 && 2 -lt 3 ]]");
    assert(eval(sh, "[[ abc =~ 'a.*' ]]").status == 1);
    check(sh, "[[ ab123 =~ ^([a-z]+)([0-9]+)$ ]]");
    assert(!strcmp(bw_var_array_get(sh, "BASH_REMATCH", "0"), "ab123"));
    assert(!strcmp(bw_var_array_get(sh, "BASH_REMATCH", "2"), "123"));
    BwFd *block_read = NULL, *block_write = NULL, *notify_read = NULL, *notify_write = NULL;
    assert(bw_fd_pipe(&block_read, &block_write, NULL));
    assert(bw_fd_pipe(&notify_read, &notify_write, NULL));
    BwFd *original = bw_fd_retain(bw_ctx_get_fd(sh, 0));
    bw_ctx_set_fd(sh, 0, block_read);
    bw_ctx_set_fd(sh, 3, notify_write);
    bw_fd_release(block_read); bw_fd_release(notify_write);
    CancelCase cancel = {notify_read, bw_shell_get_cancel_token(sh)};
    BwThread *cancel_thread = bw_thread_spawn(cancel_worker, &cancel);
    assert(cancel_thread);
    assert(bw_shell_set_trap(sh, "INT", "interrupted=yes"));
    BwExecResult stopped = eval(sh, "block");
    assert(stopped.flow == BW_FLOW_CANCELLED && stopped.status == 130);
    bw_thread_join(cancel_thread);
    /* 父取消必须穿透独立的 procsub 令牌，包括等待输出替换收尾的阶段。 */
    cancel_thread = bw_thread_spawn(cancel_worker, &cancel);
    assert(cancel_thread);
    stopped = eval(sh, "copy < <(block)");
    assert(stopped.flow == BW_FLOW_CANCELLED && stopped.status == 130);
    bw_thread_join(cancel_thread);
    bw_ctx_set_fd(sh, 4, bw_ctx_get_fd(sh, 0));
    cancel_thread = bw_thread_spawn(cancel_worker, &cancel);
    assert(cancel_thread);
    stopped = eval(sh, "true > >(block <&4)");
    assert(stopped.flow == BW_FLOW_CANCELLED && stopped.status == 130);
    bw_thread_join(cancel_thread);
    /* 未读取的无限生产者也必须在父取消时安全回收。 */
    cancel_thread = bw_thread_spawn(cancel_worker, &cancel);
    assert(cancel_thread);
    stopped = eval(sh, "true <(echo x >&3; while true; do :; done)");
    assert(stopped.flow == BW_FLOW_CANCELLED && stopped.status == 130);
    bw_thread_join(cancel_thread);
    bw_ctx_set_fd(sh, 4, NULL);
    bw_ctx_set_fd(sh, 0, original); bw_fd_release(original); bw_ctx_set_fd(sh, 3, NULL);
    bw_fd_release(block_write); bw_fd_release(notify_read);
    value(sh, "interrupted", "yes");
    check(sh, "true");
    assert(bw_shell_set_trap(sh, "DEBUG", "debug_seen=yes"));
    check(sh, "true");
    value(sh, "debug_seen", "yes");
    assert(bw_shell_set_trap(sh, "DEBUG", NULL));
    assert(bw_shell_set_trap(sh, "ERR", "err_seen=$?"));
    bw_shell_opts(sh)->errexit = true;
    check(sh, "f() { false; rescued=yes; }; if f; then ok=yes; fi; if false; then bad=1; fi; false || true; ! false; while false; do bad=2; done; false && bad=3; ok=yes");
    value(sh, "rescued", "yes");
    assert(!bw_var_get(sh, "bad") && !bw_var_get(sh, "err_seen"));
    assert(eval(sh, "false; bad=4").flow == BW_FLOW_EXIT_SHELL);
    value(sh, "err_seen", "1");
    assert(!bw_var_get(sh, "bad"));
    assert(bw_shell_set_trap(sh, "EXIT", "exit_seen=$?"));
    bw_shell_run_exit_trap(sh);
    value(sh, "exit_seen", "1");
    bw_shell_destroy(sh);
    /* 同一根 Job 中，取消一个前台进程不能结束另一个正常进程。 */
    BwJob *shared = bw_job_create(); assert(shared);
    BwCancelToken *token = bw_cancel_create(); assert(token);
    BwFd *r = NULL, *w = NULL;
    assert(bw_fd_pipe(&r, &w, NULL));
    BwFd *sink = bw_fd_open(NULL, "/dev/null", BW_OPEN_WRITE_TRUNC, NULL); assert(sink);
    const char *sleep_args[] = {argv[1], "--sleep-ms", "10000"};
    const char *copy_args[] = {argv[1], "--echo-stdin"};
    BwStrBuf cwd = {0}; assert(bw_pal_getcwd(&cwd));
    BwSpawnOpts first = {argv[1], sleep_args, 3, cwd.data, NULL, 0, NULL, sink, sink, shared, false};
    BwSpawnOpts second = {argv[1], copy_args, 2, cwd.data, NULL, 0, r, sink, sink, shared, false};
    BwProc *foreground = bw_pal_spawn(&first, NULL), *other = bw_pal_spawn(&second, NULL);
    assert(foreground && other);
    bw_fd_release(r);
    bw_cancel_trigger(token);
    int code = 0;
    assert(!bw_pal_wait(foreground, token, &code, NULL));
    bw_pal_proc_destroy(foreground);
    assert(bw_fd_write(w, "test", 4, NULL) == 4);
    bw_fd_release(w);
    assert(bw_pal_wait(other, NULL, &code, NULL) && code == 0);
    bw_pal_proc_destroy(other); bw_fd_release(sink);
    bw_cancel_destroy(token); bw_job_destroy(shared); bw_sb_destroy(&cwd);
    /* 原生命令后台启动返回真实 PID，销毁根上下文时取消并回收。 */
    sh = bw_shell_create();
    assert(sh && bw_var_set(sh, "PROBE", argv[1]));
    check(sh, "\"$PROBE\" --sleep-ms 10000 &");
    assert(bw_shell_last_bg_pid(sh) != 0 && bw_shell_last_bg_pid(sh) != bw_pal_current_pid());
    BwJobInfo info = {0};
    bw_shell_iter_jobs(sh, record_job, &info);
    assert(info.id == 1 && info.pid == bw_shell_last_bg_pid(sh) && !info.done);
    assert(bw_shell_kill_job(sh, "%+", BW_SIG_NONE, NULL));
    assert(bw_shell_kill_job(sh, "%1", BW_SIG_KILL, NULL));
    const char *target[] = {"%1"};
    assert(bw_shell_wait(sh, target, 1) == 137);
    assert(bw_shell_wait(sh, target, 1) == 127);
    /* 有重定向的原生后台命令仍应异步发布真实 PID。 */
    check(sh, "\"$PROBE\" --sleep-ms 10000 >/dev/null &");
    memset(&info, 0, sizeof(info));
    for (int tries = 0; tries < 200 && !info.pid; ++tries) {
        bw_shell_iter_jobs(sh, record_job, &info);
        if (!info.pid) bw_pal_sleep_ms(10, NULL);
    }
    assert(info.id == 1 && info.pid && !info.done);
    assert(bw_shell_kill_job(sh, "%1", BW_SIG_TERM, NULL));
    assert(bw_shell_wait(sh, target, 1) == 143);
    /* 子 shell 的后台任务由根表持有，子 shell 返回不必等待任务结束。 */
    bw_shell_set_builtin_lookup(sh, lookup);
    BwFd *task_read = NULL, *task_write = NULL, *ready_read = NULL, *ready_write = NULL;
    assert(bw_fd_pipe(&task_read, &task_write, NULL));
    assert(bw_fd_pipe(&ready_read, &ready_write, NULL));
    bw_ctx_set_fd(sh, 0, task_read); bw_ctx_set_fd(sh, 3, ready_write);
    bw_fd_release(task_read); bw_fd_release(ready_write);
    check(sh, "(block 0<&0 &); true");
    char ready;
    assert(bw_fd_read(ready_read, &ready, 1, NULL) == 1);
    assert(bw_fd_write(task_write, "x", 1, NULL) == 1);
    bw_fd_release(task_write); bw_fd_release(ready_read);
    bw_ctx_set_fd(sh, 3, NULL);
    bw_reap_background(sh);
    bw_shell_destroy(sh);
    sh = bw_shell_create();
    assert(sh);
    clone = bw_shell_clone_subshell(sh, true);
    assert(clone);
    bw_shell_destroy(sh);
    assert(bw_var_set(clone, "PROBE", argv[1]));
    check(clone, "\"$PROBE\" --exit-code 0");
    BwExecResult replaced = eval(clone, "exec \"$PROBE\" --exit-code 17; bad=1");
    assert(replaced.flow == BW_FLOW_EXIT_SHELL && replaced.status == 17);
    assert(!bw_var_get(clone, "bad"));
    bw_shell_destroy(clone);
    return 0;
}
