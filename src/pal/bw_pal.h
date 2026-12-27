#ifndef BW_PAL_H
#define BW_PAL_H
#include "pal/bw_pal_codec.h"

typedef struct BwFd BwFd;
BwFd *bw_fd_std(int std_index);
BwFd *bw_fd_retain(BwFd *fd);
void bw_fd_release(BwFd *fd);
typedef enum { BW_OPEN_READ = 1, BW_OPEN_WRITE_TRUNC, BW_OPEN_WRITE_APPEND, BW_OPEN_RDWR, BW_OPEN_WRITE_EXCL } BwOpenMode;
/* bw_fd_open 仅供重定向路径使用（将单一 /dev/null 映射为 NUL）；普通工具读写请用 bw_fd_open_raw。 */
BwFd *bw_fd_open(const char *cwd, const char *path, BwOpenMode mode, int *out_err);
BwFd *bw_fd_open_raw(const char *cwd, const char *path, BwOpenMode mode, int *out_err);
BwFd *bw_fd_temp_readonly(const void *data, size_t len, int *out_err);
bool bw_fd_pipe(BwFd **out_read, BwFd **out_write, int *out_err);
ptrdiff_t bw_fd_read(BwFd *fd, void *buf, size_t len, int *out_err);
/* 带超时读取：>0 字节数，0 EOF，-3 超时 (ETIMEDOUT)，-2 取消，-1 错误；len==0 时仅探测是否可读（就绪返回 1）。 */
ptrdiff_t bw_fd_read_timeout(BwFd *fd, void *buf, size_t len, uint64_t timeout_ms, int *out_err);
ptrdiff_t bw_fd_write(BwFd *fd, const void *buf, size_t len, int *out_err);
bool bw_fd_is_tty(const BwFd *fd);
bool bw_fd_truncate(BwFd *fd, int *out_err);
bool bw_fd_same_file(const BwFd *a, const BwFd *b);

typedef struct BwCancelToken BwCancelToken;
BwCancelToken *bw_cancel_create(void);
void bw_cancel_destroy(BwCancelToken *token);
void bw_cancel_trigger(BwCancelToken *token);
bool bw_cancel_is_set(const BwCancelToken *token);
void bw_cancel_reset(BwCancelToken *token);
/* 同一线程配对注册与注销；令牌须存活至全部线程退出。 */
bool bw_cancel_register_thread(BwCancelToken *token);
void bw_cancel_unregister_thread(BwCancelToken *token);

typedef enum {
    BW_SIG_NONE = 0, BW_SIG_HUP = 1, BW_SIG_INT = 2, BW_SIG_KILL = 9, BW_SIG_TERM = 15
} BwSignal;
bool bw_pal_kill(uint32_t pid, BwSignal sig, int *out_err);
typedef struct BwProcSub BwProcSub;
/* for_read：子 shell 写，外部命令读；否则方向相反。 */
BwProcSub *bw_pal_procsub_create(bool for_read, BwCancelToken *cancel,
                                BwFd **out_shell_fd, BwStrBuf *out_path, int *out_err);
/* 外部命令结束后取消未打开或堵塞的通道，并回收泵线程。 */
void bw_pal_procsub_close(BwProcSub *ps);
/* 写入方向：命令退出后确保已连接的泵自然读到 EOF；未打开则结束等待。 */
void bw_pal_procsub_finish(BwProcSub *ps, bool graceful_drain);
/* 命令范围的外端 FD 不能被 exec 持久化，否则写入方向无法正常排空。 */
bool bw_fd_is_procsub_peer(const BwFd *fd);

typedef struct BwJob BwJob;
BwJob *bw_job_create(void);
void bw_job_destroy(BwJob *job);
typedef struct {
    const char *exe_path;
    const char *const *argv;
    size_t argc;
    const char *cwd;
    const BwEnvKV *env;
    size_t env_count;
    BwFd *fd_in;
    BwFd *fd_out;
    BwFd *fd_err;
    BwJob *job;
    bool is_batch;
} BwSpawnOpts;

typedef struct BwProc BwProc;
typedef bool (*BwLaunchPublishFn)(uint32_t pid, void *userdata);
bool bw_pal_launch_detached(const BwSpawnOpts *opts, BwLaunchPublishFn publish, void *publish_ctx,
                            uint32_t *out_pid, int *out_err, bool *unsafe_batch);
BwProc *bw_pal_spawn(const BwSpawnOpts *opts, int *out_err);
#ifdef _WIN32
/* 可选的逐次启动诊断，保留 errno 契约。 */
BwProc *bw_pal_spawn_with_reason(const BwSpawnOpts *opts, int *out_err, bool *unsafe_batch);
#endif
bool bw_pal_wait(BwProc *proc, BwCancelToken *cancel, int *out_exit_code, int *out_err);
/* 以持有的进程对象发送信号；调用者须保证对象在调用期间存活。 */
bool bw_pal_proc_signal(BwProc *proc, BwSignal sig, int *out_err);
void bw_pal_proc_destroy(BwProc *proc);
uint32_t bw_pal_proc_pid(const BwProc *proc);
uint32_t bw_pal_current_pid(void);

typedef struct BwThread BwThread;
typedef void (*BwThreadFn)(void *arg);
BwThread *bw_thread_spawn(BwThreadFn fn, void *arg);
void bw_thread_join(BwThread *t);

