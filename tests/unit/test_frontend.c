#include "frontend/bw_parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if(!(c)) { fprintf(stderr,"%s:%d：检查失败：%s\n",__FILE__,__LINE__,#c); exit(1); } } while(0)

static bool eq(BwSlice s,const char *str) { return s.len==strlen(str) && s.data && !memcmp(s.data,str,s.len); }
static BwNode *parse_opts(BwArena *a,const char *s,const BwParseOpts *opts) {
    BwParseResult r=bw_parse_script(a,s,strlen(s),opts);
    if(r.status!=BW_PARSE_OK) fprintf(stderr,"解析失败（%d）%u:%u：%s\n源码：%s\n",(int)r.status,(unsigned)r.err_line,(unsigned)r.err_col,r.err_msg,s);
    CHECK(r.status==BW_PARSE_OK && r.root && r.root->kind==BW_NODE_LIST);
    return r.root;
}
static BwNode *parse(BwArena *a,const char *s) { return parse_opts(a,s,NULL); }
static BwNode *item(BwNode *n,size_t i) {
    CHECK(n->kind==BW_NODE_LIST && i<n->as.list.item_count);
    return n->as.list.items[i].node;
}
static BwWord *arg(BwNode *n,size_t i) {
    CHECK(n->kind==BW_NODE_SIMPLE && i<n->as.simple.word_count);
    return n->as.simple.words[i];
}
static BwWordPart *part(BwWord *w,size_t i,BwWordPartKind k) {
    CHECK(w && i<w->part_count && w->parts[i].kind==k);
    return &w->parts[i];
}
static void words_test(BwArena *a) {
    BwNode *r=parse(a,"i=0; printf '%s\\n' \"$((i+=1))${i}\" '' \"\" a\\ b $'a\\n\\x42\\u4e2d' ~/x ~user/y $x $1 $@ $* $? $$ $# `echo hi`");
    CHECK(item(r,0)->as.simple.assignment_count==1);
    BwNode *n=item(r,1);
    BwWord *dq=part(arg(n,2),0,BW_PART_DQUOTE)->quoted;
    CHECK(dq->part_count==2 && eq(part(dq,0,BW_PART_ARITH)->text,"i+=1"));
    CHECK(!strcmp(part(dq,1,BW_PART_PARAM)->param.name,"i"));
    CHECK(eq(part(arg(n,1),0,BW_PART_SQUOTE)->text,"%s\\n"));
    CHECK(arg(n,3)->has_quotes && eq(part(arg(n,3),0,BW_PART_SQUOTE)->text,""));
    CHECK(arg(n,4)->has_quotes && !part(arg(n,4),0,BW_PART_DQUOTE)->quoted->part_count);
    CHECK(eq(part(arg(n,5),1,BW_PART_ESCAPED)->text," "));
    CHECK(eq(part(arg(n,6),0,BW_PART_DOLLAR_SQUOTE)->text,"a\nB中"));
    CHECK(eq(part(arg(n,7),0,BW_PART_TILDE)->text,"~"));
    CHECK(eq(part(arg(n,8),0,BW_PART_TILDE)->text,"~user"));
    const char *params[]={"x","1","@","*","?","$","#"};
    for(size_t i=0;i<7;++i) CHECK(!strcmp(part(arg(n,9+i),0,BW_PART_PARAM)->param.name,params[i]));
    CHECK(eq(part(arg(n,16),0,BW_PART_CMDSUB)->text,"echo hi"));
    n=item(parse(a,"echo 'a\nb' \"a\nb\" a\\\nb \"\\q\""),0);
    CHECK(eq(part(arg(n,1),0,BW_PART_SQUOTE)->text,"a\nb"));
    CHECK(eq(part(part(arg(n,2),0,BW_PART_DQUOTE)->quoted,0,BW_PART_LITERAL)->text,"a\nb"));
    CHECK(!arg(n,3)->has_quotes);
}
static void params_test(BwArena *a) {
    const struct { const char *src; BwParamOp op; } cases[]={
        {"${x}",BW_PARAM_NONE},{"${x:-y}",BW_PARAM_COLON_MINUS},{"${x-y}",BW_PARAM_MINUS},
        {"${x:=y}",BW_PARAM_COLON_ASSIGN},{"${x=y}",BW_PARAM_ASSIGN},
        {"${x:?y}",BW_PARAM_COLON_QMARK},{"${x?y}",BW_PARAM_QMARK},{"${x:+y}",BW_PARAM_COLON_PLUS},{"${x+y}",BW_PARAM_PLUS},
        {"${x#y}",BW_PARAM_TRIM_LEFT},{"${x##y}",BW_PARAM_TRIM_LEFT_LONG},
        {"${x%y}",BW_PARAM_TRIM_RIGHT},{"${x%%y}",BW_PARAM_TRIM_RIGHT_LONG},
        {"${x/y/z}",BW_PARAM_SUB_ONE},{"${x//y/z}",BW_PARAM_SUB_ALL},{"${x/#y/z}",BW_PARAM_SUB_PREFIX},{"${x/%y/z}",BW_PARAM_SUB_SUFFIX},
        {"${x: -2:1}",BW_PARAM_SLICE},{"${x^y}",BW_PARAM_UPPER_ONE},{"${x^^y}",BW_PARAM_UPPER_ALL},
        {"${x,y}",BW_PARAM_LOWER_ONE},{"${x,,y}",BW_PARAM_LOWER_ALL}
    };
    for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        char s[256]; (void)snprintf(s,sizeof(s),"echo %s",cases[i].src);
        BwParam *p=&part(arg(item(parse(a,s),0),1),0,BW_PART_PARAM)->param;
        CHECK(!strcmp(p->name,"x") && p->op==cases[i].op);
        if(p->op!=BW_PARAM_NONE) CHECK(p->arg_word);
        if(p->op>=BW_PARAM_SUB_ONE && p->op<=BW_PARAM_SUB_SUFFIX) CHECK(eq(part(p->replacement,0,BW_PART_LITERAL)->text,"z"));
        if(p->op==BW_PARAM_SLICE) {
            CHECK(eq(part(p->offset,0,BW_PART_LITERAL)->text," -2"));
            CHECK(eq(part(p->len,0,BW_PART_LITERAL)->text,"1"));
        }
    }
    BwNode *n=item(parse(a,"echo ${#arr[@]} ${arr[0]} ${arr[*]} ${a:-\"$(echo hi)\"} ${10}"),0);
    BwParam *p=&part(arg(n,1),0,BW_PART_PARAM)->param;
    CHECK(p->length && !strcmp(p->name,"arr") && eq(part(p->subscript,0,BW_PART_LITERAL)->text,"@"));
    CHECK(eq(part(part(arg(n,2),0,BW_PART_PARAM)->param.subscript,0,BW_PART_LITERAL)->text,"0"));
    CHECK(eq(part(part(arg(n,3),0,BW_PART_PARAM)->param.subscript,0,BW_PART_LITERAL)->text,"*"));
    CHECK(eq(part(part(part(arg(n,4),0,BW_PART_PARAM)->param.arg_word,0,BW_PART_DQUOTE)->quoted,0,BW_PART_CMDSUB)->text,"echo hi"));
    CHECK(!strcmp(part(arg(n,5),0,BW_PART_PARAM)->param.name,"10"));
}
static void redir_test(BwArena *a) {
    BwNode *r=parse(a,"cat <<A; cat <<- 'B' 3<<<\"hi\"\n$x $(echo hi) $((1+2))\nA\n\t$y\n  z\n\tB\ncat <<\"C\" <<\\D\n$foo\nC\n$bar\nD\n");
    BwNode *n=item(r,0);
    CHECK(n->redir_count==1 && !n->redirs[0].heredoc_quoted);
    BwWord *body=n->redirs[0].heredoc_body;
    CHECK(body->part_count==6);
    CHECK(part(body,0,BW_PART_PARAM) && part(body,2,BW_PART_CMDSUB) && part(body,4,BW_PART_ARITH));
    n=item(r,1);
    CHECK(n->redir_count==2 && n->redirs[0].kind==BW_REDIR_HEREDOC_STRIP && n->redirs[0].heredoc_quoted);
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"$y\n  z\n"));
    CHECK(n->redirs[1].kind==BW_REDIR_HERESTRING && n->redirs[1].fd==3 && n->redirs[1].target->has_quotes);
    n=item(r,2);
    CHECK(n->redirs[0].heredoc_quoted && n->redirs[1].heredoc_quoted);
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"$foo\n"));
    CHECK(eq(part(n->redirs[1].heredoc_body,0,BW_PART_LITERAL)->text,"$bar\n"));
    n=item(parse(a,"echo <in >out >|a >>b <>c 0<&3 2>&1 &>d &>>e"),0);
    const BwRedirKind rs[]={BW_REDIR_IN,BW_REDIR_OUT,BW_REDIR_CLOBBER,BW_REDIR_APPEND,BW_REDIR_RDWR,BW_REDIR_DUP_IN,BW_REDIR_DUP_OUT,BW_REDIR_BOTH,BW_REDIR_BOTH_APPEND};
    CHECK(n->redir_count==sizeof(rs)/sizeof(rs[0]));
    for(size_t i=0;i<n->redir_count;++i) CHECK(n->redirs[i].kind==rs[i]);
    CHECK(n->redirs[0].fd==-1 && n->redirs[5].fd==0 && n->redirs[6].fd==2);
    n=item(parse(a,"cat <<$x\nhi\n$x\n"),0);
    CHECK(!n->redirs[0].heredoc_quoted);
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"hi\n"));
}
static void cmdsub_test(BwArena *a) {
    const char *inner="case x in a) echo ')';; x) echo \"$(echo hi)\";; esac # )\n";
    char s[512]; (void)snprintf(s,sizeof(s),"echo \"$(%s)\"",inner);
    BwWord *w=part(arg(item(parse(a,s),0),1),0,BW_PART_DQUOTE)->quoted;
    CHECK(eq(part(w,0,BW_PART_CMDSUB)->text,inner));
    w=arg(item(parse(a,"echo $(cat <<EOF\n)\nEOF\n)"),0),1);
    CHECK(eq(part(w,0,BW_PART_CMDSUB)->text,"cat <<EOF\n)\nEOF\n"));
}
static void compounds_test(BwArena *a) {
    BwNode *r=parse(a,"! a | b && c || d & (echo hi) >x; { echo bye; } <x\n"
        "if a; then b; elif c; then d; else e; fi 2>err\n"
        "for x in a b; do echo $x; done\nfor x; do :; done\n"
        "for ((i=0;i<3;i++)); do :; done\n"
        "while a; do b; done; until c; do d; done\n"
        "case x in (a|b) c;; x) y;& z) q;;& esac\n"
        "f() { echo f; }; function g { echo g; }\n"
        "[[ -n \"$x\" && ! ( $a == b || $c != d ) ]]\n"
        "(( x+=1 ))");
    BwNode *n=item(r,0);
    CHECK(r->as.list.items[0].async_bg && n->kind==BW_NODE_AND_OR && n->as.and_or.op==BW_OR);
    n=n->as.and_or.left;
    CHECK(n->as.and_or.op==BW_AND && n->as.and_or.left->as.pipeline.negated && n->as.and_or.left->as.pipeline.cmd_count==2);
    CHECK(item(r,1)->kind==BW_NODE_SUBSHELL && item(r,1)->redir_count==1);
    CHECK(item(r,2)->kind==BW_NODE_BRACE_GROUP && item(r,2)->redir_count==1);
    n=item(r,3); CHECK(n->kind==BW_NODE_IF && n->as.if_stmt.branch_count==2 && n->as.if_stmt.else_body && n->redir_count==1);
    n=item(r,4); CHECK(n->kind==BW_NODE_FOR && n->as.for_stmt.has_in && n->as.for_stmt.item_count==2);
    n=item(r,5); CHECK(n->kind==BW_NODE_FOR && !n->as.for_stmt.has_in);
    n=item(r,6); CHECK(n->kind==BW_NODE_ARITH_FOR && eq(n->as.arith_for.init,"i=0") && eq(n->as.arith_for.cond,"i<3") && eq(n->as.arith_for.step,"i++"));
    CHECK(item(r,7)->kind==BW_NODE_WHILE && item(r,8)->kind==BW_NODE_UNTIL);
    n=item(r,9); CHECK(n->kind==BW_NODE_CASE && n->as.case_stmt.item_count==3 && n->as.case_stmt.items[0].pattern_count==2);
    CHECK(n->as.case_stmt.items[1].term==BW_CASE_FALLTHROUGH && n->as.case_stmt.items[2].term==BW_CASE_CONTINUE);
    CHECK(item(r,10)->kind==BW_NODE_FUNC_DEF && !strcmp(item(r,10)->as.func_def.name,"f"));
    CHECK(item(r,11)->kind==BW_NODE_FUNC_DEF && !strcmp(item(r,11)->as.func_def.name,"g"));
    n=item(r,12); CHECK(n->kind==BW_NODE_COND);
    BwCond *c=n->as.cond.expr;
    CHECK(c->kind==BW_COND_AND && c->left->kind==BW_COND_UNARY && c->right->kind==BW_COND_NOT);
    CHECK(c->right->left->kind==BW_COND_GROUP && c->right->left->left->kind==BW_COND_OR);
    CHECK(c->right->left->left->left->kind==BW_COND_BINARY);
    n=item(r,13); CHECK(n->kind==BW_NODE_ARITH_CMD && eq(n->as.arith_cmd.expr," x+=1 "));
}
static const char *alias(const char *s,size_t n,void *u) {
    CHECK(u!=NULL);
    if(n==4 && !memcmp(s,"tail",n)) return "echo x\\\n";
    if(n==2 && !memcmp(s,"ll",n)) return "echo long";
    if(n==1 && *s=='a') return "b";
    if(n==1 && *s=='b') return "a";
    if(n==1 && *s=='e') return "echo ";
    if(n==1 && *s=='x') return "expanded";
    if(n==1 && *s=='g') return "echo one; echo two";
    if(n==1 && *s=='q') return "q; q";
    return NULL;
}
static void continuation_test(BwArena *a) {
    BwParseOpts opts={0}; opts.alias_fn=alias; opts.alias_userdata=a;
    BwNode *n=item(parse_opts(a,"l\\\r\nl", &opts),0);
    CHECK(eq(part(arg(n,1),0,BW_PART_LITERAL)->text,"long"));
    n=item(parse(a,"echo a\\\r\nb 'a\\\r\nb' $'a\\\nb' \"a\\\r\nb\" a\\\r"),0);
    CHECK(arg(n,1)->part_count==1 && eq(part(arg(n,1),0,BW_PART_LITERAL)->text,"ab"));
    CHECK(eq(part(arg(n,2),0,BW_PART_SQUOTE)->text,"a\\\r\nb"));
    CHECK(eq(part(arg(n,3),0,BW_PART_DOLLAR_SQUOTE)->text,"a\\\nb"));
    CHECK(eq(part(part(arg(n,4),0,BW_PART_DQUOTE)->quoted,0,BW_PART_LITERAL)->text,"ab"));
    CHECK(eq(part(arg(n,5),1,BW_PART_ESCAPED)->text,"\r"));
    BwParseResult alias_tail=bw_parse_script(a,"tail",4,&opts);
    CHECK(alias_tail.status==BW_PARSE_OK && !alias_tail.trailing_continuation);
    n=item(parse(a,"echo `printf a\\\r\nb`"),0);
    CHECK(eq(part(arg(n,1),0,BW_PART_CMDSUB)->text,"printf ab"));
    n=item(parse(a,"read x <<'E'\na\\\r\nb\nE\n"),0);
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"a\\\r\nb\n"));
    const char *bad="echo )\\\n";
    CHECK(bw_parse_probe(a,bad,strlen(bad),NULL).status==BW_PARSE_ERROR);
    CHECK(bw_parse_probe(a,"a[(1+\\\n",7,NULL).status==BW_PARSE_INCOMPLETE);
    CHECK(bw_parse_probe(a,"f() i\\\n",7,NULL).status==BW_PARSE_INCOMPLETE);
    CHECK(bw_parse_script(a,"f() i\\\n",7,NULL).status==BW_PARSE_ERROR);
    const char *tails[]={"echo x\\\r\n","\\\n","# comment\\\n","echo \\\\\n","echo )\\\n","echo <<E\nE\\\n"};
    for(size_t i=0;i<sizeof(tails)/sizeof(*tails);++i) {
        BwParseResult r=bw_parse_script(a,tails[i],strlen(tails[i]),NULL);
        CHECK(r.trailing_continuation==(i<2 || i==5));
        if(i==4) CHECK(r.status==BW_PARSE_ERROR);
    }
    parse(a,"i\\\nf true; th\\\nen echo ok; f\\\ni");
    parse(a,"case x in x) echo x;\\\n; esac");
    parse(a,"echo x 2\\\n>\\\n&1 >\\\n>out |\\\n& echo <\\\n(echo ok) >\\\n(echo ok)");
    parse(a,"echo $(echo a\\\nb) $\\\n{a\\\nb} $\\\n(\\\n(1+2)\\\n)");
    n=item(parse(a,"read x <\\\n<-E\n\ta\\\r\n\tb\nE\n"),0);
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"a\tb\n"));
}

