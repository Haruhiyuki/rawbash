#include "runtime/bw_internal.h"
#include "expand/bw_regex.h"

static bool op_is(BwSlice op, const char *s) { return op.len == strlen(s) && !memcmp(op.data, s, op.len); }
static bool unary(BwShell *sh, BwSlice op, const char *v)
{
    if (op_is(op, "-n")) return *v != 0;
    if (op_is(op, "-z")) return *v == 0;
    bool link = op_is(op, "-L") || op_is(op, "-h");
    BwStat st;
    if (!bw_pal_stat(sh->cwd, v, !link, &st)) return false;
    if (link) return st.is_symlink;
    if (op_is(op, "-e")) return st.exists;
    if (op_is(op, "-f")) return st.is_regular;
    if (op_is(op, "-d")) return st.is_dir;
    if (op_is(op, "-r")) return st.readable;
    if (op_is(op, "-w")) return st.writable;
    if (op_is(op, "-x")) return st.executable;
    if (op_is(op, "-s")) return st.size != 0;
    return false;
}
static int binary(BwShell *sh, const BwCond *c, const BwStrBuf *a, const BwStrBuf *b)
{
    BwSlice op = c->op; const char *x = bw_text(a), *y = bw_text(b);
    if (op_is(op, "==") || op_is(op, "=") || op_is(op, "!=")) {
        bool match = bw_pattern_match(y, b->len, x, a->len, sh->opts.nocasematch);
        return (match != op_is(op, "!=")) ? 0 : 1;
    }
    if (op_is(op, "=~")) {
        BwRegexGroup groups[32]; size_t n = 0;
        BwRegexStatus status = bw_regex_ere_match(y, b->len, x, a->len, sh->opts.nocasematch, groups, 32, &n);
        bw_var_unset(sh, "BASH_REMATCH"); bw_var_set_attr(sh, "BASH_REMATCH", BW_VAR_INDEXED_ARRAY, true);
        if (status == BW_REGEX_MATCH) {
            for (size_t i = 0; i < n; ++i) {
                char *v = groups[i].matched ? bw_dup(x + groups[i].start, groups[i].end - groups[i].start) : bw_dup("", 0);
                if (!v || !bw_var_array_append(sh, "BASH_REMATCH", v)) { free(v); return 2; }
                free(v);
            }
            return 0;
        }
        return status == BW_REGEX_NOMATCH ? 1 : 2;
    }
    if (op_is(op, "<")) return strcmp(x, y) < 0 ? 0 : 1;
    if (op_is(op, ">")) return strcmp(x, y) > 0 ? 0 : 1;
    int64_t l = 0, r = 0;
    if (!bw_arithmetic(sh, (BwSlice){x, a->len}, &l) || !bw_arithmetic(sh, (BwSlice){y, b->len}, &r)) return 2;
    if (op_is(op, "-eq")) return l == r ? 0 : 1;
    if (op_is(op, "-ne")) return l != r ? 0 : 1;
    if (op_is(op, "-lt")) return l < r ? 0 : 1;
    if (op_is(op, "-le")) return l <= r ? 0 : 1;
    if (op_is(op, "-gt")) return l > r ? 0 : 1;
    if (op_is(op, "-ge")) return l >= r ? 0 : 1;
    return 2;
}
BwExecResult bw_cond_eval(BwShell *sh, const BwCond *c)
{
    if (!c) return bw_result(2);
    if (c->kind == BW_COND_NOT || c->kind == BW_COND_GROUP) {
        BwExecResult r = bw_cond_eval(sh, c->left);
        if (c->kind == BW_COND_NOT && r.status < 2) r.status = !r.status;
        return r;
    }
    if (c->kind == BW_COND_AND || c->kind == BW_COND_OR) {
        BwExecResult r = bw_cond_eval(sh, c->left);
        if (r.status > 1 || (c->kind == BW_COND_AND ? r.status != 0 : r.status == 0)) return r;
        return bw_cond_eval(sh, c->right);
    }
    BwStrBuf a = {0}, b = {0}; int result = 2;
    if (bw_word(sh, c->word, &a)) {
        if (c->kind == BW_COND_WORD) result = a.len ? 0 : 1;
        else if (c->kind == BW_COND_UNARY) result = unary(sh, c->op, bw_text(&a)) ? 0 : 1;
        else {
            bool regex = op_is(c->op, "=~");
            bool pattern = regex || op_is(c->op, "==") || op_is(c->op, "=") || op_is(c->op, "!=");
            if (pattern ? bw_pattern_word(sh, c->rhs, &b, regex) : bw_word(sh, c->rhs, &b))
                result = binary(sh, c, &a, &b);
        }
    }
    bw_sb_destroy(&a); bw_sb_destroy(&b); return bw_result(result);
}
