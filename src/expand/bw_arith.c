#include "expand/bw_arith.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

typedef struct {
    const char *s;
    size_t n, p;
    unsigned depth;
    const BwArithHooks *h;
    BwArithStatus err;
} Parser;
typedef struct {
    int64_t v;
    const char *name;
    size_t n;
    char *sub;
    bool loaded;
} Value;

static int64_t signed_bits(uint64_t u) {
    return u <= INT64_MAX ? (int64_t)u : -1 - (int64_t)(UINT64_MAX-u);
}
static void fail(Parser *p, BwArithStatus e) { if (!p->err) p->err=e; }
static void ws(Parser *p) {
    while (p->p<p->n && isspace((unsigned char)p->s[p->p])) ++p->p;
}
static bool take(Parser *p, const char *s) {
    ws(p);
    size_t n=strlen(s);
    if (n>p->n-p->p || memcmp(p->s+p->p,s,n)) return false;
    p->p+=n;
    return true;
}
static Value expr(Parser *, int, bool);
static void drop(Value *v) { free(v->sub); v->sub=NULL; v->name=NULL; }
static Value number(int64_t n) { Value v={0}; v.v=n; v.loaded=true; return v; }
static int64_t load(Parser *p, Value *v, bool run) {
    if (!run || p->err) return 0;
    if (!v->loaded) {
        BwStrBuf b; bw_sb_init(&b);
        bool found=p->h && p->h->get_var && p->h->get_var(v->name,v->n,v->sub,&b,p->h->userdata);
        if (!found && p->h && p->h->nounset) fail(p,BW_ARITH_ERR_SYNTAX);
        if (found && b.len) {
            Parser sub={b.data,b.len,0,p->depth+1,p->h,BW_ARITH_OK};
            Value x=expr(&sub,1,true);
            v->v=load(&sub,&x,true); drop(&x); ws(&sub);
            if (sub.p!=sub.n) fail(&sub,BW_ARITH_ERR_SYNTAX);
            if (sub.err) fail(p,sub.err);
        }
        bw_sb_destroy(&b);
        v->loaded=true;
    }
    return v->v;
}
static void save(Parser *p, Value *v, int64_t x, bool run) {
    if (!v->name) fail(p,BW_ARITH_ERR_SYNTAX);
    if (run && !p->err && (!p->h || !p->h->set_var ||
        !p->h->set_var(v->name,v->n,v->sub,x,p->h->userdata))) fail(p,BW_ARITH_ERR_READONLY);
}
static int digit(unsigned char c, unsigned base) {
    if (c>='0' && c<='9') return c-'0';
    if (c>='a' && c<='z') return c-'a'+10;
    if (c>='A' && c<='Z') return c-'A'+(base<=36?10:36);
    if (c=='@') return 62;
    if (c=='_') return 63;
    return -1;
}
static Value literal(Parser *p) {
    size_t start=p->p;
    unsigned base=10;
    uint64_t u=0;
    while (p->p<p->n && isdigit((unsigned char)p->s[p->p])) {
        u=u*10+(unsigned)(p->s[p->p++]-'0');
    }
    if (p->p<p->n && p->s[p->p]=='#') {
        if (u<2 || u>64) fail(p,BW_ARITH_ERR_SYNTAX);
        base=(u>=2 && u<=64)?(unsigned)u:10; ++p->p;
    } else {
        p->p=start;
        if (p->s[start]=='0') {
            base=8;
            if (p->n-start>=2 && (p->s[start+1]=='x'||p->s[start+1]=='X')) {
                base=16; p->p+=2;
            }
        }
    }
    u=0; start=p->p;
    while (p->p<p->n) {
        int d=digit((unsigned char)p->s[p->p],base);
        if (d<0) break;
        if ((unsigned)d>=base) { fail(p,BW_ARITH_ERR_SYNTAX); break; }
        u=u*base+(unsigned)d; ++p->p;
    }
    if (p->p==start) fail(p,BW_ARITH_ERR_SYNTAX);
    return number(signed_bits(u));
}
/* s 指向左方括号之后；返回匹配的右方括号位置。 */
size_t bw_arith_subscript_end(const char *s, size_t n)
{
    size_t depth = 1;
    char quote = 0;
    for (size_t i = 0; i < n; ++i) {
        char ch = s[i];
        if (ch == '\\' && quote != '\'' && i + 1 < n) { ++i; continue; }
        if (quote) {
            if (ch == quote) quote = 0;
        } else if (ch == '\'' || ch == '"') quote = ch;
        else if (ch == '[') ++depth;
        else if (ch == ']' && !--depth) return i;
    }
    return n;
}
static Value primary(Parser *p, bool run) {
    ws(p);
    if (++p->depth>128) { fail(p,BW_ARITH_ERR_DEPTH); --p->depth; return number(0); }
    Value v=number(0);
    if (take(p,"++")) {
        v=primary(p,run); int64_t x=signed_bits((uint64_t)load(p,&v,run)+1);
        save(p,&v,x,run); drop(&v); v=number(x);
    } else if (take(p,"--")) {
        v=primary(p,run); int64_t x=signed_bits((uint64_t)load(p,&v,run)-1);
        save(p,&v,x,run); drop(&v); v=number(x);
    } else if (p->p<p->n && strchr("+-!~",p->s[p->p])) {
        char op=p->s[p->p++]; v=primary(p,run);
        int64_t x=load(p,&v,run); drop(&v);
        v=number(op=='-'?signed_bits(0-(uint64_t)x):op=='!'?!x:op=='~'?signed_bits(~(uint64_t)x):x);
    } else if (take(p,"(")) {
        v=expr(p,1,run); if (!take(p,")")) fail(p,BW_ARITH_ERR_SYNTAX);
    } else if (p->p<p->n && isdigit((unsigned char)p->s[p->p])) v=literal(p);
    else {
        bool dollar=take(p,"$"), braced=dollar&&take(p,"{");
        if (p->p<p->n && (isalpha((unsigned char)p->s[p->p])||p->s[p->p]=='_')) {
            size_t start=p->p++;
            while (p->p<p->n && (isalnum((unsigned char)p->s[p->p])||p->s[p->p]=='_')) ++p->p;
            v.name=p->s+start; v.n=p->p-start; v.loaded=false;
            if (take(p,"[")) {
                if (p->h && p->h->is_assoc && p->h->is_assoc(v.name, v.n, p->h->userdata)) {
                    size_t kstart = p->p;
                    size_t klen = bw_arith_subscript_end(p->s + kstart, p->n - kstart);
                    p->p += klen;
                    if (p->p == p->n) fail(p, BW_ARITH_ERR_SYNTAX);
                    else {
                        ++p->p;
                        if (run) {
                            BwStrBuf key = {0};
                            bool ok;
                            if (p->h->expand_sub)
                                ok = p->h->expand_sub(p->s + kstart, klen, &key, p->h->userdata);
                            else {
                                char quote = p->s[kstart];
                                if (klen >= 2 && (quote == '\'' || quote == '"') &&
                                    p->s[kstart + klen - 1] == quote) {
                                    ++kstart;
                                    klen -= 2;
                                }
                                ok = bw_sb_append(&key, p->s + kstart, klen);
                            }
                            if (ok && bw_sb_reserve(&key, 0)) v.sub = key.data;
                            else {
                                bw_sb_destroy(&key);
                                fail(p, BW_ARITH_ERR_SYNTAX);
                            }
                        }
                    }
                } else {
                    Value idx=expr(p,1,run); int64_t i=load(p,&idx,run); drop(&idx);
                    if (!take(p,"]")) fail(p,BW_ARITH_ERR_SYNTAX);
                    char b[32]; int n=snprintf(b,sizeof b,"%lld",(long long)i);
                    if (n>0) { v.sub=malloc((size_t)n+1); if (v.sub) memcpy(v.sub,b,(size_t)n+1); }
                    if (!v.sub) fail(p,BW_ARITH_ERR_DEPTH);
                }
            }
            if(braced&&!take(p,"}")) fail(p,BW_ARITH_ERR_SYNTAX);
        } else fail(p,BW_ARITH_ERR_SYNTAX);
    }
    if (!p->err && (take(p,"++") || take(p,"--"))) {
        bool inc=p->s[p->p-1]=='+';
        int64_t x=load(p,&v,run);
        save(p,&v,signed_bits((uint64_t)x+(inc?1:UINT64_MAX)),run);
        drop(&v); v=number(x);
    }
    --p->depth;
    return v;
}
typedef struct { const char *s; int prec; } Op;
static const Op ops[]={
    {"<<=",2},{">>=",2},{"+=",2},{"-=",2},{"*=",2},{"/=",2},{"%=",2},{"&=",2},{"^=",2},{"|=",2},
    {"||",4},{"&&",5},{"==",9},{"!=",9},{"<=",10},{">=",10},{"<<",11},{">>",11},{"**",14},
    {",",1},{"=",2},{"?",3},{"|",6},{"^",7},{"&",8},{"<",10},{">",10},{"+",12},{"-",12},{"*",13},{"/",13},{"%",13}
};
static const Op *peek(Parser *p) {
    ws(p);
    for (size_t i=0;i<sizeof ops/sizeof *ops;++i) {
        size_t n=strlen(ops[i].s);
        if (n<=p->n-p->p && !memcmp(p->s+p->p,ops[i].s,n)) return &ops[i];
    }
    return NULL;
}
static int64_t calc(Parser *p, const char *op, int64_t a, int64_t b) {
    uint64_t x=(uint64_t)a,y=(uint64_t)b;
    if (!strcmp(op,"**")) {
        if (b<0) { fail(p,BW_ARITH_ERR_SYNTAX); return 0; }
        uint64_t r=1; while(y) { if(y&1) r*=x; x*=x; y>>=1; } return signed_bits(r);
    }
    if (!strcmp(op,"<<")) return signed_bits(x<<(y&63));
    if (!strcmp(op,">>")) {
        unsigned k=(unsigned)(y&63);
        return signed_bits((x>>k)|((a<0 && k)?(UINT64_MAX<<(64-k)):0));
    }
    if (!strcmp(op,"==")) return a==b;
    if (!strcmp(op,"!=")) return a!=b;
    if (!strcmp(op,"<=")) return a<=b;
    if (!strcmp(op,">=")) return a>=b;
    if (!strcmp(op,"&&")) return a&&b;
    if (!strcmp(op,"||")) return a||b;
    switch(*op) {
    case '+': return signed_bits(x+y);
    case '-': return signed_bits(x-y);
    case '*': return signed_bits(x*y);
    case '/': case '%':
        if (!b) { fail(p,BW_ARITH_ERR_DIV_ZERO); return 0; }
        if (a==INT64_MIN && b==-1) { fail(p,BW_ARITH_ERR_OVERFLOW); return 0; }
        return *op=='/'?a/b:a%b;
    case '<': return a<b;
    case '>': return a>b;
    case '&': return signed_bits(x&y);
    case '|': return signed_bits(x|y);
    case '^': return signed_bits(x^y);
    default: return b;
    }
}
static Value expr(Parser *p, int min, bool run) {
    if (++p->depth>128) { fail(p,BW_ARITH_ERR_DEPTH); --p->depth; return number(0); }
    Value l=primary(p,run);
    const Op *o;
    while (!p->err && (o=peek(p)) && o->prec>=min) {
        p->p+=strlen(o->s);
        int64_t a=strcmp(o->s,"=")?load(p,&l,run):0;
        if (o->prec==3) {
            Value yes=expr(p,1,run&&a!=0);
            int64_t b=load(p,&yes,run&&a!=0); drop(&yes);
            if (!take(p,":")) fail(p,BW_ARITH_ERR_SYNTAX);
            Value no=expr(p,3,run&&a==0);
            int64_t c=load(p,&no,run&&a==0); drop(&no);
            drop(&l); l=number(a?b:c); continue;
        }
        bool rhs=run && (strcmp(o->s,"&&")||a) && (strcmp(o->s,"||")||!a);
        Value r=expr(p,o->prec+(o->prec==2||o->prec==14?0:1),rhs);
        int64_t b=load(p,&r,rhs); drop(&r);
        int64_t x=0;
        if (o->prec==2) {
            char op[3]={0}; size_t n=strlen(o->s);
            if(n>1) memcpy(op,o->s,n-1);
            x=run?(n==1?b:calc(p,op,a,b)):0;
            save(p,&l,x,run);
        } else if(run) x=calc(p,o->s,a,b);
        drop(&l); l=number(x);
    }
    --p->depth;
    return l;
}
BwArithStatus bw_arith_eval(const char *s,size_t n,const BwArithHooks *h,int64_t *out,char *err,size_t cap) {
    Parser p={s,n,0,0,h,BW_ARITH_OK}; ws(&p);
    if(p.p==p.n) *out=0;
    else {
        Value v=expr(&p,1,true); *out=load(&p,&v,true); drop(&v); ws(&p);
        if(p.p!=p.n) fail(&p,BW_ARITH_ERR_SYNTAX);
    }
    if(err && cap) {
        static const char *msg[]={"","arithmetic syntax error","division by 0","arithmetic overflow","arithmetic recursion limit exceeded","readonly variable"};
        (void)snprintf(err,cap,"%s",msg[p.err]);
    }
    return p.err;
}
