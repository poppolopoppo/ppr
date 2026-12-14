# PPR OpenCode V2: one owner per task

Status: proposed, 2026-12-14. Applies to the PPR project and its host-specific OpenCode setup.

## Intent and constraints

Increase accepted work per subscription window. Codex is regularly exhausted; Go Plus has shared rolling, weekly and monthly limits. Keep work within existing subscriptions. Do not enable balance fallback, purchase credits, add paid services, or assume catalog visibility proves a subscription entitlement. Verify the signed-in routes before use; if uncertain, stop at the provider boundary. Account billing switches stay user-owned.

Preserve engine correctness, tests, validation, explicit failure reporting, Windows and Linux support, and unrelated user work. No engine edits, new orchestrator, automatic model router, context compressor, or unattended cross-provider retries.

## Approaches

The user delegated selection. A Codex coordinator for every task spends the scarce allowance on every tool round. A DeepSeek coordinator dispatching workers by default adds fresh contexts and handoffs. Choose a single native session by default, with two explicit model entry points. This avoids routine coordination overhead while keeping high-risk work with a capable owner from the start. Native V2 here means OpenCode's built-in agent and command facilities; it does not assume a quality advantage over the Codex CLI.

## Model use

- Fresh PPR default and `/work`: `opencode-go/deepseek-v4.1-flash#low` for scoped implementation, exploration, reproduction, tests and log reduction. Use the supported agent or command variant field, not a root model suffix. Respect manual selection. An existing session may retain a different model; verify actual message metadata.
- `/expert`: `openai/gpt-6.3-astra#medium` for unresolved design, numerical correctness, synchronization, lifetime, or a difficult regression. Start directly here for a clearly consequential decision. If implementation depends on continuing expert judgment, keep that task with the expert.
- Commands explicitly bind their model. Changing only the agent is insufficient. Neither command routinely spawns children. Do not add a mandatory review round per edit; preserve required review evidence and explicit requests for independent review. Explicitly delegated bounded exploration uses Go, not implicit premium inheritance.
- When a prerequisite is missing, report the blocker. When two attempts fail for the same reason without new evidence, stop the loop. For a decision requiring expert judgment, provide a short handoff with checkout and revision, goal, constraints, changed paths, decisive evidence, rejected hypotheses, remaining question and pending gates. Reuse artifacts; no raw transcript. Use a fresh expert session for a large history. Return to Go for mechanical follow-through only when the decision is settled. No silent premium escalation.

## Configuration and instructions

1. Inventory effective config, loaded plugins, actual model selection, MCP health and project commands. Back up touched user files privately outside Git. Keep account-specific model bindings in local configuration where practical; never commit secrets. Limit global changes to the agreed PPR needs; preserve unrelated projects, auth, proxies, and specialist tools.
2. Make native V2 the documented authority. Retire obsolete OMO presets and Oracle-only injection after checking consumers. Replace stale role references in active skills, commands and configuration docs with responsibility-based directions. Keep usable specialist agents optional. Use one process owner per task; keep general workflow automation opt-in for PPR where supported. Verify plugin scope before changes; do not silently disable global behavior for other projects.
3. Keep portable integrations in the repo. Move machine-specific paths, IDE, debugger, profiling and local search to host configuration with Windows setup guidance. Enable only functioning servers on this Linux host. Keep direct CodeGraph and RTK; verify actual operation. For direct CodeGraph use its named tool, not Code Mode. Use the indexed CLI if necessary. Check the active checkout before edits, builds or benchmarks.
4. Reduce root `AGENTS.md` toward 120–180 lines: durable invariants, routing and verification obligations. Move procedures and examples into owning skills or docs. Map old requirements to destinations; do not rely on nested instruction discovery through shell reads. Remove redundant discovery entries only after checking effective scope. Disable project warming for baseline, retain automatic compaction and caching.
5. Summarize large traces locally: counts, intervals, percentiles, representative failures and artifact path. Preserve command exit status and full logs. Check benchmark feasibility with a short sample before sweeping modes. If the requested regime cannot be reached, report measured limits and continue independent correctness checks. Keep temporary evidence outside tracked files.

## Recommended PPR tool and skill inventory

The V2 project registry exposed 44 skills and four active non-builtin server plugins on Linux. Inventory includes `.agents/skills`, `.opencode/skills`, user paths, built-ins and plugin-provided skills. Catalog presence is not proof of invocation or cost. Recheck the effective registry after changes in a fresh session.

