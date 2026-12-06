#include "builtins/bw_builtin_internal.h"

typedef struct { BwShell *sh; unsigned mask; const char *prefix; int status; } VarPrint;
static bool double_quote(BwStrBuf *out,const char *s)
{
    if(!bw_sb_push_char(out,'"')) return false;
    for(;*s;++s) {
        if(strchr("\\\"$`",*s)&&!bw_sb_push_char(out,'\\')) return false;
        if(!bw_sb_push_char(out,*s)) return false;
    }
    return bw_sb_push_char(out,'"');
}
static bool print_var(const char *name,const BwVar *v,void *ud)
{
    VarPrint *p=ud;unsigned attr=bw_var_attrs(v);
    if(p->mask&&(attr&p->mask)!=p->mask) return true;
    BwStrBuf out={0};bool ok=true;
    if(p->prefix) {
        ok=bw_sb_append_cstr(&out,p->prefix);
        if(eq(p->prefix,"declare ")) {
            ok=ok&&bw_sb_push_char(&out,'-');
            if(attr&BW_VAR_INDEXED_ARRAY) ok=ok&&bw_sb_push_char(&out,'a');
            if(attr&BW_VAR_ASSOC_ARRAY) ok=ok&&bw_sb_push_char(&out,'A');
            if(attr&BW_VAR_INTEGER) ok=ok&&bw_sb_push_char(&out,'i');
            if(attr&BW_VAR_READONLY) ok=ok&&bw_sb_push_char(&out,'r');
            if(attr&BW_VAR_EXPORT) ok=ok&&bw_sb_push_char(&out,'x');
            if(!attr) ok=ok&&bw_sb_push_char(&out,'-');
            ok=ok&&bw_sb_push_char(&out,' ');
        }
    }
    ok=ok&&bw_sb_append_cstr(&out,name);
    if(attr&(BW_VAR_INDEXED_ARRAY|BW_VAR_ASSOC_ARRAY)) {
        BwStrList keys={0};ok=ok&&bw_var_array_keys(p->sh,name,&keys)&&bw_sb_append_cstr(&out,"=(");
        for(size_t i=0;i<keys.count&&ok;++i) {
            const char *value=bw_var_array_get(p->sh,name,keys.items[i]);
            if(i) ok=bw_sb_push_char(&out,' ');
            ok=ok&&bw_sb_push_char(&out,'[');
            if(attr&BW_VAR_ASSOC_ARRAY) ok=ok&&quote(&out,keys.items[i]);
            else ok=ok&&bw_sb_append_cstr(&out,keys.items[i]);
            ok=ok&&bw_sb_append_cstr(&out,"]=")&&double_quote(&out,value?value:"");
        }
        ok=ok&&bw_sb_push_char(&out,')');bw_strlist_destroy(&keys);
    } else if(bw_var_value(v)) ok=ok&&bw_sb_push_char(&out,'=')&&double_quote(&out,bw_var_value(v));
    ok=ok&&bw_sb_push_char(&out,'\n')&&write_buf(p->sh,1,&out);
    bw_sb_destroy(&out);if(!ok) p->status=1;return ok;
}
typedef struct { VarPrint print; const char *name; bool found; } NamedPrint;
static bool print_named(const char *name,const BwVar *v,void *ud)
{
    NamedPrint *p=ud;
    if(!eq(name,p->name)) return true;
    p->found=true;print_var(name,v,&p->print);return false;
}
static int show_vars(BwShell *sh,int argc,const char *const *argv,int i,unsigned mask,const char *prefix)
{
    VarPrint p={sh,mask,prefix,0};
    if(i==argc) {bw_var_iter(sh,print_var,&p);return p.status;}
    for(;i<argc;++i) {
        NamedPrint n={p,argv[i],false};bw_var_iter(sh,print_named,&n);
        if(!n.found) {bw_ctx_printf_fd(sh,2,"%s: %s: not found\n",argv[0],argv[i]);p.status=1;}
        if(n.print.status) p.status=1;
    }
    return p.status;
}
typedef enum { DECLARE, LOCAL, EXPORT, READONLY } Mode;
static BwExecResult declarations(BwShell *sh,int argc,const char *const *argv,Mode mode)
{
    if(mode==LOCAL&&!bw_shell_func_depth(sh)) return err(sh,argv[0],"can only be used in a function",1);
    unsigned add=mode==EXPORT?BW_VAR_EXPORT:mode==READONLY?BW_VAR_READONLY:0,remove=0;
    bool print=false,global=false;int i=1,status=0;
    for(;i<argc&&(argv[i][0]=='-'||argv[i][0]=='+')&&argv[i][1];++i) {
        if(eq(argv[i],"--")) {++i;break;}
        bool enable=argv[i][0]=='-';
        for(const char *p=argv[i]+1;*p;++p) {
            unsigned a=0;
            switch(*p) {
            case 'p':print=true;break;
            case 'g':if(mode!=DECLARE) return result(2);global=enable;break;
            case 'a':if(mode==EXPORT) return result(2);a=BW_VAR_INDEXED_ARRAY;break;
            case 'A':if(mode==EXPORT) return result(2);a=BW_VAR_ASSOC_ARRAY;break;
            case 'i':if(mode!=DECLARE&&mode!=LOCAL) return result(2);a=BW_VAR_INTEGER;break;
            case 'r':if(mode!=DECLARE&&mode!=LOCAL) return result(2);a=BW_VAR_READONLY;break;
            case 'x':if(mode!=DECLARE&&mode!=LOCAL) return result(2);a=BW_VAR_EXPORT;break;
            case 'n':if(mode!=EXPORT) return result(2);remove|=BW_VAR_EXPORT;add&=~BW_VAR_EXPORT;break;
            default:return err(sh,argv[0],"invalid option",2);
            }
            if(enable) {add|=a;remove&=~a;} else {remove|=a;add&=~a;}
        }
    }
    if(print||i==argc) {
        const char *prefix=mode==EXPORT?"declare ":mode==READONLY?"declare ":print||add?"declare ":NULL;
        return result(show_vars(sh,argc,argv,i,add,prefix));
    }
    for(;i<argc;++i) {
        const BwAssign *compound=bw_shell_compound_arg(sh,argv,(size_t)i);
        const char *equal=strchr(argv[i],'=');size_t len=equal?(size_t)(equal-argv[i]):strlen(argv[i]);
        BwStrBuf name={0},base={0};bool ok=bw_sb_append(&name,argv[i],len);
        const char *bracket=strchr(str(&name),'[');
        ok=ok&&bw_sb_append(&base,str(&name),bracket?(size_t)(bracket-name.data):name.len)&&ident(str(&base));
        bool local=(mode==LOCAL||mode==DECLARE)&&!global&&bw_shell_func_depth(sh);
        if(ok&&local) ok=bw_var_declare_local(sh,base.data);
        if(ok&&global&&!bracket) {
            if(compound) {
                ok=bw_var_declare_global(sh,base.data,NULL,add&~(unsigned)BW_VAR_READONLY,remove)&&
                    bw_shell_assign_compound(sh,compound,true);
                if(ok&&(add&BW_VAR_READONLY)) ok=bw_var_declare_global(sh,base.data,NULL,BW_VAR_READONLY,0);
            } else ok=bw_var_declare_global(sh,base.data,equal?equal+1:NULL,add,remove);
        } else if(ok) {
            if(remove) ok=bw_var_set_attr(sh,base.data,remove,false);
            if(ok&&(add&~(unsigned)BW_VAR_READONLY)) ok=bw_var_set_attr(sh,base.data,add&~(unsigned)BW_VAR_READONLY,true);
            if(ok&&compound) ok=bw_shell_assign_compound(sh,compound,false);
            else if(ok&&equal) ok=bw_bi_assign(sh,name.data,equal+1);
            if(ok&&(add&BW_VAR_READONLY)) ok=bw_var_set_attr(sh,base.data,BW_VAR_READONLY,true);
            if(ok&&!equal&&!add&&!remove) ok=bw_var_set_attr(sh,base.data,0,true);
        }
        if(!ok) {
            const char *reason=!ident(str(&base))?"not a valid identifier":
                (bw_var_get_attr(sh,str(&base))&BW_VAR_READONLY)?"readonly variable":"declaration or assignment failed";
            bw_ctx_printf_fd(sh,2,"%s: %s: %s\n",argv[0],str(&name),reason);
            status=1;
        }
        bw_sb_destroy(&name);bw_sb_destroy(&base);
    }
    return result(status);
}
BI(declare) {return declarations(sh,argc,argv,DECLARE);}
BI(local) {return declarations(sh,argc,argv,LOCAL);}
BI(export) {return declarations(sh,argc,argv,EXPORT);}
BI(readonly) {return declarations(sh,argc,argv,READONLY);}
static bool find_var(const char *name,const BwVar *v,void *ud)
{
    (void)v;
    const char **target=ud;
    if(eq(name,*target)) {*target=NULL;return false;}
    return true;
}
BI(unset)
{
    bool func=false,var=false;int i=1,status=0;
    for(;i<argc&&argv[i][0]=='-'&&argv[i][1];++i) {
        if(eq(argv[i],"--")) {++i;break;}
        if(eq(argv[i],"-f")) func=true;
        else if(eq(argv[i],"-v")) var=true;
        else return err(sh,argv[0],"invalid option",2);
    }
    if(func&&var) return result(2);
    for(;i<argc;++i) {
        bool ok=true;const char *s=argv[i],*bracket=strchr(s,'[');
        if(func) {if(bw_shell_has_func(sh,s,strlen(s))) ok=bw_shell_unset_func(sh,s,strlen(s));}
        else if(bracket) {
            size_t len=strlen(bracket);BwStrBuf name={0},key={0};
            ok=len>=3&&bracket[len-1]==']'&&bw_sb_append(&name,s,(size_t)(bracket-s))&&
                bw_sb_append(&key,bracket+1,len-2)&&bw_var_array_unset(sh,str(&name),str(&key));
            bw_sb_destroy(&name);bw_sb_destroy(&key);
        } else {
            const char *target=s;
            bw_var_iter(sh,find_var,&target);
            if(target&&!var&&bw_shell_has_func(sh,s,strlen(s))) ok=bw_shell_unset_func(sh,s,strlen(s));
            else ok=bw_var_unset(sh,s);
        }
        if(!ok) {bw_ctx_printf_fd(sh,2,"%s: %s: cannot unset\n",argv[0],s);status=1;}
    }
    return result(status);
}
