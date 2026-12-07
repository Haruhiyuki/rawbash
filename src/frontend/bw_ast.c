#include "frontend/bw_ast.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

struct BwPersistentAst {
    BwArena arena;
    atomic_size_t refs;
    BwNode *root;
};
typedef struct { BwArena *arena; bool failed; } Clone;
static void *copy(Clone *c,const void *p,size_t n,size_t size,size_t align) {
    if(!p || !n || c->failed) return NULL;
    if(n>SIZE_MAX/size) { c->failed=true; return NULL; }
    void *q=bw_arena_alloc(c->arena,n*size,align);
    if(!q) c->failed=true;
    else memcpy(q,p,n*size);
    return q;
}
#define COPY(c,p,n,T) ((T *)copy((c),(p),(n),sizeof(T),_Alignof(T)))
static BwSlice slice(Clone *c,BwSlice s) {
    if(s.data && !c->failed) {
        s.data=bw_arena_strndup(c->arena,s.data,s.len);
        if(!s.data) c->failed=true;
    }
    return s;
}
static char *str(Clone *c,const char *s) {
    return s?(char *)slice(c,(BwSlice){s,strlen(s)}).data:NULL;
}
static BwWord *clone_word(Clone *c,const BwWord *w);
static BwWord **words(Clone *c,BwWord *const *w,size_t n) {
    BwWord **q=COPY(c,w,n,BwWord *);
    for(size_t i=0;q && i<n && !c->failed;++i) q[i]=clone_word(c,w[i]);
    return q;
}
static BwWord *clone_word(Clone *c,const BwWord *w) {
    BwWord *q=COPY(c,w,1,BwWord);
    if(!q) return NULL;
    q->parts=COPY(c,w->parts,w->part_count,BwWordPart);
    for(size_t i=0;q->parts && i<w->part_count && !c->failed;++i) {
        BwWordPart *p=&q->parts[i];
        p->text=slice(c,p->text);
        p->quoted=clone_word(c,p->quoted);
        p->param.name=str(c,p->param.name);
        p->param.subscript=clone_word(c,p->param.subscript);
        bool same_offset=p->param.arg_word && p->param.arg_word==p->param.offset;
        p->param.arg_word=clone_word(c,p->param.arg_word);
        p->param.replacement=clone_word(c,p->param.replacement);
        p->param.offset=same_offset?p->param.arg_word:clone_word(c,p->param.offset);
        p->param.len=clone_word(c,p->param.len);
    }
    return q;
}
static BwCond *clone_cond(Clone *c,const BwCond *e) {
    BwCond *q=COPY(c,e,1,BwCond);
    if(q) {
        q->op=slice(c,e->op);
        q->word=clone_word(c,e->word); q->rhs=clone_word(c,e->rhs);
        q->left=clone_cond(c,e->left); q->right=clone_cond(c,e->right);
    }
    return q;
}
static BwNode *clone_node(Clone *c,const BwNode *n) {
    BwNode *q=COPY(c,n,1,BwNode);
    if(!q) return NULL;
    q->redirs=COPY(c,n->redirs,n->redir_count,BwRedir);
    for(size_t i=0;q->redirs && i<n->redir_count && !c->failed;++i) {
        q->redirs[i].target=clone_word(c,n->redirs[i].target);
        q->redirs[i].heredoc_body=clone_word(c,n->redirs[i].heredoc_body);
    }
    switch(n->kind) {
    case BW_NODE_SIMPLE:
        q->as.simple.words=words(c,n->as.simple.words,n->as.simple.word_count);
        q->as.simple.assignments=COPY(c,n->as.simple.assignments,n->as.simple.assignment_count,BwAssign);
        for(size_t i=0;q->as.simple.assignments && i<n->as.simple.assignment_count && !c->failed;++i) {
            BwAssign *a=&q->as.simple.assignments[i];
            a->name=str(c,a->name);
            a->subscript=clone_word(c,a->subscript);
            a->value=clone_word(c,a->value);
            a->array_elems=words(c,a->array_elems,a->array_count);
        }
        break;
    case BW_NODE_PIPELINE:
        q->as.pipeline.cmds=COPY(c,n->as.pipeline.cmds,n->as.pipeline.cmd_count,BwNode *);
        for(size_t i=0;q->as.pipeline.cmds && i<n->as.pipeline.cmd_count && !c->failed;++i)
            q->as.pipeline.cmds[i]=clone_node(c,n->as.pipeline.cmds[i]);
        break;
    case BW_NODE_AND_OR:
        q->as.and_or.left=clone_node(c,n->as.and_or.left);
        q->as.and_or.right=clone_node(c,n->as.and_or.right);
        break;
    case BW_NODE_LIST:
        q->as.list.items=COPY(c,n->as.list.items,n->as.list.item_count,BwListItem);
        for(size_t i=0;q->as.list.items && i<n->as.list.item_count && !c->failed;++i)
            q->as.list.items[i].node=clone_node(c,n->as.list.items[i].node);
        break;
    case BW_NODE_SUBSHELL: case BW_NODE_BRACE_GROUP:
        q->as.group.body=clone_node(c,n->as.group.body); break;
    case BW_NODE_IF:
        q->as.if_stmt.branches=COPY(c,n->as.if_stmt.branches,n->as.if_stmt.branch_count,BwIfBranch);
        for(size_t i=0;q->as.if_stmt.branches && i<n->as.if_stmt.branch_count && !c->failed;++i) {
            q->as.if_stmt.branches[i].cond=clone_node(c,n->as.if_stmt.branches[i].cond);
            q->as.if_stmt.branches[i].body=clone_node(c,n->as.if_stmt.branches[i].body);
        }
        q->as.if_stmt.else_body=clone_node(c,n->as.if_stmt.else_body);
        break;
    case BW_NODE_FOR:
        q->as.for_stmt.var_name=str(c,n->as.for_stmt.var_name);
        q->as.for_stmt.items=words(c,n->as.for_stmt.items,n->as.for_stmt.item_count);
        q->as.for_stmt.body=clone_node(c,n->as.for_stmt.body);
        break;
    case BW_NODE_ARITH_FOR:
        q->as.arith_for.init=slice(c,n->as.arith_for.init);
        q->as.arith_for.cond=slice(c,n->as.arith_for.cond);
        q->as.arith_for.step=slice(c,n->as.arith_for.step);
        q->as.arith_for.body=clone_node(c,n->as.arith_for.body);
        break;
    case BW_NODE_WHILE: case BW_NODE_UNTIL:
        q->as.loop.cond=clone_node(c,n->as.loop.cond);
        q->as.loop.body=clone_node(c,n->as.loop.body);
        break;
    case BW_NODE_CASE:
        q->as.case_stmt.word=clone_word(c,n->as.case_stmt.word);
        q->as.case_stmt.items=COPY(c,n->as.case_stmt.items,n->as.case_stmt.item_count,BwCaseItem);
        for(size_t i=0;q->as.case_stmt.items && i<n->as.case_stmt.item_count && !c->failed;++i) {
            BwCaseItem *a=&q->as.case_stmt.items[i];
            a->patterns=words(c,a->patterns,a->pattern_count);
            a->body=clone_node(c,a->body);
        }
        break;
    case BW_NODE_FUNC_DEF:
        q->as.func_def.name=str(c,n->as.func_def.name);
        q->as.func_def.body=clone_node(c,n->as.func_def.body);
        break;
    case BW_NODE_COND: q->as.cond.expr=clone_cond(c,n->as.cond.expr); break;
    case BW_NODE_ARITH_CMD: q->as.arith_cmd.expr=slice(c,n->as.arith_cmd.expr); break;
    }
    return q;
}
BwPersistentAst *bw_ast_persist(const BwNode *node) {
    if(!node) return NULL;
    BwPersistentAst *p=malloc(sizeof(*p));
    if(!p) return NULL;
    bw_arena_init(&p->arena,4096);
    atomic_init(&p->refs,1);
    Clone c={&p->arena,false};
    p->root=clone_node(&c,node);
    if(c.failed) { bw_ast_release(p); return NULL; }
    return p;
}
BwPersistentAst *bw_ast_retain(BwPersistentAst *p) {
    if(p) atomic_fetch_add_explicit(&p->refs,1,memory_order_relaxed);
    return p;
}
void bw_ast_release(BwPersistentAst *p) {
    if(p && atomic_fetch_sub_explicit(&p->refs,1,memory_order_acq_rel)==1) {
        bw_arena_destroy(&p->arena); free(p);
    }
}
const BwNode *bw_ast_root(const BwPersistentAst *p) { return p?p->root:NULL; }

