#ifndef BW_LEXER_H
#define BW_LEXER_H
#include "frontend/bw_parser.h"

typedef enum {
    TK_EOF, TK_WORD, TK_NL, TK_SEMI, TK_AMP, TK_AND, TK_OR, TK_PIPE, TK_PIPE_ERR,
    TK_LP, TK_RP, TK_DSEMI, TK_FALL, TK_CONT, TK_REDIR, TK_ARITH
} BwTokenKind;

typedef struct {
    BwTokenKind kind;
    const char *raw;
    size_t len;
    BwSlice spelling;
    BwWord *word;
    BwRedirKind redir;
    int fd;
} BwToken;

typedef struct BwLex BwLex;
struct BwLex {
    BwArena *arena;
    const char *src;
    size_t len, pos;
    const char *main_src;
    size_t main_len;
    bool probe_mode;
    unsigned char *removed;
    BwParseResult *result;
    BwParseOpts opts;
    uint32_t depth;
    bool cond_mode;
    bool delim_mode;
    bool regex_mode;
    bool assignment_mode;
};

size_t bw_continuation_len(const char *s, size_t n);
void bw_lex_note_tail(BwLex *l);
void bw_lex_fail(BwLex *l, BwParseStatus status, const char *msg);
void *bw_lex_alloc(BwLex *l, size_t n, size_t align);
void *bw_lex_grow(BwLex *l, void *data, size_t count, size_t size, size_t align);
BwSlice bw_lex_slice(BwLex *l, const char *s, size_t n);
bool bw_lex_enter(BwLex *l);
bool bw_lex_name_start(char c);
bool bw_lex_name_char(char c);
BwToken bw_lex_next(BwLex *l);
BwWord *bw_lex_word(BwLex *l, const char *stops, bool whole, bool heredoc);
BwWord *bw_lex_span(BwLex *l, const char *s, size_t n, bool heredoc);
BwSlice bw_lex_arith(BwLex *l);
bool bw_parse_cmdsub(BwLex *l, size_t *end);
#define BW_NEW(l,T) ((T *)bw_lex_alloc((l),sizeof(T),_Alignof(T)))
#define BW_PUSH(l,ptr,count,T) (((ptr) = (T *)bw_lex_grow((l),(ptr),(count),sizeof(T),_Alignof(T))) ? &(ptr)[(count)++] : NULL)
#endif
