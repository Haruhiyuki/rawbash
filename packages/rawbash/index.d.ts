export declare const bashPath: string | null;
export declare const bwtoolsPath: string | null;
export declare const skillPath: string;
export declare const BWTOOLS_APPLETS: readonly string[];

export interface ResolveOptions {
    fromDir?: string;
}

export interface ResolvedBinaries {
    source: string;
    bashPath: string;
    bwtoolsPath: string | null;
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
    prefix: string;
    binDir: string;
    toolsDir: string | null;
    pathEntries: string[];
    skillFiles: string[];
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
    checks: DoctorCheck[];
}

export interface CreateShellEnvOptions extends ResolveOptions {
    includeTools?: boolean;
    toolsDir?: string;
    force?: boolean;
}

export declare function defaultPrefix(): string;
export declare function resolveBinaries(options?: ResolveOptions): ResolvedBinaries;
export declare function resolveSkillPath(): string;
export declare function resolveSkillTargets(options?: { homeDir?: string; extraSkillDirs?: string[] }): string[];
export declare function ensureToolsDir(targetDir?: string, options?: ResolveOptions & { force?: boolean }): string;
export declare function createShellEnv(baseEnv?: NodeJS.ProcessEnv, options?: CreateShellEnvOptions): NodeJS.ProcessEnv;
export declare function install(options?: InstallOptions): InstallManifest;
export declare function uninstall(options?: UninstallOptions): UninstallResult;
export interface McpServerOptions {
    bashPath?: string | null;
    toolsDir?: string | null;
    env?: NodeJS.ProcessEnv | null;
    cwd?: string;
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

export declare function getInstalledVersion(options?: { prefix?: string }): string | null;
export declare function checkForUpdate(options?: { prefix?: string; currentVersion?: string | null; repo?: string; timeoutMs?: number; writeCache?: boolean }): Promise<UpdateCheckResult>;
export declare function upgrade(options?: UpgradeOptions): Promise<Record<string, unknown>>;
export declare function startMcpServer(options?: McpServerOptions): unknown;
export declare function doctor(options?: { prefix?: string; homeDir?: string; extraSkillDirs?: string[] }): DoctorResult;
