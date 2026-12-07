#ifndef BW_EXPAND_H
#define BW_EXPAND_H
#include "frontend/bw_ast.h"
#include "expand/bw_glob.h"
#include "expand/bw_arith.h"

/* 所有输出缓冲区/list 均由调用方初始化，回调追加结果。
 * 未设置变量通过 out_is_set=false 表示，回调返回 false 表示读取错误。
 * subscript 为 NULL 或 NUL 结尾的下标表达式；get_home 的空 user 表示当前用户。 */
typedef struct {
    bool (*get_var)(const char *name, size_t name_len, const char *subscript,
                    BwStrBuf *out_val, bool *out_is_set, void *ud);
    bool (*set_var)(const char *name, size_t name_len, const char *subscript,
                    const char *val, size_t val_len, void *ud);
    bool (*get_array_all)(const char *name, size_t name_len, BwStrList *out_list,
                          bool *out_is_set, void *ud);
    bool (*get_array_keys)(const char *name, size_t name_len, BwStrList *out_list, bool *out_is_set, void *ud);
    bool (*is_assoc_array)(const char *name, size_t name_len, void *ud);
    bool (*get_var_length)(const char *name, size_t name_len, const char *subscript,
                           size_t *out_len, void *ud);
    bool (*get_special)(const char *name, BwStrBuf *out, void *ud);
    bool (*run_cmdsub)(const char *src, size_t len, BwStrBuf *out, int *out_status, void *ud);
    bool (*run_procsub)(bool for_read, const char *src, size_t len, BwStrBuf *out_path, void *ud);
    const char *(*get_cwd)(void *ud);
    bool (*get_home)(const char *user, BwStrBuf *out, void *ud);
    void *userdata;
    bool nounset, noglob, nullglob, dotglob, globstar, nocaseglob, braceexpand;
} BwExpandHooks;
typedef enum {
    BW_EXP_OK = 0, BW_EXP_ERR_UNBOUND, BW_EXP_ERR_BAD_SUB, BW_EXP_ERR_ARITH,
    BW_EXP_ERR_CMDSUB, BW_EXP_ERR_READONLY, BW_EXP_ERR_AMBIGUOUS_REDIR, BW_EXP_ERR_OOM
} BwExpandStatus;
BwExpandStatus bw_expand_arithmetic(BwSlice expr, const BwExpandHooks *hooks, int64_t *out, char *err, size_t cap);
BwExpandStatus bw_expand_words(BwWord *const *words, size_t word_count, const BwExpandHooks *hooks,
                               BwStrList *out_fields, char *err_buf, size_t err_cap);
BwExpandStatus bw_expand_single(const BwWord *word, const BwExpandHooks *hooks, bool allow_tilde,
                                BwStrBuf *out, char *err_buf, size_t err_cap);
BwExpandStatus bw_expand_redir(const BwWord *word, const BwExpandHooks *hooks, BwStrBuf *out,
                               char *err_buf, size_t err_cap);
BwExpandStatus bw_expand_heredoc(const BwWord *body, const BwExpandHooks *hooks, BwStrBuf *out,
                                 char *err_buf, size_t err_cap);
#endif
