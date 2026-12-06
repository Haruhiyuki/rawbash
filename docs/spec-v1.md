# `bash-win` 技术规格书（v1.0 · 冻结基线）

## 1. 目标与兼容基线
- **语言基线**：GNU Bash 5.2（差分测试固定 `LC_ALL=C.UTF-8`）；Bash 5.3 差异单列追踪。
- **目标平台**：Windows 10 (1809+) 原生 `x86_64` / `arm64`，单一 `bash.exe`，仅依赖系统 UCRT + `kernel32.lib`（按需 `advapi32.lib`）。
- **设计哲学**：Agent-First，纯 C11 从零实现，不依赖虚拟化、不依赖 POSIX 兼容层、不引入 bash 以外的任何无关功能。

## 2. 六项冻结的 P0 底层契约

### P0-1 · 双轨进程启动与参数编码
- **原生 `.exe` / `.com`**：使用解析后的绝对路径作为 `lpApplicationName`，可写 UTF-16 命令行严格按 MSVC/UCRT 反解析逆规则编码（空参数 `""`、内嵌引号、引号前与末尾反斜杠 `2n` 倍增、Unicode）。上限为含终止符 32,767 UTF-16 码元，超限显式报错。
- **`.bat` / `.cmd`**：经 `%SystemRoot%\System32\cmd.exe /d /v:off /s /c` 启动；仅对经验证的保守安全字符集放行（拒绝 `\r`/`\n`/`\0`/未受控批处理元字符注入风险），并检查 8,191 字符上限，超范围在启动前直接报错。

### P0-2 · Job Object 原子进程树托管
- 启动时独占不可继承 Job 句柄，设置 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`，**严禁** `JOB_OBJECT_LIMIT_BREAKAWAY_OK`。
- 使用 `PROC_THREAD_ATTRIBUTE_JOB_LIST` 在 `CreateProcessW` 时原子纳入子进程，消灭 `CREATE_SUSPENDED` 竞态。
- 宿主已存在禁止嵌套 Job 导致创建失败时直接报启动失败。
- **已声明平台差异**：`bash.exe` 退出或遭强杀关闭最后一个 Job 句柄时，Job 内所有子孙进程（含后台 `cmd &`）一并终止。

### P0-3 · 虚拟 FD 表与句柄白名单继承
- 日常 Win32 句柄默认不可继承。
- 每个 `ShellContext` 维护虚拟 FD 表 `fds[0..63]`（原子引用计数 `FdObj`），所有内建命令强制通过 `ctx->fds` 读写。
- 外部进程启动时仅为本次标准流（`0/1/2`）制作临时可继承副本，去重并过滤无效/伪句柄，通过 `STARTF_USESTDHANDLES` + `EXTENDED_STARTUPINFO_PRESENT` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` + `bInheritHandles=TRUE` 传入；`CreateProcessW` 返回后无论成败立刻关闭副本。
- **已声明平台差异**：支持 shell 内高位 FD（`exec 3>file`、`1>&3`、`>out 2>&1` vs `2>&1 >out`），首版不模拟把高位句柄映射为外部 UCRT 程序的 C fd 3。

### P0-4 · 无 `fork()` 下的上下文克隆、控制流与安全取消
- 统一 `ExecFlow` 返回值区分：`FLOW_NORMAL`、`FLOW_EXIT_SHELL`、`FLOW_RETURN`、`FLOW_BREAK`、`FLOW_CONTINUE`、`FLOW_CANCELLED`。
- 管道并发调度：一次性启动所有阶段，启动后立刻释放调度器持有的管道端点副本再等待；任一阶段启动失败时立刻关闭剩余端点、取消并回收已启动阶段。
- **严禁 `TerminateThread`**：阻塞 I/O 使用 `CancelSynchronousIo` 或可等待取消事件安全唤醒。
- `exec >file` 持久修改当前 `ShellContext`；`exec program` 等待目标程序完成后终止当前上下文求值（已声明差异：Windows 下子进程 PID 独立）。

### P0-5 · Console Mode 独占所有权与信号处理
- 仅由交互主循环在“提示符编辑 ↔ 整个前台任务”之间切换一次 Console Mode；绝不按子进程粒度切换。
- 交互文本优先使用宽字符控制台 API（`ReadConsoleW` / `WriteConsoleW`），尽量不篡改共享代码页。
- `SetConsoleCtrlHandler` 回调仅写原子取消状态并唤醒等待事件，由执行线程在安全点处理 `INT` 与 `trap`。

### P0-6 · GNU Bash 展开顺序
1. Brace Expansion（预处理）
2. Tilde Expansion
3. **Parameter Expansion + Command Substitution `$(...)` + Arithmetic Expansion `$((...))` 同阶段严格从左到右交错求值**（例：`i=0; printf '%s\n' "$((i+=1))${i}"` 输出 `11`）
4. Process Substitution（M4 可选）
5. IFS Word Splitting（按双引号来源精确抑制）
6. Pathname Expansion（Glob）
7. Quote Removal

