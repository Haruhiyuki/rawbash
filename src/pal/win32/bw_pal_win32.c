#include "pal/bw_pal.h"
#include "pal/bw_console_keys.h"
#include "base/bw_utf8.h"
#include <windows.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
#define PROC_THREAD_ATTRIBUTE_JOB_LIST ProcThreadAttributeValue(13, FALSE, TRUE, FALSE)
#endif
#ifndef FILE_DISPOSITION_FLAG_DELETE
#define FILE_DISPOSITION_FLAG_DELETE 0x00000001u
#endif
#ifndef FILE_DISPOSITION_FLAG_POSIX_SEMANTICS
#define FILE_DISPOSITION_FLAG_POSIX_SEMANTICS 0x00000002u
#endif
#ifndef FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE
#define FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE 0x00000010u
#endif
typedef struct { ULONG Flags; } BwFileDispositionInfoEx;
enum { BW_FILE_DISPOSITION_EX_CLASS = 21 };

struct BwFd { HANDLE h; volatile LONG refs; bool procsub_peer; };
typedef struct CancelEntry { HANDLE thread; BwCancelToken *token; struct CancelEntry *next; } CancelEntry;
struct BwCancelToken { HANDLE event, stop, worker; CRITICAL_SECTION lock; CancelEntry *entries; };
struct BwJob { HANDLE h; };
struct BwProc { HANDLE h; DWORD pid; BwJob *task_job; };
struct BwThread { HANDLE h; BwThreadFn fn; void *arg; };
#ifndef DISABLE_NEWLINE_AUTO_RETURN
#define DISABLE_NEWLINE_AUTO_RETURN 0x0008
#endif
struct BwConsole {
    HANDLE in, outputs[2];
    DWORD saved_mode, output_modes[2];
    BwCancelToken *token;
    bool mode_valid, editing, output_valid[2], output_dirty[2], cr;
    KEY_EVENT_RECORD pending;
    WORD repeats;
    uint16_t surrogate;
};
/* 使用 Win32 TLS，避免 MinGW 的模拟 TLS 引入 libwinpthread 运行时。 */
static INIT_ONCE cancel_tls_once = INIT_ONCE_STATIC_INIT;
static DWORD cancel_tls = TLS_OUT_OF_INDEXES;
static BOOL CALLBACK init_cancel_tls(PINIT_ONCE once, PVOID param, PVOID *context)
{
    (void)once; (void)param; (void)context;
    cancel_tls = TlsAlloc();
    return cancel_tls != TLS_OUT_OF_INDEXES;
}
static CancelEntry *thread_entry(void)
{
    if (!InitOnceExecuteOnce(&cancel_tls_once, init_cancel_tls, NULL, NULL)) return NULL;
    return TlsGetValue(cancel_tls);
}
static BwCancelToken *thread_cancel(void)
{
    CancelEntry *e = thread_entry();
    return e ? e->token : NULL;
}
static PVOID volatile console_token;
static volatile LONG console_callbacks;

static void err(int *out, int e) { if (out) *out = e; }
static int winerr(DWORD e)
{
    switch (e) {
        case ERROR_SUCCESS: return 0;
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_MOD_NOT_FOUND: return ENOENT;
        case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_PRIVILEGE_NOT_HELD: return EACCES;
        case ERROR_BAD_EXE_FORMAT: return ENOEXEC;
        case ERROR_BROKEN_PIPE: case ERROR_NO_DATA: case ERROR_PIPE_NOT_CONNECTED: return EPIPE;
        case ERROR_OPERATION_ABORTED: return ECANCELED;
        case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: return ENOMEM;
        case ERROR_FILENAME_EXCED_RANGE: return ENAMETOOLONG;
        case ERROR_INVALID_HANDLE: return EBADF;
        case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return EEXIST;
        case ERROR_NOT_SAME_DEVICE: return EXDEV;
        case ERROR_DIR_NOT_EMPTY: return ENOTEMPTY;
        case ERROR_INVALID_PARAMETER: case ERROR_INVALID_NAME: return EINVAL;
        case ERROR_DISK_FULL: return ENOSPC;
        default: return EIO;
    }
}
static int codecerr(BwCodecStatus s)
{
    switch (s) {
        case BW_CODEC_OK: return 0;
        case BW_CODEC_ERR_OOM: return ENOMEM;
        case BW_CODEC_ERR_TOO_LONG: return E2BIG;
        default: return EINVAL;
    }
}
static bool valid_handle(HANDLE h) { return h && h != INVALID_HANDLE_VALUE && h != (HANDLE)(LONG_PTR)-2; }
static BwFd *wrap(HANDLE h)
{
    if (!valid_handle(h)) return NULL;
    BwFd *f = malloc(sizeof(*f));
    if (!f) { CloseHandle(h); SetLastError(ERROR_OUTOFMEMORY); return NULL; }
    f->h = h; f->refs = 1; f->procsub_peer = false;
    return f;
}
static HANDLE duplicate(HANDLE h, BOOL inherit)
{
    HANDLE d = NULL;
    if (!valid_handle(h) || !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d, 0, inherit, DUPLICATE_SAME_ACCESS)) return NULL;
    return d;
}
static DWORD std_id(int i) { return i == 0 ? STD_INPUT_HANDLE : i == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE; }
BwFd *bw_fd_std(int i) { return i >= 0 && i <= 2 ? wrap(duplicate(GetStdHandle(std_id(i)), FALSE)) : NULL; }
BwFd *bw_fd_retain(BwFd *f) { if (f) InterlockedIncrement(&f->refs); return f; }
void bw_fd_release(BwFd *f) { if (f && InterlockedDecrement(&f->refs) == 0) { CloseHandle(f->h); free(f); } }

