#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "pal/bw_pal.h"
#include "pal/bw_console_keys.h"
#include "base/bw_utf8.h"
#include <termios.h>
#include <sys/ioctl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/select.h>
#endif

extern char **environ;
struct BwFd {
    int fd;
    atomic_uint refs;
    bool procsub_peer;
#ifdef __APPLE__
    bool fifo;
#endif
};
struct BwCancelToken { int rd, wr; atomic_bool set; };
struct BwJob { int unused; };
struct BwProc { pid_t pid; bool waited; int code; pthread_mutex_t lock; };
struct BwThread { pthread_t thread; BwThreadFn fn; void *arg; };
struct BwConsole { BwCancelToken *token; struct termios saved; bool valid, editing, cr; int pending; };
static pthread_key_t cancel_key;
static pthread_once_t cancel_once = PTHREAD_ONCE_INIT;
static bool cancel_key_valid;
static void init_cancel_key(void) { cancel_key_valid = pthread_key_create(&cancel_key, NULL) == 0; }
static BwCancelToken *thread_cancel(void)
{
    (void)pthread_once(&cancel_once, init_cancel_key);
    return cancel_key_valid ? pthread_getspecific(cancel_key) : NULL;
}
static pthread_mutex_t spawn_lock = PTHREAD_MUTEX_INITIALIZER;
static void err(int *out, int e) { if (out) *out = e; }
static BwFd *wrap(int fd)
{
    if (fd < 0) return NULL;
    BwFd *f = malloc(sizeof(*f));
    if (!f) { close(fd); errno = ENOMEM; return NULL; }
    f->fd = fd; atomic_init(&f->refs, 1); f->procsub_peer = false;
#ifdef __APPLE__
    struct stat st;
    f->fifo = !fstat(fd, &st) && S_ISFIFO(st.st_mode);
#endif
    return f;
}
BwFd *bw_fd_std(int i) { return i >= 0 && i <= 2 ? wrap(fcntl(i, F_DUPFD_CLOEXEC, 3)) : NULL; }
BwFd *bw_fd_retain(BwFd *f) { if (f) atomic_fetch_add(&f->refs, 1); return f; }
void bw_fd_release(BwFd *f) { if (f && atomic_fetch_sub(&f->refs, 1) == 1) { close(f->fd); free(f); } }

bool bw_pal_getcwd(BwStrBuf *out)
{
    size_t n = 256;
    for (;;) {
        char *p = malloc(n);
        if (!p) return false;
        if (getcwd(p, n)) { bw_sb_clear(out); bool ok = bw_sb_append_cstr(out, p); free(p); return ok; }
        int e = errno; free(p);
        if (e != ERANGE || n > SIZE_MAX / 2) return false;
        n *= 2;
    }
}

bool bw_pal_resolve_path(const char *cwd, const char *path, BwStrBuf *out)
{
    if (!path || (*path != '/' && (!cwd || *cwd != '/'))) return false;
    BwStrBuf p, b; bw_sb_init(&p); bw_sb_init(&b);
    bool ok = false;
    if (*path != '/' && (!bw_sb_append_cstr(&p, cwd) || !bw_sb_push_char(&p, '/'))) goto done;
    if (!bw_sb_append_cstr(&p, path) || !bw_sb_push_char(&b, '/')) goto done;
    for (size_t i = 0; i < p.len;) {
        while (i < p.len && p.data[i] == '/') i++;
        size_t j = i;
        while (i < p.len && p.data[i] != '/') i++;
        size_t n = i-j;
        if (!n || (n == 1 && p.data[j] == '.')) continue;
        if (n == 2 && !memcmp(p.data+j, "..", 2)) {
            while (b.len > 1 && b.data[b.len-1] != '/') b.len--;
            if (b.len > 1) b.len--;
            b.data[b.len] = 0;
        } else {
            if (b.len > 1 && !bw_sb_push_char(&b, '/')) goto done;
            if (!bw_sb_append(&b, p.data+j, n)) goto done;
        }
    }
    bw_sb_clear(out); ok = bw_sb_append(out, b.data, b.len);
done:
    bw_sb_destroy(&p); bw_sb_destroy(&b); return ok;
}

static BwFd *open_impl(const char *cwd, const char *path, BwOpenMode mode, bool map_dev_null, int *out_err)
{
    BwStrBuf p; bw_sb_init(&p);
    bool dev_null = map_dev_null && path && bw_is_dev_null_target(path, strlen(path));
    if (!path || !(dev_null ? bw_sb_append_cstr(&p, "/dev/null") :
        bw_pal_resolve_path(cwd, path, &p))) { bw_sb_destroy(&p); err(out_err, EINVAL); return NULL; }
    int flags;
    switch (mode) {
        case BW_OPEN_READ: flags = O_RDONLY; break;
        case BW_OPEN_WRITE_TRUNC: flags = O_WRONLY|O_CREAT|O_TRUNC; break;
        case BW_OPEN_WRITE_APPEND: flags = O_WRONLY|O_CREAT|O_APPEND; break;
        case BW_OPEN_RDWR: flags = O_RDWR|O_CREAT; break;
        case BW_OPEN_WRITE_EXCL: flags = O_WRONLY|O_CREAT|O_EXCL; break;
        default: bw_sb_destroy(&p); err(out_err, EINVAL); return NULL;
    }
    int raw = open(p.data, flags|O_CLOEXEC, 0666);
    if (raw < 0 && mode == BW_OPEN_WRITE_EXCL && errno == EEXIST) {
        struct stat st;
        /* 不截断任何已存在的对象；打开后再次验证实际句柄。 */
        if (!stat(p.data, &st) && !S_ISREG(st.st_mode)) {
            raw = open(p.data, O_WRONLY|O_CLOEXEC, 0666);
            if (raw >= 0 && (fstat(raw, &st) || S_ISREG(st.st_mode))) {
                close(raw); raw = -1; errno = EEXIST;
            }
        }
    }
    BwFd *fd = wrap(raw);
    static const char prefix[] = "/tmp/rawbash-procsub-";
    if (fd && p.len == sizeof(prefix)-1 + 6 + sizeof("/fifo")-1 &&
        !strncmp(p.data, prefix, sizeof(prefix)-1) && !strcmp(p.data + sizeof(prefix)-1+6, "/fifo")) {
        struct stat st;
        fd->procsub_peer = !fstat(raw, &st) && S_ISFIFO(st.st_mode);
    }
    err(out_err, fd ? 0 : errno); bw_sb_destroy(&p); return fd;
}
BwFd *bw_fd_open(const char *cwd, const char *path, BwOpenMode mode, int *out_err)
{
    return open_impl(cwd, path, mode, true, out_err);
}
BwFd *bw_fd_open_raw(const char *cwd, const char *path, BwOpenMode mode, int *out_err)
{
    return open_impl(cwd, path, mode, false, out_err);
}
static bool raw_pipe(int p[2])
{
    if (pipe(p)) return false;
    for (int i = 0; i < 2; i++) {
        if (p[i] < 3) {
            int d = fcntl(p[i], F_DUPFD_CLOEXEC, 3);
            if (d < 0) goto fail;
            close(p[i]); p[i] = d;
        } else if (fcntl(p[i], F_SETFD, FD_CLOEXEC)) goto fail;
    }
    return true;
fail:;
    int e = errno; close(p[0]); close(p[1]); errno = e; return false;
}
bool bw_fd_pipe(BwFd **r, BwFd **w, int *out_err)
{
    *r = NULL; *w = NULL;
    int p[2]; pthread_mutex_lock(&spawn_lock);
    bool ok = raw_pipe(p); pthread_mutex_unlock(&spawn_lock);
    if (!ok) { err(out_err, errno); return false; }
    *r = wrap(p[0]); *w = wrap(p[1]);
    if (!*r || !*w) { bw_fd_release(*r); bw_fd_release(*w); *r = NULL; *w = NULL; err(out_err, ENOMEM); return false; }
    err(out_err, 0); return true;
}

