#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define CAPACITY 65536
#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE ((DWORD_PTR)0x00020016)
#endif

typedef struct {
    char bytes[CAPACITY];
    size_t length;
} Bytes;

typedef struct {
    DWORD status;
    Bytes out;
    Bytes err;
} Result;

static wchar_t bash_path[32768];
static wchar_t probe_path[32768];
static wchar_t bwtools_path[32768];
static wchar_t workspace[MAX_PATH];
static unsigned failures;

static void close_handle(HANDLE h)
{
    if (h != NULL && h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

static int report(const char *name, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    fflush(stdout);
    if (!ok) ++failures;
    return ok;
}

static int win_error(const char *operation)
{
    fprintf(stderr, "%s: Win32 错误 %lu\n", operation, (unsigned long)GetLastError());
    return 0;
}

static int path_for(wchar_t *path, const wchar_t *name)
{
    size_t n = wcslen(workspace), m = wcslen(name);
    if (n + m + 2 > MAX_PATH) return 0;
    memcpy(path, workspace, n * sizeof(*path));
    path[n++] = L'\\';
    memcpy(path + n, name, (m + 1) * sizeof(*path));
    return 1;
}

static int read_bytes(const wchar_t *name, Bytes *bytes)
{
    wchar_t path[MAX_PATH];
    bytes->length = 0;
    bytes->bytes[0] = 0;
    if (!path_for(path, name)) return 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD got = 0;
    BOOL ok = ReadFile(file, bytes->bytes, CAPACITY - 1, &got, NULL);
    LARGE_INTEGER size;
    ok = ok && GetFileSizeEx(file, &size) && size.QuadPart == (LONGLONG)got;
    close_handle(file);
    bytes->length = got;
    bytes->bytes[got] = 0;
    return ok != FALSE;
}

static int same(const Bytes *bytes, const char *expected)
{
    return bytes->length == strlen(expected) &&
           memcmp(bytes->bytes, expected, bytes->length) == 0;
}

static void show_result(const char *name, const Result *r)
{
    fprintf(stderr, "%s: exit=%lu stdout(%zu)=[%s] stderr(%zu)=[%s]\n",
            name, (unsigned long)r->status, r->out.length, r->out.bytes,
            r->err.length, r->err.bytes);
}

/* 独立按 UCRT argv 规则编码测试驱动传给 bash.exe 的参数。 */
static wchar_t *append_quoted(wchar_t *out, const wchar_t *arg)
{
    *out++ = L'"';
    for (;;) {
        size_t slashes = 0;
        while (*arg == L'\\') { ++slashes; ++arg; }
        if (*arg == L'"' || *arg == 0) slashes *= 2;
        while (slashes-- != 0) *out++ = L'\\';
        if (*arg == 0) break;
        if (*arg == L'"') *out++ = L'\\';
        *out++ = *arg++;
    }
    *out++ = L'"';
    *out = 0;
    return out;
}

static wchar_t *make_command(const wchar_t *script, const wchar_t *option)
{
    size_t len = wcslen(bash_path) + (script ? wcslen(script) : 0) + (option ? wcslen(option) : 0);
    if (len > 16000) return NULL;
    wchar_t *command = calloc(2 * len + 16, sizeof(*command));
    if (!command) return NULL;
    wchar_t *end = append_quoted(command, bash_path);
    if (option) {
        *end++ = L' ';
        end = append_quoted(end, option);
    }
    if (script) {
        memcpy(end, L" -c ", 4 * sizeof(*end));
        append_quoted(end + 4, script);
    }
    return command;
}

static HANDLE open_capture(const wchar_t *name, SECURITY_ATTRIBUTES *sa)
{
    wchar_t path[MAX_PATH];
    if (!path_for(path, name)) return INVALID_HANDLE_VALUE;
    return CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* 仅为本次启动创建可继承标准流，明确限制继承清单。 */
static HANDLE start_shell(const wchar_t *script, const wchar_t *option)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE handles[3] = {
        CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL),
        open_capture(L"stdout.bin", &sa),
        open_capture(L"stderr.bin", &sa)
    };
    STARTUPINFOEXW si = {0};
    PROCESS_INFORMATION pi = {0};
    SIZE_T size = 0;
    int initialized = 0;
    wchar_t *command = make_command(script, option);
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = handles[0];
    si.StartupInfo.hStdOutput = handles[1];
    si.StartupInfo.hStdError = handles[2];
    for (size_t i = 0; i < COUNT(handles); ++i) {
        if (handles[i] == INVALID_HANDLE_VALUE) goto done;
    }
    if (!command) goto done;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    si.lpAttributeList = malloc(size);
    if (!si.lpAttributeList ||
        !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) goto done;
    initialized = 1;
    if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles, sizeof(handles), NULL, NULL)) goto done;
    if (!CreateProcessW(bash_path, command, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                        NULL, workspace, &si.StartupInfo, &pi)) goto done;
done:
    if (!pi.hProcess) win_error("启动 bash.exe");
    for (size_t i = 0; i < COUNT(handles); ++i) close_handle(handles[i]);
    close_handle(pi.hThread);
    if (initialized) DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    free(command);
    return pi.hProcess;
}

