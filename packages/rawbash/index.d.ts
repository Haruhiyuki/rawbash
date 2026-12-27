export declare const bashPath: string | null;
export declare const bwtoolsPath: string | null;
export declare const skillPath: string | null;
export declare const BWTOOLS_APPLETS: readonly string[];
export declare const DEFAULT_ALLOWLIST_WIN32: readonly string[];
export declare const DEFAULT_ALLOWLIST_POSIX: readonly string[];

export declare const DEFAULT_TOOLS_PRECEDENCE: 'before-system32';
export type ToolsPrecedence = 'append' | 'before-system32' | 'prepend';
export type EnvPolicy = 'inherit' | 'allowlist';

export interface ResolveOptions {
    fromDir?: string;
}

export interface ResolvedBinaries {
    source: string;
    bashPath: string;
    bwtoolsPath: string | null;
}

export interface FilterEnvOptions {
    envPolicy?: EnvPolicy;
    allowEnv?: string[];
    extraEnv?: Record<string, string | undefined | null>;
    platform?: NodeJS.Platform;
}

export interface ReorderPathOptions {
    platform?: NodeJS.Platform;
    env?: NodeJS.ProcessEnv;
}

export interface EnsureToolsDirOptions extends ResolveOptions {
    force?: boolean;
    cacheRoot?: string;
    bwtoolsPath?: string;
}

export interface CreateShellEnvOptions extends EnsureToolsDirOptions {
    /** False skips SDK insertion. Native reordering stays off unless explicitly enabled via RAWBASH_TOOLS_PRECEDENCE in exec env or createShellEnv extraEnv. */
    includeTools?: boolean;
    toolsDir?: string;
    /** Defaults to before-system32. */
    toolsPrecedence?: ToolsPrecedence;
    envPolicy?: EnvPolicy;
    allowEnv?: string[];
    extraEnv?: Record<string, string | undefined | null>;
    platform?: NodeJS.Platform;
}

export interface ExecOptions extends ResolveOptions {
    cwd?: string;
    bashPath?: string;
    toolsDir?: string;
    /** False skips SDK insertion. Native reordering stays off unless explicitly enabled via RAWBASH_TOOLS_PRECEDENCE in exec env or createShellEnv extraEnv. */
    includeTools?: boolean;
    /** Defaults to before-system32. */
    toolsPrecedence?: ToolsPrecedence;
    envPolicy?: EnvPolicy;
    allowEnv?: string[];
    baseEnv?: NodeJS.ProcessEnv;
    env?: Record<string, string | undefined | null>;
    timeoutMs?: number | null;
    cleanupTimeoutMs?: number;
    maxOutputBytes?: number;
    signal?: AbortSignal;
    onStdout?: (chunk: Buffer) => void;
    onStderr?: (chunk: Buffer) => void;
}

export interface ExecResult {
    stdout: string;
    stderr: string;
    exitCode: number | null;
    signal: NodeJS.Signals | null;
    timedOut: boolean;
    cancelled: boolean;
    truncated: boolean;
    cleanupTimedOut: boolean;
    durationMs: number;
}

export interface InstallOptions {
    prefix?: string;
    fromDir?: string;
    installTools?: boolean;
    updatePath?: boolean;
    installSkill?: boolean;
    homeDir?: string;
    extraSkillDirs?: string[];
}

export interface InstallManifest {
    schema: number;
    version: string | null;
    prefix: string;
    binDir: string;
    toolsDir: string | null;
    mcpShim: string | null;
    mcpServer: string | null;
    mcpFiles: string[];
    upgradeShim: string | null;
    upgradeScript: string | null;
    pathEntries: string[];
    skillFiles: string[];
    wslBashShadows: boolean;
    installedAt: string;
}

export interface UninstallOptions {
    prefix?: string;
    updatePath?: boolean;
    homeDir?: string;
    extraSkillDirs?: string[];
}

export interface UninstallResult {
    prefix: string;
    removedPathEntries: string[];
    removedSkills: string[];
}

export interface DoctorCheck {
    name: string;
    ok: boolean;
    detail: string;
}

export interface DoctorResult {
    ok: boolean;
    prefix: string;
    version: string | null;
    checks: DoctorCheck[];
}

export interface McpServerOptions {
    bashPath?: string | null;
    toolsDir?: string | null;
    env?: NodeJS.ProcessEnv | null;
    cwd?: string;
    /** Overrides env.RAWBASH_TOOLS_PRECEDENCE. Defaults to before-system32. */
    toolsPrecedence?: ToolsPrecedence | 'tools-first' | 'off';
    envPolicy?: EnvPolicy;
    maxConcurrentCalls?: number;
    maxOutputBytes?: number;
}

export interface UpgradeOptions {
    prefix?: string;
    version?: string;
    fromDir?: string;
    checkOnly?: boolean;
    force?: boolean;
    repo?: string;
    timeoutMs?: number;
    installTools?: boolean;
    updatePath?: boolean;
    installSkill?: boolean;
    homeDir?: string;
    extraSkillDirs?: string[];
}

export interface UpdateCheckResult {
    ok: boolean;
    current: string | null;
    latest: string | null;
    updateAvailable: boolean;
    url: string | null;
    error: string | null;
}

export declare function defaultPrefix(): string;
export declare function hasAsarArchiveSegment(filePath: string): boolean;
export declare function resolveUnpackedPath(filePath: string): string;
export declare function resolveBinaries(options?: ResolveOptions): ResolvedBinaries;
export declare function tryResolveSkillPath(): string | null;
export declare function resolveSkillPath(): string;
export declare function resolveSkillTargets(options?: { homeDir?: string; extraSkillDirs?: string[] }): string[];
export declare function sdkToolsCacheDir(bwtoolsPath: string, options?: { cacheRoot?: string }): string;
export declare function ensureToolsDir(targetDir?: string, options?: EnsureToolsDirOptions): string;
export declare function ensureToolsDirAsync(targetDir?: string, options?: EnsureToolsDirOptions): Promise<string>;
export declare function reorderPathForTools<T extends string | null | undefined>(
    pathVal: T,
    toolsDir: string,
    precedence?: ToolsPrecedence,
    options?: ReorderPathOptions
): T extends string ? string : T;
export declare function filterEnv(baseEnv?: NodeJS.ProcessEnv, options?: FilterEnvOptions): NodeJS.ProcessEnv;
export declare function createShellEnv(baseEnv?: NodeJS.ProcessEnv, options?: CreateShellEnvOptions): NodeJS.ProcessEnv;
export declare function exec(command: string, options?: ExecOptions): Promise<ExecResult>;
export declare function install(options?: InstallOptions): InstallManifest;
export declare function uninstall(options?: UninstallOptions): UninstallResult;
export declare function getInstalledVersion(options?: { prefix?: string }): string | null;
export declare function checkForUpdate(options?: {
    prefix?: string;
    currentVersion?: string | null;
    repo?: string;
    timeoutMs?: number;
    writeCache?: boolean;
}): Promise<UpdateCheckResult>;
export declare function upgrade(options?: UpgradeOptions): Promise<Record<string, unknown>>;
export declare function startMcpServer(options?: McpServerOptions): unknown;
export declare function doctor(options?: { prefix?: string; homeDir?: string; extraSkillDirs?: string[] }): DoctorResult;
