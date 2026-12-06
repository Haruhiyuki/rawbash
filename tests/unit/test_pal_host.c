#define _POSIX_C_SOURCE 200809L
#include "pal/bw_pal.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

static void read_all(BwFd *r, BwStrBuf *s)
{
    char buf[1024]; ptrdiff_t n;
    while ((n = bw_fd_read(r, buf, sizeof(buf), NULL)) > 0) assert(bw_sb_append(s, buf, (size_t)n));
    assert(n == 0);
}
static BwProc *spawn(const char *probe, const char *cwd, const char *const *argv, size_t n, BwFd *r, BwFd *w, BwJob *j)
{
    const BwEnvKV env[] = {{"PAL_TEST", 8, "value", 5}};
    BwSpawnOpts o = {probe, argv, n, cwd, env, 1, r, w, NULL, j, false};
    int e = 0; BwProc *p = bw_pal_spawn(&o, &e); assert(p && !e);
    assert(bw_pal_proc_pid(p)); return p;
}
static void wait_ok(BwProc *p)
{
    int code, e;
    assert(bw_pal_wait(p, NULL, &code, &e) && !e && code == 0);
    bw_pal_proc_destroy(p);
}
typedef struct { BwFd *fd, *ready; BwCancelToken *t; ptrdiff_t result; int err; } Reader;
static void reader(void *arg)
{
    Reader *r = arg; char c;
    assert(bw_cancel_register_thread(r->t));
    assert(bw_fd_write(r->ready, "r", 1, NULL) == 1);
    r->result = bw_fd_read(r->fd, &c, 1, &r->err);
    bw_cancel_unregister_thread(r->t);
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *probe = argv[1];
    BwStrBuf cwd, data; bw_sb_init(&cwd); bw_sb_init(&data);
    assert(bw_pal_getcwd(&cwd));
    int e;
    BwFd *r, *w;
    assert(bw_fd_pipe(&r, &w, &e));
    const char bytes[] = {'a', '\r', '\n', 0, 26};
    assert(bw_fd_write(w, bytes, sizeof(bytes), &e) == (ptrdiff_t)sizeof(bytes));
    bw_fd_release(w); read_all(r, &data); bw_fd_release(r);
    assert(data.len == sizeof(bytes) && !memcmp(data.data, bytes, sizeof(bytes)));
    assert(bw_fd_pipe(&r, &w, &e)); bw_fd_release(r);
    assert(bw_fd_write(w, "x", 1, &e) == -1 && e == EPIPE); bw_fd_release(w);
    BwFd *null = bw_fd_open(cwd.data, "/dev/null", BW_OPEN_RDWR, &e);
    assert(null && bw_fd_write(null, bytes, sizeof(bytes), &e) == (ptrdiff_t)sizeof(bytes));
    char tmp[8]; assert(bw_fd_read(null, tmp, sizeof(tmp), &e) == 0);
    BwJob *job = bw_job_create(); assert(job);
    assert(bw_fd_pipe(&r, &w, &e));
    const char *env_args[] = {probe, "--dump-env", "PAL_TEST"};
    BwProc *p = spawn(probe, cwd.data, env_args, 3, null, w, job);
    bw_fd_release(w); bw_sb_clear(&data); read_all(r, &data); bw_fd_release(r); wait_ok(p);
    assert(!strcmp(data.data, "ENV:PAL_TEST=value\n"));

    BwFd *mid_r, *mid_w, *out_r, *out_w;
    assert(bw_fd_pipe(&mid_r, &mid_w, &e)); assert(bw_fd_pipe(&out_r, &out_w, &e));
    const char *writer[] = {probe, "--write-bytes", "200000", "65"};
    const char *echo[] = {probe, "--echo-stdin"};
    BwProc *a = spawn(probe, cwd.data, writer, 4, null, mid_w, job);
    BwProc *b = spawn(probe, cwd.data, echo, 2, mid_r, out_w, job);
    bw_fd_release(mid_r); bw_fd_release(mid_w); bw_fd_release(out_w);
    bw_sb_clear(&data); read_all(out_r, &data); bw_fd_release(out_r);
    wait_ok(a); wait_ok(b); assert(data.len == 200000 && data.data[199999] == 'A');

    assert(bw_fd_pipe(&r, &w, &e));
    a = spawn(probe, cwd.data, writer, 4, null, w, job);
    const char *early[] = {probe, "--early-close"};
    b = spawn(probe, cwd.data, early, 2, r, null, job);
    bw_fd_release(r); bw_fd_release(w);
    wait_ok(b); int code; assert(bw_pal_wait(a, NULL, &code, &e) && code != 0); bw_pal_proc_destroy(a);

    BwCancelToken *t = bw_cancel_create(); assert(t);
    assert(bw_fd_pipe(&r, &w, &e));
    BwFd *ready_r, *ready_w; assert(bw_fd_pipe(&ready_r, &ready_w, &e));
    Reader rd = {r, ready_w, t, 0, 0}; BwThread *th = bw_thread_spawn(reader, &rd); assert(th);
    assert(bw_fd_read(ready_r, tmp, 1, &e) == 1);
    struct timespec delay = {0, 20000000}; nanosleep(&delay, NULL);
    bw_cancel_trigger(t); bw_thread_join(th);
    bw_fd_release(ready_r); bw_fd_release(ready_w);
    assert(rd.result == -2 && rd.err == ECANCELED);
    bw_fd_release(r); bw_fd_release(w); bw_cancel_reset(t); assert(!bw_cancel_is_set(t));
    const char *sleep[] = {probe, "--sleep-ms", "10000"};
    p = spawn(probe, cwd.data, sleep, 3, null, null, job);
    bw_cancel_trigger(t); assert(!bw_pal_wait(p, t, &code, &e) && e == ECANCELED); bw_pal_proc_destroy(p);
    bw_cancel_destroy(t);

    char filename[] = "/tmp/bash-win-pal-test-XXXXXX";
    int fd = mkstemp(filename); assert(fd >= 0); close(fd);
    BwFd *f = bw_fd_open(cwd.data, filename, BW_OPEN_WRITE_TRUNC, &e); assert(f);
    assert(bw_fd_write(f, bytes, sizeof(bytes), &e) == (ptrdiff_t)sizeof(bytes)); bw_fd_release(f);
    f = bw_fd_open(cwd.data, filename, BW_OPEN_WRITE_APPEND, &e); assert(f);
    assert(bw_fd_write(f, "z", 1, &e) == 1); bw_fd_release(f);
    f = bw_fd_open(cwd.data, filename, BW_OPEN_READ, &e); assert(f);
    bw_sb_clear(&data); read_all(f, &data); bw_fd_release(f); assert(data.len == sizeof(bytes)+1 && data.data[sizeof(bytes)] == 'z');
    /* 独占创建不得覆盖已有内容，空设备仍允许写入。 */
    assert(!bw_fd_open(cwd.data, filename, BW_OPEN_WRITE_EXCL, &e) && e == EEXIST);
    f = bw_fd_open(cwd.data, filename, BW_OPEN_READ, &e); assert(f);
    bw_sb_clear(&data); read_all(f, &data); bw_fd_release(f);
    assert(data.len == sizeof(bytes)+1 && data.data[sizeof(bytes)] == 'z');
    assert(unlink(filename) == 0);
    f = bw_fd_open(cwd.data, filename, BW_OPEN_WRITE_EXCL, &e); assert(f);
    bw_fd_release(f); assert(unlink(filename) == 0);
    f = bw_fd_open(cwd.data, "/dev/null", BW_OPEN_WRITE_EXCL, &e); assert(f); bw_fd_release(f);
    /* 独占临时文件直接返回原句柄，且默认权限严格。 */
    BwStrBuf temp_path = {0};
    f = bw_pal_mktemp_open("/tmp", "/tmp/bash-win-pal-open.XXXXXX", &temp_path, &e);
    assert(f && bw_fd_write(f, "before", 6, &e) == 6);
    struct stat st;
    assert(stat(temp_path.data, &st) == 0 && (st.st_mode & 0777) == 0600);
    assert(bw_fd_truncate(f, &e) && bw_fd_write(f, "after", 5, &e) == 5);
    bw_fd_release(f);
    f = bw_fd_open_raw("/tmp", temp_path.data, BW_OPEN_READ, &e);
    assert(f); bw_sb_clear(&data); read_all(f, &data); bw_fd_release(f);
    assert(data.len == 5 && !memcmp(data.data,"after",5));
    assert(bw_pal_unlink("/tmp", temp_path.data, false, &e));
    bw_sb_destroy(&temp_path);
    /* 临时读流兼顾短内容和超过管道容量的内容，均可直接读取至 EOF。 */
    f = bw_fd_temp_readonly(bytes, sizeof(bytes), &e); assert(f);
    bw_sb_clear(&data); read_all(f, &data); bw_fd_release(f);
    assert(data.len == sizeof(bytes) && !memcmp(data.data, bytes, sizeof(bytes)));
    char *large = malloc(128 * 1024); assert(large); memset(large, 'x', 128 * 1024);
    f = bw_fd_temp_readonly(large, 128 * 1024, &e); assert(f);
    assert(bw_fd_write(f, "x", 1, &e) < 0);
    bw_sb_clear(&data); read_all(f, &data); bw_fd_release(f);
    assert(data.len == 128 * 1024 && !memcmp(data.data, large, data.len)); free(large);
    bw_fd_release(null); bw_job_destroy(job); bw_sb_destroy(&cwd); bw_sb_destroy(&data);
    return 0;
}
