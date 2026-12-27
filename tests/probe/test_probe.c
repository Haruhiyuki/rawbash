#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <wchar.h>
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static int fail(const char *message)
{
    fprintf(stderr, "探针错误：%s\n", message);
    return 1;
}

static int parse_number(const char *text, uint64_t limit, uint64_t *value)
{
    uint64_t number = 0;
    if (*text == '\0') {
        return 0;
    }
    for (; *text != '\0'; ++text) {
        if (*text < '0' || *text > '9') {
            return 0;
        }
        uint64_t digit = (uint64_t)(*text - '0');
        if (digit > limit || number > (limit - digit) / 10) {
            return 0;
        }
        number = number * 10 + digit;
    }
    *value = number;
    return 1;
}

static int binary_mode(FILE *stream)
{
#ifdef _WIN32
    return _setmode(_fileno(stream), _O_BINARY) != -1;
#else
    (void)stream;
    return 1;
#endif
}

static void print_escaped(const unsigned char *text)
{
    for (; *text != '\0'; ++text) {
        switch (*text) {
            case '\\': fputs("\\\\", stdout); break;
            case '"': fputs("\\\"", stdout); break;
            case '\n': fputs("\\n", stdout); break;
            case '\r': fputs("\\r", stdout); break;
            case '\t': fputs("\\t", stdout); break;
            default:
                if (*text < 0x20 || *text == 0x7f) {
                    printf("\\x%02x", (unsigned int)*text);
                } else {
                    putchar(*text);
                }
                break;
        }
    }
}

static int dump_args(int argc, char **argv)
{
    printf("ARGC=%d\n", argc);
    for (int i = 0; i < argc; ++i) {
        const unsigned char *arg = (const unsigned char *)argv[i];
        printf("ARG[%d]=", i);
        for (const unsigned char *p = arg; *p != '\0'; ++p) {
            printf("%02x", (unsigned int)*p);
        }
        printf("\nARG_TEXT[%d]=", i);
        print_escaped(arg);
        putchar('\n');
    }
    return 0;
}

#ifdef _WIN32
static char *to_utf8(const wchar_t *text)
{
    int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
                                   NULL, 0, NULL, NULL);
    if (size <= 0) {
        return NULL;
    }
    char *result = malloc((size_t)size);
    if (result != NULL &&
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
                            result, size, NULL, NULL) != size) {
        free(result);
        result = NULL;
    }
    return result;
}

static wchar_t *to_wide(const char *text)
{
    int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1,
                                   NULL, 0);
    if (size <= 0) {
        return NULL;
    }
    wchar_t *result = malloc((size_t)size * sizeof(*result));
    if (result != NULL &&
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1,
                            result, size) != size) {
        free(result);
        result = NULL;
    }
    return result;
}

static int dump_env_one(const char *name)
{
    wchar_t *wide_name = to_wide(name);
    if (wide_name == NULL) {
        return fail("环境变量名转换失败");
    }
    SetLastError(ERROR_SUCCESS);
    DWORD size = GetEnvironmentVariableW(wide_name, NULL, 0);
    DWORD error = GetLastError();
    if (size == 0) {
        free(wide_name);
        if (error == ERROR_ENVVAR_NOT_FOUND) {
            printf("ENV:%s=<UNSET>\n", name);
            return 0;
        }
        if (error == ERROR_SUCCESS) {
            printf("ENV:%s=\n", name);
            return 0;
        }
        return fail("读取环境变量失败");
    }
    wchar_t *value = malloc((size_t)size * sizeof(*value));
    if (value == NULL) {
        free(wide_name);
        return fail("分配环境变量缓冲区失败");
    }
    SetLastError(ERROR_SUCCESS);
    DWORD length = GetEnvironmentVariableW(wide_name, value, size);
    error = GetLastError();
    free(wide_name);
    if (length >= size || (length == 0 && error != ERROR_SUCCESS)) {
        free(value);
        return fail("读取环境变量失败");
    }
    value[length] = L'\0';
    char *utf8 = to_utf8(value);
    free(value);
    if (utf8 == NULL) {
        return fail("环境变量值转换失败");
    }
    printf("ENV:%s=%s\n", name, utf8);
    free(utf8);
    return 0;
}

static char *get_cwd(void)
{
    DWORD size = GetCurrentDirectoryW(0, NULL);
    if (size == 0) {
        return NULL;
    }
    wchar_t *wide = malloc((size_t)size * sizeof(*wide));
    if (wide == NULL) {
        return NULL;
    }
    DWORD length = GetCurrentDirectoryW(size, wide);
    char *result = NULL;
    if (length > 0 && length < size) {
        result = to_utf8(wide);
    }
    free(wide);
    return result;
}
#else
static int dump_env_one(const char *name)
{
    const char *value = getenv(name);
    printf("ENV:%s=%s\n", name, value != NULL ? value : "<UNSET>");
    return 0;
}

