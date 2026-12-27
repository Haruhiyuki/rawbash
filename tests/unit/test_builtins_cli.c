#include "builtins/bw_builtins.h"
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <errno.h>
#endif
#define CHECK(c) do {if(!(c)) {fprintf(stderr,"失败: %s:%d: %s\n",__FILE__,__LINE__,#c);exit(1);}} while(0)
static void capture_fd(BwShell *sh,const char *script,const char *expected,int status,int fd,bool contains)
{
    BwFd *r=NULL,*w=NULL;CHECK(bw_fd_pipe(&r,&w,NULL));
    BwFd *old=bw_fd_retain(bw_ctx_get_fd(sh,fd));
    bw_ctx_set_fd(sh,fd,w);bw_fd_release(w);
    BwExecResult result=bw_shell_eval(sh,script,strlen(script),"test");
    bw_ctx_set_fd(sh,fd,old);bw_fd_release(old);
    BwStrBuf out={0};char buf[256];ptrdiff_t n;
    while((n=bw_fd_read(r,buf,sizeof(buf),NULL))>0) CHECK(bw_sb_append(&out,buf,(size_t)n));
    bw_fd_release(r);
    CHECK(n==0);
    if(result.status!=status||(contains?!strstr(out.data?out.data:"",expected):strcmp(out.data?out.data:"",expected))) fprintf(stderr,"脚本: %s\n实际: [%s], %d; 期望: [%s], %d\n",script,out.data?out.data:"",result.status,expected,status);
    CHECK(result.status==status);
    CHECK(contains?strstr(out.data?out.data:"",expected)!=NULL:!strcmp(out.data?out.data:"",expected));
    bw_sb_destroy(&out);
}
static void capture(BwShell *sh,const char *script,const char *expected,int status)
{
    capture_fd(sh,script,expected,status,1,false);

}
static bool count_builtin(const char *name, void *ud)
{
    CHECK(bw_builtins_lookup(name,strlen(name)));
    ++*(size_t *)ud;
    return true;
}
static int cli_code(BwShell *sh,const char *const *argv,size_t argc,const char *input,const char *expected)
{
    BwFd *r=NULL,*w=NULL,*in=NULL,*writer=NULL;
    CHECK(bw_fd_pipe(&r,&w,NULL));CHECK(bw_fd_pipe(&in,&writer,NULL));
    if(input) CHECK(bw_fd_write(writer,input,strlen(input),NULL)==(ptrdiff_t)strlen(input));
    bw_fd_release(writer);
    BwFd *oldin=bw_fd_retain(bw_ctx_get_fd(sh,0)),*oldout=bw_fd_retain(bw_ctx_get_fd(sh,1));
    bw_ctx_set_fd(sh,0,in);bw_fd_release(in);
    bw_ctx_set_fd(sh,1,w);bw_fd_release(w);
    BwExecResult res=bw_shell_exec_external(sh,argv,argc,NULL,0);
    bw_ctx_set_fd(sh,0,oldin);bw_fd_release(oldin);
    bw_ctx_set_fd(sh,1,oldout);bw_fd_release(oldout);
    BwStrBuf buf={0};char b[256];ptrdiff_t n;
    while((n=bw_fd_read(r,b,sizeof(b),NULL))>0) CHECK(bw_sb_append(&buf,b,(size_t)n));
    bw_fd_release(r);
    CHECK(n==0);
    if(strcmp(buf.data?buf.data:"",expected)) fprintf(stderr,"CLI 实际: [%s], 期望: [%s]\n",buf.data?buf.data:"",expected);
    CHECK(!strcmp(buf.data?buf.data:"",expected));bw_sb_destroy(&buf);
    return res.status;
}
static void cli(BwShell *sh,const char *const *argv,size_t argc,const char *input,const char *expected,int code)
{
    int status=cli_code(sh,argv,argc,input,expected);
    if(status!=code) fprintf(stderr,"CLI 状态: %d, 期望: %d\n",status,code);
    CHECK(status==code);
}
static void cli_env(BwShell *sh, const char *name, const char *value)
{
    CHECK(bw_var_set(sh, name, value) && bw_var_set_attr(sh, name, BW_VAR_EXPORT, true));
}

