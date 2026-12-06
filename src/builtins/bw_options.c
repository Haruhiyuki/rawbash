#include "builtins/bw_builtin_internal.h"
#include <stddef.h>
typedef struct { const char *name; char short_name; size_t offset; } Option;
#define OPT(n,c,f) {n,c,offsetof(BwShellOpts,f)}
static const Option shell_options[]={
    OPT("errexit",'e',errexit),OPT("nounset",'u',nounset),OPT("xtrace",'x',xtrace),
    OPT("pipefail",0,pipefail),OPT("noglob",'f',noglob),OPT("noclobber",'C',noclobber),
    OPT("braceexpand",'B',braceexpand),OPT("interactive",'i',interactive)
};
static const Option shopts[]={
    OPT("nullglob",0,nullglob),OPT("dotglob",0,dotglob),OPT("globstar",0,globstar),
    OPT("nocaseglob",0,nocaseglob),OPT("nocasematch",0,nocasematch),
    OPT("igncr",0,igncr),OPT("cdspell",0,cdspell),OPT("lastpipe",0,lastpipe),OPT("braceexpand",0,braceexpand)
};
#undef OPT
static bool *value(BwShell *sh,const Option *opt) {return (bool *)((char *)bw_shell_opts(sh)+opt->offset);}
bool bw_builtin_set_option(BwShell *sh,const char *name,bool enable)
{
    for(size_t i=0;i<sizeof(shell_options)/sizeof(*shell_options);++i)
        if(eq(name,shell_options[i].name)) {*value(sh,&shell_options[i])=enable;return true;}
    return false;
}
bool bw_builtin_set_short(BwShell *sh,char name,bool enable)
{
    for(size_t i=0;i<sizeof(shell_options)/sizeof(*shell_options);++i)
        if(name==shell_options[i].short_name&&name) {*value(sh,&shell_options[i])=enable;return true;}
    return false;
}
typedef struct {BwShell *sh;bool failed;} ListOutput;
static bool list_var(const char *name,const BwVar *v,void *ud)
{
    ListOutput *o=ud;BwShell *sh=o->sh;const char *s=bw_var_value(v);
    if(!s) return true;
    BwStrBuf q={0};bool ok=quote(&q,s)&&bw_ctx_printf_fd(sh,1,"%s=%s\n",name,str(&q))>=0;
    bw_sb_destroy(&q);o->failed=!ok;return ok;
}
BI(set)
{
    if(argc==1) {ListOutput o={sh,false};bw_var_iter(sh,list_var,&o);return result(o.failed);}
    bool positional=false;int i=1;
    for(;i<argc;++i) {
        const char *p=argv[i];
        if(eq(p,"--")||eq(p,"-")) {positional=eq(p,"--");++i;break;}
        if((*p!='-'&&*p!='+')||!p[1]) {positional=true;break;}
        bool enable=*p++=='-';
        for(;*p;++p) {
            if(*p=='o') {
                const char *name=p[1]?p+1:(i+1<argc?argv[++i]:NULL);
                if(name) {if(!bw_builtin_set_option(sh,name,enable)) return err(sh,argv[0],"invalid option name",2);}
                else {
                    for(size_t j=0;j<sizeof(shell_options)/sizeof(*shell_options);++j) {
                        const Option *opt=&shell_options[j];
                        ptrdiff_t written=enable?bw_ctx_printf_fd(sh,1,"%-16s\t%s\n",opt->name,*value(sh,opt)?"on":"off"):
                            bw_ctx_printf_fd(sh,1,"set %co %s\n",*value(sh,opt)?'-':'+',opt->name);
                        if(written<0) return result(1);
                    }
                }
                break;
            }
            if(!bw_builtin_set_short(sh,*p,enable)) return err(sh,argv[0],"invalid option",2);
        }
    }
    if(positional||i<argc) bw_shell_set_args(sh,bw_shell_arg0(sh),argv+i,(size_t)(argc-i));
    return result(0);
}
BI(shopt)
{
    int mode=0,i=1,status=0;bool quiet=false,print=false,use_shell=false;
    for(;i<argc&&argv[i][0]=='-'&&argv[i][1];++i) {
        if(eq(argv[i],"--")) {++i;break;}
        for(const char *p=argv[i]+1;*p;++p) switch(*p) {
            case 's':if(mode<0) return result(2);mode=1;break;
            case 'u':if(mode>0) return result(2);mode=-1;break;
            case 'q':quiet=true;break;case 'p':print=true;break;case 'o':use_shell=true;break;
            default:return err(sh,argv[0],"invalid option",2);
        }
    }
    const Option *table=use_shell?shell_options:shopts;
    size_t count=use_shell?sizeof(shell_options)/sizeof(*shell_options):sizeof(shopts)/sizeof(*shopts);
    if(i==argc) {
        for(size_t j=0;j<count;++j) {
            bool enabled=*value(sh,&table[j]);if(mode&&enabled!=(mode>0)) continue;
            if(!quiet) {
                if(print) bw_ctx_printf_fd(sh,1,"shopt -%c%s %s\n",enabled?'s':'u',use_shell?"o":"",table[j].name);
                else bw_ctx_printf_fd(sh,1,"%-16s\t%s\n",table[j].name,enabled?"on":"off");
            }
        }
        return result(0);
    }
    for(;i<argc;++i) {
        size_t j=0;while(j<count&&!eq(argv[i],table[j].name)) ++j;
        if(j==count) {bw_ctx_printf_fd(sh,2,"shopt: %s: invalid option\n",argv[i]);status=1;continue;}
        bool *v=value(sh,&table[j]);
        if(mode) *v=mode>0;
        else {
            if(!*v) status=1;
            if(!quiet) {
                if(print) bw_ctx_printf_fd(sh,1,"shopt -%c%s %s\n",*v?'s':'u',use_shell?"o":"",table[j].name);
                else bw_ctx_printf_fd(sh,1,"%-16s\t%s\n",table[j].name,*v?"on":"off");
            }
        }
    }
    return result(status);
}
static bool print_alias(const char *name,const char *val,void *ud)
{
    ListOutput *o=ud;BwShell *sh=o->sh;BwStrBuf q={0};bool ok=quote(&q,val)&&bw_ctx_printf_fd(sh,1,"alias %s=%s\n",name,str(&q))>=0;
    bw_sb_destroy(&q);o->failed=!ok;return ok;
}
BI(alias)
{
    int i=1,status=0;if(i<argc&&(eq(argv[i],"-p")||eq(argv[i],"--"))) ++i;
    if(i==argc) {ListOutput o={sh,false};bw_shell_iter_aliases(sh,print_alias,&o);return result(o.failed);}
    for(;i<argc;++i) {
        const char *p=strchr(argv[i],'=');
        if(p) {
            BwStrBuf name={0};
            bool ok=p!=argv[i]&&bw_sb_append(&name,argv[i],(size_t)(p-argv[i]))&&
                !strpbrk(str(&name)," /\t\n\r$=`<>|&;()")&&bw_shell_set_alias(sh,str(&name),p+1);
            bw_sb_destroy(&name);if(!ok) status=1;
        } else {
            const char *val=bw_shell_get_alias(sh,argv[i],strlen(argv[i]));
            ListOutput o={sh,false};
            if(!val||!print_alias(argv[i],val,&o)) status=1;
        }
    }
    return result(status);
}
static bool clear_alias(const char *name,const char *val,void *ud)
{
    (void)val;BwStrList *list=ud;return bw_strlist_push(list,name,strlen(name));
}
BI(unalias)
{
    int i=1,status=0;
    if(i<argc&&eq(argv[i],"-a")) {
        BwStrList names={0};bw_shell_iter_aliases(sh,clear_alias,&names);
        for(size_t j=0;j<names.count;++j) bw_shell_unset_alias(sh,names.items[j]);
        bw_strlist_destroy(&names);return result(0);
    }
    if(i<argc&&eq(argv[i],"--")) ++i;
    if(i==argc) return result(2);
    for(;i<argc;++i) if(!bw_shell_unset_alias(sh,argv[i])) status=1;
    return result(status);
}
static const char *signal_name(const char *s)
{
    if(eq(s,"0")) return "EXIT";
    if(eq(s,"2")) return "INT";
    if(strlen(s)>=3 && (s[0]=='S'||s[0]=='s')&&(s[1]=='I'||s[1]=='i')&&(s[2]=='G'||s[2]=='g')) s+=3;
    const char *const names[]={"EXIT","INT","ERR","DEBUG"};
    for(size_t i=0;i<sizeof(names)/sizeof(*names);++i) {
        const char *a=s,*b=names[i];
        while(*a&&*b&&toupper((unsigned char)*a)==*b) {++a;++b;}
        if(!*a&&!*b) return names[i];
    }
    return NULL;
}
static bool print_trap(const char *name,const char *val,void *ud)
{
    ListOutput *o=ud;BwShell *sh=o->sh;BwStrBuf q={0};bool ok=quote(&q,val)&&bw_ctx_printf_fd(sh,1,"trap -- %s %s%s\n",str(&q),eq(name,"INT")?"SIG":"",name)>=0;
    bw_sb_destroy(&q);o->failed=!ok;return ok;
}
BI(trap)
{
    if(argc==1) {ListOutput o={sh,false};bw_shell_iter_traps(sh,print_trap,&o);return result(o.failed);}
    if(eq(argv[1],"-l")) return result(bw_ctx_printf_fd(sh,1," 0) EXIT\t2) SIGINT\tERR\tDEBUG\n")<0);
    if(eq(argv[1],"-p")) {
        ListOutput o={sh,false};
        if(argc==2) bw_shell_iter_traps(sh,print_trap,&o);
        for(int i=2;i<argc;++i) {
            const char *name=signal_name(argv[i]);if(!name) return result(1);
            const char *val=bw_shell_get_trap(sh,name);if(val&&!print_trap(name,val,&o)) return result(1);
        }
        return result(o.failed);
    }
    int i=1;if(eq(argv[i],"--")) ++i;
    if(i==argc) return result(2);
    const char *action=argv[i++];int status=0;
    if(i==argc) {
        const char *name=signal_name(action);return result(!name||!bw_shell_set_trap(sh,name,NULL));
    }
    if(eq(action,"-")) action=NULL;
    for(;i<argc;++i) {
        const char *name=signal_name(argv[i]);if(!name||!bw_shell_set_trap(sh,name,action)) status=1;
    }
    return result(status);
}
BI(history)
{
    BwHistory *h=bw_shell_get_history(sh);if(argc==2&&eq(argv[1],"-c")) {bw_history_clear(h);return result(0);}
    size_t len=bw_history_len(h),start=0;
    if(argc>2) return result(2);
    if(argc==2) {
        intmax_t n;if(!integer(argv[1],&n,10)||n<0) return result(2);
        if((uintmax_t)n<len) start=len-(size_t)n;
    }
    for(size_t i=start;i<len;++i) if(bw_ctx_printf_fd(sh,1,"%5zu  %s\n",i+1,bw_history_get(h,i,NULL))<0) return result(1);
    return result(0);
}
