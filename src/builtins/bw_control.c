#include "builtins/bw_builtin_internal.h"
#include "base/bw_utf8.h"
#include "runtime/bw_internal.h"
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
    size_t skip=ok?bw_utf8_bom_size(str(&src),src.len):0;
    BwExecResult r=ok?bw_shell_source(sh,str(&src)+skip,src.len-skip,file,argv+i,(size_t)(argc-i)):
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

typedef struct { BwShell *sh; bool long_form, pid_only, failed; } JobOutput;
static bool print_job(const BwJobInfo *info, void *ud)
{
    JobOutput *o = ud;
    ptrdiff_t n;
    if (o->pid_only && !info->pid) return true;
    if (o->pid_only) n = bw_ctx_printf_fd(o->sh, 1, "%lu\n", (unsigned long)info->pid);
    else if (o->long_form) n = bw_ctx_printf_fd(o->sh, 1, "[%u] %lu %s %s\n", info->id,
        (unsigned long)info->pid, info->done ? "Done" : "Running", info->desc);
    else n = bw_ctx_printf_fd(o->sh, 1, "[%u] %s %s\n", info->id,
        info->done ? "Done" : "Running", info->desc);
    o->failed = n < 0;
    return !o->failed;
}
BI(jobs)
{
    JobOutput o = {sh, false, false, false};
    for (int i = 1; i < argc; ++i) {
        if (eq(argv[i], "-l")) o.long_form = true;
        else if (eq(argv[i], "-p")) o.pid_only = true;
        else if (!eq(argv[i], "--")) return err(sh, argv[0], "无效选项", 2);
    }
    bw_shell_iter_jobs(sh, print_job, &o);
    return result(o.failed);
}
BI(wait)
{
    int i = argc > 1 && eq(argv[1], "--") ? 2 : 1;
    return result(bw_shell_wait(sh, argv + i, (size_t)(argc - i)));
}
static const struct { const char *name; BwSignal sig; } signals[] = {
    {"0", BW_SIG_NONE}, {"HUP", BW_SIG_HUP}, {"INT", BW_SIG_INT},
    {"KILL", BW_SIG_KILL}, {"TERM", BW_SIG_TERM}
};
static bool sig_equal(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b) {
        char c = *a;
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c != *b) return false;
    }
    return !*a && !*b;
}
static bool parse_signal(const char *s, BwSignal *out)
{
    intmax_t n;
    if ((s[0]=='S'||s[0]=='s') && (s[1]=='I'||s[1]=='i') && (s[2]=='G'||s[2]=='g')) s += 3;
    bool numeric = integer(s, &n, 10);
    for (size_t i = 0; i < sizeof(signals)/sizeof(*signals); ++i)
        if ((numeric && n == signals[i].sig) || sig_equal(s, signals[i].name)) {
            *out = signals[i].sig; return true;
        }
    return false;
}
BI(kill)
{
    BwSignal sig = BW_SIG_TERM;
    int i = 1;
    if (i < argc && eq(argv[i], "-l")) {
        if (++i == argc) return result(bw_ctx_printf_fd(sh, 1, "HUP INT KILL TERM\n") < 0);
        if (i + 1 != argc) return err(sh, argv[0], "参数过多", 2);
        intmax_t n;
        if (integer(argv[i], &n, 10) && n >= 128 && n <= 255) {
            char buf[16]; snprintf(buf, sizeof(buf), "%d", (int)n - 128);
            if (!parse_signal(buf, &sig)) return err(sh, argv[0], "无效信号", 1);
        } else if (!parse_signal(argv[i], &sig)) return err(sh, argv[0], "无效信号", 1);
        if (!integer(argv[i], &n, 10)) return result(bw_ctx_printf_fd(sh, 1, "%d\n", (int)sig) < 0);
        for (size_t j = 0; j < sizeof(signals)/sizeof(*signals); ++j)
            if (signals[j].sig == sig) return result(bw_ctx_printf_fd(sh, 1, "%s\n", signals[j].name) < 0);
    }
    if (i < argc && argv[i][0] == '-' && !eq(argv[i], "--")) {
        const char *s = argv[i++] + 1;
        bool num = eq(s, "n");
        if (num || eq(s, "s")) {
            if (i == argc) return err(sh, argv[0], "缺少信号参数", 2);
            s = argv[i++];
        }
        intmax_t n;
        if ((num && !integer(s, &n, 10)) || !parse_signal(s, &sig)) return err(sh, argv[0], "无效信号", 1);
    }
    if (i < argc && eq(argv[i], "--")) ++i;
    if (i == argc) return err(sh, argv[0], "缺少进程或作业参数", 2);
    bool ok = true;
    for (; i < argc; ++i) {
        int e = 0;
        if (!bw_shell_kill_job(sh, argv[i], sig, &e)) {
            bw_ctx_printf_fd(sh, 2, "kill: %s: %s\n", argv[i], strerror(e));
            ok = false;
        }
    }
    return result(!ok);
}