| Component | Decision and verification |
|---|---|
| Native OpenCode V2 | Keep native agents, named commands, file tools, Git snapshots, context accounting and automatic compaction. Replace `/route` with explicit `/work` and `/expert`; the current command delegates to Sol and an Astra ID absent from the observed catalog. Keep useful validation, review, Git and layout commands as thin wrappers. |
| RTK | Keep as the only shell output filter. The installed hook returns `rtk git status --short` for `git status --short`. Check representative compiler errors, exit codes and raw log access before relying on filtered output for gates. |
| CodeGraph | Keep as the sole indexed source tool, direct rather than inside Code Mode. Use native search for unindexed material and exact text. No second indexer. |
| Superpowers | Trial project-only exclusion of the automatic bootstrap, retaining the global install. Its plugin also registers skills: check for lost dependencies. Keep systematic debugging and evidence-based verification available on demand via supported skill discovery if separable; otherwise retain their essential checks in existing PPR procedures. No separate process pack required. |
| Antigravity Auth | Preserve global authentication. Exclude from the PPR baseline only after confirming neither selected route nor an actively used integration depends on it. |
| Oracle evidence plugin and OMO Slim | Retire project injection and obsolete preset after consumer review. Keep concise evidence handoffs; do not delete `.slim` paths used by scripts. |
| Engine skills | Keep build-system, build-introspection, module-architect, hal-developer, memory-allocator, concurrency-patterns, slang-shader-developer, unit-test-updater, validation and code-reviewer. Select by changed subsystem. Keep git-commit-planner and git-push-planner explicitly invoked. Nine skill bodies reference OMO or absent roles; update the procedures rather than discarding domain knowledge. |
| Specialist tools | Use Nsight Systems on supported hosts, Microsoft Learn for platform documentation, execution-tools and CLion when connected, PIX/WinDbg/game-control on Windows. Keep Blender and its four skills, procedural-pbr, texture-authoring and PlantUML for asset or documentation tasks. Prefer native web tools; use the browser integration for interactive work and Browse only when an existing browser session is required. Leave broken SearXNG off. |
| Other skills | Keep native OpenCode, report and browser skills. Make `implement-team` explicit-only with verified model IDs and visible premium use. Hide `session-archaeology` until its required `reflect` skill is available. Preserve existing specialist council agents for explicit requests only. |
| Additional packages | Install none. MarkItDown is a candidate for document imports; Repomix for an offline scoped export. Reconsider TokenSave only against a measured CodeGraph gap. Defer Caveman and LLMLingua; avoid overlapping filters and lossy changes to code or evidence. Awesome MCP Servers is a directory, not a runtime dependency. |

Final handoff must list the actual enabled plugins, host integrations, skills retained or disabled, missing prerequisites and measured checks separately from recommendations.

## Acceptance and rollout

Validate parsing and effective V2 configuration, actual model and variant on fresh and existing sessions, tool availability, direct symbol lookup, and rollback. Use a disposable checkout for edits. Never interrupt active engine work. No account or provider switch without the intended route. Verify Windows separately or mark it untested.

Compare scoped edit, cross-module investigation and performance diagnosis on matched revisions, inputs and hardware. Reuse existing evidence where comparable. Start with one small Go smoke task; use premium calls only for an explicitly selected expert task. Compare same-model before/after first, then compare routing. Record accepted behavior, failed gates, user corrections, elapsed time, retries, tool output, uncached input, cache reads and generated tokens separately. Check actual provider allowance deltas when available. Do not infer price from cached context or request estimates. Reject regressions in correctness or required gates. Treat savings as unproven until measured.

Rollout decisions:

- Require evidence of ChatGPT sign-in for OpenAI and Go subscription routing with Use balance off. If the UI or supported API cannot establish these, explicit user confirmation suffices. Otherwise verify configuration only.
- Initial budget: one bounded Go smoke task after route verification. No extra Codex benchmark or paid fallback. Use the next intentionally selected expert task for live verification. Additional benchmark runs require a separate budget.
- Keep the working default during trial. Promote the low-effort setting only if matched tasks pass the same gates without extra user correction and show lower subscription use without longer elapsed time. If results are mixed or insufficient, keep the explicit commands and prior default. Prioritize correctness over quota savings.
- Prefer project-only plugin controls. If unavailable, preserve global behavior and report residual automation rather than changing other projects.

Builder choices: file layout, command names if collisions occur, log summarization commands, backup location and test fixtures. Roll back only touched files, preserving intervening edits. No new permanent analytics service.

References: [agents](https://opencode.ai/docs/agents), [commands](https://opencode.ai/docs/commands), [configuration](https://opencode.ai/docs/config), [Go limits](https://opencode.ai/docs/go).