static int wait_shell(HANDLE process, DWORD limit, DWORD *status)
{
    DWORD wait = WaitForSingleObject(process, limit);
    if (wait != WAIT_OBJECT_0) {
        fprintf(stderr, "bash.exe 未在 %lu ms 内退出 (wait=%lu)\n",
                (unsigned long)limit, (unsigned long)wait);
        TerminateProcess(process, 1);
        WaitForSingleObject(process, 2000);
        return 0;
    }
    return GetExitCodeProcess(process, status) != FALSE;
}

static int run_shell_option(const wchar_t *script, const wchar_t *option, DWORD limit, Result *r)
{
    memset(r, 0, sizeof(*r));
    HANDLE process = start_shell(script, option);
    if (!process) return 0;
    int ok = wait_shell(process, limit, &r->status);
    close_handle(process);
    int out_ok = read_bytes(L"stdout.bin", &r->out);
    int err_ok = read_bytes(L"stderr.bin", &r->err);
    return ok && out_ok && err_ok;
}

static int run_shell(const wchar_t *script, DWORD limit, Result *r)
{
    return run_shell_option(script, NULL, limit, r);
}

static int expect(const char *name, const wchar_t *script, DWORD code,
                  const char *out, const char *err)
{
    Result r = {0};
    int ok = run_shell(script, 5000, &r) && r.status == code &&
             same(&r.out, out) && same(&r.err, err);
    if (!ok) show_result(name, &r);
    return report(name, ok);
}

static void test_argv(void)
{
    expect("原生 EXE 参数和 Unicode",
           L"\"$BW_TEST_PROBE\" --dump-args \"\" \"a b\" 'c\"d' 'tail\\' '/F' '/api/v1' '中文' '/dev/null'",
           0,
           "ARGC=8\n"
           "ARG[0]=\nARG_TEXT[0]=\n"
           "ARG[1]=612062\nARG_TEXT[1]=a b\n"
           "ARG[2]=632264\nARG_TEXT[2]=c\\\"d\n"
           "ARG[3]=7461696c5c\nARG_TEXT[3]=tail\\\\\n"
           "ARG[4]=2f46\nARG_TEXT[4]=/F\n"
           "ARG[5]=2f6170692f7631\nARG_TEXT[5]=/api/v1\n"
           "ARG[6]=e4b8ade69687\nARG_TEXT[6]=\xe4\xb8\xad\xe6\x96\x87\n"
           "ARG[7]=2f6465762f6e756c6c\nARG_TEXT[7]=/dev/null\n", "");
}

static void test_environment(void)
{
    wchar_t *old_path = NULL;
    DWORD length = GetEnvironmentVariableW(L"PATH", NULL, 0);
    if (length) {
        old_path = malloc((size_t)length * sizeof(*old_path));
        if (!old_path || GetEnvironmentVariableW(L"PATH", old_path, length) >= length) {
            free(old_path);
            report("保存宿主 Path", 0);
            return;
        }
    }
    /* 删除旧拼写再写入 Path，确保实际验证 Windows 大小写导入。 */
    SetEnvironmentVariableW(L"PATH", NULL);
    int ok = SetEnvironmentVariableW(L"Path", L"C:\\bashwin-e2e-path-marker") &&
             SetEnvironmentVariableW(L"FOO", L"host") &&
             SetEnvironmentVariableW(L"BW_E2E_INHERITED", L"inherited");
    if (ok) {
        expect("环境继承、Path 映射及临时赋值",
               L"printf '%s|%s\\n' \"$PATH\" \"${Path-unset}\"; "
               L"\"$BW_TEST_PROBE\" --dump-env BW_E2E_INHERITED FOO PATH; "
               L"FOO=bar \"$BW_TEST_PROBE\" --dump-env FOO; "
               L"\"$BW_TEST_PROBE\" --dump-env FOO; printf '%s\\n' \"$FOO\"",
               0,
               "C:\\bashwin-e2e-path-marker|unset\nENV:BW_E2E_INHERITED=inherited\n"
               "ENV:FOO=host\nENV:PATH=C:\\bashwin-e2e-path-marker\n"
               "ENV:FOO=bar\nENV:FOO=host\nhost\n", "");
    } else report("设置宿主环境", win_error("SetEnvironmentVariableW"));
    SetEnvironmentVariableW(L"PATH", NULL);
    if (old_path) SetEnvironmentVariableW(L"Path", old_path);
    free(old_path);
    if (SetEnvironmentVariableW(L"=ExitCode", L"00000000") &&
        SetEnvironmentVariableW(L"=ExitCodeAscii", L"00000000") &&
        SetEnvironmentVariableW(L"=::", L"::\\")) {
        expect("兼容 cmd.exe 隐藏环境变量 =ExitCode",
               L"\"$BW_TEST_PROBE\" --dump-env BW_E2E_INHERITED",
               0, "ENV:BW_E2E_INHERITED=inherited\n", "");
    } else report("设置 cmd.exe 隐藏环境变量", win_error("SetEnvironmentVariableW"));
    SetEnvironmentVariableW(L"=ExitCode", NULL);
    SetEnvironmentVariableW(L"=ExitCodeAscii", NULL);
    SetEnvironmentVariableW(L"=::", NULL);
}

