#include "builtins/bw_builtin_internal.h"
static BwExecResult exit_return(BwShell *sh,int argc,const char *const *argv,BwFlowKind flow)
{
    if(flow==BW_FLOW_RETURN&&!bw_shell_can_return(sh)) return err(sh,argv[0],"can only return from a function or sourced script",1);
    if(argc>1&&eq(argv[1],"--")) {--argc;++argv;}
    intmax_t n=bw_shell_last_status(sh);
    if(argc>1&&!integer(argv[1],&n,10)) {
        bw_ctx_printf_fd(sh,2,"%s: numeric argument required\n",argv[0]);
        return (BwExecResult){flow,2,0};
    }
    if(argc>2) return err(sh,argv[0],"too many arguments",1);
    return (BwExecResult){flow,(int)((uintmax_t)n&255),0};
}
BI(exit) {return exit_return(sh,argc,argv,BW_FLOW_EXIT_SHELL);}
BI(return) {return exit_return(sh,argc,argv,BW_FLOW_RETURN);}
static BwExecResult jump(BwShell *sh,int argc,const char *const *argv,BwFlowKind flow)
{
    intmax_t n=1;if(argc>2 || (argc==2&&(!integer(argv[1],&n,10)||n<=0))) return err(sh,argv[0],"positive numeric argument required",1);
    size_t depth=bw_shell_loop_depth(sh);
    if(!depth) {bw_ctx_printf_fd(sh,2,"%s: only meaningful in a loop\n",argv[0]);return result(0);}
    if((uintmax_t)n>depth) n=(intmax_t)depth;
    return (BwExecResult){flow,0,(int)n};
}
BI(break) {return jump(sh,argc,argv,BW_FLOW_BREAK);}
BI(continue) {return jump(sh,argc,argv,BW_FLOW_CONTINUE);}
BI(shift)
{
    intmax_t n=1;
    if(argc>2||(argc==2&&!integer(argv[1],&n,10))) return err(sh,argv[0],"numeric argument required",1);
    if(n<0||(uintmax_t)n>SIZE_MAX) return result(1);
    return result(!bw_shell_shift(sh,(size_t)n));
}
BI(eval)
{
    BwStrBuf cmd={0};bool ok=true;
    for(int i=1;i<argc&&ok;++i) {
        if(i>1) ok=bw_sb_push_char(&cmd,' ');
        if(ok) ok=bw_sb_append_cstr(&cmd,argv[i]);
    }
    BwExecResult r=ok?bw_shell_eval(sh,str(&cmd),cmd.len,"eval"):result(1);
    bw_sb_destroy(&cmd);return r;
}
BI(source)
{
    int i=1;if(i<argc&&eq(argv[i],"--")) ++i;
    if(i==argc) return err(sh,argv[0],"filename argument required",2);
    const char *file=argv[i++];
    BwFd *fd=NULL;BwStrBuf path={0},src={0};
    if(!strchr(file,'/')&&!strchr(file,'\\')) {
        const char *p=bw_var_get(sh,"PATH");
#ifdef _WIN32
        const char sep=';';
#else
        const char sep=':';
#endif
        while(p&&*p&&!fd) {
            const char *end=strchr(p,sep);size_t n=end?(size_t)(end-p):strlen(p);
            bw_sb_clear(&path);
            if(bw_sb_append(&path,p,n)&&(!n||bw_sb_push_char(&path,'/'))&&bw_sb_append_cstr(&path,file))
                fd=bw_fd_open(bw_shell_cwd(sh),str(&path),BW_OPEN_READ,NULL);
            p=end?end+1:NULL;
        }
    }
    if(!fd) fd=bw_fd_open(bw_shell_cwd(sh),file,BW_OPEN_READ,NULL);
    bool ok=fd&&bw_bi_read_all(fd,&src);bw_fd_release(fd);
    BwExecResult r=ok?bw_shell_source(sh,str(&src),src.len,file,argv+i,(size_t)(argc-i)):
        err(sh,file,"cannot read script",1);
    bw_sb_destroy(&path);bw_sb_destroy(&src);return r;
}
BI(exec)
{
    int i=1;if(i<argc&&eq(argv[i],"--")) ++i;
    if(i==argc) {bw_shell_preserve_fds(sh);return result(0);}
    BwExecResult r=bw_shell_exec_external(sh,argv+i,(size_t)(argc-i),NULL,0);
    if(r.flow==BW_FLOW_NORMAL) r.flow=BW_FLOW_EXIT_SHELL;
    return r;
}
