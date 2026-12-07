#ifndef BW_AST_H
#define BW_AST_H

#include "base/bw_arena.h"
#include "base/bw_strbuf.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct BwWord BwWord;
typedef struct BwNode BwNode;
typedef struct BwCond BwCond;

typedef enum {
    BW_PART_LITERAL, BW_PART_ESCAPED, BW_PART_SQUOTE, BW_PART_DQUOTE,
    BW_PART_DOLLAR_SQUOTE, BW_PART_TILDE, BW_PART_PARAM, BW_PART_CMDSUB,
    BW_PART_ARITH, BW_PART_PROCSUB_IN, BW_PART_PROCSUB_OUT
} BwWordPartKind;

typedef enum {
    BW_PARAM_NONE, BW_PARAM_COLON_MINUS, BW_PARAM_MINUS,
    BW_PARAM_COLON_ASSIGN, BW_PARAM_ASSIGN, BW_PARAM_COLON_QMARK,
    BW_PARAM_QMARK, BW_PARAM_COLON_PLUS, BW_PARAM_PLUS,
    BW_PARAM_TRIM_LEFT, BW_PARAM_TRIM_LEFT_LONG,
    BW_PARAM_TRIM_RIGHT, BW_PARAM_TRIM_RIGHT_LONG,
    BW_PARAM_SUB_ONE, BW_PARAM_SUB_ALL, BW_PARAM_SUB_PREFIX,
    BW_PARAM_SUB_SUFFIX, BW_PARAM_SLICE, BW_PARAM_UPPER_ONE,
    BW_PARAM_UPPER_ALL, BW_PARAM_LOWER_ONE, BW_PARAM_LOWER_ALL
} BwParamOp;

typedef struct {
    char *name;
    BwWord *subscript;
    bool length;
    bool indirect;
    BwParamOp op;
    BwWord *arg_word;
    BwWord *replacement;
    BwWord *offset;
    BwWord *len;
} BwParam;

typedef struct BwWordPart {
    BwWordPartKind kind;
    BwSlice text;
    BwWord *quoted;
    BwParam param;
} BwWordPart;

struct BwWord {
    BwWordPart *parts;
    size_t part_count;
    bool has_quotes;
};

typedef enum {
    BW_REDIR_IN, BW_REDIR_OUT, BW_REDIR_CLOBBER, BW_REDIR_APPEND,
    BW_REDIR_RDWR, BW_REDIR_DUP_IN, BW_REDIR_DUP_OUT, BW_REDIR_BOTH,
    BW_REDIR_BOTH_APPEND, BW_REDIR_HEREDOC, BW_REDIR_HEREDOC_STRIP,
    BW_REDIR_HERESTRING
} BwRedirKind;

typedef struct {
    BwRedirKind kind;
    int fd;
    BwWord *target;
    bool heredoc_quoted;
    BwWord *heredoc_body;
} BwRedir;

typedef struct {
    char *name;
    BwWord *subscript;
    bool append;
    bool is_array;
    size_t declaration_word; /* 声明参数的词索引加一；零表示普通赋值。 */
    BwWord *value;
    BwWord **array_elems;
    size_t array_count;
} BwAssign;

typedef enum { BW_AND, BW_OR } BwAndOr;
typedef enum { BW_CASE_BREAK, BW_CASE_FALLTHROUGH, BW_CASE_CONTINUE } BwCaseTerm;
typedef enum {
    BW_COND_UNARY, BW_COND_BINARY, BW_COND_AND, BW_COND_OR,
    BW_COND_NOT, BW_COND_GROUP, BW_COND_WORD
} BwCondKind;

struct BwCond {
    BwCondKind kind;
    BwSlice op;
    BwWord *word;
    BwWord *rhs;
    BwCond *left;
    BwCond *right;
};

typedef enum {
    BW_NODE_SIMPLE, BW_NODE_PIPELINE, BW_NODE_AND_OR, BW_NODE_LIST,
    BW_NODE_SUBSHELL, BW_NODE_BRACE_GROUP, BW_NODE_IF, BW_NODE_FOR,
    BW_NODE_ARITH_FOR, BW_NODE_WHILE, BW_NODE_UNTIL, BW_NODE_CASE,
    BW_NODE_FUNC_DEF, BW_NODE_COND, BW_NODE_ARITH_CMD
} BwNodeKind;

typedef struct { BwNode *node; bool async_bg; } BwListItem;
typedef struct { BwNode *cond; BwNode *body; } BwIfBranch;
typedef struct {
    BwWord **patterns;
    size_t pattern_count;
    BwNode *body;
    BwCaseTerm term;
} BwCaseItem;

struct BwNode {
    BwNodeKind kind;
    /* 所有命令节点共用重定向表；顺序即源码顺序。 */
    BwRedir *redirs;
    size_t redir_count;
    bool pipe_stderr;
    union {
        struct { BwAssign *assignments; size_t assignment_count;
                 BwWord **words; size_t word_count; } simple;
        struct { bool negated; BwNode **cmds; size_t cmd_count; } pipeline;
        struct { BwAndOr op; BwNode *left; BwNode *right; } and_or;
        struct { BwListItem *items; size_t item_count; } list;
        struct { BwNode *body; } group;
        struct { BwIfBranch *branches; size_t branch_count; BwNode *else_body; } if_stmt;
        struct { char *var_name; bool has_in; BwWord **items; size_t item_count; BwNode *body; } for_stmt;
        struct { BwSlice init, cond, step; BwNode *body; } arith_for;
        struct { BwNode *cond; BwNode *body; } loop;
        struct { BwWord *word; BwCaseItem *items; size_t item_count; } case_stmt;
        struct { char *name; BwNode *body; } func_def;
        struct { BwCond *expr; } cond;
        struct { BwSlice expr; } arith_cmd;
    } as;
};

typedef struct BwPersistentAst BwPersistentAst;
BwPersistentAst *bw_ast_persist(const BwNode *node);
BwPersistentAst *bw_ast_retain(BwPersistentAst *p);
void bw_ast_release(BwPersistentAst *p);
const BwNode *bw_ast_root(const BwPersistentAst *p);
void bw_ast_dump(const BwNode *node, BwStrBuf *out);

#endif