BwFd *bw_fd_temp_readonly(const void *data, size_t len, int *out_err)
{
    BwFd *r = NULL, *w = NULL;
    bool file = len > 4096;
    if (!file) {
        if (!bw_fd_pipe(&r, &w, out_err)) return NULL;
    } else {
        char path[] = "/tmp/rawbash-here-XXXXXX";
        pthread_mutex_lock(&spawn_lock);
        int raw = mkstemp(path), rd = -1;
        if (raw >= 0) {
            /* 获取独立只读句柄后立即删除目录项；核验两者指向同一文件。 */
            int read_flags = O_RDONLY|O_CLOEXEC;
#ifdef O_NOFOLLOW
            read_flags |= O_NOFOLLOW;
#endif
            rd = open(path, read_flags);
            struct stat a, b;
            bool same = rd >= 0 && !fstat(raw, &a) && !fstat(rd, &b) &&
                a.st_dev == b.st_dev && a.st_ino == b.st_ino;
            int removed = unlink(path);
            if (!same || removed || fcntl(raw, F_SETFD, FD_CLOEXEC)) {
                close(raw); if (rd >= 0) close(rd);
                raw = rd = -1; errno = EIO;
            }
        }
        pthread_mutex_unlock(&spawn_lock);
        if (raw < 0) { err(out_err, errno); return NULL; }
        w = wrap(raw); r = wrap(rd);
        if (!w || !r) { bw_fd_release(w); bw_fd_release(r); err(out_err, ENOMEM); return NULL; }
    }
    size_t off = 0;
    while (off < len) {
        ptrdiff_t n = bw_fd_write(w, (const char *)data + off, len - off, out_err);
        if (n <= 0) { bw_fd_release(r); bw_fd_release(w); return NULL; }
        off += (size_t)n;
    }
    bw_fd_release(w);
    if (file && lseek(r->fd, 0, SEEK_SET) < 0) {
        err(out_err, errno); bw_fd_release(r); return NULL;
    }
    err(out_err, 0); return r;
}
bool bw_pal_default_path(BwStrBuf *out) { bw_sb_clear(out); return bw_sb_append_cstr(out, "/usr/bin:/bin"); }

BwCancelToken *bw_cancel_create(void)
{
    BwCancelToken *t = malloc(sizeof(*t));
    if (!t) return NULL;
    int p[2]; pthread_mutex_lock(&spawn_lock);
    bool ok = raw_pipe(p); pthread_mutex_unlock(&spawn_lock);
    if (!ok) { free(t); return NULL; }
    if (fcntl(p[0], F_SETFL, O_NONBLOCK) || fcntl(p[1], F_SETFL, O_NONBLOCK)) {
        close(p[0]); close(p[1]); free(t); return NULL;
    }
    t->rd = p[0]; t->wr = p[1]; atomic_init(&t->set, false); return t;
}
void bw_cancel_destroy(BwCancelToken *t) { if (t) { close(t->rd); close(t->wr); free(t); } }
void bw_cancel_trigger(BwCancelToken *t)
{
    if (t && !atomic_exchange(&t->set, true)) {
        char c = 1;
        ssize_t n; do { n = write(t->wr, &c, 1); } while (n < 0 && errno == EINTR);
    }
}
bool bw_cancel_is_set(const BwCancelToken *t) { return t && atomic_load(&t->set); }
void bw_cancel_reset(BwCancelToken *t)
{
    if (!t) return;
    char buf[64]; while (read(t->rd, buf, sizeof(buf)) > 0) {}
    atomic_store(&t->set, false);
}
bool bw_cancel_register_thread(BwCancelToken *t)
{
    return t && !thread_cancel() && cancel_key_valid && pthread_setspecific(cancel_key, t) == 0;
}
void bw_cancel_unregister_thread(BwCancelToken *t)
{
    if (t && thread_cancel() == t) (void)pthread_setspecific(cancel_key, NULL);
}
#ifdef __APPLE__
/* Darwin 的 poll 在 FIFO 写端关闭且数据已消费后可能永久不报告
 * EOF；select 能可靠报告可读 EOF，同时保持外部子进程的阻塞句柄。
 * Darwin 扩展 select 支持超出 FD_SETSIZE 的动态位图。 */
static int fifo_read_ready(int fd, BwCancelToken *cancel)
{
    int max = fd > cancel->rd ? fd : cancel->rd;
    uint32_t local[FD_SETSIZE / 32];
    size_t words = (size_t)max / 32 + 1;
    uint32_t *bits = words <= sizeof(local)/sizeof(*local) ? local : calloc(words, sizeof(*bits));
    if (!bits) { errno = ENOMEM; return -1; }
    int rc;
    do {
        if (bw_cancel_is_set(cancel)) { rc = -2; break; }
        memset(bits, 0, words * sizeof(*bits));
        bits[(size_t)fd / 32] |= UINT32_C(1) << (fd % 32);
        bits[(size_t)cancel->rd / 32] |= UINT32_C(1) << (cancel->rd % 32);
        rc = select(max + 1, (fd_set *)(void *)bits, NULL, NULL, NULL);
    } while (rc < 0 && errno == EINTR);
    if (bw_cancel_is_set(cancel)) rc = -2;
    if (bits != local) free(bits);
    return rc > 0 ? 1 : rc;
}
#endif
static int ready(BwFd *f, short events)
{
    BwCancelToken *current_cancel = thread_cancel();
    if (!current_cancel) return 1;
#ifdef __APPLE__
    if (f->fifo && events == POLLIN) return fifo_read_ready(f->fd, current_cancel);
#endif
    for (;;) {
        if (bw_cancel_is_set(current_cancel)) return -2;
        struct pollfd p[2] = {{f->fd, events, 0}, {current_cancel->rd, POLLIN, 0}};
        int rc = poll(p, 2, -1);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) return -1;
        if (bw_cancel_is_set(current_cancel) || p[1].revents) return -2;
        if (p[0].revents) return 1;
    }
}
ptrdiff_t bw_fd_read(BwFd *f, void *buf, size_t n, int *out_err)
{
    if (!f || n > PTRDIFF_MAX) { err(out_err, EINVAL); return -1; }
    if (!n) { err(out_err, 0); return 0; }
    for (;;) {
        int rc = ready(f, POLLIN);
        if (rc < 0) { err(out_err, rc == -2 ? ECANCELED : errno); return rc; }
        ssize_t r = read(f->fd, buf, n);
        if (r < 0 && errno == EINTR) continue;
        err(out_err, r < 0 ? errno : 0); return r;
    }
}
static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}
ptrdiff_t bw_fd_read_timeout(BwFd *f, void *buf, size_t n, uint64_t timeout_ms, int *out_err)
{
    if (!f || n > PTRDIFF_MAX) { err(out_err, EINVAL); return -1; }
    BwCancelToken *current_cancel = thread_cancel();
    if (bw_cancel_is_set(current_cancel)) { err(out_err, ECANCELED); return -2; }
    uint64_t start = mono_ms();
    for (;;) {
        if (bw_cancel_is_set(current_cancel)) { err(out_err, ECANCELED); return -2; }
        uint64_t elapsed = mono_ms() - start;
        int rem = 0;
        if (elapsed < timeout_ms) {
            uint64_t diff = timeout_ms - elapsed;
            rem = diff > (uint64_t)INT_MAX ? INT_MAX : (int)diff;
        }
        int rc = 0;
#ifdef __APPLE__
        if (f->fifo) {
            int cfd = current_cancel ? current_cancel->rd : -1;
            int max = f->fd > cfd ? f->fd : cfd;
            uint32_t local[FD_SETSIZE / 32];
            size_t words = (size_t)max / 32 + 1;
            uint32_t *bits = words <= sizeof(local)/sizeof(*local) ? local : calloc(words, sizeof(*bits));
            if (!bits) { err(out_err, ENOMEM); return -1; }
            memset(bits, 0, words * sizeof(*bits));
            bits[(size_t)f->fd / 32] |= UINT32_C(1) << (f->fd % 32);
            if (cfd >= 0) bits[(size_t)cfd / 32] |= UINT32_C(1) << (cfd % 32);
            struct timeval tv = {rem / 1000, (rem % 1000) * 1000};
            rc = select(max + 1, (fd_set *)(void *)bits, NULL, NULL, &tv);
            if (bits != local) free(bits);
            if (rc < 0 && errno == EINTR) continue;
            if (rc < 0) { err(out_err, errno); return -1; }
            if (bw_cancel_is_set(current_cancel)) { err(out_err, ECANCELED); return -2; }
            if (rc == 0) {
                if (elapsed >= timeout_ms) { err(out_err, ETIMEDOUT); return -3; }
                continue;
            }
        } else
#endif
        {
            struct pollfd p[2] = {{f->fd, POLLIN, 0}, {current_cancel ? current_cancel->rd : -1, POLLIN, 0}};
            rc = poll(p, 2, rem);
            if (rc < 0 && errno == EINTR) continue;
            if (rc < 0) { err(out_err, errno); return -1; }
            if (bw_cancel_is_set(current_cancel) || p[1].revents) { err(out_err, ECANCELED); return -2; }
            if (rc == 0) {
                if (elapsed >= timeout_ms) { err(out_err, ETIMEDOUT); return -3; }
                continue;
            }
        }
        if (!n) { err(out_err, 0); return 1; }
        ssize_t r = read(f->fd, buf, n);
        if (r < 0 && errno == EINTR) continue;
        err(out_err, r < 0 ? errno : 0); return r;
    }
}
ptrdiff_t bw_fd_write(BwFd *f, const void *buf, size_t n, int *out_err)
{
    if (!f || n > PTRDIFF_MAX) { err(out_err, EINVAL); return -1; }
    /* 仅屏蔽本线程 SIGPIPE，并消费本次 write 新产生的信号。 */
    sigset_t set, old, pending;
    sigemptyset(&set); sigaddset(&set, SIGPIPE);
    int e = pthread_sigmask(SIG_BLOCK, &set, &old);
    if (e) { err(out_err, e); return -1; }
    bool had = sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE);