static void tools_cli(const char *exe)
{
    BwShell *sh = bw_shell_create();
    CHECK(sh);
    BwStrBuf temp = {0}, full = {0}, dir = {0}, original = {0}, before = {0}, prepend = {0};
    BwStrBuf duplicate = {0}, staged_exe = {0}, invalid_dir = {0}, tail = {0};
#ifdef _WIN32
    const char sep = ';';
    const char *sysdir = "\"%sYsTeMrOoT%/sYsTeM32/\"";
    const char *other_sysdir = "%WINDIR%\\System32";
#else
    const char sep = ':';
    const char *sysdir = "/synthetic/system32/";
    const char *other_sysdir = "/synthetic/system32";
    cli_env(sh, "RAWBASH_TEST_SYSDIR", other_sysdir);
#endif
    CHECK(bw_pal_mktemp(bw_shell_cwd(sh), "rawbash-cli-tools-XXXXXX", true, &temp, NULL));
    CHECK(bw_pal_resolve_path(bw_shell_cwd(sh), temp.data, &full));
    CHECK(bw_pal_mkdir(full.data, "tools space", NULL));
    CHECK(bw_pal_resolve_path(full.data, "tools space", &dir));
    cli_env(sh, "RAWBASH_TOOLS_DIR", dir.data);
    CHECK(bw_var_unset(sh, "RAWBASH_TOOLS_PRECEDENCE"));
#ifdef _WIN32
    CHECK(bw_sb_push_char(&duplicate, '"'));
    for (size_t j = 0; j < dir.len; ++j) {
        char ch = dir.data[j];
        CHECK(bw_sb_push_char(&duplicate, ch == '\\' ? '/' : (char)toupper((unsigned char)ch)));
    }
    CHECK(bw_sb_append_cstr(&duplicate, "/\""));
#else
    CHECK(bw_sb_appendf(&duplicate, "%s/", dir.data));
#endif
    /* 包含首尾空项、连续空项、重复工具项与第二个系统目录。 */
    CHECK(bw_sb_appendf(&original, "%cuser%c%c%s%c%s%c%s%c%s%c", sep, sep, sep,
                        duplicate.data, sep, sysdir, sep, dir.data, sep, other_sysdir, sep));
    CHECK(bw_sb_appendf(&before, "%cuser%c%c%s%c%s%c%s%c", sep, sep, sep,
                        dir.data, sep, sysdir, sep, other_sysdir, sep));
    CHECK(bw_sb_appendf(&prepend, "%s%c%cuser%c%c%s%c%s%c", dir.data, sep, sep, sep, sep,
                        sysdir, sep, other_sysdir, sep));
    cli_env(sh, "PATH", original.data);
    const char *script = "printf '%s' \"${PATH-unset}\"";
    const char *plain[] = {exe, "-c", script};
    const char *first[] = {exe, "--tools-first", "-c", script};
    const char *long_first[] = {exe, "--tools=before-system32", "-c", script};
    const char *front[] = {exe, "--tools=prepend", "-c", script};
    const char *off[] = {exe, "--tools=off", "-c", script};
    const char *invalid[] = {exe, "--tools=bogus", "-c", "echo BAD"};
    const char *stop[] = {exe, "-c", "--", "printf '%s' \"$1\"", "name", "--tools=bogus"};
#ifdef _WIN32
    cli(sh, plain, 3, NULL, before.data, 0);
    cli_env(sh, "RAWBASH_TOOLS_PRECEDENCE", "invalid");
    cli(sh, plain, 3, NULL, before.data, 0);
    cli_env(sh, "RAWBASH_TOOLS_PRECEDENCE", "");
    cli(sh, plain, 3, NULL, before.data, 0);
#else
    cli(sh, plain, 3, NULL, original.data, 0);
#endif
    cli(sh, first, 4, NULL, before.data, 0);
    cli(sh, long_first, 4, NULL, before.data, 0);
    cli(sh, front, 4, NULL, prepend.data, 0);
    cli_env(sh, "RAWBASH_TOOLS_PRECEDENCE", "prepend");
    cli(sh, plain, 3, NULL, prepend.data, 0);
    cli(sh, off, 4, NULL, original.data, 0);
    cli(sh, first, 4, NULL, before.data, 0);
    const char *last[] = {exe, "--tools=prepend", "--tools=off", "-c", script};
    cli(sh, last, 5, NULL, original.data, 0);
    cli(sh, invalid, 4, NULL, "", 2);
    cli(sh, stop, 6, NULL, "--tools=bogus", 0);
    cli_env(sh, "RAWBASH_TOOLS_PRECEDENCE", "before-system32");
    cli(sh, plain, 3, NULL, before.data, 0);
    cli_env(sh, "RAWBASH_TOOLS_PRECEDENCE", "off");
    cli(sh, plain, 3, NULL, original.data, 0);
    /* 第二种系统目录拼写也能独立匹配。 */
    cli_env(sh, "PATH", other_sysdir);
    CHECK(bw_sb_appendf(&tail, "%s%c%s", dir.data, sep, other_sysdir));
    cli(sh, first, 4, NULL, tail.data, 0);
#ifndef _WIN32
    /* 主机未设置测试专用系统目录时不得假定任何目录是 System32。 */
    CHECK(bw_var_unset(sh, "RAWBASH_TEST_SYSDIR"));
    bw_sb_clear(&tail);
    CHECK(bw_sb_appendf(&tail, "%s%c%s", other_sysdir, sep, dir.data));
    cli(sh, first, 4, NULL, tail.data, 0);
    cli_env(sh, "RAWBASH_TEST_SYSDIR", other_sysdir);
#endif
    bw_sb_clear(&tail);

    /* 无匹配系统目录时追加，保留最后一个空项。 */
    BwStrBuf no_sys = {0};
    CHECK(bw_sb_appendf(&no_sys, "user%c", sep));
    cli_env(sh, "PATH", no_sys.data);
    CHECK(bw_sb_appendf(&tail, "%s%c%s", no_sys.data, sep, dir.data));
    cli(sh, first, 4, NULL, tail.data, 0);
    cli_env(sh, "PATH", "");
    cli(sh, front, 4, NULL, "", 0);
    cli(sh, first, 4, NULL, "", 0);
    CHECK(bw_var_unset(sh, "PATH"));
    cli(sh, front, 4, NULL, "unset", 0);
    cli(sh, first, 4, NULL, "unset", 0);

    /* 模拟发行目录，验证无效覆盖目录时回退与缺失目录时的无副作用。 */
    CHECK(bw_pal_mkdir(full.data, "bin", NULL));
#ifdef _WIN32
    CHECK(bw_pal_resolve_path(full.data, "bin/bash.exe", &staged_exe));
#else
    CHECK(bw_pal_resolve_path(full.data, "bin/bash", &staged_exe));
#endif
    CHECK(bw_pal_hardlink_or_copy(exe, staged_exe.data, NULL, NULL));
    cli_env(sh, "PATH", "user");
    cli_env(sh, "RAWBASH_TOOLS_DIR", staged_exe.data); /* 文件不是有效目录。 */
    const char *staged[] = {staged_exe.data, "--tools=prepend", "-c", script};
    cli(sh, staged, 4, NULL, "user", 0);
    CHECK(bw_pal_mkdir(full.data, "tools", NULL));
    CHECK(bw_pal_resolve_path(full.data, "tools", &invalid_dir));
#ifdef _WIN32
    cli(sh, staged, 4, NULL, "user", 0);
    BwStrBuf marker={0};
    CHECK(bw_pal_resolve_path(invalid_dir.data, "sort.exe", &marker));
    CHECK(bw_pal_hardlink_or_copy(exe, marker.data, NULL, NULL));
#endif
    bw_sb_clear(&tail);
    CHECK(bw_sb_appendf(&tail, "%s%cuser", invalid_dir.data, sep));
    cli(sh, staged, 4, NULL, tail.data, 0);
    CHECK(bw_var_unset(sh, "RAWBASH_TOOLS_DIR"));
    cli(sh, staged, 4, NULL, tail.data, 0);
#ifdef _WIN32
    CHECK(bw_pal_unlink(full.data, marker.data, false, NULL));
    bw_sb_destroy(&marker);
#endif
    CHECK(bw_pal_unlink(full.data, staged_exe.data, false, NULL));
    CHECK(bw_pal_rmdir(full.data, "bin", NULL));
    CHECK(bw_pal_rmdir(full.data, "tools", NULL));
    CHECK(bw_pal_rmdir(full.data, dir.data, NULL));
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh), full.data, NULL));
    bw_sb_destroy(&temp); bw_sb_destroy(&full); bw_sb_destroy(&dir); bw_sb_destroy(&original);
    bw_sb_destroy(&before); bw_sb_destroy(&prepend); bw_sb_destroy(&duplicate);
    bw_sb_destroy(&staged_exe); bw_sb_destroy(&invalid_dir); bw_sb_destroy(&tail);
    bw_sb_destroy(&no_sys);
    bw_shell_destroy(sh);
}