static void out(BwStrBuf *b,const char *s) { (void)bw_sb_append_cstr(b,s); }
static void quoted(BwStrBuf *b,BwSlice s) {
    if(!s.data) { out(b,"nil"); return; }
    out(b,"\"");
    for(size_t i=0;i<s.len;++i) {
        unsigned char c=(unsigned char)s.data[i];
        if(c=='"' || c=='\\') { (void)bw_sb_push_char(b,'\\'); (void)bw_sb_push_char(b,(char)c); }
        else if(c=='\n') out(b,"\\n");
        else if(c=='\r') out(b,"\\r");
        else if(c=='\t') out(b,"\\t");
        else if(c<32 || c==127) (void)bw_sb_appendf(b,"\\x%02x",(unsigned)c);
        else (void)bw_sb_push_char(b,(char)c);
    }
    out(b,"\"");
}
static void dump_str(BwStrBuf *b,const char *s) { quoted(b,(BwSlice){s,s?strlen(s):0}); }
static void dump_word(BwStrBuf *b,const BwWord *w);
static void dump_words(BwStrBuf *b,BwWord *const *ws,size_t count) {
    out(b,"(");
    for(size_t i=0;i<count;++i) { if(i) out(b," "); dump_word(b,ws[i]); }
    out(b,")");
}
static void dump_word(BwStrBuf *b,const BwWord *w) {
    if(!w) { out(b,"nil"); return; }
    static const char *const parts[]={"literal","escaped","squote","dquote","dollar-squote","tilde","param","cmdsub","arith","procsub-in","procsub-out"};
    out(b,w->has_quotes?"(word quoted":"(word");
    for(size_t i=0;i<w->part_count;++i) {
        const BwWordPart *p=&w->parts[i];
        out(b," ("); out(b,parts[p->kind]); out(b," ");
        if(p->kind==BW_PART_DQUOTE) dump_word(b,p->quoted);
        else if(p->kind==BW_PART_PARAM) {
            dump_str(b,p->param.name);
            (void)bw_sb_appendf(b," %d %d %d ",(int)p->param.op,p->param.length?1:0,p->param.indirect?1:0);
            dump_word(b,p->param.subscript); out(b," "); dump_word(b,p->param.arg_word);
            out(b," "); dump_word(b,p->param.replacement); out(b," ");
            if(p->param.offset && p->param.offset==p->param.arg_word) out(b,"same-arg");
            else dump_word(b,p->param.offset);
            out(b," "); dump_word(b,p->param.len);
        } else quoted(b,p->text);
        out(b,")");
    }
    out(b,")");
}
static void dump_cond(BwStrBuf *b,const BwCond *c) {
    if(!c) { out(b,"nil"); return; }
    static const char *const kinds[]={"unary","binary","and","or","not","group","word"};
    out(b,"("); out(b,kinds[c->kind]); out(b," ");
    quoted(b,c->op); out(b," "); dump_word(b,c->word); out(b," "); dump_word(b,c->rhs);
    out(b," "); dump_cond(b,c->left); out(b," "); dump_cond(b,c->right); out(b,")");
}
void bw_ast_dump(const BwNode *n,BwStrBuf *b) {
    if(!n) { out(b,"nil"); return; }
    static const char *const kinds[]={"simple","pipeline","and-or","list","subshell","brace","if","for","arith-for","while","until","case","function","cond","arith-command"};
    out(b,"("); out(b,kinds[n->kind]);
    switch(n->kind) {
    case BW_NODE_SIMPLE:
        for(size_t i=0;i<n->as.simple.assignment_count;++i) {
            const BwAssign *a=&n->as.simple.assignments[i];
            out(b," (assign "); dump_str(b,a->name);
            (void)bw_sb_appendf(b," %d %d ",a->append?1:0,a->is_array?1:0);
            dump_word(b,a->subscript); out(b," "); dump_word(b,a->value);
            out(b," "); dump_words(b,a->array_elems,a->array_count); out(b,")");
        }
        out(b," "); dump_words(b,n->as.simple.words,n->as.simple.word_count);
        break;
    case BW_NODE_PIPELINE:
        if(n->as.pipeline.negated) out(b," !");
        for(size_t i=0;i<n->as.pipeline.cmd_count;++i) { out(b," "); bw_ast_dump(n->as.pipeline.cmds[i],b); }
        break;
    case BW_NODE_AND_OR:
        out(b,n->as.and_or.op==BW_AND?" && ":" || "); bw_ast_dump(n->as.and_or.left,b);
        out(b," "); bw_ast_dump(n->as.and_or.right,b); break;
    case BW_NODE_LIST:
        for(size_t i=0;i<n->as.list.item_count;++i) {
            out(b,n->as.list.items[i].async_bg?" (async ":" (sync ");
            bw_ast_dump(n->as.list.items[i].node,b); out(b,")");
        }
        break;
    case BW_NODE_SUBSHELL: case BW_NODE_BRACE_GROUP:
        out(b," "); bw_ast_dump(n->as.group.body,b); break;
    case BW_NODE_IF:
        for(size_t i=0;i<n->as.if_stmt.branch_count;++i) {
            out(b," (branch "); bw_ast_dump(n->as.if_stmt.branches[i].cond,b);
            out(b," "); bw_ast_dump(n->as.if_stmt.branches[i].body,b); out(b,")");
        }
        out(b," "); bw_ast_dump(n->as.if_stmt.else_body,b); break;
    case BW_NODE_FOR:
        out(b," "); dump_str(b,n->as.for_stmt.var_name); out(b,n->as.for_stmt.has_in?" in ":" implicit ");
        dump_words(b,n->as.for_stmt.items,n->as.for_stmt.item_count);
        out(b," "); bw_ast_dump(n->as.for_stmt.body,b); break;
    case BW_NODE_ARITH_FOR:
        out(b," "); quoted(b,n->as.arith_for.init); out(b," "); quoted(b,n->as.arith_for.cond);
        out(b," "); quoted(b,n->as.arith_for.step); out(b," "); bw_ast_dump(n->as.arith_for.body,b); break;
    case BW_NODE_WHILE: case BW_NODE_UNTIL:
        out(b," "); bw_ast_dump(n->as.loop.cond,b); out(b," "); bw_ast_dump(n->as.loop.body,b); break;
    case BW_NODE_CASE:
        out(b," "); dump_word(b,n->as.case_stmt.word);
        for(size_t i=0;i<n->as.case_stmt.item_count;++i) {
            const BwCaseItem *a=&n->as.case_stmt.items[i];
            out(b," (arm "); dump_words(b,a->patterns,a->pattern_count); out(b," ");
            bw_ast_dump(a->body,b); (void)bw_sb_appendf(b," %d)",(int)a->term);
        }
        break;
    case BW_NODE_FUNC_DEF:
        out(b," "); dump_str(b,n->as.func_def.name); out(b," "); bw_ast_dump(n->as.func_def.body,b); break;
    case BW_NODE_COND: out(b," "); dump_cond(b,n->as.cond.expr); break;
    case BW_NODE_ARITH_CMD: out(b," "); quoted(b,n->as.arith_cmd.expr); break;
    }
    if(n->pipe_stderr) out(b," (pipe-stderr)");
    for(size_t i=0;i<n->redir_count;++i) {
        const BwRedir *r=&n->redirs[i];
        (void)bw_sb_appendf(b," (redir %d %d %d ",(int)r->kind,r->fd,r->heredoc_quoted?1:0);
        dump_word(b,r->target); out(b," "); dump_word(b,r->heredoc_body); out(b,")");
    }
    out(b,")");
}
