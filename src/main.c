#include "builtins/bw_builtins.h"
#include "base/bw_utf8.h"
#include "frontend/bw_parser.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <wchar.h>
#endif
static const char *text(const BwStrBuf *s) {return s->data?s->data:"";}
static bool read_all(BwFd *fd,BwStrBuf *src)
{
    char buf[8192];if(!fd) return false;
    for(;;) {
        ptrdiff_t n=bw_fd_read(fd,buf,sizeof(buf),NULL);
        if(n<=0) return n==0;
        if(!bw_sb_append(src,buf,(size_t)n)) return false;
    }
}
static const char *alias_lookup(const char *name,size_t len,void *ud) {return bw_shell_get_alias(ud,name,len);}
/* stdin 按完整语法单元执行，不能预读并吞掉 read 命令需要的数据。 */
static int stream_script(BwShell *sh,BwFd *fd)
{
    BwStrBuf src={0};int status=0;
    for(;;) {
        char ch;
        ptrdiff_t n=bw_fd_read(fd,&ch,1,NULL);
        if(n<0) {status=1;break;}
        if(n>0&&!bw_sb_push_char(&src,ch)) {status=1;break;}
        if(n>0&&ch!='\n') continue;
        if(!src.len) break;
        BwArena arena;bw_arena_init(&arena,4096);
        BwParseOpts opts={alias_lookup,sh,true,0};
        BwParseStatus p=bw_parse_script(&arena,text(&src),src.len,&opts).status;
        bw_arena_destroy(&arena);
        if(n>0&&p==BW_PARSE_INCOMPLETE) continue;
        BwExecResult r=bw_shell_eval(sh,text(&src),src.len,"stdin");
        status=r.status;bw_sb_clear(&src);
        if(r.flow!=BW_FLOW_NORMAL||p==BW_PARSE_ERROR||!n) break;
    }
    bw_sb_destroy(&src);return status;
}
static int interactive(BwShell *sh, BwConsole *console)
{
    BwCancelToken *cancel=bw_shell_get_cancel_token(sh);
    BwHistory *history=bw_history_create(0);
    bw_shell_set_history(sh,history);
    BwStrBuf src={0},line={0},prompt={0};
    int status=0;
    for(;;) {
        bw_reap_background(sh);
        const char *ps=bw_var_get(sh,src.len?"PS2":"PS1");
        if(!ps) ps=src.len?"> ":"\\w\\$ ";
        const char *user=bw_var_get(sh,"USER");if(!user) user=bw_var_get(sh,"USERNAME");
        const char *host=bw_var_get(sh,"HOSTNAME");if(!host) host=bw_var_get(sh,"COMPUTERNAME");
        BwPromptCtx pc={bw_shell_pwd(sh),user,host,status};
        if(!bw_prompt_render(ps,&pc,&prompt)) {status=1;break;}
        if(console) bw_console_enter_edit(console);
        BwFd *in=bw_ctx_get_fd(sh,0),*out=bw_ctx_get_fd(sh,2);
        if(!console||!bw_fd_is_tty(in)) bw_ctx_write_fd(sh,2,text(&prompt),prompt.len);
        BwLineStatus ls=bw_lineedit_read(console,in,out,text(&prompt),NULL,cancel,&line);
        if(ls==BW_LINE_INTERRUPTED) {
            bw_cancel_reset(cancel);bw_sb_clear(&src);status=130;bw_shell_set_last_status(sh,status);
            bw_ctx_write_fd(sh,2,"\n",1);continue;
        }
        if(ls!=BW_LINE_OK) {
            if(ls==BW_LINE_ERROR) status=1;
            else if(src.len) {
                bw_ctx_printf_fd(sh,2,"bash: 意外的输入结束\n");status=2;
            }
            break;
        }
        if(!bw_sb_append(&src,text(&line),line.len)||!bw_sb_push_char(&src,'\n')) {status=1;break;}
        BwArena arena;bw_arena_init(&arena,4096);
        BwParseOpts opts={alias_lookup,sh,true,0};
        BwParseResult parsed=bw_parse_script(&arena,text(&src),src.len,&opts);
        BwParseStatus parse_status=parsed.status;
        bw_arena_destroy(&arena);
        if(parse_status==BW_PARSE_INCOMPLETE) continue;
        if(history&&src.len) bw_history_add(history,text(&src),src.len-1);
        if(console) bw_console_enter_foreground(console);
        BwExecResult r=bw_shell_eval(sh,text(&src),src.len,"bash");
        status=r.status;bw_sb_clear(&src);
        if(r.flow==BW_FLOW_EXIT_SHELL) break;
        if(r.flow==BW_FLOW_CANCELLED) bw_cancel_reset(cancel);
    }
    if(console) bw_console_enter_foreground(console);
    bw_shell_set_last_status(sh,status);
    bw_shell_run_exit_trap(sh);
    status=bw_shell_last_status(sh);
    bw_shell_set_history(sh,NULL);bw_history_destroy(history);
    bw_sb_destroy(&src);bw_sb_destroy(&line);bw_sb_destroy(&prompt);return status;
}
/* 登录 shell 优先读取用户的第一份登录配置；交互非登录 shell 读取 .bashrc。 */
static BwExecResult startup(BwShell *sh,bool login,bool norc,bool noprofile)
{
    BwExecResult r={BW_FLOW_NORMAL,0,0};
    if(login?noprofile:(!bw_shell_opts(sh)->interactive||norc)) return r;
    const char *home=bw_var_get(sh,"HOME");
    if(!home||!*home) return r;
    const char *const profiles[]={".bash_profile",".bash_login",".profile",".bashrc"};
    for(size_t i=login?0:3;i<(login?3u:4u);++i) {
        BwStrBuf path={0},src={0};
        if(!bw_sb_append_cstr(&path,home)||!bw_sb_push_char(&path,'/')||!bw_sb_append_cstr(&path,profiles[i])) {
            bw_sb_destroy(&path);return (BwExecResult){BW_FLOW_NORMAL,1,0};
        }
        BwFd *fd=bw_fd_open(bw_shell_cwd(sh),text(&path),BW_OPEN_READ,NULL);
        bool opened=fd!=NULL;
        if(opened) {
            if(read_all(fd,&src)) r=bw_shell_eval(sh,text(&src),src.len,text(&path));
            else r.status=1;
            bw_fd_release(fd);
        }
        bw_sb_destroy(&src);bw_sb_destroy(&path);
        if(opened) break;
    }
    return r;
}
static int bw_main_utf8(int argc,char **argv)
{
    BwShell *sh=bw_shell_create();if(!sh) return 1;
    BwConsole *console=bw_console_init(bw_shell_get_cancel_token(sh));
    bw_shell_set_builtin_lookup(sh,bw_builtins_lookup);
    const char *cmd=NULL,*file=NULL;bool stdin_mode=false,login=false,norc=false,noprofile=false;int i=1,status=0;
    for(;i<argc;++i) {
        const char *p=argv[i];
        if(!strcmp(p,"--")) {++i;break;}
        if(!strcmp(p,"--version")) {bw_ctx_printf_fd(sh,1,"GNU bash, version 5.2 (bash-win 0.1.0)\n");goto done;}
        if(!strcmp(p,"--help")) {
            bw_ctx_printf_fd(sh,1,"用法: bash [选项] [脚本 [参数...]]\n       bash [选项] -c 命令 [arg0 [参数...]]\n选项: -e -u -x -f -C -i -s -l -o 选项 +o 选项 --login --norc --noprofile --version --help --\n");
            goto done;
        }
        if(!strcmp(p,"--login")) {login=true;continue;}
        if(!strcmp(p,"--norc")) {norc=true;continue;}
        if(!strcmp(p,"--noprofile")) {noprofile=true;continue;}
        if((*p!='-'&&*p!='+')||!p[1]) break;
        bool enable=*p++=='-';
        for(;*p;++p) {
            if(*p=='c'&&enable) {
                /* -c 的命令串位于全部选项之后；剩余短选项继续处理。 */
                cmd="";continue;
            }
            if(*p=='s'&&enable) {stdin_mode=true;continue;}
            if(*p=='l'&&enable) {login=true;continue;}
            if(*p=='o') {
                const char *name=p[1]?p+1:(i+1<argc?argv[++i]:NULL);
                if(!name||!bw_builtin_set_option(sh,name,enable)) goto invalid;
                break;
            }
            if(!bw_builtin_set_short(sh,*p,enable)) goto invalid;
        }
    }
    if(cmd) {
        if(i==argc) goto invalid;
        cmd=argv[i++];
    } else if(!stdin_mode&&i<argc) file=argv[i++];
    const char *arg0=file?file:cmd&&i<argc?argv[i++]:argv[0];
    bw_shell_set_args(sh,arg0,(const char *const *)(argv+i),(size_t)(argc-i));
    bool interactive_loop=!cmd&&!file&&(bw_shell_opts(sh)->interactive||bw_fd_is_tty(bw_ctx_get_fd(sh,0)));
    if(interactive_loop) bw_shell_opts(sh)->interactive=true;
    BwExecResult init=startup(sh,login,norc,noprofile);
    if(init.flow==BW_FLOW_EXIT_SHELL) {status=init.status;goto exit_trap;}
    if(interactive_loop) {status=interactive(sh,console);goto done;}
    if(cmd) {
        BwExecResult r=bw_shell_eval(sh,cmd,strlen(cmd),"-c");status=r.status;
    } else {
        BwStrBuf src={0};BwFd *fd=file?bw_fd_open(bw_shell_cwd(sh),file,BW_OPEN_READ,NULL):bw_fd_retain(bw_ctx_get_fd(sh,0));
        if(!fd) {bw_ctx_printf_fd(sh,2,"bash: %s: 无法打开\n",file?file:"stdin");status=127;}
        else if(!file) status=stream_script(sh,fd);
        else if(!read_all(fd,&src)) {bw_ctx_printf_fd(sh,2,"bash: 无法读取脚本\n");status=1;}
        else {BwExecResult r=bw_shell_eval(sh,text(&src),src.len,file?file:"stdin");status=r.status;}
        bw_fd_release(fd);bw_sb_destroy(&src);
    }
exit_trap:
    bw_shell_set_last_status(sh,status);bw_shell_run_exit_trap(sh);
    status=bw_shell_last_status(sh);goto done;
invalid:
    bw_ctx_printf_fd(sh,2,"bash: 无效命令行选项或缺少参数\n");status=2;
done:
    bw_console_destroy(console);
    bw_shell_destroy(sh);return status;
}
#ifdef _WIN32
int wmain(int argc,wchar_t **wargv)
{
    char **argv=calloc((size_t)argc+1,sizeof(*argv));if(!argv) return 1;
    int status=1;
    for(int i=0;i<argc;++i) {
        BwStrBuf arg={0};
        if(!bw_utf16_to_utf8((const uint16_t *)wargv[i],wcslen(wargv[i]),&arg)||!bw_sb_reserve(&arg,0)) {
            bw_sb_destroy(&arg);goto done;
        }
        argv[i]=bw_sb_detach(&arg,NULL);
    }
    status=bw_main_utf8(argc,argv);
done:
    for(int i=0;i<argc;++i) free(argv[i]);
    free(argv);return status;
}
#else
int main(int argc,char **argv) {return bw_main_utf8(argc,argv);}
#endif