static wchar_t *wide(const char *s)
{
    uint16_t *w = NULL;
    if (!s || !bw_utf8_to_utf16(s, strlen(s), &w, NULL)) return NULL;
    return (wchar_t *)w;
}
static bool utf8(const wchar_t *w, size_t n, BwStrBuf *out)
{
    bw_sb_clear(out);
    return bw_utf16_to_utf8((const uint16_t *)w, n, out);
}
static wchar_t *wide_path(const char *cwd, const char *path, int *e)
{
    BwStrBuf s; bw_sb_init(&s);
    BwCodecStatus rc = bw_win_resolve_path(cwd, path, true, &s);
    wchar_t *w = rc == BW_CODEC_OK ? wide(s.data) : NULL;
    if (!w) err(e, rc == BW_CODEC_OK ? ENOMEM : codecerr(rc));
    bw_sb_destroy(&s); return w;
}
bool bw_pal_resolve_path(const char *cwd, const char *path, BwStrBuf *out)
{
    return bw_win_resolve_path(cwd, path, true, out) == BW_CODEC_OK;
}
bool bw_pal_getcwd(BwStrBuf *out)
{
    DWORD n = GetCurrentDirectoryW(0, NULL);
    if (!n) return false;
    wchar_t *p = malloc((size_t)n * sizeof(*p));
    if (!p) return false;
    DWORD k = GetCurrentDirectoryW(n, p);
    bool ok = k && k < n && utf8(p, k, out);
    free(p); return ok;
}
/* 仅允许严格格式的端点；shell 重定向还必须匹配本进程登记项。 */
typedef struct ProcSubEndpoint {
    char path[128];
    bool for_read;
    struct ProcSubEndpoint *next;
} ProcSubEndpoint;
static SRWLOCK procsub_lock = SRWLOCK_INIT;
static ProcSubEndpoint *procsub_endpoints;
static bool procsub_lookup_locked(const char *path, bool *out_for_read)
{
    for (ProcSubEndpoint *p = procsub_endpoints; p; p = p->next) {
        if (!strcmp(path, p->path)) {
            if (out_for_read) *out_for_read = p->for_read;
            return true;
        }
    }
    return false;
}
static bool procsub_registered_locked(const char *path)
{
    return procsub_lookup_locked(path, NULL);
}
static bool procsub_lookup(const char *path, bool *out_for_read)
{
    AcquireSRWLockShared(&procsub_lock);
    bool found = procsub_lookup_locked(path, out_for_read);
    ReleaseSRWLockShared(&procsub_lock);
    return found;
}
static bool procsub_path_dir(const char *path, bool *out_for_read)
{
    const char prefix[] = "\\\\.\\pipe\\rawbash-";
    if (strncmp(path, prefix, sizeof(prefix) - 1)) return false;
    const char *p = path + sizeof(prefix) - 1;
    if ((*p != 'r' && *p != 'w') || p[1] != '-') return false;
    bool for_read = (*p == 'r');
    p += 2;
    for (int i = 0; i < 2; ++i) {
        if (*p < '0' || *p > '9') return false;
        while (*p >= '0' && *p <= '9') ++p;
        if (*p++ != '-') return false;
    }
    if (strlen(p) != 16) return false;
    for (; *p; ++p)
        if (!(*p >= '0' && *p <= '9') && !(*p >= 'a' && *p <= 'f') &&
            !(*p >= 'A' && *p <= 'F')) return false;
    if (out_for_read) *out_for_read = for_read;
    return true;
}
static bool procsub_path(const char *path)
{
    return procsub_path_dir(path, NULL);
}
static BwFd *open_impl(const char *cwd, const char *path, BwOpenMode mode, bool map_dev_null, int *out_err)
{
    if (!path) { err(out_err, EINVAL); return NULL; }
    bool dev_null = map_dev_null && bw_is_dev_null_target(path, strlen(path));
    bool named_pipe = procsub_path(path);
    wchar_t *p = dev_null ? wide("NUL") : named_pipe ? wide(path) : wide_path(cwd, path, out_err);
    if (!p) {
        if (dev_null || named_pipe) err(out_err, ENOMEM);
        return NULL;
    }
    DWORD access, creation;
    switch (mode) {
        case BW_OPEN_READ: access = GENERIC_READ; creation = OPEN_EXISTING; break;
        case BW_OPEN_WRITE_TRUNC: access = GENERIC_WRITE; creation = CREATE_ALWAYS; break;
        case BW_OPEN_WRITE_APPEND: access = FILE_APPEND_DATA; creation = OPEN_ALWAYS; break;
        case BW_OPEN_RDWR: access = GENERIC_READ|GENERIC_WRITE; creation = OPEN_ALWAYS; break;
        case BW_OPEN_WRITE_EXCL: access = GENERIC_WRITE; creation = CREATE_NEW; break;
        default: free(p); err(out_err, EINVAL); return NULL;
    }
    if (dev_null || named_pipe) creation = OPEN_EXISTING;
    if (named_pipe && mode == BW_OPEN_WRITE_APPEND) access = GENERIC_WRITE;
    DWORD attrs = FILE_ATTRIBUTE_NORMAL |
        (named_pipe ? SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION : 0);
    if (named_pipe && map_dev_null) {
        AcquireSRWLockShared(&procsub_lock);
        if (!procsub_registered_locked(path)) {
            ReleaseSRWLockShared(&procsub_lock);
            free(p); err(out_err, EACCES); return NULL;
        }
    }
    HANDLE h = CreateFileW(p, access, named_pipe ? 0 : FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        NULL, creation, attrs, NULL);
    DWORD e = GetLastError();
    if (named_pipe && map_dev_null) ReleaseSRWLockShared(&procsub_lock);
    if (!named_pipe && !valid_handle(h) && mode == BW_OPEN_WRITE_EXCL && (e == ERROR_FILE_EXISTS || e == ERROR_ALREADY_EXISTS)) {
        h = CreateFileW(p, access, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (valid_handle(h) && GetFileType(h) == FILE_TYPE_DISK) {
            CloseHandle(h); h = INVALID_HANDLE_VALUE;
        }
    }
    free(p);
    BwFd *f = wrap(h);
    if (f) f->procsub_peer = named_pipe;
    err(out_err, f ? 0 : winerr(valid_handle(h) ? GetLastError() : e)); return f;
}
BwFd *bw_fd_open(const char *cwd, const char *path, BwOpenMode mode, int *out_err)
{
    return open_impl(cwd, path, mode, true, out_err);
}
BwFd *bw_fd_open_raw(const char *cwd, const char *path, BwOpenMode mode, int *out_err)
{
    return open_impl(cwd, path, mode, false, out_err);
}
bool bw_fd_pipe(BwFd **r, BwFd **w, int *out_err)
{
    *r = NULL; *w = NULL;
    HANDLE a, b;
    if (!CreatePipe(&a, &b, NULL, 65536)) { err(out_err, winerr(GetLastError())); return false; }
    *r = wrap(a); *w = wrap(b);
    if (!*r || !*w) { bw_fd_release(*r); bw_fd_release(*w); *r = NULL; *w = NULL; err(out_err, ENOMEM); return false; }
    err(out_err, 0); return true;
}

BwFd *bw_fd_temp_readonly(const void *data, size_t len, int *out_err)
{
    BwFd *r = NULL, *w = NULL;
    if (len <= 4096) {
        if (!bw_fd_pipe(&r, &w, out_err)) return NULL;
    } else {
        wchar_t dir[MAX_PATH+1], name[MAX_PATH+1];
        DWORD n = GetTempPathW(MAX_PATH+1, dir);
        if (!n || n >= MAX_PATH+1) { err(out_err, EIO); return NULL; }
        static volatile LONG serial;
        HANDLE h = INVALID_HANDLE_VALUE;
        DWORD e = ERROR_FILE_EXISTS;
        /* 非零编号只生成路径；CREATE_NEW 原子取得文件，不打开任何现有路径。 */
        for (unsigned i = 0; i < 256; ++i) {
            UINT id = ((UINT)GetCurrentProcessId() + (UINT)InterlockedIncrement(&serial)) & 0xffffu;
            if (!id) continue;
            if (!GetTempFileNameW(dir, L"bwh", id, name)) { e = GetLastError(); break; }
            h = CreateFileW(name, GENERIC_READ|GENERIC_WRITE, FILE_SHARE_DELETE,
                NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE, NULL);
            if (valid_handle(h)) break;
            e = GetLastError();
            if (e != ERROR_FILE_EXISTS && e != ERROR_ALREADY_EXISTS) break;
        }
        if (!valid_handle(h)) { err(out_err, winerr(e)); return NULL; }
        w = wrap(h);
        if (!w) { err(out_err, ENOMEM); return NULL; }
    }
    size_t off = 0;
    while (off < len) {
        ptrdiff_t n = bw_fd_write(w, (const char *)data + off, len - off, out_err);
        if (n <= 0) { bw_fd_release(r); bw_fd_release(w); return NULL; }
        off += (size_t)n;
    }
    if (!r) {
        LARGE_INTEGER zero = {0};
        if (!SetFilePointerEx(w->h, zero, NULL, FILE_BEGIN)) {
            err(out_err, winerr(GetLastError())); bw_fd_release(w); return NULL;
        }
        /* 降低返回句柄的权限，避免 heredoc 的读取端可被用于写入。 */
        HANDLE read = NULL;
        if (!DuplicateHandle(GetCurrentProcess(), w->h, GetCurrentProcess(), &read,
            FILE_GENERIC_READ, FALSE, 0)) {
            err(out_err, winerr(GetLastError())); bw_fd_release(w); return NULL;
        }
        r = wrap(read);
        if (!r) { err(out_err, ENOMEM); bw_fd_release(w); return NULL; }
    }
    bw_fd_release(w); err(out_err, 0); return r;
}
bool bw_pal_default_path(BwStrBuf *out)
{
    wchar_t system[MAX_PATH+1], windows[MAX_PATH+1];
    UINT n = GetSystemDirectoryW(system, MAX_PATH+1), k = GetWindowsDirectoryW(windows, MAX_PATH+1);
    return n && n <= MAX_PATH && k && k <= MAX_PATH && utf8(system, n, out) &&
        bw_sb_push_char(out, ';') && bw_utf16_to_utf8((const uint16_t *)windows, k, out);
}

/* 控制台回调仅置位 event。独立工作线程反复取消同步 I/O，覆盖置位与进入 ReadFile/WriteFile 间的竞态。 */
static DWORD WINAPI cancel_worker(LPVOID arg)
{
    BwCancelToken *t = arg;
    HANDLE events[2] = {t->stop, t->event};
    while (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0+1) {
        EnterCriticalSection(&t->lock);
        if (bw_cancel_is_set(t)) {
            for (CancelEntry *e = t->entries; e; e = e->next) (void)CancelSynchronousIo(e->thread);
        }
        LeaveCriticalSection(&t->lock);
        if (WaitForSingleObject(t->stop, 10) == WAIT_OBJECT_0) break;
    }
    return 0;
}
BwCancelToken *bw_cancel_create(void)
{
    BwCancelToken *t = calloc(1, sizeof(*t)); if (!t) return NULL;
    InitializeCriticalSection(&t->lock);
    t->event = CreateEventW(NULL, TRUE, FALSE, NULL);
    t->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (t->event && t->stop) t->worker = CreateThread(NULL, 0, cancel_worker, t, 0, NULL);
    if (!t->worker) { bw_cancel_destroy(t); return NULL; }
    return t;
}
void bw_cancel_destroy(BwCancelToken *t)
{
    if (!t) return;
    if (t->worker) { SetEvent(t->stop); WaitForSingleObject(t->worker, INFINITE); CloseHandle(t->worker); }
    if (t->event) CloseHandle(t->event);
    if (t->stop) CloseHandle(t->stop);
    DeleteCriticalSection(&t->lock); free(t);
}
void bw_cancel_trigger(BwCancelToken *t) { if (t) SetEvent(t->event); }
bool bw_cancel_is_set(const BwCancelToken *t) { return t && WaitForSingleObject(t->event, 0) == WAIT_OBJECT_0; }
void bw_cancel_reset(BwCancelToken *t)
{
    if (!t) return;
    EnterCriticalSection(&t->lock);
    ResetEvent(t->event);
    LeaveCriticalSection(&t->lock);
}
bool bw_cancel_register_thread(BwCancelToken *t)
{
    if (!t || !InitOnceExecuteOnce(&cancel_tls_once, init_cancel_tls, NULL, NULL) ||
        TlsGetValue(cancel_tls)) return false;
    CancelEntry *e = malloc(sizeof(*e)); if (!e) return false;
    e->token = t;
    /* GetCurrentThread 是伪句柄，只允许在此处显式转换为真实线程句柄。 */
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &e->thread, 0, FALSE, DUPLICATE_SAME_ACCESS)) { free(e); return false; }
    if (!TlsSetValue(cancel_tls, e)) { CloseHandle(e->thread); free(e); return false; }
    EnterCriticalSection(&t->lock);
    e->next = t->entries; t->entries = e;
    LeaveCriticalSection(&t->lock);
    return true;
}
void bw_cancel_unregister_thread(BwCancelToken *t)
{
    CancelEntry *e = thread_entry();
    if (!t || !e || e->token != t) return;
    EnterCriticalSection(&t->lock);
    CancelEntry **p = &t->entries;
    while (*p && *p != e) p = &(*p)->next;
    if (*p) *p = e->next;
    LeaveCriticalSection(&t->lock);
    (void)TlsSetValue(cancel_tls, NULL);
    CloseHandle(e->thread); free(e);
}
ptrdiff_t bw_fd_read(BwFd *f, void *buf, size_t n, int *out_err)
{
    if (!f || n > PTRDIFF_MAX) { err(out_err, EINVAL); return -1; }
    if (bw_cancel_is_set(thread_cancel())) { err(out_err, ECANCELED); return -2; }
    if (!n) { err(out_err, 0); return 0; }
    DWORD got = 0, chunk = n > MAXDWORD ? MAXDWORD : (DWORD)n;
    if (!ReadFile(f->h, buf, chunk, &got, NULL)) {
        int e = winerr(GetLastError());
        if (e == EPIPE) { err(out_err, 0); return 0; }
        err(out_err, e); return e == ECANCELED ? -2 : -1;
    }
    err(out_err, 0); return (ptrdiff_t)got;
}
ptrdiff_t bw_fd_read_timeout(BwFd *f, void *buf, size_t n, uint64_t timeout_ms, int *out_err)
{
    if (!f || n > PTRDIFF_MAX) { err(out_err, EINVAL); return -1; }
    BwCancelToken *cancel = thread_cancel();
    if (bw_cancel_is_set(cancel)) { err(out_err, ECANCELED); return -2; }
    DWORD type = GetFileType(f->h);
    if (type == FILE_TYPE_DISK || type == FILE_TYPE_UNKNOWN || (type == FILE_TYPE_CHAR && !bw_fd_is_tty(f))) {
        if (!n) { err(out_err, 0); return 1; }
        return bw_fd_read(f, buf, n, out_err);
    }
    ULONGLONG start = GetTickCount64();
    if (type == FILE_TYPE_PIPE) {
        for (;;) {
            if (bw_cancel_is_set(cancel)) { err(out_err, ECANCELED); return -2; }
            DWORD avail = 0;
            if (!PeekNamedPipe(f->h, NULL, 0, NULL, &avail, NULL)) {
                DWORD e = GetLastError();
                if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) {
                    err(out_err, 0); return !n ? 1 : 0;
                }
                err(out_err, winerr(e)); return -1;
            }
            if (avail > 0) {
                if (!n) { err(out_err, 0); return 1; }
                return bw_fd_read(f, buf, n, out_err);
            }
            ULONGLONG elapsed = GetTickCount64() - start;
            if (elapsed >= timeout_ms) { err(out_err, ETIMEDOUT); return -3; }
            ULONGLONG rem = timeout_ms - elapsed;
            DWORD slice = rem > 10 ? 10 : (DWORD)rem;
            if (cancel) {
                if (WaitForSingleObject(cancel->event, slice) == WAIT_OBJECT_0) {
                    err(out_err, ECANCELED); return -2;
                }
            } else Sleep(slice);
        }
    }
    /* Console TTY：带截止时间读取需临时关闭 ENABLE_LINE_INPUT，防止输入部分字符不回车时挂死。 */
    DWORD saved_mode = 0;
    bool mode_changed = false;
    if (n && GetConsoleMode(f->h, &saved_mode) && (saved_mode & ENABLE_LINE_INPUT)) {
        if (SetConsoleMode(f->h, saved_mode & ~(DWORD)ENABLE_LINE_INPUT))
            mode_changed = true;
    }
    ptrdiff_t result = -1;
    for (;;) {
        if (bw_cancel_is_set(cancel)) { err(out_err, ECANCELED); result = -2; break; }
        ULONGLONG elapsed = GetTickCount64() - start;
        DWORD rem = elapsed >= timeout_ms ? 0 :
            (timeout_ms - elapsed > (uint64_t)(INFINITE - 1) ? (INFINITE - 1) : (DWORD)(timeout_ms - elapsed));
        HANDLE hs[2] = {f->h, cancel ? cancel->event : NULL};
        DWORD count = cancel ? 2 : 1;
        DWORD w = WaitForMultipleObjects(count, hs, FALSE, rem);
        if (w == WAIT_TIMEOUT) { err(out_err, ETIMEDOUT); result = -3; break; }
        if (w == WAIT_OBJECT_0 + 1 || bw_cancel_is_set(cancel)) { err(out_err, ECANCELED); result = -2; break; }
        if (w != WAIT_OBJECT_0) { err(out_err, winerr(GetLastError())); result = -1; break; }
        INPUT_RECORD rec = {0};
        DWORD got = 0;
        if (!PeekConsoleInputW(f->h, &rec, 1, &got)) { err(out_err, winerr(GetLastError())); result = -1; break; }
        if (!got) {
            if (GetTickCount64() - start >= timeout_ms) { err(out_err, ETIMEDOUT); result = -3; break; }
            continue;
        }
        if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown || !rec.Event.KeyEvent.uChar.UnicodeChar) {
            (void)ReadConsoleInputW(f->h, &rec, 1, &got);
            continue;
        }
        if (!n) { err(out_err, 0); result = 1; break; }
        result = bw_fd_read(f, buf, n, out_err);
        break;
    }
    if (mode_changed) (void)SetConsoleMode(f->h, saved_mode);
    return result;
}
ptrdiff_t bw_fd_write(BwFd *f, const void *buf, size_t n, int *out_err)
{
    if (!f || n > PTRDIFF_MAX) { err(out_err, EINVAL); return -1; }
    if (bw_cancel_is_set(thread_cancel())) { err(out_err, ECANCELED); return -1; }
    if (n && bw_fd_is_tty(f)) {
        uint16_t *text = NULL; size_t count = 0;
        if (!bw_utf8_to_utf16(buf, n, &text, &count)) { err(out_err, ENOMEM); return -1; }
        size_t off = 0;
        while (off < count) {
            DWORD chunk = count-off > 32768 ? 32768 : (DWORD)(count-off);
            /* 避免分块时拆开代理对。 */
            if (off+chunk < count && text[off+chunk-1] >= 0xd800 && text[off+chunk-1] <= 0xdbff) chunk--;
            DWORD got;
            if (bw_cancel_is_set(thread_cancel())) { free(text); err(out_err, ECANCELED); return -1; }
            if (!WriteConsoleW(f->h, text+off, chunk, &got, NULL) || !got) {
                int e = winerr(GetLastError()); free(text); err(out_err, e ? e : EIO); return -1;
            }
            off += got;
        }
        free(text); err(out_err, 0); return (ptrdiff_t)n;
    }
    size_t pos = 0;
    while (pos < n) {
        if (bw_cancel_is_set(thread_cancel())) { err(out_err, ECANCELED); return -1; }
        DWORD chunk = n-pos > MAXDWORD ? MAXDWORD : (DWORD)(n-pos), got = 0;
        if (!WriteFile(f->h, (const char *)buf+pos, chunk, &got, NULL)) { err(out_err, winerr(GetLastError())); return -1; }
        if (!got) { err(out_err, EIO); return -1; }
        pos += got;
    }
    err(out_err, 0); return (ptrdiff_t)n;
}
bool bw_fd_is_tty(const BwFd *f) { DWORD m; return f && GetConsoleMode(f->h, &m); }
bool bw_fd_truncate(BwFd *f, int *out_err)
{
    if (!f) { err(out_err, EINVAL); return false; }
    LARGE_INTEGER zero = {0};
    bool ok = SetFilePointerEx(f->h, zero, NULL, FILE_BEGIN) && SetEndOfFile(f->h);
    err(out_err, ok ? 0 : winerr(GetLastError())); return ok;
}
bool bw_fd_same_file(const BwFd *a, const BwFd *b)
{
    if (!a || !b) return false;
    if (GetFileType(a->h) != FILE_TYPE_DISK || GetFileType(b->h) != FILE_TYPE_DISK) return false;
    BY_HANDLE_FILE_INFORMATION ia = {0}, ib = {0};
    return GetFileInformationByHandle(a->h, &ia) && GetFileInformationByHandle(b->h, &ib) &&
        ia.dwVolumeSerialNumber == ib.dwVolumeSerialNumber &&
        ia.nFileIndexHigh == ib.nFileIndexHigh && ia.nFileIndexLow == ib.nFileIndexLow;
}

