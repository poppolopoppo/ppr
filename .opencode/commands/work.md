---
description: Run a bounded task directly on Go (DeepSeek V4.1 Flash 1214, low effort).
model: opencode-go/deepseek-v4.1-flash#low
subagent: false
---

$ARGUMENTS

Handle this task in the current session. Respect the requested scope. If no task
was supplied, ask for one. Keep raw logs local and verify the outcome.
If a consequential decision remains unresolved, give a short handoff for
`/expert` rather than calling another model. Do not spend a paid balance.
