#include "frontend/bw_lexer.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

typedef struct { BwNode *node; size_t index; BwSlice delimiter; } Pending;
typedef struct AliasFrame {
    struct AliasFrame *parent;
    const char *src;
    size_t len, pos;
    unsigned char *removed;
    BwSlice name;
    bool trailing_blank;
} AliasFrame;
typedef struct {
    BwLex lex;
    BwToken tok;
    bool have;
    Pending *pending;
    size_t pending_count;
    AliasFrame *aliases;
    bool alias_next;
    bool token_alias_next;
} Parser;

static bool ok(Parser *p) { return p->lex.result->status==BW_PARSE_OK; }
static void pop_alias(Parser *p) {
    AliasFrame *f=p->aliases;
    p->lex.src=f->src; p->lex.len=f->len; p->lex.pos=f->pos;
    p->lex.removed=f->removed;
    p->aliases=f->parent;
    if(f->trailing_blank) p->alias_next=true;
}
static BwToken *token(Parser *p) {
    if (!p->have) {
        do {
            p->tok=bw_lex_next(&p->lex);
            if(p->tok.kind!=TK_EOF || !p->aliases || !ok(p)) break;
            pop_alias(p);
        } while(true);
        p->token_alias_next=p->alias_next;
        p->alias_next=false;
        p->have=true;
    }
    return &p->tok;
}
static BwTokenKind kind(Parser *p) { return token(p)->kind; }
static bool raw_is(const BwToken *t,const char *s) {
    return t->kind==TK_WORD && t->spelling.len==strlen(s) && !memcmp(t->spelling.data,s,t->spelling.len);
}
static bool word_is(Parser *p,const char *s) { return raw_is(token(p),s); }
static void take(Parser *p) { p->have=false; }
static bool accept(Parser *p,BwTokenKind k) {
    if(kind(p)!=k) return false;
    take(p); return true;
}
static bool accept_word(Parser *p,const char *s) {
    if(!word_is(p,s)) return false;
    take(p); return true;
}
static void expected(Parser *p,const char *s) {
    BwToken *t=token(p);
    BwParseStatus status=t->kind==TK_EOF?BW_PARSE_INCOMPLETE:BW_PARSE_ERROR;
    if(p->lex.probe_mode && t->kind==TK_WORD && p->lex.result->trailing_continuation)
        status=BW_PARSE_INCOMPLETE;
    if (status==BW_PARSE_INCOMPLETE) {
        bw_lex_fail(&p->lex,status,"unexpected end of file");
    } else if (t->raw && t->len) {
        char message[256];
        const char *raw=t->kind==TK_NL?"newline":t->raw;
        size_t len=t->kind==TK_NL?7:t->len;
        snprintf(message,sizeof(message),"near unexpected token `%.*s'",(int)(len>160?160:len),raw);
        bw_lex_fail(&p->lex,status,message);
    } else bw_lex_fail(&p->lex,status,s);
}
static bool require(Parser *p,BwTokenKind k) {
    if(accept(p,k)) return true;
    expected(p,"unexpected token"); return false;
}
static bool require_word(Parser *p,const char *s) {
    if(accept_word(p,s)) return true;
    expected(p,"unexpected reserved word"); return false;
}
static BwNode *node(Parser *p,BwNodeKind k) {
    BwNode *n=BW_NEW(&p->lex,BwNode);
    if(n) n->kind=k;
    return n;
}
static BwWord *word(Parser *p) {
    if(kind(p)!=TK_WORD) { expected(p,"expected word"); return NULL; }
    BwWord *w=token(p)->word; take(p); return w;
}
static char *name(Parser *p) {
    BwToken t=*token(p);
    if(t.kind!=TK_WORD || !t.spelling.len || !bw_lex_name_start(t.spelling.data[0])) {
        expected(p,"not a valid identifier"); return NULL;
    }
    for(size_t i=1;i<t.spelling.len;++i) if(!bw_lex_name_char(t.spelling.data[i])) {
        expected(p,"not a valid identifier"); return NULL;
    }
    take(p); return (char *)bw_lex_slice(&p->lex,t.spelling.data,t.spelling.len).data;
}
static void append(Parser *p,BwStrBuf *b,const char *s,size_t n) {
    if(!bw_sb_append(b,s,n)) bw_lex_fail(&p->lex,BW_PARSE_ERROR,"memory exhausted");
}