#ifdef F_SETNOSIGPIPE
    /* Darwin 的 SIGPIPE 可能延迟送达。仅在 PAL 自身写入期间禁止，
     * 不改变普通外部程序继承的管道默认信号语义。 */
    bool restore_nosigpipe = f->fifo && fcntl(f->fd, F_GETNOSIGPIPE) == 0 &&
        fcntl(f->fd, F_SETNOSIGPIPE, 1) == 0;
#endif
    size_t pos = 0; ptrdiff_t result = (ptrdiff_t)n;
    while (pos < n) {
        int rc = ready(f, POLLOUT);
        if (rc < 0) { e = rc == -2 ? ECANCELED : errno; result = -1; break; }
        size_t chunk = n-pos;
        if (thread_cancel() && chunk > 512) chunk = 512;
        ssize_t r = write(f->fd, (const char *)buf+pos, chunk);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { e = r < 0 ? errno : EIO; result = -1; break; }
        pos += (size_t)r;
    }
    if (e == EPIPE && !had && sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE)) {
        int signal_number; (void)sigwait(&set, &signal_number);
    }
#ifdef F_SETNOSIGPIPE
    if (restore_nosigpipe) (void)fcntl(f->fd, F_SETNOSIGPIPE, 0);
#endif
    pthread_sigmask(SIG_SETMASK, &old, NULL); err(out_err, e); return result;
}
bool bw_fd_is_tty(const BwFd *f) { return f && isatty(f->fd); }
bool bw_fd_truncate(BwFd *f, int *out_err)
{
    if (!f) { err(out_err, EINVAL); return false; }
    bool ok = ftruncate(f->fd, 0) == 0 && lseek(f->fd, 0, SEEK_SET) == 0;
    err(out_err, ok ? 0 : errno); return ok;
}
bool bw_fd_same_file(const BwFd *a, const BwFd *b)
{
    if (!a || !b) return false;
    struct stat sa, sb;
    return fstat(a->fd, &sa) == 0 && fstat(b->fd, &sb) == 0 &&
        S_ISREG(sa.st_mode) && S_ISREG(sb.st_mode) &&
        sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
}

BwJob *bw_job_create(void) { return calloc(1, sizeof(BwJob)); }
void bw_job_destroy(BwJob *j) { free(j); }

static void free_env(char **env, size_t n)
{
    if (env) { for (size_t i = 0; i < n; i++) free(env[i]); free(env); }
}

static BwProc *spawn_process(const BwSpawnOpts *o, int *out_err, bool launch)
{
    if (!o || !o->exe_path || !o->cwd || !o->argv || !o->argc ||
        o->argc >= SIZE_MAX/sizeof(char *) || o->env_count >= SIZE_MAX/sizeof(char *) ||
        (o->env_count && !o->env) || o->is_batch) { err(out_err, EINVAL); return NULL; }
    BwProc *proc = calloc(1, sizeof(*proc));
    char **args = calloc(o->argc+1, sizeof(*args));
    char **env = calloc(o->env_count+1, sizeof(*env));
    BwStrBuf exe; bw_sb_init(&exe);
    int e = ENOMEM;
    if (!proc || !args || !env || !bw_pal_resolve_path(o->cwd, o->exe_path, &exe)) goto fail;
    for (size_t i = 0; i < o->argc; i++) {
        if (!o->argv[i]) { e = EINVAL; goto fail; }
        args[i] = (char *)o->argv[i];
    }
    for (size_t i = 0; i < o->env_count; i++) {
        const BwEnvKV *v = &o->env[i];
        if (!v->name || !v->name_len || (v->value_len && !v->value) ||
            (v->value_len > SIZE_MAX-2 || v->name_len > SIZE_MAX-v->value_len-2) || memchr(v->name, '=', v->name_len) ||
            memchr(v->name, 0, v->name_len) || (v->value_len && memchr(v->value, 0, v->value_len))) {
            e = EINVAL; goto fail;
        }
        env[i] = malloc(v->name_len + v->value_len + 2);
        if (!env[i]) goto fail;
        memcpy(env[i], v->name, v->name_len); env[i][v->name_len] = '=';
        if (v->value_len) memcpy(env[i]+v->name_len+1, v->value, v->value_len);
        env[i][v->name_len+v->value_len+1] = 0;
    }
    int p[2], fds[3] = {o->fd_in ? o->fd_in->fd : 0, o->fd_out ? o->fd_out->fd : 1, o->fd_err ? o->fd_err->fd : 2};
    pthread_mutex_lock(&spawn_lock);
    if (!raw_pipe(p)) { e = errno; pthread_mutex_unlock(&spawn_lock); goto fail; }
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        if ((launch ? setsid() < 0 : setpgid(0, 0) != 0) || chdir(o->cwd)) goto child_fail;
        for (int i = 0; i < 3; i++) {
            if (fds[i] != i && dup2(fds[i], i) < 0) goto child_fail;
        }
        execve(exe.data, args, env);
child_fail:
        e = errno; (void)write(p[1], &e, sizeof(e)); _exit(127);
    }
    e = errno; close(p[1]); pthread_mutex_unlock(&spawn_lock);
    if (pid < 0) { close(p[0]); goto fail; }
    ssize_t n;
    do { n = read(p[0], &e, sizeof(e)); } while (n < 0 && errno == EINTR);
    close(p[0]);
    if (n != 0) {
        if (n < 0) { e = errno; kill(-pid, SIGKILL); }
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        goto fail;
    }
    if ((e = pthread_mutex_init(&proc->lock, NULL)) != 0) {
        kill(-pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        goto fail;
    }
    proc->pid = pid;
    free(args); free_env(env, o->env_count); bw_sb_destroy(&exe); err(out_err, 0); return proc;
fail:
    free(proc); free(args); free_env(env, o->env_count); bw_sb_destroy(&exe); err(out_err, e); return NULL;
}

BwProc *bw_pal_spawn(const BwSpawnOpts *o, int *out_err)
{
    return spawn_process(o, out_err, false);
}

bool bw_pal_launch_detached(const BwSpawnOpts *o, BwLaunchPublishFn publish, void *publish_ctx,
                            uint32_t *out_pid, int *out_err, bool *unsafe_batch)
{
    if (unsafe_batch) *unsafe_batch = false;
    if (!o || !out_pid || !o->fd_in || !o->fd_out || !o->fd_err) { err(out_err, EINVAL); return false; }
    BwProc *p = spawn_process(o, out_err, true);
    if (!p) return false;
    if (publish && !publish((uint32_t)p->pid, publish_ctx)) {
        kill(-p->pid, SIGKILL);
        while (waitpid(p->pid, NULL, 0) < 0 && errno == EINTR) {}
        pthread_mutex_destroy(&p->lock);
        free(p);
        err(out_err, EPIPE);
        return false;
    }
    *out_pid = (uint32_t)p->pid;
    pthread_mutex_destroy(&p->lock);
    free(p);
    return true;
}