static void history_rc(const char *home,const char *content)
{
    BwFd *fd=bw_fd_open_raw(home,".bashrc",BW_OPEN_WRITE_TRUNC,NULL);
    CHECK(fd);
    CHECK(bw_fd_write(fd,content,strlen(content),NULL)==(ptrdiff_t)strlen(content));
    bw_fd_release(fd);
}
static void history_file_expect(const char *home,const char *expected)
{
    BwFd *fd=bw_fd_open_raw(home,".bash_history",BW_OPEN_READ,NULL);
    CHECK(fd);
    char buf[512]={0};
    ptrdiff_t n=bw_fd_read(fd,buf,sizeof(buf),NULL);
    CHECK(n==(ptrdiff_t)strlen(expected) && !memcmp(buf,expected,(size_t)n));
    bw_fd_release(fd);
}
static void history_cli(const char *exe)
{
    BwShell *sh=bw_shell_create();CHECK(sh);
    BwStrBuf home={0};
    CHECK(bw_pal_mktemp(bw_shell_cwd(sh),"rawbash-cli-hist-XXXXXX",true,&home,NULL));
    BwStrBuf full={0};
    CHECK(bw_pal_resolve_path(bw_shell_cwd(sh),home.data,&full));
    CHECK(bw_var_set(sh,"HOME",full.data) && bw_var_set_attr(sh,"HOME",BW_VAR_EXPORT,true));
    CHECK(bw_var_unset(sh,"HISTFILE") && bw_var_unset(sh,"HISTSIZE") && bw_var_unset(sh,"HISTFILESIZE"));
    const char *args[]={exe,"-i"};
    BwStat st={0};
    history_rc(full.data,"test \"$HISTFILE\" = \"$HOME/.bash_history\" && echo default; unset HISTFILE\n");
    cli(sh,args,2,"echo hello\nexit\n","default\nhello\n",0);
    CHECK(!bw_pal_stat(full.data,".bash_history",true,&st));
    history_rc(full.data,"HISTFILE=\n");
    cli(sh,args,2,"trap 'echo done' EXIT\necho a\\\nb\\\n","ab\ndone\n",0);
    cli(sh,args,2,"false\n\\\n","",1);
    cli(sh,args,2,"echo 'open\n","",2);
    cli(sh,args,2,"echo hello\nexit\n","hello\n",0);
    CHECK(!bw_pal_stat(full.data,".bash_history",true,&st));
    history_rc(full.data,"HISTSIZE=0\n");
    cli(sh,args,2,"echo hello\nhistory\nexit\n","hello\n",0);
    history_file_expect(full.data,"");
    history_rc(full.data,"HISTSIZE=10; HISTFILESIZE=10\n");
    cli(sh,args,2,"# remember me\necho hello\nexit\n","hello\n",0);
    history_file_expect(full.data,"# remember me\necho hello\nexit\n");
    cli(sh,args,2,"unset HISTFILE\nexit\n","",0);
    history_file_expect(full.data,"# remember me\necho hello\nexit\n");
    cli(sh,args,2,"HISTFILE=\nexit\n","",0);
    history_file_expect(full.data,"# remember me\necho hello\nexit\n");
    cli(sh,args,2,"HISTSIZE=0; history\nexit\n","",0);
    history_file_expect(full.data,"# remember me\necho hello\nexit\n");
    history_rc(full.data,"HISTFILESIZE=0\n");
    cli(sh,args,2,"echo hello\nexit\n","hello\n",0);
    history_file_expect(full.data,"");
    CHECK(bw_pal_unlink(full.data,".bashrc",false,NULL));
    CHECK(bw_pal_unlink(full.data,".bash_history",false,NULL));
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh),home.data,NULL));
    bw_sb_destroy(&home);bw_sb_destroy(&full);bw_shell_destroy(sh);
}
static void bom_cli(const char *exe)
{
    BwShell *sh = bw_shell_create();
    CHECK(sh);
    BwStrBuf tmp = {0}, full = {0}, script = {0}, rc = {0};
    CHECK(bw_pal_mktemp(bw_shell_cwd(sh), "rawbash-bom-XXXXXX", true, &tmp, NULL));
    CHECK(bw_pal_resolve_path(bw_shell_cwd(sh), tmp.data, &full));

    const char *stdin_s[] = {exe, "-s"};
    const char *stdin_imp[] = {exe};
    cli(sh, stdin_s, 2, "false\n\\\n", "", 1);
    cli(sh, stdin_s, 2, "printf x\\\n", "x", 0);
    cli(sh, stdin_imp, 1, "false |\\\n| echo yes 2\\\n>&1\n", "yes\n", 0);
    cli(sh, stdin_s, 2, "false\n\\\necho $?\n", "1\n", 0);
    cli(sh, stdin_s, 2, "then\\\nx=ok\necho $thenx\n", "ok\n", 0);
    cli(sh, stdin_s, 2, "f(\\\n) { echo ok; }\nf\n", "ok\n", 0);
    cli(sh, stdin_s, 2, "f() i\\\nf true; then echo ok; fi\nf\n", "ok\n", 0);
    cli(sh, stdin_s, 2, "a[(1+\\\n2)]=ok; echo ${a[3]}\n", "ok\n", 0);
    cli(sh, stdin_s, 2, "read x <<E\nE\\\r\nb\nE\necho $x\n", "Eb\n", 0);
    cli(sh, stdin_s, 2, "a\\\nb=ok; ab+\\\n=x; echo $a\\\nb ${ab} ${z:\\\n-d}\n", "okx okx d\n", 0);
    cli(sh, stdin_s, 2, "a=\\\n([1]\\\n=x); a[1+\\\n2]=y; echo ${a[1]} ${a[3]}\n", "x y\n", 0);
    cli(sh, stdin_s, 2, "[[ abc =\\\n~ ^a ]] &\\\n& echo $\\\n((1+2)\\\n) $\\\n(printf ok)\n", "3 ok\n", 0);
    /* -s 与隐式 stdin：普通命令、CRLF、read 不预读、多行 if、heredoc、仅 BOM。 */
    cli(sh, stdin_s, 2, "\xef\xbb\xbf" "printf 'ok'\n", "ok", 0);
    cli(sh, stdin_imp, 1, "\xef\xbb\xbf" "printf 'imp'\n", "imp", 0);
    cli(sh, stdin_s, 2, "\xef\xbb\xbf\r\nprintf 'crlf'\r\n", "crlf", 0);
    cli(sh, stdin_s, 2, "\xef\xbb\xbf" "IFS= read -r x\nDATA\nprintf '%s' \"$x\"\n", "DATA", 0);
    cli(sh, stdin_s, 2, "\xef\xbb\xbf" "if true; then\nprintf 'multi'\nfi\n", "multi", 0);
    cli(sh, stdin_s, 2, "\xef\xbb\xbf" "IFS= read -r x <<'EOF'\n\xef\xbb\xbf" "body\nEOF\nprintf '%s' \"$x\"\n", "\xef\xbb\xbf" "body", 0);
    cli(sh, stdin_s, 2, "\xef\xbb\xbf", "", 0);
    cli(sh, stdin_s, 2, "\xef\xbb\xbf\n", "", 0);
    /* 部分 BOM、双 BOM、非首行 BOM、空格后 BOM 必须保留原语义，不可吞掉。 */
    int rc_ef = cli_code(sh, stdin_s, 2, "\xef" "printf bad\n", "");
    CHECK(rc_ef == 126 || rc_ef == 127);
    int rc_efbb = cli_code(sh, stdin_s, 2, "\xef\xbb" "printf bad\n", "");
    CHECK(rc_efbb == 126 || rc_efbb == 127);
    cli(sh, stdin_s, 2, "\xef\xbb\xbf\xef\xbb\xbf" "printf bad\n", "", 127);
    cli(sh, stdin_s, 2, "printf 'a'\n\xef\xbb\xbf" "printf 'b'\n", "a", 127);
    cli(sh, stdin_s, 2, " \xef\xbb\xbf" "printf 'sp'\n", "", 127);

    /* -c 入口剥离首部单个 BOM；eval、命令替换、read 数据均保持字节透明。 */
    const char *c_bom[] = {exe, "-c", "\xef\xbb\xbf" "printf 'from-c'"};
    cli(sh, c_bom, 3, NULL, "from-c", 0);
    const char *c_eval[] = {exe, "-c", "eval $'\\xef\\xbb\\xbfprintf ok'"};
    cli(sh, c_eval, 3, NULL, "", 127);
    const char *c_cmdsub[] = {exe, "-c", "printf '%s' \"$(\xef\xbb\xbf" "printf ok)\""};
    cli(sh, c_cmdsub, 3, NULL, "", 0);
    const char *c_cmdsub_rc[] = {exe, "-c", "x=$(\xef\xbb\xbf" "printf ok)"};
    cli(sh, c_cmdsub_rc, 3, NULL, "", 127);
    const char *c_read[] = {exe, "-c", "IFS= read -r x; printf '%s' \"$x\""};
    cli(sh, c_read, 3, "\xef\xbb\xbf" "raw\n", "\xef\xbb\xbf" "raw", 0);

    /* 脚本文件与 source / . 各自剥离文件首部单个 BOM。 */
    CHECK(bw_sb_appendf(&script, "%s/bom.sh", full.data));
    BwFd *fd = bw_fd_open_raw(full.data, "bom.sh", BW_OPEN_WRITE_TRUNC, NULL);
    CHECK(fd);
    const char *body = "\xef\xbb\xbf" "printf '%s' \"$1\"\r\n";
    CHECK(bw_fd_write(fd, body, strlen(body), NULL) == (ptrdiff_t)strlen(body));
    bw_fd_release(fd);
    const char *run_file[] = {exe, script.data, "file-ok"};
    cli(sh, run_file, 3, NULL, "file-ok", 0);
    BwStrBuf src_cmd = {0};
    CHECK(bw_sb_appendf(&src_cmd, "source '%s' src-ok", script.data));
    const char *run_src[] = {exe, "-c", src_cmd.data};
    cli(sh, run_src, 3, NULL, "src-ok", 0);
    bw_sb_destroy(&src_cmd);

    /* startup profile (.bash_profile) 在 --login 下剥离首部 BOM。 */
    CHECK(bw_sb_appendf(&rc, "%s/.bash_profile", full.data));
    fd = bw_fd_open_raw(full.data, ".bash_profile", BW_OPEN_WRITE_TRUNC, NULL);
    CHECK(fd);
    const char *profile = "\xef\xbb\xbf" "BOM_RC=loaded\n";
    CHECK(bw_fd_write(fd, profile, strlen(profile), NULL) == (ptrdiff_t)strlen(profile));
    bw_fd_release(fd);
    cli_env(sh, "HOME", full.data);
    const char *login_rc[] = {exe, "--login", "-c", "printf '%s' \"$BOM_RC\""};
    cli(sh, login_rc, 4, NULL, "loaded", 0);

    CHECK(bw_pal_unlink(full.data, "bom.sh", false, NULL));
    CHECK(bw_pal_unlink(full.data, ".bash_profile", false, NULL));
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh), tmp.data, NULL));
    bw_sb_destroy(&tmp);
    bw_sb_destroy(&full);
    bw_sb_destroy(&script);
    bw_sb_destroy(&rc);
    bw_shell_destroy(sh);
}
static void launch_cli(BwShell *sh, const char *exe, const char *probe)
{
    const char *missing[] = {exe, "--launch"};
    const char *mixed[] = {exe, "--launch", "-c", "true"};
    const char *reverse[] = {exe, "-e", "--launch", probe};
    const char *unknown[] = {exe, "--launch", "--", "rawbash-no-such-program-4732"};
    const char *bad_dir[] = {exe, "--launch", "--cwd", probe, probe};
    const char *bad_log[] = {exe, "--launch", "--log=.", probe};
    cli(sh, missing, 2, NULL, "", 2);
    cli(sh, mixed, 4, NULL, "", 2);
    cli(sh, reverse, 4, NULL, "", 2);
    cli(sh, unknown, 4, NULL, "", 127);
    cli(sh, bad_dir, 5, NULL, "", 1);
    cli(sh, bad_log, 4, NULL, "", 1);
#ifdef _WIN32
    /* Explicit --log paths are ordinary file operands, never virtualized to NUL. */
    const char *devnull_log[] = {exe, "--launch", "--log=/dev/null", probe};
    cli(sh, devnull_log, 4, NULL, "", 1);
#endif
    /* Broken stdout pipe must abort commit and fail rather than leaking an unreported process. */
    {
        BwFd *br, *bw;
        CHECK(bw_fd_pipe(&br, &bw, NULL));
        bw_fd_release(br);
        const char *broken_args[] = {exe, "--launch", "--tools=off", "--", probe, "--sleep-ms", "15000"};
        BwEnvKV *benv = NULL;
        size_t bcount = 0;
        CHECK(bw_var_iter_exports(sh, NULL, 0, &benv, &bcount));
        BwSpawnOpts bopts = {exe, broken_args, 7, bw_shell_cwd(sh), benv, bcount, NULL, bw, NULL, NULL, false};
        BwProc *bproc = bw_pal_spawn(&bopts, NULL);
        free(benv);
        bw_fd_release(bw);
        int bcode = 0;
        CHECK(bproc && bw_pal_wait(bproc, NULL, &bcode, NULL) && bcode == 1);
        bw_pal_proc_destroy(bproc);
    }

    /* Keep the enclosing task job open until the probe finishes writing. */
    BwStrBuf log = {0};
    const char *cwd = bw_shell_cwd(sh);
    CHECK(bw_pal_mktemp(cwd, "launch-XXXXXX", false, &log, NULL));
    const char *args[] = {exe, "--launch", "--tools=off", "--log", log.data,
                          "--", probe, "--write-bytes", "3", "65"};
    BwFd *reader, *writer;
    CHECK(bw_fd_pipe(&reader, &writer, NULL));
    BwEnvKV *env = NULL;
    size_t count = 0;
    CHECK(bw_var_iter_exports(sh, NULL, 0, &env, &count));
    BwSpawnOpts opts = {exe, args, 10, cwd, env, count, NULL, writer, NULL, NULL, false};
    BwProc *proc = bw_pal_spawn(&opts, NULL);
    free(env);
    bw_fd_release(writer);
    int code;
    CHECK(proc && bw_pal_wait(proc, NULL, &code, NULL) && code == 0);
    char buf[32] = {0}, *end;
    CHECK(bw_fd_read(reader, buf, sizeof(buf)-1, NULL) > 0);
    bw_fd_release(reader);
    CHECK(strtoul(buf, &end, 10) > 0 && !strcmp(end, "\n"));
    int written = 0;
    for (int i = 0; i < 300 && !written; ++i) {
        BwFd *file = bw_fd_open(cwd, log.data, BW_OPEN_READ, NULL);
        written = file && bw_fd_read(file, buf, sizeof(buf), NULL) == 3 && !memcmp(buf, "AAA", 3);
        bw_fd_release(file);
        if (!written) bw_pal_sleep_ms(10, NULL);
    }
    bw_pal_proc_destroy(proc);
    CHECK(bw_pal_unlink(cwd, log.data, false, NULL));
    bw_sb_destroy(&log);
    CHECK(written);
}