static void collect_heredocs(Parser *p) {
    BwLex *l=&p->lex;
    for(size_t i=0;i<p->pending_count && ok(p);++i) {
        Pending d=p->pending[i];
        BwRedir *r=&d.node->redirs[d.index];
        BwStrBuf body; bw_sb_init(&body);
        bool found=false;
        while(l->pos<l->len && ok(p)) {
            BwStrBuf line; bw_sb_init(&line);
            bool nl=false;
            do {
                size_t start=l->pos;
                while(l->pos<l->len && l->src[l->pos]!='\n') ++l->pos;
                size_t end=l->pos;
                nl=end<l->len;
                if(nl) ++l->pos;
                size_t cut=end;
                if(cut>start && l->src[cut-1]=='\r') --cut;
                size_t slash=cut;
                while(slash>start && l->src[slash-1]=='\\') --slash;
                if(r->heredoc_quoted || !nl || !((cut-slash)%2)) {
                    append(p,&line,l->src+start,end-start);
                    break;
                }
                append(p,&line,l->src+start,cut-start-1);
                bw_lex_note_tail(l);
                nl=false;
            } while(l->pos<l->len && ok(p));
            size_t skip=0;
            if(r->kind==BW_REDIR_HEREDOC_STRIP)
                while(skip<line.len && line.data[skip]=='\t') ++skip;
            const char *data=line.data?line.data+skip:"";
            size_t len=line.len-skip;
            if(len==d.delimiter.len && !memcmp(data,d.delimiter.data,len)) found=true;
            else {
                append(p,&body,data,len);
                if(nl) append(p,&body,"\n",1);
            }
            bw_sb_destroy(&line);
            if(found) break;
        }
        if(!found) bw_lex_fail(l,BW_PARSE_INCOMPLETE,"unexpected EOF in here-document");
        else if(r->heredoc_quoted) {
            r->heredoc_body=BW_NEW(l,BwWord);
            if(r->heredoc_body) {
                BwWordPart *part=BW_PUSH(l,r->heredoc_body->parts,r->heredoc_body->part_count,BwWordPart);
                if(part) { part->kind=BW_PART_LITERAL; part->text=bw_lex_slice(l,body.data?body.data:"",body.len); }
            }
        } else r->heredoc_body=bw_lex_span(l,body.data?body.data:"",body.len,true);
        bw_sb_destroy(&body);
    }
    p->pending_count=0;
}
static void newline(Parser *p) {
    take(p);
    while(p->aliases && p->lex.pos==p->lex.len) pop_alias(p);
    collect_heredocs(p);
}
static void newlines(Parser *p) {
    while(ok(p) && kind(p)==TK_NL) newline(p);
}
static void delimiter(Parser *p,BwStrBuf *s,const BwWord *w) {
    for(size_t i=0;w && i<w->part_count;++i) {
        const BwWordPart *part=&w->parts[i];
        if(part->kind==BW_PART_DQUOTE) delimiter(p,s,part->quoted);
        else append(p,s,part->text.data?part->text.data:"",part->text.len);
    }
}
static void redir(Parser *p,BwNode *n) {
    BwToken op=*token(p); take(p);
    bool here=op.redir==BW_REDIR_HEREDOC || op.redir==BW_REDIR_HEREDOC_STRIP;
    p->lex.delim_mode=here;
    bool assignment_mode=p->lex.assignment_mode;
    p->lex.assignment_mode=false;
    BwWord *w=word(p);
    p->lex.assignment_mode=assignment_mode;
    p->lex.delim_mode=false;
    if(!w || !ok(p)) return;
    BwRedir *r=BW_PUSH(&p->lex,n->redirs,n->redir_count,BwRedir);
    if(!r) return;
    r->kind=op.redir; r->fd=op.fd; r->target=w;
    if(here) {
        r->heredoc_quoted=w->has_quotes;
        BwStrBuf s; bw_sb_init(&s); delimiter(p,&s,w);
        Pending *d=BW_PUSH(&p->lex,p->pending,p->pending_count,Pending);
        if(d) {
            d->node=n; d->index=n->redir_count-1;
            d->delimiter=bw_lex_slice(&p->lex,s.data?s.data:"",s.len);
        }
        bw_sb_destroy(&s);
    }
}
static void redirs(Parser *p,BwNode *n) {
    while(n && ok(p) && kind(p)==TK_REDIR) redir(p,n);
}
static BwNode *list(Parser *p,const char *const *stops,bool rp,bool case_end);
static BwNode *command(Parser *p);
static BwNode *and_or(Parser *p);