bool bw_pal_wait(BwProc *p, BwCancelToken *t, int *code, int *out_err)
{
    if (!p) { err(out_err, EINVAL); return false; }
    for (;;) {
        pthread_mutex_lock(&p->lock);
        if (p->waited) {
            if (code) *code = p->code;
            pthread_mutex_unlock(&p->lock);
            err(out_err, 0); return true;
        }
        bool cancel = bw_cancel_is_set(t);
        if (cancel) kill(-p->pid, SIGKILL);
        int status;
        /* 回收与信号检查必须在同一锁内；不得持锁阻塞等待退出。 */
        pid_t r = waitpid(p->pid, &status, WNOHANG);
        int e = errno;
        if (r > 0) {
            p->waited = true;
            p->code = WIFEXITED(status) ? WEXITSTATUS(status) : 128+WTERMSIG(status);
            if (code) *code = p->code;
        } else if (r < 0 && e == ECHILD) {
            p->waited = true;
            p->code = 127;
        }
        pthread_mutex_unlock(&p->lock);
        if (r > 0) { err(out_err, cancel ? ECANCELED : 0); return !cancel; }
        if (r < 0 && e != EINTR) { err(out_err, e); return false; }
        if (r == 0) {
            struct pollfd fd = {t && !cancel ? t->rd : -1, POLLIN, 0};
            (void)poll(&fd, 1, 10);
        }
    }
}
bool bw_pal_proc_signal(BwProc *p, BwSignal sig, int *out_err)
{
    if (!p) { err(out_err, EINVAL); return false; }
    pthread_mutex_lock(&p->lock);
    bool ok = false;
    if (p->waited) err(out_err, ESRCH);
    else ok = bw_pal_kill((uint32_t)p->pid, sig, out_err);
    pthread_mutex_unlock(&p->lock);
    return ok;
}
void bw_pal_proc_destroy(BwProc *p)
{
    if (p) {
        if (!p->waited) { kill(-p->pid, SIGKILL); (void)bw_pal_wait(p, NULL, NULL, NULL); }
        pthread_mutex_destroy(&p->lock);
        free(p);
    }
}
uint32_t bw_pal_proc_pid(const BwProc *p) { return p ? (uint32_t)p->pid : 0; }
uint32_t bw_pal_current_pid(void) { return (uint32_t)getpid(); }

static void *thread_main(void *arg) { BwThread *t = arg; t->fn(t->arg); return NULL; }
BwThread *bw_thread_spawn(BwThreadFn fn, void *arg)
{
    if (!fn) return NULL;
    BwThread *t = malloc(sizeof(*t)); if (!t) return NULL;
    t->fn = fn; t->arg = arg;
    if (pthread_create(&t->thread, NULL, thread_main, t)) { free(t); return NULL; }
    return t;
}
void bw_thread_join(BwThread *t) { if (t) { pthread_join(t->thread, NULL); free(t); } }

