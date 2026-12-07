#ifndef BW_ARITH_H
#define BW_ARITH_H
#include "base/bw_strbuf.h"
#include <stdint.h>
typedef bool (*BwArithGetVarFn)(const char *, size_t, const char *, BwStrBuf *, void *);
typedef bool (*BwArithSetVarFn)(const char *, size_t, const char *, int64_t, void *);
typedef bool (*BwArithIsAssocFn)(const char *, size_t, void *);
typedef enum { BW_ARITH_OK = 0, BW_ARITH_ERR_SYNTAX, BW_ARITH_ERR_DIV_ZERO, BW_ARITH_ERR_OVERFLOW, BW_ARITH_ERR_DEPTH, BW_ARITH_ERR_READONLY } BwArithStatus;
typedef struct { BwArithGetVarFn get_var; BwArithSetVarFn set_var; BwArithIsAssocFn is_assoc; void *userdata; bool nounset; bool (*expand_sub)(const char *, size_t, BwStrBuf *, void *); } BwArithHooks;
size_t bw_arith_subscript_end(const char *s, size_t n);
BwArithStatus bw_arith_eval(const char *expr, size_t len, const BwArithHooks *hooks, int64_t *out_val, char *err_buf, size_t err_cap);
#endif