static char *get_cwd(void)
{
    size_t size = 256;
    for (;;) {
        char *path = malloc(size);
        if (path == NULL) {
            return NULL;
        }
        if (getcwd(path, size) != NULL) {
            return path;
        }
        int error = errno;
        free(path);
        if (error != ERANGE || size > SIZE_MAX / 2) {
            return NULL;
        }
        size *= 2;
    }
}
#endif

static int dump_cwd(void)
{
    char *cwd = get_cwd();
    if (cwd == NULL) {
        return fail("读取当前工作目录失败");
    }
    printf("CWD=%s\n", cwd);
    free(cwd);
    return 0;
}

static int echo_stdin(void)
{
    unsigned char buffer[8192];
    if (!binary_mode(stdin)) {
        return fail("无法设置二进制输入模式");
    }
    size_t size;
    while ((size = fread(buffer, 1, sizeof(buffer), stdin)) != 0) {
        if (fwrite(buffer, 1, size, stdout) != size) {
            return fail("写入标准输出失败");
        }
    }
    return ferror(stdin) ? fail("读取标准输入失败") : 0;
}

static int write_bytes(uint64_t count, unsigned char byte)
{
    unsigned char buffer[8192];
    memset(buffer, byte, sizeof(buffer));
    while (count != 0) {
        size_t size = count < sizeof(buffer) ? (size_t)count : sizeof(buffer);
        if (fwrite(buffer, 1, size, stdout) != size) {
            return fail("写入标准输出失败");
        }
        count -= size;
    }
    return 0;
}

static int sleep_ms(uint64_t milliseconds)
{
#ifdef _WIN32
    Sleep((DWORD)milliseconds);
#else
    struct timespec delay;
    delay.tv_sec = (time_t)(milliseconds / 1000);
    delay.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
    while (nanosleep(&delay, &delay) != 0) {
        if (errno != EINTR) {
            return fail("休眠失败");
        }
    }
#endif
    return 0;
}

/* 先关闭 PID 文件，再向调用方发布 PID，保证可以立即读取。 */
static int publish_pid(FILE *file, unsigned long pid)
{
    int written = fprintf(file, "%lu\n", pid);
    int closed = fclose(file);
    if (written < 0 || closed != 0) {
        return fail("写入 PID 文件失败");
    }
    if (printf("GRANDCHILD=%lu\n", pid) < 0 || fflush(stdout) != 0) {
        return fail("发布孙进程 PID 失败");
    }
    return 0;
}

#ifdef _WIN32
static int spawn_grandchild(const char *self, const char *milliseconds,
                            const char *pid_file, int exit_now)
{
    (void)self;
    wchar_t *path = to_wide(pid_file);
    wchar_t *delay = to_wide(milliseconds);
    wchar_t *image = malloc(32768 * sizeof(*image));
    if (path == NULL || delay == NULL || image == NULL) {
        free(path);
        free(delay);
        free(image);
        return fail("转换孙进程参数失败");
    }
    DWORD length = GetModuleFileNameW(NULL, image, 32768);
    if (length == 0 || length >= 32768) {
        free(path);
        free(delay);
        free(image);
        return fail("获取探针程序路径失败");
    }

    /* 路径已由 Win32 确定；数字参数仅含 ASCII 十进制数字。 */
    const wchar_t suffix[] = L"\" --sleep-ms ";
    size_t command_size = 1 + (size_t)length + wcslen(suffix) + wcslen(delay) + 1;
    wchar_t *command = malloc(command_size * sizeof(*command));
    if (command == NULL || command_size > 32767) {
        free(command);
        free(path);
        free(delay);
        free(image);
        return fail("孙进程命令行过长或分配失败");
    }
    command[0] = L'"';
    memcpy(command + 1, image, (size_t)length * sizeof(*image));
    size_t offset = 1 + (size_t)length;
    memcpy(command + offset, suffix, wcslen(suffix) * sizeof(*suffix));
    offset += wcslen(suffix);
    memcpy(command + offset, delay, (wcslen(delay) + 1) * sizeof(*delay));
    free(delay);

    FILE *file = _wfopen(path, L"wb");
    free(path);
    if (file == NULL) {
        free(command);
        free(image);
        return fail("打开 PID 文件失败");
    }

    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION process = {0};
    startup.cb = (DWORD)sizeof(startup);
    /* 不创建新 Job，不脱离继承的 Job，也不继承额外句柄。 */
    BOOL started = CreateProcessW(image, command, NULL, NULL, FALSE, 0,
                                  NULL, NULL, &startup, &process);
    free(command);
    free(image);
    if (!started) {
        fclose(file);
        return fail("启动孙进程失败");
    }
    CloseHandle(process.hThread);

    int result = publish_pid(file, (unsigned long)process.dwProcessId);
    if (!result && exit_now) { CloseHandle(process.hProcess); return 0; }
    if (result != 0) {
        TerminateProcess(process.hProcess, 1);
    }
    if (WaitForSingleObject(process.hProcess, INFINITE) != WAIT_OBJECT_0) {
        result = fail("等待孙进程失败");
    } else {
        DWORD code;
        if (!GetExitCodeProcess(process.hProcess, &code) || code != 0) {
            result = fail("孙进程未正常退出");
        }
    }
    CloseHandle(process.hProcess);
    return result;
}
#else
static int spawn_grandchild(const char *self, const char *milliseconds,
                            const char *pid_file, int exit_now)
{
    FILE *file = fopen(pid_file, "wb");
    if (file == NULL) {
        return fail("打开 PID 文件失败");
    }
    pid_t pid = fork();
    if (pid < 0) {
        fclose(file);
        return fail("启动孙进程失败");
    }
    if (pid == 0) {
        close(fileno(file));
        char *const arguments[] = {(char *)self, "--sleep-ms",
                                   (char *)milliseconds, NULL};
        execvp(self, arguments);
        _exit(127);
    }
    int result = publish_pid(file, (unsigned long)pid);
    if (!result && exit_now) return 0;
    if (result != 0) {
        kill(pid, SIGTERM);
    }
    int status;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return fail("孙进程未正常退出");
    }
    return result;
}
#endif

