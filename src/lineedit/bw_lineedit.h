#ifndef BW_LINEEDIT_H
#define BW_LINEEDIT_H

#include "base/bw_strbuf.h"
#include "pal/bw_pal.h"

typedef struct BwHistory BwHistory;

/* 上限为 0 时使用默认的 500 条；索引 0 为最旧记录。 */
/* 仅无效或未设置的值使用默认容量，显式零合法。 */
size_t bw_history_parse_limit(const char *value, size_t fallback);
BwHistory *bw_history_create(size_t max_entries);
void bw_history_set_limit(BwHistory *h, size_t max_entries);
void bw_history_destroy(BwHistory *h);
bool bw_history_add(BwHistory *h, const char *line, size_t len);
size_t bw_history_len(const BwHistory *h);
const char *bw_history_get(const BwHistory *h, size_t index, size_t *out_len);
void bw_history_clear(BwHistory *h);
/* 加载已有记录；保存时合并磁盘记录与本次会话新增记录。 */
bool bw_history_load_file(BwHistory *h, const char *cwd, const char *path);
bool bw_history_save_file(BwHistory *h, const char *cwd, const char *path, size_t max_lines);

typedef struct {
    const char *cwd;
    const char *user;
    const char *host;
    int last_status;
    const char *home;
} BwPromptCtx;

/* 替换 out 内容；Windows 无 POSIX UID，\$ 固定渲染为 $。 */
bool bw_prompt_render(const char *ps_fmt, const BwPromptCtx *ctx, BwStrBuf *out);

typedef enum {
    BW_LINE_OK = 0, BW_LINE_EOF, BW_LINE_INTERRUPTED, BW_LINE_ERROR
} BwLineStatus;

/* 替换 out_line 内容；仅交互控制台记录历史，不重置调用方令牌。 */
BwLineStatus bw_lineedit_read(BwConsole *console, BwFd *fd_in, BwFd *fd_out,
                             const char *prompt, BwHistory *hist,
                             BwCancelToken *cancel, BwStrBuf *out_line);

typedef enum { BW_COMP_COMMAND = 0, BW_COMP_VAR, BW_COMP_PATH } BwCompKind;
/* 候选为未转义完整 token（变量可提供裸名称或带 $ 前缀的名称）。 */
typedef bool (*BwCompAddFn)(const char *text, bool is_dir, void *ctx);
typedef void (*BwCompProviderFn)(BwCompKind kind, const char *prefix, size_t prefix_len,
                                BwCompAddFn add, void *add_ctx, void *userdata);
typedef struct {
    BwCompProviderFn complete;
    void *complete_userdata;
    const char *cwd;
    bool no_history_add;
    bool case_insensitive_fs;
    bool backslash_is_sep;
} BwLineEditOpts;
/* 调用方负责编辑与前台模式的切换；非 TTY 输入不回显。 */
BwLineStatus bw_lineedit_read_ex(BwConsole *console, BwFd *fd_in, BwFd *fd_out,
                                const char *prompt, BwHistory *hist,
                                BwCancelToken *cancel, const BwLineEditOpts *opts,
                                BwStrBuf *out_line);
BwLineStatus bw_lineedit_run_keys(const BwKeyEvent *keys, size_t key_count, BwFd *fd_out,
                                 const char *prompt, BwHistory *hist,
                                 const BwLineEditOpts *opts, BwStrBuf *out_line);

#endif
