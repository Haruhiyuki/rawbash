#include <windows.h>
#include <errno.h>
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

static int read_path_bytes(const wchar_t *path, Bytes *bytes)
{
    bytes->length = 0;
    bytes->bytes[0] = 0;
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

static int read_bytes(const wchar_t *name, Bytes *bytes)
{
    wchar_t path[MAX_PATH];
    return path_for(path, name) && read_path_bytes(path, bytes);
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
static HANDLE start_shell_input(const wchar_t *script, const wchar_t *option, HANDLE input,
                                const wchar_t *raw, HANDLE output)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE handles[3] = {
        input ? INVALID_HANDLE_VALUE : CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    &sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL),
        output ? NULL : open_capture(L"stdout.bin", &sa),
        output ? NULL : open_capture(L"stderr.bin", &sa)
    };
    STARTUPINFOEXW si = {0};
    PROCESS_INFORMATION pi = {0};
    SIZE_T size = 0;
    int initialized = 0;
    wchar_t *command = raw ? _wcsdup(raw) : make_command(script, option);
    if (output) {
        for (int i = 1; i <= 2; ++i)
            if (!DuplicateHandle(GetCurrentProcess(), output, GetCurrentProcess(), &handles[i],
                                 0, TRUE, DUPLICATE_SAME_ACCESS)) goto done;
    }
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    if (input && !DuplicateHandle(GetCurrentProcess(), input, GetCurrentProcess(), &handles[0],
                                  0, TRUE, DUPLICATE_SAME_ACCESS)) goto done;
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

static HANDLE start_shell(const wchar_t *script, const wchar_t *option)
{
    return start_shell_input(script, option, NULL, NULL, NULL);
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

static void test_stream_continuation(void)
{
    HANDLE reader = NULL, writer = NULL;
    Result r = {0};
    const char first[] = "echo ready\necho a\\\r\n";
    const char second[] = "b\nread x <<E\nE\\\n";
    const char last[] = "b\nE\necho \"$x\"\n";
    DWORD wrote = 0;
    int ok = CreatePipe(&reader, &writer, NULL, 0);
    HANDLE process = ok ? start_shell_input(NULL, L"-s", reader, NULL, NULL) : NULL;
    close_handle(reader);
    ok = process && WriteFile(writer, first, sizeof(first)-1, &wrote, NULL) && wrote == sizeof(first)-1;
    for (int i = 0; ok && i < 200; ++i) {
        if (read_bytes(L"stdout.bin", &r.out) && r.out.length) break;
        Sleep(10);
    }
    ok = ok && WaitForSingleObject(process, 100) == WAIT_TIMEOUT &&
        read_bytes(L"stdout.bin", &r.out) && same(&r.out, "ready\n") &&
        WriteFile(writer, second, sizeof(second)-1, &wrote, NULL) && wrote == sizeof(second)-1 &&
        WaitForSingleObject(process, 100) == WAIT_TIMEOUT &&
        WriteFile(writer, last, sizeof(last)-1, &wrote, NULL) && wrote == sizeof(last)-1;
    close_handle(writer);
    if (process) ok = wait_shell(process, 5000, &r.status) && ok;
    close_handle(process);
    ok = ok && !r.status && read_bytes(L"stdout.bin", &r.out) && same(&r.out, "ready\nab\nEb\n") &&
        read_bytes(L"stderr.bin", &r.err) && !r.err.length;
    if (!ok) show_result("stream continuation", &r);
    report("stream continuation", ok);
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
    expect("字面路径和参数保持原始字节",
           L"\"$BW_TEST_PROBE\" --dump-args /tmp/x /c /c/Users/x /F /api/v1 /dev/null /dev/stderr /dev/fd/3",
           0,
           "ARGC=8\n"
           "ARG[0]=2f746d702f78\nARG_TEXT[0]=/tmp/x\n"
           "ARG[1]=2f63\nARG_TEXT[1]=/c\n"
           "ARG[2]=2f632f55736572732f78\nARG_TEXT[2]=/c/Users/x\n"
           "ARG[3]=2f46\nARG_TEXT[3]=/F\n"
           "ARG[4]=2f6170692f7631\nARG_TEXT[4]=/api/v1\n"
           "ARG[5]=2f6465762f6e756c6c\nARG_TEXT[5]=/dev/null\n"
           "ARG[6]=2f6465762f737464657272\nARG_TEXT[6]=/dev/stderr\n"
           "ARG[7]=2f6465762f66642f33\nARG_TEXT[7]=/dev/fd/3\n", "");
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

static void test_fd_aliases(void)
{
    expect("标准流别名及自引用",
           L"printf 'input\\n' >out; \"$BW_TEST_PROBE\" --echo-stdin <out </dev/stdin >/dev/stdout; "
           L"echo error >/dev/stderr; echo self 2>/dev/stderr >&2; echo zero >/dev/fd/001",
           0, "input\nzero\n", "error\nself\n");
    expect("按顺序解析当前 FD",
           L"echo first 2>alias.err 1>/dev/stderr; echo second 1>/dev/stderr 2>out; "
           L"\"$BW_TEST_PROBE\" --echo-stdin <alias.err",
           0, "first\n", "second\n");
    expect("双流、追加、读写及强制覆盖别名",
           L"{ echo one; echo two >&2; } &>/dev/stderr; "
           L"{ echo three; echo four >&2; } &>>/dev/stdout; "
           L"echo five >>/dev/stderr; echo six 1<>/dev/stdout; echo seven >|/dev/stdout",
           0, "three\nfour\nsix\nseven\n", "one\ntwo\nfive\n");
    expect("noclobber 允许 FD 别名",
           L"set -C; echo out >/dev/stdout; echo err >/dev/stderr",
           0, "out\n", "err\n");
    expect("高位 FD 边界及持久化外部进程标准输出",
           L"exec 63>out; echo high >/dev/fd/63; exec 63>&-; "
           L"exec 3>alias.err; \"$BW_TEST_PROBE\" --write-bytes 3 65 >/dev/fd/3; "
           L"printf B >&3; exec 3>&-; "
           L"\"$BW_TEST_PROBE\" --echo-stdin <out; \"$BW_TEST_PROBE\" --echo-stdin <alias.err",
           0, "high\nAAAB", "");
    expect("已有文件共享偏移和访问模式",
           L"printf abcdefgh >out; exec 3<>out; printf X >&3; printf Y >/dev/fd/3; "
           L"printf Z >>/dev/fd/3; exec 3>&-; \"$BW_TEST_PROBE\" --echo-stdin <out",
           0, "XYZdefgh", "");
    expect("管道 FD 别名及时传递 EOF",
           L"\"$BW_TEST_PROBE\" --write-bytes 4 65 >/dev/stdout | "
           L"\"$BW_TEST_PROBE\" --echo-stdin </dev/stdin >/dev/stdout",
           0, "AAAA", "");

    wchar_t root[MAX_PATH] = {0};
    if (workspace[0] && workspace[1] == L':' && (workspace[2] == L'\\' || workspace[2] == L'/')) {
        root[0] = workspace[0];
        root[1] = L':';
        root[2] = L'\\';
        root[3] = 0;
    } else if ((workspace[0] == L'\\' || workspace[0] == L'/') &&
               (workspace[1] == L'\\' || workspace[1] == L'/')) {
        const wchar_t *p = workspace + 2;
        while (*p && *p != L'\\' && *p != L'/') ++p;
        if (*p) ++p;
        while (*p && *p != L'\\' && *p != L'/') ++p;
        size_t rlen = (size_t)(p - workspace);
        if (rlen + 2 >= COUNT(root)) { report("取得工作区根", 0); return; }
        memcpy(root, workspace, rlen * sizeof(wchar_t));
        root[rlen] = L'\\';
        root[rlen + 1] = 0;
    } else {
        report("取得工作区根", 0);
        return;
    }
    const struct { const wchar_t *path; const char *text; } invalid[] = {
        {L"/dev/fd/3", "/dev/fd/3"},
        {L"/dev/fd/63", "/dev/fd/63"},
        {L"/dev/fd/64", "/dev/fd/64"},
        {L"/dev/fd/9999999999999999999999999", "/dev/fd/9999999999999999999999999"},
        {L"/dev/stdout", "/dev/stdout"}
    };
    for (size_t i = 0; i < COUNT(invalid); ++i) {
        wchar_t script[256], disk_path[MAX_PATH];
        char expected[256];
        int ok = swprintf(disk_path, COUNT(disk_path), L"%ls%ls", root, invalid[i].path + 1) > 0;
        for (wchar_t *p = disk_path; ok && *p; ++p) if (*p == L'/') *p = L'\\';
        DWORD before = ok ? GetFileAttributesW(disk_path) : INVALID_FILE_ATTRIBUTES;
        /* 使用只读重定向验证 EBADF，避免回归时污染真实盘符或共享根。 */
        ok = ok && swprintf(script, COUNT(script),
                          L"exec 3>&- 63>&-; : 1>&- <%ls", invalid[i].path) > 0 &&
            snprintf(expected, COUNT(expected), "%s: %s\n", invalid[i].text, strerror(EBADF)) > 0;
        if (ok) {
            expect("关闭或越界 FD 返回 EBADF", script, 1, "", expected);
            report("无 FD 别名磁盘文件创建", GetFileAttributesW(disk_path) == before);
        }
        else report("构造 EBADF 测试", 0);
    }
    char diagnostic[256];
    snprintf(diagnostic, COUNT(diagnostic), "/dev/fd/3: %s\n", strerror(EBADF));
    Result r = {0};
    int ok = run_shell(L"exec 3>&-; echo BAD >out 2>alias.err >/dev/fd/3; "
                       L"test $? -ne 0 || exit 42; echo restored; echo restored-err >&2",
                       5000, &r) && r.status == 0 &&
             same(&r.out, "restored\n") && same(&r.err, "restored-err\n");
    Bytes contents = {0};
    ok = ok && read_bytes(L"out", &contents) && same(&contents, "") &&
         read_bytes(L"alias.err", &contents) && same(&contents, diagnostic);
    report("失败诊断进入当前 FD 2，随后恢复标准流", ok);

    /* 只读比较卷根实际路径，近似拼写无需在宿主卷根创建测试文件。 */
    const wchar_t *near_misses[] = {
        L"/DEV/STDERR", L"/dev/stderr/", L"/dev/fd/+1", L"/dev/fd/-1",
        L"/dev/fd/", L"/dev/fd/1/x", L"/dev/fd/999999999999999999999x"
    };
    for (size_t i = 0; i < COUNT(near_misses); ++i) {
        wchar_t script[MAX_PATH + 128];
        Result ordinary = {0};
        ok = swprintf(script, COUNT(script), L": <%ls", near_misses[i]) > 0 &&
             run_shell(script, 5000, &r) &&
             swprintf(script, COUNT(script), L": <'%ls%ls'", root, near_misses[i] + 1) > 0 &&
             run_shell(script, 5000, &ordinary) && r.status == ordinary.status &&
             r.out.length == 0 && ordinary.out.length == 0;
        const char *first = strstr(r.err.bytes, ": ");
        const char *second = strstr(ordinary.err.bytes, ": ");
        ok = ok && ((first && second && !strcmp(first, second)) ||
                    (!r.err.length && !ordinary.err.length));
        report("近似别名按普通路径打开", ok);
    }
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

static HANDLE process_from_pid(const char *text)
{
    char *end;
    unsigned long pid = strtoul(text, &end, 10);
    if (!pid || strcmp(end, "\n")) return NULL;
    return OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
}

static void stop_probe(HANDLE h)
{
    if (h && WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
        TerminateProcess(h, 1);
        report("launch cleanup", WaitForSingleObject(h, 3000) == WAIT_OBJECT_0);
    }
    close_handle(h);
}

static HANDLE launch_probe(const wchar_t *options, const wchar_t *args, DWORD expected)
{
    wchar_t cmd[2048];
    HANDLE reader = NULL, writer = NULL, child = NULL;
    DWORD status = 0, available = 0, got = 0;
    char line[256] = {0};
    int ok = swprintf(cmd, COUNT(cmd), L"bash --launch %ls -- \"%ls\" %ls",
                      options, probe_path, args) > 0 && CreatePipe(&reader, &writer, NULL, 0);
    HANDLE shell = ok ? start_shell_input(NULL, NULL, NULL, cmd, writer) : NULL;
    close_handle(writer);
    ok = shell && wait_shell(shell, 4000, &status) && status == expected;
    close_handle(shell);
    if (reader && PeekNamedPipe(reader, NULL, 0, NULL, &available, NULL) && available &&
        ReadFile(reader, line, sizeof(line)-1, &got, NULL) && !expected)
        child = process_from_pid(line);
    /* The child is still running. No inherited writer may keep capture open. */
    int eof = reader && !PeekNamedPipe(reader, NULL, 0, NULL, NULL, NULL) &&
              GetLastError() == ERROR_BROKEN_PIPE;
    report("launch status, PID/diagnostic and pipe EOF", ok && got && eof &&
           (expected || child || !wcsncmp(args, L"--spawn-grandchild", 18)));
    close_handle(reader);
    return child;
}

static HANDLE wait_pid_file(const wchar_t *name, int *already_exited)
{
    Bytes bytes;
    for (int i = 0; i < 400; ++i) {
        if (read_bytes(name, &bytes) && bytes.length && bytes.bytes[bytes.length-1] == '\n') {
            SetLastError(ERROR_SUCCESS);
            HANDLE h = process_from_pid(bytes.bytes);
            if (already_exited && !h && GetLastError() == ERROR_INVALID_PARAMETER)
                *already_exited = 1;
            return h;
        }
        Sleep(10);
    }
    return NULL;
}

static void test_launch(void)
{
    HANDLE child = launch_probe(L"", L"--sleep-ms 15000", 0);
    report("launch survives shell", child && WaitForSingleObject(child, 100) == WAIT_TIMEOUT);
    stop_probe(child);

    child = launch_probe(L"", L"--spawn-grandchild-and-exit 15000 launch.pid", 0);
    HANDLE grand = wait_pid_file(L"launch.pid", NULL);
    report("launch survives launcher", (!child || WaitForSingleObject(child, 3000) == WAIT_OBJECT_0) &&
           grand && WaitForSingleObject(grand, 100) == WAIT_TIMEOUT);
    stop_probe(child);
    stop_probe(grand);
    wchar_t path[MAX_PATH];
    if (path_for(path, L"launch.pid")) DeleteFileW(path);

    if (!path_for(path, L"launch dir") || !CreateDirectoryW(path, NULL)) {
        report("launch directory", 0);
        return;
    }
    child = launch_probe(L"--cwd=\"launch dir\" --log probe.log",
                         L"--launch-report \"中文 arg\" --log -c", 0);
    Bytes bytes;
    int logged = 0;
    char cwd[MAX_PATH * 4];
    int converted = WideCharToMultiByte(CP_UTF8, 0, path, -1, cwd, sizeof(cwd), NULL, NULL);
    for (int i = 0; child && i < 300; ++i) {
        if (read_bytes(L"launch dir\\probe.log", &bytes) && strstr(bytes.bytes, "launch-stderr")) {
            logged = converted && strstr(bytes.bytes, cwd) && strstr(bytes.bytes, "ARG_TEXT[0]=中文 arg\n") &&
                     strstr(bytes.bytes, "ARG_TEXT[1]=--log\n") && strstr(bytes.bytes, "ARG_TEXT[2]=-c\n");
            break;
        }
        Sleep(10);
    }
    report("launch cwd, log, argv", logged);
    stop_probe(child);
    wchar_t log[MAX_PATH];
    if (path_for(log, L"launch dir\\probe.log")) DeleteFileW(log);
    RemoveDirectoryW(path);
    stop_probe(launch_probe(L"-- missing-launch-command-381", L"", 127));
    stop_probe(launch_probe(L"-i", L"", 2));

    HANDLE outer = start_shell(L"BASH=$BW_TEST_BASH; \"$BASH\" --launch -- \"$BW_TEST_PROBE\" --sleep-ms 30000; "
                               L"\"$BW_TEST_PROBE\" --sleep-ms 15000", NULL);
    /* The outer shell may close its per-command job before we open the PID. */
    int exited = 0;
    child = outer ? wait_pid_file(L"stdout.bin", &exited) : NULL;
    int killed = outer && TerminateProcess(outer, 1);
    report("outer job owns nested launch", killed && WaitForSingleObject(outer, 3000) == WAIT_OBJECT_0 &&
           (exited || (child && WaitForSingleObject(child, 3000) == WAIT_OBJECT_0)));
    stop_probe(child);
    close_handle(outer);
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

static int sp_write(const wchar_t *name, const char *data)
{
    wchar_t path[MAX_PATH];
    if (!path_for(path, name)) return 0;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD wrote = 0, n = (DWORD)strlen(data);
    int ok = f != INVALID_HANDLE_VALUE && WriteFile(f, data, n, &wrote, NULL) && wrote == n;
    close_handle(f);
    return ok;
}

static int sp_copy(const wchar_t *name, const wchar_t *source)
{
    wchar_t path[MAX_PATH];
    return path_for(path, name) && CopyFileW(source, path, FALSE);
}

static int sp_dir(const wchar_t *name)
{
    wchar_t path[MAX_PATH];
    return path_for(path, name) && CreateDirectoryW(path, NULL);
}

static void expect_failure(const char *name, const wchar_t *script, DWORD status, const char *diagnostic)
{
    Result r = {0};
    int ok = run_shell(script, 5000, &r) && r.status == status && !r.out.length &&
        r.err.length && (!diagnostic || strstr(r.err.bytes, diagnostic));
    if (!ok) show_result(name, &r);
    report(name, ok);
}

static void test_shebang_pathext(void)
{
    const char batch[] = "@echo off\r\necho BATCH\r\n";
    int ok = sp_dir(L"sp-a") && sp_dir(L"sp-b") && sp_dir(L"dir.v1") &&
        sp_dir(L"sp-directory") && sp_dir(L"sp (x86)") &&
        sp_write(L"sp-a\\foo", "#!/bin/sh\necho SHIM\n") &&
        sp_write(L"sp-a\\first", "#!/bin/sh\necho FIRST\n") && sp_copy(L"sp-b\\first.exe", probe_path) &&
        sp_write(L"sp-a\\foo.cmd", batch) && sp_copy(L"sp-a\\foo.exe", probe_path) &&
        sp_write(L"sp-a\\bad", "plain") && sp_write(L"sp-a\\bad.cmd", batch) &&
        sp_write(L"sp-a\\plain.sh", "plain") && sp_write(L"sp-a\\plain.js", "plain") &&
        sp_write(L"sp-a\\good.sh", "#!/bin/sh\necho CUSTOM\n") &&
        sp_copy(L"sp-b\\foo.exe", probe_path) && sp_copy(L"sp-b\\onlyexe.exe", probe_path) &&
        sp_write(L"sp-a\\foo.sh.cmd", batch) && sp_write(L"sp-a\\absent.exe.cmd", batch) &&
        sp_write(L"sp-a\\.hook.cmd", batch) && sp_write(L"sp-a\\tail..cmd", batch) &&
        sp_write(L"sp-directory.cmd", batch) && sp_write(L"dir.v1\\foo.cmd", batch) &&
        sp_copy(L"sp-a\\bash.exe", probe_path) && sp_copy(L"sp-a\\probe.exe", probe_path) &&
        sp_copy(L"sp-a\\runner.exe", bash_path) && sp_copy(L"sp-probe.exe", probe_path) &&
        sp_write(L"sp (x86)\\ok.cmd", "@echo off\r\n\"%BW_TEST_PROBE%\" --dump-args %*\r\n");
    if (!report("PATHEXT 测试夹具", ok)) return;

    expect("同目录优先 CMD 且查询一致",
           L"PATH=sp-a; PATHEXT='.CMD;.EXE'; p=$(type -P foo); "
           L"test \"$p\" = \"$(type -P ./sp-a/foo.CMD)\" || exit 41; "
           L"test \"$(command -v foo)\" = \"$p\" || exit 42; foo",
           0, "BATCH\r\n", "");
    expect("调换 PATHEXT 优先 EXE", L"PATH=sp-a; PATHEXT='.EXE;.CMD'; foo --exit-code 43", 43, "", "");
    expect("前一目录脚本优先于后一目录 EXE",
           L"PATH='sp-a;sp-b'; PATHEXT=.EXE; first", 0, "FIRST\n", "");
    expect("空 PATHEXT 保留裸脚本", L"PATH=sp-a; PATHEXT=''; foo", 0, "SHIM\n", "");
    expect("显式无后缀路径优先精确文件",
           L"PATHEXT='.CMD;.EXE'; ./sp-a/foo", 0, "SHIM\n", "");
    expect("显式缺失允许补后缀",
           L"PATHEXT=.EXE; ./sp-b/onlyexe --exit-code 44", 44, "", "");
    expect("父目录中的点不影响后缀探测",
           L"PATHEXT=.CMD; ./dir.v1/foo", 0, "BATCH\r\n", "");
    expect("无效 PATHEXT 项、空白和重复项",
           L"PATH=sp-a; PATHEXT=$' EXE; .x/y; .x:y; .x*; .x y; .; .CMD \t;.cmd;.EXE'; foo",
           0, "BATCH\r\n", "");
    expect("未设置 PATHEXT 使用默认顺序",
           L"PATH=sp-a; unset PATHEXT; foo --exit-code 45", 45, "", "");
    expect("自定义后缀有效 shebang",
           L"PATH=sp-a; PATHEXT=.SH; good", 0, "CUSTOM\n", "");
    expect_failure("自定义后缀不会赋予普通文件执行能力",
                   L"PATH=sp-a; PATHEXT='.SH;.JS'; plain", 126, NULL);
    expect_failure("空 PATHEXT 禁止补后缀", L"PATH=sp-b; PATHEXT=''; onlyexe", 127, NULL);
    expect_failure("已有不可执行文件禁止回退", L"PATHEXT=.CMD; ./sp-a/bad", 126, NULL);
    expect_failure("已有目录禁止回退", L"PATHEXT=.CMD; ./sp-directory", 126, NULL);
    expect_failure("显式扩展名禁止追加后缀", L"PATHEXT=.CMD; ./sp-a/foo.sh", 127, NULL);
    expect_failure("裸名扩展名禁止追加后缀", L"PATH=sp-a; PATHEXT=.CMD; absent.exe", 127, NULL);
    expect_failure("点开头文件禁止追加后缀", L"PATH=sp-a; PATHEXT=.CMD; .hook", 127, NULL);
    expect_failure("尾点文件禁止追加后缀", L"PATH=sp-a; PATHEXT=.CMD; tail.", 127, NULL);

    expect_failure("无效异盘相对 PATH 目录不掩盖缺失命令 127",
                   L"PATH='Z:relative;sp-a'; nonexistent_cmd_xyz", 127, NULL);

    wchar_t *saved_ext = NULL;
    if (report("保存宿主 PATHEXT", save_env(L"PATHEXT", &saved_ext))) {
        ok = (!saved_ext || SetEnvironmentVariableW(L"PATHEXT", NULL)) &&
            SetEnvironmentVariableW(L"PathExt", L".CMD");
        if (report("设置混合大小写 PathExt", ok))
            expect("宿主 PATHEXT 规范化", L"PATH=sp-a; echo \"$PATHEXT|${PathExt-unset}\"; foo",
                   0, ".CMD|unset\nBATCH\r\n", "");
        SetEnvironmentVariableW(L"PATHEXT", NULL);
        SetEnvironmentVariableW(L"PATHEXT", saved_ext);
        free(saved_ext);
    }

    const char *headers[] = {
        "#!/bin/sh", "#!/usr/bin/sh", "#!/bin/bash", "#!/usr/bin/bash",
        "#!/bin/bash -e", "#!/usr/bin/env sh", "#!/usr/bin/env bash",
        "#!/bin/env sh", "#!/bin/env bash", "#!/usr/bin/env runner", "#!/bin/sh\r"
    };
    for (size_t i = 0; i < COUNT(headers); ++i) {
        char data[512];
        int len = snprintf(data, sizeof(data),
            "%s\n[ \"$0\" = \"$EXPECTED\" ] || exit 41\nprintf '<%%s>\\n' \"$@\"\n", headers[i]);
        if (!report("创建 shebang 脚本", len > 0 && (size_t)len < sizeof(data) && sp_write(L"sp-script", data))) continue;
        expect("真实解释器 argv 与脚本绝对路径",
               L"PATH=sp-a; PATHEXT=.EXE; export EXPECTED=\"$(type -P ./sp-script)\"; "
               L"./sp-script '' 'a b' 'c\"d'",
               0, "<>\n<a b>\n<c\"d>\n", "");
    }
    if (report("shell 可选参数夹具", sp_write(L"sp-script", "#!/bin/bash -e\nfalse\necho BAD\n")))
        expect("shebang -e 生效", L"PATH=sp-a; ./sp-script", 1, "", "");
    if (report("命令级环境覆盖夹具", sp_write(L"sp-script", "#!/usr/bin/env runner\nprintf '<%s>\\n' \"$@\"\n")))
        expect("env 解释器沿用命令级 PATH 和 PATHEXT",
               L"unset PATH; PATHEXT=''; PATH=sp-a PATHEXT=.EXE ./sp-script 'a b'",
               0, "<a b>\n", "");
    ok = sp_write(L"sp-script", "#!/usr/bin/env bash\necho SELF\n");
    if (report("self 分派测试夹具", ok)) {
        expect("空 PATH 仍能运行 self", L"PATH=''; ./sp-script", 0, "SELF\n", "");
        expect("未设置 PATH 仍能运行 self", L"unset PATH; ./sp-script", 0, "SELF\n", "");
        expect("command -p self", L"unset PATH; command -p ./sp-script", 0, "SELF\n", "");
    }
    if (report("普通 shebang 探针夹具", sp_write(L"sp-script", "#!probe --dump-args\n"))) {
        Result r = {0};
        ok = run_shell(L"PATH=sp-a; PATHEXT=.EXE; ./sp-script '' 'a b' 'c\"d'", 5000, &r) &&
            r.status == 0 && !r.err.length && strstr(r.out.bytes, "ARGC=4\n") &&
            strstr(r.out.bytes, "sp-script\n") &&
            strstr(r.out.bytes, "ARG[1]=\nARG_TEXT[1]=\nARG[2]=612062\nARG_TEXT[2]=a b\n"
                                "ARG[3]=632264\nARG_TEXT[3]=c\\\"d\n");
        if (!ok) show_result("普通 shebang argv", &r);
        report("普通 shebang 保留单个可选参数及 argv", ok);
    }
    if (report("env probe 测试夹具", sp_write(L"sp-script", "#!/usr/bin/env probe\n"))) {
        expect_failure("env probe 原生退出状态", L"PATH=sp-a; PATHEXT=.EXE; ./sp-script", 1, "探针错误");
        expect_failure("command -p 使用默认 PATH", L"PATH=sp-a; PATHEXT=.EXE; command -p ./sp-script", 126, "interpreter not found");
        expect_failure("unset PATH 无法查找 env probe", L"unset PATH; ./sp-script", 126, "interpreter not found");
        expect_failure("PATH 空不搜索 sp-a", L"PATH=''; ./sp-script", 126, "interpreter not found");
    }
    if (report("空 PATH 原生查找夹具", sp_write(L"sp-script", "#!/usr/bin/env sp-probe\n")))
        expect_failure("空 PATH 搜索当前目录", L"PATH=''; PATHEXT=.EXE; ./sp-script", 1, "探针错误");

    const char *invalid[] = {
        "#!/usr/bin/env bash -e\n", "#!/usr/bin/env -S\n", "#!/usr/bin/env --\n",
        "#!/usr/bin/env FOO=1\n", "#!/usr/bin/env\n", "#!/bin/env ./bash\n",
        "#!/usr/bin/env 'bash'\n", "#!/usr/bin/env a\\b\n"
    };
    for (size_t i = 0; i < COUNT(invalid); ++i)
        if (report("创建无效 env shebang", sp_write(L"sp-script", invalid[i])))
            expect_failure("env 仅允许单个程序名", L"PATH=sp-a; ./sp-script", 126, "only supports a single program name");
    if (report("缺失解释器夹具", sp_write(L"sp-script", "#!/usr/bin/env nonexistent_xyz\n")))
        expect_failure("缺失 env 解释器", L"PATH=sp-a; ./sp-script", 126, "nonexistent_xyz");
    if (report("循环解释器夹具", sp_write(L"sp-script", "#!./sp-script\n")))
        expect_failure("shebang 循环", L"./sp-script", 126, "recursion limit");
    if (report("BOM 前置 shebang 夹具", sp_write(L"sp-script", "\xef\xbb\xbf#!/bin/bash\necho BOMOK\n")))
        expect_failure("BOM 前置不识别为 shebang", L"PATH=sp-a; ./sp-script", 126, NULL);
    ok = sp_write(L"sp-link7", "#!/bin/bash\necho LIMIT\n") &&
        sp_write(L"sp-link8", "#!./sp-link0\n");
    for (int i = 0; i < 7 && ok; ++i) {
        wchar_t name[32];
        char data[32];
        ok = swprintf(name, COUNT(name), L"sp-link%d", i) > 0 &&
            snprintf(data, sizeof(data), "#!./sp-link%d\n", i + 1) > 0 &&
            sp_write(name, data);
    }
    if (report("递归深度夹具", ok)) {
        expect("允许八次解释器转换", L"./sp-link0", 0, "LIMIT\n", "");
        expect_failure("拒绝第九次解释器转换", L"./sp-link8", 126, "recursion limit");
    }
    if (report("退出 127 夹具", sp_write(L"sp-script", "#!/bin/bash\nexit 127\n")))
        expect("子进程退出 127 保留", L"./sp-script", 127, "", "");
    if (report("无尾 LF 夹具", sp_write(L"sp-script", "#!/bin/bash")))
        expect("无尾 LF shebang", L"./sp-script", 0, "", "");
    char boundary[4100];
    memset(boundary, ' ', sizeof(boundary));
    memcpy(boundary, "#!/bin/sh", 9);
    boundary[4096] = 0;
    if (report("4096 字节 EOF 夹具", sp_write(L"sp-script", boundary)))
        expect("4096 字节 EOF shebang", L"./sp-script", 0, "", "");
    boundary[4095] = '\n';
    boundary[4096] = '#';
    boundary[4097] = 0;
    if (report("4096 字节 LF 夹具", sp_write(L"sp-script", boundary)))
        expect("LF 位于首 4096 字节", L"./sp-script", 0, "", "");
    boundary[4095] = boundary[4096] = ' ';
    if (report("4097 字节超长夹具", sp_write(L"sp-script", boundary) && sp_write(L"sp-script.cmd", batch)))
        expect_failure("4097 字节首行拒绝截断及回退", L"PATHEXT=.CMD; ./sp-script", 126, NULL);

    if (report("批处理无回退夹具",
               sp_write(L"sp-a\\foo", "#!/bin/sh\necho SHIM >sp-shim-ran\n") &&
               sp_write(L"sp-a\\foo.cmd", "@echo off\r\necho BATCH>sp-batch-ran\r\n"))) {
        expect_failure("拒绝字面双引号", L"PATH=sp-a; PATHEXT=.CMD; foo 'a\"b'", 126, "unsafe for cmd.exe");
        expect_failure("拒绝字面百分号", L"PATH=sp-a; PATHEXT=.CMD; foo '%OS%'", 126, "unsafe for cmd.exe");
        wchar_t marker[MAX_PATH];
        report("批处理拒绝后无入口执行",
               path_for(marker, L"sp-shim-ran") && GetFileAttributesW(marker) == INVALID_FILE_ATTRIBUTES &&
               path_for(marker, L"sp-batch-ran") && GetFileAttributesW(marker) == INVALID_FILE_ATTRIBUTES);
    }
    expect("批处理允许参数与括号路径",
           L"'./sp (x86)/ok.cmd' '' 'a b' '中文' $'a\\tb'", 0,
           "ARGC=4\nARG[0]=\nARG_TEXT[0]=\nARG[1]=612062\nARG_TEXT[1]=a b\n"
           "ARG[2]=e4b8ade69687\nARG_TEXT[2]=\xe4\xb8\xad\xe6\x96\x87\n"
           "ARG[3]=610962\nARG_TEXT[3]=a\\tb\n", "");
}

/* 由独立的 Win32 测试进程打开 Shell 写入的路径，核对文件身份及内容。 */
static void expect_temp_path(const char *name, const wchar_t *script,
                             const wchar_t *parent, const wchar_t *prefix)
{
    Result r = {0};
    wchar_t printed[1024] = {0}, absolute[1024] = {0}, expected[1024] = {0};
    int ok = run_shell(script, 5000, &r) && r.status == 0 && !r.err.length &&
        r.out.length > 1 && r.out.bytes[r.out.length - 1] == '\n' &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, r.out.bytes,
                            (int)r.out.length - 1, printed, (int)COUNT(printed) - 1) > 0;
    if (ok) {
        if (parent) {
            size_t n = wcslen(parent);
            ok = swprintf(expected, COUNT(expected), L"%ls%ls%ls", parent,
                          n && parent[n - 1] == L'\\' ? L"" : L"\\", prefix) > 0 &&
                swprintf(absolute, COUNT(absolute), L"%ls", printed) > 0;
        } else {
            ok = swprintf(expected, COUNT(expected), L"%ls", prefix) > 0 &&
                swprintf(absolute, COUNT(absolute), L"%ls\\%ls", workspace, printed) > 0;
        }
    }
    size_t n = wcslen(expected);
    Bytes file = {0};
    ok = ok && !wcsncmp(printed, expected, n) && wcslen(printed) > n &&
        !wcspbrk(printed + n, L"\\/\r\n") &&
        read_path_bytes(absolute, &file) && same(&file, "payload");
    if (absolute[0]) DeleteFileW(absolute);
    if (!ok) show_result(name, &r);
    report(name, ok);
}

static void test_tmpdir(void)
{
    const wchar_t *names[] = {L"TMPDIR", L"TEMP", L"TMP"};
    wchar_t *saved[COUNT(names)] = {0};
    size_t saved_count = 0;
    for (; saved_count < COUNT(names); ++saved_count)
        if (!save_env(names[saved_count], &saved[saved_count])) break;

    wchar_t explicit_dir[MAX_PATH], temp[MAX_PATH], tmp[MAX_PATH], unicode[MAX_PATH], missing[MAX_PATH];
    int ok = saved_count == COUNT(names) &&
        path_for(explicit_dir, L"pe-tmpdir") && CreateDirectoryW(explicit_dir, NULL) &&
        path_for(temp, L"pe-temp") && CreateDirectoryW(temp, NULL) &&
        path_for(tmp, L"pe-tmp") && CreateDirectoryW(tmp, NULL) &&
        path_for(unicode, L"pe-中文 空格") && CreateDirectoryW(unicode, NULL) &&
        path_for(missing, L"pe-missing") &&
        (!saved[0] || SetEnvironmentVariableW(L"TMPDIR", NULL)) &&
        SetEnvironmentVariableW(L"TmpDir", explicit_dir) &&
        SetEnvironmentVariableW(L"TEMP", temp) && SetEnvironmentVariableW(L"TMP", tmp);
    const wchar_t *create = L"p=$(\"$BW_TEST_TOOLS\" mktemp) || exit 41; "
                            L"test -f \"$p\" || exit 43; "
                            L"printf payload >\"$p\" || exit 42; printf '%s\\n' \"$p\"";
    if (report("mktemp 独立临时目录测试环境", ok)) {
        expect_temp_path("混合大小写 TmpDir 优先于 TEMP 和 TMP", create, explicit_dir, L"tmp.");
        wchar_t expected_wide[MAX_PATH + 32];
        char expected[4 * MAX_PATH + 128];
        ok = swprintf(expected_wide, COUNT(expected_wide), L"ENV:TMPDIR=%ls\n", explicit_dir) > 0 &&
            WideCharToMultiByte(CP_UTF8, 0, expected_wide, -1, expected, (int)COUNT(expected), NULL, NULL) > 0;
        if (ok) expect("原生子进程继承 TMPDIR",
                       L"\"$BW_TEST_PROBE\" --dump-env TMPDIR", 0, expected, "");
        else report("构造 TMPDIR 继承断言", 0);
        expect_temp_path("mktemp -p 优先于 TMPDIR",
                         L"p=$(\"$BW_TEST_TOOLS\" mktemp -p \"$TEMP\") || exit 41; "
                         L"test -f \"$p\" || exit 43; "
                         L"printf payload >\"$p\" || exit 42; printf '%s\\n' \"$p\"", temp, L"tmp.");
        expect_temp_path("相对模板在工作目录创建",
                         L"p=$(\"$BW_TEST_TOOLS\" mktemp pe-relative.XXXXXX) || exit 41; "
                         L"test -f \"$p\" || exit 43; "
                         L"printf payload >\"$p\" || exit 42; printf '%s\\n' \"$p\"", NULL, L"pe-relative.");
        expect_temp_path("相对 TMPDIR 解析为绝对路径创建",
                         L"export TMPDIR='.'; p=$(\"$BW_TEST_TOOLS\" mktemp) || exit 41; "
                         L"test -f \"$p\" || exit 43; "
                         L"printf payload >\"$p\" || exit 42; printf '%s\\n' \"$p\"", workspace, L"tmp.");
        expect_temp_path("空 TMPDIR 回退 GetTempPathW 的 TMP",
                         L"export TMPDIR=''; p=$(\"$BW_TEST_TOOLS\" mktemp) || exit 41; "
                         L"test -f \"$p\" || exit 43; "
                         L"printf payload >\"$p\" || exit 42; printf '%s\\n' \"$p\"", tmp, L"tmp.");
        if (report("仅保留 TMP", SetEnvironmentVariableW(L"TMPDIR", NULL) &&
                                 SetEnvironmentVariableW(L"TEMP", NULL))) {
            expect_temp_path("仅 TMP 时成功创建", create, tmp, L"tmp.");
        }
        if (report("设置 Unicode TMPDIR", SetEnvironmentVariableW(L"TMPDIR", unicode))) {
            expect_temp_path("Unicode 临时目录及 -t",
                             L"p=$(\"$BW_TEST_TOOLS\" mktemp -t test.XXXXXX) || exit 41; "
                             L"test -f \"$p\" || exit 43; "
                             L"printf payload >\"$p\" || exit 42; printf '%s\\n' \"$p\"", unicode, L"test.");
        }
        if (report("设置不存在的 TMPDIR", SetEnvironmentVariableW(L"TMPDIR", missing))) {
            Result r = {0};
            ok = run_shell(L"\"$BW_TEST_TOOLS\" mktemp", 5000, &r) &&
                r.status != 0 && !r.out.length && r.err.length > 0;
            if (!ok) show_result("无效 TMPDIR", &r);
            report("无效 TMPDIR 创建失败", ok);
            expect("无效 TMPDIR -q 静默失败", L"\"$BW_TEST_TOOLS\" mktemp -q", 1, "", "");
            report("没有创建不存在的 TMPDIR", GetFileAttributesW(missing) == INVALID_FILE_ATTRIBUTES);
        }
    }
    for (size_t i = 0; i < saved_count; ++i) {
        SetEnvironmentVariableW(names[i], saved[i]);
        free(saved[i]);
    }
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
        (!saved[1] || SetEnvironmentVariableW(names[1], NULL)) &&
        SetEnvironmentVariableW(L"RawBash_Tools_Dir", tools) &&
        SetEnvironmentVariableW(L"PATH", path);
    if (report("bwtools 工具优先级测试环境", ok)) {
        report("Windows default before-system32", expect_tool_paths(NULL, tools));
        report("mixed case tools mode", SetEnvironmentVariableW(L"RawBash_Tools_Precedence", L"off") &&
               expect_tool_paths(NULL, sysdir));
        report("System32 override preserves PATH",
               SetEnvironmentVariableW(names[1], sysdir) &&
               expect_tool_paths(L"--tools-first", sysdir) &&
               SetEnvironmentVariableW(names[1], tools));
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
    int ok = SetEnvironmentVariableW(L"BW_TEST_BASH", bash_path) &&
             SetEnvironmentVariableW(L"BW_TEST_PROBE", probe_path) &&
             SetEnvironmentVariableW(L"BW_TEST_TOOLS", bwtools_path) &&
             SetEnvironmentVariableW(L"HOME", workspace) &&
             SetEnvironmentVariableW(L"PS1", L"test> ");
    if (!ok) RemoveDirectoryW(workspace);
    return ok;
}

static void cleanup(void)
{
    const wchar_t *names[] = {L"stdout.bin", L"stderr.bin", L"out", L"ok.cmd",
                              L"cmd-ran", L"grandchild.pid", L".bash_history", L"alias.err",
                              L"sp-a\\foo", L"sp-a\\foo.exe", L"sp-a\\foo.cmd",
                              L"sp-a\\first", L"sp-b\\first.exe", L"sp-b\\foo.exe", L"sp-b\\onlyexe.exe",
                              L"sp-a\\bad", L"sp-a\\bad.cmd", L"sp-a\\plain.sh", L"sp-a\\plain.js",
                              L"sp-a\\good.sh", L"sp-a\\foo.sh.cmd", L"sp-a\\absent.exe.cmd",
                              L"sp-a\\.hook.cmd", L"sp-a\\tail..cmd", L"sp-directory.cmd",
                              L"dir.v1\\foo.cmd", L"sp-a\\bash.exe", L"sp-a\\probe.exe",
                              L"sp-a\\runner.exe", L"sp-probe.exe", L"sp (x86)\\ok.cmd",
                              L"sp-script", L"sp-script.cmd", L"sp-shim-ran", L"sp-batch-ran",
                              L"sp-link0", L"sp-link1", L"sp-link2", L"sp-link3", L"sp-link4",
                              L"sp-link5", L"sp-link6", L"sp-link7", L"sp-link8"};
    for (size_t i = 0; i < COUNT(names); ++i) {
        wchar_t path[MAX_PATH];
        if (path_for(path, names[i])) DeleteFileW(path);
    }
    const wchar_t *sp_dirs[] = {L"sp-a", L"sp-b", L"dir.v1", L"sp-directory", L"sp (x86)"};
    for (size_t i = 0; i < COUNT(sp_dirs); ++i) {
        wchar_t path[MAX_PATH];
        if (path_for(path, sp_dirs[i])) RemoveDirectoryW(path);
    }
    /* mktemp 名称随机，清理本测试专属目录及相对模板产生的文件。 */
    const wchar_t *dirs[] = {L"pe-tmpdir", L"pe-temp", L"pe-tmp", L"pe-中文 空格", L"pe-missing"};
    for (size_t i = 0; i <= COUNT(dirs); ++i) {
        wchar_t dir[MAX_PATH], pattern[MAX_PATH], file[MAX_PATH];
        if (i < COUNT(dirs)) {
            if (!path_for(dir, dirs[i])) continue;
        } else wcscpy(dir, workspace);
        if (swprintf(pattern, COUNT(pattern), L"%ls\\%ls", dir,
                     i < COUNT(dirs) ? L"*" : L"pe-relative.*") <= 0) continue;
        WIN32_FIND_DATAW item;
        HANDLE search = FindFirstFileW(pattern, &item);
        if (search != INVALID_HANDLE_VALUE) {
            do {
                if (!(item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                    swprintf(file, COUNT(file), L"%ls\\%ls", dir, item.cFileName) > 0)
                    DeleteFileW(file);
            } while (FindNextFileW(search, &item));
            FindClose(search);
        }
        if (i < COUNT(dirs)) RemoveDirectoryW(dir);
    }
    if (!RemoveDirectoryW(workspace)) report("清理临时目录", win_error("RemoveDirectoryW"));
}

int main(void)
{
    if (!setup()) { win_error("初始化 Win32 端到端测试"); return 1; }
    test_stream_continuation();
    test_argv();
    test_environment();
    test_redirections();
    test_fd_aliases();
    test_batch();
    test_shebang_pathext();
    test_job();
    test_launch();
    test_pipeline();
    test_conpty();
    test_bwtools();
    test_tmpdir();
    test_ntfs_rm_and_procsub();
    cleanup();
    printf("Win32 E2E FAIL=%u\n", failures);
    return failures ? 1 : 0;
}