typedef struct {
    bool exists, is_dir, is_regular, is_symlink, readable, writable, executable, is_hidden;
    uint64_t size;
    int64_t mtime_sec;
} BwStat;
typedef struct { uint64_t device,index; } BwFileId;
/* Type and identity only. No permission or executable probes. */
bool bw_pal_walk_stat(const char *cwd, const char *path, bool follow, BwStat *out, BwFileId *id);
bool bw_pal_stat(const char *cwd, const char *path, bool follow_symlink, BwStat *out);
bool bw_pal_mkdir(const char *cwd, const char *path, int *out_err);
bool bw_pal_unlink(const char *cwd, const char *path, bool force_readonly, int *out_err);
/* 仅删除与已打开普通文件身份相符的目录项。 */
bool bw_pal_unlink_same_file(const char *cwd, const char *path, BwFd *expected, bool force_readonly, int *out_err);
bool bw_pal_rmdir(const char *cwd, const char *path, int *out_err);
bool bw_pal_rename(const char *cwd, const char *src, const char *dst, bool replace, int *out_err);
bool bw_pal_touch_time(const char *cwd, const char *path, int *out_err);
bool bw_pal_temp_dir(BwStrBuf *out);
typedef void (*BwRemovedCallback)(const char *path, void *ud);
bool bw_pal_remove_tree(const char *cwd, const char *path, bool force, BwRemovedCallback cb, void *ud, int *out_err);
BwFd *bw_pal_mktemp_open(const char *cwd, const char *tmpl, BwStrBuf *out_path, int *out_err);
bool bw_pal_replace_file(const char *cwd, const char *target, const char *replacement, const char *backup, int *out_err);
bool bw_pal_mktemp(const char *cwd, const char *tmpl, bool is_dir, BwStrBuf *out_path, int *out_err);
bool bw_pal_realpath(const char *cwd, const char *path, bool must_exist, BwStrBuf *out_path, int *out_err);
bool bw_pal_sleep_ms(uint64_t ms, BwCancelToken *cancel);
bool bw_pal_self_exe(BwStrBuf *out);
/* 同卷优先硬链接，不支持时降级为复制；绝不覆盖已有目标。 */
bool bw_pal_hardlink_or_copy(const char *src_path, const char *dst_path, bool *out_copied, int *out_err);
/* 创建硬链接或符号链接；force=true 时允许覆盖已有目标文件/链接。 */
bool bw_pal_link(const char *cwd, const char *target, const char *link_path, bool symbolic, bool force, int *out_err);
typedef bool (*BwDirCallback)(const char *name, bool is_dir, void *userdata);
bool bw_pal_readdir(const char *cwd, const char *dir_path, BwDirCallback cb, void *userdata);
bool bw_pal_default_path(BwStrBuf *out);
bool bw_pal_getcwd(BwStrBuf *out);
bool bw_pal_resolve_path(const char *cwd, const char *path, BwStrBuf *out);
typedef enum { BW_EXE_NONE = 0, BW_EXE_NATIVE, BW_EXE_BATCH, BW_EXE_SHEBANG } BwExeKind;
#ifdef _WIN32
/* 补全及拼写建议使用与查找一致的后缀规则。 */
bool bw_pal_pathext_contains(const char *ext, const char *suffix);
#endif
BwExeKind bw_pal_find_exe(const char *cwd, const char *name, const char *path_env, const char *pathext_env, BwStrBuf *out_path, BwStrBuf *out_shebang_interp, BwStrBuf *out_shebang_arg, int *out_err);
typedef void (*BwEnvIterFn)(const char *name, size_t name_len, const char *val, size_t val_len, void *userdata);
void bw_pal_iter_host_env(BwEnvIterFn cb, void *userdata);
typedef struct BwConsole BwConsole;
BwConsole *bw_console_init(BwCancelToken *sigint_token);
void bw_console_enter_edit(BwConsole *c);
void bw_console_enter_foreground(BwConsole *c);
void bw_console_destroy(BwConsole *c);
typedef enum {
    BW_KEY_NONE = 0, BW_KEY_CHAR, BW_KEY_ENTER, BW_KEY_BACKSPACE, BW_KEY_DELETE,
    BW_KEY_TAB, BW_KEY_LEFT, BW_KEY_RIGHT, BW_KEY_UP, BW_KEY_DOWN, BW_KEY_HOME,
    BW_KEY_END, BW_KEY_CTRL_LEFT, BW_KEY_CTRL_RIGHT, BW_KEY_ALT_B, BW_KEY_ALT_F,
    BW_KEY_CTRL_A, BW_KEY_CTRL_B, BW_KEY_CTRL_C, BW_KEY_CTRL_D, BW_KEY_CTRL_E,
    BW_KEY_CTRL_F, BW_KEY_CTRL_H, BW_KEY_CTRL_K, BW_KEY_CTRL_L, BW_KEY_CTRL_N,
    BW_KEY_CTRL_P, BW_KEY_CTRL_R, BW_KEY_CTRL_T, BW_KEY_CTRL_U, BW_KEY_CTRL_W,
    BW_KEY_ESC, BW_KEY_EOF, BW_KEY_INTERRUPTED, BW_KEY_ERROR, BW_KEY_CTRL_G
} BwKeyKind;
typedef struct { BwKeyKind kind; uint32_t cp; } BwKeyEvent;
bool bw_console_read_key(BwConsole *c, BwKeyEvent *out);
int bw_console_width(const BwConsole *c);
/* 读取一行 UTF-8（保留末尾 LF/CRLF）；>0 为字节数，0 为 EOF，-2 为取消，-1 为错误。 */
ptrdiff_t bw_console_read_line_utf8(BwConsole *c, BwStrBuf *out);
#endif
