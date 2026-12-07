#ifndef BW_RUNTIME_INTERNAL_H
#define BW_RUNTIME_INTERNAL_H
#include "runtime/bw_runtime.h"
#include "expand/bw_expand.h"
#include <stdlib.h>
#include <string.h>

typedef struct BwArrayItem {
    char *key, *value;
    struct BwArrayItem *next;
} BwArrayItem;
struct BwVar {
    char *name, *value;
    unsigned attrs;
    size_t scope, opt_char;
    BwArrayItem *items;
    BwVar *next;
};
typedef struct BwNamed {
    char *name, *value;
    BwPersistentAst *ast;
    struct BwNamed *next;
} BwNamed;
typedef struct BwBackground BwBackground;
typedef struct BwBackgroundTable BwBackgroundTable;
typedef struct BwJobOwner BwJobOwner;
typedef struct BwCancelOwner BwCancelOwner;
typedef struct BwActiveProcSub BwActiveProcSub;
struct BwShell {
    BwVar *vars;
    BwNamed *aliases, *funcs, *traps;
    BwFd *fds[BW_MAX_FDS];
    BwShellOpts opts;
    char *cwd, *pwd, *arg0;
    BwStrList args;
    BwStrList dirs; /* 当前目录以外的栈项，栈顶在前。 */
    BwBuiltinLookupFn lookup;
    BwJob *job;
    BwCancelToken *cancel;
    BwJobOwner *job_owner;
    uint64_t job_owner_id;
    BwCancelOwner *cancel_owner;
    BwActiveProcSub *procsubs;
    BwHistory *history;
    bool own_job, suppress, in_trap, exit_trap_done, preserve_fds;
    int last_status, cmdsub_status;
    bool had_cmdsub;
    size_t scope, source_depth, in_func_depth, loop_depth, subshell_depth;
    uint32_t last_bg_pid;
    BwBackgroundTable *background;
    size_t exec_depth, node_depth;
    bool expansion_fatal, depth_exceeded;
    const BwAssign *declaration_assignments;
    const size_t *declaration_indices;
    const char *const *declaration_argv;
    size_t declaration_count;
    BwFd *bg_notify;
    BwBackground *bg_current;
};
static inline BwExecResult bw_result(int status) {
    return (BwExecResult){BW_FLOW_NORMAL, status & 255, 0};
}
static inline const char *bw_text(const BwStrBuf *b) { return b->data ? b->data : ""; }
char *bw_dup(const char *s, size_t n);
BwVar *bw_find_var(const BwShell *, const char *);
BwVar *bw_find_global_var(const BwShell *, const char *);
bool bw_array_clear_var(BwVar *, unsigned);
bool bw_array_set_var(BwShell *, BwVar *, const char *, const char *);
bool bw_array_append_var(BwShell *, BwVar *, const char *);
bool bw_var_shadow(BwShell *, const char *);
bool bw_var_temp(BwShell *, const char *);
bool bw_var_array_clear(BwShell *, const char *, unsigned);
void bw_vars_pop(BwShell *);
bool bw_sync_dirstack(BwShell *);
bool bw_reconcile_dirstack(BwShell *);
bool bw_array_set_index_next(BwShell *, BwVar *, BwArrayItem ***, int64_t, const char *);
void bw_vars_free(BwVar *);
bool bw_vars_clone(BwShell *, const BwShell *);
BwNamed *bw_named_get(BwNamed *, const char *, size_t);
bool bw_named_set(BwNamed **, const char *, const char *, BwPersistentAst *);
bool bw_named_remove(BwNamed **, const char *, size_t);
void bw_named_free(BwNamed *);
bool bw_named_clone(BwNamed **, BwNamed *);
BwExpandHooks bw_hooks(BwShell *);
void bw_procsub_cleanup(BwShell *, BwActiveProcSub *);
bool bw_word(BwShell *, const BwWord *, BwStrBuf *);
bool bw_arithmetic(BwShell *, BwSlice, int64_t *);
BwExecResult bw_cond_eval(BwShell *, const BwCond *);
BwExecResult bw_pipeline(BwShell *, const BwNode *, bool);
BwExecResult bw_exec_inner(BwShell *, const BwNode *, bool);
BwExecResult bw_exec_trap(BwShell *, const char *, BwExecResult);
bool bw_start_background(BwShell *, const BwNode *);
void bw_wait_background(BwShell *);
BwCancelOwner *bw_cancel_owner_retain(BwCancelOwner *);
void bw_cancel_owner_release(BwCancelOwner *);
void bw_bg_notify(BwShell *, uint32_t);
void bw_bg_proc_start(BwShell *, BwProc *);
void bw_bg_proc_done(BwShell *, BwProc *);
bool bw_apply_redirs(BwShell *, const BwNode *, BwFd **, bool *);
BwBackgroundTable *bw_background_create(void);
BwBackgroundTable *bw_background_retain(BwBackgroundTable *);
void bw_background_release(BwBackgroundTable *);
void bw_reap_background(BwShell *);
bool bw_pattern_word(BwShell *, const BwWord *, BwStrBuf *, bool);
void bw_record_pipeline(BwShell *, const int *, size_t);
#endif
