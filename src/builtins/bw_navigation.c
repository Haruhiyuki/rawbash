#include "builtins/bw_builtin_internal.h"
#include "base/bw_utf8.h"

/* 按 Unicode 标量比较，避免把一个汉字误算为三次字节编辑。 */
static size_t directory_chars(const char *s, uint32_t *out, size_t cap)
{
    size_t n=0, bytes=strlen(s);
    while (bytes && n<cap) {
        size_t used=bw_utf8_decode(s,bytes,&out[n++]);
        s+=used; bytes-=used;
    }
    return bytes?cap+1:n;
}
static bool near_directory(const char *a, const char *b)
{
    uint32_t aa[256], bb[256];
    size_t na=directory_chars(a,aa,256), nb=directory_chars(b,bb,256);
    if (na>256 || nb>256 || na>nb+1 || nb>na+1) return false;
    size_t i=0;
    while (i<na && i<nb && aa[i]==bb[i]) ++i;
    if (i==na && i==nb) return false;
    /* 大小写差异按一次候选匹配处理。 */
    if (na==nb) {
        size_t j=i;
        while (j<na && (aa[j]==bb[j] ||
               (aa[j]<128 && bb[j]<128 && tolower((int)aa[j])==tolower((int)bb[j])))) ++j;
        if (j==na) return true;
    }
    /* 单字符插入、删除、替换或相邻字符交换。 */
    if (na>nb) return !memcmp(aa+i+1,bb+i,(nb-i)*sizeof(*aa));
    if (nb>na) return !memcmp(aa+i,bb+i+1,(na-i)*sizeof(*aa));
    return !memcmp(aa+i+1,bb+i+1,(na-i-1)*sizeof(*aa)) ||
        (i+1<na && aa[i]==bb[i+1] && aa[i+1]==bb[i] &&
         !memcmp(aa+i+2,bb+i+2,(na-i-2)*sizeof(*aa)));
}
typedef struct {
    const char *leaf;
    BwStrBuf match;
    bool ambiguous;
} CdSpell;
static bool cd_candidate(const char *name, bool is_dir, void *ud)
{
    CdSpell *c=ud;
    if (!is_dir || !near_directory(c->leaf,name)) return true;
    if (c->match.len || !bw_sb_append_cstr(&c->match,name)) {
        c->ambiguous=true;
        return false;
    }
    return true;
}
static bool cd_correct(BwShell *sh, const char *path, bool logical, BwStrBuf *corrected)
{
    BwStrBuf parent={0}, leaf={0};
    size_t end=strlen(path), start;
    while (end && (path[end-1]=='/'
#ifdef _WIN32
                   || path[end-1]=='\\'
#endif
                   )) --end;
    start=end;
    while (start && path[start-1]!='/'
#ifdef _WIN32
           && path[start-1]!='\\' && path[start-1]!=':'
#endif
           ) --start;
    if (start==end || !bw_sb_append(&leaf,path+start,end-start)) goto done;
    CdSpell c={leaf.data,{0},false};
    const char *cwd=logical?bw_shell_pwd(sh):bw_shell_cwd(sh);
    bool ok=bw_sb_append(&parent,path,start) &&
        bw_pal_readdir(cwd,start?parent.data:".",cd_candidate,&c) &&
        !c.ambiguous && c.match.len &&
        bw_sb_append(corrected,path,start) &&
        bw_sb_append_cstr(corrected,c.match.data) &&
        bw_sb_append_cstr(corrected,path+end) &&
        bw_shell_chdir(sh,corrected->data,logical);
    bw_sb_destroy(&c.match);
    bw_sb_destroy(&parent); bw_sb_destroy(&leaf);
    return ok;
done:
    bw_sb_destroy(&parent); bw_sb_destroy(&leaf); return false;
}
BI(cd)
{
    bool logical=true, print=false; int i=1;
    for(;i<argc;++i) {
        if(eq(argv[i],"--")) {++i;break;}
        if(eq(argv[i],"-L")) logical=true;
        else if(eq(argv[i],"-P")) logical=false;
        else if(argv[i][0]=='-' && argv[i][1]) return err(sh,argv[0],"invalid option",2);
        else break;
    }
    if(argc-i>1) return err(sh,argv[0],"too many arguments",1);
    const char *path=i<argc?argv[i]:bw_var_get(sh,"HOME");
    if(i==argc && (!path||!*path)) path=bw_var_get(sh,"USERPROFILE");
    if(path&&eq(path,"-")&&i<argc) {path=bw_var_get(sh,"OLDPWD");print=true;}
    if(!path||!*path) return err(sh,argv[0],print?"OLDPWD not set":"HOME not set",1);
    if(!bw_shell_chdir(sh,path,logical)) {
        BwStat st;
        bool exists=bw_pal_stat(logical?bw_shell_pwd(sh):bw_shell_cwd(sh),path,true,&st);
        BwStrBuf corrected={0};
        if (!exists && !print && bw_shell_opts(sh)->interactive && bw_shell_opts(sh)->cdspell &&
            cd_correct(sh,path,logical,&corrected)) {
            int status=bw_ctx_printf_fd(sh,1,"%s\n",corrected.data)<0;
            bw_sb_destroy(&corrected);
            return result(status);
        }
        bw_sb_destroy(&corrected);
        bw_ctx_printf_fd(sh,2,"bash: cd: %s: %s\n",path,exists?"Not a directory":"No such file or directory");
        return result(1);
    }
    return result(print && bw_ctx_printf_fd(sh,1,"%s\n",bw_shell_pwd(sh))<0);
}
BI(pwd)
{
    bool logical=true;
    for(int i=1;i<argc;++i) {
        if(eq(argv[i],"-L")) logical=true;
        else if(eq(argv[i],"-P")) logical=false;
        else if(eq(argv[i],"--")) break;
        else if(argv[i][0]=='-') return err(sh,argv[0],"invalid option",2);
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
            case 'P':case 'p':path=true;break;default:return err(sh,argv[0],"invalid option",2);
        }
    }
    for(;i<argc;++i) if(describe(sh,argv[i],terse,all,path,false,false)) {
        if(!terse&&!path) bw_ctx_printf_fd(sh,2,"type: %s: not found\n",argv[i]);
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
            case 'p':standard=true;break;default:return err(sh,argv[0],"invalid option",2);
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
    return fn?fn(sh,argc-i,argv+i):err(sh,argv[i],"not a shell builtin",1);
}
