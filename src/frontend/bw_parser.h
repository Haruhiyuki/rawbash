#ifndef BW_PARSER_H
#define BW_PARSER_H
#include "frontend/bw_ast.h"
#include <stdint.h>

typedef const char *(*BwAliasLookupFn)(const char *name, size_t len, void *userdata);
typedef enum { BW_PARSE_OK = 0, BW_PARSE_EOF, BW_PARSE_INCOMPLETE, BW_PARSE_ERROR } BwParseStatus;
typedef struct {
    BwAliasLookupFn alias_fn;
    void *alias_userdata;
    bool strip_crlf;
    uint32_t max_depth;
} BwParseOpts;
typedef struct {
    BwParseStatus status;
    BwNode *root;
    uint32_t err_line;
    uint32_t err_col;
    char err_msg[256];
    bool trailing_continuation;
} BwParseResult;
BwParseResult bw_parse_script(BwArena *arena, const char *src, size_t len, const BwParseOpts *opts);
BwParseResult bw_parse_probe(BwArena *arena, const char *src, size_t len, const BwParseOpts *opts);
#endif
