# Documentation guide

## Choose the right authority

1. [AGENTS.md](../AGENTS.md) defines enduring engineering rules. The active task and runtime permissions determine what work is authorized.
2. Current source, module exports and `CMakeLists.txt` establish implemented behavior and built APIs. A file on disk is not necessarily registered. `CMakePresets.json` establishes checked-in preset values; a local build cache can differ.
3. [Repository map](../codemap.md) and subsystem `codemap.md` files locate implementation. Read the owning map, then verify the relevant symbols. CodeGraph is the first code-navigation tool when `.codegraph/` exists; it returns current source, while graph coverage depends on indexing.
4. [.opencode/skills](../.opencode/skills/) own specialized procedures. Historical tool probes in a procedure are evidence from that session, not proof a tool is available in the current session; discover current capabilities before invoking them.

Host setup and agent tool availability are documented in
[AGENTS.md](../AGENTS.md#agent-host-and-platform-support) and
[build-system](../.opencode/skills/build-system/SKILL.md). Windows-only debugger,
capture, and desktop-control procedures remain available for Windows work; they
are not Linux prerequisites or evidence of Linux validation.

## Current entry points

- [Engineering reference: C++ contracts, formatting and handoffs](cpp-engineering.md)
- [OpenCode workflow and optional host integrations](../.opencode/CONFIGURATION.md)

- [Custom logger, public macros, and mandatory error propagation](logging-and-errors.md)
- [C++ logical paragraphs, declaration groups, and section headers](cpp-logical-grouping.md)
- [Runtime profiling markers, coverage, and cost](profiling.md)
- [MSVC C1001 in module translation units: evidence, resolution, and playbook](msvc-module-ice.md)
- [CLion, WinDbg and PIX execution workflows and verified limitations](debugging/execution-tools.md)
- [Engine dependency map](../lib/engine/codemap.md)
- [Application lifecycle/ownership](../lib/engine/app/codemap.md)
- [Render worker and payload boundary](../lib/engine/app/frame/codemap.md)
- [Frame execution across main thread, render lane and GPU (onboarding diagrams)](diagrams/frame-execution/index.html)
- [Simulation](../lib/engine/sim/codemap.md) and [physics](../lib/engine/physics/codemap.md)
- [Game design constraints: camera, editable terrain, lighting, matter, and heat](game-design-constraints.md)
- [Game integration](../game/codemap.md)
- [World-generation content authoring, checkpoints and diagnostics](worldgen-content.md)
- [Display control interface](../lib/engine/app/DisplayControls.md)
- [Build configuration](../cmake/codemap.md) and [test scheduling](../codemap.md#test-infrastructure)

## Design and historical material

- [Closed PBMPM granular investigation: findings, restored baseline and evidence](pbmpm-granular-investigation.md)
- [World-generation overhaul: implemented historical plan](worldgen-overhaul-plan.md) — recorded agent assignments and remaining-gate language are historical, not current task instructions.

`plans/` and `superpowers/{specs,plans}/` contain designs and historical work plans,
including the [unified matter proposal](plans/unified-matter-simulation-v2.md).
Their phase gates and proposed modules apply only to work that adopts that design.
They do not establish current functionality.

`diagrams/` contains the frame execution gallery. `screenshots/` holds README images
and [font comparison sheets](screenshots/font-candidates/). The latter are design
artifacts, not runtime fonts. Handoffs, measurements and debugging observations
apply to the captured revision and environment unless revalidated.

## Keep documentation useful

Update the owning map when changing public boundaries, entry points or registration. Prefer symbol/file links over brittle source line ranges and copied inventories. Put operational policy in its owning skill and link it instead of repeating it. Clearly distinguish implemented behavior, intended contract, proposal and measured evidence. Do not turn an obsolete TODO into a new task for the next agent.

Run `python scripts/check_doc_refs.py` after changing agent-facing documentation. It reports missing local links and skill references in current authority documents; historical plan trees require `--include-historical`.

The October 2026 documentation audit corrected application/render handoff, demo behavior, test registration/loop defaults and key navigation guidance against source/CMake. It did not re-run runtime/performance gates or certify every historical design claim.