BI(getopts)
{
    if (argc < 3) return err(sh, argv[0], "invalid arguments", 2);
    if (!ident(argv[2])) return err(sh, argv[0], "invalid identifier", 1);
    const char *spec = argv[1];
    bool silent = *spec == ':';
    if (silent) ++spec;
    size_t count = argc > 3 ? (size_t)(argc - 3) : bw_shell_argc(sh);
    const char *index = bw_var_get(sh, "OPTIND");
    intmax_t parsed = 1;
    if (!index || !integer(index, &parsed, 10) || parsed < 1 ||
        (uintmax_t)parsed > SIZE_MAX) parsed = 1;
    size_t i = (size_t)parsed - 1;
    BwVar *optind = bw_find_var(sh, "OPTIND");
    size_t offset = optind && optind->opt_char ? optind->opt_char : 1;
    const char *arg = i < count ? (argc > 3 ? argv[i + 3] : bw_shell_arg(sh, i)) : NULL;
    char name[2] = {'?', 0}, option[2] = {0};
    const char *value = NULL;
    const char *opterr = bw_var_get(sh, "OPTERR");
    bool diagnostic = !opterr || strtol(opterr, NULL, 10) != 0;
    int status = 0;
    if (!arg || arg[0] != '-' || !arg[1] || eq(arg, "--")) {
        if (arg && eq(arg, "--")) ++i;
        status = 1;
        offset = 0;
    } else {
        if (offset >= strlen(arg)) offset = 1;
        option[0] = arg[offset++];
        name[0] = option[0];
        const char *match = strchr(spec, option[0]);
        bool requires_arg = match && match[1] == ':';
        if (!match || option[0] == ':') {
            name[0] = '?';
            if (silent) value = option;
            else if (diagnostic)
                bw_ctx_printf_fd(sh, 2, "%s: illegal option -- %c\n", bw_shell_arg0(sh), option[0]);
        } else if (requires_arg) {
            if (arg[offset]) value = arg + offset;
            else if (i + 1 < count) {
                ++i;
                value = argc > 3 ? argv[i + 3] : bw_shell_arg(sh, i);
            } else {
                name[0] = silent ? ':' : '?';
                if (silent) value = option;
                else if (diagnostic)
                    bw_ctx_printf_fd(sh, 2, "%s: option requires an argument -- %c\n", bw_shell_arg0(sh), option[0]);
            }
            ++i;
            offset = 0;
        }
        if (offset && !arg[offset]) {
            ++i;
            offset = 0;
        }
    }
    char next[32];
    snprintf(next, sizeof(next), "%zu", i + 1);
    bool ok = bw_var_set(sh, "OPTIND", next) &&
        (value ? bw_var_set(sh, "OPTARG", value) : bw_var_unset(sh, "OPTARG")) &&
        bw_var_set(sh, argv[2], name);
    optind = bw_find_var(sh, "OPTIND");
    if (ok && optind) optind->opt_char = offset;
    return result(ok ? status : 1);
}