static bool assign_info(const BwToken *t,size_t *id,size_t *sub,size_t *subend,size_t *eq,bool *app) {
    if(t->kind!=TK_WORD || !t->spelling.len || !bw_lex_name_start(t->spelling.data[0])) return false;
    size_t i=1;
    while(i<t->spelling.len && bw_lex_name_char(t->spelling.data[i])) ++i;
    *id=i; *sub=*subend=0;
    if(i<t->spelling.len && t->spelling.data[i]=='[') {
        size_t start=++i; unsigned depth=1; char quote=0;
        while(i<t->spelling.len && depth) {
            char c=t->spelling.data[i];
            if(c=='\\' && i+1<t->spelling.len) ++i;
            else if(quote) { if(c==quote) quote=0; }
            else if(c=='"' || c=='\'') quote=c;
            else if(c=='[') ++depth;
            else if(c==']') --depth;
            if(depth) ++i;
        }
        if(depth) return false;
        *sub=start; *subend=i++;
    }
    *app=i<t->spelling.len && t->spelling.data[i]=='+';
    if(*app) ++i;
    if(i==t->spelling.len || t->spelling.data[i]!='=') return false;
    *eq=i; return true;
}
static void assignment(Parser *p,BwNode *n,BwToken t,size_t id,size_t sub,size_t subend,size_t eq,bool app) {
    BwAssign *a=BW_PUSH(&p->lex,n->as.simple.assignments,n->as.simple.assignment_count,BwAssign);
    if(!a) return;
    a->name=(char *)bw_lex_slice(&p->lex,t.spelling.data,id).data;
    a->append=app;
    if(sub) a->subscript=bw_lex_span(&p->lex,t.spelling.data+sub,subend-sub,false);
    bool array=eq+1==t.spelling.len && p->lex.pos<p->lex.len && p->lex.src[p->lex.pos]=='(';
    take(p);
    if(array && accept(p,TK_LP)) {
        a->is_array=true;
        newlines(p);
        while(ok(p) && kind(p)!=TK_RP && kind(p)!=TK_EOF) {
            BwWord *w=word(p);
            if(!w) break;
            BwWord **slot=BW_PUSH(&p->lex,a->array_elems,a->array_count,BwWord *);
            if(slot) *slot=w;
            newlines(p);
        }
        require(p,TK_RP);
    } else a->value=bw_lex_span(&p->lex,t.spelling.data+eq+1,t.spelling.len-eq-1,false);
}
static bool alias_expand(Parser *p) {
    /* 展开文本采用栈帧，别名在扫描其自身替换文本期间保持禁用。 */
    bool expanded=false;
    while(ok(p) && p->lex.opts.alias_fn && kind(p)==TK_WORD) {
        BwToken t=*token(p);
        if(!t.word || t.word->has_quotes || t.word->part_count!=1 ||
            t.word->parts[0].kind!=BW_PART_LITERAL) break;
        size_t depth=0;
        bool active=false;
        for(AliasFrame *f=p->aliases;f;f=f->parent) {
            ++depth;
            if(f->name.len==t.spelling.len && !memcmp(f->name.data,t.spelling.data,t.spelling.len)) active=true;
        }
        if(active) break;
        const char *value=p->lex.opts.alias_fn(t.spelling.data,t.spelling.len,p->lex.opts.alias_userdata);
        if(!value) break;
        if(depth>=p->lex.opts.max_depth) {
            bw_lex_fail(&p->lex,BW_PARSE_ERROR,"alias nesting too deep"); break;
        }
        AliasFrame *frame=BW_NEW(&p->lex,AliasFrame);
        if(!frame) break;
        size_t vlen=strlen(value);
        BwSlice replacement=bw_lex_slice(&p->lex,value,vlen);
        if(!ok(p)) break;
        frame->parent=p->aliases;
        frame->src=p->lex.src; frame->len=p->lex.len; frame->pos=p->lex.pos;
        frame->name=bw_lex_slice(&p->lex,t.spelling.data,t.spelling.len);
        frame->trailing_blank=vlen && (value[vlen-1]==' ' || value[vlen-1]=='\t');
        frame->removed=p->lex.removed; p->lex.removed=NULL;
        p->aliases=frame;
        p->lex.src=replacement.data; p->lex.len=vlen; p->lex.pos=0;
        take(p); expanded=true;
    }
    return expanded;
}
static BwNode *simple(Parser *p) {
    BwNode *n=node(p,BW_NODE_SIMPLE);
    if(!n) return NULL;
    bool command_seen=false, declaration=false;
    while(ok(p)) {
        p->lex.assignment_mode=!command_seen||declaration;
        if(kind(p)==TK_REDIR) { redir(p,n); continue; }
        if(kind(p)!=TK_WORD) break;
        BwToken t=*token(p);
        size_t id,sub,subend,eq; bool app;
        if(declaration && assign_info(&t,&id,&sub,&subend,&eq,&app) &&
            eq+1==t.spelling.len && p->lex.pos<p->lex.len && p->lex.src[p->lex.pos]=='(') {
            assignment(p,n,t,id,sub,subend,eq,app);
            if(!ok(p)) break;
            n->as.simple.assignments[n->as.simple.assignment_count-1].declaration_word=n->as.simple.word_count+1;
            BwWord **slot=BW_PUSH(&p->lex,n->as.simple.words,n->as.simple.word_count,BwWord *);
            if(slot) *slot=t.word;
            continue;
        }
        if(!command_seen && assign_info(&t,&id,&sub,&subend,&eq,&app)) {
            assignment(p,n,t,id,sub,subend,eq,app); continue;
        }
        if((!command_seen || p->token_alias_next) && alias_expand(p)) continue;
        if(!command_seen) declaration=raw_is(&t,"declare")||raw_is(&t,"local")||raw_is(&t,"readonly");
        BwWord *w=word(p);
        BwWord **slot=BW_PUSH(&p->lex,n->as.simple.words,n->as.simple.word_count,BwWord *);
        if(slot) *slot=w;
        command_seen=true;
    }
    p->lex.assignment_mode=true;
    if(!n->as.simple.word_count && !n->as.simple.assignment_count && !n->redir_count)
        expected(p,"expected command");
    return n;
}
static bool is_stop(Parser *p,const char *const *stops,bool rp,bool ce) {
    if(kind(p)==TK_EOF || (rp && kind(p)==TK_RP) ||
        (ce && (kind(p)==TK_DSEMI || kind(p)==TK_FALL || kind(p)==TK_CONT))) return true;
    for(size_t i=0;stops && stops[i];++i) if(word_is(p,stops[i])) return true;
    return false;
}
static BwNode *list(Parser *p,const char *const *stops,bool rp,bool ce) {
    BwNode *n=node(p,BW_NODE_LIST);
    if(!n) return NULL;
    newlines(p);
    while(ok(p) && !is_stop(p,stops,rp,ce)) {
        BwNode *child=and_or(p);
        if(!ok(p) || !child) break;
        BwListItem *item=BW_PUSH(&p->lex,n->as.list.items,n->as.list.item_count,BwListItem);
        if(!item) break;
        item->node=child;
        if(accept(p,TK_AMP)) item->async_bg=true;
        else if(accept(p,TK_SEMI)) {}
        else if(kind(p)==TK_NL) newline(p);
        else if(kind(p)==TK_EOF || (rp && kind(p)==TK_RP) ||
                (ce && (kind(p)==TK_DSEMI || kind(p)==TK_FALL || kind(p)==TK_CONT))) break;
        else { expected(p,"expected command separator"); break; }
        newlines(p);
    }
    return n;
}
static BwNode *pipeline(Parser *p) {
    bool neg=accept_word(p,"!");
    BwNode *c=command(p);
    if(!ok(p)) return c;
    if(!neg && kind(p)!=TK_PIPE && kind(p)!=TK_PIPE_ERR) return c;
    BwNode *n=node(p,BW_NODE_PIPELINE);
    if(!n) return NULL;
    n->as.pipeline.negated=neg;
    while(ok(p)) {
        BwNode **slot=BW_PUSH(&p->lex,n->as.pipeline.cmds,n->as.pipeline.cmd_count,BwNode *);
        if(slot) *slot=c;
        if(accept(p,TK_PIPE_ERR)) c->pipe_stderr=true;
        else if(!accept(p,TK_PIPE)) break;
        newlines(p); c=command(p);
    }
    return n;
}
static BwNode *and_or(Parser *p) {
    BwNode *left=pipeline(p);
    /* 二元节点的左深度也必须有界，避免提升/释放调试遍历时溢栈。 */
    uint32_t count=0;
    while(ok(p) && (kind(p)==TK_AND || kind(p)==TK_OR)) {
        if(++count>=p->lex.opts.max_depth) { bw_lex_fail(&p->lex,BW_PARSE_ERROR,"list nesting too deep"); break; }
        BwAndOr op=kind(p)==TK_AND?BW_AND:BW_OR;
        take(p); newlines(p);
        BwNode *right=pipeline(p);
        BwNode *n=node(p,BW_NODE_AND_OR);
        if(!n) return NULL;
        n->as.and_or.op=op; n->as.and_or.left=left; n->as.and_or.right=right; left=n;
    }
    return left;
}
static BwNode *group(Parser *p,bool brace) {
    BwNode *n=node(p,brace?BW_NODE_BRACE_GROUP:BW_NODE_SUBSHELL);
    if(!n) return NULL;
    const char *const stop[]={"}",NULL};
    n->as.group.body=list(p,brace?stop:NULL,!brace,false);
    if(ok(p) && n->as.group.body && !n->as.group.body->as.list.item_count && kind(p)!=TK_EOF) expected(p,"empty compound command");
    if(brace) require_word(p,"}"); else require(p,TK_RP);
    return n;
}
static void nonempty(Parser *p,BwNode *b) {
    if(ok(p) && b && !b->as.list.item_count && kind(p)!=TK_EOF)
        expected(p,"empty command list");
}
static BwNode *if_stmt(Parser *p) {
    BwNode *n=node(p,BW_NODE_IF);
    if(!n) return NULL;
    const char *const then_stop[]={"then",NULL};
    const char *const body_stop[]={"elif","else","fi",NULL};
    const char *const fi_stop[]={"fi",NULL};
    do {
        BwIfBranch *b=BW_PUSH(&p->lex,n->as.if_stmt.branches,n->as.if_stmt.branch_count,BwIfBranch);
        if(!b) break;
        b->cond=list(p,then_stop,false,false); nonempty(p,b->cond);
        if(!require_word(p,"then")) break;
        b->body=list(p,body_stop,false,false); nonempty(p,b->body);
    } while(ok(p) && accept_word(p,"elif"));
    if(ok(p) && accept_word(p,"else")) { n->as.if_stmt.else_body=list(p,fi_stop,false,false); nonempty(p,n->as.if_stmt.else_body); }
    require_word(p,"fi"); return n;
}
static BwNode *do_body(Parser *p) {
    newlines(p);
    require_word(p,"do");
    const char *const stop[]={"done",NULL};
    BwNode *b=list(p,stop,false,false); nonempty(p,b);
    require_word(p,"done"); return b;
}
static BwNode *loop(Parser *p,BwNodeKind k) {
    BwNode *n=node(p,k);
    if(!n) return NULL;
    const char *const stop[]={"do",NULL};
    n->as.loop.cond=list(p,stop,false,false); nonempty(p,n->as.loop.cond);
    n->as.loop.body=do_body(p); return n;
}
static BwNode *for_stmt(Parser *p) {
    if(kind(p)==TK_ARITH) {
        BwNode *n=node(p,BW_NODE_ARITH_FOR);
        if(!n) return NULL;
        BwToken t=*token(p); take(p);
        size_t start=0, count=0;
        BwSlice *parts[]={&n->as.arith_for.init,&n->as.arith_for.cond,&n->as.arith_for.step};
        for(size_t i=0;i<=t.spelling.len;++i) {
            if(i==t.spelling.len || t.spelling.data[i]==';') {
                if(count==3) break;
                *parts[count++]=bw_lex_slice(&p->lex,t.spelling.data+start,i-start);
                start=i+1;
            }
        }
        if(count!=3 || start!=t.spelling.len+1) bw_lex_fail(&p->lex,BW_PARSE_ERROR,"arithmetic for loop requires three expressions");
        accept(p,TK_SEMI); n->as.arith_for.body=do_body(p); return n;
    }
    BwNode *n=node(p,BW_NODE_FOR);
    if(!n) return NULL;
    n->as.for_stmt.var_name=name(p);
    newlines(p);
    if(accept_word(p,"in")) {
        n->as.for_stmt.has_in=true;
        while(ok(p) && kind(p)==TK_WORD) {
            BwWord **slot=BW_PUSH(&p->lex,n->as.for_stmt.items,n->as.for_stmt.item_count,BwWord *);
            if(slot) *slot=word(p);
        }
    }
    if(!accept(p,TK_SEMI) && kind(p)!=TK_NL && !word_is(p,"do")) expected(p,"expected for loop separator");
    n->as.for_stmt.body=do_body(p); return n;
}
static BwNode *case_stmt(Parser *p) {
    BwNode *n=node(p,BW_NODE_CASE);
    if(!n) return NULL;
    n->as.case_stmt.word=word(p);
    newlines(p); require_word(p,"in"); newlines(p);
    const char *const stop[]={"esac",NULL};
    while(ok(p) && !word_is(p,"esac") && kind(p)!=TK_EOF) {
        BwCaseItem *item=BW_PUSH(&p->lex,n->as.case_stmt.items,n->as.case_stmt.item_count,BwCaseItem);
        if(!item) break;
        accept(p,TK_LP);
        do {
            BwWord *w=word(p);
            BwWord **slot=BW_PUSH(&p->lex,item->patterns,item->pattern_count,BwWord *);
            if(slot) *slot=w;
        } while(ok(p) && accept(p,TK_PIPE));
        if(!require(p,TK_RP)) break;
        item->body=list(p,stop,false,true);
        if(accept(p,TK_FALL)) item->term=BW_CASE_FALLTHROUGH;
        else if(accept(p,TK_CONT)) item->term=BW_CASE_CONTINUE;
        else if(accept(p,TK_DSEMI)) item->term=BW_CASE_BREAK;
        else if(!word_is(p,"esac")) { expected(p,"expected case terminator"); break; }
        newlines(p);
    }
    require_word(p,"esac"); return n;
}
static BwCond *cond_or(Parser *p);
static BwCond *cond_new(Parser *p,BwCondKind k) {
    BwCond *c=BW_NEW(&p->lex,BwCond); if(c) c->kind=k; return c;
}
static bool among(Parser *p,const char *const *ops) {
    for(size_t i=0;ops[i];++i) if(word_is(p,ops[i])) return true;
    return false;
}
static BwSlice op_take(Parser *p) {
    BwSlice s=bw_lex_slice(&p->lex,token(p)->spelling.data,token(p)->spelling.len); take(p); return s;
}
static BwWord *cond_word(Parser *p) {
    if(word_is(p,"]]")) { expected(p,"conditional binary operator expected"); return NULL; }
    return word(p);
}
static BwCond *cond_primary(Parser *p) {
    if(!bw_lex_enter(&p->lex)) return NULL;
    BwCond *c=NULL;
    static const char *const unary[]={"-a","-b","-c","-d","-e","-f","-g","-h","-k","-L","-N","-O","-G","-p","-r","-s","-S","-t","-u","-w","-x","-z","-n","-o","-v","-R",NULL};
    static const char *const binary[]={"=","==","!=","=~","<",">","-eq","-ne","-lt","-le","-gt","-ge","-nt","-ot","-ef",NULL};
    newlines(p);
    if(accept_word(p,"!")) {
        c=cond_new(p,BW_COND_NOT); if(c) c->left=cond_primary(p);
    } else if(accept(p,TK_LP)) {
        c=cond_new(p,BW_COND_GROUP); if(c) c->left=cond_or(p); require(p,TK_RP);
    } else if(among(p,unary)) {
        c=cond_new(p,BW_COND_UNARY);
        if(c) { c->op=op_take(p); c->word=cond_word(p); }
    } else {
        c=cond_new(p,BW_COND_WORD);
        if(c) {
            if(word_is(p,"]]")) expected(p,"conditional expression expected");
            else c->word=word(p);
            if(ok(p) && among(p,binary)) {
                c->kind=BW_COND_BINARY;
                bool regex=word_is(p,"=~");
                c->op=op_take(p);
                p->lex.regex_mode=regex;
                c->rhs=cond_word(p);
                p->lex.regex_mode=false;
            }
        }
    }
    --p->lex.depth; return c;
}
static BwCond *cond_join(Parser *p,bool is_or);
static BwCond *cond_and(Parser *p) { return cond_join(p,false); }
static BwCond *cond_or(Parser *p) { return cond_join(p,true); }
static BwCond *cond_join(Parser *p,bool is_or) {
    BwCond *left=is_or?cond_and(p):cond_primary(p);
    uint32_t count=0;
    while(ok(p) && accept(p,is_or?TK_OR:TK_AND)) {
        if(++count>=p->lex.opts.max_depth) { bw_lex_fail(&p->lex,BW_PARSE_ERROR,"conditional expression nesting too deep"); break; }
        BwCond *n=cond_new(p,is_or?BW_COND_OR:BW_COND_AND);
        if(!n) return NULL;
        n->left=left; n->right=is_or?cond_and(p):cond_primary(p); left=n;
    }
    return left;
}
static BwNode *cond_stmt(Parser *p) {
    BwNode *n=node(p,BW_NODE_COND);
    if(!n) return NULL;
    p->lex.cond_mode=true;
    n->as.cond.expr=cond_or(p);
    require_word(p,"]]");
    p->lex.cond_mode=false;
    return n;
}
static size_t skip_blanks(const char *s,size_t len,size_t pos) {
    while(pos<len) {
        size_t n=bw_continuation_len(s+pos,len-pos);
        if(n) pos+=n;
        else if(s[pos]==' ' || s[pos]=='\t') ++pos;
        else break;
    }
    return pos;
}
static bool has_parens(Parser *p) {
    const BwToken *t=token(p);
    if(t->kind!=TK_WORD || !t->spelling.len || !bw_lex_name_start(t->spelling.data[0])) return false;
    for(size_t i=1;i<t->spelling.len;++i) if(!bw_lex_name_char(t->spelling.data[i])) return false;
    size_t pos=p->lex.pos;
    const char *s=p->lex.src; size_t len=p->lex.len;
    pos=skip_blanks(s,len,pos);
    if(pos==len || s[pos++]!='(') return false;
    pos=skip_blanks(s,len,pos);
    if(pos==len && p->lex.probe_mode && s[pos-1]=='\n') return true;
    return pos<len && s[pos]==')';
}
static BwNode *func(Parser *p,bool keyword) {
    BwNode *n=node(p,BW_NODE_FUNC_DEF);
    if(!n) return NULL;
    n->as.func_def.name=name(p);
    if(!keyword || kind(p)==TK_LP) { require(p,TK_LP); require(p,TK_RP); }
    newlines(p);
    n->as.func_def.body=command(p);
    BwNode *body=n->as.func_def.body;
    if(body && body->kind==BW_NODE_SIMPLE) {
        if(p->lex.probe_mode && p->lex.result->trailing_continuation)
            bw_lex_fail(&p->lex,BW_PARSE_INCOMPLETE,"unexpected end of file");
        else
            bw_lex_fail(&p->lex,BW_PARSE_ERROR,"function body must be a compound command");
    }
    if(body && body->redir_count) {
        n->redirs=body->redirs; n->redir_count=body->redir_count;
        body->redirs=NULL; body->redir_count=0;
        for(size_t i=0;i<p->pending_count;++i) if(p->pending[i].node==body) p->pending[i].node=n;
    }
    return n;
}
static BwNode *command(Parser *p) {
    if(!ok(p) || !bw_lex_enter(&p->lex)) return NULL;
    BwNode *n=NULL;
    const char *const reserved[]={"!","{","if","for","while","until","case","function","[[","then","elif","else","fi","do","done","esac","}",NULL};
    if(!among(p,reserved) && !has_parens(p)) alias_expand(p);
    if(accept(p,TK_LP)) n=group(p,false);
    else if(accept_word(p,"{")) n=group(p,true);
    else if(accept_word(p,"if")) n=if_stmt(p);
    else if(accept_word(p,"for")) n=for_stmt(p);
    else if(accept_word(p,"while")) n=loop(p,BW_NODE_WHILE);
    else if(accept_word(p,"until")) n=loop(p,BW_NODE_UNTIL);
    else if(accept_word(p,"case")) n=case_stmt(p);
    else if(accept_word(p,"function")) n=func(p,true);
    else if(accept_word(p,"[[")) n=cond_stmt(p);
    else if(kind(p)==TK_ARITH) {
        n=node(p,BW_NODE_ARITH_CMD);
        if(n) n->as.arith_cmd.expr=bw_lex_slice(&p->lex,token(p)->spelling.data,token(p)->spelling.len);
        take(p);
    } else if(kind(p)==TK_WORD && has_parens(p)) n=func(p,false);
    else {
        const char *const invalid[]={"then","elif","else","fi","do","done","esac","}",NULL};
        if(among(p,invalid)) expected(p,"unexpected reserved word");
        else n=simple(p);
    }
    if(n && n->kind!=BW_NODE_SIMPLE) redirs(p,n);
    --p->lex.depth; return n;
}

