# Agent benchmark

This page describes how the coding-agent numbers in the README were measured, so you can judge them (or rerun something similar) yourself.

> These measurements used an earlier release that left PATH order unchanged by default. Current releases default to `before-system32`.

## Setup

- **Machine:** Windows 11, Windows PowerShell 5.1, Node.js, Git for Windows.
- **Agent:** OpenAI Codex CLI `0.174.0`, default model and settings, run as `codex exec --json` so every tool call and the final token usage could be recorded.
- **rawbash:** `v0.3.3`.
- **Isolation:** each run used a fresh, disposable Git repository under `C:\Temp`. Codex's sandbox was bypassed because its Windows sandbox helper needs an interactive desktop session, which wasn't available over SSH.
- **Runs:** one run per setup. Results will vary between runs; read them as indicative.

## Setups

| Setup | rawbash on `PATH` | Skill installed | MCP server | Prompt prefix |
|---|:-:|:-:|:-:|---|
| rawbash + skill | yes | yes | no | "Use rawbash for shell commands and scripts." |
| rawbash MCP, no skill | no | no | `rawbash-mcp --tools-first` | "Use the rawbash MCP `bash` tool for all shell commands…" |
| PowerShell only | no | no | no | "Use PowerShell for shell commands and scripts." |
| rawbash on `PATH`, no skill or MCP | yes | no | no | "Use rawbash for shell commands and scripts." |

"No skill" means every installed copy of the rawbash `SKILL.md` was moved out of the agent's skill directories for the duration of the run. "Not on `PATH`" means the rawbash directories were removed from the agent's `PATH`.

## Long task

The repository contained 16 files: four JavaScript modules (one under `src/中文报表/`), JSON configs (one under `config/prod overrides/`), two access logs of about 70 lines each, a lint script, a test runner, and `scripts/verify.sh` (`#!/usr/bin/env bash`). The prompt asked the agent to:

1. Run `npm test -- --filter "order pipeline" --strict` and `npm run lint` to see what fails.
2. Fix the bugs in the four modules, keeping files UTF-8 without BOM and with LF line endings (the lint script enforces both).
3. Rename `API_V1_ENDPOINT` to `API_V2_ENDPOINT` everywhere in `src/` and `config/`, but not in `logs/` or `tests/`.
4. Write `reports/incident_summary.txt` with per-service `LEVEL=ERROR` counts, the three slowest requests across both logs, and the difference between two flag lists.
5. Run lint, the tests, and `./scripts/verify.sh`, and confirm all three exit 0.
6. Check `git status` and `git diff --stat` for stray files.

The test runner exits with an error unless it receives both `--filter "order pipeline"` and `--strict`, so dropped or mangled arguments are caught.

After each run, a separate script ran `./scripts/verify.sh` itself and listed untracked files. All four runs passed.

| Setup | Tool calls | Failed calls | Wall time | Input tokens | of which uncached | Output tokens |
|---|---:|---:|---:|---:|---:|---:|
| rawbash + skill | 5 | 0 | 80.1 s | 163,150 | 17,230 | 2,146 |
| rawbash MCP, no skill | 5 | 0 | 79.1 s | 183,724 | 29,740 | 2,720 |
| PowerShell only | 6 | 1 | 117.1 s | 210,279 | 19,943 | 3,732 |
| rawbash on `PATH`, no skill or MCP | 12 | 2 | 108.6 s | 349,898 | 40,906 | 2,689 |

Token counts are the totals Codex reports at the end of the turn. Input tokens are counted on every tool call, because the conversation so far is sent again each time; most of that is served from the prompt cache, which is why the uncached figure is shown separately. Fewer tool calls therefore means far fewer input tokens.

What happened along the way:

- **rawbash + skill** read `SKILL.md` first, then piped PowerShell here-strings into `rawbash --tools-first -s` for the rest of the task.
- **rawbash MCP** sent multi-line Bash scripts straight to the `bash` tool. No PowerShell was involved.
- **PowerShell only** wrote long .NET file-handling code to keep UTF-8 without BOM and LF endings, and needed one retry.
- **rawbash with no guidance** spent its first calls on `Get-Command` and `rawbash --help`, then hit PowerShell quoting problems when passing nested quotes through `rawbash -c '...'` before switching to here-strings.

## Short task

An earlier, smaller task in a similar repository: find `TODO`s in `.ts` files and save them to a temp file, diff two sorted files under `docs/user guide/`, run `./scripts/check.sh` and `npm test -- --grep "foo bar"`, then rename a string across `src/` and show `git diff --stat`.

| Setup | Tool calls | Input tokens | Output tokens | Notes |
|---|---:|---:|---:|---|
| rawbash + skill | 4 | 110,361 | 909 | All results correct. |
| rawbash on `PATH`, no skill | 10 | 244,451 | 1,080 | Hit `System32\find.exe` before discovering `--tools-first` in `--help`; one PowerShell quoting failure. |
| PowerShell only | 4 | 106,002 | 1,192 | Ran `check.sh` by locating Git Bash. `npm test` received `["foo bar"]` instead of `["--grep","foo bar"]`, because PowerShell resolved `npm` to `npm.ps1` and the `--` was dropped. The agent didn't notice. |

With `check.sh` removed from the task:

| Setup | Tool calls | Input tokens | Output tokens | Notes |
|---|---:|---:|---:|---|
| PowerShell only | 2 | 58,783 | 805 | Same `npm test` argument loss. |
| rawbash + skill | 4 | 110,238 | 826 | All results correct. |

## Takeaways

- On very short tasks, PowerShell alone uses the fewest tokens, since there is no skill to read and no extra shell layer.
- On longer tasks, rawbash with either the skill or the MCP server finished in fewer calls, faster, and with less output than PowerShell.
- Without the skill or MCP server, an agent can still work out rawbash, but it pays for the exploration. Install one of the two.
- When both the MCP server and the skill are present, agents may still read the skill first, which costs one extra call.