static void test_redirections(void)
{
    expect("重定向 >out 2>&1",
           L"{ printf 'out\\n'; printf 'err\\n' >&2; } >out 2>&1; "
           L"\"$BW_TEST_PROBE\" --echo-stdin <out", 0, "out\nerr\n", "");
    expect("重定向 2>&1 >out",
           L"{ printf 'out\\n'; printf 'err\\n' >&2; } 2>&1 >out; "
           L"\"$BW_TEST_PROBE\" --echo-stdin <out", 0, "err\nout\n", "");
    expect("重定向 /dev/null 到 NUL",
           L"null=/dev/null; { echo out; echo err >&2; } >\"$null\" 2>&1; echo visible",
           0, "visible\n", "");
    expect("持久高位虚拟 FD",
           L"exec 3>out; printf 'fd\\n' >&3; exec 3>&-; "
           L"\"$BW_TEST_PROBE\" --echo-stdin <out", 0, "fd\n", "");
}

static void test_batch(void)
{
    wchar_t path[MAX_PATH], marker[MAX_PATH];
    if (!path_for(path, L"ok.cmd") || !path_for(marker, L"cmd-ran")) {
        report("批处理测试路径", 0);
        return;
    }
    const char batch[] = "@echo off\r\necho started>cmd-ran\r\necho BATCH_OK:%1\r\n";
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wrote = 0;
    int ok = file != INVALID_HANDLE_VALUE &&
             WriteFile(file, batch, (DWORD)sizeof(batch) - 1, &wrote, NULL) &&
             wrote == sizeof(batch) - 1;
    close_handle(file);
    if (!ok) { report("创建 ok.cmd", 0); return; }
    expect("空格路径批处理白名单", L"./ok.cmd 'a b'", 0, "BATCH_OK:\"a b\"\r\n", "");
    report("批处理确实执行", GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES);
    /* 仅使用无执行能力的字面测试值，断言拒绝发生在批处理执行前。 */
    const struct { const char *name; const wchar_t *script; } blocked[] = {
        {"拒绝百分号", L"./ok.cmd '%OS%'"},
        {"拒绝与号", L"./ok.cmd '&'"},
        {"拒绝换行", L"./ok.cmd $'a\\n'"}
    };
    for (size_t i = 0; i < COUNT(blocked); ++i) {
        DeleteFileW(marker);
        Result r = {0};
        ok = run_shell(blocked[i].script, 5000, &r) && r.status == 126 &&
             r.out.length == 0 && r.err.length != 0 &&
             GetFileAttributesW(marker) == INVALID_FILE_ATTRIBUTES &&
             GetLastError() == ERROR_FILE_NOT_FOUND;
        if (!ok) show_result(blocked[i].name, &r);
        report(blocked[i].name, ok);
    }
}

static void test_job(void)
{
    wchar_t path[MAX_PATH];
    if (!path_for(path, L"grandchild.pid")) { report("Job PID 路径", 0); return; }
    DeleteFileW(path);
    HANDLE shell = start_shell(L"\"$BW_TEST_PROBE\" --spawn-grandchild 30000 grandchild.pid", NULL);
    if (!shell) { report("Job 启动", 0); return; }
    HANDLE grandchild = NULL;
    ULONGLONG deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < deadline) {
        Bytes bytes = {0};
        if (read_bytes(L"grandchild.pid", &bytes) && bytes.length > 1 &&
            bytes.bytes[bytes.length - 1] == '\n') {
            char *end = NULL;
            unsigned long pid = strtoul(bytes.bytes, &end, 10);
            if (pid > 0 && end && *end == '\n')
                grandchild = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, (DWORD)pid);
            if (grandchild) break;
        }
        if (WaitForSingleObject(shell, 0) != WAIT_TIMEOUT) break;
        Sleep(20);
    }
    int alive = grandchild && WaitForSingleObject(grandchild, 0) == WAIT_TIMEOUT &&
                WaitForSingleObject(shell, 0) == WAIT_TIMEOUT;
    report("强杀前孙进程确实存活", alive);
    int killed = TerminateProcess(shell, 99) != FALSE;
    HANDLE processes[] = {shell, grandchild};
    int reaped = alive && killed &&
                 WaitForMultipleObjects(2, processes, TRUE, 2000) == WAIT_OBJECT_0;
    if (!reaped) WaitForSingleObject(shell, 2000);
    report("Job 关闭后 2 秒内孙进程终止", reaped);
    /* 失败也清理本次创建的孙进程，避免残留测试负载。 */
    if (grandchild && WaitForSingleObject(grandchild, 0) == WAIT_TIMEOUT) {
        TerminateProcess(grandchild, 1);
        WaitForSingleObject(grandchild, 2000);
    }
    close_handle(grandchild);
    close_handle(shell);
}

static void test_pipeline(void)
{
    Result r = {0};
    int ok = run_shell(L"\"$BW_TEST_PROBE\" --write-bytes 200000 65 | "
                       L"\"$BW_TEST_PROBE\" --early-close", 5000, &r) &&
             r.status == 0 && r.out.length == 0;
    /* 上游断管时探针可输出诊断；下游的状态必须仍为 0。 */
    if (!ok) show_result("管道下游早退", &r);
    report("管道下游早退 5 秒内退出", ok);
}

typedef HRESULT (WINAPI *CreatePseudoConsoleFn)(COORD, HANDLE, HANDLE, DWORD, HANDLE *);
typedef void (WINAPI *ClosePseudoConsoleFn)(HANDLE);

typedef struct {
    HANDLE read_pipe;
    CRITICAL_SECTION lock;
    Bytes output;
    int ok;
} ConsoleReader;

