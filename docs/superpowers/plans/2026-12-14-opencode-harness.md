# PPR OpenCode V2 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Deliver more correct changes per subscription window without automatic premium delegation.

**Architecture:** One native OpenCode V2 session owns a task. Project commands select an explicit model; the host supplies authentication and local integrations. Domain procedures stay on demand.

**Tech Stack:** OpenCode V2.5.1, JSON/JSONC, Markdown, CodeGraph, RTK, Git, Python 3.

**Spec:** [Approved harness design](../specs/2026-12-14-opencode-harness-design.md)

## Global Constraints

- Preserve unrelated work, authentication, proxies, other projects and both OS workflows. No engine edits, new packages, account changes, automatic paid fallback or premium benchmark.
- One bounded Go smoke task only after subscription route and Use balance off are confirmed. If uncertain, validate statically. No automatic retry.
- Trial only: keep the current default until comparable results justify promotion. Use native execution; one owner, one checkout. Do not interrupt ongoing builds or sessions.

## Review Focus

1. A previously selected premium model survives an agent switch.
2. A project exclusion also hides required skills or changes another project.
3. Windows tools leak into Linux, or host paths break worktrees.
4. An abbreviated instruction or filtered log loses a correctness requirement.
5. Apparent savings reflect unmatched tasks, hardware, cache or different reasoning effort.

---

### Task 1: Baseline and rollback

**Files:** `opencode.json`, `.opencode/`, `.agents/skills/`, `AGENTS.md`, `~/.config/opencode/{AGENTS.md,opencode.jsonc,cli.json,plugins/}`. Private backups outside Git.

**Interface:** current checkout and host → timestamped manifest of relative paths, modes, hashes, prior existence and registry snapshots.

- [ ] Record `git status --short`, `git rev-parse --show-toplevel HEAD`, `opencode --version` and `opencode mcp list`. Capture only IDs, status, models and variants from `/api/{agent,skill,plugin,command}` using explicit `location[directory]`. Compare PPR with the home location. Confirm missing roles and failing servers before edits.
- [ ] Back up affected existing files under a private `0700` directory outside the repo. Exclude credentials, service files and session bodies. Verify byte hashes by restoring to scratch. Record the original worktree diff baseline; never reset unrelated files.
- [ ] Test discovery in a disposable checkout with current PPR config copied in, including relevant untracked instructions. Check CodeGraph status before querying an index. Apply verified changes to the requested checkout only if original hashes still match.

### Task 2: Explicit routing and host configuration

**Files:** `opencode.json`, `~/.config/opencode/opencode.jsonc`, `.opencode/commands/{route,work,expert}.md`, `.opencode/CONFIGURATION.md`, `.opencode/plugins/oracle-evidence-discipline.js`, `.opencode/oh-my-opencode-slim.json`.

**Interface:** manifest → V2 command registry, server status and operating guide.

- [ ] Check `rg -n 'gpt-6.2-astra|gpt-6.2-sol' .opencode/commands/route.md` and search active consumers of the OMO preset and evidence plugin. Replace the old route with `/work` and `/expert`, each with `subagent: false`, `$ARGUMENTS` and respectively `model: opencode-go/deepseek-v4.1-flash#low` and `model: openai/gpt-6.3-astra#medium`. No automatic child calls. Explicitly bind bounded exploration to Go. Explain retained session models and fresh handoffs.
- [ ] Disable project warming, preserve caching and automatic compaction. Remove redundant discovery only when registries match. Move machine-specific exceptions and services out of tracked defaults. Document Windows setup and install locations without committing personal paths. Keep unrelated global settings unchanged; no global edits solely for cleanup.
- [ ] Apply project-only plugin exclusions using V2 rules, preserving global Superpowers. Check authentication dependencies before excluding Antigravity. Retire Oracle injection and OMO data after migrating consumers. Do not remove script-owned `.slim` paths.
- [ ] Parse JSON and inspect effective registries for both locations. Assert command models/variants, no stale route, unchanged home plugins, direct CodeGraph, RTK and working host connections. Check a fresh checkout and an existing session's selected model separately without changing an active session. Mark live execution unverified unless actual message metadata confirms it.

### Task 3: Preserve engineering knowledge, reduce automatic context

**Files:** `AGENTS.md`, `.opencode/CONFIGURATION.md`, `.opencode/skills/{build-system,module-architect,memory-allocator,concurrency-patterns,unit-test-updater,validation,code-reviewer,git-commit-planner,git-push-planner}/SKILL.md`, `.agents/skills/implement-team/SKILL.md`, `opencode.json`, `docs/cpp-logical-grouping.md`.

