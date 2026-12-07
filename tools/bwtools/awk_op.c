#include "tools.h"
#include "base/bw_arena.h"
#include "base/bw_map.h"
#include "base/bw_utf8.h"
#include "expand/bw_regex.h"
#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>

enum {
    A_ID=256,A_NUM,A_STR,A_RE,A_EQ,A_NE,A_LE,A_GE,A_NMATCH,A_AND,A_OR,
    A_INC,A_DEC,A_ADD,A_SUB,A_MUL,A_DIV,A_APPEND,A_CONCAT,A_IN,A_CALL,A_INDEX,A_FIELD,
    A_BLOCK,A_PRINT,A_PRINTF,A_IF,A_WHILE,A_FOR,A_FOREACH,A_BREAK,A_CONTINUE,A_NEXT,
    A_EXIT,A_DELETE,A_EXPR,A_BEGIN,A_END
};
typedef struct Node Node;
struct Node {
    int op;
    const char *s;
    double number;
    Node *a,*b,*c,*d,*next;
};
typedef struct Rule Rule;
struct Rule {
    int phase;
    bool active;
    Node *start,*end,*body;
    Rule *next;
};
typedef struct {
    const char *s;
    double number;
    bool numeric;
} Value;
typedef struct Var Var;
struct Var {
    char *name,*key,*value;
    double number;
    bool numeric;
    Var *next,*prev;
};
typedef struct Redirect Redirect;
struct Redirect {
    char *name;
    BwFd *fd;
    Redirect *next;
};
typedef struct {
    Tool *tool;
    BwArena syntax,temp;
    jmp_buf *fail;
    const char *p,*lexeme;
    double number;
    int token,depth,exit_code;
    size_t nodes,steps,temp_bytes,var_bytes,var_count;
    bool print_mode;
    Var *vars;
    BwMap *variables;
    Rule *rules;
    Redirect *redirects;
    BwFd *input;
    BwStrBuf program,line;
    Value fields[4097];
    size_t nf;
} Awk;

static void awk_fail(Awk *a,const char *message)
{
    diagnostic(a->tool,NULL,message,0);
    longjmp(*a->fail,1);
}

static void *allocate(Awk *a,BwArena *arena,size_t bytes,size_t align)
{
    if (arena==&a->temp) {
        if (bytes>64*1024*1024-a->temp_bytes) awk_fail(a,"awk memory limit exceeded");
        a->temp_bytes+=bytes;
    }
    void *p=bw_arena_alloc(arena,bytes,align);
    if (!p) awk_fail(a,"memory exhausted");
    return p;
}

static char *copy_text(Awk *a,BwArena *arena,const char *s,size_t n)
{
    if (n>1024*1024) awk_fail(a,"awk string too long");
    char *p=allocate(a,arena,n+1,1);
    memcpy(p,s,n); p[n]=0;
    return p;
}

static void step(Awk *a)
{
    if (++a->steps>1000000) awk_fail(a,"awk execution limit exceeded");
}
static void enter(Awk *a)
{
    if (++a->depth>128) awk_fail(a,"awk nesting limit exceeded");
}
static void leave(Awk *a) { --a->depth; }

/* 代码字符串与命令行赋值共享常用 AWK 转义。 */
static const char *escaped_text(Awk *a,BwArena *arena,const char *start,size_t n)
{
    char *s=copy_text(a,arena,start,n),*w=s;
    const char *end=start+n;
    for (const char *r=start;r<end;++r) {
        char c=*r;
        if (c=='\\' && r+1<end) {
            c=*++r;
            switch (c) {
                case 'n': c='\n'; break;
                case 't': c='\t'; break;
                case 'r': c='\r'; break;
                case 'b': c='\b'; break;
                case 'f': c='\f'; break;
                case 'v': c='\v'; break;
                case 'a': c='\a'; break;
                default:
                    if (c>='0' && c<='7') {
                        unsigned value=(unsigned)(c-'0');
                        for (int i=0;i<2 && r+1<end && r[1]>='0' && r[1]<='7';++i)
                            value=value*8+(unsigned)(*++r-'0');
                        if (!value || value>255) awk_fail(a,"invalid awk byte escape");
                        c=(char)value;
                    }
                    break;
            }
        }
        *w++=c;
    }
    *w=0;
    return s;
}