BwJob *bw_job_create(void)
{
    BwJob *j = malloc(sizeof(*j)); if (!j) return NULL;
    j->h = CreateJobObjectW(NULL, NULL);
    if (!j->h) { free(j); return NULL; }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {0};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(j->h, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
        CloseHandle(j->h); free(j); return NULL;
    }
    return j;
}
void bw_job_destroy(BwJob *j) { if (j) { CloseHandle(j->h); free(j); } }

static BwProc *spawn_process(const BwSpawnOpts *o, int *out_err, bool *unsafe_batch, bool launch)
{
    if (unsafe_batch) *unsafe_batch = false;
    if (!o || !o->exe_path || !o->cwd || !o->argv || !o->argc) { err(out_err, EINVAL); return NULL; }
    int e = ENOMEM;
    BwProc *p = calloc(1, sizeof(*p));
    wchar_t *exe = NULL, *cwd = NULL;
    uint16_t *cmdline = NULL, *env = NULL;
    size_t len;
    HANDLE inherited[3] = {0}, originals[3] = {0}, streams[3] = {0};
    unsigned int used = 0;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    bool initialized = false, success = false;
    if (!p) goto done;
    /* 根 Job 托管全部子进程，独立任务 Job 仅用于取消本次进程树。 */
    p->task_job = bw_job_create();
    if (!p->task_job) { e = winerr(GetLastError()); if (!e) e = ENOMEM; goto done; }
    exe = wide_path(o->cwd, o->exe_path, &e);
    cwd = wide_path(o->cwd, ".", &e);
    if (!exe || !cwd) goto done;
    BwCodecStatus status;
    if (o->is_batch) {
        wchar_t system[MAX_PATH+1];
        UINT n = GetSystemDirectoryW(system, MAX_PATH+1);
        if (!n || n >= MAX_PATH+1) { e = EIO; goto done; }
        BwStrBuf sys, batch; bw_sb_init(&sys); bw_sb_init(&batch);
        bool ok = utf8(system, n, &sys) && bw_sb_append_cstr(&sys, "\\cmd.exe") &&
            utf8(exe, wcslen(exe), &batch);
        status = ok ? bw_win_encode_cmd_batch(sys.data, batch.data, o->argv+1, o->argc-1, &cmdline, &len) : BW_CODEC_ERR_OOM;
        if (unsafe_batch && status == BW_CODEC_ERR_UNSAFE_BATCH_CHAR) *unsafe_batch = true;
        if (status == BW_CODEC_OK) {
            free(exe); exe = wide(sys.data);
            if (!exe) status = BW_CODEC_ERR_OOM;
        }
        bw_sb_destroy(&sys); bw_sb_destroy(&batch);
    } else status = bw_win_encode_argv_ucrt(o->argv, o->argc, &cmdline, &len);
    if (status != BW_CODEC_OK) { e = codecerr(status); goto done; }
    status = bw_win_build_env_block(o->env, o->env_count, &env, &len);
    if (status != BW_CODEC_OK) { e = codecerr(status); goto done; }
    BwFd *fds[3] = {o->fd_in, o->fd_out, o->fd_err};
    for (int i = 0; i < 3; i++) {
        HANDLE h = fds[i] ? fds[i]->h : GetStdHandle(std_id(i));
        unsigned int j;
        for (j = 0; j < used; j++) if (valid_handle(h) && h == originals[j]) break;
        if (j == used) {
            HANDLE d = duplicate(h, TRUE);
            if (!d && !valid_handle(h)) {
                SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
                d = CreateFileW(L"NUL", i == 0 ? GENERIC_READ : GENERIC_WRITE, FILE_SHARE_READ|FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
            }
            if (!valid_handle(d)) { e = winerr(GetLastError()); goto done; }
            originals[used] = h; inherited[used++] = d;
        }
        streams[i] = inherited[j];
    }
    SIZE_T bytes = 0;
    (void)InitializeProcThreadAttributeList(NULL, 2, 0, &bytes);
    attrs = malloc(bytes);
    if (!attrs) goto done;
    if (!InitializeProcThreadAttributeList(attrs, 2, 0, &bytes)) { e = winerr(GetLastError()); goto done; }
    initialized = true;
    bool managed = !launch && o->job;
    HANDLE jobs[2] = {managed ? o->job->h : p->task_job->h, p->task_job->h};
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, used*sizeof(HANDLE), NULL, NULL) ||
        !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs, (managed ? 2u : 1u)*sizeof(HANDLE), NULL, NULL)) {
        e = winerr(GetLastError()); goto done;
    }
    STARTUPINFOEXW si = {0}; PROCESS_INFORMATION pi = {0};
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = streams[0]; si.StartupInfo.hStdOutput = streams[1]; si.StartupInfo.hStdError = streams[2];
    si.lpAttributeList = attrs;
    BOOL started = CreateProcessW(exe, (wchar_t *)cmdline, NULL, NULL, TRUE,
        EXTENDED_STARTUPINFO_PRESENT|CREATE_UNICODE_ENVIRONMENT|(launch ? CREATE_NO_WINDOW : 0), env, cwd, &si.StartupInfo, &pi);
    e = started ? 0 : winerr(GetLastError());
    /* 无论创建成败，立即关闭本次继承副本。 */
    for (unsigned int i = 0; i < used; i++) CloseHandle(inherited[i]);
    used = 0;
    if (started) { CloseHandle(pi.hThread); p->h = pi.hProcess; p->pid = pi.dwProcessId; success = true; }
done:
    for (unsigned int i = 0; i < used; i++) CloseHandle(inherited[i]);
    if (initialized) DeleteProcThreadAttributeList(attrs);
    free(attrs); free(exe); free(cwd); free(cmdline); free(env);
    if (!success && p) { bw_job_destroy(p->task_job); free(p); p = NULL; }
    err(out_err, e); return p;
}
BwProc *bw_pal_spawn_with_reason(const BwSpawnOpts *o, int *out_err, bool *unsafe_batch)
{
    return spawn_process(o, out_err, unsafe_batch, false);
}

bool bw_pal_launch_detached(const BwSpawnOpts *o, BwLaunchPublishFn publish, void *publish_ctx,
                            uint32_t *out_pid, int *out_err, bool *unsafe_batch)
{
    if (!o || !out_pid || !o->fd_in || !o->fd_out || !o->fd_err) { err(out_err, EINVAL); return false; }
    BwProc *p = spawn_process(o, out_err, unsafe_batch, true);
    if (!p) return false;
    /* Only this launch owns the temporary job. Keep kill-on-close until PID publication and commit succeed. */
    HANDLE job = p->task_job->h;
    bool published = !publish || publish(p->pid, publish_ctx);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {0};
    BOOL ok = published &&
        QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info), NULL);
    if (ok) {
        info.BasicLimitInformation.LimitFlags &= ~(DWORD)JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        ok = SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    if (!ok) {
        TerminateJobObject(job, 1);
        err(out_err, published ? EIO : EPIPE);
    } else *out_pid = p->pid;
    bw_pal_proc_destroy(p);
    return ok != FALSE;
}

BwProc *bw_pal_spawn(const BwSpawnOpts *o, int *out_err)
{
    return bw_pal_spawn_with_reason(o, out_err, NULL);
}
bool bw_pal_wait(BwProc *p, BwCancelToken *t, int *code, int *out_err)
{
    if (!p) { err(out_err, EINVAL); return false; }
    HANDLE events[2] = {p->h, t ? t->event : NULL};
    DWORD wait = WaitForMultipleObjects(t ? 2 : 1, events, FALSE, INFINITE);
    if (wait == WAIT_OBJECT_0+1) {
        if (!TerminateJobObject(p->task_job->h, 130)) { err(out_err, winerr(GetLastError())); return false; }
        if (WaitForSingleObject(p->h, INFINITE) != WAIT_OBJECT_0) { err(out_err, winerr(GetLastError())); return false; }
        err(out_err, ECANCELED); return false;
    }
    DWORD value;
    if (wait != WAIT_OBJECT_0 || !GetExitCodeProcess(p->h, &value)) { err(out_err, winerr(GetLastError())); return false; }
    if (code) *code = (int)value;
    err(out_err, 0); return true;
}
void bw_pal_proc_destroy(BwProc *p) { if (p) { bw_job_destroy(p->task_job); CloseHandle(p->h); free(p); } }
uint32_t bw_pal_proc_pid(const BwProc *p) { return p ? p->pid : 0; }
uint32_t bw_pal_current_pid(void) { return GetCurrentProcessId(); }

static DWORD WINAPI thread_main(LPVOID arg) { BwThread *t = arg; t->fn(t->arg); return 0; }
BwThread *bw_thread_spawn(BwThreadFn fn, void *arg)
{
    if (!fn) return NULL;
    BwThread *t = malloc(sizeof(*t)); if (!t) return NULL;
    t->fn = fn; t->arg = arg; t->h = CreateThread(NULL, 0, thread_main, t, 0, NULL);
    if (!t->h) { free(t); return NULL; } return t;
}
void bw_thread_join(BwThread *t) { if (t) { WaitForSingleObject(t->h, INFINITE); CloseHandle(t->h); free(t); } }