static int run_probe(int argc, char **argv)
{
    if (argc < 2) {
        return fail("缺少探针子命令");
    }
    const char *mode = argv[1];
    uint64_t number;
    uint64_t byte;

    if (strcmp(mode, "--exit-code") == 0 && argc == 3 &&
        parse_number(argv[2], UINT32_MAX, &number)) {
#ifdef _WIN32
        ExitProcess((DWORD)number);
#else
        return (int)(number & 255);
#endif
    }
    if (strcmp(mode, "--early-close") == 0 && argc == 2) {
        fclose(stdout);
        fclose(stdin);
        return 0;
    }
    if (strcmp(mode, "--sleep-ms") == 0 && argc == 3 &&
        parse_number(argv[2], UINT32_MAX - 1, &number)) {
        return sleep_ms(number);
    }

    if (!binary_mode(stdout)) {
        return fail("无法设置二进制输出模式");
    }
    int result;
    if (strcmp(mode, "--launch-report") == 0) {
        if (getchar() != EOF || ferror(stdin) || dump_cwd() || dump_args(argc - 2, argv + 2)) return 1;
        fflush(stdout);
        fprintf(stderr, "launch-stderr\n");
        fflush(stderr);
        return sleep_ms(15000);
    } else if (strcmp(mode, "--dump-args") == 0) {
        result = dump_args(argc - 2, argv + 2);
    } else if (strcmp(mode, "--dump-env") == 0) {
        result = 0;
        for (int i = 2; i < argc && result == 0; ++i) {
            result = dump_env_one(argv[i]);
        }
    } else if (strcmp(mode, "--dump-cwd") == 0 && argc == 2) {
        result = dump_cwd();
    } else if (strcmp(mode, "--echo-stdin") == 0 && argc == 2) {
        result = echo_stdin();
    } else if (strcmp(mode, "--write-bytes") == 0 && argc == 4 &&
               parse_number(argv[2], UINT64_MAX, &number) &&
               parse_number(argv[3], 255, &byte)) {
        result = write_bytes(number, (unsigned char)byte);
    } else if ((strcmp(mode, "--spawn-grandchild") == 0 ||
                strcmp(mode, "--spawn-grandchild-and-exit") == 0) && argc == 4 &&
               parse_number(argv[2], UINT32_MAX - 1, &number)) {
        result = spawn_grandchild(argv[0], argv[2], argv[3], strcmp(mode, "--spawn-grandchild-and-exit") == 0);
    } else {
        return fail("未知子命令或参数无效");
    }
    if (fflush(stdout) != 0 || ferror(stdout)) {
        return fail("刷新标准输出失败");
    }
    return result;
}

#ifdef _WIN32
/* 直接观察 CRT 的宽字符 argv，不重新解析或修改命令行。 */
int wmain(int argc, wchar_t **wargv)
{
    char **argv = calloc((size_t)argc + 1, sizeof(*argv));
    if (argv == NULL) {
        return fail("分配参数缓冲区失败");
    }
    int result = 0;
    for (int i = 0; i < argc; ++i) {
        argv[i] = to_utf8(wargv[i]);
        if (argv[i] == NULL) {
            result = fail("参数转换为 UTF-8 失败");
            break;
        }
    }
    if (result == 0) {
        result = run_probe(argc, argv);
    }
    for (int i = 0; i < argc; ++i) {
        free(argv[i]);
    }
    free(argv);
    return result;
}
#else
int main(int argc, char **argv)
{
    return run_probe(argc, argv);
}
#endif
