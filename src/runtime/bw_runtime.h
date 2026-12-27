#ifndef BW_RUNTIME_H
#define BW_RUNTIME_H
#include "frontend/bw_ast.h"
#include "expand/bw_glob.h"
#include "pal/bw_pal.h"
#include "lineedit/bw_lineedit.h"

#define BW_MAX_FDS 64
typedef enum {
    BW_FLOW_NORMAL = 0, BW_FLOW_EXIT_SHELL, BW_FLOW_RETURN,
    BW_FLOW_BREAK, BW_FLOW_CONTINUE, BW_FLOW_CANCELLED
} BwFlowKind;
typedef struct { BwFlowKind flow; int status; int jump_levels; } BwExecResult;
typedef struct BwShell BwShell;
typedef struct BwVar BwVar;
typedef enum {
    BW_VAR_EXPORT = 1, BW_VAR_READONLY = 2, BW_VAR_INTEGER = 4,
    BW_VAR_INDEXED_ARRAY = 8, BW_VAR_ASSOC_ARRAY = 16
} BwVarAttr;
typedef struct {
    bool errexit, nounset, xtrace, pipefail, noglob, noclobber, interactive;
    bool nullglob, dotglob, globstar, nocaseglob, nocasematch, braceexpand, lastpipe, cdspell, igncr;
} BwShellOpts;
typedef BwExecResult (*BwBuiltinFn)(BwShell *, int, const char *const *);
typedef BwBuiltinFn (*BwBuiltinLookupFn)(const char *, size_t);
typedef bool (*BwVarIterFn)(const char *, const BwVar *, void *);
typedef bool (*BwNameIterFn)(const char *, const char *, void *);

const char *bw_var_get(const BwShell *, const char *);
bool bw_var_set(BwShell *, const char *, const char *);
bool bw_var_unset(BwShell *, const char *);
bool bw_var_set_attr(BwShell *, const char *, unsigned, bool);
unsigned bw_var_get_attr(const BwShell *, const char *);
bool bw_var_declare_global(BwShell *, const char *, const char *, unsigned, unsigned);
bool bw_var_declare_local(BwShell *, const char *);
bool bw_var_array_set(BwShell *, const char *, const char *, const char *);
const char *bw_var_array_get(const BwShell *, const char *, const char *);
bool bw_var_array_clear(BwShell *, const char *, unsigned);
bool bw_var_array_unset(BwShell *, const char *, const char *);
bool bw_var_array_append(BwShell *, const char *, const char *);
bool bw_var_array_all(const BwShell *, const char *, BwStrList *);
size_t bw_var_array_len(const BwShell *, const char *);
bool bw_var_array_keys(const BwShell *, const char *, BwStrList *);
/* 返回调用方释放的数组，字符串借用 shell 或 extra 的存储。 */
bool bw_var_iter_exports(const BwShell *, const BwEnvKV *, size_t, BwEnvKV **, size_t *);
void bw_var_iter(const BwShell *, BwVarIterFn, void *);
const char *bw_var_value(const BwVar *);
unsigned bw_var_attrs(const BwVar *);

BwFd *bw_ctx_get_fd(BwShell *, int);
void bw_ctx_set_fd(BwShell *, int, BwFd *);
ptrdiff_t bw_ctx_write_fd(BwShell *, int, const void *, size_t);
ptrdiff_t bw_ctx_printf_fd(BwShell *, int, const char *, ...);
BwShell *bw_shell_create(void);
const BwAssign *bw_shell_compound_arg(const BwShell *sh, const char *const *argv, size_t index);
bool bw_shell_assign_compound(BwShell *sh, const BwAssign *a, bool global);
void bw_reap_background(BwShell *sh);
typedef struct { unsigned id; uint32_t pid; bool done; int status; const char *desc; } BwJobInfo;
typedef bool (*BwJobIterFn)(const BwJobInfo *info, void *ud);
void bw_shell_iter_jobs(BwShell *sh, BwJobIterFn cb, void *ud);
int bw_shell_wait(BwShell *sh, const char *const *specs, size_t count);
bool bw_shell_kill_job(BwShell *sh, const char *spec, BwSignal sig, int *out_err);
void bw_shell_destroy(BwShell *);
BwShell *bw_shell_clone_subshell(const BwShell *, bool);
void bw_shell_set_builtin_lookup(BwShell *, BwBuiltinLookupFn);
void bw_shell_set_args(BwShell *, const char *, const char *const *, size_t);
/* 空闲时挂接；借用的令牌由调用方保证存活到各克隆退出，NULL 恢复自有令牌。 */
void bw_shell_set_cancel_token(BwShell *, BwCancelToken *);
BwCancelToken *bw_shell_get_cancel_token(BwShell *);
void bw_shell_set_history(BwShell *, BwHistory *);
BwHistory *bw_shell_get_history(BwShell *);
const char *bw_shell_cwd(const BwShell *);
const char *bw_shell_pwd(const BwShell *);
bool bw_shell_chdir(BwShell *, const char *, bool);
bool bw_shell_set_trap(BwShell *, const char *, const char *);
const char *bw_shell_get_trap(const BwShell *, const char *);
void bw_shell_iter_traps(const BwShell *, BwNameIterFn, void *);
bool bw_shell_set_alias(BwShell *, const char *, const char *);
bool bw_shell_unset_alias(BwShell *, const char *);
const char *bw_shell_get_alias(const BwShell *, const char *, size_t);
void bw_shell_iter_aliases(const BwShell *, BwNameIterFn, void *);
const BwNode *bw_shell_get_func(const BwShell *, const char *, size_t);
bool bw_shell_has_func(const BwShell *, const char *, size_t);
bool bw_shell_unset_func(BwShell *, const char *, size_t);
void bw_shell_iter_funcs(const BwShell *, BwNameIterFn, void *);
BwShellOpts *bw_shell_opts(BwShell *);
const char *bw_shell_arg0(const BwShell *);
size_t bw_shell_argc(const BwShell *);
const char *bw_shell_arg(const BwShell *, size_t);
bool bw_shell_shift(BwShell *, size_t);
int bw_shell_last_status(const BwShell *);
void bw_shell_set_last_status(BwShell *, int);
uint32_t bw_shell_last_bg_pid(const BwShell *);
size_t bw_shell_func_depth(const BwShell *);
size_t bw_shell_loop_depth(const BwShell *);
size_t bw_shell_subshell_depth(const BwShell *);
BwBuiltinFn bw_shell_lookup_builtin(const BwShell *, const char *);
BwExecResult bw_shell_source(BwShell *, const char *, size_t, const char *, const char *const *, size_t);
bool bw_shell_can_return(const BwShell *);
void bw_shell_preserve_fds(BwShell *);
BwExecResult bw_shell_eval(BwShell *, const char *, size_t, const char *);
BwExecResult bw_shell_exec_node(BwShell *, const BwNode *, bool);
int bw_shell_launch_detached(BwShell *sh, const char *cwd_opt, const char *log_opt,
                             const char *const *argv, size_t argc, uint32_t *out_pid);
BwExecResult bw_shell_exec_external(BwShell *, const char *const *, size_t, const BwEnvKV *, size_t);
void bw_shell_run_exit_trap(BwShell *);
#endif