## 3. P1 规范摘要
- **路径与 `cwd`**：分离逻辑 `PWD` 与 Win32 绝对 `ctx->cwd`；所有重定向、glob、`./tool`、相对 `PATH`、shebang 共享同一套基于 `ctx->cwd` 的路径解析器。
- **环境大小写**：Shell 内变量查找区分大小写；导入 Windows `Path` 映射为 `PATH`，导出 UTF-16 环境块时按 Windows 序数忽略大小写折叠去重、保留 `=C:` 特殊项，设 `CREATE_UNICODE_ENVIRONMENT`。
- **字节流与 CRLF**：全程使用带长度字节流；`read` 不默认吞 `\r`；CRLF 宽容仅作用于脚本源读取；`/dev/null -> NUL` 仅在重定向词展开得单一目标后匹配，普通 argv 透传 `/dev/null`。
- **状态码**：`PIPESTATUS` 保序，`pipefail` 取最右非零；命令未找到 `127`，找到不可执行 `126`；`set -e` 严格携带语法抑制条件（`if`/`&&`/`||`/`!`/函数/命令替换）。
- **验证铁律**：`pal_host_posix` 仅用于非 Windows 主机单测核心引擎，不可用于宣称 Win32 PAL 通过；Win32 行为必须经 `windows-latest` CI 或 Windows 真机跑通 `test_probe.exe` 与 ConPTY 测试。

## 4. Windows 遗留与兼容层三层抽象边界
1. **彻底消灭的兼容层伪问题**：不做 `/c/...` 虚拟根与启发式路径改写（零 `MSYS_NO_PATHCONV`）；不模拟 `fork()`；不伪造 NTFS `chmod`/UID/GID；零外部运行时 DLL。
2. **由 `pal/win32/` 彻底屏蔽的 Windows 历史遗留**：
   - 全仓禁用 `*A` ANSI API，上层 100% UTF-8 字节流；
   - 管道/重定向/文件读写**绕开 CRT 文本模式**，直调原生 `ReadFile`/`WriteFile` 二进制语义（消灭自动 `\r\n` 篡改与 `0x1A` Ctrl-Z 提前 EOF 截断）；
   - `pal_path` 规范化绝对路径，超阈值自动补齐 `\\?\` / `\\?\UNC\` 突破 260 字符 `MAX_PATH` 遗留；
   - 并发路径禁止全局 `SetCurrentDirectoryW`/`SetStdHandle`，全部经 `ctx->cwd` 与 `ctx->fds` 抽象；
   - 放弃 Win7 前老控制台属性 API，统一基于 Win10 (1809+) VT100 + ConPTY + 宽字符控制台 API。
3. **显式声明、绝不伪抽象的 NT 内核真相**：`.bat`/`.cmd` 二次解析受限字符集、NTFS 文件锁、外部进程高位 FD 映射、交互式 `SIGTSTP` 挂起/恢复、非 UCRT 远古程序自写命令行解析器。

## 5. 独立可选基础命令包（`bwtools.exe`）架构边界
- **`bash.exe` 零增量原则**：`bash.exe` 不内置任何 POSIX 外部命令，不做未命中兜底派发，也不在启动时自动向 `PATH` 追加同级目录，确保宿主环境与 `PATH=""`/`unset PATH`/`command -p` 语义 100% 纯净。
- **独立 Multicall 工具包 `bwtools.exe`**：仅依赖 `bashwin_base` 与 `bashwin_pal`（使用 `bw_fd_open_raw`，严禁把普通文件参数 `/dev/null` 映射为 `NUL`），零外部 DLL（仅 `KERNEL32.dll` + 系统 UCRT），支持显式子命令调用与真实 `.exe` 入口按名分发。
- **显式激活会话 `PATH` 顺序**：由用户或 Agent Runner 在启动进程树时显式配置 `用户自选替代工具目录 -> 本版本已验证 bwtools 入口目录 -> 原宿主 PATH`；版本化安装器优先同卷硬链接、不支持时自动降级复制、绝不覆盖非本包文件。
- **Win32 第三方裸名搜索边界**：`bash.exe` 自身严格按 `PATH` 解析绝对路径，但任意第三方程序以 `lpApplicationName=NULL` 裸名调 `CreateProcessW` 时仍受 Windows 默认搜索顺序（优先 `System32`）约束，跨进程强确定性调用应传绝对路径。
- **未知选项宁错不静默**：每个命令在产生副作用前遇到未知选项或不支持的表达式必须明确报错退出非零。