static void lex(Awk *a)
{
    const char *p=a->p;
    while (*p==' ' || *p=='\t' || *p=='\r' || (*p=='\\' && p[1]=='\n'))
        p+=*p=='\\' ? 2 : 1;
    if (*p=='#') while (*p && *p!='\n') ++p;
    a->lexeme=NULL;
    a->token=(unsigned char)*p;
    if (!*p) { a->p=p; return; }
    if (isalpha((unsigned char)*p) || *p=='_') {
        const char *start=p++;
        while (isalnum((unsigned char)*p) || *p=='_') ++p;
        a->lexeme=copy_text(a,&a->syntax,start,(size_t)(p-start));
        a->token=A_ID;
        if (!strcmp(a->lexeme,"in")) a->token=A_IN;
    } else if (isdigit((unsigned char)*p) || (*p=='.' && isdigit((unsigned char)p[1]))) {
        char *end=NULL;
        a->number=strtod(p,&end); p=end;
        a->token=A_NUM;
        if (!isfinite(a->number)) awk_fail(a,"invalid awk number");
    } else if (*p=='"') {
        const char *start=++p;
        while (*p && *p!='"' && *p!='\n') {
            if (*p=='\\' && p[1]) ++p;
            ++p;
        }
        if (*p!='"') awk_fail(a,"unterminated awk string");
        a->lexeme=escaped_text(a,&a->syntax,start,(size_t)(p-start));
        a->token=A_STR; ++p;
    } else {
        static const struct { const char *s; int token; } ops[]={
            {"==",A_EQ},{"!=",A_NE},{"<=",A_LE},{">=",A_GE},{"!~",A_NMATCH},
            {"&&",A_AND},{"||",A_OR},{"++",A_INC},{"--",A_DEC},{"+=",A_ADD},
            {"-=",A_SUB},{"*=",A_MUL},{"/=",A_DIV},{">>",A_APPEND}
        };
        bool found=false;
        for (size_t i=0;i<sizeof(ops)/sizeof(ops[0]);++i) {
            if (p[0]==ops[i].s[0] && p[1]==ops[i].s[1]) {
                a->token=ops[i].token; p+=2; found=true; break;
            }
        }
        if (!found) ++p;
    }
    a->p=p;
}
static bool take(Awk *a,int token)
{
    if (a->token!=token) return false;
    lex(a); return true;
}
static bool word(Awk *a,const char *s)
{
    return a->token==A_ID && !strcmp(a->lexeme,s);
}
static bool take_word(Awk *a,const char *s)
{
    if (!word(a,s)) return false;
    lex(a); return true;
}
static void require(Awk *a,int token)
{
    if (!take(a,token)) awk_fail(a,"invalid awk syntax");
}
static void newlines(Awk *a) { while (take(a,'\n')) {} }
static void separators(Awk *a) { while (take(a,'\n') || take(a,';')) {} }
static Node *node(Awk *a,int op,Node *left,Node *right)
{
    if (++a->nodes>16384) awk_fail(a,"awk program too large");
    Node *n=allocate(a,&a->syntax,sizeof(*n),_Alignof(Node));
    *n=(Node){0}; n->op=op; n->a=left; n->b=right; return n;
}
static Node *expr(Awk *a,int min);
static Node *arguments(Awk *a,int end)
{
    Node *first=NULL,**tail=&first;
    if (a->token==end) return NULL;
    do {
        newlines(a);
        *tail=expr(a,1);
        tail=&(*tail)->next;
    } while (take(a,','));
    return first;
}
static Node *primary(Awk *a)
{
    int op=a->token;
    Node *n=NULL;
    if (op==A_NUM || op==A_STR || op==A_ID) {
        n=node(a,op,NULL,NULL);
        n->s=a->lexeme; n->number=a->number;
        lex(a);
        if (op==A_ID && take(a,'(')) {
            bool old=a->print_mode; a->print_mode=false;
            n->op=A_CALL; n->a=arguments(a,')'); require(a,')');
            a->print_mode=old;
        } else if (op==A_ID && take(a,'[')) {
            bool old=a->print_mode; a->print_mode=false;
            n->op=A_INDEX; n->a=expr(a,1); require(a,']');
            a->print_mode=old;
        }
    } else if (op=='/' || op==A_DIV) {
        const char *start=a->p-(op==A_DIV?1:0),*p=start;
        while (*p && *p!='/' && *p!='\n') {
            if (*p=='\\' && p[1]) ++p;
            ++p;
        }
        if (*p!='/') awk_fail(a,"unterminated awk regular expression");
        n=node(a,A_RE,NULL,NULL); n->s=copy_text(a,&a->syntax,start,(size_t)(p-start));
        a->p=p+1; lex(a);
    } else if (take(a,'(')) {
        bool old=a->print_mode; a->print_mode=false;
        n=expr(a,1); require(a,')'); a->print_mode=old;
    } else if (op=='$' || op=='!' || op=='+' || op=='-' || op==A_INC || op==A_DEC) {
        lex(a); n=node(a,op=='$'?A_FIELD:op,expr(a,op=='$'?12:11),NULL);
    } else awk_fail(a,"expected awk expression");
    return n;
}
static int precedence(int op)
{
    switch (op) {
        case '=': case A_ADD: case A_SUB: case A_MUL: case A_DIV: return 1;
        case '?': return 2;
        case A_OR: return 3;
        case A_AND: return 4;
        case A_IN: return 5;
        case '~': case A_NMATCH: return 6;
        case A_EQ: case A_NE: case '<': case '>': case A_LE: case A_GE: return 7;
        case A_CONCAT: return 8;
        case '+': case '-': return 9;
        case '*': case '/': case '%': return 10;
        default: return 0;
    }
}
static bool concat_start(int op)
{
    return op==A_ID || op==A_NUM || op==A_STR || op=='$' || op=='(';
}
static Node *expr_tail(Awk *a,Node *n,int min)
{
    while (min<12 && (a->token==A_INC || a->token==A_DEC)) {
        Node *post=node(a,a->token,n,NULL); post->number=1; n=post; lex(a);
    }
    for (;;) {
        int op=a->token;
        if (a->print_mode && (op=='>' || op==A_APPEND)) break;
        bool implicit=concat_start(op);
        if (implicit) op=A_CONCAT;
        int prec=precedence(op);
        if (prec<min) break;
        if (!implicit) lex(a);
        if (op=='?') {
            Node *cond=node(a,op,n,expr(a,1));
            require(a,':'); cond->c=expr(a,prec); n=cond;
        } else {
            if (op==A_AND || op==A_OR) newlines(a);
            n=node(a,op,n,expr(a,prec+(prec!=1)));
        }
    }
    return n;
}
static Node *expr(Awk *a,int min)
{
    enter(a);
    Node *n=expr_tail(a,primary(a),min);
    leave(a);
    return n;
}
static Node *statement(Awk *a);
static Node *block(Awk *a)
{
    require(a,'{');
    Node *b=node(a,A_BLOCK,NULL,NULL),**tail=&b->a;
    separators(a);
    while (a->token!='}') {
        if (!a->token) awk_fail(a,"unterminated awk block");
        *tail=statement(a); tail=&(*tail)->next;
        separators(a);
    }
    lex(a); return b;
}
static Node *condition(Awk *a)
{
    require(a,'('); Node *n=expr(a,1); require(a,')'); newlines(a); return n;
}
static bool statement_end(int t) { return t==0 || t=='}' || t==';' || t=='\n'; }