int main(int argc,char **argv)
{
    CHECK(argc==3);
    tools_cli(argv[1]);
    history_cli(argv[1]);
    bom_cli(argv[1]);
    BwShell *sh=bw_shell_create();CHECK(sh);
    bw_shell_set_builtin_lookup(sh,bw_builtins_lookup);
    launch_cli(sh, argv[1], argv[2]);
    size_t count=0;
    bw_builtins_iter(count_builtin,&count);
    CHECK(count==44);
    capture(sh,"help -s cd","cd: cd [-L|-P] [dir]\n",0);
    capture_fd(sh,"help","Change the working directory.",0,1,true);
    capture_fd(sh,"help echo printf","    Format and print arguments.",0,1,true);
    capture_fd(sh,"help nonexistent_help_topic","no help topics match",1,2,true);
    capture(sh,"shopt -q cdspell","",1);
    capture(sh,"shopt -q igncr","",1);
    capture(sh,"printf '%s' \"$(printf 'a\\r\\nb\\r')\"","a\r\nb\r",0);
    capture(sh,"shopt -s igncr; printf '%s' \"$(printf 'a\\r\\nb\\rc\\r')\"","a\nb\rc",0);
    capture(sh,"printf 'a\\r\\n' | { IFS= read -r x; printf '%s' \"$x\"; }","a",0);
    capture(sh,"printf 'a\\r:' | { IFS= read -r -d : x; printf '%s' \"$x\"; }","a\r",0);
    capture(sh,"printf '\\rx' | { read -r -n 1 c; printf '%s' \"$c\"; }","\r",0);
    capture(sh,"shopt -u igncr","",0);
    capture(sh,"v=abcdef; b=3; printf '%s' \"${v:1<(b)}\"","bcdef",0);
    capture(sh,"false & (wait %1); wait %1","",1);
    capture(sh,"false & jobs -p; wait %1","",1);
    capture(sh,"false & wait %1","",1);
    capture(sh,"true & wait %%","",0);
    capture(sh,"false & true & wait","",0);
    capture(sh,"(wait) & (wait) & wait","",0);
    capture(sh,"(false & wait %+) & wait %1","",1);
    capture(sh,"wait %1","",127);
    capture(sh,"kill -l 15; kill -l sigint; kill -l 137","TERM\n2\nKILL\n",0);
    CHECK(bw_var_set(sh,"BW_JOB_PROBE",argv[2]));
    capture(sh,"\"$BW_JOB_PROBE\" --sleep-ms 10000 & kill -0 $!; echo $?; kill -0 %+; echo $?; kill -s sigterm $!; wait %1","0\n0\n",143);
    capture(sh,"\"$BW_JOB_PROBE\" --sleep-ms 10000 & jobs; kill -n 9 %%; wait %%","[1] Running background job\n",137);
    capture(sh,"jobs","",0);
    capture(sh,"\"$BW_JOB_PROBE\" --sleep-ms 10000 & p=$!; test \"$(jobs -p)\" = \"$p\"; echo $?; kill -TERM %1; wait","0\n",0);
    capture_fd(sh,"\"$BW_JOB_PROBE\" --sleep-ms 10000 & jobs -l; kill %1; wait","Running background job",0,1,true);
    capture(sh,"\"$BW_JOB_PROBE\" --exit-code 7 & wait $!","",7);
    capture(sh,"false & \"$BW_JOB_PROBE\" --sleep-ms 100; jobs; wait %1","[1] Done false\n",1);

    CHECK(bw_pal_mkdir(bw_shell_cwd(sh),"uxcd_correct",NULL));
    CHECK(bw_pal_mkdir(bw_shell_cwd(sh),"uxcd_pair_a",NULL));
    CHECK(bw_pal_mkdir(bw_shell_cwd(sh),"uxcd_pair_b",NULL));
    capture_fd(sh,"cd uxcd_corect","bash: cd: uxcd_corect: No such file or directory\n",1,2,false);
    /* 非交互脚本即使开启 cdspell 也不得静默改切目录。 */
    capture_fd(sh,"shopt -s cdspell; cd uxcd_corect","bash: cd: uxcd_corect: No such file or directory\n",1,2,false);
    bw_shell_opts(sh)->interactive=true;
    capture(sh,"cd uxcd_corect; cd ..","uxcd_correct\n",0);
    capture(sh,"cd uxcd_corrcet; cd ..","uxcd_correct\n",0);
    capture(sh,"cd uxcd_correctt; cd ..","uxcd_correct\n",0);
    capture(sh,"cd uxcd_correcx; cd ..","uxcd_correct\n",0);
    CHECK(bw_pal_mkdir(bw_shell_cwd(sh),"uxcd_correct/中文目录",NULL));
    capture(sh,"cd uxcd_correct/中文目路; cd ../..","uxcd_correct/中文目录\n",0);
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh),"uxcd_correct/中文目录",NULL));
    capture_fd(sh,"cd uxcd_pair_c","bash: cd: uxcd_pair_c: No such file or directory\n",1,2,false);
    capture(sh,"shopt -u cdspell","",0);
    bw_shell_opts(sh)->interactive=false;
    capture(sh,"(base=$PWD; dirs -c; pushd uxcd_correct >/dev/null; test \"$PWD\" = \"${DIRSTACK[0]}\" && "
        "test \"$base\" = \"${DIRSTACK[1]}\" && pushd >/dev/null && test \"$PWD\" = \"$base\" && "
        "popd -n >/dev/null && test \"${#DIRSTACK[@]}\" = 1 && HOME=$PWD && dirs -p)","~\n",0);
    capture(sh,"(target=$(cd uxcd_pair_a && pwd); dirs -c; pushd uxcd_correct >/dev/null; "
        "DIRSTACK[1]=\"$target\"; dirs +1 >/dev/null; "
        "popd >/dev/null && test \"$PWD\" = \"$target\")","",0);
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh),"uxcd_correct",NULL));
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh),"uxcd_pair_a",NULL));
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh),"uxcd_pair_b",NULL));
    capture_fd(sh,"prntf","bash: prntf: command not found\n",127,2,false);
    bw_shell_opts(sh)->interactive=true;
    capture_fd(sh,"prntf","Did you mean: printf",127,2,true);
    capture_fd(sh,"alias uxalias_long=echo; uxalias_lng","Did you mean: uxalias_long?\n",127,2,true);
    capture_fd(sh,"uxfunction_long() { :; }; uxfunction_lng","Did you mean: uxfunction_long?\n",127,2,true);
    BwStrBuf oldpath={0}, pathfixture={0}, candidate={0};
    const char *path=bw_var_get(sh,"PATH");
    bool had_path=path!=NULL;
    if (had_path) CHECK(bw_sb_append_cstr(&oldpath,path));
    CHECK(bw_pal_mkdir(bw_shell_cwd(sh),"uxspell_path",NULL));
    CHECK(bw_pal_resolve_path(bw_shell_cwd(sh),"uxspell_path",&pathfixture));
