---
name: implement-team
description: Implement an accepted plan using a coordinated team with Sol implementation, Luna exploration and validation, and independent Astra review. Use when the user requests this delegated implementation workflow after planning.
---

# Implement with a team

Only for an explicitly requested team. State that the following roles consume
Codex quota before dispatch. Check the live model catalog and provider route.
Continue the accepted plan from the current chat; resolve any missing plan
before delegating. Follow explicit overrides and project instructions.

## Responsibilities

The current main agent remains the coordinator and planning owner, using its current model. It owns scope, design decisions, work sequencing, and the final acceptance decision.

| Responsibility | Model | Reasoning effort |
| --- | --- | --- |
| Implementation and integration | `openai/gpt-6.2-sol` | `high` |
| Repository exploration, test execution, formatting, and requested profiling | `openai/gpt-6-luna` | `medium` |
| Independent correctness review | `openai/gpt-6.3-astra` | `high` |

Use subagents within the current chat. Set model and effort through the delegation tool's actual parameters, not merely in the task prompt. When overrides require fresh context, provide the accepted plan excerpt and relevant project instructions explicitly. If a required model or delegation capability is unavailable, explain the limitation and obtain agreement before substituting the workflow.

## Implementation and handoffs

- Give implementation the accepted plan, bounded edit scope, facilities to reuse, required behavior, and relevant error and lifetime constraints. The implementer owns routine implementation details and integration, and must consult the coordinator before deviating from the plan.
- A proposed architectural substitution or unexpected feasibility blocker returns to the coordinator with evidence before affected production edits continue. The coordinator resolves decisions within the existing authorization and asks the user only when a necessary decision falls outside it.
- Keep one implementation owner per overlapping edit scope. Coordinate formatting after an edit handoff so it does not race with implementation.
- Reuse agent contexts. Hand off coherent phases and concrete blockers rather than routing every routine step through the coordinator.
- For structural work, share the same [ownership criteria](../../../docs/cpp-engineering.md#structural-ownership-review) with implementation, validation and review. Restore named owners, decisions, checks and unresolved gaps from the accepted plan after compaction. Keep them in scope alongside performance or correctness fixes.

## Validation and review

- For native execution diagnosis, load the repository's
  [execution-tools guidance](../../../docs/debugging/execution-tools.md) and the
  selected debugger/profiler skill before delegating a reproduction. Verify
  target control or capture evidence separately from server connectivity; use
  the documented native MCP route before an unproven terminal fallback.

- Keep builds serialized under one execution owner. Follow the project's test and profiling exclusions; avoid competing workloads when collecting timings.
- Before expensive runs, establish the applicable commands, targets, filters, repetition count, runtime environment, and timeout strategy. Escalate unresolved infrastructure problems to the coordinator with the command, error, and attempted remedies.
- Reuse passed checks until changes invalidate them. Follow the accepted scope for profiling and benchmarking. Performance comparisons require compatible workloads, configurations, and known binary/source provenance; qualify weaker evidence.
- Use one persistent independent reviewer for coherent completed behavior and targeted follow-up fixes. Reviewers must not edit files or run formatting, builds, or tests. The implementation owner applies fixes; the execution owner runs checks. Stable source review may overlap validation.
- The coordinator reconciles review findings and execution evidence before reporting completion, identifying any failed, blocked, or unrun acceptance checks.
- Reconcile the full architectural objective separately from functional correctness. A targeted follow-up verdict covers only its delta.