static bool ext_is(const char *name, const char *ext)
{
    size_t n = strlen(name), k = strlen(ext);
    if (n < k) return false;
    const char *s = name+n-k;
    for (size_t i = 0; i < k; i++) {
        char c = s[i]; if (c >= 'A' && c <= 'Z') c = (char)(c+'a'-'A');
        if (c != ext[i]) return false;
    }
    return true;
}
static bool access_file(const wchar_t *p, DWORD access, DWORD flags)
{
    HANDLE h = CreateFileW(p, access, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, NULL, OPEN_EXISTING, flags, NULL);
    if (!valid_handle(h)) return false;
    CloseHandle(h); return true;
}
static bool query_stat(const char *cwd, const char *path, bool follow, BwStat *out, BwFileId *id)
{
    memset(out, 0, sizeof(*out));
    if (id) *id = (BwFileId){0};
    bool for_read = false;
    if (path && procsub_path_dir(path, &for_read)) {
        if (!procsub_lookup(path, &for_read)) {
            wchar_t *w = wide(path);
            bool alive = w && (WaitNamedPipeW(w, NMPWAIT_NOWAIT) || GetLastError() == ERROR_SEM_TIMEOUT);
            free(w);
            if (!alive) return false;
        }
        out->exists = true;
        out->readable = for_read;
        out->writable = !for_read;
        return true;
    }
    wchar_t *p = wide_path(cwd, path, NULL); if (!p) return false;
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT);
    HANDLE h = CreateFileW(p, FILE_READ_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, NULL, OPEN_EXISTING, flags, NULL);
    BY_HANDLE_FILE_INFORMATION info = {0};
    bool ok = valid_handle(h) && GetFileInformationByHandle(h, &info);
    if (ok) {
        DWORD a = info.dwFileAttributes;
        out->exists = true; out->is_dir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
        FILE_ATTRIBUTE_TAG_INFO tag = {0};
        if (!follow && (a & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) ||
                tag.ReparseTag == IO_REPARSE_TAG_SYMLINK || tag.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT) {
                out->is_symlink = true;
                out->is_dir = false;
            }
        }
        out->is_regular = !out->is_dir && !out->is_symlink && GetFileType(h) == FILE_TYPE_DISK;
        out->is_hidden = (a & FILE_ATTRIBUTE_HIDDEN) != 0;
        out->size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
        uint64_t ft = ((uint64_t)info.ftLastWriteTime.dwHighDateTime << 32) | info.ftLastWriteTime.dwLowDateTime;
        const uint64_t epoch = 116444736000000000ULL;
        if (ft >= epoch) out->mtime_sec = (int64_t)((ft - epoch) / 10000000ULL);
        else {
            uint64_t diff = epoch - ft;
            out->mtime_sec = -(int64_t)((diff + 9999999ULL) / 10000000ULL);
        }
        if (id) *id = (BwFileId){info.dwVolumeSerialNumber,
            ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow};
        else {
            out->readable = access_file(p, GENERIC_READ, flags);
            out->writable = !(a & FILE_ATTRIBUTE_READONLY) && access_file(p, GENERIC_WRITE, flags);
            out->executable = out->is_dir ? access_file(p, FILE_TRAVERSE, flags) :
                out->is_regular && ((ext_is(path, ".exe") || ext_is(path, ".com")) ?
                access_file(p, FILE_EXECUTE, flags) : out->readable && (ext_is(path, ".cmd") || ext_is(path, ".bat")));
            if (!out->executable && out->is_regular && out->readable) {
                HANDLE read = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, flags, NULL);
                if (valid_handle(read)) {
                    char start[2]; DWORD got;
                    out->executable = ReadFile(read, start, sizeof(start), &got, NULL) &&
                        got == sizeof(start) && start[0] == '#' && start[1] == '!';
                    CloseHandle(read);
                }
            }
        }
    }
    if (valid_handle(h)) CloseHandle(h);
    free(p); return ok;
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
    wchar_t *p = wide_path(cwd, path, out_err);
    if (!p) return false;
    BOOL ok = CreateDirectoryW(p, NULL);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    free(p);
    err(out_err, ok ? 0 : winerr(e));
    return ok != FALSE;
}
/* 优先使用 FileDispositionInfoEx 忽略只读属性并按 POSIX 语义解除链接，避免改写外部硬链接的只读元数据。 */
static int delete_locked_handle(HANDLE h, bool force, DWORD attrs)
{
    if (force) {
        BwFileDispositionInfoEx ex = {
            FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
            FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE
        };
        if (SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)BW_FILE_DISPOSITION_EX_CLASS, &ex, sizeof(ex)))
            return 0;
        DWORD last = GetLastError();
        if (last == ERROR_INVALID_PARAMETER || last == ERROR_INVALID_FUNCTION || last == ERROR_NOT_SUPPORTED) {
            ex.Flags = FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE;
            if (SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)BW_FILE_DISPOSITION_EX_CLASS, &ex, sizeof(ex)))
                return 0;
            last = GetLastError();
        }
        if (last != ERROR_INVALID_PARAMETER && last != ERROR_INVALID_FUNCTION &&
            last != ERROR_NOT_SUPPORTED && last != ERROR_CALL_NOT_IMPLEMENTED) {
            return winerr(last);
        }
        /* 旧文件系统（如 FAT32/SMB）不支持 FileDispositionInfoEx 时，退回清除只读属性再删除。 */
        if (attrs & FILE_ATTRIBUTE_READONLY) {
            FILE_BASIC_INFO basic = {0};
            if (!GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic)))
                return winerr(GetLastError());
            basic.FileAttributes &= ~(DWORD)FILE_ATTRIBUTE_READONLY;
            if (!basic.FileAttributes) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
            if (!SetFileInformationByHandle(h, FileBasicInfo, &basic, sizeof(basic)))
                return winerr(GetLastError());
        }
    }
    FILE_DISPOSITION_INFO disposition = {TRUE};
    return SetFileInformationByHandle(h, FileDispositionInfo, &disposition, sizeof(disposition)) ? 0 : winerr(GetLastError());
}
bool bw_pal_unlink(const char *cwd, const char *path, bool force_readonly, int *out_err)
{
    if (!path || !*path) { err(out_err, EINVAL); return false; }
    wchar_t *p = wide_path(cwd, path, out_err);
    if (!p) return false;
    DWORD attr = GetFileAttributesW(p);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        free(p); err(out_err, winerr(e)); return false;
    }
    /* Junction 或目录符号链接仅移除重解析点自身，绝不跟随递归进入目标目录。 */
    if ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
            free(p); err(out_err, EISDIR); return false;
        }
        if (force_readonly && (attr & FILE_ATTRIBUTE_READONLY) != 0) {
            HANDLE h = CreateFileW(p, DELETE | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
            if (valid_handle(h)) {
                int e = delete_locked_handle(h, true, attr);
                CloseHandle(h);
                free(p); err(out_err, e); return e == 0;
            }
        }
        BOOL ok = RemoveDirectoryW(p);
        DWORD e = ok ? ERROR_SUCCESS : GetLastError();
        free(p); err(out_err, ok ? 0 : winerr(e)); return ok != FALSE;
    }
    if (force_readonly && (attr & FILE_ATTRIBUTE_READONLY) != 0) {
        HANDLE h = CreateFileW(p, DELETE | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (!valid_handle(h) && GetLastError() == ERROR_ACCESS_DENIED) {
            h = CreateFileW(p, DELETE | FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        }
        if (valid_handle(h)) {
            int e = delete_locked_handle(h, true, attr);
            CloseHandle(h);
            free(p); err(out_err, e); return e == 0;
        }
    }
    BOOL ok = DeleteFileW(p);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    free(p); err(out_err, ok ? 0 : winerr(e)); return ok != FALSE;
}
bool bw_pal_unlink_same_file(const char *cwd, const char *path, BwFd *expected, bool force_readonly, int *out_err)
{
    if (!expected || !path || !*path) { err(out_err, EINVAL); return false; }
    wchar_t *p = wide_path(cwd, path, out_err);
    if (!p) return false;
    HANDLE h = CreateFileW(p, DELETE|FILE_READ_ATTRIBUTES|(force_readonly ? FILE_WRITE_ATTRIBUTES : 0),
        FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (!valid_handle(h) && force_readonly && GetLastError() == ERROR_ACCESS_DENIED) {
        h = CreateFileW(p, DELETE|FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS, NULL);
    }
    free(p);
    if (!valid_handle(h)) { err(out_err, winerr(GetLastError())); return false; }
    BwFd view = {h, 1, false};
    int e = 0;
    FILE_ATTRIBUTE_TAG_INFO info = {0};
    if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info))) e = winerr(GetLastError());
    else if ((info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
             !bw_fd_same_file(expected, &view)) e = EAGAIN;
    else e = delete_locked_handle(h, force_readonly, info.FileAttributes);
    CloseHandle(h);
    err(out_err, e); return e == 0;
}
bool bw_pal_rmdir(const char *cwd, const char *path, int *out_err)
{
    if (!path || !*path) { err(out_err, EINVAL); return false; }
    wchar_t *p = wide_path(cwd, path, out_err);
    if (!p) return false;
    BOOL ok = RemoveDirectoryW(p);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    free(p); err(out_err, ok ? 0 : winerr(e)); return ok != FALSE;
}
/* 持有不共享删除及写入的目录句柄，直至所有子项处理完毕。 */
static bool remove_locked(const char *, const char *, const char *, bool, unsigned, BwRemovedCallback, void *, int *);

