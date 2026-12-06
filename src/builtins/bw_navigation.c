#include "builtins/bw_builtin_internal.h"
BI(cd)
{
    bool logical=true, print=false; int i=1;
    for(;i<argc;++i) {
        if(eq(argv[i],"--")) {++i;break;}
        if(eq(argv[i],"-L")) logical=true;
        else if(eq(argv[i],"-P")) logical=false;
        else if(argv[i][0]=='-' && argv[i][1]) return err(sh,argv[0],"无效选项",2);
        else break;
    }
    if(argc-i>1) return err(sh,argv[0],"参数过多",1);
    const char *path=i<argc?argv[i]:bw_var_get(sh,"HOME");
    if(i==argc && (!path||!*path)) path=bw_var_get(sh,"USERPROFILE");
    if(path&&eq(path,"-")&&i<argc) {path=bw_var_get(sh,"OLDPWD");print=true;}
    if(!path||!*path) return err(sh,argv[0],"目标目录未设置",1);
    if(!bw_shell_chdir(sh,path,logical)) return err(sh,argv[0],"无法切换目录",1);
    return result(print && bw_ctx_printf_fd(sh,1,"%s\n",bw_shell_pwd(sh))<0);
}
BI(pwd)
{
    bool logical=true;
    for(int i=1;i<argc;++i) {
        if(eq(argv[i],"-L")) logical=true;
        else if(eq(argv[i],"-P")) logical=false;
        else if(eq(argv[i],"--")) break;
        else if(argv[i][0]=='-') return err(sh,argv[0],"无效选项",2);
    }
    return result(bw_ctx_printf_fd(sh,1,"%s\n",logical?bw_shell_pwd(sh):bw_shell_cwd(sh))<0);
}
static bool keyword(const char *s)
{
    const char *const names[]={"if","then","else","elif","fi","for","while","until","do","done","case","esac","in","function","select","time","{","}","[[","]]","!"};
    for(size_t i=0;i<sizeof(names)/sizeof(*names);++i) if(eq(s,names[i])) return true;
    return false;
}
static int describe(BwShell *sh,const char *name,bool terse,bool all,bool path_only,bool command_v,bool standard)
{
    bool found=false;
    const char *alias=bw_shell_get_alias(sh,name,strlen(name));
    const char *kind=NULL; BwStrBuf path={0},interp={0},arg={0},q={0},default_path={0};
    if(standard&&!bw_pal_default_path(&default_path)) {bw_sb_destroy(&default_path);return 1;}
    for(int j=0;j<5;++j) {
        kind=NULL;
        if(j==0 && !path_only && alias) kind="alias";
        if(j==1 && !path_only && keyword(name)) kind="keyword";
        if(j==2 && !path_only && bw_shell_has_func(sh,name,strlen(name))) kind="function";
        if(j==3 && !path_only && bw_shell_lookup_builtin(sh,name)) kind="builtin";
        if(j==4 && bw_pal_find_exe(bw_shell_cwd(sh),name,standard?str(&default_path):bw_var_get(sh,"PATH"),
            bw_var_get(sh,"PATHEXT"),&path,&interp,&arg,NULL)!=BW_EXE_NONE) kind="file";
        if(!kind) continue;
        found=true;
        if(terse) bw_ctx_printf_fd(sh,1,"%s\n",kind);
        else if(j==4) {
            if(command_v||path_only) bw_ctx_printf_fd(sh,1,"%s\n",str(&path));
            else bw_ctx_printf_fd(sh,1,"%s is %s\n",name,str(&path));
        } else if(j==0) {
            quote(&q,alias);
            bw_ctx_printf_fd(sh,1,command_v?"alias %s=%s\n":"%s is aliased to %s\n",name,str(&q));
        } else if(command_v) bw_ctx_printf_fd(sh,1,"%s\n",name);
        else bw_ctx_printf_fd(sh,1,"%s is a %s%s\n",name,j==3?"shell ":"",kind);
        if(!all) break;
    }
    bw_sb_destroy(&path);bw_sb_destroy(&interp);bw_sb_destroy(&arg);bw_sb_destroy(&q);bw_sb_destroy(&default_path);
    return found?0:1;
}
BI(type)
{
    bool terse=false,all=false,path=false;int i=1,status=0;
    for(;i<argc&&argv[i][0]=='-'&&argv[i][1];++i) {
        if(eq(argv[i],"--")) {++i;break;}
        for(const char *p=argv[i]+1;*p;++p) switch(*p) {
            case 't':terse=true;break;case 'a':all=true;break;
            case 'P':case 'p':path=true;break;default:return err(sh,argv[0],"无效选项",2);
        }
    }
    for(;i<argc;++i) if(describe(sh,argv[i],terse,all,path,false,false)) {
        if(!terse&&!path) bw_ctx_printf_fd(sh,2,"type: %s: 未找到\n",argv[i]);
        status=1;
    }
    return result(status);
}
BI(command)
{
    bool query=false,verbose=false,standard=false;int i=1,status=0;
    for(;i<argc&&argv[i][0]=='-'&&argv[i][1];++i) {
        if(eq(argv[i],"--")) {++i;break;}
        for(const char *p=argv[i]+1;*p;++p) switch(*p) {
            case 'v':query=true;break;case 'V':query=verbose=true;break;
            case 'p':standard=true;break;default:return err(sh,argv[0],"无效选项",2);
        }
    }
    if(query) {
        for(;i<argc;++i) if(describe(sh,argv[i],false,false,false,!verbose,standard)) status=1;
        return result(status);
    }
    if(i==argc) return result(0);
    BwBuiltinFn fn=bw_shell_lookup_builtin(sh,argv[i]);
    if(fn) return fn(sh,argc-i,argv+i);
    BwStrBuf path={0};
    if(standard&&!bw_pal_default_path(&path)) {bw_sb_destroy(&path);return result(1);}
    BwEnvKV extra={"PATH",4,str(&path),path.len};
    BwExecResult r=bw_shell_exec_external(sh,argv+i,(size_t)(argc-i),standard?&extra:NULL,standard?1:0);
    bw_sb_destroy(&path);return r;
}
BI(builtin)
{
    int i=1;if(i<argc&&eq(argv[i],"--")) ++i;
    if(i==argc) return result(0);
    BwBuiltinFn fn=bw_shell_lookup_builtin(sh,argv[i]);
    return fn?fn(sh,argc-i,argv+i):err(sh,argv[i],"不是内建命令",1);
}
