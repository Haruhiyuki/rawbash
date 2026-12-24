#include "expand/bw_regex.h"
#include "expand/bw_pattern_internal.h"
#include "base/bw_utf8.h"
#include <ctype.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

enum { RX_NODES=512, RX_GROUPS=32, RX_DEPTH=1024, RX_STEPS=100000 };
typedef enum { EMPTY, CHAR, DOT, CLASS, BOL, EOL, CAT, ALT, GROUP, REP } Kind;
typedef struct { Kind k; int a,b; size_t pos,n,min,max; } Node;
typedef struct {
    const char *p; size_t n,i,groups,count;
    unsigned depth; BwRegexError detail; BwRegexStatus err; Node nodes[RX_NODES];
} Parse;
static int node(Parse *p,Node n) {
    if(p->count==RX_NODES) { p->err=BW_REGEX_ERR_LIMIT; return 0; }
    p->nodes[p->count]=n; return (int)p->count++;
}
static char peek(Parse *p) { return p->i<p->n?p->p[p->i]:0; }
static bool eat(Parse *p,char c) { if(p->i<p->n&&peek(p)==c) { ++p->i; return true; } return false; }
static void syntax(Parse *p) { if(!p->err) p->err=BW_REGEX_ERR_SYNTAX; }
static int alt(Parse *);
static BwRegexError check_class(const char *s,size_t n) {
    static const char *const names[]={"alpha","alnum","digit","lower","upper","space",
        "blank","xdigit","punct","cntrl","graph","print"};
    if(!n) return BW_RX_BRACKET;
    size_t i=s[1]=='^'?2:1;
    while(i<n-1) {
        if(s[i]=='[' && s[i+1]==':') {
            size_t j=i+2;
            while(j+1<n && !(s[j]==':' && s[j+1]==']')) ++j;
            bool known=false;
            for(size_t k=0;k<sizeof(names)/sizeof(*names);++k)
                if(strlen(names[k])==j-i-2 && !memcmp(s+i+2,names[k],j-i-2)) known=true;
            if(!known || j+1>=n-1) return BW_RX_CLASS;
            i=j+2;
            if(i+1<n-1 && s[i]=='-') return BW_RX_RANGE;
            continue;
        }
        uint32_t a,b;
        if(s[i]=='\\') ++i;
        i+=bw_utf8_decode(s+i,n-i,&a);
        if(i+1<n-1 && s[i]=='-') {
            ++i;
            if(s[i]=='[' && s[i+1]==':') return BW_RX_RANGE;
            if(s[i]=='\\') ++i;
            i+=bw_utf8_decode(s+i,n-i,&b);
            if(a>b) return BW_RX_RANGE;
        }
    }
    return BW_RX_OK;
}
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
        p->detail=check_class(p->p+p->i,n.n);
        if(p->detail) syntax(p);
        p->i+=n.n;
    } else {
        if(eat(p,'\\')) {
            if(p->i==p->n) { p->detail=BW_RX_ESCAPE; syntax(p); return 0; }
            if(peek(p)>='1' && peek(p)<='9') { p->detail=BW_RX_BACKREF; syntax(p); return 0; }
        }
        else if(p->i==p->n||(peek(p) && strchr("*+?{}",peek(p)))) { syntax(p); return 0; }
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
    const Node *nodes; const char *pat; size_t groups;
    const char *s; size_t n,steps,best_end;
    unsigned flags; bool nc,limit,found; BwRegexGroup best[RX_GROUPS];
} Match;
typedef struct { BwRegexGroup g[RX_GROUPS]; } Captures;
static bool word(unsigned char c) { return c>=128 || c=='_' || isalnum(c); }
static bool left(unsigned flags,const char *s,size_t i) {
    return !i || (!(flags&BW_RX_LINE) && (!(flags&BW_RX_WORD) || !word((unsigned char)s[i-1])));
}
static bool right(unsigned flags,const char *s,size_t n,size_t i) {
    return i==n || (!(flags&BW_RX_LINE) && (!(flags&BW_RX_WORD) || !word((unsigned char)s[i])));
}
static void run(Match *m,const Task *t,size_t pos,Captures *c,unsigned depth) {
    if(m->limit) return;
    if(++m->steps>RX_STEPS||depth>RX_DEPTH) { m->limit=true; return; }
    if(!t) {
        if(!right(m->flags,m->s,m->n,pos)) return;
        bool better=!m->found||pos>m->best_end;
        if(m->found&&pos==m->best_end) {
            for(size_t i=1;i<=m->groups;++i) {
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
    const Node *n=&m->nodes[t->id];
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
                unsigned char a=(unsigned char)m->pat[n->pos+i], b=(unsigned char)m->s[pos+i];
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
                (void)bw_class_match(m->pat+n->pos,n->n,cp,m->nc,false,&ok);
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

enum { RX_CODE=65536 };
typedef struct { int node,next,other; } Inst;
struct BwRegex {
    unsigned flags;
    char *bytes;
    size_t len,*fail;
    Node *nodes;
    size_t node_count,groups;
    int root,entry,used,capacity;
    Inst *code;
};
const char *bw_regex_message(BwRegexError e) {
    static const char *const messages[]={"success","invalid regular expression","unclosed [",
        "invalid range","invalid character class","trailing backslash","backreferences are unsupported",
        "regular expression compile limit exceeded","regular expression match limit exceeded","memory exhausted"};
    return messages[e];
}
void bw_regex_free(BwRegex *r) {
    if(r) { free(r->bytes); free(r->fail); free(r->nodes); free(r->code); free(r); }
}
size_t bw_regex_groups(const BwRegex *r) { return r->groups; }
void bw_regex_scratch_destroy(BwRegexScratch *w) {
    free(w->data); *w=(BwRegexScratch){0};
}
static unsigned char folded(unsigned flags,unsigned char c) {
    return (flags&BW_RX_ICASE) && c>='A' && c<='Z' ? (unsigned char)(c+32) : c;
}
static int emit_inst(BwRegex *r,Parse *a,int id,int next,int other) {
    if(a->detail) return 0;
    if(r->used==RX_CODE) { a->detail=BW_RX_COMPILE_LIMIT; return 0; }
    if(r->used==r->capacity) {
        int cap=r->capacity?r->capacity*2:16;
        Inst *code=realloc(r->code,(size_t)cap*sizeof(*code));
        if(!code) { a->detail=BW_RX_NOMEM; return 0; }
        r->code=code; r->capacity=cap;
    }
    r->code[r->used]=(Inst){id,next,other};
    return r->used++;
}
/* Build backwards from a continuation. Recursion is bounded by AST nodes,
 * never by repetition counts or text length. PC zero accepts, -1 splits. */
static int build(BwRegex *r,Parse *a,int id,int next) {
    if(a->detail) return 0;
    const Node *n=&a->nodes[id];
    switch(n->k) {
    case GROUP: return build(r,a,n->a,next);
    case CAT: return build(r,a,n->a,build(r,a,n->b,next));
    case ALT: {
        int left_pc=build(r,a,n->a,next),right_pc=build(r,a,n->b,next);
        return emit_inst(r,a,-1,left_pc,right_pc);
    }
    case REP: {
        size_t required=n->min;
        if(!n->max) return next;
        if(n->max==SIZE_MAX) {
            int split=emit_inst(r,a,-1,next,0);
            int body=build(r,a,n->a,split);
            if(a->detail) return 0;
            r->code[split].other=body;
            next=required?body:split;
            if(required) --required;
        } else for(size_t i=n->min;i<n->max && !a->detail;++i) {
            int body=build(r,a,n->a,next);
            next=emit_inst(r,a,-1,next,body);
        }
        for(size_t i=0;i<required && !a->detail;++i) next=build(r,a,n->a,next);
        return next;
    }
    default: return emit_inst(r,a,id,next,0);
    }
}
BwRegex *bw_regex_compile(const char *p,size_t n,unsigned flags,BwRegexError *error) {
    BwRegexError e=BW_RX_NOMEM;
    Parse *a=NULL;
    if(error) *error=BW_RX_OK;
    BwRegex *r=calloc(1,sizeof(*r));
    if(!r || n>SIZE_MAX/sizeof(size_t)) goto fail;
    r->flags=flags;
    r->bytes=malloc(n?n:1);
    if(!r->bytes) goto fail;
    size_t i=0;
    for(;i<n;++i) {
        if(!(flags&BW_RX_FIXED)) {
            if(p[i]=='\\') {
                if(++i==n) { e=BW_RX_ESCAPE; goto fail; }
                if(p[i]>='1' && p[i]<='9') { e=BW_RX_BACKREF; goto fail; }
            } else if(p[i] && strchr(".*+?{}()[^$|",p[i])) break;
        }
        r->bytes[r->len++]=(char)folded(flags,(unsigned char)p[i]);
    }
    if(i==n) {
        if(r->len>1) {
            r->fail=calloc(r->len,sizeof(size_t));
            if(!r->fail) goto fail;
            for(size_t j=1,k=0;j<r->len;++j) {
                while(k && r->bytes[j]!=r->bytes[k]) k=r->fail[k-1];
                if(r->bytes[j]==r->bytes[k]) ++k;
                r->fail[j]=k;
            }
        }
        return r;
    }
    memcpy(r->bytes,p,n);
    a=calloc(1,sizeof(*a));
    if(!a) goto fail;
    a->p=r->bytes; a->n=n;
    r->root=alt(a);
    if(a->i!=n) syntax(a);
    if(a->err) {
        e=a->detail?a->detail:a->err==BW_REGEX_ERR_LIMIT?BW_RX_COMPILE_LIMIT:BW_RX_SYNTAX;
        goto fail;
    }
    emit_inst(r,a,0,0,0);
    r->entry=build(r,a,r->root,0);
    if(a->detail) { e=a->detail; goto fail; }
    r->nodes=malloc(a->count*sizeof(*r->nodes));
    if(!r->nodes) goto fail;
    memcpy(r->nodes,a->nodes,a->count*sizeof(*r->nodes));
    r->node_count=a->count;
    r->groups=a->groups;
    free(a);
    return r;
fail:
    free(a);
    if(error) *error=e;
    bw_regex_free(r);
    return NULL;
}
static bool literal(const BwRegex *r,const char *s,size_t n,size_t start,BwRegexGroup *g) {
    size_t m=r->len;
    if(m>n-start || ((r->flags&BW_RX_LINE) && m!=n)) return false;
    if(!m) {
        for(size_t i=start;;) {
            if(left(r->flags,s,i) && right(r->flags,s,n,i)) {
                *g=(BwRegexGroup){i,i,true}; return true;
            }
            if(i==n || (r->flags&BW_RX_LINE)) return false;
            uint32_t cp; i+=bw_utf8_decode(s+i,n-i,&cp);
        }
    }
    for(size_t i=start,k=0;i<n;++i) {
        if(!k && !(r->flags&BW_RX_ICASE)) {
            const char *hit=memchr(s+i,r->bytes[0],n-i);
            if(!hit) return false;
            i=(size_t)(hit-s);
        }
        char c=(char)folded(r->flags,(unsigned char)s[i]);
        while(k && c!=r->bytes[k]) k=r->fail[k-1];
        if(c==r->bytes[k]) ++k;
        if(k==m) {
            if(left(r->flags,s,i+1-m) && right(r->flags,s,n,i+1)) {
                *g=(BwRegexGroup){i+1-m,i+1,true}; return true;
            }
            k=m==1?0:r->fail[m-1];
        }
    }
    return false;
}
typedef struct { size_t start; int pc; } State;
typedef struct { State a,b; size_t seen,next_seen; int pending; } Slot;
static void push_pending(Slot *q,size_t *top,size_t mark,int pc) {
    if(q[pc].seen!=mark) { q[pc].seen=mark; q[(*top)++].pending=pc; }
}
static BwRegexStatus simulate(const BwRegex *r,BwRegexScratch *w,const char *s,
                              size_t n,size_t off,BwRegexGroup *best,bool exists) {
    size_t count=(size_t)r->used+1;
    if(count>w->capacity) {
        void *data=realloc(w->data,count*sizeof(Slot));
        if(!data) return BW_REGEX_ERR_NOMEM;
        w->data=data; w->capacity=count;
    }
    Slot *q=w->data;
    for(size_t i=0;i<count;++i) { q[i].seen=SIZE_MAX; q[i].next_seen=SIZE_MAX; }
    size_t active=0;
    bool nc=(r->flags&BW_RX_ICASE)!=0;
    for(size_t pos=off;;) {
        uint32_t cp=0;
        size_t width=pos<n?bw_utf8_decode(s+pos,n-pos,&cp):0;
        if(!best->matched && left(r->flags,s,pos)) q[active++].a=(State){pos,r->entry};
        size_t out=0;
        /* Drain each epsilon closure before the next seed. Seeds stay ordered
         * by start, so the first visit dominates all later visits at this byte. */
        for(size_t i=0;i<active;++i) {
            State seed=q[i].a;
            if(best->matched && seed.start>best->start) break;
            size_t top=0;
            push_pending(q,&top,pos,seed.pc);
            while(top) {
                int pc=q[--top].pending;
                if(!pc) {
                    if(right(r->flags,s,n,pos)) {
                        *best=(BwRegexGroup){seed.start,pos,true};
                        if(exists) return BW_REGEX_MATCH;
                    }
                    continue;
                }
                Inst op=r->code[pc];
                if(op.node<0) {
                    push_pending(q,&top,pos,op.next);
                    push_pending(q,&top,pos,op.other);
                    continue;
                }
                const Node *a=&r->nodes[op.node];
                if(a->k==BOL && pos) continue;
                if(a->k==EOL && pos!=n) continue;
                if(a->k!=CHAR && a->k!=CLASS && a->k!=DOT) {
                    push_pending(q,&top,pos,op.next);
                    continue;
                }
                if(!width) continue;
                bool ok=true;
                if(a->k==CLASS) (void)bw_class_match(r->bytes+a->pos,a->n,cp,nc,false,&ok);
                if(a->k==CHAR) {
                    ok=width==a->n;
                    for(size_t j=0;ok && j<width;++j)
                        ok=folded(r->flags,(unsigned char)s[pos+j])==
                           folded(r->flags,(unsigned char)r->bytes[a->pos+j]);
                }
                if(ok && q[op.next].next_seen!=pos) {
                    q[op.next].next_seen=pos;
                    q[out++].b=(State){seed.start,op.next};
                }
            }
        }
        if(!width || (!out && (best->matched || (r->flags&BW_RX_LINE)))) break;
        for(size_t i=0;i<out;++i) q[i].a=q[i].b;
        active=out; pos+=width;
    }
    return best->matched?BW_REGEX_MATCH:BW_REGEX_NOMATCH;
}
BwRegexStatus bw_regex_exec(const BwRegex *r,BwRegexScratch *w,const char *s,size_t n,
                            size_t start,BwRegexGroup *g,size_t cap,BwRegexError *error) {
    if(error) *error=BW_RX_OK;
    if(g) memset(g,0,cap*sizeof(*g));
    if(start>n || (start && (r->flags&BW_RX_LINE))) return BW_REGEX_NOMATCH;
    BwRegexGroup tmp={0},*best=g && cap?g:&tmp;
    if(!r->nodes) return literal(r,s,n,start,best)?BW_REGEX_MATCH:BW_REGEX_NOMATCH;
    if(!g || cap<=1 || !r->groups) {
        BwRegexStatus st=simulate(r,w,s,n,start,best,best==&tmp);
        if(st==BW_REGEX_ERR_NOMEM && error) *error=BW_RX_NOMEM;
        return st;
    }
    Match m={0}; m.nodes=r->nodes; m.pat=r->bytes; m.groups=r->groups;
    m.s=s; m.n=n; m.flags=r->flags; m.nc=(r->flags&BW_RX_ICASE)!=0;
    for(size_t i=start;;) {
        Captures c={0}; Task t={r->root,0,0,0,NULL};
        if(left(r->flags,s,i)) run(&m,&t,i,&c,0);
        if(m.limit) { if(error) *error=BW_RX_EXEC_LIMIT; return BW_REGEX_ERR_LIMIT; }
        if(m.found) {
            m.best[0]=(BwRegexGroup){i,m.best_end,true};
            size_t total=r->groups+1;
            memcpy(g,m.best,(cap<total?cap:total)*sizeof(*g));
            return BW_REGEX_MATCH;
        }
        if(i==n || (r->flags&BW_RX_LINE)) break;
        uint32_t cp; i+=bw_utf8_decode(s+i,n-i,&cp);
    }
    return BW_REGEX_NOMATCH;
}
struct BwRegexStream {
    const BwRegex *r;
    bool matched,at_start,prev_word,pending_word,line_failed;
    size_t k,byte_pos;
    unsigned char *word_ring;
    size_t ring_bits;
    int *cur,*nxt,*pending;
    size_t *seen,*next_seen;
    size_t active,step;
    unsigned char tail[4];
    size_t tail_len;
};
static void ring_set(BwRegexStream *st,size_t pos,bool is_word) {
    size_t idx=pos%st->ring_bits;
    if(is_word) st->word_ring[idx>>3]|=(unsigned char)(1u<<(idx&7u));
    else st->word_ring[idx>>3]&=(unsigned char)~(1u<<(idx&7u));
}
static bool ring_get(const BwRegexStream *st,size_t pos) {
    size_t idx=pos%st->ring_bits;
    return (st->word_ring[idx>>3]>>(idx&7u))&1u;
}
BwRegexStream *bw_regex_stream_new(const BwRegex *r) {
    BwRegexStream *st=calloc(1,sizeof(*st));
    if(!st) return NULL;
    st->r=r;
    if(!r->nodes) {
        if((r->flags&BW_RX_WORD) && !(r->flags&BW_RX_LINE) && r->len) {
            st->ring_bits=r->len+1;
            st->word_ring=calloc((st->ring_bits+7)/8,1);
            if(!st->word_ring) { free(st); return NULL; }
        }
    } else {
        size_t count=(size_t)r->used+1;
        st->cur=malloc(count*sizeof(*st->cur));
        st->nxt=malloc(count*sizeof(*st->nxt));
        st->pending=malloc(count*sizeof(*st->pending));
        st->seen=malloc(count*sizeof(*st->seen));
        st->next_seen=malloc(count*sizeof(*st->next_seen));
        if(!st->cur || !st->nxt || !st->pending || !st->seen || !st->next_seen) {
            bw_regex_stream_free(st); return NULL;
        }
    }
    bw_regex_stream_reset(st);
    return st;
}
void bw_regex_stream_reset(BwRegexStream *st) {
    st->matched=false;
    st->at_start=true;
    st->prev_word=false;
    st->pending_word=false;
    st->line_failed=false;
    st->k=0;
    st->byte_pos=0;
    st->active=0;
    st->tail_len=0;
    if(st->r->nodes) {
        size_t count=(size_t)st->r->used+1;
        st->step=0;
        for(size_t i=0;i<count;++i) { st->seen[i]=SIZE_MAX; st->next_seen[i]=SIZE_MAX; }
    }
}
void bw_regex_stream_free(BwRegexStream *st) {
    if(!st) return;
    free(st->word_ring);
    free(st->cur); free(st->nxt); free(st->pending);
    free(st->seen); free(st->next_seen);
    free(st);
}
static bool stream_literal_feed(BwRegexStream *st,const char *s,size_t n,bool is_end) {
    const BwRegex *r=st->r;
    size_t m=r->len;
    if(st->matched) return true;
    if(!m) {
        if(r->flags&BW_RX_LINE) {
            if(n) { st->at_start=false; st->line_failed=true; }
            if(is_end && !st->line_failed) st->matched=true;
            return st->matched;
        }
        if(!(r->flags&BW_RX_WORD)) { st->matched=true; return true; }
        for(size_t i=0;i<n;++i) {
            bool w=word((unsigned char)s[i]);
            if((st->at_start || !st->prev_word) && !w) { st->matched=true; return true; }
            st->at_start=false; st->prev_word=w;
        }
        if(is_end && (st->at_start || !st->prev_word)) st->matched=true;
        return st->matched;
    }
    if(r->flags&BW_RX_LINE) {
        for(size_t i=0;i<n && !st->line_failed;++i) {
            if(st->k>=m || (char)folded(r->flags,(unsigned char)s[i])!=r->bytes[st->k])
                st->line_failed=true;
            else ++st->k;
        }
        if(n) st->at_start=false;
        if(is_end && !st->line_failed && st->k==m) st->matched=true;
        return st->matched;
    }
    if(st->pending_word) {
        if(n) {
            st->pending_word=false;
            if(!word((unsigned char)s[0])) { st->matched=true; return true; }
        } else if(is_end) {
            st->pending_word=false; st->matched=true; return true;
        }
    }
    for(size_t i=0;i<n;++i) {
        if(!st->k && !(r->flags&(BW_RX_ICASE|BW_RX_WORD))) {
            const char *hit=memchr(s+i,r->bytes[0],n-i);
            if(!hit) {
                st->at_start=false; st->prev_word=word((unsigned char)s[n-1]);
                st->byte_pos+=n-i; break;
            }
            size_t skip=(size_t)(hit-(s+i));
            if(skip) {
                st->at_start=false; st->prev_word=word((unsigned char)s[i+skip-1]);
                st->byte_pos+=skip; i+=skip;
            }
        }
        unsigned char raw=(unsigned char)s[i];
        bool is_w=word(raw);
        if(st->word_ring) ring_set(st,st->byte_pos,is_w);
        char c=(char)folded(r->flags,raw);
        while(st->k && c!=r->bytes[st->k]) st->k=r->fail[st->k-1];
        if(c==r->bytes[st->k]) ++st->k;
        if(st->k==m) {
            bool left_ok=true;
            if(r->flags&BW_RX_WORD) {
                size_t start_pos=st->byte_pos+1-m;
                left_ok=!start_pos || !ring_get(st,start_pos-1);
            }
            if(left_ok) {
                if(!(r->flags&BW_RX_WORD)) { st->matched=true; return true; }
                if(i+1<n) {
                    if(!word((unsigned char)s[i+1])) { st->matched=true; return true; }
                } else if(is_end) {
                    st->matched=true; return true;
                } else st->pending_word=true;
            }
            st->k=m==1?0:r->fail[m-1];
        }
        st->at_start=false; st->prev_word=is_w; ++st->byte_pos;
    }
    return st->matched;
}
static void stream_push(BwRegexStream *st,size_t *top,size_t mark,int pc) {
    if(st->seen[pc]!=mark) { st->seen[pc]=mark; st->pending[(*top)++]=pc; }
}
static bool stream_nfa_step(BwRegexStream *st,const char *ch,size_t width,uint32_t cp,bool at_eol) {
    const BwRegex *r=st->r;
    bool nc=(r->flags&BW_RX_ICASE)!=0;
    size_t mark=st->step++;
    if(st->step==SIZE_MAX) {
        size_t count=(size_t)r->used+1;
        for(size_t i=0;i<count;++i) { st->seen[i]=SIZE_MAX; st->next_seen[i]=SIZE_MAX; }
        st->step=1; mark=0;
    }
    bool left_ok=st->at_start || (!(r->flags&BW_RX_LINE) && (!(r->flags&BW_RX_WORD) || !st->prev_word));
    size_t top=0,out=0;
    for(size_t i=0;i<st->active;++i) stream_push(st,&top,mark,st->cur[i]);
    if(left_ok) stream_push(st,&top,mark,r->entry);
    while(top) {
        int pc=st->pending[--top];
        if(!pc) {
            bool right_ok=at_eol || (!(r->flags&BW_RX_LINE) && (!(r->flags&BW_RX_WORD) || !word((unsigned char)ch[0])));
            if(right_ok) { st->matched=true; return true; }
            continue;
        }
        Inst op=r->code[pc];
        if(op.node<0) {
            stream_push(st,&top,mark,op.next);
            stream_push(st,&top,mark,op.other);
            continue;
        }
        const Node *a=&r->nodes[op.node];
        if(a->k==BOL && !st->at_start) continue;
        if(a->k==EOL && !at_eol) continue;
        if(a->k!=CHAR && a->k!=CLASS && a->k!=DOT) {
            stream_push(st,&top,mark,op.next);
            continue;
        }
        if(at_eol) continue;
        bool ok=true;
        if(a->k==CLASS) (void)bw_class_match(r->bytes+a->pos,a->n,cp,nc,false,&ok);
        if(a->k==CHAR) {
            ok=width==a->n;
            for(size_t j=0;ok && j<width;++j)
                ok=folded(r->flags,(unsigned char)ch[j])==
                   folded(r->flags,(unsigned char)r->bytes[a->pos+j]);
        }
        if(ok && st->next_seen[op.next]!=mark) {
            st->next_seen[op.next]=mark;
            st->nxt[out++]=op.next;
        }
    }
    if(!at_eol) {
        int *tmp=st->cur; st->cur=st->nxt; st->nxt=tmp;
        st->active=out;
        st->at_start=false;
        st->prev_word=word((unsigned char)ch[width-1]);
    }
    return false;
}
BwRegexStatus bw_regex_stream_feed(BwRegexStream *st,const char *s,size_t n,bool is_end) {
    if(st->matched) return BW_REGEX_MATCH;
    if(!st->r->nodes) return stream_literal_feed(st,s,n,is_end)?BW_REGEX_MATCH:BW_REGEX_NOMATCH;
    size_t pos=0;
    if(st->tail_len) {
        unsigned char buf[8];
        memcpy(buf,st->tail,st->tail_len);
        size_t take=n<4?n:4;
        if(take) memcpy(buf+st->tail_len,s,take);
        size_t total=st->tail_len+take,used=0;
        while(used<st->tail_len) {
            if(!is_end && total-used<4 && (unsigned char)buf[used]>=0x80u) break;
            uint32_t cp=0;
            size_t w=bw_utf8_decode((const char *)buf+used,total-used,&cp);
            if(stream_nfa_step(st,(const char *)buf+used,w,cp,false)) return BW_REGEX_MATCH;
            used+=w;
        }
        if(used<st->tail_len) {
            memmove(st->tail,buf+used,total-used);
            st->tail_len=total-used;
            return BW_REGEX_NOMATCH;
        }
        pos=used-st->tail_len;
        st->tail_len=0;
    }
    while(pos<n) {
        if(!is_end && n-pos<4 && (unsigned char)s[pos]>=0x80u) {
            st->tail_len=n-pos;
            memcpy(st->tail,s+pos,st->tail_len);
            return BW_REGEX_NOMATCH;
        }
        uint32_t cp=0;
        size_t w=bw_utf8_decode(s+pos,n-pos,&cp);
        if(stream_nfa_step(st,s+pos,w,cp,false)) return BW_REGEX_MATCH;
        pos+=w;
    }
    if(is_end && stream_nfa_step(st,NULL,0,0,true)) return BW_REGEX_MATCH;
    return st->matched?BW_REGEX_MATCH:BW_REGEX_NOMATCH;
}
BwRegexStatus bw_regex_ere_match_from(const char *p,size_t pn,const char *s,size_t sn,size_t start,bool nc,BwRegexGroup *g,size_t cap,size_t *gc) {
    if(gc) *gc=0;
    BwRegexError e;
    BwRegex *r=bw_regex_compile(p,pn,nc?BW_RX_ICASE:0,&e);
    if(!r) {
        if(g) memset(g,0,cap*sizeof(*g));
        return e==BW_RX_NOMEM?BW_REGEX_ERR_NOMEM:e==BW_RX_BACKREF?BW_REGEX_ERR_UNSUPPORTED:
               e==BW_RX_COMPILE_LIMIT?BW_REGEX_ERR_LIMIT:BW_REGEX_ERR_SYNTAX;
    }
    BwRegexScratch w={0};
    BwRegexStatus st=bw_regex_exec(r,&w,s,sn,start,g,cap,NULL);
    if(gc && st==BW_REGEX_MATCH) *gc=bw_regex_groups(r)+1;
    bw_regex_scratch_destroy(&w); bw_regex_free(r);
    return st;
}
BwRegexStatus bw_regex_ere_match(const char *p,size_t pn,const char *s,size_t sn,bool nc,BwRegexGroup *g,size_t cap,size_t *gc) {
    return bw_regex_ere_match_from(p,pn,s,sn,0,nc,g,cap,gc);
}