static void assignments_alias_test(BwArena *a) {
    BwNode *n=item(parse(a,"a=1 a+=2 b=(x y \"z z\") a[0]=v empty= home=~/x echo ok a=arg"),0);
    CHECK(n->as.simple.assignment_count==6 && n->as.simple.word_count==3);
    BwAssign *as=n->as.simple.assignments;
    CHECK(!strcmp(as[0].name,"a") && as[1].append);
    CHECK(as[2].is_array && as[2].array_count==3 && as[2].array_elems[2]->has_quotes);
    CHECK(eq(part(as[3].subscript,0,BW_PART_LITERAL)->text,"0"));
    CHECK(!as[4].value->part_count && part(as[5].value,0,BW_PART_TILDE));
    BwParseOpts opts={0}; opts.alias_fn=alias; opts.alias_userdata=a;
    BwNode *r=parse_opts(a,"ll x; 'll'; a; e x; g; q",&opts);
    CHECK(eq(part(arg(item(r,0),0),0,BW_PART_LITERAL)->text,"echo"));
    CHECK(eq(part(arg(item(r,0),1),0,BW_PART_LITERAL)->text,"long"));
    CHECK(eq(part(arg(item(r,0),2),0,BW_PART_LITERAL)->text,"x"));
    CHECK(eq(part(arg(item(r,1),0),0,BW_PART_SQUOTE)->text,"ll"));
    CHECK(eq(part(arg(item(r,2),0),0,BW_PART_LITERAL)->text,"a"));
    CHECK(eq(part(arg(item(r,3),1),0,BW_PART_LITERAL)->text,"expanded"));
    CHECK(r->as.list.item_count==8);
}
static void errors_test(BwArena *a) {
    const char *incomplete[]={"echo 'x","echo \"x","echo $(a","echo ${x","echo $((1","if a; then b;","cat <<EOF\nx\n","a |","{ a;","a=(x","echo \\"};
    for(size_t i=0;i<sizeof(incomplete)/sizeof(incomplete[0]);++i) {
        BwParseResult r=bw_parse_script(a,incomplete[i],strlen(incomplete[i]),NULL);
        if(r.status!=BW_PARSE_INCOMPLETE) fprintf(stderr,"未返回 incomplete：%s（%d，%s）\n",incomplete[i],(int)r.status,r.err_msg);
        CHECK(r.status==BW_PARSE_INCOMPLETE && !r.root && r.err_line && r.err_col);
    }
    const char *bad[]={"a ; ; b","then","a > ;","echo )","[[ ]]","for 7; do :; done"};
    for(size_t i=0;i<sizeof(bad)/sizeof(bad[0]);++i) CHECK(bw_parse_script(a,bad[i],strlen(bad[i]),NULL).status==BW_PARSE_ERROR);
    BwParseOpts opts={0}; opts.max_depth=4;
    const char *deep="( ( ( ( ( echo x ) ) ) ) )";
    CHECK(bw_parse_script(a,deep,strlen(deep),&opts).status==BW_PARSE_ERROR);
    CHECK(bw_parse_script(a,"# 注释\n",strlen("# 注释\n"),NULL).status==BW_PARSE_EOF);
    opts.strip_crlf=true; opts.max_depth=0;
    BwNode *n=item(parse_opts(a,"echo \"a\r\nb\"\r\ncat\r",&opts),0);
    CHECK(eq(part(part(arg(n,1),0,BW_PART_DQUOTE)->quoted,0,BW_PART_LITERAL)->text,"a\nb"));
}
static void edge_test(BwArena *a) {
    BwNode *n=item(parse(a,"a=() a[1 + 2]=x a[(2+3)]+=v"),0);
    CHECK(n->as.simple.assignment_count==3 && n->as.simple.assignments[0].is_array);
    CHECK(n->as.simple.assignments[0].array_count==0);
    CHECK(eq(part(n->as.simple.assignments[1].subscript,0,BW_PART_LITERAL)->text,"1 + 2"));
    CHECK(eq(part(n->as.simple.assignments[2].subscript,0,BW_PART_LITERAL)->text,"(2+3)"));
    n=item(parse(a,"[[ ( a =~ ^(a|b)$ ) && a<b ]]"),0);
    CHECK(n->as.cond.expr->kind==BW_COND_AND);
    CHECK(n->as.cond.expr->left->left->kind==BW_COND_BINARY);
    CHECK(eq(n->as.cond.expr->left->left->op,"=~"));
    CHECK(eq(n->as.cond.expr->right->op,"<"));
    n=item(parse(a,"echo ${x:${y:-1}:2} ${arr[a[0]]} \"${x:-'abc'}\""),0);
    BwParam *p=&part(arg(n,1),0,BW_PART_PARAM)->param;
    CHECK(p->op==BW_PARAM_SLICE && part(p->offset,0,BW_PART_PARAM));
    CHECK(eq(part(part(arg(n,2),0,BW_PART_PARAM)->param.subscript,0,BW_PART_LITERAL)->text,"a[0]"));
    p=&part(part(arg(n,3),0,BW_PART_DQUOTE)->quoted,0,BW_PART_PARAM)->param;
    CHECK(eq(part(p->arg_word,0,BW_PART_LITERAL)->text,"'abc'"));
    n=item(parse(a,"cat <<$(echo x)\nhi\n$(echo x)\n"),0);
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"hi\n"));
    n=item(parse(a,"f() { :; } <<EOF\nhi\nEOF\n"),0);
    CHECK(n->kind==BW_NODE_FUNC_DEF && n->redir_count==1 && n->as.func_def.body->redir_count==0);
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"hi\n"));
    const char *bad="[[ a == ]]";
    CHECK(bw_parse_script(a,bad,strlen(bad),NULL).status==BW_PARSE_ERROR);
}
static void procsub_test(BwArena *a) {
    BwNode *n=item(parse(a,"echo <(echo hi) >(cat) --arg=<(echo hi) 2<(echo two) \"<(literal)\" '<(literal)'"),0);
    CHECK(eq(part(arg(n,1),0,BW_PART_PROCSUB_IN)->text,"echo hi"));
    CHECK(eq(part(arg(n,2),0,BW_PART_PROCSUB_OUT)->text,"cat"));
    CHECK(eq(part(arg(n,3),0,BW_PART_LITERAL)->text,"--arg="));
    CHECK(eq(part(arg(n,3),1,BW_PART_PROCSUB_IN)->text,"echo hi"));
    CHECK(eq(part(arg(n,4),1,BW_PART_PROCSUB_IN)->text,"echo two"));
    CHECK(eq(part(part(arg(n,5),0,BW_PART_DQUOTE)->quoted,0,BW_PART_LITERAL)->text,"<(literal)"));
    CHECK(eq(part(arg(n,6),0,BW_PART_SQUOTE)->text,"<(literal)"));
    n=item(parse(a,"read -r x < <(echo \"$(echo a)\" $((1+2)) <(echo b) # )\n)"),0);
    CHECK(n->redir_count==1 && n->redirs[0].kind==BW_REDIR_IN);
    CHECK(eq(part(n->redirs[0].target,0,BW_PART_PROCSUB_IN)->text,"echo \"$(echo a)\" $((1+2)) <(echo b) # )\n"));
    n=item(parse(a,"cat << <(echo hi)\nbody\n<(echo hi)\n"),0);
    CHECK(n->redir_count==1 && eq(part(n->redirs[0].target,0,BW_PART_LITERAL)->text,"<(echo hi)"));
    CHECK(eq(part(n->redirs[0].heredoc_body,0,BW_PART_LITERAL)->text,"body\n"));
    n=item(parse(a,"echo \"${v:1<(b)}\""),0);
    BwParam *slice=&part(part(arg(n,1),0,BW_PART_DQUOTE)->quoted,0,BW_PART_PARAM)->param;
    CHECK(slice->op==BW_PARAM_SLICE && eq(part(slice->offset,0,BW_PART_LITERAL)->text,"1<(b)"));
    const char *incomplete[]={"echo <(unclosed","echo >((echo hi)","echo <(echo \"$(echo hi)\""};
    for(size_t i=0;i<sizeof(incomplete)/sizeof(incomplete[0]);++i)
        CHECK(bw_parse_script(a,incomplete[i],strlen(incomplete[i]),NULL).status==BW_PARSE_INCOMPLETE);
    const char *invalid[]={"echo < (echo hi)","echo \\<(echo hi)"};
    for(size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i)
        CHECK(bw_parse_script(a,invalid[i],strlen(invalid[i]),NULL).status==BW_PARSE_ERROR);
}
static void persistence_test(BwArena *a) {
    BwNode *n=parse(a,"function f { a=(x y); a[0]=${x:-\"$(echo hi)\"}; if [[ -n $x ]]; then cat <(echo hi) >(cat) <<EOF\n$x\nEOF\nelse for ((i=0;i<3;i++)); do :; done; fi; } >out");
    BwStrBuf before,after; bw_sb_init(&before); bw_sb_init(&after);
    bw_ast_dump(n,&before);
    BwPersistentAst *p=bw_ast_persist(n);
    CHECK(p && bw_ast_retain(p)==p && bw_ast_root(p)!=n);
    bw_arena_reset(a);
    (void)parse(a,"echo overwrite");
    bw_ast_release(p);
    bw_ast_dump(bw_ast_root(p),&after);
    CHECK(before.len==after.len && !memcmp(before.data,after.data,before.len));
    bw_ast_release(p); bw_sb_destroy(&before); bw_sb_destroy(&after);
}
int main(void) {
    BwArena a; bw_arena_init(&a,4096);
    words_test(&a); params_test(&a); redir_test(&a); cmdsub_test(&a); procsub_test(&a);
    continuation_test(&a);
    compounds_test(&a); assignments_alias_test(&a); errors_test(&a); edge_test(&a); persistence_test(&a);
    bw_arena_destroy(&a);
    puts("前端单元测试全部通过");
    return 0;
}