static DWORD WINAPI drain_console(void *param)
{
    ConsoleReader *reader = param;
    char buffer[2048];
    DWORD got;
    EnterCriticalSection(&reader->lock);
    reader->ok = 1;
    LeaveCriticalSection(&reader->lock);
    for (;;) {
        if (!ReadFile(reader->read_pipe, buffer, sizeof(buffer), &got, NULL)) {
            DWORD error = GetLastError();
            if (error != ERROR_BROKEN_PIPE && error != ERROR_HANDLE_EOF) {
                EnterCriticalSection(&reader->lock);
                reader->ok = 0;
                LeaveCriticalSection(&reader->lock);
            }
            break;
        }
        if (!got) break;
        EnterCriticalSection(&reader->lock);
        size_t room = CAPACITY - 1 - reader->output.length;
        size_t copy = got < room ? got : room;
        memcpy(reader->output.bytes + reader->output.length, buffer, copy);
        reader->output.length += copy;
        reader->output.bytes[reader->output.length] = 0;
        if (copy != got) reader->ok = 0;
        LeaveCriticalSection(&reader->lock);
    }
    return 0;
}

/* 识别实际输出的独立标记，避免把回显的 echo 命令当作成功。 */
static int console_has_marker(const Bytes *out)
{
    char clean[CAPACITY];
    size_t n = 0;
    for (size_t i = 0; i < out->length; ++i) {
        unsigned char c = (unsigned char)out->bytes[i];
        if (c == 27 && i + 1 < out->length) {
            unsigned char kind = (unsigned char)out->bytes[++i];
            if (kind == '[') {
                while (i + 1 < out->length) {
                    unsigned char next = (unsigned char)out->bytes[++i];
                    if (next >= 0x40 && next <= 0x7e) {
                        if (next == 'H' || next == 'f') clean[n++] = '\n';
                        break;
                    }
                }
            } else if (kind == ']') {
                while (i + 1 < out->length) {
                    if (out->bytes[++i] == '\a') break;
                    if (out->bytes[i] == 27 && i + 1 < out->length && out->bytes[i + 1] == '\\') {
                        ++i; break;
                    }
                }
            }
            continue;
        }
        if (c != '\r') clean[n++] = (char)c;
    }
    clean[n] = 0;
    return strstr(clean, "\nCONPTY_OK\n") != NULL ||
           strncmp(clean, "CONPTY_OK\n", 10) == 0;
}

static void test_conpty(void)
{
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    FARPROC create_symbol = GetProcAddress(kernel, "CreatePseudoConsole");
    FARPROC close_symbol = GetProcAddress(kernel, "ClosePseudoConsole");
    CreatePseudoConsoleFn create_console = NULL;
    ClosePseudoConsoleFn close_console = NULL;
    _Static_assert(sizeof(create_console) == sizeof(create_symbol), "Win32 函数指针大小");
    _Static_assert(sizeof(close_console) == sizeof(close_symbol), "Win32 函数指针大小");
    memcpy(&create_console, &create_symbol, sizeof(create_console));
    memcpy(&close_console, &close_symbol, sizeof(close_console));
    if (!create_console || !close_console) { report("ConPTY API 可用", 0); return; }

    HANDLE input_read = NULL, input_write = NULL, output_read = NULL, output_write = NULL;
    HANDLE pseudo = NULL, drain = NULL;
    STARTUPINFOEXW si = {0};
    PROCESS_INFORMATION pi = {0};
    ConsoleReader reader = {0};
    SIZE_T size = 0;
    int initialized = 0, lock_init = 0, ok = 0, prompt_seen = 0;
    DWORD status = 1;
    wchar_t *command = make_command(NULL, NULL);
    if (!command || !CreatePipe(&input_read, &input_write, NULL, 0) ||
        !CreatePipe(&output_read, &output_write, NULL, 0)) goto done;
    COORD dimensions = {100, 30};
    if (FAILED(create_console(dimensions, input_read, output_write, 0, &pseudo))) goto done;
    close_handle(input_read); input_read = NULL;
    close_handle(output_write); output_write = NULL;
    reader.read_pipe = output_read;
    InitializeCriticalSection(&reader.lock);
    lock_init = 1;
    drain = CreateThread(NULL, 0, drain_console, &reader, 0, NULL);
    if (!drain) goto done;

    si.StartupInfo.cb = sizeof(si);
    /* 防止父进程被重定向的标准管道被复制到子进程 PEB，强制绑定到新建的 ConPTY 控制台句柄。 */
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = NULL;
    si.StartupInfo.hStdOutput = NULL;
    si.StartupInfo.hStdError = NULL;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    si.lpAttributeList = malloc(size);
    if (!si.lpAttributeList ||
        !InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) goto done;
    initialized = 1;
    if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   pseudo, sizeof(pseudo), NULL, NULL)) goto done;
    if (!CreateProcessW(bash_path, command, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                        NULL, workspace, &si.StartupInfo, &pi)) goto done;
    close_handle(pi.hThread); pi.hThread = NULL;
    /* 等待 bash.exe 打印首个提示符，避免 Windows 11 ConPTY 初始化阶段丢失提前写入的按键。 */
    ULONGLONG start_deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < start_deadline) {
        EnterCriticalSection(&reader.lock);
        prompt_seen = strstr(reader.output.bytes, "test>") != NULL;
        LeaveCriticalSection(&reader.lock);
        if (prompt_seen || WaitForSingleObject(pi.hProcess, 0) != WAIT_TIMEOUT) break;
        Sleep(15);
    }
    if (!prompt_seen) goto done;
    const char cmd1[] = "case $- in *i*) echo CONPTY_OK;; esac\r\n";
    DWORD written = 0;
    if (!WriteFile(input_write, cmd1, sizeof(cmd1) - 1, &written, NULL) ||
        written != sizeof(cmd1) - 1) goto done;
    /* 等待 ConPTY 渲染帧输出独立标记，再发送 exit，避免 ClosePseudoConsole 截断未刷出的帧。 */
    ULONGLONG marker_deadline = GetTickCount64() + 5000;
    while (GetTickCount64() < marker_deadline) {
        int seen = 0;
        EnterCriticalSection(&reader.lock);
        seen = console_has_marker(&reader.output);
        LeaveCriticalSection(&reader.lock);
        if (seen || WaitForSingleObject(pi.hProcess, 0) != WAIT_TIMEOUT) break;
        Sleep(15);
    }
    const char cmd2[] = "exit 0\r\n";
    if (!WriteFile(input_write, cmd2, sizeof(cmd2) - 1, &written, NULL) ||
        written != sizeof(cmd2) - 1) goto done;
    ok = wait_shell(pi.hProcess, 10000, &status) && status == 0;