#ifdef _WIN32
    CHECK(bw_sb_appendf(&candidate,"%s/uxspell_command.exe",pathfixture.data));
#else
    CHECK(bw_sb_appendf(&candidate,"%s/uxspell_command",pathfixture.data));
#endif
    CHECK(bw_pal_hardlink_or_copy(argv[2],candidate.data,NULL,NULL));
    CHECK(bw_var_set(sh,"PATH",pathfixture.data));
    capture_fd(sh,"uxspell_comand","Did you mean: uxspell_command",127,2,true);
    if (had_path) CHECK(bw_var_set(sh,"PATH",oldpath.data?oldpath.data:""));
    else CHECK(bw_var_unset(sh,"PATH"));
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),candidate.data,false,NULL));
    CHECK(bw_pal_rmdir(bw_shell_cwd(sh),pathfixture.data,NULL));
    bw_sb_destroy(&oldpath); bw_sb_destroy(&pathfixture); bw_sb_destroy(&candidate);
    capture_fd(sh,"./prntf","bash: ./prntf: No such file or directory\n",127,2,false);
    capture_fd(sh,"prntf | true","bash: prntf: command not found\n",0,2,false);
    bw_shell_opts(sh)->interactive=false;
    capture_fd(sh,"echo )","syntax error: near unexpected token",2,2,true);
    capture_fd(sh,"readonly UX_READONLY=1; UX_READONLY=2","UX_READONLY: readonly variable\n",1,2,false);
    capture_fd(sh,": > uxcd_missing_parent/file","uxcd_missing_parent/file: No such file or directory\n",1,2,false);
    const char *c1[]={argv[1],"-c","i=0; printf '%s\\n' \"$((i+=1))${i}\""};
    cli(sh,c1,3,NULL,"11\n",0);
    const char *c2[]={argv[1],"-c","echo \"$0|$1|$#\"","myname","foo"};
    cli(sh,c2,5,NULL,"myname|foo|1\n",0);
    const char *unicode[]={argv[1],"-c","printf '%s' \"$1\"","name","中文 好"};
    cli(sh,unicode,5,NULL,"中文 好",0);
    const char *c3[]={argv[1],"-euo","pipefail","-c","false | true; echo BAD"};
    cli(sh,c3,5,NULL,"",1);
    const char *c4[]={argv[1]};cli(sh,c4,1,"echo stdin\n","stdin\n",0);
    cli(sh,c4,1,"IFS= read -r x\nraw\r\necho \"$x\"\n","raw\r\n",0);
    capture(sh,"printf -v x '%04d:%-5.2s' 7 abc; echo \"$x\"; printf '%s\\n' a b","0007:ab   \na\nb\n",0);
    capture(sh,"printf 'a\\r\\n' | { IFS= read -r x; printf '%s' \"$x\"; }","a\r",0);
    capture(sh,"declare -a arr; arr=(a b); declare -A map; map[k]=v; unset 'arr[0]'; echo \"${arr[1]}:${map[k]}\"","b:v\n",0);
    capture(sh,"a=(old); a=(new \"${a[0]}\"); printf '<%s>\\n' \"${a[@]}\"","<new>\n<old>\n",0);
    capture(sh,"b=(x y); b=(\"${b[@]}\" z); printf '<%s>\\n' \"${b[@]}\"","<x>\n<y>\n<z>\n",0);
    capture(sh,"a=([0]=ab [0]+=cd); a+=([0]+=ef); echo \"${a[0]}\"","abcdef\n",0);
    capture(sh,"c=([5]=five [1]=one next); echo \"${c[2]}:${c[5]}:${#c[@]}\"","next:five:3\n",0);
    capture(sh,"c+=([1]=new next); echo \"${c[2]}:${c[5]}\"","next:five\n",0);
    capture(sh,"ix=(3); a=([ix[0]]=x after); echo \"${a[3]}:${a[4]}\"","x:after\n",0);
    capture(sh,"a=([5]=five [-1]+=z next); echo \"${a[5]}:${a[6]}\"","fivez:next\n",0);
    capture(sh,"a=(\"[0]=x\"); echo \"${a[0]}\"","[0]=x\n",0);
    capture(sh,"declare -A m; k='a]=b'; m=([\"$k\"]=val); echo \"${m[$k]}\"","val\n",0);
    capture(sh,"m=(k1 v1 k2 \"v 2\" odd); echo \"${m[k1]}:${m[k2]}:${m[odd]}:${#m[@]}\"","v1:v 2::3\n",0);
    capture_fd(sh,"m=(\"\" ignored y z)","bad array subscript",0,2,true);
    capture(sh,"echo \"${m[y]}:${#m[@]}\"","z:1\n",0);
    capture(sh,"m=(a b [c]=d w); k='[c]=d'; echo \"${m[a]}:${m[$k]}\"","b:w\n",0);
    capture(sh,"m=( [\"x]y\"]=7 [a[b]]=8 [x\\]z]=9 ); echo $((m[\"x]y\"]+m[a[b]]+m[x\\]z]))","24\n",0);
    capture(sh,"k='x]y'; m[\"$k\"]=7; echo $((m[\"$k\"])); ((m[\"$k\"]))","7\n",0);
    capture(sh,"k=abc; m[abc]=7; expr='m[$k]'; echo $((expr))","7\n",0);
    capture(sh,"set -u; ((0 && m[$unset_k])); ((0 && (m[$unset_k]=1))); set +u","",0);
    capture_fd(sh,"a=(old); set -u; a=(new \"$unset_k\")","unbound variable",127,2,true);
    capture(sh,"set +u; echo \"${a[0]}:${#a[@]}\"","old:1\n",0);
    capture(sh,": > a_bw_arr; : > b_bw_arr; a=([ab]_bw_arr); printf '%s\\n' \"${a[@]}\"","a_bw_arr\nb_bw_arr\n",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"a_bw_arr",false,NULL));
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"b_bw_arr",false,NULL));
    capture(sh,"shopt -s nullglob; a=([ab]_bw_arr); echo \"${#a[@]}\"; shopt -u nullglob","0\n",0);
    capture(sh,"test 2 -gt 1 && [ x = x ] && echo okay; false || true; :","okay\n",0);
    capture(sh,"x=outer; f() { local x=inner; echo \"$x\"; return 7; }; f; echo \"$x\"; command -v echo; type -t f","inner\nouter\necho\nfunction\n",0);
    capture(sh,"eval 'echo eval'; set -- a b; shift; echo \"$1\"; shopt -s nullglob; shopt -q nullglob; builtin echo builtin","eval\nb\nbuiltin\n",0);
    capture(sh,"export BW_CLI_TEST=yes; readonly BW_CLI_READONLY=x; echo \"$BW_CLI_TEST\"; unset BW_CLI_TEST; alias xx='echo x'; unalias -a","yes\n",0);
    capture(sh,"read -r x <<EOF\nhello\nEOF\necho \"$x\"","hello\n",0);
    capture(sh,"[[ -e <(printf x) ]]","",0);