**Interface:** old requirement map and available commands → root navigation contract and reachable procedures.

- [ ] Map each existing root section to retained text, an owning skill, a checked document or an enforcing script. Preserve hard constraints and exact gate order, exit handling, semantic paragraphs and headers. Target 120–180 root lines without sacrificing coverage.
- [ ] Remove unavailable role assumptions. Keep the team workflow explicit-only. Hide session archaeology when Reflect is missing. Check both skill roots and pluggable dependencies against the effective registry. Keep specialist workflows available without routine invocation.
- [ ] Add direct CodeGraph usage, trace aggregation, workload feasibility, two-attempt stop rule and compact handoff requirements. Test `rtk hook opencode 'git status --short'`, a controlled nonzero result and a representative diagnostic against raw output; retain full logs and real exit status.
- [ ] Run `rg -n '@(fixer|oracle|explorer|librarian)|active OMO|oh-my-opencode-slim' AGENTS.md .opencode/commands .opencode/skills .agents/skills` and resolve active references. Check links and compare the old requirement map to final destinations.

### Task 4: Validate and report

**Files:** above deliverables; local evidence outside Git.

**Interface:** baseline and candidate → enabled/optional/disabled inventory, evidence, unverified gates and rollback instructions.

- [ ] Check scoped diffs and untracked additions, `git diff --check` on touched tracked paths, JSON parsing, location-specific registries, backup hashes and original user changes. Include Windows verification status separately.
- [ ] If authorized by the route check, use one fresh `/work` task: identify the `runGame` entry point and application owner with file references, read-only, no children, at most three tool calls. Inspect actual model and tools. Do not exercise `/expert` until an intentionally selected expert task.
- [ ] For later matched edit, investigation and performance tasks, compare harnesses at the same model/effort first, then compare effort. Record revision, hardware, cache state, gates, corrections, elapsed time, retries, tool sizes, input/cache/output and allowance deltas. Exclude infeasible samples; no promotion on missing or mixed evidence.
- [ ] Report actual versus recommended inventory, pending checks, and recovery by restoring only unchanged-since-edit files from the manifest. Leave other user changes intact.

### Task 5: Review and clean the committed tree

**Files:** tracked root, automation, tooling, documentation, sources, assets and vendor tree; `.gitignore`, `.ignore`, `codemap.md` and affected references.

**Interface:** `git ls-tree -rl HEAD` and consumer inventory → a smaller, navigable working tree and list of retained exceptions.

- [ ] Survey counts, sizes, identical blobs, host-specific metadata, generated artifacts, stale entry points, dependency manifests and folder ownership. Check actual references, including CI and setup scripts.
- [ ] Remove confirmed obsolete or local-only tracked artifacts, consolidate misplaced material where ownership is clear, and update ignore rules, maps and affected links. Preserve historical records, vendor licenses, intentional assets, active tooling and unrelated uncommitted changes. No history rewrite.
- [ ] Check the candidate tree, references, path case, ignore behavior and scoped diff. Report the cleanup and any remaining ambiguous items separately.

## Evidence behind the choices (checked 2026-12-14)

- [OpenAI, harness engineering](https://openai.com/index/harness-engineering/) describes a short repository map plus enforceable checks. [Gloaguen et al., revised September 2026](https://arxiv.org/abs/2602.11988) report over 20% higher average inference cost with context files in their study, without consistent success gains. Neither supplies a universal line limit.
- [Google Research and collaborators](https://arxiv.org/abs/2512.08296) report relative outcomes from +80.8% on decomposable finance tasks to −70% on sequential planning. These are not PPR speedups. [Anthropic's harness experiments](https://www.anthropic.com/engineering/harness-design-long-running-apps) show that scaffolding useful for one model can be unnecessary for another.
- [Anthropic, November 2026 migration](https://www.anthropic.com/research/migrating-api-to-rust) used behavior comparisons alongside tests. [Infrastructure noise](https://www.anthropic.com/research/infrastructure-noise) reports a six-percentage-point Terminal-Bench difference across resource configurations. [OpenAI's coding evaluation audit](https://openai.com/index/separating-signal-from-noise-coding-evaluations/) and [METR's productivity update](https://metr.org/blog/2026-02-24-uplift-update/) reinforce checking task validity and selection bias.
- [DeepSeek thinking mode](https://api-docs.deepseek.com/guides/thinking_mode) documents effort controls, not guaranteed savings through Go. Verify routing with [V2 commands](https://opencode.ai/docs/commands), [agents](https://opencode.ai/docs/agents), [plugins](https://opencode.ai/docs/plugins) and [Go allowances](https://opencode.ai/docs/go).