static Node *statement(Awk *a)
{
    enter(a);
    Node *n=NULL;
    if (a->token=='{') n=block(a);
    else if (a->token==';') n=node(a,A_BLOCK,NULL,NULL);
    else if (take_word(a,"if")) {
        n=node(a,A_IF,condition(a),NULL); n->b=statement(a);
        if (a->token==';' || a->token=='\n') {
            /* 预读 else，若没有 else 则保留语句分隔符。 */
            const char *p=a->p; int tok=a->token;
            const char *s=a->lexeme; double num=a->number;
            separators(a);
            if (!word(a,"else")) { a->p=p; a->token=tok; a->lexeme=s; a->number=num; }
        }
        if (take_word(a,"else")) { newlines(a); n->c=statement(a); }
    } else if (take_word(a,"while")) {
        n=node(a,A_WHILE,condition(a),NULL); n->b=statement(a);
    } else if (take_word(a,"for")) {
        require(a,'(');
        Node *init=a->token==';'?NULL:expr(a,1);
        if (init && init->op==A_IN && a->token==')') {
            n=node(a,A_FOREACH,init->a,init->b); require(a,')');
            newlines(a); n->c=statement(a);
        } else {
            n=node(a,A_FOR,init,NULL); require(a,';');
            if (a->token!=';') n->b=expr(a,1);
            require(a,';');
            if (a->token!=')') n->c=expr(a,1);
            require(a,')'); newlines(a); n->d=statement(a);
        }
    } else if (take_word(a,"break")) n=node(a,A_BREAK,NULL,NULL);
    else if (take_word(a,"continue")) n=node(a,A_CONTINUE,NULL,NULL);
    else if (take_word(a,"next")) n=node(a,A_NEXT,NULL,NULL);
    else if (take_word(a,"exit")) n=node(a,A_EXIT,statement_end(a->token)?NULL:expr(a,1),NULL);
    else if (take_word(a,"delete")) n=node(a,A_DELETE,expr(a,1),NULL);
    else if (word(a,"print") || word(a,"printf")) {
        n=node(a,word(a,"print")?A_PRINT:A_PRINTF,NULL,NULL); lex(a);
        a->print_mode=true;
        if (!statement_end(a->token) && a->token!='>' && a->token!=A_APPEND) {
            if (take(a,'(')) {
                a->print_mode=false; n->a=arguments(a,')'); require(a,')'); a->print_mode=true;
                if (n->a && !n->a->next) n->a=expr_tail(a,n->a,1);
                Node *last=n->a;
                if (last) {
                    while (last->next) last=last->next;
                    if (take(a,',')) last->next=arguments(a,0);
                }
            } else n->a=arguments(a,0);
        }
        a->print_mode=false;
        if (a->token=='>' || a->token==A_APPEND) { n->number=a->token; lex(a); n->b=expr(a,1); }
    } else n=node(a,A_EXPR,expr(a,1),NULL);
    leave(a); return n;
}
static void parse(Awk *a,const char *program)
{
    a->p=program; lex(a); separators(a);
    Rule **tail=&a->rules;
    while (a->token) {
        Rule *r=allocate(a,&a->syntax,sizeof(*r),_Alignof(Rule));
        *r=(Rule){0}; *tail=r; tail=&r->next;
        if (take_word(a,"BEGIN")) r->phase=A_BEGIN;
        else if (take_word(a,"END")) r->phase=A_END;
        else if (a->token!='{') {
            r->start=expr(a,1);
            if (take(a,',')) r->end=expr(a,1);
        }
        if (a->token=='{') r->body=block(a);
        else if (r->phase) awk_fail(a,"expected awk action");
        else if (!statement_end(a->token)) awk_fail(a,"invalid awk rule");
        else r->body=node(a,A_PRINT,NULL,NULL);
        separators(a);
    }
}