/* 直接在已锁定的目录句柄上枚举子项，避免 ReOpenFile 触发共享冲突。 */
static int remove_locked_children(HANDLE locked, const char *cwd, const char *display, bool force,
                                  unsigned depth, BwRemovedCallback cb, void *ud)
{
    DWORD need = GetFinalPathNameByHandleW(locked, NULL, 0, FILE_NAME_NORMALIZED);
    wchar_t *wide_parent = need ? malloc((size_t)need*sizeof(*wide_parent)) : NULL;
    BwStrBuf parent = {0};
    int e = 0;
    if (!need) e = winerr(GetLastError());
    else if (!wide_parent) e = ENOMEM;
    else {
        DWORD got = GetFinalPathNameByHandleW(locked, wide_parent, need, FILE_NAME_NORMALIZED);
        if (!got || got >= need) e = EIO;
        else if (!utf8(wide_parent, got, &parent)) e = ENOMEM;
    }
    free(wide_parent);
    const DWORD capacity = 65536;
    unsigned char *buffer = e ? NULL : malloc(capacity);
    if (!e && !buffer) e = ENOMEM;
    while (!e) {
        if (!GetFileInformationByHandleEx(locked, FileIdBothDirectoryInfo, buffer, capacity)) {
            DWORD last = GetLastError();
            if (last != ERROR_NO_MORE_FILES) e = winerr(last);
            break;
        }
        size_t offset = 0;
        for (;;) {
            FILE_ID_BOTH_DIR_INFO *item = (FILE_ID_BOTH_DIR_INFO *)(buffer+offset);
            size_t count = item->FileNameLength/sizeof(wchar_t);
            size_t hdr = (size_t)FIELD_OFFSET(FILE_ID_BOTH_DIR_INFO, FileName);
            if ((size_t)item->FileNameLength > (size_t)capacity - offset - hdr ||
                item->FileNameLength % sizeof(wchar_t)) { e = EIO; break; }
            if (!(count == 1 && item->FileName[0] == L'.') &&
                !(count == 2 && item->FileName[0] == L'.' && item->FileName[1] == L'.')) {
                BwStrBuf name = {0}, path = {0}, shown = {0};
                if (!utf8(item->FileName, count, &name) ||
                    !bw_sb_appendf(&path, "%s\\%s", parent.data, name.data) ||
                    !bw_sb_appendf(&shown, "%s\\%s", display, name.data)) e = ENOMEM;
                else if (!remove_locked(cwd, path.data, shown.data, force, depth+1, cb, ud, &e) && !e) e = EIO;
                bw_sb_destroy(&name); bw_sb_destroy(&path); bw_sb_destroy(&shown);
            }
            if (e || !item->NextEntryOffset) break;
            if ((size_t)item->NextEntryOffset < hdr ||
                (size_t)item->NextEntryOffset > (size_t)capacity - offset - hdr) { e = EIO; break; }
            offset += item->NextEntryOffset;
        }
    }
    free(buffer);
    bw_sb_destroy(&parent);
    return e;
}
static bool remove_locked(const char *cwd, const char *path, const char *display, bool force, unsigned depth,
                          BwRemovedCallback cb, void *ud, int *out_err)
{
    if (depth >= 64 || !path || !*path) { err(out_err, EINVAL); return false; }
    wchar_t *p = wide_path(cwd, path, out_err);
    if (!p) return false;
    DWORD base_access = DELETE|FILE_READ_ATTRIBUTES|(force ? FILE_WRITE_ATTRIBUTES : 0);
    HANDLE h = CreateFileW(p, FILE_LIST_DIRECTORY|base_access,
        FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (!valid_handle(h) && force && GetLastError() == ERROR_ACCESS_DENIED) {
        h = CreateFileW(p, FILE_LIST_DIRECTORY|DELETE|FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    }
    if (!valid_handle(h) && GetLastError() == ERROR_ACCESS_DENIED) {
        h = CreateFileW(p, base_access,
            FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    }
    if (!valid_handle(h) && force && GetLastError() == ERROR_ACCESS_DENIED) {
        h = CreateFileW(p, DELETE|FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    }
    free(p);
    if (!valid_handle(h)) {
        int e = winerr(GetLastError());
        err(out_err, force && e == ENOENT ? 0 : e); return force && e == ENOENT;
    }
    FILE_ATTRIBUTE_TAG_INFO info = {0};
    int e = 0;
    if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info))) e = winerr(GetLastError());
    else {
        if ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            e = remove_locked_children(h, cwd, display, force, depth, cb, ud);
        if (!e) e = delete_locked_handle(h, force, info.FileAttributes);
    }
    CloseHandle(h);
    if (!e && cb) cb(display, ud);
    err(out_err, e); return e == 0;
}
bool bw_pal_remove_tree(const char *cwd, const char *path, bool force, BwRemovedCallback cb, void *ud, int *out_err)
{
    return remove_locked(cwd, path, path, force, 0, cb, ud, out_err);
}
bool bw_pal_replace_file(const char *cwd, const char *target, const char *replacement, const char *backup, int *out_err)
{
    wchar_t *t = wide_path(cwd, target, out_err);
    if (!t) return false;
    wchar_t *r = wide_path(cwd, replacement, out_err);
    wchar_t *b = backup ? wide_path(cwd, backup, out_err) : NULL;
    bool ok = r && (!backup || b);
    if (ok) {
        ok = ReplaceFileW(t, r, b, REPLACEFILE_IGNORE_MERGE_ERRORS, NULL, NULL) != FALSE;
        err(out_err, ok ? 0 : winerr(GetLastError()));
    }
    free(t); free(r); free(b); return ok;
}
bool bw_pal_rename(const char *cwd, const char *src, const char *dst, bool replace, int *out_err)
{
    if (!src || !*src || !dst || !*dst) { err(out_err, EINVAL); return false; }
    wchar_t *ws = wide_path(cwd, src, out_err);
    if (!ws) return false;
    wchar_t *wd = wide_path(cwd, dst, out_err);
    if (!wd) { free(ws); return false; }
    DWORD flags = replace ? MOVEFILE_REPLACE_EXISTING : 0;
    BOOL ok = MoveFileExW(ws, wd, flags);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    free(ws); free(wd);
    err(out_err, ok ? 0 : winerr(e)); return ok != FALSE;
}
bool bw_pal_touch_time(const char *cwd, const char *path, int *out_err)
{
    if (!path || !*path) { err(out_err, EINVAL); return false; }
    wchar_t *p = wide_path(cwd, path, out_err);
    if (!p) return false;
    HANDLE h = CreateFileW(p, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(p);
    if (!valid_handle(h)) { err(out_err, winerr(GetLastError())); return false; }
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    BOOL ok = SetFileTime(h, NULL, &ft, &ft);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(h);
    err(out_err, ok ? 0 : winerr(e)); return ok != FALSE;
}
bool bw_pal_temp_dir(BwStrBuf *out)
{
    bw_sb_clear(out);
    SetLastError(ERROR_SUCCESS);
    DWORD size = GetEnvironmentVariableW(L"TMPDIR", NULL, 0);
    if (!size && GetLastError() != ERROR_SUCCESS && GetLastError() != ERROR_ENVVAR_NOT_FOUND)
        return false;
    while (size) {
        wchar_t *value = calloc(size, sizeof(*value));
        if (!value) return false;
        SetLastError(ERROR_SUCCESS);
        DWORD len = GetEnvironmentVariableW(L"TMPDIR", value, size);
        DWORD error = GetLastError();
        if (len && len < size) {
            BwStrBuf raw, cwd;
            bw_sb_init(&raw);
            bw_sb_init(&cwd);
            bool ok = utf8(value, len, &raw);
            free(value);
            if (ok) {
                bool is_abs = (raw.len >= 3 && raw.data[1] == ':' &&
                               (raw.data[2] == '\\' || raw.data[2] == '/')) ||
                              (raw.len >= 2 && (raw.data[0] == '\\' || raw.data[0] == '/') &&
                               (raw.data[1] == '\\' || raw.data[1] == '/'));
                if (is_abs) {
                    ok = bw_sb_append(out, raw.data, raw.len);
                } else {
                    ok = bw_pal_getcwd(&cwd) &&
                         bw_win_resolve_path(cwd.data, raw.data, false, out) == BW_CODEC_OK;
                }
            }
            bw_sb_destroy(&raw);
            bw_sb_destroy(&cwd);
            return ok;
        }
        free(value);
        if (!len) {
            if (error != ERROR_SUCCESS && error != ERROR_ENVVAR_NOT_FOUND) return false;
            break;
        }
        /* 环境值可能在查询长度后增长，按新长度重新读取。 */
        size = len;
    }
    wchar_t buf[MAX_PATH + 2];
    DWORD n = GetTempPathW(MAX_PATH + 2, buf);
    if (!n || n >= MAX_PATH + 2) return false;
    while (n > 3 && (buf[n - 1] == L'\\' || buf[n - 1] == L'/')) --n;
    return utf8(buf, n, out);
}
static bool mktemp_impl(const char *cwd, const char *tmpl, bool is_dir, BwStrBuf *out_path, BwFd **opened, int *out_err)
{
    if (!tmpl || !out_path) { err(out_err, EINVAL); return false; }
    size_t tlen = strlen(tmpl), xcount = 0;
    while (xcount < tlen && tmpl[tlen - 1 - xcount] == 'X') ++xcount;
    if (xcount < 3) { err(out_err, EINVAL); return false; }
    static const char alpha[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    static volatile LONG seq;
    BwStrBuf cand; bw_sb_init(&cand);
    uint64_t seed = ((uint64_t)GetTickCount64() << 16) ^ (uint64_t)GetCurrentProcessId() ^
                    ((uint64_t)(uintptr_t)&cand >> 3);
    for (unsigned attempt = 0; attempt < 256; ++attempt) {
        bw_sb_clear(&cand);
        if (!bw_sb_append(&cand, tmpl, tlen - xcount)) { bw_sb_destroy(&cand); err(out_err, ENOMEM); return false; }
        uint64_t r = seed ^ ((uint64_t)(uint32_t)InterlockedIncrement(&seq) * 0x9e3779b97f4a7c15ULL);
        for (size_t i = 0; i < xcount; ++i) {
            r ^= r >> 12; r ^= r << 25; r ^= r >> 27;
            if (!bw_sb_push_char(&cand, alpha[(r * 0x2545f4914f6cdd1dULL) % (sizeof(alpha) - 1)])) {
                bw_sb_destroy(&cand); err(out_err, ENOMEM); return false;
            }
        }
        wchar_t *w = wide_path(cwd, cand.data, out_err);
        if (!w) { bw_sb_destroy(&cand); return false; }
        bool ok = false; DWORD e = ERROR_SUCCESS; HANDLE h = INVALID_HANDLE_VALUE;
        if (is_dir) {
            ok = CreateDirectoryW(w, NULL) != FALSE;
            if (!ok) e = GetLastError();
        } else {
            h = CreateFileW(w, GENERIC_READ|GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
            if (valid_handle(h)) ok = true;
            else e = GetLastError();
        }
        if (ok) {
            bw_sb_clear(out_path);
            bool copied = bw_sb_append(out_path, cand.data, cand.len);
            if (valid_handle(h)) {
                if (opened && copied) { *opened = wrap(h); copied = *opened != NULL; }
                else CloseHandle(h);
            }
            if (!copied) { if (is_dir) RemoveDirectoryW(w); else DeleteFileW(w); bw_sb_clear(out_path); }
            free(w);
            bw_sb_destroy(&cand);
            err(out_err, copied ? 0 : ENOMEM);
            return copied;
        }
        free(w);
        if (e != ERROR_FILE_EXISTS && e != ERROR_ALREADY_EXISTS) {
            bw_sb_destroy(&cand); err(out_err, winerr(e)); return false;
        }
    }
    bw_sb_destroy(&cand); err(out_err, EEXIST); return false;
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
bool bw_pal_realpath(const char *cwd, const char *path, bool must_exist, BwStrBuf *out_path, int *out_err)
{
    if (!path || !*path || !out_path) { err(out_err, EINVAL); return false; }
    bw_sb_clear(out_path);
    wchar_t *w = wide_path(cwd, path, out_err);
    if (!w) return false;
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (valid_handle(h)) {
        DWORD need = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
        bool ok = false;
        if (need > 0) {
            wchar_t *buf = malloc(((size_t)need + 1) * sizeof(*buf));
            if (buf) {
                DWORD got = GetFinalPathNameByHandleW(h, buf, need + 1, FILE_NAME_NORMALIZED);
                if (got > 0 && got <= need) {
                    const wchar_t *p = buf; size_t len = got;
                    if (len >= 8 && !wcsncmp(p, L"\\\\?\\UNC\\", 8)) {
                        bw_sb_clear(out_path);
                        ok = bw_sb_append_cstr(out_path, "\\\\") &&
                            bw_utf16_to_utf8((const uint16_t *)(p + 8), len - 8, out_path);
                    } else if (len >= 6 && !wcsncmp(p, L"\\\\?\\", 4) && p[5] == L':') {
                        ok = utf8(p + 4, len - 4, out_path);
                    } else {
                        ok = utf8(p, len, out_path);
                    }
                }
                free(buf);
            }
        }
        DWORD e = ok ? ERROR_SUCCESS : GetLastError();
        CloseHandle(h); free(w);
        err(out_err, ok ? 0 : winerr(e)); return ok;
    }
    DWORD e = GetLastError();
    free(w);
    if (must_exist) { err(out_err, winerr(e)); return false; }
    BwCodecStatus rc = bw_win_resolve_path(cwd, path, false, out_path);
    err(out_err, rc == BW_CODEC_OK ? 0 : (rc == BW_CODEC_ERR_OOM ? ENOMEM : EINVAL));
    return rc == BW_CODEC_OK;
}
bool bw_pal_sleep_ms(uint64_t ms, BwCancelToken *cancel)
{
    uint64_t start = GetTickCount64();
    for (;;) {
        if (bw_cancel_is_set(cancel)) return false;
        uint64_t elapsed = GetTickCount64() - start;
        if (elapsed >= ms) return true;
        uint64_t rem = ms - elapsed;
        DWORD slice = rem > 5000 ? 5000 : (DWORD)rem;
        if (cancel && cancel->event) {
            DWORD r = WaitForSingleObject(cancel->event, slice);
            if (r == WAIT_OBJECT_0) return false;
        } else {
            Sleep(slice);
        }
    }
}
bool bw_pal_self_exe(BwStrBuf *out)
{
    bw_sb_clear(out);
    DWORD cap = 512;
    for (;;) {
        wchar_t *buf = malloc((size_t)cap * sizeof(*buf));
        if (!buf) return false;
        DWORD n = GetModuleFileNameW(NULL, buf, cap);
        if (!n) { free(buf); return false; }
        if (n < cap - 1) {
            bool ok = utf8(buf, n, out);
            free(buf); return ok;
        }
        free(buf);
        if (cap >= 32768) return false;
        cap *= 2;
    }
}
bool bw_pal_hardlink_or_copy(const char *src_path, const char *dst_path, bool *out_copied, int *out_err)
{
    if (out_copied) *out_copied = false;
    if (!src_path || !dst_path) { err(out_err, EINVAL); return false; }
    BwStrBuf cwd; bw_sb_init(&cwd);
    const char *base = bw_pal_getcwd(&cwd) ? cwd.data : NULL;
    wchar_t *src = wide_path(base, src_path, out_err);
    if (!src) { bw_sb_destroy(&cwd); return false; }
    wchar_t *dst = wide_path(base, dst_path, out_err);
    bw_sb_destroy(&cwd);
    if (!dst) { free(src); return false; }
    BOOL ok = CreateHardLinkW(dst, src, NULL);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && e != ERROR_ALREADY_EXISTS && e != ERROR_FILE_EXISTS) {
        ok = CopyFileW(src, dst, TRUE);
        e = ok ? ERROR_SUCCESS : GetLastError();
        if (ok && out_copied) *out_copied = true;
    }
    free(src); free(dst);
    err(out_err, ok ? 0 : winerr(e));
    return ok != FALSE;
}
#ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
#define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
#endif
bool bw_pal_link(const char *cwd, const char *target, const char *link_path, bool symbolic, bool force, int *out_err)
{
    if (!target || !*target || !link_path || !*link_path) { err(out_err, EINVAL); return false; }
    wchar_t *dst = wide_path(cwd, link_path, out_err);
    if (!dst) return false;
    wchar_t *src = NULL;
    if (!symbolic) {
        src = wide_path(cwd, target, out_err);
        if (!src) { free(dst); return false; }
        DWORD src_attr = GetFileAttributesW(src);
        if (src_attr == INVALID_FILE_ATTRIBUTES) {
            DWORD e = GetLastError();
            free(src); free(dst); err(out_err, winerr(e)); return false;
        }
        if (src_attr & FILE_ATTRIBUTE_DIRECTORY) {
            free(src); free(dst); err(out_err, EPERM); return false;
        }
        HANDLE hs = CreateFileW(src, FILE_READ_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        HANDLE hd = CreateFileW(dst, FILE_READ_ATTRIBUTES, FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (valid_handle(hs) && valid_handle(hd)) {
            BY_HANDLE_FILE_INFORMATION is = {0}, id = {0};
            bool same = GetFileInformationByHandle(hs, &is) && GetFileInformationByHandle(hd, &id) &&
                is.dwVolumeSerialNumber == id.dwVolumeSerialNumber &&
                is.nFileIndexHigh == id.nFileIndexHigh && is.nFileIndexLow == id.nFileIndexLow;
            CloseHandle(hs); CloseHandle(hd);
            if (same) {
                free(src); free(dst);
                err(out_err, force ? 0 : EEXIST);
                return force;
            }
        } else {
            if (valid_handle(hs)) CloseHandle(hs);
            if (valid_handle(hd)) CloseHandle(hd);
        }
    }
    static volatile LONG link_seq = 0;
    wchar_t *tmp = NULL;
    wchar_t *create_at = dst;
    bool replacing = false;
    if (force && GetFileAttributesW(dst) != INVALID_FILE_ATTRIBUTES) {
        /* 先在同目录成功创建临时链接，再原子替换已有目标；创建失败时绝不丢失原文件。 */
        const wchar_t *slash = wcsrchr(dst, L'\\');
        const wchar_t *fslash = wcsrchr(dst, L'/');
        if (fslash && (!slash || fslash > slash)) slash = fslash;
        size_t dir_len = slash ? (size_t)(slash - dst + 1) : 0;
        tmp = malloc((dir_len + 64) * sizeof(wchar_t));
        if (!tmp) { free(src); free(dst); err(out_err, ENOMEM); return false; }
        if (dir_len) memcpy(tmp, dst, dir_len * sizeof(wchar_t));
        swprintf(tmp + dir_len, 64, L".rawbash-ln-%lu-%ld",
            (unsigned long)GetCurrentProcessId(), (long)InterlockedIncrement(&link_seq));
        create_at = tmp;
        replacing = true;
    }
    if (!symbolic) {
        BOOL ok = CreateHardLinkW(create_at, src, NULL);
        DWORD e = ok ? ERROR_SUCCESS : GetLastError();
        if (ok && replacing) {
            ok = MoveFileExW(create_at, dst, MOVEFILE_REPLACE_EXISTING);
            if (!ok) { e = GetLastError(); (void)DeleteFileW(create_at); }
        }
        free(tmp); free(src); free(dst);
        err(out_err, ok ? 0 : winerr(e));
        return ok != FALSE;
    }
    BwStrBuf resolved = {0}, parent = {0};
    bool is_dir = false;
    if (bw_pal_resolve_path(cwd, link_path, &resolved)) {
        const char *slash = strrchr(resolved.data, '\\');
        const char *fslash = strrchr(resolved.data, '/');
        if (fslash && (!slash || fslash > slash)) slash = fslash;
        if (slash && slash > resolved.data && bw_sb_append(&parent, resolved.data, (size_t)(slash - resolved.data))) {
            BwStat st = {0};
            if (bw_pal_stat(parent.data, target, true, &st) && st.exists && st.is_dir) is_dir = true;
        }
    }
    bw_sb_destroy(&resolved); bw_sb_destroy(&parent);
    uint16_t *wtarget = NULL; size_t wlen = 0;
    if (!bw_utf8_to_utf16(target, strlen(target), &wtarget, &wlen)) {
        free(tmp); free(dst); err(out_err, ENOMEM); return false;
    }
    for (size_t i = 0; i < wlen; ++i) if (wtarget[i] == L'/') wtarget[i] = L'\\';
    DWORD flags = (is_dir ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0u) | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    BOOLEAN ok = CreateSymbolicLinkW(create_at, (const wchar_t *)wtarget, flags);
    DWORD e = ok ? ERROR_SUCCESS : GetLastError();
    if (!ok && e == ERROR_INVALID_PARAMETER) {
        ok = CreateSymbolicLinkW(create_at, (const wchar_t *)wtarget, is_dir ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0u);
        e = ok ? ERROR_SUCCESS : GetLastError();
    }
    if (ok && replacing) {
        if (!MoveFileExW(create_at, dst, MOVEFILE_REPLACE_EXISTING)) {
            e = GetLastError();
            if (is_dir) (void)RemoveDirectoryW(create_at);
            else (void)DeleteFileW(create_at);
            ok = FALSE;
        }
    }
    free(wtarget); free(tmp); free(dst);
    err(out_err, ok ? 0 : winerr(e));
    return ok != FALSE;
}
bool bw_pal_readdir(const char *cwd, const char *dir, BwDirCallback cb, void *ud)
{
    BwStrBuf p, name; bw_sb_init(&p); bw_sb_init(&name);
    bool ok = false;
    if (!bw_pal_resolve_path(cwd, dir, &p) ||
        (p.data[p.len-1] != '\\' && !bw_sb_push_char(&p, '\\')) || !bw_sb_push_char(&p, '*')) goto done;
    wchar_t *w = wide(p.data); if (!w) goto done;
    WIN32_FIND_DATAW info; HANDLE h = FindFirstFileW(w, &info); free(w);
    if (!valid_handle(h)) goto done;
    do {
        if (!wcscmp(info.cFileName, L".") || !wcscmp(info.cFileName, L"..")) continue;
        if (!utf8(info.cFileName, wcslen(info.cFileName), &name)) goto close;
        if (!cb(name.data, (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, ud)) { ok = true; goto close; }
    } while (FindNextFileW(h, &info));
    ok = GetLastError() == ERROR_NO_MORE_FILES;
close:
    FindClose(h);
done:
    bw_sb_destroy(&p); bw_sb_destroy(&name); return ok;
}
static BwExeKind candidate(const char *cwd, const char *name, BwStrBuf *out, BwStrBuf *interp, BwStrBuf *arg, int *e)
{
    *e = ENOENT;
    bw_sb_clear(interp); bw_sb_clear(arg);
    wchar_t *w = wide_path(cwd, name, e);
    if (!w) return BW_EXE_NONE;
    DWORD attrs = GetFileAttributesW(w);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD failure = GetLastError();
        *e = winerr(failure);
        if (*e == ENOENT && failure != ERROR_FILE_NOT_FOUND && failure != ERROR_PATH_NOT_FOUND)
            *e = EACCES;
        free(w);
        return BW_EXE_NONE;
    }
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        free(w);
        *e = EACCES;
        return BW_EXE_NONE;
    }
    BwExeKind kind = BW_EXE_SHEBANG;
    if (ext_is(name, ".exe") || ext_is(name, ".com")) kind = BW_EXE_NATIVE;
    else if (ext_is(name, ".bat") || ext_is(name, ".cmd")) kind = BW_EXE_BATCH;
    HANDLE f = CreateFileW(w, kind == BW_EXE_NATIVE ? FILE_EXECUTE : GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (!valid_handle(f)) {
        *e = winerr(GetLastError());
        if (*e == ENOENT) *e = EACCES;
        free(w);
        return BW_EXE_NONE;
    }
    free(w);
    *e = EACCES;
    if (GetFileType(f) != FILE_TYPE_DISK) kind = BW_EXE_NONE;
    else if (kind == BW_EXE_SHEBANG) {
        char b[4097];
        DWORD got = 0;
        if (!ReadFile(f, b, sizeof(b), &got, NULL)) {
            *e = winerr(GetLastError());
            if (*e == ENOENT) *e = EACCES;
        }
        else if (got >= 2 && !memcmp(b, "#!", 2)) {
            if (got == sizeof(b) && !memchr(b, '\n', 4096)) *e = E2BIG;
            else if (!bw_sb_reserve(interp, got) || !bw_sb_reserve(arg, got)) *e = ENOMEM;
            else if (bw_parse_shebang(b, got, interp, arg)) *e = 0;
        }
        if (*e) kind = BW_EXE_NONE;
    }
    CloseHandle(f);
    if (kind && !bw_pal_resolve_path(cwd, name, out)) { *e = ENOMEM; return BW_EXE_NONE; }
    if (kind) *e = 0;
    return kind;
}
static bool ascii_alnum(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}
static char ascii_lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c;
}
static bool ext_equal(const char *a, size_t n, const char *b, size_t m)
{
    if (n != m) return false;
    for (size_t i = 0; i < n; ++i)
        if (ascii_lower(a[i]) != ascii_lower(b[i])) return false;
    return true;
}
static const char *next_ext(const char **cursor, size_t *len)
{
    while (**cursor) {
        const char *start = *cursor;
        const char *end = strchr(start, ';');
        if (!end) end = start + strlen(start);
        *cursor = *end ? end + 1 : end;
        while (start < end && (*start == ' ' || *start == '\t')) ++start;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (end - start < 2 || *start != '.') continue;
        const char *p = start + 1;
        while (p < end && (ascii_alnum(*p) || *p == '_' || *p == '-')) ++p;
        if (p == end) { *len = (size_t)(end - start); return start; }
    }
    return NULL;
}
static const char default_ext[] = ".COM;.EXE;.BAT;.CMD";
bool bw_pal_pathext_contains(const char *ext, const char *suffix)
{
    if (!ext) ext = default_ext;
    size_t len, n = strlen(suffix);
    const char *item;
    while ((item = next_ext(&ext, &len)) != NULL)
        if (ext_equal(item, len, suffix, n)) return true;
    return false;
}
static BwExeKind probe(const char *cwd, const char *name, BwStrBuf *out, BwStrBuf *interp, BwStrBuf *arg, int *e)
{
    int failure;
    BwExeKind kind = candidate(cwd, name, out, interp, arg, &failure);
    if (kind || failure != ENOENT) *e = failure;
    return kind;
}
static BwExeKind with_ext(const char *cwd, BwStrBuf *p, const char *ext, BwStrBuf *out, BwStrBuf *interp, BwStrBuf *arg, int *e)
{
    size_t base = p->len, n;
    const char *first = ext ? ext : default_ext;
    const char *cursor = first, *item;
    while ((item = next_ext(&cursor, &n)) != NULL) {
        const char *prior = first, *previous;
        size_t m;
        bool duplicate_ext = false;
        while ((previous = next_ext(&prior, &m)) != NULL && previous != item) {
            if (ext_equal(previous, m, item, n)) { duplicate_ext = true; break; }
        }
        if (duplicate_ext) continue;
        if (!bw_sb_append(p, item, n)) { *e = ENOMEM; break; }
        BwExeKind k = probe(cwd, p->data, out, interp, arg, e);
        p->len = base; p->data[base] = 0;
        if (k || *e == ENOMEM) return k;
    }
    return BW_EXE_NONE;
}
BwExeKind bw_pal_find_exe(const char *cwd, const char *name, const char *path, const char *ext, BwStrBuf *out, BwStrBuf *interp, BwStrBuf *arg, int *out_err)
{
    int e = ENOENT; BwExeKind k = BW_EXE_NONE;
    bw_sb_clear(out); bw_sb_clear(interp); bw_sb_clear(arg);
    if (!name || !*name) { err(out_err, e); return k; }
    const char *component = name;
    for (const char *p = name; *p; ++p)
        if (*p == '/' || *p == '\\' || (p == name + 1 && *p == ':')) component = p + 1;
    bool exact_only = !*component || strchr(component, '.') != NULL;
    BwStrBuf p; bw_sb_init(&p);
    if (strpbrk(name, "/\\:")) {
        k = candidate(cwd, name, out, interp, arg, &e);
        if (!k && e == ENOENT && !exact_only) {
            if (bw_sb_append_cstr(&p, name)) k = with_ext(cwd, &p, ext, out, interp, arg, &e);
            else e = ENOMEM;
        }
    } else if (path) {
        BwStrBuf dir = {0}, resolved_dir = {0};
        for (;;) {
            const char *end = strchr(path, ';'); size_t n = end ? (size_t)(end-path) : strlen(path);
            bw_sb_clear(&dir);
            bw_sb_clear(&resolved_dir);
            bool dir_ok = false;
            if (!n) {
                dir_ok = bw_sb_append_cstr(&dir, ".");
            } else {
                dir_ok = bw_sb_append(&dir, path, n);
            }
            if (!dir_ok) { e = ENOMEM; break; }
            /* 跳过本身无效或无法解析的 PATH 搜索目录（例如异盘相对目录），避免掩盖 ENOENT。 */
            BwCodecStatus drc = bw_win_resolve_path(cwd, dir.data, false, &resolved_dir);
            if (drc == BW_CODEC_ERR_OOM) { e = ENOMEM; break; }
            if (drc == BW_CODEC_OK) {
                bw_sb_clear(&p);
                if (!bw_sb_append(&p, resolved_dir.data, resolved_dir.len) ||
                    (p.len && p.data[p.len - 1] != '\\' && !bw_sb_push_char(&p, '\\')) ||
                    !bw_sb_append_cstr(&p, name)) {
                    e = ENOMEM;
                    break;
                }
                if (!exact_only) k = with_ext(cwd, &p, ext, out, interp, arg, &e);
                if (!k && e != ENOMEM) k = probe(cwd, p.data, out, interp, arg, &e);
            }
            if (k || e == ENOMEM || !end) break;
            path = end+1;
        }
        bw_sb_destroy(&dir);
        bw_sb_destroy(&resolved_dir);
    }
    bw_sb_destroy(&p); err(out_err, k ? 0 : e); return k;
}
void bw_pal_iter_host_env(BwEnvIterFn cb, void *ud)
{
    wchar_t *block = GetEnvironmentStringsW(); if (!block) return;
    BwStrBuf name, value; bw_sb_init(&name); bw_sb_init(&value);
    for (wchar_t *p = block; *p; p += wcslen(p)+1) {
        wchar_t *eq = wcschr(p+(*p == L'='), L'=');
        if (!eq || eq == p || (*p == L'=' && eq == p+1)) continue;
        if (!utf8(p, (size_t)(eq-p), &name) || !utf8(eq+1, wcslen(eq+1), &value)) break;
        const char *key = name.data;
        if (CompareStringOrdinal(p, (int)(eq-p), L"PATH", 4, TRUE) == CSTR_EQUAL) key = "PATH";
        else if (CompareStringOrdinal(p, (int)(eq-p), L"PATHEXT", 7, TRUE) == CSTR_EQUAL) key = "PATHEXT";
        cb(key, name.len, value.data ? value.data : "", value.len, ud);
    }
    bw_sb_destroy(&name); bw_sb_destroy(&value); FreeEnvironmentStringsW(block);
}

static BOOL WINAPI ctrl_handler(DWORD type)
{
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    InterlockedIncrement(&console_callbacks);
    BwCancelToken *t = InterlockedCompareExchangePointer(&console_token, NULL, NULL);
    if (t) bw_cancel_trigger(t);
    InterlockedDecrement(&console_callbacks);
    return t != NULL;
}
BwConsole *bw_console_init(BwCancelToken *t)
{
    BwConsole *c = calloc(1, sizeof(*c)); if (!c) return NULL;
    c->in = GetStdHandle(STD_INPUT_HANDLE); c->token = t;
    c->mode_valid = valid_handle(c->in) && GetConsoleMode(c->in, &c->saved_mode);
    c->outputs[0] = GetStdHandle(STD_OUTPUT_HANDLE);
    c->outputs[1] = GetStdHandle(STD_ERROR_HANDLE);
    for (size_t i = 0; i < 2; i++)
        c->output_valid[i] = valid_handle(c->outputs[i]) && GetConsoleMode(c->outputs[i], &c->output_modes[i]);
    if (t) {
        if (InterlockedCompareExchangePointer(&console_token, t, NULL)) { free(c); return NULL; }
        if (!SetConsoleCtrlHandler(ctrl_handler, TRUE)) { InterlockedExchangePointer(&console_token, NULL); free(c); return NULL; }
    }
    return c;
}
static bool is_pure_modifier_vk(WORD vk)
{
    switch (vk) {
    case VK_SHIFT: case VK_CONTROL: case VK_MENU:
    case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL: case VK_RCONTROL:
    case VK_LMENU: case VK_RMENU: case VK_CAPITAL: case VK_NUMLOCK: case VK_SCROLL:
        return true;
    default:
        return false;
    }
}
void bw_console_enter_edit(BwConsole *c)
{
    if (!c || !c->mode_valid || c->editing) return;
    DWORD cur;
    if (GetConsoleMode(c->in, &cur)) c->saved_mode = cur;
    /* Ctrl+C/G 作为编辑按键读取；前台任务仍使用原始控制信号模式。 */
    DWORD mode = c->saved_mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT |
                                  ENABLE_PROCESSED_INPUT | ENABLE_VIRTUAL_TERMINAL_INPUT |
                                  ENABLE_QUICK_EDIT_MODE);
    mode |= ENABLE_EXTENDED_FLAGS;
    c->editing = SetConsoleMode(c->in, mode) != FALSE;
    if (c->editing) {
        /* stdout 与 stderr 可能指向同一控制台屏幕缓冲，必须先全部快照再修改。 */
        for (size_t i = 0; i < 2; i++) {
            if (c->output_valid[i] && GetConsoleMode(c->outputs[i], &cur))
                c->output_modes[i] = cur;
        }
        for (size_t i = 0; i < 2; i++) {
            if (!c->output_valid[i]) continue;
            DWORD vt = c->output_modes[i] | ENABLE_PROCESSED_OUTPUT |
                       ENABLE_VIRTUAL_TERMINAL_PROCESSING | DISABLE_NEWLINE_AUTO_RETURN;
            if (SetConsoleMode(c->outputs[i], vt) ||
                SetConsoleMode(c->outputs[i], c->output_modes[i] | ENABLE_PROCESSED_OUTPUT |
                               ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
                c->output_dirty[i] = true;
            }
        }
    }
}
void bw_console_enter_foreground(BwConsole *c)
{
    if (!c) return;
    for (int i = 1; i >= 0; i--) {
        if (c->output_dirty[i] && SetConsoleMode(c->outputs[i], c->output_modes[i]))
            c->output_dirty[i] = false;
    }
    if (c->editing && SetConsoleMode(c->in, c->saved_mode)) c->editing = false;
}
int bw_console_width(const BwConsole *c)
{
    CONSOLE_SCREEN_BUFFER_INFO info = {0};
    if (c) for (int i = 1; i >= 0; i--) {
        if (c->output_valid[i] && GetConsoleScreenBufferInfo(c->outputs[i], &info))
            return info.srWindow.Right - info.srWindow.Left + 1;
    }
    return 80;
}

bool bw_console_read_key(BwConsole *c, BwKeyEvent *out)
{
    if (!out) return false;
    *out = (BwKeyEvent){BW_KEY_ERROR, 0};
    if (!c || !c->mode_valid) return false;
    BwCancelToken *t1 = c->token;
    BwCancelToken *t2 = thread_cancel();
    if (t2 == t1) t2 = NULL;
    for (;;) {
        if (bw_cancel_is_set(t1) || bw_cancel_is_set(t2)) { out->kind = BW_KEY_INTERRUPTED; return true; }
        if (!c->repeats) {
            HANDLE handles[3];
            DWORD n = 0;
            handles[n++] = c->in;
            if (t1) handles[n++] = t1->event;
            if (t2) handles[n++] = t2->event;
            DWORD wait = WaitForMultipleObjects(n, handles, FALSE, INFINITE);
            if ((wait > WAIT_OBJECT_0 && wait < WAIT_OBJECT_0 + n) ||
                bw_cancel_is_set(t1) || bw_cancel_is_set(t2)) {
                out->kind = BW_KEY_INTERRUPTED; return true;
            }
            if (wait != WAIT_OBJECT_0) return false;
            INPUT_RECORD record;
            DWORD got;
            if (!ReadConsoleInputW(c->in, &record, 1, &got)) {
                if (GetLastError() == ERROR_OPERATION_ABORTED) {
                    out->kind = BW_KEY_INTERRUPTED; return true;
                }
                if (GetLastError() == ERROR_BROKEN_PIPE || GetLastError() == ERROR_HANDLE_EOF) {
                    out->kind = BW_KEY_EOF; return true;
                }
                return false;
            }
            if (!got) { out->kind = BW_KEY_EOF; return true; }
            if (record.EventType != KEY_EVENT) continue;
            KEY_EVENT_RECORD *ke = &record.Event.KeyEvent;
            /* 保留 Alt+小键盘释放时的 Unicode 字符，忽略普通释放和纯修饰键。 */
            if (!ke->bKeyDown) {
                if (!(ke->wVirtualKeyCode == VK_MENU && ke->uChar.UnicodeChar != 0)) continue;
            } else if (!ke->uChar.UnicodeChar && is_pure_modifier_vk(ke->wVirtualKeyCode)) {
                continue;
            }
            c->pending = *ke;
            c->repeats = c->pending.wRepeatCount ? c->pending.wRepeatCount : 1;
        }
        KEY_EVENT_RECORD k = c->pending;
        uint32_t cp = k.uChar.UnicodeChar;
        bool ctrl = (k.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
        bool alt = (k.dwControlKeyState & (LEFT_ALT_PRESSED | RIGHT_ALT_PRESSED)) != 0;
        if (c->surrogate) {
            if (cp >= 0xdc00 && cp <= 0xdfff) {
                cp = 0x10000u + ((c->surrogate - 0xd800u) << 10) + cp - 0xdc00u;
                c->surrogate = 0;
            } else {
                c->surrogate = 0;
                *out = (BwKeyEvent){BW_KEY_CHAR, 0xfffd};
                return true;
            }
        } else if (cp >= 0xd800 && cp <= 0xdbff) {
            c->surrogate = (uint16_t)cp;
            c->repeats--;
            continue;
        } else if (cp >= 0xdc00 && cp <= 0xdfff) cp = 0xfffd;
        c->repeats--;
        if (c->cr && cp == 10) { c->cr = false; continue; }
        if (!k.bKeyDown) {
            c->cr = false;
            *out = bw_console_char_key(cp);
            if (out->kind != BW_KEY_NONE) return true;
            continue;
        }
        c->cr = cp == 13 || (k.wVirtualKeyCode == VK_RETURN && cp != 10);
        if (alt && !ctrl && k.wVirtualKeyCode == 'B') out->kind = BW_KEY_ALT_B;
        else if (alt && !ctrl && k.wVirtualKeyCode == 'F') out->kind = BW_KEY_ALT_F;
        else switch (k.wVirtualKeyCode) {
        case VK_LEFT: out->kind = ctrl ? BW_KEY_CTRL_LEFT : BW_KEY_LEFT; break;
        case VK_RIGHT: out->kind = ctrl ? BW_KEY_CTRL_RIGHT : BW_KEY_RIGHT; break;
        case VK_UP: out->kind = BW_KEY_UP; break;
        case VK_DOWN: out->kind = BW_KEY_DOWN; break;
        case VK_HOME: out->kind = BW_KEY_HOME; break;
        case VK_END: out->kind = BW_KEY_END; break;
        case VK_DELETE: out->kind = BW_KEY_DELETE; break;
        case VK_BACK: out->kind = BW_KEY_BACKSPACE; break;
        case VK_TAB: out->kind = BW_KEY_TAB; break;
        case VK_RETURN: out->kind = BW_KEY_ENTER; break;
        default:
            if (ctrl && !alt && k.wVirtualKeyCode >= 'A' && k.wVirtualKeyCode <= 'Z')
                cp = k.wVirtualKeyCode - 'A' + 1u;
            *out = bw_console_char_key(cp);
            break;
        }
        if (out->kind != BW_KEY_NONE) return true;
    }
}
void bw_console_destroy(BwConsole *c)
{
    if (!c) return;
    bw_console_enter_foreground(c);
    if (c->token) {
        InterlockedExchangePointer(&console_token, NULL);
        SetConsoleCtrlHandler(ctrl_handler, FALSE);
        /* 等待已经获取令牌指针的回调完成，避免销毁令牌后访问它。 */
        while (InterlockedCompareExchange(&console_callbacks, 0, 0)) Sleep(1);
    }
    free(c);
}
ptrdiff_t bw_console_read_line_utf8(BwConsole *c, BwStrBuf *out)
{
    bw_sb_clear(out);
    if (!c) return -1;
    bool editing = c->editing;
    if (editing) bw_console_enter_foreground(c);
    bool registered = c->token && bw_cancel_register_thread(c->token);
    ptrdiff_t result = -1;
    if (c->mode_valid) {
        uint16_t pending = 0;
        for (;;) {
            if (bw_cancel_is_set(thread_cancel())) { result = -2; break; }
            wchar_t ch; DWORD got = 0;
            if (!ReadConsoleW(c->in, &ch, 1, &got, NULL)) { result = GetLastError() == ERROR_OPERATION_ABORTED ? -2 : -1; break; }
            if (!got || ch == L'\n') {
                if (pending && !bw_utf16_to_utf8(&pending, 1, out)) break;
                if (got && !bw_sb_push_char(out, '\n')) break;
                result = (ptrdiff_t)out->len; break;
            }
            uint16_t chars[2] = {pending, (uint16_t)ch};
            if (pending) {
                pending = 0;
                if (ch >= 0xdc00 && ch <= 0xdfff) { if (!bw_utf16_to_utf8(chars, 2, out)) break; continue; }
                if (!bw_utf16_to_utf8(chars, 1, out)) break;
            }
            if (ch >= 0xd800 && ch <= 0xdbff) pending = (uint16_t)ch;
            else if (!bw_utf16_to_utf8(chars+1, 1, out)) break;
        }
    } else {
        BwFd *f = bw_fd_std(0);
        if (f) {
            char ch; ptrdiff_t n;
            while ((n = bw_fd_read(f, &ch, 1, NULL)) > 0) {
                if (!bw_sb_push_char(out, ch)) { n = -1; break; }
                if (ch == '\n') break;
            }
            result = n < 0 ? n : (ptrdiff_t)out->len;
            bw_fd_release(f);
        }
    }
    if (registered) bw_cancel_unregister_thread(c->token);
    if (editing) bw_console_enter_edit(c);
    return result;
}

static bool valid_signal(BwSignal sig)
{
    return sig == BW_SIG_NONE || sig == BW_SIG_HUP || sig == BW_SIG_INT ||
        sig == BW_SIG_KILL || sig == BW_SIG_TERM;
}
static bool signal_handle(HANDLE h, BwSignal sig, int *out_err)
{
    DWORD wait = WaitForSingleObject(h, 0);
    if (wait == WAIT_OBJECT_0) { err(out_err, ESRCH); return false; }
    if (wait != WAIT_TIMEOUT) { err(out_err, winerr(GetLastError())); return false; }
    if (sig == BW_SIG_NONE || TerminateProcess(h, 128u + (UINT)sig)) {
        err(out_err, 0); return true;
    }
    DWORD e = GetLastError();
    if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) err(out_err, ESRCH);
    else err(out_err, e == ERROR_ACCESS_DENIED ? EPERM : winerr(e));
    return false;
}
bool bw_pal_proc_signal(BwProc *p, BwSignal sig, int *out_err)
{
    if (!p || !valid_signal(sig)) { err(out_err, EINVAL); return false; }
    return signal_handle(p->h, sig, out_err);
}
bool bw_pal_kill(uint32_t pid, BwSignal sig, int *out_err)
{
    if (!pid || !valid_signal(sig)) { err(out_err, EINVAL); return false; }
    HANDLE h = OpenProcess(SYNCHRONIZE | (sig == BW_SIG_NONE ? 0 : PROCESS_TERMINATE), FALSE, pid);
    if (!h) {
        DWORD e = GetLastError();
        err(out_err, e == ERROR_INVALID_PARAMETER ? ESRCH :
            e == ERROR_ACCESS_DENIED ? EPERM : winerr(e));
        return false;
    }
    bool ok = signal_handle(h, sig, out_err);
    CloseHandle(h);
    return ok;
}

struct BwProcSub {
    HANDLE pipe, abort_event, finish_event;
    OVERLAPPED ov;
    BwCancelToken *cancel;
    BwFd *pump;
    BwThread *thread;
    bool for_read, pending;
    ProcSubEndpoint endpoint;
};
static bool procsub_stopped(BwProcSub *ps)
{
    return WaitForSingleObject(ps->abort_event, 0) == WAIT_OBJECT_0 ||
        bw_cancel_is_set(ps->cancel);
}
static bool procsub_complete(BwProcSub *ps, DWORD *n)
{
    HANDLE events[3] = {ps->abort_event, ps->ov.hEvent, ps->cancel ? ps->cancel->event : NULL};
    DWORD count = ps->cancel ? 3 : 2;
    if (WaitForMultipleObjects(count, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
        (void)CancelIoEx(ps->pipe, &ps->ov);
        (void)GetOverlappedResult(ps->pipe, &ps->ov, n, TRUE);
        return false;
    }
    return GetOverlappedResult(ps->pipe, &ps->ov, n, FALSE) != 0;
}
/* finish 仅影响首次连接等待。取消 pending connect 后取实际完成结果，
 * 即使真实客户已连接但工作线程尚未获调度，也不能误丢缓冲数据。 */
static bool procsub_connect(BwProcSub *ps)
{
    if (!ps->pending) return true;
    DWORD n;
    HANDLE events[4] = {ps->abort_event, ps->ov.hEvent, ps->finish_event,
        ps->cancel ? ps->cancel->event : NULL};
    DWORD count = ps->cancel ? 4 : 3;
    DWORD wait = WaitForMultipleObjects(count, events, FALSE, INFINITE);
    if (wait != WAIT_OBJECT_0 + 1) (void)CancelIoEx(ps->pipe, &ps->ov);
    bool connected = GetOverlappedResult(ps->pipe, &ps->ov, &n, TRUE) != 0;
    return connected && !procsub_stopped(ps);
}
static bool procsub_transfer(BwProcSub *ps, void *buf, DWORD len, DWORD *n)
{
    ResetEvent(ps->ov.hEvent);
    BOOL ok = ps->for_read ? WriteFile(ps->pipe, buf, len, n, &ps->ov) :
        ReadFile(ps->pipe, buf, len, n, &ps->ov);
    return ok || (GetLastError() == ERROR_IO_PENDING && procsub_complete(ps, n));
}
static void procsub_worker(void *ud)
{
    BwProcSub *ps = ud;
    DWORD n;
    bool reg = bw_cancel_register_thread(ps->cancel);
    bool connected = procsub_connect(ps);
    ps->pending = false;
    if (connected) {
        char buf[8192];
        while (!procsub_stopped(ps)) {
            if (ps->for_read) {
                ptrdiff_t got = bw_fd_read(ps->pump, buf, sizeof(buf), NULL);
                if (got <= 0) break;
                size_t pos = 0;
                while (pos < (size_t)got && !procsub_stopped(ps)) {
                    if (!procsub_transfer(ps, buf + pos, (DWORD)((size_t)got - pos), &n) || !n) break;
                    pos += n;
                }
                if (pos != (size_t)got) break;
            } else {
                if (!procsub_transfer(ps, buf, sizeof(buf), &n) || !n ||
                    bw_fd_write(ps->pump, buf, n, NULL) < 0) break;
            }
        }
        if (ps->for_read && !procsub_stopped(ps)) (void)FlushFileBuffers(ps->pipe);
    }
    /* 单实例命名管道不调用 DisconnectNamedPipe，直接关闭服务端句柄使客户端获得标准 EOF (ERROR_BROKEN_PIPE)。 */
    CloseHandle(ps->pipe); ps->pipe = INVALID_HANDLE_VALUE;
    bw_fd_release(ps->pump); ps->pump = NULL;
    if (reg) bw_cancel_unregister_thread(ps->cancel);
}
/* DACL 明确仅向当前进程 TokenUser 授权；任何构造错误均拒绝创建。 */
BOOLEAN WINAPI SystemFunction036(PVOID, ULONG);
static HANDLE create_user_pipe(const wchar_t *name, bool for_read)
{
    HANDLE token = NULL, pipe = INVALID_HANDLE_VALUE;
    TOKEN_USER *user = NULL;
    ACL *acl = NULL;
    SECURITY_DESCRIPTOR sd;
    DWORD size = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return pipe;
    if (GetTokenInformation(token, TokenUser, NULL, 0, &size) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER) goto done;
    user = malloc(size);
    if (!user) { SetLastError(ERROR_OUTOFMEMORY); goto done; }
    if (!GetTokenInformation(token, TokenUser, user, size, &size)) goto done;
    DWORD acl_size = (DWORD)(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD)) +
        GetLengthSid(user->User.Sid);
    acl = malloc(acl_size);
    if (!acl) { SetLastError(ERROR_OUTOFMEMORY); goto done; }
    if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !InitializeAcl(acl, acl_size, ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_READ | GENERIC_WRITE, user->User.Sid) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE)) goto done;
    SECURITY_ATTRIBUTES sa = {sizeof(sa), &sd, FALSE};
    pipe = CreateNamedPipeW(name, (for_read ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) |
        FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 65536, 65536, 0, &sa);
done:;
    DWORD e = GetLastError();
    free(acl); free(user); CloseHandle(token);
    SetLastError(e);
    return pipe;
}
BwProcSub *bw_pal_procsub_create(bool for_read, BwCancelToken *cancel,
                                BwFd **out_shell_fd, BwStrBuf *out_path, int *out_err)
{
    static volatile LONG serial;
    *out_shell_fd = NULL;
    BwProcSub *ps = calloc(1, sizeof(*ps));
    if (!ps) { err(out_err, ENOMEM); return NULL; }
    ps->pipe = INVALID_HANDLE_VALUE;
    ps->for_read = for_read; ps->cancel = cancel;
    BwFd *r = NULL, *w = NULL;
    int e = 0;
    wchar_t name[128];
    uint64_t nonce;
    if (!SystemFunction036(&nonce, sizeof(nonce))) { e = EIO; goto fail; }
    int name_len = swprintf(name, sizeof(name)/sizeof(*name), L"\\\\.\\pipe\\rawbash-%lc-%lu-%lu-%016llx",
        for_read ? L'r' : L'w',
        (unsigned long)GetCurrentProcessId(), (unsigned long)InterlockedIncrement(&serial),
        (unsigned long long)nonce);
    if (name_len <= 0 || (size_t)name_len >= sizeof(name)/sizeof(*name)) { e = EIO; goto fail; }
    ps->pipe = create_user_pipe(name, for_read);
    if (!valid_handle(ps->pipe)) { e = winerr(GetLastError()); goto fail; }
    ps->abort_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    ps->finish_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    ps->ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ps->abort_event || !ps->finish_event || !ps->ov.hEvent) { e = winerr(GetLastError()); goto fail; }
    if (!bw_fd_pipe(&r, &w, &e)) goto fail;
    ps->pump = for_read ? r : w;
    if (!utf8(name, wcslen(name), out_path)) { e = ENOMEM; goto fail; }
    if (!ConnectNamedPipe(ps->pipe, &ps->ov)) {
        DWORD error = GetLastError();
        if (error == ERROR_IO_PENDING) ps->pending = true;
        else if (error != ERROR_PIPE_CONNECTED) { e = winerr(error); goto fail; }
    }
    ps->thread = bw_thread_spawn(procsub_worker, ps);
    if (!ps->thread) { e = EAGAIN; goto fail; }
    memcpy(ps->endpoint.path, out_path->data, out_path->len + 1);
    ps->endpoint.for_read = for_read;
    AcquireSRWLockExclusive(&procsub_lock);
    ps->endpoint.next = procsub_endpoints;
    procsub_endpoints = &ps->endpoint;
    ReleaseSRWLockExclusive(&procsub_lock);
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
    AcquireSRWLockExclusive(&procsub_lock);
    ProcSubEndpoint **slot = &procsub_endpoints;
    while (*slot && *slot != &ps->endpoint) slot = &(*slot)->next;
    if (*slot) *slot = ps->endpoint.next;
    ReleaseSRWLockExclusive(&procsub_lock);
    if (ps->thread) {
        if (graceful_drain && !ps->for_read) {
            /* 仅唤醒首次连接等待；若已连接，读写泵继续排空。 */
            SetEvent(ps->finish_event);
        } else {
            SetEvent(ps->abort_event);
            /* 重复取消同步 I/O，覆盖进入 ReadFile/WriteFile/FlushFileBuffers 的竞态。 */
            do {
                (void)CancelSynchronousIo(ps->thread->h);
            } while (WaitForSingleObject(ps->thread->h, 10) == WAIT_TIMEOUT);
        }
        bw_thread_join(ps->thread);
    } else if (ps->pending) {
        DWORD n;
        (void)CancelIoEx(ps->pipe, &ps->ov);
        (void)GetOverlappedResult(ps->pipe, &ps->ov, &n, TRUE);
    }
    if (valid_handle(ps->pipe)) CloseHandle(ps->pipe);
    if (ps->ov.hEvent) CloseHandle(ps->ov.hEvent);
    if (ps->abort_event) CloseHandle(ps->abort_event);
    if (ps->finish_event) CloseHandle(ps->finish_event);
    free(ps);
}

bool bw_fd_is_procsub_peer(const BwFd *fd) { return fd && fd->procsub_peer; }
void bw_pal_procsub_close(BwProcSub *ps)
{
    bw_pal_procsub_finish(ps, false);
}
