#include "builtins/bw_builtin_internal.h"
typedef struct { BwShell *sh; int argc; const char *const *argv; int pos; bool error; } Test;
static bool unary_op(const char *s)
{
    return strlen(s)==2&&s[0]=='-'&&strchr("abcdefghkLnoprsStuvwxzOGNb",s[1]);
}
static bool binary_op(const char *s)
{
    const char *const ops[]={"=","==","!=","<",">","-eq","-ne","-lt","-le","-gt","-ge","-nt","-ot","-ef"};
    for(size_t i=0;i<sizeof(ops)/sizeof(*ops);++i) if(eq(s,ops[i])) return true;
    return false;
}
static bool unary(Test *t,const char *op,const char *arg)
{
    switch(op[1]) {
    case 'n':return *arg!=0;
    case 'z':return *arg==0;
    case 'v':return bw_var_get(t->sh,arg)!=NULL;
    case 't': {
        intmax_t fd;return integer(arg,&fd,10)&&fd>=0&&fd<BW_MAX_FDS&&bw_fd_is_tty(bw_ctx_get_fd(t->sh,(int)fd));
    }
    default:break;
    }
    BwStat st={0};bool link=op[1]=='L'||op[1]=='h';
    if(!bw_pal_stat(bw_shell_cwd(t->sh),arg,!link,&st)) return false;
    switch(op[1]) {
    case 'a':case 'e':return st.exists;
    case 'f':return st.is_regular;
    case 'd':return st.is_dir;
    case 'L':case 'h':return st.is_symlink;
    case 'r':return st.readable;
    case 'w':return st.writable;
    case 'x':return st.executable;
    case 's':return st.size!=0;
    default:return false; /* PAL 当前不提供 POSIX 特殊类型、权限位或身份字段。 */
    }
}
static bool binary(Test *t,const char *a,const char *op,const char *b)
{
    int cmp=strcmp(a,b);
    if(eq(op,"=")||eq(op,"==")) return !cmp;
    if(eq(op,"!=")) return cmp!=0;
    if(eq(op,"<")) return cmp<0;
    if(eq(op,">")) return cmp>0;
    if(eq(op,"-ef")) {
        BwStat sa={0},sb={0};BwStrBuf pa={0},pb={0};
        const char *cwd=bw_shell_cwd(t->sh);
        bool same=bw_pal_stat(cwd,a,true,&sa)&&bw_pal_stat(cwd,b,true,&sb)&&sa.exists&&sb.exists&&
            bw_pal_resolve_path(cwd,a,&pa)&&bw_pal_resolve_path(cwd,b,&pb)&&eq(str(&pa),str(&pb));
        bw_sb_destroy(&pa);bw_sb_destroy(&pb);return same;
    }
    if(eq(op,"-nt")||eq(op,"-ot")) {
        BwStat sa={0},sb={0};const char *cwd=bw_shell_cwd(t->sh);
        bool ea=bw_pal_stat(cwd,a,true,&sa)&&sa.exists,eb=bw_pal_stat(cwd,b,true,&sb)&&sb.exists;
        return eq(op,"-nt")?ea&&!eb:eb&&!ea;
    }
    intmax_t x,y;
    if(!integer(a,&x,10)||!integer(b,&y,10)) {t->error=true;return false;}
    if(eq(op,"-eq")) return x==y;
    if(eq(op,"-ne")) return x!=y;
    if(eq(op,"-lt")) return x<y;
    if(eq(op,"-le")) return x<=y;
    if(eq(op,"-gt")) return x>y;
    if(eq(op,"-ge")) return x>=y;
    t->error=true;return false;
}
static bool match(Test *t,const char *s)
{
    if(t->pos<t->argc&&eq(t->argv[t->pos],s)) {++t->pos;return true;}
    return false;
}
static bool expression(Test *,unsigned);
static bool primary(Test *t,unsigned depth)
{
    if(depth>128||t->pos>=t->argc) {t->error=true;return false;}
    const char *a=t->argv[t->pos++];
    if(t->pos+1<t->argc&&binary_op(t->argv[t->pos])) {
        const char *op=t->argv[t->pos++],*b=t->argv[t->pos++];return binary(t,a,op,b);
    }
    if(eq(a,"!")) return !primary(t,depth+1);
    if(eq(a,"(")) {
        bool v=expression(t,depth+1);if(!match(t,")")) t->error=true;return v;
    }
    if(unary_op(a)&&t->pos<t->argc) return unary(t,a,t->argv[t->pos++]);
    return *a!=0;
}
static bool conjunction(Test *t,unsigned depth)
{
    bool v=primary(t,depth);
    while(!t->error&&match(t,"-a")) {bool rhs=primary(t,depth);v=v&&rhs;}
    return v;
}
static bool expression(Test *t,unsigned depth)
{
    bool v=conjunction(t,depth);
    while(!t->error&&match(t,"-o")) {bool rhs=conjunction(t,depth);v=v||rhs;}
    return v;
}
BI(test)
{
    if(eq(argv[0],"[")) {
        if(argc<2||!eq(argv[argc-1],"]")) return err(sh,argv[0],"missing ']'",2);
        --argc;
    }
    Test t={sh,argc-1,argv+1,0,false};bool v=false;
    /* Bash 在不超过三个参数时先按参数个数判别，避免把字面 ! 或 ( 当语法。 */
    switch(t.argc) {
    case 0:return result(1);
    case 1:return result(!*t.argv[0]);
    case 2:
        if(eq(t.argv[0],"!")) return result(*t.argv[1]!=0);
        if(unary_op(t.argv[0])) return result(!unary(&t,t.argv[0],t.argv[1]));
        return err(sh,argv[0],"unary operator expected",2);
    case 3:
        if(binary_op(t.argv[1])) {v=binary(&t,t.argv[0],t.argv[1],t.argv[2]);t.pos=3;break;}
        if(eq(t.argv[0],"(")&&eq(t.argv[2],")")) return result(!*t.argv[1]);
        /* 其余形式使用优先级解析。 */
        v=expression(&t,0);break;
    default:v=expression(&t,0);break;
    }
    if(t.error||t.pos!=t.argc) return err(sh,argv[0],"invalid expression",2);
    return result(!v);
}
