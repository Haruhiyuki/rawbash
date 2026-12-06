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
    size_t scope;
    BwArrayItem *items;
    BwVar *next;
};
typedef struct BwNamed {
    char *name, *value;
    BwPersistentAst *ast;
    struct BwNamed *next;
} BwNamed;
typedef struct BwBackground BwBackground;
typedef struct BwHere BwHere;
typedef struct BwJobOwner BwJobOwner;
typedef struct BwCancelOwner BwCancelOwner;
struct BwShell {
    BwVar *vars;
    BwNamed *aliases, *funcs, *traps;
    BwFd *fds[BW_MAX_FDS];
    BwShellOpts opts;
    char *cwd, *pwd, *arg0;
    BwStrList args;
    BwBuiltinLookupFn lookup;
    BwJob *job;
    BwCancelToken *cancel;
    BwJobOwner *job_owner;
    BwCancelOwner *cancel_owner;
    BwHistory *history;
    bool own_job, suppress, in_trap, exit_trap_done, preserve_fds;
    int last_status, cmdsub_status;
    bool had_cmdsub;
    size_t scope, source_depth, in_func_depth, loop_depth, subshell_depth;
    uint32_t last_bg_pid;
    BwBackground *background;
    BwHere *persistent_here;
    BwFd *bg_notify;
};
static inline BwExecResult bw_result(int status) {
    return (BwExecResult){BW_FLOW_NORMAL, status & 255, 0};
}
static inline const char *bw_text(const BwStrBuf *b) { return b->data ? b->data : ""; }
char *bw_dup(const char *s, size_t n);
BwVar *bw_find_var(const BwShell *, const char *);
bool bw_var_shadow(BwShell *, const char *);
bool bw_var_temp(BwShell *, const char *);
bool bw_var_array_clear(BwShell *, const char *, unsigned);
void bw_vars_pop(BwShell *);
void bw_vars_free(BwVar *);
bool bw_vars_clone(BwShell *, const BwShell *);
BwNamed *bw_named_get(BwNamed *, const char *, size_t);
bool bw_named_set(BwNamed **, const char *, const char *, BwPersistentAst *);
bool bw_named_remove(BwNamed **, const char *, size_t);
void bw_named_free(BwNamed *);
bool bw_named_clone(BwNamed **, BwNamed *);
BwExpandHooks bw_hooks(BwShell *);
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
bool bw_apply_redirs(BwShell *, const BwNode *, BwHere **);
void bw_finish_here(BwHere *);
void bw_keep_here(BwShell *, BwHere *);
bool bw_pattern_word(BwShell *, const BwWord *, BwStrBuf *, bool);
void bw_record_pipeline(BwShell *, const int *, size_t);
#endif