#ifdef _WIN32
    capture(sh,"proc_meta() { [[ -e \"$1\" && -r \"$1\" && ! -w \"$1\" && ! -f \"$1\" ]] && read -r x < \"$1\" && echo \"$x\"; }; proc_meta <(echo meta)","meta\n",0);
    capture(sh,"proc_out_meta() { [[ -e \"$1\" && ! -r \"$1\" && -w \"$1\" && ! -f \"$1\" ]]; }; proc_out_meta >(read -r _ || true)","",0);
#else
    capture(sh,"proc_meta() { [[ -e \"$1\" && -r \"$1\" && -w \"$1\" && ! -f \"$1\" ]] && read -r x < \"$1\" && echo \"$x\"; }; proc_meta <(echo meta)","meta\n",0);
#endif
    capture(sh,"read -r x < <(echo hello); echo \"$x\"","hello\n",0);
    capture(sh,"out=; while read -r line; do out+=\"$line,\"; done < <(printf 'a\\nb\\n'); echo \"$out\"","a,b,\n",0);
    capture(sh,"\"$BW_JOB_PROBE\" --echo-stdin < <(printf 'hello procsub\\n')","hello procsub\n",0);
    capture(sh,"proc_inputs() { read -r a < \"$1\"; read -r b < \"$2\"; echo \"$a,$b\"; }; proc_inputs <(echo one) <(echo two)","one,two\n",0);
