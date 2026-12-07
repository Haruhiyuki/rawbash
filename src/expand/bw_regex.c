#include "expand/bw_regex.h"
#include "expand/bw_pattern_internal.h"
#include "base/bw_utf8.h"
#include <ctype.h>
#include <stdint.h>
#include <string.h>

enum { RX_NODES=512, RX_GROUPS=32, RX_DEPTH=1024, RX_STEPS=100000 };
typedef enum { EMPTY, CHAR, DOT, CLASS, BOL, EOL, CAT, ALT, GROUP, REP } Kind;
typedef struct { Kind k; int a,b; size_t pos,n,min,max; } Node;
typedef struct {
    const char *p; size_t n,i,groups,count;
    unsigned depth; BwRegexStatus err; Node nodes[RX_NODES];
} Parse;
static int node(Parse *p,Node n) {
    if(p->count==RX_NODES) { p->err=BW_REGEX_ERR_LIMIT; return 0; }
    p->nodes[p->count]=n; return (int)p->count++;
}
static char peek(Parse *p) { return p->i<p->n?p->p[p->i]:0; }
static bool eat(Parse *p,char c) { if(p->i<p->n&&peek(p)==c) { ++p->i; return true; } return false; }
static void syntax(Parse *p) { if(!p->err) p->err=BW_REGEX_ERR_SYNTAX; }
static int alt(Parse *);
static int atom(Parse *p) {
    Node n={0};
    if(eat(p,'(')) {
        n.k=GROUP; n.n=++p->groups;
        if(p->groups>=RX_GROUPS||++p->depth>64) { p->err=BW_REGEX_ERR_LIMIT; return 0; }
        n.a=alt(p); --p->depth;
        if(!eat(p,')')) syntax(p);
    } else if(eat(p,'^')) n.k=BOL;
    else if(eat(p,'$')) n.k=EOL;
    else if(eat(p,'.')) n.k=DOT;
    else if(peek(p)=='[') {
        bool ignored; n.k=CLASS; n.pos=p->i;
        n.n=bw_class_match(p->p+p->i,p->n-p->i,0,false,false,&ignored);
        if(!n.n) syntax(p);
        p->i+=n.n;
    } else {
        if(eat(p,'\\')) { if(p->i==p->n) { syntax(p); return 0; } }
        else if(p->i==p->n||strchr("*+?{}",peek(p))) { syntax(p); return 0; }
        n.k=CHAR; n.pos=p->i;
        uint32_t cp;
        n.n=bw_utf8_decode(p->p+p->i,p->n-p->i,&cp); p->i+=n.n;
    }
    return node(p,n);
}
static size_t count(Parse *p) {
    size_t x=0;
    if(!isdigit((unsigned char)peek(p))) { syntax(p); return 0; }
    while(isdigit((unsigned char)peek(p))) {
        x=x*10+(unsigned)(peek(p)-'0'); ++p->i;
        if(x>32767) { p->err=BW_REGEX_ERR_LIMIT; return 0; }
    }
    return x;
}
static int piece(Parse *p) {
    int a=atom(p);
    if(p->err) return a;
    Node n={0}; n.k=REP; n.a=a; n.max=SIZE_MAX;
    if(eat(p,'*')) n.min=0;
    else if(eat(p,'+')) n.min=1;
    else if(eat(p,'?')) n.max=1;
    else if(eat(p,'{')) {
        n.min=count(p); n.max=n.min;
        if(eat(p,',')) n.max=peek(p)=='}'?SIZE_MAX:count(p);
        if(!eat(p,'}')||n.max<n.min) syntax(p);
    } else return a;
    return node(p,n);
}
static int concat(Parse *p) {
    int a=-1;
    while(!p->err&&p->i<p->n&&peek(p)!=')'&&peek(p)!='|') {
        int b=piece(p); a=a<0?b:node(p,(Node){.k=CAT,.a=a,.b=b});
    }
    return a<0?node(p,(Node){.k=EMPTY}):a;
}
static int alt(Parse *p) {
    int a=concat(p);
    while(!p->err&&eat(p,'|')) {
        int b=concat(p); a=node(p,(Node){.k=ALT,.a=a,.b=b});
    }
    return a;
}
typedef struct Task Task;
struct Task { int id; size_t count,prev; unsigned action; const Task *next; };
typedef struct {
    const Parse *p; const char *s; size_t n,steps,best_end;
    bool nc,limit,found; BwRegexGroup best[RX_GROUPS];
} Match;
typedef struct { BwRegexGroup g[RX_GROUPS]; } Captures;
static void run(Match *m,const Task *t,size_t pos,Captures *c,unsigned depth) {
    if(m->limit) return;
    if(++m->steps>RX_STEPS||depth>RX_DEPTH) { m->limit=true; return; }
    if(!t) {
        bool better=!m->found||pos>m->best_end;
        if(m->found&&pos==m->best_end) {
            for(size_t i=1;i<=m->p->groups;++i) {
                BwRegexGroup a=c->g[i], b=m->best[i];
                if(a.matched!=b.matched) { better=a.matched; break; }
                if(a.matched&&a.end-a.start!=b.end-b.start) {
                    better=a.end-a.start>b.end-b.start; break;
                }
                if(a.matched&&a.start!=b.start) { better=a.start<b.start; break; }
            }
        }
        if(better) {
            m->found=true; m->best_end=pos; memcpy(m->best,c->g,sizeof m->best);
        }
        return;
    }
    const Node *n=&m->p->nodes[t->id];
    if(t->action==1) {
        BwRegexGroup old=c->g[n->n];
        c->g[n->n].end=pos; c->g[n->n].matched=true;
        run(m,t->next,pos,c,depth+1); c->g[n->n]=old; return;
    }
    if(t->action==2) {
        if(pos==t->prev&&t->count>=n->min) { run(m,t->next,pos,c,depth+1); return; }
        Task again={t->id,t->count,0,0,t->next};
        run(m,&again,pos,c,depth+1); return;
    }
    switch(n->k) {
    case EMPTY: run(m,t->next,pos,c,depth+1); break;
    case BOL: if(!pos) run(m,t->next,pos,c,depth+1); break;
    case EOL: if(pos==m->n) run(m,t->next,pos,c,depth+1); break;
    case CHAR:
        if(n->n<=m->n-pos) {
            bool ok=true;
            for(size_t i=0;i<n->n;++i) {
                unsigned char a=(unsigned char)m->p->p[n->pos+i], b=(unsigned char)m->s[pos+i];
                if(m->nc?tolower(a)!=tolower(b):a!=b) ok=false;
            }
            if(ok) run(m,t->next,pos+n->n,c,depth+1);
        }
        break;
    case CLASS: case DOT:
        if(pos<m->n) {
            bool ok=n->k==DOT; uint32_t cp;
            size_t k=bw_utf8_decode(m->s+pos,m->n-pos,&cp);
            if(n->k==CLASS) {
                if(n->n>RX_STEPS-m->steps) {m->limit=true;return;}
                m->steps+=n->n;
                (void)bw_class_match(m->p->p+n->pos,n->n,cp,m->nc,false,&ok);
            }
            if(ok) run(m,t->next,pos+k,c,depth+1);
        }
        break;
    case CAT: {
        Task b={n->b,0,0,0,t->next},a={n->a,0,0,0,&b};
        run(m,&a,pos,c,depth+1); break;
    }
    case ALT: {
        Task a={n->a,0,0,0,t->next},b={n->b,0,0,0,t->next};
        run(m,&a,pos,c,depth+1); run(m,&b,pos,c,depth+1); break;
    }
    case GROUP: {
        BwRegexGroup old=c->g[n->n];
        c->g[n->n]=(BwRegexGroup){pos,pos,false};
        Task end={t->id,0,0,1,t->next},a={n->a,0,0,0,&end};
        run(m,&a,pos,c,depth+1); c->g[n->n]=old; break;
    }
    case REP:
        if(t->count<n->max) {
            Task again={t->id,t->count+1,pos,2,t->next},a={n->a,0,0,0,&again};
            run(m,&a,pos,c,depth+1);
        }
        if(t->count>=n->min) run(m,t->next,pos,c,depth+1);
        break;
    }
}
BwRegexStatus bw_regex_ere_match_from(const char *p,size_t pn,const char *s,size_t sn,size_t start,bool nc,BwRegexGroup *g,size_t cap,size_t *gc) {
    if(gc) *gc=0;
    if(g) for(size_t i=0;i<cap;++i) g[i]=(BwRegexGroup){0};
    Parse parse={0}; parse.p=p; parse.n=pn;
    int root=alt(&parse);
    if(parse.i!=pn) syntax(&parse);
    if(parse.err) return parse.err;
    Match m={0}; m.p=&parse; m.s=s; m.n=sn; m.nc=nc;
    if(start>sn) return BW_REGEX_NOMATCH;
    for(size_t i=start;;) {
        Captures c={0}; Task t={root,0,0,0,NULL};
        run(&m,&t,i,&c,0);
        if(m.limit) return BW_REGEX_ERR_LIMIT;
        if(m.found) {
            m.best[0]=(BwRegexGroup){i,m.best_end,true};
            size_t n=parse.groups+1; if(gc) *gc=n;
            if(g) memcpy(g,m.best,(cap<n?cap:n)*sizeof *g);
            return BW_REGEX_MATCH;
        }
        if(i==sn) break;
        uint32_t cp; i+=bw_utf8_decode(s+i,sn-i,&cp);
    }
    return BW_REGEX_NOMATCH;
}
BwRegexStatus bw_regex_ere_match(const char *p,size_t pn,const char *s,size_t sn,bool nc,BwRegexGroup *g,size_t cap,size_t *gc) {
    return bw_regex_ere_match_from(p,pn,s,sn,0,nc,g,cap,gc);
}