done:
    if (pi.hProcess && WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 2000);
    }
    close_handle(pi.hProcess);
    close_handle(pi.hThread);
    close_handle(input_write);
    close_handle(input_read);
    close_handle(output_write);
    /* 老版 ConPTY 在关闭时可能同步刷新输出；保持读线程持续排空。 */
    if (pseudo) {
        if (!drain) { close_handle(output_read); output_read = NULL; }
        close_console(pseudo);
    }
    if (drain) {
        if (WaitForSingleObject(drain, 3000) != WAIT_OBJECT_0) {
            ok = 0;
            CancelSynchronousIo(drain);
            WaitForSingleObject(drain, INFINITE);
        }
        close_handle(drain);
    }
    if (lock_init) DeleteCriticalSection(&reader.lock);
    close_handle(output_read);
    if (initialized) DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);
    free(command);
    ok = ok && prompt_seen && reader.ok && console_has_marker(&reader.output);
    if (!ok) fprintf(stderr, "ConPTY prompt=%d exit=%lu output(%zu)=[%s]\n",
                     prompt_seen, (unsigned long)status, reader.output.length, reader.output.bytes);
    report("ConPTY 无参数交互及独立输出标记", ok);
}

/* 本测试仅修改单线程测试驱动的环境，完成后恢复原值。 */
static int save_env(const wchar_t *name, wchar_t **value)
{
    *value = NULL;
    SetLastError(ERROR_SUCCESS);
    DWORD n = GetEnvironmentVariableW(name, NULL, 0);
    if (!n && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return 1;
    if (!n) n = 1;
    *value = calloc(n, sizeof(**value));
    if (!*value) return 0;
    if (GetEnvironmentVariableW(name, *value, n) >= n) {
        free(*value);
        *value = NULL;
        return 0;
    }
    return 1;
}

static int expect_tool_paths(const wchar_t *option, const wchar_t *dir)
{
    Result r = {0};
    wchar_t expected_wide[3 * MAX_PATH + 64] = {0};
    char expected[12 * MAX_PATH + 256] = {0};
    int n = swprintf(expected_wide, COUNT(expected_wide),
                     L"%ls\\find.exe\n%ls\\sort.exe\n%ls\\timeout.exe\n", dir, dir, dir);
    int ok = n > 0 &&
        WideCharToMultiByte(CP_UTF8, 0, expected_wide, -1, expected, (int)COUNT(expected), NULL, NULL) > 0 &&
        run_shell_option(L"PATHEXT=.exe; type -P find; type -P sort; type -P timeout", option, 5000, &r) &&
        r.status == 0 && same(&r.out, expected) && same(&r.err, "");
    if (!ok) show_result("工具优先级", &r);
    return ok;
}

static void test_tools_precedence(void)
{
    const wchar_t *names[] = {L"PATH", L"RAWBASH_TOOLS_DIR", L"RAWBASH_TOOLS_PRECEDENCE"};
    wchar_t *saved[COUNT(names)] = {0};
    size_t saved_count = 0;
    wchar_t tools[MAX_PATH] = {0}, sysdir[MAX_PATH] = {0}, path[2 * MAX_PATH + 2] = {0};
    Result r = {0};
    for (; saved_count < COUNT(names); ++saved_count)
        if (!save_env(names[saved_count], &saved[saved_count])) break;
    UINT n = GetSystemDirectoryW(sysdir, (UINT)COUNT(sysdir));
    int ok = saved_count == COUNT(names) && path_for(tools, L"tools") &&
        n > 0 && n < COUNT(sysdir) &&
        swprintf(path, COUNT(path), L"%ls;%ls", sysdir, tools) > 0 &&
        (!saved[2] || SetEnvironmentVariableW(L"RAWBASH_TOOLS_PRECEDENCE", NULL)) &&
        run_shell(L"\"$BW_TEST_TOOLS\" --install tools", 10000, &r) &&
        r.status == 0 && r.err.length == 0 &&
        SetEnvironmentVariableW(L"RAWBASH_TOOLS_DIR", tools) &&
        SetEnvironmentVariableW(L"PATH", path);
    if (report("bwtools 工具优先级测试环境", ok)) {
        report("默认不调整 Windows 工具优先级", expect_tool_paths(NULL, sysdir));
        report("--tools-first 优先解析三个 POSIX 工具", expect_tool_paths(L"--tools-first", tools));
        report("--tools=before-system32 优先解析三个 POSIX 工具",
               expect_tool_paths(L"--tools=before-system32", tools));
        report("--tools=off 恢复 Windows 工具优先级",
               SetEnvironmentVariableW(L"RAWBASH_TOOLS_PRECEDENCE", L"before-system32") &&
               expect_tool_paths(L"--tools=off", sysdir));
        report("环境变量启用工具优先级", expect_tool_paths(NULL, tools));
        /* command -p 始终只查默认系统路径，不受 PATH 重排影响。 */
        wchar_t expected_wide[MAX_PATH + 16] = {0};
        char expected[4 * MAX_PATH + 64] = {0};
        ok = swprintf(expected_wide, COUNT(expected_wide), L"%ls\\find.exe\n", sysdir) > 0 &&
            WideCharToMultiByte(CP_UTF8, 0, expected_wide, -1, expected, (int)COUNT(expected), NULL, NULL) > 0 &&
            run_shell_option(L"PATHEXT=.exe; PATH=''; command -p -v find; unset PATH; command -p -v find",
                             L"--tools-first", 5000, &r) &&
            r.status == 0 && r.err.length == 0 && r.out.length == 2 * strlen(expected) &&
            !memcmp(r.out.bytes, expected, strlen(expected)) &&
            !memcmp(r.out.bytes + strlen(expected), expected, strlen(expected));
        if (!ok) show_result("command -p 默认路径", &r);
        report("command -p 默认路径隔离", ok);
        ok = run_shell_option(L"echo BAD", L"--tools=bogus", 5000, &r) &&
            r.status == 2 && same(&r.out, "") && same(&r.err, "bash: invalid --tools mode: bogus\n");
        if (!ok) show_result("无效工具优先级", &r);
        report("拒绝无效工具优先级选项", ok);
    }
    for (size_t i = 0; i < saved_count; ++i) {
        SetEnvironmentVariableW(names[i], saved[i]);
        free(saved[i]);
    }
}

static void test_bwtools(void)
{
    expect("bwtools 注册表", L"\"$BW_TEST_TOOLS\" --list", 0,
           "awk\nbase64\nbasename\ncat\ncp\ncut\ndate\ndiff\ndirname\nenv\nfind\ngrep\nhead\n"
           "ln\nls\nmkdir\nmktemp\nmv\nrealpath\nrm\nrmdir\nsed\nseq\nsha256sum\nsleep\nsort\n"
           "stat\ntail\ntee\ntimeout\ntouch\ntr\nuniq\nwc\nwhich\nxargs\n", "");
    expect("bwtools 递归目录与 Windows 路径",
           L"\"$BW_TEST_TOOLS\" mkdir -p '工具 空格/sub'; "
           L"\"$BW_TEST_TOOLS\" basename 'C:\\foo\\bar.txt' .txt; "
           L"\"$BW_TEST_TOOLS\" dirname 'C:\\foo\\bar.txt'; "
           L"\"$BW_TEST_TOOLS\" ls -F '工具 空格'",
           0, "bar\nC:\\foo\nsub/\n", "");
    Result r = {0};
    const char binary[] = {'a', '\r', '\n', 0, 26, '\n', 'z'};
    wchar_t path[MAX_PATH];
    DWORD written = 0;
    int ok = path_for(path, L"中文 文件");
    HANDLE f = ok ? CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    ok = f != INVALID_HANDLE_VALUE && WriteFile(f, binary, sizeof(binary), &written, NULL) &&
         written == sizeof(binary);
    close_handle(f);
    ok = ok && run_shell(L"\"$BW_TEST_TOOLS\" cat '中文 文件'; "
                         L"\"$BW_TEST_TOOLS\" tail -c 4 '中文 文件'", 5000, &r) &&
         r.status == 0 && r.err.length == 0 && r.out.length == sizeof(binary) + 4 &&
         !memcmp(r.out.bytes, binary, sizeof(binary)) &&
         !memcmp(r.out.bytes + sizeof(binary), binary + sizeof(binary) - 4, 4);
    report("bwtools 原生 UTF-8 路径及二进制 CRLF/NUL/Ctrl-Z", ok);
    ok = run_shell(L"\"$BW_TEST_TOOLS\" --install '工具 bin'", 10000, &r) &&
         r.status == 0 && r.err.length == 0;
    report("bwtools 安装独立真实入口", ok);
    wchar_t bin[MAX_PATH];
    if (path_for(bin, L"工具 bin") && SetEnvironmentVariableW(L"BW_TEST_BIN", bin)) {
        expect("bwtools PATH 显式激活及隔离",
               L"PATHEXT=.exe; PATH=\"$BW_TEST_BIN;$PATH\"; p=$(command -v cat); "
               L"test \"$p\" = \"$BW_TEST_BIN\\cat.exe\" || exit 41; \"$p\" -- '中文 文件' >/dev/null || exit 42; "
               L"p=$(type -P cat); test \"$p\" = \"$BW_TEST_BIN\\cat.exe\" || exit 43; "
               L"\"$p\" -- '中文 文件' >/dev/null || exit 44; "
               L"for cmd in awk base64 basename cat cp cut date diff dirname env find grep head ln ls mkdir mktemp mv realpath rm rmdir sed seq sha256sum sleep sort stat tail tee timeout touch tr uniq wc which xargs; do command -v \"$cmd\" >/dev/null || exit 45; done; "
               L"PATH=''; command -v cat || echo isolated; "
               L"unset PATH; command -v cat || echo isolated; command -p -v cat || echo default-isolated",
               0, "isolated\nisolated\ndefault-isolated\n", "");
    } else report("bwtools PATH 显式激活及隔离", 0);
    ok = run_shell(L"\"$BW_TEST_TOOLS\" --install '工具 bin'", 5000, &r) &&
         r.status != 0 && r.err.length != 0;
    report("bwtools 安装不覆盖", ok);
    ok = run_shell(L"\"$BW_TEST_TOOLS\" mkdir conflict; printf keep >conflict/tail.exe; "
                   L"\"$BW_TEST_TOOLS\" --install conflict", 5000, &r) &&
         r.status != 0 && r.err.length != 0 && path_for(path, L"conflict\\basename.exe") &&
         GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES;
    Bytes preserved = {0};
    ok = ok && read_bytes(L"conflict\\tail.exe", &preserved) && same(&preserved, "keep");
    report("bwtools 安装冲突无半套入口并保留原文件", ok);
    if (path_for(path, L"conflict\\tail.exe")) DeleteFileW(path);
    if (path_for(path, L"conflict")) RemoveDirectoryW(path);
    ok = run_shell(L"\"$BW_TEST_TOOLS\" mkdir bad -X", 5000, &r) &&
         r.status != 0 && r.err.length != 0 && path_for(path, L"bad") &&
         GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES;
    report("bwtools 未知选项无副作用", ok);
    test_tools_precedence();
    const wchar_t *entries[] = {
        L"awk.exe", L"base64.exe", L"basename.exe", L"cat.exe", L"cp.exe", L"cut.exe",
        L"date.exe", L"diff.exe", L"dirname.exe", L"env.exe", L"find.exe", L"grep.exe",
        L"head.exe", L"ln.exe", L"ls.exe", L"mkdir.exe", L"mktemp.exe", L"mv.exe",
        L"realpath.exe", L"rm.exe", L"rmdir.exe", L"sed.exe", L"seq.exe", L"sha256sum.exe",
        L"sleep.exe", L"sort.exe", L"stat.exe", L"tail.exe", L"tee.exe", L"timeout.exe",
        L"touch.exe", L"tr.exe", L"uniq.exe", L"wc.exe", L"which.exe", L"xargs.exe"
    };
    for (size_t i = 0; i < COUNT(entries); ++i) {
        wchar_t name[MAX_PATH];
        if (swprintf(name, COUNT(name), L"工具 bin\\%ls", entries[i]) > 0 && path_for(path, name))
            DeleteFileW(path);
        if (swprintf(name, COUNT(name), L"tools\\%ls", entries[i]) > 0 && path_for(path, name))
            DeleteFileW(path);
    }
    if (path_for(path, L"tools")) RemoveDirectoryW(path);
    if (path_for(path, L"工具 bin")) RemoveDirectoryW(path);
    if (path_for(path, L"工具 空格\\sub")) RemoveDirectoryW(path);
    if (path_for(path, L"工具 空格")) RemoveDirectoryW(path);
    if (path_for(path, L"中文 文件")) DeleteFileW(path);
    SetEnvironmentVariableW(L"BW_TEST_BIN", NULL);
}

static void test_ntfs_rm_and_procsub(void)
{
    wchar_t tree[MAX_PATH], ro_empty[MAX_PATH], ro_sub[MAX_PATH], ro_file[MAX_PATH], ext_link[MAX_PATH];
    int ok = path_for(tree, L"ro_tree") &&
             path_for(ro_empty, L"ro_tree\\ro_empty") &&
             path_for(ro_sub, L"ro_tree\\ro_sub") &&
             path_for(ro_file, L"ro_tree\\ro_sub\\ro.txt") &&
             path_for(ext_link, L"ext_ro.txt") &&
             CreateDirectoryW(tree, NULL) &&
             CreateDirectoryW(ro_empty, NULL) &&
             CreateDirectoryW(ro_sub, NULL);
    if (ok) {
        HANDLE f = CreateFileW(ro_file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD written = 0;
        ok = f != INVALID_HANDLE_VALUE && WriteFile(f, "keep", 4, &written, NULL) && written == 4;
        close_handle(f);
    }
    if (ok) {
        ok = CreateHardLinkW(ext_link, ro_file, NULL) != 0 &&
             SetFileAttributesW(ro_file, FILE_ATTRIBUTE_READONLY) != 0 &&
             SetFileAttributesW(ro_empty, FILE_ATTRIBUTE_READONLY) != 0 &&
             SetFileAttributesW(ro_sub, FILE_ATTRIBUTE_READONLY) != 0 &&
             SetFileAttributesW(tree, FILE_ATTRIBUTE_READONLY) != 0;
    }
    Result r = {0};
    ok = ok && run_shell(L"\"$BW_TEST_TOOLS\" rm -rf ro_tree", 5000, &r) &&
         r.status == 0 && r.err.length == 0 &&
         GetFileAttributesW(tree) == INVALID_FILE_ATTRIBUTES;
    DWORD ext_attr = ok ? GetFileAttributesW(ext_link) : INVALID_FILE_ATTRIBUTES;
    ok = ok && ext_attr != INVALID_FILE_ATTRIBUTES && (ext_attr & FILE_ATTRIBUTE_READONLY) != 0;
    report("NTFS 只读目录递归删除且不破坏外部硬链接只读属性", ok);
    SetFileAttributesW(ext_link, FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(ext_link);
    SetFileAttributesW(ro_file, FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(ro_file);
    SetFileAttributesW(ro_empty, FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(ro_empty);
    SetFileAttributesW(ro_sub, FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(ro_sub);
    SetFileAttributesW(tree, FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(tree);

    expect("进程替换端点读写方向与 stat 权限一致",
           L"chk() { test -e \"$1\"; e=$?; test -r \"$1\"; r=$?; test -w \"$1\"; w=$?; echo \"$2:$e$r$w\"; }; "
           L"chk <(echo hi) in; chk >(\"$BW_TEST_TOOLS\" cat >/dev/null) out",
           0, "in:001\nout:010\n", "");
}

/* 直接解析 UTF-16 GetCommandLineW，避免在非 UTF-8 活动代码页下窄字符 argv 丢失中文路径。 */
static int parse_wide_args(const wchar_t *cmd, wchar_t args[4][MAX_PATH])
{
    int count = 0;
    const wchar_t *p = cmd;
    while (*p && count < 4) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        size_t len = 0;
        int in_quote = 0;
        while (*p) {
            if (!in_quote && (*p == L' ' || *p == L'\t')) break;
            if (*p == L'\\') {
                size_t bs = 0;
                while (*p == L'\\') { ++bs; ++p; }
                if (*p == L'"') {
                    for (size_t i = 0; i < bs / 2 && len + 1 < MAX_PATH; ++i) args[count][len++] = L'\\';
                    if (bs % 2) {
                        if (len + 1 < MAX_PATH) args[count][len++] = L'"';
                        ++p;
                    } else {
                        in_quote = !in_quote;
                        ++p;
                    }
                } else {
                    for (size_t i = 0; i < bs && len + 1 < MAX_PATH; ++i) args[count][len++] = L'\\';
                }
            } else if (*p == L'"') {
                if (in_quote && p[1] == L'"') {
                    if (len + 1 < MAX_PATH) args[count][len++] = L'"';
                    p += 2;
                } else {
                    in_quote = !in_quote;
                    ++p;
                }
            } else {
                if (len + 1 < MAX_PATH) args[count][len++] = *p;
                ++p;
            }
        }
        args[count][len] = 0;
        ++count;
    }
    return count;
}

static int setup(void)
{
    wchar_t wargs[4][MAX_PATH];
    int wargc = parse_wide_args(GetCommandLineW(), wargs);
    if (wargc >= 4) {
        wcscpy(bash_path, wargs[1]);
        wcscpy(probe_path, wargs[2]);
        wcscpy(bwtools_path, wargs[3]);
    } else if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, BASH_EXE_PATH, -1,
                                    bash_path, (int)COUNT(bash_path)) ||
               !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, PROBE_EXE_PATH, -1,
                                    probe_path, (int)COUNT(probe_path)) ||
               !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, BWTOOLS_EXE_PATH, -1,
                                    bwtools_path, (int)COUNT(bwtools_path))) {
        return 0;
    }
    wchar_t temp[MAX_PATH], unique[MAX_PATH];
    DWORD length = GetTempPathW(MAX_PATH, temp);
    if (!length || length >= MAX_PATH || !GetTempFileNameW(temp, L"bwe", 0, unique))
        return 0;
    if (!DeleteFileW(unique)) return 0;
    const wchar_t suffix[] = L" space";
    if (wcslen(unique) + COUNT(suffix) > COUNT(workspace)) return 0;
    wcscpy(workspace, unique);
    wcscat(workspace, suffix);
    if (!CreateDirectoryW(workspace, NULL)) return 0;
    int ok = SetEnvironmentVariableW(L"BW_TEST_PROBE", probe_path) &&
             SetEnvironmentVariableW(L"BW_TEST_TOOLS", bwtools_path) &&
             SetEnvironmentVariableW(L"HOME", workspace) &&
             SetEnvironmentVariableW(L"PS1", L"test> ");
    if (!ok) RemoveDirectoryW(workspace);
    return ok;
}

static void cleanup(void)
{
    const wchar_t *names[] = {L"stdout.bin", L"stderr.bin", L"out", L"ok.cmd",
                              L"cmd-ran", L"grandchild.pid", L".bash_history"};
    for (size_t i = 0; i < COUNT(names); ++i) {
        wchar_t path[MAX_PATH];
        if (path_for(path, names[i])) DeleteFileW(path);
    }
    if (!RemoveDirectoryW(workspace)) report("清理临时目录", win_error("RemoveDirectoryW"));
}

int main(void)
{
    if (!setup()) { win_error("初始化 Win32 端到端测试"); return 1; }
    test_argv();
    test_environment();
    test_redirections();
    test_batch();
    test_job();
    test_pipeline();
    test_conpty();
    test_bwtools();
    test_ntfs_rm_and_procsub();
    cleanup();
    printf("Win32 E2E FAIL=%u\n", failures);
    return failures ? 1 : 0;
}