#ifndef _WIN32
    capture(sh,"cat <(echo hello) <(echo world)","hello\nworld\n",0);
    capture(sh,"proc_inner() { cat <(echo inner); }; cat <(proc_inner)","inner\n",0);
    capture(sh,"printf 'hi\\n' | tee >(cat > procsub_out.tmp) >/dev/null; cat procsub_out.tmp","hi\n",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"procsub_out.tmp",false,NULL));
#endif
    capture(sh,"printf 'payload\\n' > >(\"$BW_JOB_PROBE\" --echo-stdin > procsub_out.tmp); read -r x < procsub_out.tmp; echo \"$x\"","payload\n",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"procsub_out.tmp",false,NULL));
    capture(sh,"\"$BW_JOB_PROBE\" --write-bytes 200000 65 > >(\"$BW_JOB_PROBE\" --echo-stdin > procsub_out.tmp)","",0);
    BwFd *proc_file=bw_fd_open(bw_shell_cwd(sh),"procsub_out.tmp",BW_OPEN_READ,NULL);
    CHECK(proc_file);
    char proc_buf[4096]; ptrdiff_t proc_n; size_t proc_size=0;
    while((proc_n=bw_fd_read(proc_file,proc_buf,sizeof(proc_buf),NULL))>0) {
        for(ptrdiff_t j=0;j<proc_n;++j) CHECK(proc_buf[j]=='A');
        proc_size+=(size_t)proc_n;
    }
    CHECK(proc_n==0 && proc_size==200000); bw_fd_release(proc_file);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"procsub_out.tmp",false,NULL));
    capture(sh,"echo <(echo never_read) >/dev/null; echo >(\"$BW_JOB_PROBE\" --echo-stdin) >/dev/null","",0);
    capture(sh,"echo <(printf x; printf done > procsub_out.tmp) >/dev/null; read -r x < procsub_out.tmp; printf '%s' \"$x\"","done",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"procsub_out.tmp",false,NULL));
    capture(sh,"echo \"<(not_run)\" '<(not_run)'","<(not_run) <(not_run)\n",0);
    capture(sh,"echo >(\"$BW_JOB_PROBE\" --echo-stdin > procsub_out.tmp) >/dev/null; test -f procsub_out.tmp","",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"procsub_out.tmp",false,NULL));
    capture_fd(sh,"exec 3> >(\"$BW_JOB_PROBE\" --echo-stdin)","exec: process substitution cannot persist file descriptors\n",1,2,false);
    capture_fd(sh,"{ exec 3>&1; } > >(\"$BW_JOB_PROBE\" --echo-stdin)","exec: process substitution cannot persist file descriptors\n",1,2,false);
    capture_fd(sh,": < <(echo ignored) > uxcd_missing_parent/file","uxcd_missing_parent/file: No such file or directory\n",1,2,false);
    const char *c5[]={argv[1],"-c","trap 'echo finish' EXIT; echo start; exit 7"};
    cli(sh,c5,3,NULL,"start\nfinish\n",7);
    BwFd *file=bw_fd_open(bw_shell_cwd(sh),"builtins_cli_fixture.sh",BW_OPEN_WRITE_TRUNC,NULL);CHECK(file);
    const char *script="echo \"$1\"\n";
    CHECK(bw_fd_write(file,script,strlen(script),NULL)==(ptrdiff_t)strlen(script));bw_fd_release(file);
    capture(sh,"set -- orig; source ./builtins_cli_fixture.sh temp; echo \"$1\"","temp\norig\n",0);
    const char *c6[]={argv[1],"builtins_cli_fixture.sh","script"};cli(sh,c6,3,NULL,"script\n",0);
    remove("builtins_cli_fixture.sh");
    BwStrBuf probe={0};
    CHECK(bw_sb_appendf(&probe,"printf 'abc' | '%s' --echo-stdin",argv[2]));
    const char *mixed[]={argv[1],"-c",probe.data};cli(sh,mixed,3,NULL,"abc",0);
    bw_sb_destroy(&probe);
    capture(sh,"cd .; pwd -L >/dev/null; cd - >/dev/null; pwd -P >/dev/null","",0);
    capture(sh,"echo -ne 'a\\tb'; printf '%b|%x|%o|%u|%c|%%\\n' '\\n' 15 8 9 z","a\tb\n|f|10|9|z|%\n",0);
    capture(sh,"printf 'a:b:c\\n' | { IFS=: read -ra parts; printf '%s:%s:%s' \"${parts[0]}\" \"${parts[1]}\" \"${parts[2]}\"; }","a:b:c",0);
    capture(sh,"for i in 1 2 3; do if test \"$i\" -eq 2; then continue; fi; echo \"$i\"; break; done","1\n",0);
    capture(sh,"declare -i count=1+2; f() { local count=5; declare -g count=9; echo \"$count\"; }; f; echo \"$count\"; unset -f f","5\n9\n",0);
    /* read 使用进入命令时的 IFS，即使目标本身是 IFS。 */
    capture(sh,"IFS=:; read IFS rest <<<'left:right'; printf '%s|%s' \"$IFS\" \"$rest\"; unset IFS; IFS=$' \t\n'","left|right",0);
    capture(sh,"IFS=:; read -a IFS <<<'one:two'; printf '<%s>' \"${IFS[@]}\"; unset IFS; IFS=$' \t\n'","<one><two>",0);
    capture(sh,"declare -a arr=(one 'two words'); arr+=(three); declare -p arr","declare -a arr=([0]=\"one\" [1]=\"two words\" [2]=\"three\")\n",0);
    capture(sh,"outer=(global); f() { local outer=(local value); declare -g outer=(new global); printf '%s' \"${outer[1]}\"; }; f; printf ':%s' \"${outer[0]}\"","value:new",0);
    capture(sh,"{ echo stdout; echo stderr >&2; } 2>pipe_err.tmp |& { mapfile -t ux_lines && printf '<%s>' \"${ux_lines[@]}\"; }; "
        "test ! -s pipe_err.tmp","<stdout><stderr>",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"pipe_err.tmp",false,NULL));
    capture(sh,"mapfile -t ux_lines <<<$'one\\ntwo' && readarray -t -d : -s 1 -n 2 -O 1 -u 3 ux_lines 3<<<'skip:a:b:c' && "
        "printf '<%s>' \"${ux_lines[@]}\"","<one><a><b>",0);
    capture(sh,"set -- -ab -oarg -z -x; OPTIND=1; while getopts ':abo:x:' opt; do "
        "printf '%s:%s:%s\\n' \"$opt\" \"$OPTIND\" \"${OPTARG-unset}\"; done; "
        "OPTIND=1; getopts ab opt; echo \"$opt:$OPTIND\"",
        "a:1:unset\nb:2:unset\no:3:arg\n?:4:z\n::5:x\na:1\n",0);
    capture(sh,"set -- -ab; OPTIND=1; getopts ab opt; echo \"$opt:$OPTIND\"; "
        "uxgetopts() { local OPTIND=1; getopts xy inner -xy; echo \"$inner:$OPTIND\"; }; "
        "uxgetopts; getopts ab opt; echo \"$opt:$OPTIND\"",
        "a:1\nx:1\nb:2\n",0);
    capture(sh,"ux_lines=([0]=old [3]=keep [5]=tail); mapfile -t -O 1 ux_lines <<<$'one\\ntwo'; "
        "printf '<%s>' \"${ux_lines[@]}\"","<old><one><two><keep><tail>",0);
    capture(sh,"declare -ai ux_integers; mapfile -t ux_integers <<<$'1+2\\n4+5'; "
        "printf '<%s>' \"${ux_integers[@]}\"","<3><9>",0);
    char big[100001];
    memset(big,'a',sizeof(big)-1);big[sizeof(big)-1]='\n';
    BwFd *bigfd=bw_fd_open_raw(bw_shell_cwd(sh),"read-big.tmp",BW_OPEN_WRITE_TRUNC,NULL);
    CHECK(bigfd && bw_fd_write(bigfd,big,sizeof(big),NULL)==(ptrdiff_t)sizeof(big));
    bw_fd_release(bigfd);
    capture(sh,"read -r -t 0.001 x <read-big.tmp && echo \"${#x}\"","100000\n",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"read-big.tmp",false,NULL));
    /* 顺序写入大量记录；旧实现的逐项从头搜索会呈平方级增长。 */
    for(size_t j=0;j<40000;j+=2) {big[j]='x';big[j+1]='\n';}
    bigfd=bw_fd_open_raw(bw_shell_cwd(sh),"mapfile-big.tmp",BW_OPEN_WRITE_TRUNC,NULL);
    CHECK(bigfd && bw_fd_write(bigfd,big,40000,NULL)==40000);
    bw_fd_release(bigfd);
    capture(sh,"mapfile -t ux_lines <mapfile-big.tmp && echo \"${#ux_lines[@]}\" \"${ux_lines[19999]}\"",
        "20000 x\n",0);
    CHECK(bw_pal_unlink(bw_shell_cwd(sh),"mapfile-big.tmp",false,NULL));
    capture(sh,"(printf partial; \"$BW_JOB_PROBE\" --sleep-ms 200) | "
        "{ read -r -t 0.05 x; printf '%s:%s' \"$?\" \"$x\"; }","142:partial",0);
    capture(sh,"x=unchanged; read -t 0 x <<<ready; test \"$x\" = unchanged && read -t 1 x <<<ready && echo \"$x\"","ready\n",0);
    capture(sh,"printf '%q' 'safe_@%+=:,./-'","safe_@%+=:,./-",0);
    capture(sh,"for original in '' 'a b' 'a=b' 'a$!#' $'quote\\'\\\\\\n\\t\\001'; do "
        "eval \"v=$(printf '%q' \"$original\")\"; test \"$v\" = \"$original\" || exit 1; done; echo ok","ok\n",0);
    capture(sh,"printf '%.2147483647s' x","x",0);
    capture(sh,"set >&-","",1);
    capture(sh,"alias out='echo test'; alias >&-","",1);
    capture(sh,"trap 'echo ignored' EXIT; trap >&-","",1);
    BwHistory *history=bw_history_create(10);CHECK(history);
    CHECK(bw_history_add(history,"echo history",12));
    bw_shell_set_history(sh,history);
    capture(sh,"history >&-","",1);
    bw_shell_set_history(sh,NULL);bw_history_destroy(history);
    capture(sh,"trap 'echo ignored' EXIT; trap - EXIT; history -c; history","",0);
    const char *c_trap[]={argv[1],"-c","trap 'echo finished' EXIT; echo \"$(echo child)\"; (echo subshell); echo pipeline | { read -r x; echo \"$x\"; }"};
    cli(sh,c_trap,3,NULL,"child\nsubshell\npipeline\nfinished\n",0);
    const char *c_assign[]={argv[1],"-c","set -u; unset absent; v=$absent; echo unreachable"};
    cli(sh,c_assign,3,NULL,"",127);
    const char *c_redir[]={argv[1],"-c","set -u; unset absent; : >\"$absent\"; echo unreachable"};
    cli(sh,c_redir,3,NULL,"",127);
    const char *c_arith[]={argv[1],"-c","set -- 3; n=2; echo \"$(( $1 + ${n} + $(echo 4) + $((1+1)) ))\""};
    cli(sh,c_arith,3,NULL,"11\n",0);
    const char *persist[]={argv[1],"-c","exec 3>builtins_cli_fd.tmp; echo saved >&3; exec 3>&-; read -r x <builtins_cli_fd.tmp; echo \"$x\""};
    cli(sh,persist,3,NULL,"saved\n",0);remove("builtins_cli_fd.tmp");