static Value string_value(const char *s,bool convert)
{
    Value v={s,0,false};
    if (convert && *s) {
        char *end=NULL;
        double n=strtod(s,&end);
        if (end!=s && isfinite(n)) {
            while (isspace((unsigned char)*end)) ++end;
            if (!*end) { v.numeric=true; v.number=n; }
        }
    }
    return v;
}
static Value number_value(double n)
{
    Value v={NULL,n,true}; return v;
}
static Value get_var(Awk *a,const char *name,const char *key);
static const char *numeric_text(Awk *a,Value v,const char *format_name)
{
    if (v.s) return v.s;
    const char *fmt="%.0f";
    if (!isfinite(v.number) || trunc(v.number)!=v.number) {
        Value setting=get_var(a,format_name,NULL);
        fmt=setting.s?setting.s:"%.6g";
        /* 只接受单个有界浮点转换，避免不匹配的可变参数。 */
        const char *p=fmt;
        if (*p++!='%') awk_fail(a,"invalid awk numeric format");
        while (*p && strchr("-+ #0",*p)) ++p;
        unsigned width=0,precision=0;
        while (isdigit((unsigned char)*p)) {
            width=width*10+(unsigned)(*p++-'0');
            if (width>10000) awk_fail(a,"awk format width limit exceeded");
        }
        if (*p=='.') {
            ++p;
            while (isdigit((unsigned char)*p)) {
                precision=precision*10+(unsigned)(*p++-'0');
                if (precision>10000) awk_fail(a,"awk format precision limit exceeded");
            }
        }
        if (!*p || !strchr("eEfFgG",*p) || p[1]) awk_fail(a,"invalid awk numeric format");
    }
    double n=v.number==0?0:v.number;
    int size=snprintf(NULL,0,fmt,n);
    if (size<0 || size>21000) awk_fail(a,"awk numeric formatting failed");
    char *buf=allocate(a,&a->temp,(size_t)size+1,1);
    if (snprintf(buf,(size_t)size+1,fmt,n)!=size) awk_fail(a,"awk numeric formatting failed");
    return buf;
}
static const char *str(Awk *a,Value v)
{
    return numeric_text(a,v,"CONVFMT");
}
static double num(Value v) { return v.numeric ? v.number : v.s ? strtod(v.s,NULL) : 0; }
static bool truth(Value v) { return v.numeric ? v.number!=0 : v.s && *v.s; }
/* 标量和数组元素采用不同长度的键，数组名后嵌入 NUL，避免分隔符碰撞。 */
static const char *map_key(Awk *a,const char *name,const char *key,size_t *len,char small[256])
{
    size_t nl=strlen(name);
    *len=nl;
    if (!key) return name;
    size_t kl=strlen(key);
    *len=nl+1+kl;
    char *p=*len<=256?small:allocate(a,&a->temp,*len,1);
    memcpy(p,name,nl+1); memcpy(p+nl+1,key,kl);
    return p;
}
static Var *find_var(Awk *a,const char *name,const char *key)
{
    char small[256];
    size_t len=0;
    const char *p=map_key(a,name,key,&len,small);
    return bw_map_get(a->variables,p,len);
}
static char *heap_text(Awk *a,const char *s)
{
    size_t n=strlen(s)+1;
    if (n>64*1024*1024-a->var_bytes) awk_fail(a,"awk variable memory limit exceeded");
    char *p=malloc(n);
    if (!p) awk_fail(a,"memory exhausted");
    memcpy(p,s,n); a->var_bytes+=n; return p;
}
static Value get_var(Awk *a,const char *name,const char *key)
{
    Var *v=find_var(a,name,key);
    if (!v) return (Value){"",0,true};
    return (Value){v->value?copy_text(a,&a->temp,v->value,strlen(v->value)):NULL,v->number,v->numeric};
}
static void set_var(Awk *a,const char *name,const char *key,Value value)
{
    Var *v=find_var(a,name,key);
    if (!v) {
        if (++a->var_count>65536) awk_fail(a,"awk variable count limit exceeded");
        v=calloc(1,sizeof(*v));
        if (!v) awk_fail(a,"memory exhausted");
        v->next=a->vars;
        if (a->vars) a->vars->prev=v;
        a->vars=v;
        v->name=heap_text(a,name);
        if (key) v->key=heap_text(a,key);
        char small[256];
        size_t len=0;
        const char *p=map_key(a,name,key,&len,small);
        if (!bw_map_set(a->variables,p,len,v)) awk_fail(a,"memory exhausted");
    }
    if (v->value) { a->var_bytes-=strlen(v->value)+1; free(v->value); v->value=NULL; }
    if (value.s) v->value=heap_text(a,value.s);
    v->number=value.number; v->numeric=value.numeric;
}
static void remove_var(Awk *a,Var *v)
{
    char small[256];
    size_t len=0;
    const char *p=map_key(a,v->name,v->key,&len,small);
    (void)bw_map_delete(a->variables,p,len);
    if (v->prev) v->prev->next=v->next;
    else a->vars=v->next;
    if (v->next) v->next->prev=v->prev;
    a->var_bytes-=strlen(v->name)+strlen(v->key)+2+(v->value?strlen(v->value)+1:0);
    free(v->name); free(v->key); free(v->value); free(v); --a->var_count;
}
static void delete_var(Awk *a,const char *name,const char *key)
{
    if (key) {
        Var *v=find_var(a,name,key);
        if (v) remove_var(a,v);
    } else {
        for (Var *v=a->vars,*next=NULL;v;v=next) {
            next=v->next;
            if (v->key && !strcmp(v->name,name)) remove_var(a,v);
        }
    }
}
static bool regex_from(Awk *a,const char *pattern,const char *text,size_t len,size_t pos,BwRegexGroup *group)
{
    BwRegexGroup g={0};
    BwRegexStatus status=bw_regex_ere_match_from(pattern,strlen(pattern),text,len,pos,false,&g,1,NULL);
    if (status!=BW_REGEX_MATCH && status!=BW_REGEX_NOMATCH) awk_fail(a,"invalid or too complex awk regular expression");
    if (group) *group=g;
    return status==BW_REGEX_MATCH;
}
static bool regex(Awk *a,const char *pattern,const char *text,BwRegexGroup *group)
{
    return regex_from(a,pattern,text,strlen(text),0,group);
}
typedef struct { const char *p,*end; bool done; } Split;
static bool split_next(Awk *a,Split *s,const char *fs,Value *out)
{
    if (s->done) return false;
    const char *start=s->p,*end=s->end,*stop=end,*next=end;
    if (!strcmp(fs," ")) {
        while (start<end && isspace((unsigned char)*start)) ++start;
        if (start==end) { s->done=true; return false; }
        stop=start;
        while (stop<end && !isspace((unsigned char)*stop)) ++stop;
        next=stop;
        if (stop==end) s->done=true;
    } else if (!*fs) {
        if (start==end) { s->done=true; return false; }
        stop=next=start+1; s->done=next==end;
    } else if (!fs[1]) {
        const char *p=strchr(start,*fs);
        if (p) { stop=p; next=p+1; } else s->done=true;
    } else {
        BwRegexGroup g={0};
        const char *scan=start;
        while (scan<end && regex(a,fs,scan,&g)) {
            if (g.end>g.start) { stop=scan+g.start; next=scan+g.end; break; }
            if (scan+g.end>=end) break;
            scan+=g.end+1;
        }
        if (stop==end) s->done=true;
    }
    s->p=next;
    *out=string_value(copy_text(a,&a->temp,start,(size_t)(stop-start)),true);
    return true;
}
static void fields(Awk *a,Value record)
{
    const char *s=str(a,record),*fs=str(a,get_var(a,"FS",NULL));
    a->fields[0]=record; a->nf=0;
    Split split={s,s+strlen(s),!*s};
    Value v;
    while (split_next(a,&split,fs,&v)) {
        if (a->nf==4096) awk_fail(a,"awk field limit exceeded");
        a->fields[++a->nf]=v;
    }
    set_var(a,"NF",NULL,number_value((double)a->nf));
}
static const char *concat(Awk *a,const char *x,const char *y)
{
    size_t l=strlen(x),r=strlen(y);
    if (l+r>1024*1024) awk_fail(a,"awk string too long");
    char *p=allocate(a,&a->temp,l+r+1,1);
    memcpy(p,x,l); memcpy(p+l,y,r+1); return p;
}
typedef struct { char *text; size_t length,capacity; } Text;
static void append_text(Awk *a,Text *t,const char *s,size_t n)
{
    if (n>1024*1024-t->length) awk_fail(a,"awk string too long");
    size_t need=t->length+n+1;
    if (need>t->capacity) {
        size_t cap=t->capacity?t->capacity*2:64;
        if (cap<need) cap=need;
        char *p=allocate(a,&a->temp,cap,1);
        if (t->text) memcpy(p,t->text,t->length);
        t->text=p; t->capacity=cap;
    }
    memcpy(t->text+t->length,s,n);
    t->length+=n; t->text[t->length]=0;
}
static const char *text_result(const Text *t) { return t->text?t->text:""; }
static void append_string(Awk *a,Text *t,const char *s) { append_text(a,t,s,strlen(s)); }