bool bw_parse_cmdsub(BwLex *l,size_t *end) {
    if(!bw_lex_enter(l)) return false;
    Parser p={0}; p.lex=*l; p.lex.cond_mode=false; p.lex.delim_mode=false;
    /* 只识别源码边界；实际求值时再根据运行时别名解析子源码。 */
    p.lex.opts.alias_fn=NULL; p.lex.assignment_mode=true; p.lex.regex_mode=false;
    list(&p,NULL,true,false);
    if(ok(&p) && p.pending_count) bw_lex_fail(&p.lex,BW_PARSE_INCOMPLETE,"unexpected EOF in here-document");
    l->removed=p.lex.removed;
    if(ok(&p) && kind(&p)==TK_RP) {
        *end=(size_t)(p.tok.raw-p.lex.src);
        l->pos=p.lex.pos; --l->depth; return true;
    }
    expected(&p,"unexpected EOF in command substitution");
    l->pos=p.lex.pos; --l->depth; return false;
}
static BwParseResult parse_script(BwArena *arena,const char *src,size_t len,const BwParseOpts *opts,bool probe) {
    BwParseResult r={0};
    Parser p={0}; p.lex.arena=arena; p.lex.result=&r;
    if(opts) p.lex.opts=*opts;
    if(!p.lex.opts.max_depth) p.lex.opts.max_depth=128;
    /* 源码中所有文字独立于调用者缓冲区。 */
    if(len==SIZE_MAX || (!src && len)) { bw_lex_fail(&p.lex,BW_PARSE_ERROR,"invalid source"); return r; }
    char *copy=bw_lex_alloc(&p.lex,len+1,1);
    if(!copy) return r;
    size_t n=0;
    for(size_t i=0;i<len;++i) {
        if(p.lex.opts.strip_crlf && src[i]=='\r' && (i+1==len || src[i+1]=='\n')) continue;
        copy[n++]=src[i];
    }
    p.lex.main_src=copy; p.lex.main_len=n; p.lex.probe_mode=probe;
    p.lex.src=copy; p.lex.len=n; p.lex.assignment_mode=true;
    r.root=list(&p,NULL,false,false);
    if(ok(&p) && p.pending_count) bw_lex_fail(&p.lex,BW_PARSE_INCOMPLETE,"unexpected EOF in here-document");
    if(ok(&p) && kind(&p)!=TK_EOF) expected(&p,"unexpected word");
    if(ok(&p) && r.root && !r.root->as.list.item_count) r.status=BW_PARSE_EOF;
    if(r.status==BW_PARSE_ERROR) r.trailing_continuation=false;
    if(r.status!=BW_PARSE_OK) r.root=NULL;
    return r;
}

BwParseResult bw_parse_script(BwArena *arena,const char *src,size_t len,const BwParseOpts *opts) {
    return parse_script(arena,src,len,opts,false);
}

BwParseResult bw_parse_probe(BwArena *arena,const char *src,size_t len,const BwParseOpts *opts) {
    return parse_script(arena,src,len,opts,true);
}