#ifdef _WIN32
    const char *exit_args[]={argv[2],"--exit-code","259"};
    BwSpawnOpts spawn={argv[2],exit_args,3,bw_shell_cwd(sh),NULL,0,NULL,NULL,NULL,NULL,false};
    BwProc *proc=bw_pal_spawn(&spawn,NULL);CHECK(proc);
    int exit_code=0,signal_err=0;
    CHECK(bw_pal_wait(proc,NULL,&exit_code,NULL)&&exit_code==259);
    CHECK(!bw_pal_proc_signal(proc,BW_SIG_NONE,&signal_err)&&signal_err==ESRCH);
    CHECK(!bw_pal_kill(bw_pal_proc_pid(proc),BW_SIG_NONE,&signal_err)&&signal_err==ESRCH);
    bw_pal_proc_destroy(proc);
#endif
    bw_shell_destroy(sh);
#ifdef _WIN32
    /* 仅修改本测试进程宿主环境，验证大小写不敏感的导入与回退。 */
    SetEnvironmentVariableW(L"HOME",NULL);
    SetEnvironmentVariableW(L"TMPDIR",NULL);
    CHECK(SetEnvironmentVariableW(L"Home",L"explicit-home"));
    CHECK(SetEnvironmentVariableW(L"TmpDir",L"explicit-tmp"));
    sh=bw_shell_create();CHECK(sh);
    CHECK(bw_var_get(sh,"HOME") && !strcmp(bw_var_get(sh,"HOME"),"explicit-home"));
    CHECK(bw_var_get(sh,"TMPDIR") && !strcmp(bw_var_get(sh,"TMPDIR"),"explicit-tmp"));
    bw_shell_destroy(sh);
    CHECK(SetEnvironmentVariableW(L"Home",NULL));
    CHECK(SetEnvironmentVariableW(L"TmpDir",NULL));
    SetEnvironmentVariableW(L"USERPROFILE",NULL);
    SetEnvironmentVariableW(L"TEMP",NULL);
    CHECK(SetEnvironmentVariableW(L"UserProfile",L"fallback-home"));
    CHECK(SetEnvironmentVariableW(L"Temp",L"fallback-tmp"));
    sh=bw_shell_create();CHECK(sh);
    CHECK(bw_var_get(sh,"HOME") && !strcmp(bw_var_get(sh,"HOME"),"fallback-home"));
    CHECK(bw_var_get(sh,"TMPDIR") && !strcmp(bw_var_get(sh,"TMPDIR"),"fallback-tmp"));
    bw_shell_destroy(sh);
#endif
    return 0;

}