static size_t field_index(Awk *a,Value value)
{
    double n=num(value);
    if (!isfinite(n) || n<0 || n>4096) awk_fail(a,"invalid awk field index");
    return (size_t)n;
}
static void rebuild(Awk *a)
{
    Text result={0};
    const char *ofs=str(a,get_var(a,"OFS",NULL));
    for (size_t i=1;i<=a->nf;++i) {
        if (i>1) append_string(a,&result,ofs);
        append_string(a,&result,str(a,a->fields[i]));
    }
    a->fields[0]=string_value(text_result(&result),true);
    set_var(a,"NF",NULL,number_value((double)a->nf));
}
static Value eval(Awk *a,Node *n);
typedef struct { const char *name,*key; size_t field; bool is_field; } Lvalue;
static Lvalue lvalue(Awk *a,Node *n)
{
    if (!n) awk_fail(a,"expected awk variable");
    if (n->op==A_ID) return (Lvalue){n->s,NULL,0,false};
    if (n->op==A_INDEX) return (Lvalue){n->s,str(a,eval(a,n->a)),0,false};
    if (n->op==A_FIELD) return (Lvalue){NULL,NULL,field_index(a,eval(a,n->a)),true};
    awk_fail(a,"expected awk variable");
    return (Lvalue){0};
}
static Value load(Awk *a,Lvalue l)
{
    if (l.is_field) return l.field<=a->nf?a->fields[l.field]:(Value){"",0,true};
    if (l.key && !find_var(a,l.name,l.key)) set_var(a,l.name,l.key,(Value){"",0,true});
    return get_var(a,l.name,l.key);
}
static void store(Awk *a,Lvalue l,Value v)
{
    if (l.is_field) {
        if (!l.field) { fields(a,v); return; }
        while (a->nf<l.field) a->fields[++a->nf]=(Value){"",0,true};
        a->fields[l.field]=v; rebuild(a);
    } else {
        if (!l.key && !strcmp(l.name,"NF")) {
            size_t count=field_index(a,v);
            while (a->nf<count) a->fields[++a->nf]=(Value){"",0,true};
            a->nf=count; rebuild(a);
        } else set_var(a,l.name,l.key,v);
    }
}
static const char *format_values(Awk *a,Node *args)
{
    if (!args) awk_fail(a,"missing awk printf format");
    const char *fmt=str(a,eval(a,args)); args=args->next;
    Text result={0};
    const char *p=fmt;
    while (*p) {
        const char *start=p;
        while (*p && *p!='%') ++p;
        if (p>start) append_text(a,&result,start,(size_t)(p-start));
        if (!*p) break;
        start=p++;
        if (*p=='%') { append_text(a,&result,"%",1); ++p; continue; }
        while (*p && strchr("-+ #0",*p)) ++p;
        const char *flags_end=p;
        unsigned width=0,precision=0;
        bool has_precision=false;
        while (isdigit((unsigned char)*p)) {
            width=width*10+(unsigned)(*p++-'0');
            if (width>10000) awk_fail(a,"awk format width limit exceeded");
        }
        if (*p=='.') {
            has_precision=true;
            ++p;
            while (isdigit((unsigned char)*p)) {
                precision=precision*10+(unsigned)(*p++-'0');
                if (precision>10000) awk_fail(a,"awk format precision limit exceeded");
            }
        }
        if (!*p || !strchr("scdiouxXeEfFgG",*p) || !args || p-start>=30)
            awk_fail(a,"invalid awk printf format");
        char conversion=*p++;
        const char *allowed=conversion=='s' || conversion=='c'?"-":
            strchr("di",conversion)?"-+ 0":conversion=='u'?"-0":
            strchr("oxX",conversion)?"-#0":"-+ #0";
        for (const char *q=start+1;q<flags_end;++q)
            if (!strchr(allowed,*q)) awk_fail(a,"invalid awk printf flags");
        if (conversion=='c' && has_precision) awk_fail(a,"invalid awk printf precision");
        char spec[32];
        size_t cap=(size_t)width+precision+512;
        char *buf=allocate(a,&a->temp,cap,1);
        memcpy(spec,start,(size_t)(p-start)); spec[p-start]=0;
        Value v=eval(a,args); args=args->next;
        double x=num(v);
        int count=0;
        if (conversion=='s') {
            const char *s=str(a,v);
            size_t str_cap=strlen(s)+10002;
            char *b=allocate(a,&a->temp,str_cap,1);
            count=snprintf(b,str_cap,spec,s);
            if (count<0 || (size_t)count>=str_cap) awk_fail(a,"awk printf failed");
            append_text(a,&result,b,(size_t)count); continue;
        }
        if (strchr("cdiouxX",conversion)) {
            if (!isfinite(x) || x < -2147483648.0 || x > 4294967295.0) awk_fail(a,"awk integer formatting overflow");
            if (conversion=='c') count=snprintf(buf,cap,spec,v.numeric?(int)fmod(x,256):(unsigned char)*str(a,v));
            else if (conversion=='d' || conversion=='i') {
                if (x>2147483647.0) awk_fail(a,"awk integer formatting overflow");
                count=snprintf(buf,cap,spec,(int)x);
            } else count=snprintf(buf,cap,spec,(unsigned int)(int64_t)x);
        } else count=snprintf(buf,cap,spec,x);
        if (count<0 || (size_t)count>=cap) awk_fail(a,"awk printf failed");
        if (memchr(buf,0,(size_t)count)) awk_fail(a,"NUL in awk formatted value");
        append_text(a,&result,buf,(size_t)count);
    }
    return text_result(&result);
}
static Node *arg_at(Node *n,size_t i) { while (n && i--) n=n->next; return n; }
static Value arg_value(Awk *a,Node *n,size_t i) { Node *p=arg_at(n,i); if (!p) awk_fail(a,"missing awk function argument"); return eval(a,p); }
static const char *pattern_value(Awk *a,Node *n)
{
    if (!n) awk_fail(a,"missing awk regular expression");
    return n->op==A_RE?n->s:str(a,eval(a,n));
}
static Value call(Awk *a,Node *n)
{
    const char *name=n->s;
    Node *args=n->a;
    if (!strcmp(name,"sprintf")) return string_value(format_values(a,args),false);
    if (!strcmp(name,"length")) return number_value((double)strlen(str(a,args?eval(a,args):a->fields[0])));
    if (!strcmp(name,"int")) return number_value(trunc(num(arg_value(a,args,0))));
    if (!strcmp(name,"tolower") || !strcmp(name,"toupper")) {
        const char *s=str(a,arg_value(a,args,0));
        char *p=copy_text(a,&a->temp,s,strlen(s));
        for (char *q=p;*q;++q) *q=(char)(name[2]=='l'?tolower((unsigned char)*q):toupper((unsigned char)*q));
        return string_value(p,false);
    }
    if (!strcmp(name,"substr")) {
        const char *s=str(a,arg_value(a,args,0));
        double first=num(arg_value(a,args,1))-1;
        if (!isfinite(first)) awk_fail(a,"invalid awk substring");
        size_t len=strlen(s),start=first<0?0:first>(double)len?len:(size_t)first;
        double count=arg_at(args,2)?num(arg_value(a,args,2)):(double)(len-start);
        if (!isfinite(count)) awk_fail(a,"invalid awk substring");
        size_t size=count<0?0:count>(double)(len-start)?len-start:(size_t)count;
        return string_value(copy_text(a,&a->temp,s+start,size),false);
    }
    if (!strcmp(name,"index")) {
        const char *s=str(a,arg_value(a,args,0)),*needle=str(a,arg_value(a,args,1));
        const char *p=strstr(s,needle);
        return number_value(p?(double)(p-s+1):0);
    }
    if (!strcmp(name,"split")) {
        const char *s=str(a,arg_value(a,args,0));
        Node *arr=arg_at(args,1);
        if (!arr || arr->op!=A_ID) awk_fail(a,"expected awk array");
        const char *fs=arg_at(args,2)?pattern_value(a,arg_at(args,2)):str(a,get_var(a,"FS",NULL));
        delete_var(a,arr->s,NULL);
        Split split={s,s+strlen(s),!*s}; Value v; size_t count=0;
        while (split_next(a,&split,fs,&v)) {
            step(a);
            set_var(a,arr->s,str(a,number_value((double)++count)),v);
        }
        return number_value((double)count);
    }
    if (!strcmp(name,"sub") || !strcmp(name,"gsub")) {
        const char *pat=pattern_value(a,args),*replacement=str(a,arg_value(a,args,1));
        Node *target=arg_at(args,2);
        Lvalue l=target?lvalue(a,target):(Lvalue){NULL,NULL,0,true};
        const char *s=str(a,load(a,l));
        Text result={0};
        size_t count=0,pos=0,len=strlen(s);
        bool previous_nonempty=false;
        BwRegexGroup g={0};
        while (regex_from(a,pat,s,len,pos,&g)) {
            step(a);
            if (previous_nonempty && g.end==pos) {
                if (pos==len) break;
                uint32_t cp=0;
                size_t adv=bw_utf8_decode(s+pos,len-pos,&cp);
                append_text(a,&result,s+pos,adv);
                pos+=adv;
                previous_nonempty=false;
                continue;
            }
            ++count;
            append_text(a,&result,s+pos,g.start-pos);
            for (const char *p=replacement;*p;++p) {
                if (*p=='&') append_text(a,&result,s+g.start,g.end-g.start);
                else {
                    if (*p=='\\' && p[1]) ++p;
                    append_text(a,&result,p,1);
                }
            }
            pos=g.end;
            previous_nonempty=g.end>g.start;
            if (*name=='s') break;
            if (g.start==g.end) {
                if (pos==len) break;
                uint32_t cp=0;
                size_t adv=bw_utf8_decode(s+pos,len-pos,&cp);
                append_text(a,&result,s+pos,adv);
                pos+=adv;
            }
        }
        if (count) {
            append_string(a,&result,s+pos);
            store(a,l,string_value(text_result(&result),false));
        }
        return number_value((double)count);
    }
    awk_fail(a,"unknown awk function");
    return number_value(0);
}
static Value eval_inner(Awk *a,Node *n)
{
    switch (n->op) {
        case A_NUM: return number_value(n->number);
        case A_STR: return string_value(n->s,false);
        case A_ID: case A_INDEX: case A_FIELD: return load(a,lvalue(a,n));
        case A_RE: return number_value(regex(a,n->s,str(a,a->fields[0]),NULL));
        case A_CALL: return call(a,n);
        case '!': return number_value(!truth(eval(a,n->a)));
        case '?': return eval(a,truth(eval(a,n->a))?n->b:n->c);
        case A_AND: return number_value(truth(eval(a,n->a)) && truth(eval(a,n->b)));
        case A_OR: return number_value(truth(eval(a,n->a)) || truth(eval(a,n->b)));
        case A_IN: {
            if (n->b->op!=A_ID) awk_fail(a,"expected awk array");
            return number_value(find_var(a,n->b->s,str(a,eval(a,n->a)))!=NULL);
        }
        case A_INC: case A_DEC: case '=': case A_ADD: case A_SUB: case A_MUL: case A_DIV: {
            Lvalue l=lvalue(a,n->a);
            Value old=load(a,l),v=old;
            if (n->op==A_INC || n->op==A_DEC) v=number_value(num(old)+(n->op==A_INC?1:-1));
            else {
                Value rhs=eval(a,n->b);
                double x=num(old),y=num(rhs);
                if (n->op==A_DIV && y==0) awk_fail(a,"awk division by zero");
                v=n->op=='='?rhs:number_value(n->op==A_ADD?x+y:n->op==A_SUB?x-y:n->op==A_MUL?x*y:x/y);
            }
            store(a,l,v);
            return n->number?old:v;
        }
        default: break;
    }
    Value left=eval(a,n->a);
    if (!n->b) return number_value(n->op=='-'?-num(left):num(left));
    if (n->op=='~' || n->op==A_NMATCH) {
        bool match=regex(a,pattern_value(a,n->b),str(a,left),NULL);
        return number_value(n->op=='~'?match:!match);
    }
    Value right=eval(a,n->b);
    if (n->op==A_CONCAT) return string_value(concat(a,str(a,left),str(a,right)),false);
    double x=num(left),y=num(right);
    if ((n->op=='/' || n->op=='%') && y==0) awk_fail(a,"awk division by zero");
    switch (n->op) {
        case '+': return number_value(x+y);
        case '-': return number_value(x-y);
        case '*': return number_value(x*y);
        case '/': return number_value(x/y);
        case '%': return number_value(fmod(x,y));
        default: break;
    }
    int cmp=left.numeric && right.numeric?(x<y?-1:x>y?1:0):strcmp(str(a,left),str(a,right));
    switch (n->op) {
        case A_EQ: return number_value(cmp==0);
        case A_NE: return number_value(cmp!=0);
        case '<': return number_value(cmp<0);
        case '>': return number_value(cmp>0);
        case A_LE: return number_value(cmp<=0);
        case A_GE: return number_value(cmp>=0);
        default: awk_fail(a,"invalid awk expression");
    }
    return number_value(0);
}
static Value eval(Awk *a,Node *n)
{
    if (!n) awk_fail(a,"missing awk expression");
    enter(a); step(a);
    Value v=eval_inner(a,n);
    leave(a); return v;
}