static bool query_stat(const char *cwd, const char *path, bool follow, BwStat *out, BwFileId *id)
{
    memset(out, 0, sizeof(*out));
    if (id) *id = (BwFileId){0};
    BwStrBuf p; bw_sb_init(&p);
    if (!bw_pal_resolve_path(cwd, path, &p)) return false;
    struct stat s; int rc = follow ? stat(p.data, &s) : lstat(p.data, &s);
    if (!rc) {
        out->exists = true; out->is_dir = S_ISDIR(s.st_mode); out->is_regular = S_ISREG(s.st_mode);
        out->is_symlink = S_ISLNK(s.st_mode); out->size = (uint64_t)s.st_size;
        out->mtime_sec = (int64_t)s.st_mtime;
        if (id) *id = (BwFileId){(uint64_t)s.st_dev, (uint64_t)s.st_ino};
        else {
            out->readable = access(p.data, R_OK) == 0; out->writable = access(p.data, W_OK) == 0;
            out->executable = access(p.data, X_OK) == 0;
        }
    }
    bw_sb_destroy(&p); return rc == 0;
}
bool bw_pal_walk_stat(const char *cwd, const char *path, bool follow, BwStat *out, BwFileId *id)
{
    return query_stat(cwd,path,follow,out,id);
}
bool bw_pal_stat(const char *cwd, const char *path, bool follow, BwStat *out)
{
    return query_stat(cwd,path,follow,out,NULL);
}
bool bw_pal_mkdir(const char *cwd, const char *path, int *out_err)
{
    if (!path || !*path) { err(out_err, EINVAL); return false; }
    BwStrBuf p; bw_sb_init(&p);
    if (!bw_pal_resolve_path(cwd, path, &p)) { bw_sb_destroy(&p); err(out_err, EINVAL); return false; }
    int rc = mkdir(p.data, 0777);
    int e = rc == 0 ? 0 : errno;
    bw_sb_destroy(&p); err(out_err, e); return rc == 0;
}
bool bw_pal_unlink(const char *cwd, const char *path, bool force_readonly, int *out_err)
{
    (void)force_readonly;
    if (!path || !*path) { err(out_err, EINVAL); return false; }
    BwStrBuf p; bw_sb_init(&p);
    if (!bw_pal_resolve_path(cwd, path, &p)) { bw_sb_destroy(&p); err(out_err, EINVAL); return false; }
    int rc = unlink(p.data);
    int e = rc == 0 ? 0 : errno;
    bw_sb_destroy(&p); err(out_err, e); return rc == 0;
}
bool bw_pal_unlink_same_file(const char *cwd, const char *path, BwFd *expected, bool force_readonly, int *out_err)
{
    (void)force_readonly;
    BwStrBuf full = {0};
    struct stat old, current;
    int e = EINVAL;
    if (!expected || !path || !*path || !bw_pal_resolve_path(cwd, path, &full) || full.len <= 1) goto done;
    if (fstat(expected->fd, &old) != 0) { e = errno; goto done; }
    if (!S_ISREG(old.st_mode)) goto done;
    char *name = strrchr(full.data, '/');
    *name++ = 0;
    int parent = open(*full.data ? full.data : "/", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if (parent < 0) { e = errno; goto done; }
    if (fstatat(parent, name, &current, AT_SYMLINK_NOFOLLOW) != 0) e = errno;
    else if (!S_ISREG(current.st_mode) || old.st_dev != current.st_dev || old.st_ino != current.st_ino) e = EAGAIN;
    else e = unlinkat(parent, name, 0) == 0 ? 0 : errno;
    close(parent);
done:
    bw_sb_destroy(&full);
    err(out_err, e); return e == 0;
}
bool bw_pal_rmdir(const char *cwd, const char *path, int *out_err)
{
    if (!path || !*path) { err(out_err, EINVAL); return false; }
    BwStrBuf p; bw_sb_init(&p);
    if (!bw_pal_resolve_path(cwd, path, &p)) { bw_sb_destroy(&p); err(out_err, EINVAL); return false; }
    int rc = rmdir(p.data);
    int e = rc == 0 ? 0 : errno;
    bw_sb_destroy(&p); err(out_err, e); return rc == 0;
}
/* 目录遍历始终相对于已打开的父目录，不跟随链接。 */
static bool remove_at(int parent, const char *name, const char *display, unsigned depth,
                      bool force, BwRemovedCallback cb, void *ud, int *out_err)
{
    struct stat st, opened, current;
    int e = 0;
    if (depth >= 64) { err(out_err, EINVAL); return false; }
    if (fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) != 0) goto error;
    if (!S_ISDIR(st.st_mode)) {
        if (unlinkat(parent, name, 0) != 0) goto error;
    } else {
        int fd = openat(parent, name, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if (fd < 0) goto error;
        if (fstat(fd, &opened) != 0 || opened.st_dev != st.st_dev || opened.st_ino != st.st_ino) {
            close(fd); err(out_err, EAGAIN); return false;
        }
        DIR *dir = fdopendir(fd);
        if (!dir) { e = errno; close(fd); err(out_err, e); return false; }
        for (;;) {
            errno = 0;
            struct dirent *de = readdir(dir);
            if (!de) { e = errno; break; }
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            BwStrBuf child = {0};
            if (!bw_sb_appendf(&child, "%s/%s", display, de->d_name)) e = ENOMEM;
            else if (!remove_at(fd, de->d_name, child.data, depth+1, force, cb, ud, &e)) {
                if (!e) e = EIO;
            }
            bw_sb_destroy(&child);
            if (e) break;
        }
        if (!e && (fstatat(parent, name, &current, AT_SYMLINK_NOFOLLOW) != 0 ||
                   current.st_dev != opened.st_dev || current.st_ino != opened.st_ino)) e = EAGAIN;
        if (!e && unlinkat(parent, name, AT_REMOVEDIR) != 0) e = errno;
        closedir(dir);
        if (e) goto finish;
    }
    if (cb) cb(display, ud);
    err(out_err, 0); return true;
error:
    e = errno;
finish:
    if (force && e == ENOENT) { err(out_err, 0); return true; }
    err(out_err, e); return false;
}
bool bw_pal_remove_tree(const char *cwd, const char *path, bool force, BwRemovedCallback cb, void *ud, int *out_err)
{
    BwStrBuf p = {0};
    if (!path || !*path || !bw_pal_resolve_path(cwd, path, &p) || p.len <= 1) {
        bw_sb_destroy(&p); err(out_err, EINVAL); return false;
    }
    char *name = strrchr(p.data, '/');
    *name++ = 0;
    int fd = open(*p.data ? p.data : "/", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    bool ok;
    if (fd < 0) { int e = errno; ok = force && e == ENOENT; err(out_err, ok ? 0 : e); }
    else { ok = remove_at(fd, name, path, 0, force, cb, ud, out_err); close(fd); }
    bw_sb_destroy(&p); return ok;
}
bool bw_pal_rename(const char *cwd, const char *src, const char *dst, bool replace, int *out_err)
{
    if (!src || !*src || !dst || !*dst) { err(out_err, EINVAL); return false; }
    BwStrBuf s, d; bw_sb_init(&s); bw_sb_init(&d);
    if (!bw_pal_resolve_path(cwd, src, &s) || !bw_pal_resolve_path(cwd, dst, &d)) {
        bw_sb_destroy(&s); bw_sb_destroy(&d); err(out_err, EINVAL); return false;
    }
    if (!replace) {
        struct stat st;
        if (lstat(d.data, &st) == 0) {
            bw_sb_destroy(&s); bw_sb_destroy(&d); err(out_err, EEXIST); return false;
        }
    }
    int rc = rename(s.data, d.data);
    int e = rc == 0 ? 0 : errno;
    bw_sb_destroy(&s); bw_sb_destroy(&d); err(out_err, e); return rc == 0;
}
bool bw_pal_touch_time(const char *cwd, const char *path, int *out_err)
{
    if (!path || !*path) { err(out_err, EINVAL); return false; }
    BwStrBuf p; bw_sb_init(&p);
    if (!bw_pal_resolve_path(cwd, path, &p)) { bw_sb_destroy(&p); err(out_err, EINVAL); return false; }
    int rc = utimensat(AT_FDCWD, p.data, NULL, 0);
    int e = rc == 0 ? 0 : errno;
    bw_sb_destroy(&p); err(out_err, e); return rc == 0;
}
bool bw_pal_temp_dir(BwStrBuf *out)
{
    bw_sb_clear(out);
    const char *t = getenv("TMPDIR");
    if (!t || !*t) t = "/tmp";
    size_t n = strlen(t);
    while (n > 1 && t[n - 1] == '/') --n;
    return bw_sb_append(out, t, n);
}
static bool mktemp_impl(const char *cwd, const char *tmpl, bool is_dir, BwStrBuf *out_path, BwFd **opened, int *out_err)
{
    if (!tmpl || !out_path) { err(out_err, EINVAL); return false; }
    size_t tlen = strlen(tmpl), xcount = 0;
    while (xcount < tlen && tmpl[tlen - 1 - xcount] == 'X') ++xcount;
    if (xcount < 3) { err(out_err, EINVAL); return false; }
    static const char alpha[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static atomic_uint seq;
    BwStrBuf cand, full; bw_sb_init(&cand); bw_sb_init(&full);
    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t seed = ((uint64_t)ts.tv_nsec << 16) ^ (uint64_t)getpid() ^ ((uint64_t)(uintptr_t)&cand >> 3);
    for (unsigned attempt = 0; attempt < 256; ++attempt) {
        bw_sb_clear(&cand); bw_sb_clear(&full);
        if (!bw_sb_append(&cand, tmpl, tlen - xcount)) { bw_sb_destroy(&cand); bw_sb_destroy(&full); err(out_err, ENOMEM); return false; }
        uint64_t r = seed ^ ((uint64_t)atomic_fetch_add(&seq, 1) * 0x9e3779b97f4a7c15ULL);
        for (size_t i = 0; i < xcount; ++i) {
            r ^= r >> 12; r ^= r << 25; r ^= r >> 27;
            if (!bw_sb_push_char(&cand, alpha[(r * 0x2545f4914f6cdd1dULL) % (sizeof(alpha) - 1)])) {
                bw_sb_destroy(&cand); bw_sb_destroy(&full); err(out_err, ENOMEM); return false;
            }
        }
        if (!bw_pal_resolve_path(cwd, cand.data, &full)) {
            bw_sb_destroy(&cand); bw_sb_destroy(&full); err(out_err, EINVAL); return false;
        }
        bool ok = false; int e = 0; int fd = -1;
        if (is_dir) {
            ok = mkdir(full.data, 0700) == 0;
            if (!ok) e = errno;
        } else {
            fd = open(full.data, O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC, 0600);
            if (fd >= 0) ok = true;
            else e = errno;
        }
        if (ok) {
            bw_sb_clear(out_path);
            bool copied = bw_sb_append(out_path, cand.data, cand.len);
            if (fd >= 0) {
                if (opened && copied) { *opened = wrap(fd); copied = *opened != NULL; }
                else close(fd);
            }
            if (!copied) { if (is_dir) rmdir(full.data); else unlink(full.data); bw_sb_clear(out_path); }
            bw_sb_destroy(&cand); bw_sb_destroy(&full);
            err(out_err, copied ? 0 : ENOMEM); return copied;
        }
        if (e != EEXIST) { bw_sb_destroy(&cand); bw_sb_destroy(&full); err(out_err, e); return false; }
    }
    bw_sb_destroy(&cand); bw_sb_destroy(&full); err(out_err, EEXIST); return false;
}
bool bw_pal_mktemp(const char *cwd, const char *tmpl, bool is_dir, BwStrBuf *out_path, int *out_err)
{
    return mktemp_impl(cwd, tmpl, is_dir, out_path, NULL, out_err);
}
BwFd *bw_pal_mktemp_open(const char *cwd, const char *tmpl, BwStrBuf *out_path, int *out_err)
{
    BwFd *fd = NULL;
    (void)mktemp_impl(cwd, tmpl, false, out_path, &fd, out_err);
    return fd;
}
bool bw_pal_replace_file(const char *cwd, const char *target, const char *replacement, const char *backup, int *out_err)
{
    BwStrBuf t = {0}, r = {0}, b = {0}, saved = {0};
    struct stat st;
    int e = EINVAL;
    bool ok = false, saved_old = false, linked = false;
    if (!bw_pal_resolve_path(cwd, target, &t) || !bw_pal_resolve_path(cwd, replacement, &r) ||
        (backup && !bw_pal_resolve_path(cwd, backup, &b))) goto done;
    if (lstat(t.data, &st) != 0) { e = errno; goto done; }
    if (!S_ISREG(st.st_mode)) goto done;
    int fd = open(r.data, O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if (fd < 0) { e = errno; goto done; }
    struct stat replacement_stat;
    if (fstat(fd, &replacement_stat) != 0) e = errno;
    else if (!S_ISREG(replacement_stat.st_mode)) e = EINVAL;
    else if (fchmod(fd, st.st_mode & 07777) != 0) e = errno;
    else e = 0;
    close(fd);
    if (e) goto done;
    if (backup) {
        struct stat old;
        if (lstat(b.data, &old) == 0) {
            if (S_ISDIR(old.st_mode)) { e = EISDIR; goto done; }
            if (!bw_sb_appendf(&saved, "%s.bwtools.XXXXXX", b.data)) { e = ENOMEM; goto done; }
            int fd = mkstemp(saved.data);
            if (fd < 0) { e = errno; goto done; }
            close(fd);
            if (rename(b.data, saved.data) != 0) { e = errno; unlink(saved.data); goto done; }
            saved_old = true;
        } else if (errno != ENOENT) { e = errno; goto done; }
        if (link(t.data, b.data) != 0) { e = errno; goto done; }
        linked = true;
    }
    if (rename(r.data, t.data) != 0) { e = errno; goto done; }
    ok = true; e = 0;
done:
    if (!ok && linked) (void)unlink(b.data);
    if (saved_old) {
        if (ok) (void)unlink(saved.data);
        else if (rename(saved.data, b.data) != 0) e = errno;
    }
    bw_sb_destroy(&t); bw_sb_destroy(&r); bw_sb_destroy(&b); bw_sb_destroy(&saved);
    err(out_err, e); return ok;
}
bool bw_pal_realpath(const char *cwd, const char *path, bool must_exist, BwStrBuf *out_path, int *out_err)
{
    if (!path || !*path || !out_path) { err(out_err, EINVAL); return false; }
    bw_sb_clear(out_path);
    BwStrBuf full; bw_sb_init(&full);
    if (!bw_pal_resolve_path(cwd, path, &full)) { bw_sb_destroy(&full); err(out_err, EINVAL); return false; }
    char *rp = realpath(full.data, NULL);
    if (rp) {
        bool ok = bw_sb_append_cstr(out_path, rp);
        free(rp); bw_sb_destroy(&full);
        err(out_err, ok ? 0 : ENOMEM); return ok;
    }
    int e = errno;
    if (must_exist) { bw_sb_destroy(&full); err(out_err, e); return false; }
    bool ok = bw_sb_append(out_path, full.data, full.len);
    bw_sb_destroy(&full);
    err(out_err, ok ? 0 : ENOMEM); return ok;
}
bool bw_pal_sleep_ms(uint64_t ms, BwCancelToken *cancel)
{
    struct timespec start = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        if (bw_cancel_is_set(cancel)) return false;
        struct timespec now = {0};
        (void)clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t elapsed = (uint64_t)(now.tv_sec - start.tv_sec) * 1000ULL +
            (uint64_t)((now.tv_nsec - start.tv_nsec) / 1000000L);
        if (elapsed >= ms) return true;
        uint64_t rem = ms - elapsed;
        int slice = rem > 5000 ? 5000 : (int)rem;
        if (cancel && cancel->rd >= 0) {
            struct pollfd p = { cancel->rd, POLLIN, 0 };
            int rc = poll(&p, 1, slice);
            if (rc > 0) return false;
        } else {
            struct timespec req = { (time_t)(slice / 1000), (long)(slice % 1000) * 1000000L };
            (void)nanosleep(&req, NULL);
        }
    }
}
bool bw_pal_self_exe(BwStrBuf *out)
{
    bw_sb_clear(out);
#ifdef __APPLE__
    uint32_t sz = 0;
    (void)_NSGetExecutablePath(NULL, &sz);
    if (!sz) return false;
    char *buf = malloc(sz);
    if (!buf) return false;
    bool ok = _NSGetExecutablePath(buf, &sz) == 0;
    if (ok) {
        BwStrBuf cwd; bw_sb_init(&cwd);
        ok = bw_pal_getcwd(&cwd) && bw_pal_resolve_path(cwd.data, buf, out);
        bw_sb_destroy(&cwd);
    }
    free(buf); return ok;
#else
    size_t cap = 256;
    for (;;) {
        char *buf = malloc(cap);
        if (!buf) return false;
        ssize_t n = readlink("/proc/self/exe", buf, cap);
        if (n < 0) { free(buf); return false; }
        if ((size_t)n < cap) {
            bool ok = bw_sb_append(out, buf, (size_t)n);
            free(buf); return ok;
        }
        free(buf);
        if (cap > SIZE_MAX / 2) return false;
        cap *= 2;
    }
#endif
}
bool bw_pal_hardlink_or_copy(const char *src_path, const char *dst_path, bool *out_copied, int *out_err)
{
    if (out_copied) *out_copied = false;
    if (!src_path || !dst_path) { err(out_err, EINVAL); return false; }
    if (link(src_path, dst_path) == 0) { err(out_err, 0); return true; }
    if (errno == EEXIST) { err(out_err, EEXIST); return false; }
    int src = open(src_path, O_RDONLY|O_CLOEXEC);
    if (src < 0) { err(out_err, errno); return false; }
    int dst = open(dst_path, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0755);
    if (dst < 0) { int e = errno; close(src); err(out_err, e); return false; }
    char buf[16384]; bool ok = true; int e = 0;
    for (;;) {
        ssize_t n = read(src, buf, sizeof(buf));
        if (n < 0) { if (errno == EINTR) continue; ok = false; e = errno; break; }
        if (n == 0) break;
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = write(dst, buf + off, (size_t)n - off);
            if (w < 0) { if (errno == EINTR) continue; ok = false; e = errno; break; }
            off += (size_t)w;
        }
        if (!ok) break;
    }
    close(src);
    if (close(dst) != 0 && ok) { ok = false; e = errno; }
    if (!ok) unlink(dst_path);
    else if (out_copied) *out_copied = true;
    err(out_err, e); return ok;
}
bool bw_pal_link(const char *cwd, const char *target, const char *link_path, bool symbolic, bool force, int *out_err)
{
    if (!target || !*target || !link_path || !*link_path) { err(out_err, EINVAL); return false; }
    BwStrBuf dst = {0}, src = {0};
    if (!bw_pal_resolve_path(cwd, link_path, &dst)) { err(out_err, EINVAL); return false; }
    if (!symbolic && !bw_pal_resolve_path(cwd, target, &src)) {
        bw_sb_destroy(&dst); err(out_err, EINVAL); return false;
    }
    if (!symbolic) {
        struct stat st_src, st_dst;
        if (lstat(src.data, &st_src) != 0) {
            int e = errno; bw_sb_destroy(&dst); bw_sb_destroy(&src); err(out_err, e); return false;
        }
        if (lstat(dst.data, &st_dst) == 0 && st_src.st_dev == st_dst.st_dev && st_src.st_ino == st_dst.st_ino) {
            bw_sb_destroy(&dst); bw_sb_destroy(&src);
            err(out_err, force ? 0 : EEXIST);
            return force;
        }
    }
    int rc = symbolic ? symlink(target, dst.data) : link(src.data, dst.data);
    int e = rc == 0 ? 0 : errno;
    if (rc != 0 && force && e == EEXIST) {
        /* 先在目标同目录创建临时链接再原子替换，失败时绝不破坏原文件。 */
        static _Atomic uint64_t link_seq = 0;
        BwStrBuf tmp = {0};
        const char *slash = strrchr(dst.data, '/');
        bool built = slash
            ? (bw_sb_append(&tmp, dst.data, (size_t)(slash - dst.data + 1)) &&
               bw_sb_appendf(&tmp, ".rawbash-ln-%u-%llu", (unsigned)getpid(),
                             (unsigned long long)atomic_fetch_add(&link_seq, 1) + 1))
            : bw_sb_appendf(&tmp, ".rawbash-ln-%u-%llu", (unsigned)getpid(),
                            (unsigned long long)atomic_fetch_add(&link_seq, 1) + 1);
        if (!built) { e = ENOMEM; }
        else {
            rc = symbolic ? symlink(target, tmp.data) : link(src.data, tmp.data);
            if (rc == 0) {
                if (rename(tmp.data, dst.data) == 0) { e = 0; }
                else { e = errno; (void)unlink(tmp.data); rc = -1; }
            } else {
                e = errno;
            }
        }
        bw_sb_destroy(&tmp);
    }
    bw_sb_destroy(&dst); bw_sb_destroy(&src);
    err(out_err, e); return rc == 0;
}
bool bw_pal_readdir(const char *cwd, const char *path, BwDirCallback cb, void *ud)
{
    BwStrBuf p; bw_sb_init(&p);
    if (!bw_pal_resolve_path(cwd, path, &p)) return false;
    DIR *d = opendir(p.data); if (!d) { bw_sb_destroy(&p); return false; }
    bool ok = true;
    for (;;) {
        errno = 0; struct dirent *e = readdir(d);
        if (!e) { ok = errno == 0; break; }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        BwStat s; bool is_dir = bw_pal_stat(p.data, e->d_name, true, &s) && s.is_dir;
        if (!cb(e->d_name, is_dir, ud)) break;
    }
    closedir(d); bw_sb_destroy(&p); return ok;
}
static BwExeKind candidate(const char *cwd, const char *name, BwStrBuf *out, BwStrBuf *interp, BwStrBuf *arg, int *e)
{
    BwStat s;
    if (!bw_pal_stat(cwd, name, true, &s)) return BW_EXE_NONE;
    if (!s.is_regular || !s.executable) { *e = EACCES; return BW_EXE_NONE; }
    if (!bw_pal_resolve_path(cwd, name, out)) { *e = ENOMEM; return BW_EXE_NONE; }
    BwFd *f = bw_fd_open(cwd, name, BW_OPEN_READ, NULL);
    if (f) {
        char b[4096]; ptrdiff_t n = bw_fd_read(f, b, sizeof(b), NULL); bw_fd_release(f);
        if (n > 0 && bw_parse_shebang(b, (size_t)n, interp, arg)) return BW_EXE_SHEBANG;
    }
    return BW_EXE_NATIVE;
}
BwExeKind bw_pal_find_exe(const char *cwd, const char *name, const char *path, const char *ext, BwStrBuf *out, BwStrBuf *interp, BwStrBuf *arg, int *out_err)
{
    (void)ext;
    int e = ENOENT; BwExeKind kind = BW_EXE_NONE;
    bw_sb_clear(out); bw_sb_clear(interp); bw_sb_clear(arg);
    if (!name || !*name) { err(out_err, ENOENT); return BW_EXE_NONE; }
    if (strchr(name, '/')) kind = candidate(cwd, name, out, interp, arg, &e);
    else if (path) {
        do {
            const char *end = strchr(path, ':'); size_t n = end ? (size_t)(end-path) : strlen(path);
            BwStrBuf d; bw_sb_init(&d);
            if ((n && (!bw_sb_append(&d, path, n) || !bw_sb_push_char(&d, '/'))) || !bw_sb_append_cstr(&d, name)) {
                bw_sb_destroy(&d); e = ENOMEM; break;
            }
            kind = candidate(cwd, d.data, out, interp, arg, &e); bw_sb_destroy(&d);
            if (kind || !end) break;
            path = end+1;
        } while (true);
    }
    err(out_err, kind ? 0 : e); return kind;
}
void bw_pal_iter_host_env(BwEnvIterFn cb, void *ud)
{
    for (char **p = environ; p && *p; p++) {
        const char *eq = strchr(*p, '=');
        if (eq && eq != *p) cb(*p, (size_t)(eq-*p), eq+1, strlen(eq+1), ud);
    }
}
BwConsole *bw_console_init(BwCancelToken *t)
{
    BwConsole *c = calloc(1, sizeof(*c));
    if (c) {
        c->token = t;
        c->valid = tcgetattr(STDIN_FILENO, &c->saved) == 0;
        c->pending = -1;
    }
    return c;
}
void bw_console_enter_edit(BwConsole *c)
{
    if (!c || !c->valid || c->editing) return;
    struct termios cur;
    if (tcgetattr(STDIN_FILENO, &cur) == 0) c->saved = cur;
    struct termios raw = c->saved;
    raw.c_iflag &= (tcflag_t)~(IGNBRK | BRKINT | ICRNL | INLCR | IGNCR | INPCK | ISTRIP | IXON | IXOFF | IXANY | PARMRK);
    raw.c_lflag &= (tcflag_t)~(ECHO | ECHONL | ICANON | IEXTEN | ISIG);
    raw.c_cflag = (raw.c_cflag & (tcflag_t)~(CSIZE | PARENB)) | CS8;
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    c->editing = tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0;
}
void bw_console_enter_foreground(BwConsole *c)
{
    if (c && c->editing && tcsetattr(STDIN_FILENO, TCSANOW, &c->saved) == 0)
        c->editing = false;
}
void bw_console_destroy(BwConsole *c)
{
    bw_console_enter_foreground(c);
    free(c);
}
int bw_console_width(const BwConsole *c)
{
    (void)c;
    struct winsize w;
    if (ioctl(STDERR_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col) return w.ws_col;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_col) return w.ws_col;
    return 80;
}

/* 返回字节或负值：EOF、取消、错误、短暂超时。 */
static int console_byte(BwConsole *c, int timeout)
{
    BwCancelToken *t1 = c->token;
    BwCancelToken *t2 = thread_cancel();
    if (t2 == t1) t2 = NULL;
    if (bw_cancel_is_set(t1) || bw_cancel_is_set(t2)) return -2;
    if (c->pending >= 0) {
        int b = c->pending;
        c->pending = -1;
        return b;
    }
    struct pollfd p[3] = {
        {STDIN_FILENO, POLLIN, 0},
        {t1 ? t1->rd : -1, POLLIN, 0},
        {t2 ? t2->rd : -1, POLLIN, 0}
    };
    for (;;) {
        int rc = poll(p, 3, timeout);
        if (rc < 0 && errno == EINTR) continue;
        if (rc < 0) return -3;
        if (bw_cancel_is_set(t1) || bw_cancel_is_set(t2) || p[1].revents || p[2].revents) return -2;
        if (!rc) return -4;
        unsigned char b;
        ssize_t n = read(STDIN_FILENO, &b, 1);
        if (n < 0 && errno == EINTR) continue;
        return n > 0 ? b : n == 0 ? -1 : -3;
    }
}

static BwKeyKind byte_status(int b)
{
    return b == -2 ? BW_KEY_INTERRUPTED : b == -1 ? BW_KEY_EOF : BW_KEY_ERROR;
}
static BwKeyKind escape_key(BwConsole *c)
{
    int b = console_byte(c, 40);
    if (b == -4) return BW_KEY_ESC;
    if (b < 0) return byte_status(b);
    if (b == 'b' || b == 'B') return BW_KEY_ALT_B;
    if (b == 'f' || b == 'F') return BW_KEY_ALT_F;
    if (b != '[' && b != 'O') { c->pending = b; return BW_KEY_ESC; }
    char seq[24];
    size_t n = 0;
    do {
        b = console_byte(c, 40);
        if (b == -4) return BW_KEY_ESC;
        if (b < 0) return byte_status(b);
        if (n == sizeof(seq) - 1) return BW_KEY_NONE;
        seq[n++] = (char)b;
    } while (b < 0x40 || b > 0x7e);
    seq[n] = 0;
    if (!strcmp(seq, "1;5C")) return BW_KEY_CTRL_RIGHT;
    if (!strcmp(seq, "1;5D")) return BW_KEY_CTRL_LEFT;
    if (!strcmp(seq, "3~")) return BW_KEY_DELETE;
    if (!strcmp(seq, "1~") || !strcmp(seq, "7~")) return BW_KEY_HOME;
    if (!strcmp(seq, "4~") || !strcmp(seq, "8~")) return BW_KEY_END;
    if (n != 1) return BW_KEY_NONE;
    switch (b) {
    case 'A': return BW_KEY_UP;
    case 'B': return BW_KEY_DOWN;
    case 'C': return BW_KEY_RIGHT;
    case 'D': return BW_KEY_LEFT;
    case 'H': return BW_KEY_HOME;
    case 'F': return BW_KEY_END;
    default: return BW_KEY_NONE;
    }
}
bool bw_console_read_key(BwConsole *c, BwKeyEvent *out)
{
    if (!out) return false;
    *out = (BwKeyEvent){BW_KEY_ERROR, 0};
    if (!c) return false;
    int b;
    do {
        b = console_byte(c, -1);
        if (!(c->cr && b == 10)) break;
        c->cr = false;
    } while (true);
    c->cr = b == 13;
    if (b < 0) out->kind = byte_status(b);
    else if (b == 27) out->kind = escape_key(c);
    else if (b < 128) *out = bw_console_char_key((uint32_t)b);
    else {
        char bytes[4] = {(char)b, 0, 0, 0};
        size_t n = b >= 0xc2 && b <= 0xdf ? 2 : b >= 0xe0 && b <= 0xef ? 3 :
                   b >= 0xf0 && b <= 0xf4 ? 4 : 1;
        size_t i;
        for (i = 1; i < n; i++) {
            b = console_byte(c, -1);
            if (b == -2 || b == -3) { out->kind = byte_status(b); return b != -3; }
            if (b < 0 || (b & 0xc0) != 0x80) { c->pending = b; break; }
            bytes[i] = (char)b;
        }
        uint32_t cp;
        bw_utf8_decode(bytes, i, &cp);
        *out = (BwKeyEvent){BW_KEY_CHAR, cp};
    }
    return out->kind != BW_KEY_ERROR;
}
ptrdiff_t bw_console_read_line_utf8(BwConsole *c, BwStrBuf *out)
{
    BwFd *f = bw_fd_std(0); if (!f) return -1;
    bool editing = c && c->editing;
    if (editing) bw_console_enter_foreground(c);
    bool registered = c && c->token && bw_cancel_register_thread(c->token);
    bw_sb_clear(out); ptrdiff_t n;
    char ch;
    while ((n = bw_fd_read(f, &ch, 1, NULL)) > 0) {
        if (!bw_sb_push_char(out, ch)) { n = -1; break; }
        if (ch == '\n') break;
    }
    if (registered) bw_cancel_unregister_thread(c->token);
    bw_fd_release(f);
    if (editing) bw_console_enter_edit(c);
    return n < 0 ? n : (ptrdiff_t)out->len;
}


bool bw_pal_kill(uint32_t pid, BwSignal sig, int *out_err)
{
    int signo;
    switch (sig) {
        case BW_SIG_NONE: signo = 0; break;
        case BW_SIG_HUP: signo = SIGHUP; break;
        case BW_SIG_INT: signo = SIGINT; break;
        case BW_SIG_KILL: signo = SIGKILL; break;
        case BW_SIG_TERM: signo = SIGTERM; break;
        default: err(out_err, EINVAL); return false;
    }
    if (!pid || pid > INT_MAX) { err(out_err, EINVAL); return false; }
    bool ok = kill((pid_t)pid, signo) == 0;
    err(out_err, ok ? 0 : errno); return ok;
}

struct BwProcSub {
    char dir[64], path[80];
    bool for_read;
    atomic_bool finish_requested;
    int fifo;
    BwCancelToken *cancel;
    BwFd *pump;
    BwThread *thread;
    int abort_fd[2];
};
static bool procsub_wait(BwProcSub *ps, int timeout, bool check_cancel)
{
    struct pollfd p[2] = {{ps->abort_fd[0], POLLIN, 0},
        {check_cancel && ps->cancel ? ps->cancel->rd : -1, POLLIN, 0}};
    for (;;) {
        if (check_cancel && bw_cancel_is_set(ps->cancel)) return false;
        int n = poll(p, 2, timeout);
        if (n < 0 && errno == EINTR) continue;
        return n >= 0 && !p[0].revents && !p[1].revents;
    }
}
static bool procsub_ready(BwProcSub *ps, int timeout)
{
    return procsub_wait(ps, timeout, true);
}
static void procsub_worker(void *ud)
{
    BwProcSub *ps = ud;
    int fifo = ps->fifo;
    if (ps->for_read) {
        /* 取消与客户阻塞 open 可能同时发生：首次握手仅由 finish 中止，
         * 一旦握手成功立即响应取消，避免客户永远等不到写端。 */
        while (procsub_wait(ps, 0, false)) {
            fifo = open(ps->path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
            if (fifo >= 0) break;
            if (errno != ENXIO && errno != EINTR) break;
            if (!procsub_wait(ps, 1, false)) break;
        }
    }
    if (fifo >= 0) {
#ifdef F_SETNOSIGPIPE
        (void)fcntl(fifo, F_SETNOSIGPIPE, 1);
        (void)fcntl(ps->pump->fd, F_SETNOSIGPIPE, 1);
#endif
        int in = ps->for_read ? ps->pump->fd : fifo;
        int out = ps->for_read ? fifo : ps->pump->fd;
        /* 仅泵端非阻塞，交给 shell 的另一端保持同步。 */
        int flags = fcntl(ps->pump->fd, F_GETFL);
        sigset_t mask, pending;
        sigemptyset(&mask); sigaddset(&mask, SIGPIPE);
        bool saw_writer = false;
        if (flags >= 0 && !fcntl(ps->pump->fd, F_SETFL, flags|O_NONBLOCK) &&
            !pthread_sigmask(SIG_BLOCK, &mask, NULL)) {
            bool had = sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE);
            bool got_epipe = false;
            char buf[8192];
            /* Darwin 对 FIFO/匿名管道的 poll 就绪通知存在 EOF 竞态。
             * 数据端始终非阻塞，先尝试 I/O，再在 EAGAIN 时等待控制管道。 */
            while (procsub_ready(ps, 0)) {
                ssize_t n = read(in, buf, sizeof(buf));
                if (n < 0 && errno == EINTR) continue;
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    if (!ps->for_read) saw_writer = true;
                    if (!procsub_ready(ps, 1)) break;
                    continue;
                }
                if (n == 0 && !ps->for_read && !saw_writer &&
                    !atomic_load(&ps->finish_requested)) {
                    if (!procsub_ready(ps, 1)) break;
                    continue;
                }
                if (n <= 0) break;
                saw_writer = true;
                size_t pos = 0;
                while (pos < (size_t)n && procsub_ready(ps, 0)) {
                    ssize_t k = write(out, buf + pos, (size_t)n - pos);
                    if (k < 0 && errno == EINTR) continue;
                    if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                        if (!procsub_ready(ps, 1)) break;
                        continue;
                    }
                    if (k <= 0) { if (k < 0 && errno == EPIPE) got_epipe = true; break; }
                    pos += (size_t)k;
                }
                if (pos != (size_t)n) break;
            }
            if (got_epipe && !had && sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE)) {
                int sig_num; (void)sigwait(&mask, &sig_num);
            }
        }
        bw_fd_release(ps->pump); ps->pump = NULL;
        if (!ps->for_read && !saw_writer) {
            /* 取消与客户阻塞 open(O_WRONLY) 可能同时发生：在首次见到写端或
             * finish 前保持 FIFO 读端开启，避免客户永久等不到读端。 */
            char discard[1];
            while (!atomic_load(&ps->finish_requested) && procsub_wait(ps, 0, false)) {
                ssize_t probe = read(fifo, discard, sizeof(discard));
                if (probe > 0 || (probe < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
                    break;
                if (probe < 0 && errno == EINTR) continue;
                if (!procsub_wait(ps, 1, false)) break;
            }
        }
        close(fifo);
    }
    bw_fd_release(ps->pump); ps->pump = NULL;
}
BwProcSub *bw_pal_procsub_create(bool for_read, BwCancelToken *cancel,
                                BwFd **out_shell_fd, BwStrBuf *out_path, int *out_err)
{
    *out_shell_fd = NULL;
    BwProcSub *ps = calloc(1, sizeof(*ps));
    BwFd *r = NULL, *w = NULL;
    if (!ps) { err(out_err, ENOMEM); return NULL; }
    ps->abort_fd[0] = ps->abort_fd[1] = -1;
    ps->for_read = for_read; ps->cancel = cancel;
    atomic_init(&ps->finish_requested, false);
    ps->fifo = -1;
    int e = 0;
    strcpy(ps->dir, "/tmp/rawbash-procsub-XXXXXX");
    if (!mkdtemp(ps->dir)) { e = errno; ps->dir[0] = 0; goto fail; }
    snprintf(ps->path, sizeof(ps->path), "%s/fifo", ps->dir);
    if (mkfifo(ps->path, 0600)) { e = errno; goto fail; }
    /* 发布路径前建立读端，保证立即写入并关闭的客户的数据仍可排空。 */
    if (!for_read) {
        ps->fifo = open(ps->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (ps->fifo < 0) { e = errno; goto fail; }
    }
    pthread_mutex_lock(&spawn_lock);
    bool ok = raw_pipe(ps->abort_fd);
    pthread_mutex_unlock(&spawn_lock);
    if (!ok) { e = errno; ps->abort_fd[0] = ps->abort_fd[1] = -1; goto fail; }
    if (!bw_fd_pipe(&r, &w, &e)) goto fail;
    ps->pump = for_read ? r : w;
    bw_sb_clear(out_path);
    if (!bw_sb_append_cstr(out_path, ps->path)) { e = ENOMEM; goto fail; }
    ps->thread = bw_thread_spawn(procsub_worker, ps);
    if (!ps->thread) { e = EAGAIN; goto fail; }
    *out_shell_fd = for_read ? w : r;
    err(out_err, 0); return ps;
fail:
    bw_fd_release(r); bw_fd_release(w);
    ps->pump = NULL;
    bw_pal_procsub_close(ps);
    err(out_err, e); return NULL;
}
void bw_pal_procsub_finish(BwProcSub *ps, bool graceful_drain)
{
    if (!ps) return;
    if (ps->thread) {
        atomic_store(&ps->finish_requested, true);
        if (!graceful_drain || ps->for_read) {
            char c = 1;
            ssize_t n;
            do { n = write(ps->abort_fd[1], &c, 1); } while (n < 0 && errno == EINTR);
        }
        bw_thread_join(ps->thread);
    } else if (ps->fifo >= 0) close(ps->fifo);
    if (ps->abort_fd[0] >= 0) close(ps->abort_fd[0]);
    if (ps->abort_fd[1] >= 0) close(ps->abort_fd[1]);
    if (*ps->path) unlink(ps->path);
    if (*ps->dir) rmdir(ps->dir);
    free(ps);
}

bool bw_fd_is_procsub_peer(const BwFd *fd) { return fd && fd->procsub_peer; }
void bw_pal_procsub_close(BwProcSub *ps)
{
    bw_pal_procsub_finish(ps, false);
}