static BwFd *redirect(Awk *a,const char *name,bool append)
{
    for (Redirect *r=a->redirects;r;r=r->next)
        if (!strcmp(r->name,name)) return r->fd;
    Redirect *r=calloc(1,sizeof(*r));
    if (!r) awk_fail(a,"memory exhausted");
    r->next=a->redirects; a->redirects=r;
    r->name=heap_text(a,name);
    int error=0;
    r->fd=bw_fd_open(a->tool->cwd,name,append?BW_OPEN_WRITE_APPEND:BW_OPEN_WRITE_TRUNC,&error);
    if (!r->fd) { diagnostic(a->tool,name,"cannot open",error); longjmp(*a->fail,1); }
    return r->fd;
}
static void print_text(Awk *a,BwFd *fd,const char *s)
{
    if (!fd) {
        if (!say(a->tool,s)) longjmp(*a->fail,1);
        return;
    }
    size_t n=strlen(s);
    while (n) {
        int error=0;
        ptrdiff_t wrote=bw_fd_write(fd,s,n,&error);
        if (wrote<=0) { diagnostic(a->tool,NULL,"write error",error); longjmp(*a->fail,1); }
        n-=(size_t)wrote; s+=wrote;
    }
}
static int execute(Awk *a,Node *n);
static int loop_flow(int flow)
{
    return flow==A_BREAK || flow==A_CONTINUE ? 0 : flow;
}
static int execute_inner(Awk *a,Node *n)
{
    switch (n->op) {
        case A_BLOCK:
            for (Node *s=n->a;s;s=s->next) {
                int flow=execute(a,s);
                if (flow) return flow;
            }
            return 0;
        case A_EXPR: (void)eval(a,n->a); return 0;
        case A_IF: return execute(a,truth(eval(a,n->a))?n->b:n->c);
        case A_WHILE:
            while (truth(eval(a,n->a))) {
                int flow=execute(a,n->b);
                if (flow && flow!=A_CONTINUE) return loop_flow(flow);
            }
            return 0;
        case A_FOR:
            if (n->a) (void)eval(a,n->a);
            while (!n->b || truth(eval(a,n->b))) {
                int flow=execute(a,n->d);
                if (flow && flow!=A_CONTINUE) return loop_flow(flow);
                if (n->c) (void)eval(a,n->c);
            }
            return 0;
        case A_FOREACH: {
            if (n->a->op!=A_ID || n->b->op!=A_ID) awk_fail(a,"invalid awk array iteration");
            const char **keys=allocate(a,&a->temp,a->var_count*sizeof(*keys),_Alignof(char *));
            size_t count=0;
            for (Var *v=a->vars;v;v=v->next)
                if (v->key && !strcmp(v->name,n->b->s)) keys[count++]=copy_text(a,&a->temp,v->key,strlen(v->key));
            for (size_t i=0;i<count;++i) {
                set_var(a,n->a->s,NULL,string_value(keys[i],true));
                int flow=execute(a,n->c);
                if (flow && flow!=A_CONTINUE) return loop_flow(flow);
            }
            return 0;
        }
        case A_BREAK: case A_CONTINUE: case A_NEXT: return n->op;
        case A_EXIT:
            if (n->a) {
                double v=num(eval(a,n->a));
                if (!isfinite(v)) awk_fail(a,"invalid awk exit status");
                a->exit_code=(int)fmod(trunc(v),256);
                if (a->exit_code<0) a->exit_code+=256;
            }
            return A_EXIT;
        case A_DELETE:
            if (n->a->op!=A_INDEX && n->a->op!=A_ID) awk_fail(a,"expected awk array");
            delete_var(a,n->a->s,n->a->op==A_INDEX?str(a,eval(a,n->a->a)):NULL);
            return 0;
        case A_PRINT: case A_PRINTF: {
            BwFd *fd=n->b?redirect(a,str(a,eval(a,n->b)),n->number==A_APPEND):NULL;
            if (n->op==A_PRINTF) print_text(a,fd,format_values(a,n->a));
            else {
                if (!n->a) print_text(a,fd,numeric_text(a,a->fields[0],"OFMT"));
                for (Node *v=n->a;v;v=v->next) {
                    if (v!=n->a) print_text(a,fd,str(a,get_var(a,"OFS",NULL)));
                    print_text(a,fd,numeric_text(a,eval(a,v),"OFMT"));
                }
                print_text(a,fd,str(a,get_var(a,"ORS",NULL)));
            }
            return 0;
        }
        default: awk_fail(a,"invalid awk statement");
    }
    return 0;
}
static int execute(Awk *a,Node *n)
{
    if (!n) return 0;
    enter(a); step(a);
    int flow=execute_inner(a,n);
    leave(a); return flow;
}
static void reset_temp(Awk *a)
{
    bw_arena_reset(&a->temp);
    a->temp_bytes=0; a->steps=0;
    a->nf=0; a->fields[0]=(Value){"",0,true};
}
static bool record(Awk *a,double nr,double fnr)
{
    reset_temp(a);
    if (memchr(a->line.data?a->line.data:"",0,a->line.len)) awk_fail(a,"NUL in awk record");
    const char *s=copy_text(a,&a->temp,a->line.data?a->line.data:"",a->line.len);
    set_var(a,"NR",NULL,number_value(nr)); set_var(a,"FNR",NULL,number_value(fnr));
    fields(a,string_value(s,true));
    for (Rule *r=a->rules;r;r=r->next) {
        if (r->phase) continue;
        bool match=r->active || !r->start || truth(eval(a,r->start));
        if (!match) continue;
        if (r->end) r->active=!truth(eval(a,r->end));
        int flow=execute(a,r->body);
        if (flow==A_NEXT) break;
        if (flow==A_EXIT) return false;
        if (flow) awk_fail(a,"awk loop control outside loop");
    }
    return true;
}
static bool read_records(Awk *a,const char *name,double *nr)
{
    a->input=input(a->tool,name);
    if (!a->input) return true;
    set_var(a,"FILENAME",NULL,string_value(name,false));
    double fnr=0;
    set_var(a,"FNR",NULL,number_value(0));
    char buf[16384];
    ptrdiff_t n;
    bool running=true;
    bw_sb_clear(&a->line);
    while (running && (n=read_input(a->tool,a->input,name,buf,sizeof(buf)))>0) {
        size_t i=0;
        while (i<(size_t)n && running) {
            const char *rs=str(a,get_var(a,"RS",NULL));
            /* 当前版本支持单字节分隔符；其余形式沿用换行分隔。 */
            char delim=rs[0] && !rs[1]?rs[0]:'\n';
            const char *end=memchr(buf+i,delim,(size_t)n-i);
            size_t len=end?(size_t)(end-(buf+i)):(size_t)n-i;
            if (len>1024*1024-a->line.len || !bw_sb_append(&a->line,buf+i,len))
                awk_fail(a,"awk record too long");
            i+=len;
            if (end) {
                ++i; ++*nr; ++fnr;
                running=record(a,*nr,fnr);
                bw_sb_clear(&a->line);
            }
        }
    }
    if (running && a->line.len) { ++*nr; ++fnr; running=record(a,*nr,fnr); }
    bw_fd_release(a->input); a->input=NULL;
    return running;
}
static void read_program(Awk *a,const char *name)
{
    a->input=input(a->tool,name);
    if (!a->input) longjmp(*a->fail,1);
    char buf[4096];
    ptrdiff_t n;
    while ((n=read_input(a->tool,a->input,name,buf,sizeof(buf)))>0) {
        if (memchr(buf,0,(size_t)n) || (size_t)n>1024*1024-a->program.len ||
            !bw_sb_append(&a->program,buf,(size_t)n)) awk_fail(a,"invalid or oversized awk program");
    }
    bw_fd_release(a->input); a->input=NULL;
    if (n<0) longjmp(*a->fail,1);
    if (!bw_sb_push_char(&a->program,'\n')) awk_fail(a,"memory exhausted");
}
static const char *assignment_eq(const char *assignment)
{
    const char *eq=strchr(assignment,'=');
    if (!eq || eq==assignment || !(isalpha((unsigned char)*assignment) || *assignment=='_')) return NULL;
    for (const char *p=assignment;p<eq;++p)
        if (!isalnum((unsigned char)*p) && *p!='_') return NULL;
    return eq;
}
static void assign_option(Awk *a,const char *assignment)
{
    const char *eq=assignment_eq(assignment);
    if (!eq) awk_fail(a,"invalid awk option assignment");
    const char *name=copy_text(a,&a->temp,assignment,(size_t)(eq-assignment));
    set_var(a,name,NULL,string_value(escaped_text(a,&a->temp,eq+1,strlen(eq+1)),true));
}
static int run_awk(Awk *a,int argc,char **argv)
{
    a->variables=bw_map_create(32,NULL);
    if (!a->variables) awk_fail(a,"memory exhausted");
    set_var(a,"FS",NULL,string_value(" ",false));
    set_var(a,"OFS",NULL,string_value(" ",false));
    set_var(a,"ORS",NULL,string_value("\n",false));
    set_var(a,"RS",NULL,string_value("\n",false));
    set_var(a,"OFMT",NULL,string_value("%.6g",false));
    set_var(a,"CONVFMT",NULL,string_value("%.6g",false));
    set_var(a,"NR",NULL,number_value(0)); set_var(a,"FNR",NULL,number_value(0));
    set_var(a,"NF",NULL,number_value(0)); set_var(a,"FILENAME",NULL,string_value("",false));
    reset_temp(a);
    int i=0;
    bool from_file=false;
    for (;i<argc;++i) {
        const char *arg=argv[i];
        if (!strcmp(arg,"--help")) return tool_help(a->tool,
            "Usage: awk [-F FS] [-v VAR=VALUE] [-f PROGRAM] [PROGRAM] [FILE...]\n"
            "  --help  display this help and exit\n");
        if (!strcmp(arg,"--")) { ++i; break; }
        if (*arg!='-' || !arg[1]) break;
        if (arg[1]=='F' || arg[1]=='v' || arg[1]=='f') {
            const char *v=arg[2]?arg+2:(++i<argc?argv[i]:NULL);
            if (!v) awk_fail(a,"missing awk option operand");
            if (arg[1]=='F') set_var(a,"FS",NULL,string_value(escaped_text(a,&a->temp,v,strlen(v)),false));
            else if (arg[1]=='v') assign_option(a,v);
            else { read_program(a,v); from_file=true; }
        } else { diagnostic(a->tool,arg,"invalid option",0); return 1; }
    }
    if (!from_file && i>=argc) awk_fail(a,"missing awk program operand");
    const char *program=from_file?a->program.data:argv[i++];
    if (strlen(program)>1024*1024) awk_fail(a,"awk program too large");
    parse(a,program);
    bool running=true,needs_input=false;
    reset_temp(a);
    for (Rule *r=a->rules;r;r=r->next) {
        if (r->phase!=A_BEGIN) needs_input=true;
        else if (running) {
            int flow=execute(a,r->body);
            if (flow==A_EXIT) running=false;
            else if (flow) awk_fail(a,"invalid awk BEGIN control flow");
        }
    }
    double nr=0;
    if (running && needs_input) {
        bool had_file=false;
        for (;i<argc && running;++i) {
            if (assignment_eq(argv[i])) assign_option(a,argv[i]);
            else {
                had_file=true;
                running=read_records(a,argv[i],&nr);
            }
        }
        if (running && !had_file) (void)read_records(a,"-",&nr);
    }
    a->steps=0;
    for (Rule *r=a->rules;r;r=r->next) {
        if (r->phase==A_END) {
            int flow=execute(a,r->body);
            if (flow==A_EXIT) break;
            if (flow) awk_fail(a,"invalid awk END control flow");
        }
    }
    return a->exit_code;
}

int tool_awk(Tool *t,int argc,char **argv)
{
    Awk *a=calloc(1,sizeof(*a));
    if (!a) { diagnostic(t,NULL,"memory exhausted",ENOMEM); return 1; }
    a->tool=t; bw_arena_init(&a->syntax,4096); bw_arena_init(&a->temp,4096);
    jmp_buf fail_env;
    a->fail=&fail_env;
    volatile int status=1;
    if (setjmp(fail_env)==0) status=run_awk(a,argc,argv);
    bw_fd_release(a->input);
    while (a->redirects) {
        Redirect *r=a->redirects; a->redirects=r->next;
        bw_fd_release(r->fd); free(r->name); free(r);
    }
    bw_map_destroy(a->variables);
    while (a->vars) {
        Var *v=a->vars; a->vars=v->next;
        free(v->name); free(v->key); free(v->value); free(v);
    }
    bw_arena_destroy(&a->syntax); bw_arena_destroy(&a->temp);
    bw_sb_destroy(&a->program); bw_sb_destroy(&a->line); free(a);
    return status;
}
